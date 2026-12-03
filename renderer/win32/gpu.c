/* gpu.c -- SDL3 GPU raster and presentation backend.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * The portable core remains the authority for state and memory semantics.
 * Preload SDL and driver modules before the host maps the game image. The
 * texture cache is gpu_tex.c and the 2D layer gpu_layer.c (gpu_int.h).
 */
#define COBJMACROS
#include <windows.h>
#include <SDL3/SDL.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "../core/vgl.h"
#include "../core/vcglide.h"
#include "gpu_int.h"
#include "gpu_shader_dxbc.h"

#define GPU_PIPE_CACHE 128
/* SDL's D3D12 transfer contract requires 256-byte texture row pitches and
 * 512-byte transfer offsets to avoid an internal repack. One reusable 8 MiB
 * logical buffer holds the largest native LFB plus any texture chain; SDL's
 * documented `cycle` operation supplies another internal backing only while
 * an earlier command buffer still owns the current one. */
#define GPU_UPLOAD_ARENA_BYTES (8u * 1024u * 1024u)
#define GPU_UPLOAD_ROW_ALIGN   256u
#define GPU_UPLOAD_OFFSET_ALIGN 512u

typedef struct {
    int used;
    uint64_t key;
    SDL_GPUGraphicsPipeline *pipeline;
} pipe_cache_t;

/* `ps_key` is `ps` without the three fields that travel with each vertex,
 * which is what a batch is keyed on. `gen` is unique to each fill. */
typedef struct {
    uint64_t version, gen;
    int valid;
    int layerable;
    ps_data_t ps, ps_key;
    SDL_GPUTextureSamplerBinding bind[2];
    SDL_GPUGraphicsPipeline *pipe, *layer_pipe;
} draw_state_t;

static SDL_GPUDevice *s_dev;
static SDL_Window *s_window;
static HWND s_hwnd;
static SDL_GPUShader *s_main_vs, *s_main_ps;
static SDL_GPUShader *s_prop_vs, *s_prop_ps;
static SDL_GPUShader *s_copy_vs, *s_overlay_ps, *s_clear_ps, *s_depth_resolve_ps;
static SDL_GPUGraphicsPipeline *s_overlay_pipe, *s_clear_pipe, *s_depth_resolve_pipe;
SDL_GPUTexture *s_white;
SDL_GPUTexture *s_color[2], *s_depth;
static SDL_GPUTexture *s_native, *s_native_depth, *s_lfb_tex, *s_display;

static int s_texmag_catmull;    /* VCGLIDE_TEXMAG = catmull_rom */
static int s_texmag_vanilla;    /* F12: bilinear, as the card did */
static const char *s_swap_mode; /* the present mode the swapchain took */
SDL_GPUCommandBuffer *s_cmd;
static SDL_GPUTransferBuffer *s_upload_arena;
static Uint32 s_upload_offset;
static int s_upload_cycle, s_upload_used;
static SDL_GPURenderPass *s_pass;
static int s_pass_buffer = -1;
static draw_batch_t s_batch;
static draw_state_t s_draw_state;
static uint64_t s_draw_state_gen;   /* never reset, so a gen is never reused */
static SDL_GPUGraphicsPipeline *s_pass_pipe;
/* The bezel: its art, a mipmapped sampler, and two pipelines for the
 * swapchain's format, one laying the picture into it and one blending the art
 * over it. Made at each open that presents and released at its close. */
static SDL_GPUShader *s_bezel_ps;
static SDL_GPUGraphicsPipeline *s_bezel_pipe, *s_bezel_pic_pipe;
static SDL_GPUTexture *s_bezel_tex;
static SDL_GPUSampler *s_bezel_sampler;

/* The display's gamma table (vgl.h): a 256x1 lookup texture, uploaded again
 * whenever the game loads a table, and the copy of the display the pass
 * reads while it writes the display. */
static SDL_GPUShader *s_gamma_ps, *s_aa_ps;
static SDL_GPUShader *s_bloom_down_ps, *s_bloom_blur_ps, *s_post_final_ps;
static SDL_GPUShader *s_crt_ps;
static SDL_GPUShader *s_ao_ps, *s_depth_fx_ps, *s_shadow_ps, *s_shadow_apply_ps;
static SDL_GPUGraphicsPipeline *s_shadow_pipe, *s_shadow_apply_pipe;
static SDL_GPUTexture *s_shadow_tex, *s_shadow_hist, *s_shadow_filt;
static SDL_GPUShader *s_svgf_ps;
static SDL_GPUGraphicsPipeline *s_svgf_pipe;
/* [graphics] traced_shadows: the light bounced, its last frames and its
 * smoothed copy, at the mask's size. */
static SDL_GPUTexture *s_gi_tex, *s_gi_hist, *s_gi_filt;
static SDL_GPUShader *s_gi_ps;
static SDL_GPUGraphicsPipeline *s_gi_pipe;
static float s_shadow_cam[24];          /* the camera of the last mask      */
static int s_shadow_have;
/* Diagnostic: the shadow mask read back now and then, and how the water
 * is drawn, for the log. */
static int s_water_seen, s_water_zmask, s_water_zmode, s_water_bsrc, s_water_bdst;
static SDL_GPUShader *s_sky_mask_ps, *s_sun_find_ps, *s_shafts_ps;
static SDL_GPUGraphicsPipeline *s_ao_pipe, *s_depth_fx_pipe;
static SDL_GPUGraphicsPipeline *s_sky_mask_pipe, *s_sun_find_pipe;
static SDL_GPUGraphicsPipeline *s_shafts_pipe;
static SDL_GPUShader *s_speed_blur_ps;
static SDL_GPUGraphicsPipeline *s_speed_blur_pipe;
/* [graphics] speed_blur: how much the host's boost asks for (0..1000,
 * vglSpeedBlur), eased toward per displayed picture so a 30 Hz signal moves
 * smoothly at 240. */
static volatile LONG s_speed_target;
static int s_class_view;
static float s_speed_now;
static LARGE_INTEGER s_speed_last;
static SDL_GPUGraphicsPipeline *s_aa_pipe, *s_bloom_down_pipe;
static SDL_GPUGraphicsPipeline *s_bloom_blur_pipe, *s_post_final_pipe;
static SDL_GPUGraphicsPipeline *s_crt_pipe;
static int s_crt_tried;
/* The scene's way to the display (prepare_display): two pictures at its
 * size to pass it between, and two at a quarter of it for the bloom. Made
 * at first use, released with the display. */
static SDL_GPUTexture *s_post[2], *s_bloom_tex[2];
static SDL_GPUTexture *s_ao_tex[2], *s_shaft_tex[2], *s_sun_tex;
/* THE SUN, WHERE THE GAME SAYS IT IS. The host brackets the game's own
 * lens-flare routine (vglSunScope); its first quad is the sun's sprite,
 * drawn where the sun is. Its centre, as 0..1 of the raster, holds for a few
 * frames; without it the sun is looked for in the picture. */
static int      s_sun_scope, s_sun_tris;
static float    s_sun_box[4];
static float    s_sun_u, s_sun_v;
static uint64_t s_sun_frame;
static int      s_sun_seen;

static void post_release(void)
{
    int k;

    for (k = 0; k < 2; k++) {
        if (s_post[k]) SDL_ReleaseGPUTexture(device(), s_post[k]);
        if (s_bloom_tex[k]) SDL_ReleaseGPUTexture(device(), s_bloom_tex[k]);
        if (s_ao_tex[k]) SDL_ReleaseGPUTexture(device(), s_ao_tex[k]);
        if (s_shaft_tex[k]) SDL_ReleaseGPUTexture(device(), s_shaft_tex[k]);
        s_post[k] = s_bloom_tex[k] = s_ao_tex[k] = NULL;
        s_shaft_tex[k] = NULL;
    }
    if (s_sun_tex) SDL_ReleaseGPUTexture(device(), s_sun_tex);
    s_sun_tex = NULL;
    if (s_shadow_tex) SDL_ReleaseGPUTexture(device(), s_shadow_tex);
    if (s_shadow_hist) SDL_ReleaseGPUTexture(device(), s_shadow_hist);
    if (s_shadow_filt) SDL_ReleaseGPUTexture(device(), s_shadow_filt);
    s_shadow_tex = s_shadow_hist = s_shadow_filt = NULL;
    if (s_gi_tex) SDL_ReleaseGPUTexture(device(), s_gi_tex);
    if (s_gi_hist) SDL_ReleaseGPUTexture(device(), s_gi_hist);
    if (s_gi_filt) SDL_ReleaseGPUTexture(device(), s_gi_filt);
    s_gi_tex = s_gi_hist = s_gi_filt = NULL;
    s_shadow_have = 0;
}
int s_layered;
static SDL_GPUGraphicsPipeline *s_gamma_pipe;
static SDL_GPUTexture *s_gamma_lut, *s_gamma_src;
static unsigned s_gamma_gen;
static SDL_GPUTextureSamplerBinding s_pass_bind[2];
static int s_pass_bind_valid, s_pass_scissor_valid;
int s_surface_pushed;
static SDL_Rect s_pass_scissor;
static pipe_cache_t s_pipe_cache[GPU_PIPE_CACHE];
static int s_preload_tried, s_ready, s_open, s_present, s_quit_posted;
int s_w, s_h, s_scale, s_iw, s_ih;
int s_rx, s_ry, s_rw, s_rh;
int s_vx0, s_vy0, s_vx1, s_vy1;
static int s_dirty[2];
static int s_depth_dirty;
static SDL_GPUTransferBuffer *s_download;
static int s_refresh_hz;
static LARGE_INTEGER s_clock_freq, s_next_present;
static LARGE_INTEGER s_fps_start;
static unsigned s_fps_frames;
static uint64_t s_tex_uploads, s_tex_upload_bytes;
static uint64_t s_lfb_uploads, s_lfb_syncs, s_fence_waits, s_frame_waits;
uint64_t s_draw_batches, s_batched_triangles;
static uint64_t s_submissions;
static uint64_t s_report_batches, s_report_triangles, s_report_lookups;
static uint64_t s_report_submissions, s_report_uploads, s_report_upload_bytes;
/* Where a frame's time goes, summed over 600 frames for the log (ms):
 * the game's own drawing as it reaches us, the props, the frame's world
 * built and uploaded, the passes after the scene, waiting for the
 * swapchain (the GPU, or vsync), submitting, pacing, and all of it. */
static double s_tm_draw, s_tm_props, s_tm_world, s_tm_post, s_tm_acquire,
              s_tm_submit, s_tm_pace, s_tm_frame;
static unsigned s_tm_n;
uint64_t s_frame_index;

/* ---- a lost device ------------------------------------------------------ */
/* DXGI_ERROR_DEVICE_HUNG does not clear: once the device is gone every call
 * returns it, so a failure here is a STATE and not an event. Treating each as
 * its own event writes gigabytes of identical lines while the screen holds one
 * frame, the counter still reads ~28 fps because swaps keep happening, and the
 * watchdog stays quiet because frames never stop.
 *
 * So there are three parts: DETECTION (a run of frames in which nothing could
 * be encoded), a BOUND on the logging, and a DECISION, which is that the host
 * is told through vglHealth and shuts down as it does for a closed window.
 * Recreating the device is not attempted: SDL_GPU has no path back, and a
 * cabinet that exits is one a kiosk restart recovers. */
#define GPU_LOSS_FRAMES   30u   /* consecutive failing frames: one second */
#define GPU_FAIL_LOG_MAX   3u   /* lines per site, for the life of the run */

static const char *const s_fail_what[GF_COUNT] = {
    "cannot acquire command buffer",
    "command submission failed",
    "fence wait failed",
    "swapchain acquisition failed",
    "texture creation failed",
    "texture upload failed",
    "graphics pipeline creation failed",
    "render pass creation failed",
    "copy pass creation failed",
    "sampler creation failed"
};
/* Only a failure the device itself owns votes on the verdict, because the
 * verdict shuts the cabinet down. An upload that did not fit our own arena is
 * ours: it can repeat every frame for a reason that is not a dead GPU.
 *
 * EVERYTHING ELSE HERE IS THE DEVICE'S, AND THE RENDER PASS IS THE ONE THAT
 * MATTERS: a device still handing out command buffers and swapchain images
 * while refusing render passes draws nothing and presents on schedule.
 *
 * GF_PIPELINE is hard because an exhausted pipeline CACHE returns before it
 * reaches gpu_failed(); the only failure arriving here is the driver refusing
 * to build one. */
static const unsigned char s_fail_hard[GF_COUNT] = {
    1, 1, 1, 1, 1, 0, 1, 1, 1, 1
};
static unsigned s_fail_logged[GF_COUNT];
static uint64_t s_fail_total[GF_COUNT];
static unsigned s_fail_frames;          /* consecutive frames carrying one */
static int      s_fail_in_frame;
int             s_lost;                 /* latched: the device is gone */
static uint64_t s_fault_at;             /* injection; 0 = off */
static int      s_fault_pass_only;      /* fail only the render pass */
static char     s_fail_first[192];

/* Every SDL failure on the frame path routes here. Its cost does not grow with
 * the frame rate: the log budget is per site and for the whole run. */
void gpu_failed(int site)
{
    const char *err = SDL_GetError();

    s_fail_total[site]++;
    if (s_fail_hard[site])
        s_fail_in_frame = 1;
    if (!s_fail_first[0] && err && *err)
        snprintf(s_fail_first, sizeof s_fail_first, "%s", err);
    if (s_lost || s_fail_logged[site] >= GPU_FAIL_LOG_MAX)
        return;
    s_fail_logged[site]++;
    vgl_log(0, "gpu: %s: %s%s", s_fail_what[site], err && *err ? err : "?",
            s_fail_logged[site] == GPU_FAIL_LOG_MAX
                ? "  [further failures at this site are counted, not logged]"
                : "");
}

/* VCGLIDE_FAULTDEVICE=N fails every command buffer, texture and RENDER PASS
 * from frame N, which is the shape the real fault had: this is the only way
 * the decision below gets exercised without hanging a GPU on purpose. The
 * render pass is in that list deliberately, a device that fails only there
 * still acquires command buffers and still presents, so it is the case the
 * detector has to catch and the one an injection that skipped it could not
 * prove. */
/* `site` is the GF_* the caller is about to attempt, so a `renderpass`
 * injection can leave everything else working. */
int gpu_fault_injected_at(int site)
{
    if (!s_fault_at || s_frame_index < s_fault_at)
        return 0;
    if (s_fault_pass_only && site != GF_RENDERPASS)
        return 0;
    /* Say what this is in the log the operator will read. Without it the
     * failure quotes whatever SDL last set, which on this host is a missing
     * WinPix DLL from start-up: an injected fault would report a real error
     * from somewhere else entirely. */
    SDL_SetError("injected by VCGLIDE_FAULTDEVICE=%llu",
                 (unsigned long long)s_fault_at);
    return 1;
}


/* The frame boundary is where a run of failures becomes a verdict. */
static void device_frame_verdict(void)
{
    int i;

    if (s_lost)
        return;
    if (!s_fail_in_frame) {
        s_fail_frames = 0;
        return;
    }
    s_fail_in_frame = 0;
    if (++s_fail_frames < GPU_LOSS_FRAMES)
        return;
    s_lost = 1;
    vgl_log(0, "gpu: THE DEVICE IS GONE. Nothing could be encoded for %u "
               "consecutive frames, ending at frame %llu. First error: %s",
            GPU_LOSS_FRAMES, (unsigned long long)s_frame_index,
            s_fail_first[0] ? s_fail_first : "(none reported)");
    for (i = 0; i < GF_COUNT; i++)
        if (s_fail_total[i])
            vgl_log(0, "gpu:   %-40s %llu", s_fail_what[i],
                    (unsigned long long)s_fail_total[i]);
    vgl_log(0, "gpu: this state does not clear, so nothing further is "
               "attempted and nothing further is logged. The host is asked to "
               "shut down.");
}

/* Read by the host after every swap, through vglHealth. */
int vgl_gpu_lost(void)
{
    return s_lost;
}

double elapsed_ms(LARGE_INTEGER begin, LARGE_INTEGER end)
{
    if (!s_clock_freq.QuadPart)
        return 0.0;
    return 1000.0 * (double)(end.QuadPart - begin.QuadPart) /
           (double)s_clock_freq.QuadPart;
}

static Uint32 align_up(Uint32 value, Uint32 alignment)
{
    return (value + alignment - 1u) & ~(alignment - 1u);
}

static uint32_t fbits(float f)
{
    union { float f; uint32_t u; } v;
    v.f = f;
    return v.u;
}

static float ubits(uint32_t u)
{
    union { uint32_t u; float f; } v;
    v.u = u;
    return v.f;
}

static SDL_GPUCompareOp compare_op(int op)
{
    static const SDL_GPUCompareOp map[] = {
        SDL_GPU_COMPAREOP_NEVER, SDL_GPU_COMPAREOP_LESS,
        SDL_GPU_COMPAREOP_EQUAL, SDL_GPU_COMPAREOP_LESS_OR_EQUAL,
        SDL_GPU_COMPAREOP_GREATER, SDL_GPU_COMPAREOP_NOT_EQUAL,
        SDL_GPU_COMPAREOP_GREATER_OR_EQUAL, SDL_GPU_COMPAREOP_ALWAYS
    };
    return op >= 0 && op < 8 ? map[op] : SDL_GPU_COMPAREOP_ALWAYS;
}

static SDL_GPUBlendFactor blend_factor(int f)
{
    switch (f) {
    case VGL_BLEND_ZERO: return SDL_GPU_BLENDFACTOR_ZERO;
    case VGL_BLEND_SRC_ALPHA: return SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    case VGL_BLEND_SRC_COLOR: return SDL_GPU_BLENDFACTOR_SRC_COLOR;
    case VGL_BLEND_DST_ALPHA: return SDL_GPU_BLENDFACTOR_DST_ALPHA;
    case VGL_BLEND_ONE: return SDL_GPU_BLENDFACTOR_ONE;
    case VGL_BLEND_ONE_MINUS_SRC_ALPHA:
        return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    case VGL_BLEND_ONE_MINUS_SRC_COLOR:
        return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
    case VGL_BLEND_ONE_MINUS_DST_ALPHA:
        return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
    case VGL_BLEND_DST_COLOR: return SDL_GPU_BLENDFACTOR_DST_COLOR;
    case VGL_BLEND_ONE_MINUS_DST_COLOR:
        return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR;
    default: return SDL_GPU_BLENDFACTOR_ONE;
    }
}

/* The last submitted command buffer, possibly still executing. Nothing may
 * be recorded or created until it has finished: doing so while the GPU still
 * executed the presented frame hung the D3D12 device at render_scale 7 and 8
 * as 3D began (DXGI_ERROR_DEVICE_HUNG, the next frame's first draw never
 * completing). Waiting was clean in every run, and the same binary without it
 * hung half to four fifths of replays. One frame in flight was NOT enough:
 * SDL waits for it at the next acquisition, after the next frame is recorded.
 * The wait is taken lazily, at the next frame's first device call, so the
 * game's own work between frames still overlaps the GPU. Measured by
 * replaying a capture of the hang at 8x, presented.
 *
 * The mechanism is not known, so the wait is not narrowed to the calls that
 * happen to come first today: every submission holds a fence, whichever way
 * its frame ended, and EVERY SDL CALL THAT TAKES THE DEVICE TAKES IT FROM
 * device(). No SDL call is handed s_dev from anywhere else. */
static SDL_GPUFence *s_frame_fence;

static void settle_frame(void)
{
    SDL_GPUFence *fence = s_frame_fence;

    if (!fence)
        return;
    s_frame_fence = NULL;
    /* A lost device finishes nothing, and asking it only adds failures
     * after the verdict. Counted only when the GPU is still busy, but WAITED
     * ON EVEN WHEN IT IS NOT: the wait is where SDL retires the finished
     * command buffer, and releasing a fence that was only queried crashed
     * SDL 3.4.10 in a later draw (D3D12_INTERNAL_BindGraphicsResources),
     * headless every run, where no swapchain acquisition retires it
     * instead. */
    if (!s_lost) {
        if (!SDL_QueryGPUFence(s_dev, fence))
            s_frame_waits++;
        if (!SDL_WaitForGPUFences(s_dev, true, &fence, 1))
            gpu_failed(GF_FENCE);
    }
    SDL_ReleaseGPUFence(s_dev, fence);
}

SDL_GPUDevice *device(void)
{
    settle_frame();
    return s_dev;
}

SDL_GPUTexture *make_texture(SDL_GPUTextureFormat format,
                                    SDL_GPUTextureUsageFlags usage,
                                    unsigned w, unsigned h, unsigned levels)
{
    SDL_GPUTextureCreateInfo ci;
    SDL_GPUTexture *texture;
    SDL_GPUDevice *dev;
    LARGE_INTEGER begin, end;
    memset(&ci, 0, sizeof ci);
    ci.type = SDL_GPU_TEXTURETYPE_2D;
    ci.format = format;
    ci.usage = usage;
    ci.width = w;
    ci.height = h;
    ci.layer_count_or_depth = 1;
    ci.num_levels = levels;
    ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
    if (s_lost)
        return NULL;
    dev = device();     /* outside the timing: a frame wait is not creation */
    QueryPerformanceCounter(&begin);
    texture = gpu_fault_injected_at(GF_TEXTURE) ? NULL
                                                : SDL_CreateGPUTexture(dev, &ci);
    QueryPerformanceCounter(&end);
    if (!texture)
        gpu_failed(GF_TEXTURE);
    if (elapsed_ms(begin, end) >= GPU_HITCH_LOG_MS)
        vgl_log(0, "gpu: slow texture creation at frame %llu: %ux%u, "
                   "%u levels, %.3f ms",
                (unsigned long long)s_frame_index, w, h, levels,
                elapsed_ms(begin, end));
    return texture;
}

void end_pass(void)
{
    if (s_pass) {
        SDL_EndGPURenderPass(s_pass);
        s_pass = NULL;
        s_pass_buffer = -1;
        s_pass_pipe = NULL;
        s_pass_bind_valid = 0;
        s_pass_scissor_valid = 0;
    }
}

static int submit(void)
{
    int ok = 1;
    LARGE_INTEGER begin, end;
    flush_batch();
    run_draw();
    end_pass();
    if (s_cmd) {
        QueryPerformanceCounter(&begin);
        /* Every submission holds its fence for settle_frame(), however the
         * frame ended: presented, minimised with no swapchain image,
         * headless, or closing. None is held already: s_cmd came from
         * command(), which settled before it existed. */
        s_frame_fence = SDL_SubmitGPUCommandBufferAndAcquireFence(s_cmd);
        ok = s_frame_fence != NULL;
        QueryPerformanceCounter(&end);
        s_submissions++;
        /* A normal paced frame can wait 8-12 ms here.  Logging that wait on
         * every frame perturbs the workload being measured; reserve the
         * diagnostic for an actual visible hitch. */
        if (elapsed_ms(begin, end) >= GPU_HITCH_LOG_MS)
            vgl_log(0, "gpu: slow command submission at frame %llu: %.3f ms",
                    (unsigned long long)s_frame_index,
                    elapsed_ms(begin, end));
        if (!ok)
            gpu_failed(GF_SUBMIT);
        s_cmd = NULL;
        s_surface_pushed = 0;
        if (s_upload_used) {
            /* The encoded ranges now belong to this command buffer. The next
             * write starts from zero and asks SDL to cycle only if that
             * backing is still bound, retaining at most the frames in flight. */
            s_upload_offset = 0;
            s_upload_cycle = 1;
            s_upload_used = 0;
        }
    }
    return ok;
}

static int submit_wait(SDL_GPUCommandBuffer *cmd)
{
    SDL_GPUFence *fence;
    bool ok;

    s_fence_waits++;
    fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (!fence) {
        gpu_failed(GF_SUBMIT);
        return 0;
    }
    ok = SDL_WaitForGPUFences(device(), true, &fence, 1);
    SDL_ReleaseGPUFence(device(), fence);
    if (!ok)
        gpu_failed(GF_FENCE);
    return ok ? 1 : 0;
}

SDL_GPUCommandBuffer *command(void)
{
    if (s_lost)
        return NULL;
    if (!s_cmd) {
        s_cmd = gpu_fault_injected_at(GF_COMMAND)
                    ? NULL : SDL_AcquireGPUCommandBuffer(device());
        s_surface_pushed = 0;
    }
    if (!s_cmd)
        gpu_failed(GF_COMMAND);
    return s_cmd;
}

static int reserve_upload(Uint32 bytes, Uint32 *offset, uint8_t **map)
{
    SDL_GPUTransferBufferCreateInfo tci;
    Uint32 at;

    if (!bytes || bytes > GPU_UPLOAD_ARENA_BYTES)
        return 0;
    if (!s_upload_arena) {
        memset(&tci, 0, sizeof tci);
        tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        tci.size = GPU_UPLOAD_ARENA_BYTES;
        s_upload_arena = SDL_CreateGPUTransferBuffer(device(), &tci);
        if (!s_upload_arena)
            return 0;
        s_upload_offset = 0;
        s_upload_cycle = s_upload_used = 0;
        vgl_log(0, "gpu: reusable %.0f MiB upload arena, %u-byte rows / "
                   "%u-byte offsets", GPU_UPLOAD_ARENA_BYTES / (1024.0 * 1024.0),
                GPU_UPLOAD_ROW_ALIGN, GPU_UPLOAD_OFFSET_ALIGN);
    }
    at = align_up(s_upload_offset, GPU_UPLOAD_OFFSET_ALIGN);
    if (at > GPU_UPLOAD_ARENA_BYTES - bytes) {
        at = 0;
        s_upload_cycle = 1;
    }
    *map = (uint8_t *)SDL_MapGPUTransferBuffer(
        device(), s_upload_arena, s_upload_cycle != 0);
    if (!*map)
        return 0;
    s_upload_cycle = 0;
    s_upload_used = 1;
    s_upload_offset = at + bytes;
    *offset = at;
    return 1;
}

SDL_GPUBuffer *g_quad_storage[2];
unsigned g_quad_nstorage;

/* ---- Loose shaders: <root>\shaders\<entry>.cso or .hlsl ---------------
 * A player's shader in place of one of these: its compiled bytecode
 * (.cso, DXBC from fxc or D3DCompile, shader model 5.1), or its source
 * (.hlsl), compiled here with Windows' d3dcompiler_47 at the entry's own
 * name and profile. It must take what the built-in one takes (the same
 * samplers, storage buffers and uniform blocks, at the same registers);
 * one that does not compile, or that the driver refuses, leaves the
 * built-in one in its place, and the log says why. */

typedef struct vgl_blob vgl_blob_t;
typedef struct {
    long (__stdcall *QueryInterface)(vgl_blob_t *, const void *, void **);
    unsigned long (__stdcall *AddRef)(vgl_blob_t *);
    unsigned long (__stdcall *Release)(vgl_blob_t *);
    void *(__stdcall *GetBufferPointer)(vgl_blob_t *);
    size_t (__stdcall *GetBufferSize)(vgl_blob_t *);
} vgl_blob_vtbl_t;
struct vgl_blob { const vgl_blob_vtbl_t *v; };
typedef long (__stdcall *d3d_compile_fn)(const void *, size_t, const char *,
                                         const void *, void *, const char *,
                                         const char *, unsigned, unsigned,
                                         vgl_blob_t **, vgl_blob_t **);

static void *read_whole(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    long n;
    void *buf;

    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) <= 0 || n > (64L << 20) ||
        fseek(f, 0, SEEK_SET) || !(buf = malloc((size_t)n + 1))) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    ((char *)buf)[n] = 0;
    *size = (size_t)n;
    return buf;
}

/* <root>\shaders\, where <root> holds vcglide.dll (the game may run in
 * a folder of its own). */
static const char *shader_dir(void)
{
    static char dir[MAX_PATH];
    HMODULE self = NULL;
    char *slash;

    if (dir[0])
        return dir;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)(void *)shader_dir, &self) ||
        !GetModuleFileNameA(self, dir, MAX_PATH - 16) ||
        !(slash = strrchr(dir, '\\'))) {
        snprintf(dir, sizeof dir, "shaders\\");
        return dir;
    }
    snprintf(slash + 1, (size_t)(dir + sizeof dir - slash - 1), "shaders\\");
    return dir;
}

/* The player's bytecode for `name`, malloc'd, or NULL for the built-in. */
static void *shader_override(const char *name, SDL_GPUShaderStage stage,
                             size_t *size)
{
    static d3d_compile_fn compile;
    static int looked;
    char path[MAX_PATH];
    void *code, *src;
    size_t n;
    vgl_blob_t *out = NULL, *err = NULL;
    long hr;

    if (!name)
        return NULL;
    snprintf(path, sizeof path, "%s%s.cso", shader_dir(), name);
    if ((code = read_whole(path, size)) != NULL) {
        if (*size < 4 || memcmp(code, "DXBC", 4)) {
            vgl_log(0, "shaders: %s is not DXBC bytecode; the built-in %s "
                       "is used", path, name);
            free(code);
            return NULL;
        }
        vgl_log(0, "shaders: %s from %s", name, path);
        return code;
    }
    snprintf(path, sizeof path, "%s%s.hlsl", shader_dir(), name);
    if (!(src = read_whole(path, &n)))
        return NULL;
    if (!looked) {
        HMODULE dll = LoadLibraryA("d3dcompiler_47.dll");

        looked = 1;
        compile = dll ? (d3d_compile_fn)(void *)GetProcAddress(dll, "D3DCompile")
                      : NULL;
    }
    if (!compile) {
        vgl_log(0, "shaders: %s needs d3dcompiler_47.dll to compile, which "
                   "is not there; the built-in %s is used", path, name);
        free(src);
        return NULL;
    }
    /* D3D_COMPILE_STANDARD_FILE_INCLUDE, so #include "x.hlsli" reads
     * beside it; D3DCOMPILE_OPTIMIZATION_LEVEL3 as `make shaders`. */
    hr = compile(src, n, path, NULL, (void *)(uintptr_t)1, name,
                 stage == SDL_GPU_SHADERSTAGE_VERTEX ? "vs_5_1" : "ps_5_1",
                 1u << 15, 0, &out, &err);
    free(src);
    if (hr < 0 || !out) {
        const char *why = err ? (const char *)err->v->GetBufferPointer(err)
                              : "no message";

        vgl_log(0, "shaders: %s did not compile (%08lx); the built-in %s is "
                   "used:\n%s", path, (unsigned long)hr, name, why);
        if (err) err->v->Release(err);
        if (out) out->v->Release(out);
        return NULL;
    }
    if (err) err->v->Release(err);
    *size = out->v->GetBufferSize(out);
    code = malloc(*size);
    if (code)
        memcpy(code, out->v->GetBufferPointer(out), *size);
    out->v->Release(out);
    if (code)
        vgl_log(0, "shaders: %s compiled from %s", name, path);
    return code;
}

static SDL_GPUShader *create_shader(const char *name, const unsigned char *code,
                                    size_t size, SDL_GPUShaderStage stage,
                                    unsigned samplers, unsigned storage,
                                    unsigned uniforms)
{
    SDL_GPUShaderCreateInfo ci;
    SDL_GPUShader *sh = NULL;
    size_t osize = 0;
    void *own = shader_override(name, stage, &osize);

    memset(&ci, 0, sizeof ci);
    ci.entrypoint = "main";
    ci.format = SDL_GPU_SHADERFORMAT_DXBC;
    ci.stage = stage;
    ci.num_samplers = samplers;
    ci.num_storage_buffers = storage;
    ci.num_uniform_buffers = uniforms;
    if (own) {
        ci.code = (const Uint8 *)own;
        ci.code_size = osize;
        sh = SDL_CreateGPUShader(device(), &ci);
        free(own);
        if (!sh)
            vgl_log(0, "shaders: the driver refused the player's %s (%s); the "
                       "built-in one is used", name, SDL_GetError());
    }
    if (!sh) {
        ci.code = code;
        ci.code_size = size;
        sh = SDL_CreateGPUShader(device(), &ci);
    }
    return sh;
}

SDL_GPUShader *make_shader_sb(const char *name,
                              const unsigned char *code, size_t size,
                              SDL_GPUShaderStage stage, unsigned samplers,
                              unsigned storage, unsigned uniforms)
{
    return create_shader(name, code, size, stage, samplers, storage, uniforms);
}

SDL_GPUShader *make_shader(const char *name,
                           const unsigned char *code, size_t size,
                           SDL_GPUShaderStage stage,
                           unsigned samplers, unsigned uniforms)
{
    return create_shader(name, code, size, stage, samplers, 0, uniforms);
}

static SDL_GPUGraphicsPipeline *fixed_pipeline(SDL_GPUShader *vs,
                                               SDL_GPUShader *ps,
                                               SDL_GPUTextureFormat format,
                                               int depth_write)
{
    SDL_GPUColorTargetDescription color;
    SDL_GPUGraphicsPipelineCreateInfo ci;
    memset(&color, 0, sizeof color);
    memset(&ci, 0, sizeof ci);
    color.format = format;
    color.blend_state.enable_color_write_mask = true;
    color.blend_state.color_write_mask = SDL_GPU_COLORCOMPONENT_R |
        SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B;
    ci.vertex_shader = vs;
    ci.fragment_shader = ps;
    ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
    ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ci.target_info.color_target_descriptions = &color;
    ci.target_info.num_color_targets = 1;
    ci.target_info.has_depth_stencil_target = depth_write != 0;
    ci.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    ci.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_ALWAYS;
    ci.depth_stencil_state.enable_depth_test = depth_write != 0;
    ci.depth_stencil_state.enable_depth_write = depth_write != 0;
    return SDL_CreateGPUGraphicsPipeline(device(), &ci);
}

/* A full-quad pass for the 2D layer: RGBA8, all four channels written
 * (`mask` 0 writes none), optionally a depth target written ALWAYS, and
 * optionally blending a premultiplied source over the destination. */
SDL_GPUTextureFormat g_layer_format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;

SDL_GPUGraphicsPipeline *layer_pipeline(SDL_GPUShader *ps, int depth,
                                               int over, int mask)
{
    SDL_GPUColorTargetDescription color;
    SDL_GPUGraphicsPipelineCreateInfo ci;
    memset(&color, 0, sizeof color);
    memset(&ci, 0, sizeof ci);
    color.format = g_layer_format;
    color.blend_state.enable_color_write_mask = true;
    color.blend_state.color_write_mask = mask ?
        SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G |
        SDL_GPU_COLORCOMPONENT_B | SDL_GPU_COLORCOMPONENT_A : 0;
    if (over) {
        color.blend_state.enable_blend = true;
        color.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        color.blend_state.dst_color_blendfactor =
            SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        color.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        color.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        color.blend_state.dst_alpha_blendfactor =
            SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        color.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    }
    ci.vertex_shader = s_copy_vs;
    ci.fragment_shader = ps;
    ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
    ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ci.target_info.color_target_descriptions = &color;
    ci.target_info.num_color_targets = 1;
    ci.target_info.has_depth_stencil_target = depth != 0;
    ci.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    ci.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_ALWAYS;
    ci.depth_stencil_state.enable_depth_test = depth != 0;
    ci.depth_stencil_state.enable_depth_write = depth != 0;
    return SDL_CreateGPUGraphicsPipeline(device(), &ci);
}

int upload_rgba(SDL_GPUTexture *texture, unsigned level,
                       unsigned w, unsigned h, const void *pixels)
{
    SDL_GPUTransferBufferCreateInfo tci;
    SDL_GPUTransferBuffer *tb;
    SDL_GPUTextureTransferInfo src;
    SDL_GPUTextureRegion dst;
    SDL_GPUCommandBuffer *cmd;
    SDL_GPUCopyPass *copy;
    void *map;
    unsigned bytes = w * h * 4u;

    memset(&tci, 0, sizeof tci);
    tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tci.size = bytes;
    tb = SDL_CreateGPUTransferBuffer(device(), &tci);
    if (!tb) return 0;
    map = SDL_MapGPUTransferBuffer(device(), tb, false);
    if (!map) { SDL_ReleaseGPUTransferBuffer(device(), tb); return 0; }
    memcpy(map, pixels, bytes);
    SDL_UnmapGPUTransferBuffer(device(), tb);
    cmd = SDL_AcquireGPUCommandBuffer(device());
    if (!cmd) { SDL_ReleaseGPUTransferBuffer(device(), tb); return 0; }
    copy = SDL_BeginGPUCopyPass(cmd);
    if (!copy) {
        gpu_failed(GF_COPYPASS);
        SDL_CancelGPUCommandBuffer(cmd);
        SDL_ReleaseGPUTransferBuffer(device(), tb);
        return 0;
    }
    memset(&src, 0, sizeof src);
    src.transfer_buffer = tb;
    src.pixels_per_row = w;
    src.rows_per_layer = h;
    memset(&dst, 0, sizeof dst);
    dst.texture = texture; dst.mip_level = level;
    dst.w = w; dst.h = h; dst.d = 1;
    SDL_UploadToGPUTexture(copy, &src, &dst, false);
    SDL_EndGPUCopyPass(copy);
    if (!submit_wait(cmd)) {
        SDL_ReleaseGPUTransferBuffer(device(), tb);
        return 0;
    }
    SDL_ReleaseGPUTransferBuffer(device(), tb);
    return 1;
}

/* Record an upload in the current command buffer and return immediately.
 * Rows and offsets satisfy SDL's documented D3D12 alignment, and the shared
 * transfer arena is cycled at command-buffer boundaries rather than creating
 * and releasing one driver object for every upload. */
int queue_rgba(SDL_GPUTexture *texture, unsigned level,
                      unsigned w, unsigned h, const void *pixels)
{
    SDL_GPUTextureTransferInfo src;
    SDL_GPUTextureRegion dst;
    SDL_GPUCopyPass *copy;
    uint8_t *map;
    Uint32 at, pitch = align_up(w * 4u, GPU_UPLOAD_ROW_ALIGN);
    Uint32 bytes = pitch * h;
    unsigned y;

    end_pass();
    if (!command()) return 0;
    if (!reserve_upload(bytes, &at, &map)) return 0;
    for (y = 0; y < h; y++)
        memcpy(map + at + (size_t)y * pitch,
               (const uint8_t *)pixels + (size_t)y * w * 4u, w * 4u);
    SDL_UnmapGPUTransferBuffer(device(), s_upload_arena);
    copy = SDL_BeginGPUCopyPass(s_cmd);
    if (!copy) {
        gpu_failed(GF_COPYPASS);
        return 0;
    }
    memset(&src, 0, sizeof src);
    src.transfer_buffer = s_upload_arena;
    src.offset = at;
    src.pixels_per_row = pitch / 4u; src.rows_per_layer = h;
    memset(&dst, 0, sizeof dst);
    dst.texture = texture; dst.mip_level = level;
    dst.w = w; dst.h = h; dst.d = 1;
    SDL_UploadToGPUTexture(copy, &src, &dst, false);
    SDL_EndGPUCopyPass(copy);
    return 1;
}

/* Export and encode every dirty mip in one arena map and one copy pass. Apart
 * from avoiding a CPU-side RGBA allocation/copy, grouping is important for
 * the small levels: ungrouped, Venice manufactures about 204 transfer objects
 * per frame from only one real texture-memory download. */
/* Whether the levels queue_texture_mips last exported have texels the
 * game's alpha cuts away (alpha under half): a cut-out, such as a palm. */
int g_tex_cut;

int queue_texture_mips(SDL_GPUTexture *texture, int tmu,
                              uint32_t dirty_mips)
{
    const vgl_tmu_t *u = &vgl.tmu[tmu];
    SDL_GPUTextureTransferInfo src;
    SDL_GPUTextureRegion dst;
    SDL_GPUCopyPass *copy;
    Uint32 relative[VGL_MAX_LOD + 1] = { 0 };
    Uint32 pitches[VGL_MAX_LOD + 1] = { 0 };
    Uint32 total = 0, at;
    uint8_t *map;
    int lod;

    g_tex_cut = 0;
    for (lod = 0; lod <= VGL_MAX_LOD; lod++) {
        if (!(dirty_mips & (1u << lod)) || u->lod_off[lod] < 0)
            continue;
        total = align_up(total, GPU_UPLOAD_OFFSET_ALIGN);
        relative[lod] = total;
        pitches[lod] = align_up((Uint32)u->lod_w[lod] * 4u,
                                GPU_UPLOAD_ROW_ALIGN);
        total += pitches[lod] * u->lod_h[lod];
    }
    if (!total)
        return 1;
    end_pass();
    if (!command() || !reserve_upload(total, &at, &map))
        return 0;
    for (lod = 0; lod <= VGL_MAX_LOD; lod++) {
        if (!(dirty_mips & (1u << lod)) || u->lod_off[lod] < 0)
            continue;
        if (!vgl_tex_export_rgba(tmu, lod, map + at + relative[lod],
                                 pitches[lod])) {
            SDL_UnmapGPUTransferBuffer(device(), s_upload_arena);
            return 0;
        }
        if (vgl_cfg.rt) {
            const uint8_t *row = map + at + relative[lod];
            unsigned x, y;

            for (y = 0; y < (unsigned)u->lod_h[lod] && !g_tex_cut; y++, row += pitches[lod])
                for (x = 0; x < (unsigned)u->lod_w[lod]; x++)
                    if (row[x * 4 + 3] < 128) {
                        g_tex_cut = 1;
                        break;
                    }
        }
    }
    SDL_UnmapGPUTransferBuffer(device(), s_upload_arena);
    copy = SDL_BeginGPUCopyPass(s_cmd);
    if (!copy) {
        gpu_failed(GF_COPYPASS);
        return 0;
    }
    for (lod = 0; lod <= VGL_MAX_LOD; lod++) {
        unsigned w, h;
        if (!(dirty_mips & (1u << lod)) || u->lod_off[lod] < 0)
            continue;
        w = u->lod_w[lod]; h = u->lod_h[lod];
        memset(&src, 0, sizeof src);
        src.transfer_buffer = s_upload_arena;
        src.offset = at + relative[lod];
        src.pixels_per_row = pitches[lod] / 4u;
        src.rows_per_layer = h;
        memset(&dst, 0, sizeof dst);
        dst.texture = texture; dst.mip_level = (unsigned)lod;
        dst.w = w; dst.h = h; dst.d = 1;
        SDL_UploadToGPUTexture(copy, &src, &dst, false);
        s_tex_uploads++;
        s_tex_upload_bytes += (uint64_t)w * h * 4u;
    }
    SDL_EndGPUCopyPass(copy);
    return 1;
}

int vgl_gpu_preload(void)
{
    static const uint8_t white[4] = { 255, 255, 255, 255 };

    if (s_preload_tried)
        return s_ready;
    s_preload_tried = 1;
    QueryPerformanceFrequency(&s_clock_freq);
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        vgl_log(0, "gpu: SDL3 initialization failed: %s", SDL_GetError());
        return 0;
    }
    s_dev = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_DXBC, false, "direct3d12");
    if (!s_dev) {
        vgl_log(0, "gpu: SDL3 could not create a Direct3D 12 device: %s",
                SDL_GetError());
        goto done;
    }
#define VS SDL_GPU_SHADERSTAGE_VERTEX
#define PS SDL_GPU_SHADERSTAGE_FRAGMENT
    s_main_vs = make_shader(DXBC(main_vs), VS, 0, 2);
    s_main_ps = make_shader(DXBC(main_ps), PS, 2, 1);
    s_prop_vs = make_shader(DXBC(prop_vs), VS, 0, 2);
    s_prop_ps = make_shader(DXBC(prop_ps), PS, 1, 1);
    s_copy_vs = make_shader(DXBC(copy_vs), VS, 0, 1);
    s_overlay_ps = make_shader(DXBC(overlay_ps), PS, 1, 1);
    s_clear_ps = make_shader(DXBC(clear_ps), PS, 0, 1);
    s_depth_resolve_ps = make_shader(DXBC(depth_resolve_ps), PS, 1, 1);
    s_bezel_ps = make_shader(DXBC(bezel_ps), PS, 1, 0);
#undef VS
#undef PS
    if (!s_main_vs || !s_main_ps || !s_copy_vs || !s_overlay_ps || !s_clear_ps ||
        !s_depth_resolve_ps || !s_bezel_ps) {
        vgl_log(0, "gpu: SDL3 shader creation failed: %s", SDL_GetError());
        goto done;
    }
    s_overlay_pipe = fixed_pipeline(s_copy_vs, s_overlay_ps,
                                    SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, 0);
    s_clear_pipe = fixed_pipeline(s_copy_vs, s_clear_ps,
                                  SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, 1);
    s_depth_resolve_pipe = fixed_pipeline(s_copy_vs, s_depth_resolve_ps,
                                          SDL_GPU_TEXTUREFORMAT_R16_UNORM, 0);
    s_white = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                           SDL_GPU_TEXTUREUSAGE_SAMPLER, 1, 1, 1);
    if (!s_overlay_pipe || !s_clear_pipe || !s_depth_resolve_pipe || !s_white ||
        !upload_rgba(s_white, 0, 1, 1, white)) {
        vgl_log(0, "gpu: fixed resource creation failed: %s", SDL_GetError());
        goto done;
    }
    if (!layer_preload(s_overlay_ps))
        goto done;
    {
        s_gamma_ps = make_shader(DXBC(gamma_ps), SDL_GPU_SHADERSTAGE_FRAGMENT,
                                 2, 1);
        if (s_gamma_ps)
            s_gamma_pipe = layer_pipeline(s_gamma_ps, 0, 0, 1);
        s_gamma_lut = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                   SDL_GPU_TEXTUREUSAGE_SAMPLER, 256, 1, 1);
        if (!s_gamma_pipe || !s_gamma_lut) {
            vgl_log(0, "gpu: gamma pass creation failed: %s", SDL_GetError());
            goto done;
        }
    }
    /* [graphics] anti_aliasing, bloom and colour_grading: a missing pass
     * shows the scene without it. */
    s_aa_ps = make_shader(DXBC(aa_ps), SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    if (s_aa_ps)
        s_aa_pipe = layer_pipeline(s_aa_ps, 0, 0, 1);
    s_bloom_down_ps = make_shader(DXBC(bloom_down_ps),
                                  SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    s_bloom_blur_ps = make_shader(DXBC(bloom_blur_ps),
                                  SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    s_post_final_ps = make_shader(DXBC(post_final_ps),
                                  SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1);
    s_crt_ps = make_shader(DXBC(crt_ps), SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    if (s_bloom_down_ps)
        s_bloom_down_pipe = layer_pipeline(s_bloom_down_ps, 0, 0, 1);
    if (s_bloom_blur_ps)
        s_bloom_blur_pipe = layer_pipeline(s_bloom_blur_ps, 0, 0, 1);
    if (s_post_final_ps)
        s_post_final_pipe = layer_pipeline(s_post_final_ps, 0, 0, 1);
#define FX(name, n) \
    s_##name##_ps = make_shader(DXBC(name##_ps), SDL_GPU_SHADERSTAGE_FRAGMENT, \
                                n, 1); \
    if (s_##name##_ps) s_##name##_pipe = layer_pipeline(s_##name##_ps, 0, 0, 1)
    FX(ao, 1); FX(depth_fx, 2);
    /* [graphics] traced_shadows: the scene and depth, and the frame's
     * world as two storage buffers. */
    s_shadow_ps = make_shader_sb(DXBC(shadow_ps), SDL_GPU_SHADERSTAGE_FRAGMENT,
                                 2, 2, 1);
    /* The tracing and smoothing targets are half floats. */
    g_layer_format = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    if (s_shadow_ps)
        s_shadow_pipe = layer_pipeline(s_shadow_ps, 0, 0, 1);
    s_gi_ps = make_shader_sb(DXBC(gi_ps), SDL_GPU_SHADERSTAGE_FRAGMENT, 4, 2, 1);
    if (s_gi_ps)
        s_gi_pipe = layer_pipeline(s_gi_ps, 0, 0, 1);
    s_svgf_ps = make_shader(DXBC(svgf_ps), SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1);
    if (s_svgf_ps)
        s_svgf_pipe = layer_pipeline(s_svgf_ps, 0, 0, 1);
    g_layer_format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    if (!s_shadow_pipe)
        vgl_log(0, "gpu: the traced shadows' pass could not be made (%s)",
                SDL_GetError());
    s_shadow_apply_ps = make_shader(DXBC(shadow_apply_ps),
                                    SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
    if (s_shadow_apply_ps)
        s_shadow_apply_pipe = layer_pipeline(s_shadow_apply_ps, 0, 0, 1);
    if (!s_shadow_pipe)
        vgl_log(0, "gpu: the traced shadows' pass could not be made (%s)",
                SDL_GetError());
    FX(sky_mask, 2); FX(sun_find, 1); FX(shafts, 3); FX(speed_blur, 1);
#undef FX
    if (!s_aa_pipe || !s_bloom_down_pipe || !s_bloom_blur_pipe ||
        !s_post_final_pipe || !s_crt_ps || !s_ao_pipe || !s_depth_fx_pipe || !s_sky_mask_pipe || !s_sun_find_pipe ||
        !s_shafts_pipe || !s_speed_blur_pipe)
        vgl_log(0, "gpu: a post-processing pass could not be made (%s); the "
                   "picture is shown without it", SDL_GetError());
    s_ready = 1;
    vgl_log(0, "gpu: SDL %d.%d.%d, driver %s, D3D12/DXBC backend ready",
            SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_MICRO_VERSION,
            SDL_GetGPUDeviceDriver(device()));

done:
    return s_ready;
}

static void release_surface_resources(void)
{
    int i;
    submit();
    if (s_dev) SDL_WaitForGPUIdle(device());
    gpu_tex_release();
    if (s_upload_arena)
        SDL_ReleaseGPUTransferBuffer(device(), s_upload_arena);
    s_upload_arena = NULL;
    if (s_download)
        SDL_ReleaseGPUTransferBuffer(device(), s_download);
    s_download = NULL;
    s_upload_offset = 0;
    s_upload_cycle = s_upload_used = 0;
    for (i = 0; i < 2; i++) {
        if (s_color[i]) SDL_ReleaseGPUTexture(device(), s_color[i]);
        s_color[i] = NULL;
    }
    if (s_depth) SDL_ReleaseGPUTexture(device(), s_depth);
    if (s_native) SDL_ReleaseGPUTexture(device(), s_native);
    if (s_native_depth) SDL_ReleaseGPUTexture(device(), s_native_depth);
    if (s_lfb_tex) SDL_ReleaseGPUTexture(device(), s_lfb_tex);
    if (s_display) SDL_ReleaseGPUTexture(device(), s_display);
    s_depth = s_native = s_native_depth = s_lfb_tex = s_display = NULL;
    if (s_gamma_src) SDL_ReleaseGPUTexture(device(), s_gamma_src);
    s_gamma_src = NULL;
    post_release();
    layer_release_targets();
}

static int create_targets(int scale)
{
    SDL_GPUTransferBufferCreateInfo tci;
    unsigned usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET |
                     SDL_GPU_TEXTUREUSAGE_SAMPLER;
    s_iw = s_w * scale;
    s_ih = s_h * scale;
    s_color[0] = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                              usage, s_iw, s_ih, 1);
    s_color[1] = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                              usage, s_iw, s_ih, 1);
    /* Sampled as well as drawn into: a caller may lock the depth buffer. */
    s_depth = make_texture(SDL_GPU_TEXTUREFORMAT_D16_UNORM,
                           SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET |
                           SDL_GPU_TEXTUREUSAGE_SAMPLER,
                           s_iw, s_ih, 1);
    s_native = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                            usage, s_w, s_h, 1);
    s_native_depth = make_texture(SDL_GPU_TEXTUREFORMAT_R16_UNORM,
                                  SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
                                  s_w, s_h, 1);
    s_lfb_tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                             usage, s_w, s_h, 1);
    memset(&tci, 0, sizeof tci);
    tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    tci.size = (Uint32)((size_t)s_w * s_h * 4);   /* the wider of the two */
    s_download = SDL_CreateGPUTransferBuffer(device(), &tci);
    s_depth_dirty = 1;
    /* Anti-aliasing smooths the scene's edges, not the HUD's text: it needs
     * the 2D apart from the scene, which is what the layer is, so it uses
     * the layer at 1x too. */
    s_layered = scale > 1 || vgl_cfg.antialias || vgl_cfg.bloom ||
                vgl_cfg.grade || vgl_cfg.ao || vgl_cfg.shafts ||
                vgl_cfg.speed_blur || vgl_cfg.props > 0 || vgl_cfg.rt;
    /* The props are drawn at the scene's end, so over a HUD in the scene
     * they would be drawn over it: they keep the 2D apart too. */
    props_configure(vgl_cfg.props, vgl_cfg.prop_sizes);
    if (s_layered && !layer_create_targets())
        return 0;
    return s_color[0] && s_color[1] && s_depth && s_native &&
           s_native_depth && s_lfb_tex && s_download;
}

static int clear_initial_targets(void)
{
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device());
    int i;
    if (!cmd) return 0;
    for (i = 0; i < 2; i++) {
        SDL_GPUColorTargetInfo ct;
        SDL_GPUDepthStencilTargetInfo dt;
        SDL_GPURenderPass *pass;
        memset(&ct, 0, sizeof ct);
        memset(&dt, 0, sizeof dt);
        ct.texture = s_color[i]; ct.load_op = SDL_GPU_LOADOP_CLEAR;
        ct.store_op = SDL_GPU_STOREOP_STORE; ct.clear_color.a = 1.0f;
        dt.texture = s_depth; dt.load_op = SDL_GPU_LOADOP_CLEAR;
        dt.store_op = SDL_GPU_STOREOP_STORE;
        dt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        pass = SDL_BeginGPURenderPass(cmd, &ct, 1, &dt);
        if (!pass) {
            gpu_failed(GF_RENDERPASS);
            /* A command buffer is submitted or cancelled, never dropped. */
            SDL_CancelGPUCommandBuffer(cmd);
            return 0;
        }
        SDL_EndGPURenderPass(pass);
    }
    return submit_wait(cmd);
}

static void bezel_close(void)
{
    if (s_bezel_tex) SDL_ReleaseGPUTexture(device(), s_bezel_tex);
    if (s_bezel_pipe) SDL_ReleaseGPUGraphicsPipeline(device(), s_bezel_pipe);
    if (s_bezel_pic_pipe)
        SDL_ReleaseGPUGraphicsPipeline(device(), s_bezel_pic_pipe);
    s_bezel_tex = NULL;
    s_bezel_pipe = s_bezel_pic_pipe = NULL;
}

/* Is the art ready to be drawn this open? */
static int bezel_ready(void)
{
    return s_bezel_pipe && s_bezel_pic_pipe && s_bezel_tex && s_bezel_sampler;
}

/* A full-quad pipeline into the swapchain sampling tex0: `blend` lays a
 * premultiplied source over what is there (ONE / ONE_MINUS_SRC_ALPHA),
 * otherwise it replaces it. Colour only, so the swapchain stays opaque. */
static SDL_GPUGraphicsPipeline *swapchain_pipeline_ps(SDL_GPUShader *ps,
                                                      int blend)
{
    SDL_GPUColorTargetDescription color;
    SDL_GPUGraphicsPipelineCreateInfo ci;

    memset(&color, 0, sizeof color);
    memset(&ci, 0, sizeof ci);
    color.format = SDL_GetGPUSwapchainTextureFormat(device(), s_window);
    if (blend) {
        color.blend_state.enable_blend = true;
        color.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        color.blend_state.dst_color_blendfactor =
            SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        color.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        color.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        color.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        color.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    }
    color.blend_state.enable_color_write_mask = true;
    color.blend_state.color_write_mask = SDL_GPU_COLORCOMPONENT_R |
        SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B;
    ci.vertex_shader = s_copy_vs;
    ci.fragment_shader = ps;
    ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
    ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ci.target_info.color_target_descriptions = &color;
    ci.target_info.num_color_targets = 1;
    return SDL_CreateGPUGraphicsPipeline(device(), &ci);
}

static SDL_GPUGraphicsPipeline *swapchain_pipeline(int blend)
{
    return swapchain_pipeline_ps(s_bezel_ps, blend);
}

/* The filtered sampler the window's picture is drawn with. */
static SDL_GPUSampler *present_sampler(void)
{
    if (!s_bezel_sampler) {
        SDL_GPUSamplerCreateInfo si;

        memset(&si, 0, sizeof si);
        si.min_filter = SDL_GPU_FILTER_LINEAR;
        si.mag_filter = SDL_GPU_FILTER_LINEAR;
        si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
        si.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        si.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        si.min_lod = 0.0f;
        si.max_lod = (float)(VGL_BEZEL_LEVELS - 1);
        s_bezel_sampler = SDL_CreateGPUSampler(device(), &si);
    }
    return s_bezel_sampler;
}

/* [graphics] crt: its window pipeline, made at the first present, as the
 * swapchain's format is known only then. NULL when off or refused. */
static SDL_GPUGraphicsPipeline *crt_pipeline(void)
{
    if (!vgl_cfg.crt || !s_crt_ps || !s_window || s_lost)
        return NULL;
    if (!s_crt_tried) {
        s_crt_tried = 1;
        if (present_sampler())
            s_crt_pipe = swapchain_pipeline_ps(s_crt_ps, 0);
        if (!s_crt_pipe)
            vgl_log(0, "gpu: the CRT pass could not be made (%s); the picture "
                       "is shown without it", SDL_GetError());
    }
    return s_crt_pipe;
}

/* Upload the host's art, every mip level in one transfer and one copy pass,
 * and build the two swapchain pipelines. A failure costs the bezel, never the
 * picture, and is not reported to the device-loss detector: nothing here is a
 * frame's work, and a refused upload is not evidence about the device. */
static void bezel_open(void)
{
    SDL_GPUTextureCreateInfo tci2;
    SDL_GPUTransferBufferCreateInfo tci;
    SDL_GPUTransferBuffer *tb = NULL;
    SDL_GPUCommandBuffer *cmd;
    SDL_GPUCopyPass *copy;
    SDL_GPUFence *fence;
    Uint32 offset[VGL_BEZEL_LEVELS], pitch[VGL_BEZEL_LEVELS], total = 0;
    uint8_t *map;
    int k, y, ok;

    bezel_close();
    if (!vgl_bezel.levels || !s_window || s_lost)
        return;
    present_sampler();
    s_bezel_pipe = swapchain_pipeline(1);
    s_bezel_pic_pipe = swapchain_pipeline(0);
    memset(&tci2, 0, sizeof tci2);
    tci2.type = SDL_GPU_TEXTURETYPE_2D;
    tci2.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    tci2.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    tci2.width = (Uint32)vgl_bezel.w[0];
    tci2.height = (Uint32)vgl_bezel.h[0];
    tci2.layer_count_or_depth = 1;
    tci2.num_levels = (Uint32)vgl_bezel.levels;
    tci2.sample_count = SDL_GPU_SAMPLECOUNT_1;
    s_bezel_tex = SDL_CreateGPUTexture(device(), &tci2);
    if (!s_bezel_sampler || !s_bezel_pipe || !s_bezel_pic_pipe || !s_bezel_tex)
        goto fail;

    for (k = 0; k < vgl_bezel.levels; k++) {
        pitch[k] = align_up((Uint32)vgl_bezel.w[k] * 4u, GPU_UPLOAD_ROW_ALIGN);
        offset[k] = align_up(total, GPU_UPLOAD_OFFSET_ALIGN);
        total = offset[k] + pitch[k] * (Uint32)vgl_bezel.h[k];
    }
    memset(&tci, 0, sizeof tci);
    tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tci.size = total;
    tb = SDL_CreateGPUTransferBuffer(device(), &tci);
    if (!tb) goto fail;
    map = (uint8_t *)SDL_MapGPUTransferBuffer(device(), tb, false);
    if (!map) goto fail;
    for (k = 0; k < vgl_bezel.levels; k++)
        for (y = 0; y < vgl_bezel.h[k]; y++)
            memcpy(map + offset[k] + (size_t)y * pitch[k],
                   vgl_bezel.px[k] + (size_t)y * vgl_bezel.w[k] * 4,
                   (size_t)vgl_bezel.w[k] * 4);
    SDL_UnmapGPUTransferBuffer(device(), tb);
    cmd = SDL_AcquireGPUCommandBuffer(device());
    if (!cmd) goto fail;
    copy = SDL_BeginGPUCopyPass(cmd);
    if (!copy) {
        SDL_CancelGPUCommandBuffer(cmd);
        goto fail;
    }
    for (k = 0; k < vgl_bezel.levels; k++) {
        SDL_GPUTextureTransferInfo src;
        SDL_GPUTextureRegion dst;
        memset(&src, 0, sizeof src);
        src.transfer_buffer = tb;
        src.offset = offset[k];
        src.pixels_per_row = pitch[k] / 4u;
        src.rows_per_layer = (Uint32)vgl_bezel.h[k];
        memset(&dst, 0, sizeof dst);
        dst.texture = s_bezel_tex; dst.mip_level = (Uint32)k;
        dst.w = (Uint32)vgl_bezel.w[k]; dst.h = (Uint32)vgl_bezel.h[k]; dst.d = 1;
        SDL_UploadToGPUTexture(copy, &src, &dst, false);
    }
    SDL_EndGPUCopyPass(copy);
    fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (!fence) goto fail;
    ok = SDL_WaitForGPUFences(device(), true, &fence, 1);
    SDL_ReleaseGPUFence(device(), fence);
    if (!ok) goto fail;
    SDL_ReleaseGPUTransferBuffer(device(), tb);
    vgl_log(0, "gpu: bezel art uploaded, %dx%d, %d levels, %.1f MiB",
            vgl_bezel.w[0], vgl_bezel.h[0], vgl_bezel.levels,
            total / (1024.0 * 1024.0));
    return;

fail:
    vgl_log(0, "gpu: the bezel could not be set up (%s); the picture is "
               "presented without it", SDL_GetError());
    if (tb) SDL_ReleaseGPUTransferBuffer(device(), tb);
    bezel_close();
}

/* One quad of `src` across `r` of a cw x ch swapchain image. `r` may pass
 * the image's edges: the rasteriser clips it, so the mapping stays exact. */
static void swapchain_quad(SDL_GPURenderPass *pass, SDL_GPUGraphicsPipeline *pipe,
                           SDL_GPUTexture *src, Uint32 cw, Uint32 ch,
                           const vgl_rect_t *r)
{
    SDL_GPUTextureSamplerBinding bind;
    float vd[10][4];

    SDL_BindGPUGraphicsPipeline(pass, pipe);
    bind.texture = src;
    bind.sampler = s_bezel_sampler;
    SDL_BindGPUFragmentSamplers(pass, 0, &bind, 1);
    memset(vd, 0, sizeof vd);
    vd[0][0] = (float)r->x / (float)cw;
    vd[0][1] = (float)r->y / (float)ch;
    vd[0][2] = (float)(r->x + r->w) / (float)cw;
    vd[0][3] = (float)(r->y + r->h) / (float)ch;
    SDL_PushGPUVertexUniformData(s_cmd, 0, vd, sizeof vd);
    if (pipe == s_crt_pipe && pipe) {
        ps_data_t ps;
        float fh = (float)r->h, fw = (float)r->w;

        memset(&ps, 0, sizeof ps);
        ps.u[0][0] = (unsigned)vgl_cfg.crt;
        ps.u[0][1] = (unsigned)s_rh;
        memcpy(&ps.u[0][2], &fh, 4);
        memcpy(&ps.u[0][3], &fw, 4);
        SDL_PushGPUFragmentUniformData(s_cmd, 0, &ps, sizeof ps);
    }
    SDL_DrawGPUPrimitives(pass, 4, 1, 0, 0);
}

/* Under a bezel: clear, the picture across `pic` (it may pass the edges when
 * it covers the hole), then the art over it across `canvas`. One pass. */
static void bezel_present(SDL_GPUTexture *swap, Uint32 cw, Uint32 ch,
                          const vgl_rect_t *pic, const vgl_rect_t *canvas)
{
    SDL_GPUColorTargetInfo ct;
    SDL_GPURenderPass *pass;

    if (!cw || !ch)
        return;
    memset(&ct, 0, sizeof ct);
    ct.texture = swap;
    ct.load_op = SDL_GPU_LOADOP_CLEAR;
    ct.clear_color.a = 1.0f;
    ct.store_op = SDL_GPU_STOREOP_STORE;
    pass = gpu_fault_injected_at(GF_RENDERPASS)
               ? NULL : SDL_BeginGPURenderPass(s_cmd, &ct, 1, NULL);
    if (!pass) {
        gpu_failed(GF_RENDERPASS);
        return;
    }
    if (pic->w > 0 && pic->h > 0)
        swapchain_quad(pass, crt_pipeline() ? s_crt_pipe : s_bezel_pic_pipe,
                       s_display, cw, ch, pic);
    swapchain_quad(pass, s_bezel_pipe, s_bezel_tex, cw, ch, canvas);
    SDL_EndGPURenderPass(pass);
}

/* No bezel, [graphics] crt on: the picture across `pic` through the tube. */
static void crt_present(SDL_GPUTexture *swap, Uint32 cw, Uint32 ch,
                        const vgl_rect_t *pic)
{
    SDL_GPUColorTargetInfo ct;
    SDL_GPURenderPass *pass;

    if (!cw || !ch || pic->w <= 0 || pic->h <= 0)
        return;
    memset(&ct, 0, sizeof ct);
    ct.texture = swap;
    ct.load_op = SDL_GPU_LOADOP_CLEAR;
    ct.clear_color.a = 1.0f;
    ct.store_op = SDL_GPU_STOREOP_STORE;
    pass = gpu_fault_injected_at(GF_RENDERPASS)
               ? NULL : SDL_BeginGPURenderPass(s_cmd, &ct, 1, NULL);
    if (!pass) {
        gpu_failed(GF_RENDERPASS);
        return;
    }
    swapchain_quad(pass, s_crt_pipe, s_display, cw, ch, pic);
    SDL_EndGPURenderPass(pass);
}

static int create_window(void *caller_window, int window_scale)
{
    int cw = s_rw * window_scale, ch = s_rh * window_scale;

    if (caller_window && IsWindow((HWND)caller_window)) {
        SDL_PropertiesID p = SDL_CreateProperties();
        if (p) {
            SDL_SetPointerProperty(p, SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER,
                                   caller_window);
            s_window = SDL_CreateWindowWithProperties(p);
            SDL_DestroyProperties(p);
        }
    }
    if (!s_window)
        s_window = SDL_CreateWindow("VCThunder", cw, ch, 0);
    if (!s_window) {
        vgl_log(0, "gpu: SDL window creation failed: %s", SDL_GetError());
        return 0;
    }
    s_hwnd = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(s_window),
                                           SDL_PROP_WINDOW_WIN32_HWND_POINTER,
                                           NULL);
    {
        char title[96];
        vgl_window_title(title, sizeof title, 0.0);   /* no frame rate yet */
        SDL_SetWindowTitle(s_window, title);
    }
    if (!SDL_ClaimWindowForGPUDevice(device(), s_window)) {
        vgl_log(0, "gpu: SDL swapchain claim failed: %s", SDL_GetError());
        return 0;
    }
    /* A claimed swapchain defaults to VSYNC, which waits on the display and
     * can make the games miss their own deadline. Two modes never wait:
     * mailbox, which shows the newest picture at the retrace and so never
     * tears, and immediate, which tears on a fixed-refresh display but is
     * what lets a variable-refresh one follow the game. `vsync = auto` is a
     * promise not to tear, so it takes mailbox or else VSYNC; `off` prefers
     * immediate, then mailbox, then VSYNC. */
    {
        typedef struct {
            SDL_GPUPresentMode mode;
            const char *name;
        } swap_mode_t;
        static const swap_mode_t k_auto[] = {
            { SDL_GPU_PRESENTMODE_MAILBOX,   "mailbox" },
        }, k_off[] = {
            { SDL_GPU_PRESENTMODE_IMMEDIATE, "immediate" },
            { SDL_GPU_PRESENTMODE_MAILBOX,   "mailbox" },
        };
        int off = strcmp(vgl_cfg.vsync, "off") == 0;
        const swap_mode_t *modes = off ? k_off : k_auto;
        size_t i, n = off ? sizeof k_off / sizeof k_off[0]
                          : sizeof k_auto / sizeof k_auto[0];
        char why[160] = "not supported";

        s_swap_mode = "vsync";
        for (i = 0; i < n; i++) {
            if (!SDL_WindowSupportsGPUPresentMode(device(), s_window,
                                                  modes[i].mode))
                continue;
            if (SDL_SetGPUSwapchainParameters(device(), s_window,
                    SDL_GPU_SWAPCHAINCOMPOSITION_SDR, modes[i].mode)) {
                s_swap_mode = modes[i].name;
                break;
            }
            snprintf(why, sizeof why, "%s refused: %s", modes[i].name,
                     SDL_GetError());
        }
        if (i == n)
            vgl_log(0, "gpu: WARNING no present mode that never waits%s (%s); "
                    "presenting with vsync, which can slow the game",
                    off ? "" : " or tears", why);
        else if (i)
            vgl_log(0, "gpu: vsync = %s, but its present mode is not "
                    "available; using %s", vgl_cfg.vsync, s_swap_mode);
    }
    /* Bounds nothing: settle_frame() finishes every submission before the
     * next is recorded, so one frame is in flight whatever this says. Three
     * is what the settle was measured with, and the only reason it stays. Do
     * not read one here as an alternative to the settle: one frame in flight
     * with no settle hung 2 replays of 2. */
    SDL_SetGPUAllowedFramesInFlight(device(), 3);
    SDL_ShowWindow(s_window);
    return 1;
}

static int recreate_display(void)
{
    unsigned usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET |
                     SDL_GPU_TEXTUREUSAGE_SAMPLER;
    SDL_GPUTexture *next;
    if (!s_present && !vgl_cfg.display_dump[0]) return 1;
    submit();
    next = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, usage,
                        s_rw * s_scale, s_rh * s_scale, 1);
    if (!next) {
        vgl_log(0, "gpu: cannot allocate %dx%d display texture: %s",
                s_rw * s_scale, s_rh * s_scale, SDL_GetError());
        return 0;
    }
    if (s_display) {
        SDL_WaitForGPUIdle(device());
        SDL_ReleaseGPUTexture(device(), s_display);
    }
    s_display = next;
    if (s_gamma_src) {
        SDL_WaitForGPUIdle(device());
        SDL_ReleaseGPUTexture(device(), s_gamma_src);
        s_gamma_src = NULL;
    }
    if (s_post[0] || s_bloom_tex[0] || s_ao_tex[0] || s_shaft_tex[0] ||
        s_sun_tex) {
        SDL_WaitForGPUIdle(device());
        post_release();
    }
    return 1;
}

int vgl_gpu_open(void *caller_window, int w, int h, int raster_w, int raster_h,
                 int render_scale, int window_scale, int refresh_hz, int present)
{
    int scale;

    if (!s_ready || s_open) return 0;
    s_w = w; s_h = h; s_present = present;
    s_quit_posted = 0;
    s_fault_at = vgl_cfg.fault_device;
    s_fault_pass_only = _stricmp(vgl_cfg.fault_site, "renderpass") == 0;
    if (s_fault_at)
        vgl_log(0, "gpu: FAULT INJECTION is armed from frame %llu: %s. This is "
                   "what a hung device looks like from here",
                (unsigned long long)s_fault_at,
                s_fault_pass_only
                    ? "every RENDER PASS fails and nothing else does, so "
                      "command buffers and presentation keep working and only "
                      "the picture stops; the case the detector was blind to"
                    : "every command buffer, texture and render pass fails");
    s_refresh_hz = refresh_hz > 0 ? refresh_hz : 60;
    s_rx = 0; s_ry = 0;
    /* Already clamped to the surface by vgl_refresh_geometry(); the guards
     * stay because this is the only place that knows the two must agree, and
     * a zero here would size a texture. */
    s_rw = raster_w > 0 && raster_w <= w ? raster_w : w;
    s_rh = raster_h > 0 && raster_h <= h ? raster_h : h;
    s_vx0 = s_rx; s_vy0 = s_ry;
    s_vx1 = s_rx + s_rw; s_vy1 = s_ry + s_rh;
    /* Before the retry loop, not after it: release_surface_resources() below
     * calls submit(), which calls flush_batch(), and a batch left over from a
     * previous open would be encoded against textures this open has not made
     * yet. Close already drains it, so this has never fired; the ordering
     * should not depend on that. */
    memset(&s_batch, 0, sizeof s_batch);
    memset(&s_draw_state, 0, sizeof s_draw_state);
    layer_configure();
    s_texmag_catmull = !strcmp(vgl_cfg.texmag, "catmull_rom");
    scale = render_scale;
    while (scale >= 1) {
        if (create_targets(scale)) break;
        release_surface_resources();
        vgl_log(0, "gpu: %dx internal targets unavailable; trying %dx",
                scale, scale - 1);
        scale--;
    }
    if (scale < 1) return 0;
    s_scale = scale;
    if (!clear_initial_targets()) {
        release_surface_resources();
        return 0;
    }
    if (present && !create_window(caller_window, window_scale)) {
        release_surface_resources();
        if (s_window) SDL_DestroyWindow(s_window);
        s_window = NULL;
        return 0;
    }
    if (!recreate_display()) {
        release_surface_resources();
        return 0;
    }
    if (present)
        bezel_open();
    memset(s_dirty, 0, sizeof s_dirty);
    layer_forget();
    s_pass_pipe = NULL;
    s_pass_bind_valid = s_pass_scissor_valid = s_surface_pushed = 0;
    s_tex_uploads = s_tex_upload_bytes = 0;
    s_lfb_uploads = s_lfb_syncs = s_fence_waits = s_frame_waits = 0;
    s_draw_batches = s_batched_triangles = 0;
    s_tex_lookups = s_tex_probes = 0;
    s_submissions = 0;
    s_report_batches = s_report_triangles = s_report_lookups = 0;
    s_report_submissions = s_report_uploads = s_report_upload_bytes = 0;
    s_frame_index = 0;
    s_open = 1;
    QueryPerformanceCounter(&s_fps_start);
    s_next_present = s_fps_start;
    s_fps_frames = 0;
    vgl_log(0, "gpu: SDL3 %s, internal target %dx%d (%dx), native LFB %dx%d, %s%s",
            SDL_GetGPUDeviceDriver(device()), s_iw, s_ih, s_scale, s_w, s_h,
            present ? s_swap_mode : "headless", present ? " swapchain" : "");
    if (s_scale > 1)
        vgl_log(0, "gpu: 2D layer magnified by %s, 3D textures by %s",
                vgl_cfg.upscale_2d, vgl_cfg.texmag);
    vgl_log(0, "gpu: material lighting %s", vgl_cfg.material ? "on" : "off");
    vgl_log(0, "gpu: anti-aliasing %s, ambient occlusion %d, speed blur %d, "
               "bloom %d, sun shafts %d, colour grading %d, crt %d",
            vgl_cfg.antialias ? "on" : "off", vgl_cfg.ao, vgl_cfg.speed_blur,
            vgl_cfg.bloom, vgl_cfg.shafts, vgl_cfg.grade, vgl_cfg.crt);
    vgl_log(0, "gpu: 3D textures filtered %s",
            vgl_cfg.anisotropy > 1 ? "anisotropically" : "at Glide's own level");
    if (vgl_cfg.anisotropy > 1)
        vgl_log(0, "gpu: anisotropy %dx", vgl_cfg.anisotropy);
    return 1;
}

void vgl_gpu_close(void)
{
    if (!s_open) return;
    vgl_log(0, "gpu: uploads %llu texture levels / %.2f MiB, %llu LFB; "
            "%llu LFB readbacks, %llu blocking fence waits, %llu frames "
            "waited for the GPU; %llu triangles "
            "in %llu draw batches; %llu texture lookups / %llu hash probes",
            (unsigned long long)s_tex_uploads,
            (double)s_tex_upload_bytes / (1024.0 * 1024.0),
            (unsigned long long)s_lfb_uploads,
            (unsigned long long)s_lfb_syncs,
            (unsigned long long)s_fence_waits,
            (unsigned long long)s_frame_waits,
            (unsigned long long)s_batched_triangles,
            (unsigned long long)s_draw_batches,
            (unsigned long long)s_tex_lookups,
            (unsigned long long)s_tex_probes);
    release_surface_resources();
    bezel_close();
    if (s_window) {
        SDL_ReleaseWindowFromGPUDevice(device(), s_window);
        SDL_DestroyWindow(s_window);
    }
    s_window = NULL; s_hwnd = NULL;
    s_open = s_present = 0;
}

void vgl_gpu_set_raster(int x, int y, int w, int h,
                        int valid_x0, int valid_y0,
                        int valid_x1, int valid_y1)
{
    int changed = w != s_rw || h != s_rh;
    valid_x0 -= x; valid_x1 -= x;
    valid_y0 -= y; valid_y1 -= y;
    if (valid_x0 < 0) valid_x0 = 0;
    if (valid_y0 < 0) valid_y0 = 0;
    if (valid_x1 > w) valid_x1 = w;
    if (valid_y1 > h) valid_y1 = h;
    s_rx = x; s_ry = y; s_rw = w; s_rh = h;
    s_vx0 = valid_x0; s_vy0 = valid_y0;
    s_vx1 = valid_x1; s_vy1 = valid_y1;
    if (s_open && changed)
        recreate_display();
}

static uint64_t pipeline_key(int layer)
{
    uint64_t k = (uint64_t)(layer != 0) << 14;
    k |= (uint64_t)(vgl.depth_mode != VGL_DEPTH_DISABLE);
    k |= (uint64_t)(vgl.depth_func & 7) << 1;
    k |= (uint64_t)(vgl.depth_mask != 0) << 4;
    k |= (uint64_t)(vgl.blend_rgb_src & 15) << 5;
    k |= (uint64_t)(vgl.blend_rgb_dst & 15) << 9;
    k |= (uint64_t)(vgl.color_mask_rgb != 0) << 13;
    return k;
}

/* `layer` is the variant that draws into a 2D layer: the game's colour blend,
 * and coverage accumulated in alpha by ONE / the game's destination factor,
 * so the layer stays premultiplied (layerable() says which blends allow it). */
static SDL_GPUGraphicsPipeline *pipeline_for(int layer)
{
    uint64_t key = pipeline_key(layer);
    SDL_GPUColorTargetDescription color;
    SDL_GPUGraphicsPipelineCreateInfo ci;
    SDL_GPUGraphicsPipeline *p;
    SDL_GPUDevice *dev;
    int i, slot = -1;
    LARGE_INTEGER begin, end;

    for (i = 0; i < GPU_PIPE_CACHE; i++) {
        if (s_pipe_cache[i].used && s_pipe_cache[i].key == key)
            return s_pipe_cache[i].pipeline;
        if (!s_pipe_cache[i].used && slot < 0) slot = i;
    }
    if (slot < 0) {
        /* Capped, because this returns the same answer on every draw-state
         * change for the rest of the run. It is also worth saying what it
         * COSTS: pipeline_for() returning NULL makes vgl_gpu_draw_triangle
         * drop the primitive, so from here the picture stops changing. That is
         * not the device's fault and does not vote on the loss verdict, so
         * this line is the only warning there will be. */
        VGL_LOG_CAPPED(3, "gpu: graphics pipeline cache exhausted (%d entries)"
                          "; no further primitive will be drawn",
                       GPU_PIPE_CACHE);
        return NULL;
    }
    memset(&color, 0, sizeof color);
    memset(&ci, 0, sizeof ci);
    color.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    color.blend_state.src_color_blendfactor = blend_factor(vgl.blend_rgb_src);
    color.blend_state.dst_color_blendfactor = blend_factor(vgl.blend_rgb_dst);
    color.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
    color.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    color.blend_state.dst_alpha_blendfactor = layer
        ? blend_factor(vgl.blend_rgb_dst) : SDL_GPU_BLENDFACTOR_ZERO;
    color.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    color.blend_state.enable_blend = layer ||
        !(vgl.blend_rgb_src == VGL_BLEND_ONE &&
          vgl.blend_rgb_dst == VGL_BLEND_ZERO);
    color.blend_state.enable_color_write_mask = true;
    color.blend_state.color_write_mask = !vgl.color_mask_rgb ? 0 :
        SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G |
        SDL_GPU_COLORCOMPONENT_B | (layer ? SDL_GPU_COLORCOMPONENT_A : 0);
    ci.vertex_shader = s_main_vs; ci.fragment_shader = s_main_ps;
    ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ci.depth_stencil_state.compare_op = compare_op(vgl.depth_func);
    ci.depth_stencil_state.enable_depth_test =
        vgl.depth_mode != VGL_DEPTH_DISABLE;
    ci.depth_stencil_state.enable_depth_write =
        vgl.depth_mode != VGL_DEPTH_DISABLE && vgl.depth_mask;
    ci.target_info.color_target_descriptions = &color;
    ci.target_info.num_color_targets = 1;
    ci.target_info.has_depth_stencil_target = true;
    ci.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    dev = device();     /* outside the timing: a frame wait is not creation */
    QueryPerformanceCounter(&begin);
    p = SDL_CreateGPUGraphicsPipeline(dev, &ci);
    QueryPerformanceCounter(&end);
    if (!p) {
        /* Report the failure before any timing line, so a refused pipeline
         * is never logged as `created`. */
        gpu_failed(GF_PIPELINE);
        return NULL;
    }
    vgl_log(0, "gpu: pipeline key 0x%llx created at frame %llu in %.3f ms",
            (unsigned long long)key, (unsigned long long)s_frame_index,
            elapsed_ms(begin, end));
    s_pipe_cache[slot].used = 1;
    s_pipe_cache[slot].key = key;
    s_pipe_cache[slot].pipeline = p;
    return p;
}

static SDL_GPURenderPass *draw_pass_for(int buffer, int clip_x0, int clip_y0,
                                        int clip_x1, int clip_y1)
{
    SDL_GPUColorTargetInfo ct;
    SDL_GPUDepthStencilTargetInfo dt;
    SDL_Rect scissor;
    if (s_pass && s_pass_buffer != buffer)
        end_pass();
    if (!s_pass) {
        if (!command()) return NULL;
        memset(&ct, 0, sizeof ct); memset(&dt, 0, sizeof dt);
        ct.texture = s_color[buffer];
        ct.load_op = SDL_GPU_LOADOP_LOAD; ct.store_op = SDL_GPU_STOREOP_STORE;
        dt.texture = s_depth;
        dt.load_op = SDL_GPU_LOADOP_LOAD; dt.store_op = SDL_GPU_STOREOP_STORE;
        dt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        s_pass = gpu_fault_injected_at(GF_RENDERPASS)
                     ? NULL : SDL_BeginGPURenderPass(s_cmd, &ct, 1, &dt);
        if (!s_pass) {
            gpu_failed(GF_RENDERPASS);
            return NULL;
        }
        s_pass_buffer = buffer;
        s_pass_pipe = NULL;
        s_pass_bind_valid = 0;
        s_pass_scissor_valid = 0;
    }
    scissor.x = clip_x0 * s_scale;
    scissor.y = clip_y0 * s_scale;
    scissor.w = (clip_x1 - clip_x0) * s_scale;
    scissor.h = (clip_y1 - clip_y0) * s_scale;
    if (!s_pass_scissor_valid ||
        memcmp(&s_pass_scissor, &scissor, sizeof scissor) != 0) {
        SDL_SetGPUScissor(s_pass, &scissor);
        s_pass_scissor = scissor;
        s_pass_scissor_valid = 1;
    }
    return s_pass;
}

static SDL_GPURenderPass *draw_pass(void)
{
    return draw_pass_for(vgl.draw_buffer, vgl.clip_x0, vgl.clip_y0,
                         vgl.clip_x1, vgl.clip_y1);
}

static void texture_uniform(ps_data_t *ps, int tmu, int base)
{
    const vgl_tmu_t *u = &vgl.tmu[tmu];
    unsigned mask = 0;
    int lod;
    for (lod = 0; lod <= VGL_MAX_LOD; lod++)
        if (u->lod_off[lod] >= 0) mask |= 1u << lod;
    ps->u[base + 0][0] = u->valid;
    ps->u[base + 0][1] = mask;
    ps->u[base + 0][2] = (unsigned)u->large_lod;
    ps->u[base + 0][3] = (unsigned)u->small_lod;
    ps->u[base + 1][0] = (unsigned)u->even_odd;
    ps->u[base + 1][1] = (unsigned)u->mipmap_mode;
    ps->u[base + 1][2] = u->lod_w[0];
    ps->u[base + 1][3] = u->lod_h[0];
    ps->u[base + 2][0] = fbits(u->lod_bias);
    /* Above 1x a bilinear texture may be magnified by Catmull-Rom instead.
     * Never under a chroma key: the key is an exact colour, and a resampled
     * neighbourhood both invents near-key colours and lands on the key. */
    ps->u[base + 2][1] = s_scale > 1 && s_texmag_catmull && !s_texmag_vanilla &&
                         u->mag_filter != VGL_TEXFILTER_POINT &&
                         !vgl.chroma_mode;
    /* An HD replacement: how much larger, and the level it replaces. */
    {
        int large = 0;
        ps->u[base + 2][2] = (unsigned)texture_hd(tmu, &large);
        ps->u[base + 2][3] = (unsigned)large;
    }
}

/* [graphics] water_effects: the seconds since the first frame, wrapped
 * before a float loses its fractions. A draw state carries it, so each
 * frame starts with fresh ones (prepare_display). */
/* [graphics] water_effects: the host's read-only view of the game's camera
 * (Hydro's _Xfm_aStack element 0: 24 floats, the world-to-camera rotation
 * at 12..20 row by row, the position at 21..23) and its projection scale in
 * Glide pixels (_Viewport_zscreen). NULL when the title gave none. Read as
 * each draw state is filled, so as the frame's own camera. */
static const float *s_cam_src, *s_zscreen_src;
static float s_w_scale = 1.0f;

/* w_scale: world units per unit of the w the title hands Glide (Hydro's w
 * is its camera distance times about 5.46). */
void __stdcall vglCameraSource(const float *cam, const float *zscreen,
                               float w_scale)
{
    s_cam_src = cam;
    s_zscreen_src = zscreen;
    s_w_scale = w_scale > 0.0f ? w_scale : 1.0f;
    vgl_log(0, "water: camera at %p, projection scale at %p, w scale %.4f",
            (const void *)cam, (const void *)zscreen, (double)s_w_scale);
}

/* Diagnostic, while the water is being placed: on two frames in each 60,
 * the camera and the water's corners as drawn (Glide x, y and w). */
/* The camera the frame was drawn with, kept from its draws: after them the
 * game's own may already be another -- an in-between picture's camera is
 * the blend of two ticks', and the game's state is put back to the tick's
 * when the picture is done -- and what is drawn after the scene (the
 * props, the shadow pass) must see the world as the scene did. */
static float s_cam_snap[24];
static int s_cam_snap_ok;

static void cam_snapshot(void)
{
    if (s_cam_src) {
        memcpy(s_cam_snap, s_cam_src, sizeof s_cam_snap);
        s_cam_snap_ok = 1;
    }
}

static const float *cam_of_frame(void)
{
    return s_cam_snap_ok ? s_cam_snap : s_cam_src;
}

/* The projection's focal length in Glide pixels: the game's own where the
 * host has shown it, else a guess. */
static float water_focal(void)
{
    float z = s_zscreen_src ? *s_zscreen_src : 0.0f;

    return z > 1.0f && z < 100000.0f ? z : (float)s_rh * 0.9f;
}

/* [graphics] water_effects: the seconds since the first frame, wrapped
 * before a float loses its fractions. A draw state carries it, so each
 * frame starts with fresh ones (prepare_display). */
static float water_clock(void)
{
    static LARGE_INTEGER t0, hz;
    LARGE_INTEGER now;

    QueryPerformanceCounter(&now);
    if (!hz.QuadPart) {
        QueryPerformanceFrequency(&hz);
        t0 = now;
    }
    return (float)fmod((double)(now.QuadPart - t0.QuadPart) /
                       (double)hz.QuadPart, 3600.0);
}

/* ---- [graphics] glowing_lights ------------------------------------------
 * Surfaces of the emissive class (the host names them: boost flames and
 * pickups, ramps, turn signs, checkpoint buoys, lava) light what is around
 * them. Each frame their triangles, rebuilt in the world, are gathered
 * into lights by place, each the colour of its own texels where they are
 * drawn (the host hands those over: vglSetEmissive); the next frame's
 * surfaces are lit by the brightest 16 near the camera (pd[24..55]). */
#define EMIT_TEX     128
#define EMIT_CELLS   512
#define EMIT_LIGHTS  16
#define EMIT_CELL    60.0f
#define EMIT_REACH   2500.0f

/* tint: the texture's own colour, its coloured texels counting most, so
 * a boost flame's white-hot core does not wash its light out. */
typedef struct { uint64_t key; int w, h; const uint8_t *px; float tint[3]; } emit_tex_t;
static emit_tex_t s_emit_tex[EMIT_TEX];
static int s_nemit_tex;

typedef struct { int ix, iy, iz; double w, p[3], c[3]; } emit_cell_t;
static emit_cell_t s_emit_cell[EMIT_CELLS];
static int s_nemit_cell;

static float s_light[EMIT_LIGHTS][8];   /* x y z radius, r g b, 0          */
static int s_nlight;

void __stdcall vglSetEmissive(uint32_t key_lo, uint32_t key_hi, int w, int h,
                              const void *rgba)
{
    uint64_t key = (uint64_t)key_hi << 32 | key_lo;
    uint8_t *px;
    int i;

    if (!key || w <= 0 || h <= 0 || w > 1024 || h > 1024 || !rgba ||
        s_nemit_tex >= EMIT_TEX)
        return;
    for (i = 0; i < s_nemit_tex; i++)
        if (s_emit_tex[i].key == key)
            return;
    if (!(px = (uint8_t *)malloc((size_t)w * h * 4)))
        return;
    memcpy(px, rgba, (size_t)w * h * 4);
    {
        double sum[3] = { 0, 0, 0 }, ws = 0.0, plain[3] = { 0, 0, 0 }, wp = 0.0;
        int k;

        for (i = 0; i < w * h; i++) {
            double r = px[i * 4] / 255.0, g = px[i * 4 + 1] / 255.0,
                   b = px[i * 4 + 2] / 255.0, a = px[i * 4 + 3] / 255.0;
            double mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
            double mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
            double sat = mx > 0.0 ? (mx - mn) / mx : 0.0;
            double l = (0.299 * r + 0.587 * g + 0.114 * b) * a;
            double wt = l * sat * sat;

            sum[0] += r * wt; sum[1] += g * wt; sum[2] += b * wt; ws += wt;
            plain[0] += r * l; plain[1] += g * l; plain[2] += b * l; wp += l;
        }
        for (k = 0; k < 3; k++)
            s_emit_tex[s_nemit_tex].tint[k] =
                ws > 1e-3 ? (float)(sum[k] / ws)
                          : wp > 0.0 ? (float)(plain[k] / wp) : 1.0f;
    }
    s_emit_tex[s_nemit_tex].key = key;
    s_emit_tex[s_nemit_tex].w = w;
    s_emit_tex[s_nemit_tex].h = h;
    s_emit_tex[s_nemit_tex].px = px;
    s_nemit_tex++;
}

static const emit_tex_t *emit_tex_for(uint64_t key)
{
    int i;

    for (i = 0; key && i < s_nemit_tex; i++)
        if (s_emit_tex[i].key == key)
            return &s_emit_tex[i];
    return NULL;
}

/* An emissive triangle: its light, by its world place, area and colour. */
static void emit_tri(const float *const v[3], const ps_data_t *ps)
{
    const float *c = s_cam_src;
    int unit = vgl.tmu[0].c_func == VGL_CF_SCALE_OTHER ? 1 : 0;
    const emit_tex_t *t = emit_tex_for(texture_class_key(unit));
    const vgl_tmu_t *u = &vgl.tmu[unit];
    float f = water_focal(), P[3][3], e1[3], e2[3], n[3], area, rgb[3] = { 0 };
    float cx = (float)s_rx + (float)s_rw * 0.5f;
    float cy = (float)s_ry + (float)s_rh * 0.5f, lum, wsum = 0.0f;
    int i, k, cell, ix, iy, iz;

    (void)ps;
    if (!t || !c || u->lod_w[0] <= 0 || u->lod_h[0] <= 0)
        return;
    for (i = 0; i < 3; i++) {
        float w = v[i][8] > 0.0f ? 1.0f / v[i][8] : 0.0f;
        float y = vgl.origin_lower_left ? (float)vgl.h - v[i][1] : v[i][1];
        float cv[3];

        if (w <= 0.0f)
            return;
        cv[0] = (v[i][0] - cx) * (w / f) * s_w_scale;
        cv[1] = -(y - cy) * (w / f) * s_w_scale;
        cv[2] = w * s_w_scale;
        for (k = 0; k < 3; k++)
            P[i][k] = c[21 + k] + cv[0] * c[12 + k] + cv[1] * c[15 + k] +
                      cv[2] * c[18 + k];
    }
    /* Its colour: the texels under its corners and middle, the bright ones
     * counting most. */
    for (i = 0; i < 4; i++) {
        float s0 = 0.0f, t0 = 0.0f, uu, vv, r, g, b, l;
        int x, y, j;

        for (j = 0; j < 3; j++) {
            int sj = i < 3 ? (j == i) : 1;
            float wv = v[j][8] > 0.0f ? 1.0f / v[j][8] : 0.0f;
            float sw = unit ? v[j][12] : v[j][9], tw = unit ? v[j][13] : v[j][10];

            if (sj) {
                s0 += sw * wv;
                t0 += tw * wv;
            }
        }
        if (i == 3) { s0 /= 3.0f; t0 /= 3.0f; }
        uu = s0 / (float)u->lod_w[0];
        vv = t0 / (float)u->lod_h[0];
        uu -= floorf(uu); vv -= floorf(vv);
        x = (int)(uu * (float)t->w); y = (int)(vv * (float)t->h);
        if (x >= t->w) x = t->w - 1;
        if (y >= t->h) y = t->h - 1;
        r = t->px[(y * t->w + x) * 4 + 0] / 255.0f;
        g = t->px[(y * t->w + x) * 4 + 1] / 255.0f;
        b = t->px[(y * t->w + x) * 4 + 2] / 255.0f;
        l = (0.299f * r + 0.587f * g + 0.114f * b) *
            (t->px[(y * t->w + x) * 4 + 3] / 255.0f);
        l = l * l;
        /* The light's colour is the texture's own; where it is drawn says
         * only how much (a white texel is as bright, not as white). */
        (void)r; (void)g; (void)b;
        rgb[0] += t->tint[0] * l; rgb[1] += t->tint[1] * l;
        rgb[2] += t->tint[2] * l;
        wsum += l;
    }
    if (wsum < 0.04f)
        return;                         /* the dark parts give no light   */
    lum = wsum / 4.0f;
    for (k = 0; k < 3; k++) {
        e1[k] = P[1][k] - P[0][k];
        e2[k] = P[2][k] - P[0][k];
    }
    n[0] = e1[1] * e2[2] - e1[2] * e2[1];
    n[1] = e1[2] * e2[0] - e1[0] * e2[2];
    n[2] = e1[0] * e2[1] - e1[1] * e2[0];
    area = 0.5f * sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(area > 0.0f) || area > 1.0e6f)
        return;
    ix = (int)floorf((P[0][0] + P[1][0] + P[2][0]) / 3.0f / EMIT_CELL);
    iy = (int)floorf((P[0][1] + P[1][1] + P[2][1]) / 3.0f / EMIT_CELL);
    iz = (int)floorf((P[0][2] + P[1][2] + P[2][2]) / 3.0f / EMIT_CELL);
    for (cell = 0; cell < s_nemit_cell; cell++)
        if (s_emit_cell[cell].ix == ix && s_emit_cell[cell].iy == iy &&
            s_emit_cell[cell].iz == iz)
            break;
    if (cell == s_nemit_cell) {
        if (s_nemit_cell >= EMIT_CELLS)
            return;
        memset(&s_emit_cell[cell], 0, sizeof s_emit_cell[cell]);
        s_emit_cell[cell].ix = ix; s_emit_cell[cell].iy = iy;
        s_emit_cell[cell].iz = iz;
        s_nemit_cell++;
    }
    {
        double w = (double)area * lum;
        emit_cell_t *e = &s_emit_cell[cell];

        e->w += w;
        for (k = 0; k < 3; k++) {
            e->p[k] += w * (P[0][k] + P[1][k] + P[2][k]) / 3.0;
            e->c[k] += w * rgb[k] / wsum;
        }
    }
}

/* At the frame's end: its cells merged into lights, the strongest near the
 * camera kept for the next frame. */
static void emit_frame(void)
{
    int i, j, k;

    s_nlight = 0;
    if (!s_cam_src) {
        s_nemit_cell = 0;
        return;
    }
    /* Strongest first; each absorbs the weaker within 150 units. */
    for (i = 0; i < s_nemit_cell; i++)
        for (j = i + 1; j < s_nemit_cell; j++)
            if (s_emit_cell[j].w > s_emit_cell[i].w) {
                emit_cell_t t = s_emit_cell[i];
                s_emit_cell[i] = s_emit_cell[j];
                s_emit_cell[j] = t;
            }
    for (i = 0; i < s_nemit_cell; i++) {
        emit_cell_t *a = &s_emit_cell[i];

        if (a->w <= 0.0)
            continue;
        for (j = i + 1; j < s_nemit_cell; j++) {
            emit_cell_t *b = &s_emit_cell[j];
            double d2 = 0.0;

            if (b->w <= 0.0)
                continue;
            for (k = 0; k < 3; k++) {
                double d = a->p[k] / a->w - b->p[k] / b->w;
                d2 += d * d;
            }
            if (d2 < 150.0 * 150.0) {
                a->w += b->w;
                for (k = 0; k < 3; k++) {
                    a->p[k] += b->p[k];
                    a->c[k] += b->c[k];
                }
                b->w = 0.0;
            }
        }
    }
    for (i = 0; i < s_nemit_cell && s_nlight < EMIT_LIGHTS; i++) {
        emit_cell_t *a = &s_emit_cell[i];
        float p[3], col[3], mx, inten, d2 = 0.0f;

        if (a->w <= 0.0)
            continue;
        for (k = 0; k < 3; k++) {
            float d;

            p[k] = (float)(a->p[k] / a->w);
            col[k] = (float)(a->c[k] / a->w);
            d = p[k] - s_cam_src[21 + k];
            d2 += d * d;
        }
        if (d2 > EMIT_REACH * EMIT_REACH)
            continue;
        mx = fmaxf(col[0], fmaxf(col[1], col[2]));
        if (!(mx > 0.0f))
            continue;
        inten = sqrtf((float)a->w) / 25.0f;
        if (inten < 0.25f) inten = 0.25f;
        if (inten > 3.0f) inten = 3.0f;
        for (k = 0; k < 3; k++) {
            s_light[s_nlight][k] = p[k];
            /* [graphics] light_strength: 100% is twice the light it
             * began with. */
            s_light[s_nlight][4 + k] = col[k] / mx * inten * 2.0f *
                                       (float)vgl_cfg.light_strength / 100.0f;
        }
        /* [graphics] light_radius: how far it reaches, as a share. */
        s_light[s_nlight][3] = (90.0f + 70.0f * inten) *
                               (float)vgl_cfg.light_radius / 100.0f;
        s_light[s_nlight][7] = 0.0f;
        s_nlight++;
    }
    s_nemit_cell = 0;
}

/* The sun's direction in the world: from the game's own sun where its lens
 * flare has shown it lately, and kept from then while it is out of sight,
 * so a turning camera does not swing it; from above and to one side before
 * it has been seen at all. Lifted to at least 14 degrees up. */
static void sun_world(float L[3])
{
    static float kept[3] = { 0.38f, 0.82f, 0.43f };
    const float *c = cam_of_frame();
    float ln;
    int i;

    if (c && s_sun_seen && s_sun_frame + 4 >= s_frame_index) {
        float f = water_focal();
        float lx = (s_sun_u - 0.5f) * (float)s_rw / f;
        float ly = (s_sun_v - 0.5f) * (float)s_rh / f;

        for (i = 0; i < 3; i++)
            L[i] = lx * c[12 + i] - ly * c[15 + i] + c[18 + i];
        ln = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
        /* Settled over many sightings: the flare's place wobbles a pixel
         * or two, and the shadows would wobble with it. */
        if (ln > 0.0f) {
            static int have;
            float a = have ? 0.03f : 1.0f, m;

            have = 1;
            for (i = 0; i < 3; i++)
                kept[i] = kept[i] * (1.0f - a) + (L[i] / ln) * a;
            m = sqrtf(kept[0] * kept[0] + kept[1] * kept[1] + kept[2] * kept[2]);
            for (i = 0; i < 3; i++)
                kept[i] /= m;
        }
    }
    for (i = 0; i < 3; i++)
        L[i] = kept[i];
    if (L[1] < 0.25f) {
        L[1] = 0.25f;
        ln = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
        for (i = 0; i < 3; i++)
            L[i] /= ln;
    }
}

/* [graphics] traced_shadows: a solid 3D triangle, back in the world, for
 * the frame's hierarchy. */
static void rt_tri(const float *const v[3])
{
    const float *c = s_cam_src;
    float f = water_focal(), P[3][3];
    float cx = (float)s_rx + (float)s_rw * 0.5f;
    float cy = (float)s_ry + (float)s_rh * 0.5f;
    int i, k;

    for (i = 0; i < 3; i++) {
        float w = v[i][8] > 0.0f ? 1.0f / v[i][8] : 0.0f;
        float y = vgl.origin_lower_left ? (float)vgl.h - v[i][1] : v[i][1];
        float cv[3];

        if (w <= 0.0f || w * s_w_scale > 4500.0f)
            return;
        cv[0] = (v[i][0] - cx) * (w / f) * s_w_scale;
        cv[1] = -(y - cy) * (w / f) * s_w_scale;
        cv[2] = w * s_w_scale;
        for (k = 0; k < 3; k++)
            P[i][k] = c[21 + k] + cv[0] * c[12 + k] + cv[1] * c[15 + k] +
                      cv[2] * c[18 + k];
    }
    rt_add(P);
}

static void fill_ps(ps_data_t *ps, int need_tex, int need_tmu1)
{
    int i;
    memset(ps, 0, sizeof *ps);
    ps->u[0][0] = need_tex; ps->u[0][1] = need_tmu1;
    ps->u[0][2] = vgl.itrgb_lighting ? (unsigned)vgl_opt.itrgb : 0;
    ps->u[0][3] = (unsigned)vgl_opt.lodfrac;
    ps->u[1][0] = (unsigned)(vgl_opt.lodf + 1);
    ps->u[1][1] = (unsigned)vgl.alpha_func;
    ps->u[1][2] = (unsigned)vgl.alpha_ref;
    ps->u[1][3] = vgl.alpha_func != VGL_CMP_ALWAYS;
    ps->u[2][0] = vgl.cc.func; ps->u[2][1] = vgl.cc.factor;
    ps->u[2][2] = vgl.cc.local; ps->u[2][3] = vgl.cc.other;
    ps->u[3][0] = vgl.cc.invert; ps->u[3][1] = vgl.ac.func;
    ps->u[3][2] = vgl.ac.factor; ps->u[3][3] = vgl.ac.local;
    ps->u[4][0] = vgl.ac.other; ps->u[4][1] = vgl.ac.invert;
    ps->u[4][2] = vgl.tmu[0].c_func; ps->u[4][3] = vgl.tmu[0].c_factor;
    ps->u[5][0] = vgl.tmu[0].a_func; ps->u[5][1] = vgl.tmu[0].a_factor;
    ps->u[5][2] = vgl.tmu[0].c_invert; ps->u[5][3] = vgl.tmu[0].a_invert;
    ps->u[6][0] = vgl.constant_color; ps->u[6][1] = vgl.chroma_mode;
    ps->u[6][2] = vgl.chroma_value;
    ps->u[6][3] = (vgl.fog_mode & 7) == 2;
    ps->u[7][0] = vgl.fog_color;
    ps->u[7][1] = (unsigned)vgl.depth_bias;
    ps->u[7][2] = (unsigned)vgl_opt.lodclamp;
    ps->u[7][3] = (unsigned)vgl_opt.lodgrad;
    ps->u[18][0] = (unsigned)vgl_opt.forcelod;
    {
        uint32_t bits;

        memcpy(&bits, &vgl_cfg.fog_scale, sizeof bits);
        ps->u[18][1] = bits;            /* raster.c's fog_scale, as asfloat */
    }
    ps->u[18][2] = vgl.blend_rgb_src == VGL_BLEND_ONE &&
                   vgl.blend_rgb_dst == VGL_BLEND_ZERO;
    /* [graphics] anisotropy: 1 keeps Glide's LOD exactly; FORCELOD, a
     * diagnostic, wants the levels it names. */
    ps->u[18][3] = vgl_opt.forcelod ? 1u : (unsigned)vgl_cfg.anisotropy;
    /* [graphics] material_lighting: the picture's centre and focal length
     * in target pixels, and the light: toward the game's sun where it has
     * shown one, else from above and behind the camera. */
    if ((vgl_cfg.material || vgl_cfg.water || vgl_cfg.lights || vgl_cfg.rt) &&
        need_tex) {
        float cx = (float)((s_rx * 2 + s_rw) * s_scale) * 0.5f;
        float cy = (float)((s_ry * 2 + s_rh) * s_scale) * 0.5f;
        float f = water_focal() * (float)s_scale, lx, ly, lz, n;
        unsigned behind = 0;

        if (s_sun_seen) {
            lx = ((float)s_rx + s_sun_u * (float)s_rw) * (float)s_scale - cx;
            ly = ((float)s_ry + s_sun_v * (float)s_rh) * (float)s_scale - cy;
            lx /= f; ly /= f; lz = 1.0f;
        } else {
            lx = 0.3f; ly = -0.85f; lz = -0.45f;
            behind = 1;
        }
        n = sqrtf(lx * lx + ly * ly + lz * lz);
        lx /= n; ly /= n;
        ps->u[19][0] = ((unsigned)cx & 0x3fffu) |
                       (((unsigned)cy & 0x1fffu) << 14) | (behind << 27);
        memcpy(&ps->u[19][1], &f, 4);
        memcpy(&ps->u[19][2], &lx, 4);
        memcpy(&ps->u[19][3], &ly, 4);
    }
    /* Unit 0's material class, and F10's view of it. */
    if (need_tex) {
        /* The unit whose texels the draw shows: unit 1's when unit 0 only
         * passes it on (Hydro's boats and spray draw so, with unit 0 still
         * holding the last track texture), none when unit 0 makes zero. */
        int c = vgl.tmu[0].c_func, cls;

        if (c == VGL_CF_ZERO)
            cls = 0;
        else if (c == VGL_CF_SCALE_OTHER)
            cls = need_tmu1 ? texture_class(1) : 0;
        else
            cls = texture_class(0);
        ps->u[19][0] |= (unsigned)(cls & 7) << 28;
    }
    /* pd[20]: .x the seconds the water's motion has run (asfloat); .y bit 0
     * water effects, bit 1 material lighting. */
    {
        float t = water_clock();

        memcpy(&ps->u[20][0], &t, 4);
        ps->u[20][1] = (vgl_cfg.water ? 1u : 0u) |
                       (vgl_cfg.material ? 2u : 0u) |
                       /* It writes depth: a surface, not spray or smoke. */
                       (vgl.depth_mask && vgl.depth_mode != VGL_DEPTH_DISABLE
                        ? 64u : 0u);
        if ((vgl_cfg.water || vgl_cfg.lights || vgl_cfg.rt) && need_tex &&
            s_cam_src) {
            cam_snapshot();
            int r;

            for (r = 0; r < 3; r++) {
                memcpy(&ps->u[21 + r][0], s_cam_src + 12 + r * 3, 12);
                memcpy(&ps->u[21 + r][3], s_cam_src + 21 + r, 4);
            }
            memcpy(&ps->u[20][2], &s_w_scale, 4);
            /* [graphics] water_red, _green, _blue, _clarity: a byte each. */
            ps->u[20][3] = (unsigned)vgl_cfg.water_look[0] |
                           (unsigned)vgl_cfg.water_look[1] << 8 |
                           (unsigned)vgl_cfg.water_look[2] << 16 |
                           (unsigned)vgl_cfg.water_look[3] << 24;
            ps->u[20][1] |= 4u;
            /* [graphics] traced_shadows: sunlight in place of the game's
             * shading, from the sun in the world (pd[56]). */
            if (vgl_cfg.rt) {
                float L[3];

                sun_world(L);
                memcpy(&ps->u[56][0], L, 12);
                ps->u[20][1] |= 16u;
                /* Solid: it writes depth (Hydro blends even its solid
                 * ground, so the blend cannot say). */
                if (vgl.depth_mask && vgl.depth_mode != VGL_DEPTH_DISABLE)
                    ps->u[20][1] |= 32u;
            }
            /* [graphics] glowing_lights: the last frame's lights. */
            if (vgl_cfg.lights) {
                int l;

                ps->u[20][1] |= 8u | ((unsigned)s_nlight << 8);
                for (l = 0; l < s_nlight; l++) {
                    memcpy(&ps->u[24 + l * 2][0], &s_light[l][0], 16);
                    memcpy(&ps->u[25 + l * 2][0], &s_light[l][4], 16);
                }
            }
        }
    }
    if (s_class_view)
        ps->u[19][0] |= 0x80000000u;
    texture_uniform(ps, 0, 8); texture_uniform(ps, 1, 11);
    for (i = 0; i < 64; i++)
        ps->u[14 + i / 16][(i / 4) & 3] |=
            (uint32_t)vgl.fog_table[i] << ((i & 3) * 8);
}

/* A batch is ~25 KB, nearly all of it vertex space a short run never fills. */
void flush_batch(void)
{
    SDL_GPURenderPass *pass;
    float surface[4] = { (float)s_iw, (float)s_ih, 0.0f, 0.0f };
    unsigned triangles = s_batch.triangles;

    if (!triangles)
        return;
    if (s_batch.is2d) {
        run_add(&s_batch);
        s_batch.triangles = 0;
        return;
    }
    pass = draw_pass_for(s_batch.buffer,
                         s_batch.clip_x0, s_batch.clip_y0,
                         s_batch.clip_x1, s_batch.clip_y1);
    if (pass) {
        if (s_pass_pipe != s_batch.pipe) {
            SDL_BindGPUGraphicsPipeline(pass, s_batch.pipe);
            s_pass_pipe = s_batch.pipe;
        }
        if (!s_pass_bind_valid ||
            memcmp(s_pass_bind, s_batch.bind, sizeof s_pass_bind) != 0) {
            SDL_BindGPUFragmentSamplers(pass, 0, s_batch.bind, 2);
            memcpy(s_pass_bind, s_batch.bind, sizeof s_pass_bind);
            s_pass_bind_valid = 1;
        }
        SDL_PushGPUVertexUniformData(
            s_cmd, 0, s_batch.vertex,
            (Uint32)((size_t)triangles * 12 * sizeof s_batch.vertex[0]));
        if (!s_surface_pushed) {
            SDL_PushGPUVertexUniformData(s_cmd, 1, surface, sizeof surface);
            s_surface_pushed = 1;
        }
        SDL_PushGPUFragmentUniformData(s_cmd, 0,
                                       &s_batch.ps, sizeof s_batch.ps);
        SDL_DrawGPUPrimitives(pass, triangles * 3, 1, 0, 0);
        s_draw_batches++;
        s_batched_triangles += triangles;
    }
    s_batch.triangles = 0;
}

/* A primitive cannot tile when all recovered LOD-0 coordinates remain inside
 * the texture rectangle. Degenerate inputs conservatively retain tiling. */
static int tri_no_tile(const float *const v[3], int tmu, const ps_data_t *ps)
{
    unsigned base = tmu == 0 ? 8u : 11u;
    float w = (float)ps->u[base + 1][2], h = (float)ps->u[base + 1][3];
    int so = tmu == 0 ? 9 : 12, i;

    if (!(w > 0.0f) || !(h > 0.0f))
        return 0;
    for (i = 0; i < 3; i++) {
        float oow = v[i][8], inv, s, t;

        if (!(oow > 0.0f))
            return 0;
        inv = 1.0f / oow;
        s = v[i][so] * inv;
        t = v[i][so + 1] * inv;
        if (!(s >= 0.0f) || !(s <= w) || !(t >= 0.0f) || !(t <= h))
            return 0;
    }
    return 1;
}

/* Glide puts a centre exactly on a horizontal edge inside for the edge with
 * the lower device y; D3D's top-left rule does the opposite once a lower-left
 * origin is flipped. Only a horizontal edge can tie over a whole row, so a
 * triangle with one lying exactly on a sample centre is moved down one step of
 * the rasteriser's 1/256 snap, and every other triangle is left alone. */
static float tie_nudge(const float *const v[3], int scale)
{
    int i;

    for (i = 0; i < 3; i++) {
        const float y = v[i][1], other = v[(i + 1) % 3][1];
        float sy, frac;

        if (y != other)
            continue;
        sy = (vgl.h - y) * scale;
        frac = sy - (float)(int)sy;
        if (frac == 0.5f || frac == -0.5f)
            return 1.0f / 256.0f;
    }
    return 0.0f;
}

/* The nudge is for coverage only. Every interpolant is a screen-linear plane
 * (w = 1), so adding its y-gradient times the nudge to all three vertices puts
 * each sample back on the value it had. */
static void tie_compensate(float vd[12][4], float nudge)
{
    static const unsigned char slot[9][2] = {
        { 0, 2 }, { 0, 3 }, { 1, 0 }, { 1, 1 }, { 1, 2 }, { 1, 3 },
        { 2, 0 }, { 2, 1 }, { 2, 2 }
    };
    double x1 = (double)vd[4][0] - vd[0][0], y1 = (double)vd[4][1] - vd[0][1];
    double x2 = (double)vd[8][0] - vd[0][0], y2 = (double)vd[8][1] - vd[0][1];
    double det = x1 * y2 - x2 * y1;
    int k, i;

    if (det == 0.0)
        return;
    for (k = 0; k < 9; k++) {
        int r = slot[k][0], c = slot[k][1];
        double a0 = vd[r][c], a1 = vd[4 + r][c], a2 = vd[8 + r][c];
        double dy = (x1 * (a2 - a0) - x2 * (a1 - a0)) / det * nudge;

        for (i = 0; i < 3; i++)
            vd[i * 4 + r][c] = (float)(vd[i * 4 + r][c] + dy);
    }
}

/* One triangle's vertex vectors for a target `scale` times the surface. */
static void build_vertices(float vd[12][4], const float *const v[3],
                           const ps_data_t *ps, int scale)
{
    float nudge = vgl.origin_lower_left ? tie_nudge(v, scale) : 0.0f;
    int i;

    memset(vd, 0, sizeof(float) * 12 * 4);
    for (i = 0; i < 3; i++) {
        vd[i * 4 + 0][0] = v[i][0] * scale;
        vd[i * 4 + 0][1] = vgl.origin_lower_left
            ? (vgl.h - v[i][1]) * scale + nudge
            : v[i][1] * scale;
        vd[i * 4 + 0][2] = v[i][3]; vd[i * 4 + 0][3] = v[i][4];
        vd[i * 4 + 1][0] = v[i][5]; vd[i * 4 + 1][1] = v[i][7];
        vd[i * 4 + 1][2] = v[i][8]; vd[i * 4 + 1][3] = v[i][9];
        vd[i * 4 + 2][0] = v[i][10]; vd[i * 4 + 2][1] = v[i][12];
        vd[i * 4 + 2][2] = v[i][13];
        vd[i * 4 + 3][0] = ubits(ps->u[6][0]);
        vd[i * 4 + 3][1] = ubits(ps->u[1][2]);
        vd[i * 4 + 3][2] = ubits(ps->u[7][1]);
    }
    if (nudge != 0.0f)
        tie_compensate(vd, nudge);
}

/* F9 in the host: [graphics] material_lighting on or off, from the next
 * draw state on. */
/* F10 in the host: every 3D surface tinted by its material class. */
void __stdcall vglMaterialView(int on)
{
    s_class_view = on != 0;
    s_draw_state.valid = 0;
}

/* F12 in the host: every enhancement off, the game as it draws itself
 * (at the render scale and aspect it started with, which cannot change as
 * it runs); F12 again puts back what was on. */
void __stdcall vglVanilla(int on)
{
    static vgl_config_t saved;

    on = on != 0;
    if (on == g_vanilla)
        return;
    flush_batch();
    if (on) {
        saved = vgl_cfg;
        vgl_cfg.antialias = vgl_cfg.bloom = vgl_cfg.grade = vgl_cfg.crt = 0;
        vgl_cfg.ao = vgl_cfg.shafts = vgl_cfg.speed_blur = 0;
        vgl_cfg.material = vgl_cfg.water = vgl_cfg.lights = vgl_cfg.rt = 0;
        vgl_cfg.anisotropy = 1;
        vgl_cfg.fog_scale = 1.0f;
    } else {
        vgl_cfg.antialias = saved.antialias;
        vgl_cfg.bloom = saved.bloom;
        vgl_cfg.grade = saved.grade;
        vgl_cfg.crt = saved.crt;
        vgl_cfg.ao = saved.ao;
        vgl_cfg.shafts = saved.shafts;
        vgl_cfg.speed_blur = saved.speed_blur;
        vgl_cfg.material = saved.material;
        vgl_cfg.water = saved.water;
        vgl_cfg.lights = saved.lights;
        vgl_cfg.rt = saved.rt;
        vgl_cfg.anisotropy = saved.anisotropy;
        vgl_cfg.fog_scale = saved.fog_scale;
        /* The traced light starts again rather than from a picture long
         * gone; and the lights are gathered afresh. */
        s_shadow_have = 0;
        s_nlight = 0;
        rt_forget();
    }
    g_vanilla = on;
    s_texmag_vanilla = on;
    texture_hd_refresh();
    s_draw_state.valid = 0;
    vgl_log(0, "gpu: F12: %s", on ? "vanilla, every enhancement off"
                                  : "enhancements back on");
}

/* The host's in-game menu (F11): one enhancement's value, as it runs. The
 * ids are the host's (src/tweak_menu.c). 1 when it shows at once; 0 when
 * it needs a restart (what draws through the layer, when the game began
 * without it). */
enum {
    OPT_BLOOM, OPT_GRADE, OPT_CRT, OPT_AO, OPT_SHAFTS, OPT_SPEED_BLUR,
    OPT_MATERIAL, OPT_WATER, OPT_WATER_RED, OPT_WATER_GREEN, OPT_WATER_BLUE,
    OPT_WATER_CLARITY, OPT_PROPS, OPT_PROP_SIZE0, OPT_PROP_SIZE7 = OPT_PROP_SIZE0 + 7,
    OPT_LIGHTS, OPT_RT, OPT_ANISOTROPY, OPT_FOG, OPT_AA, OPT_LIGHT_STRENGTH,
    OPT_RT_AMBIENT, OPT_LIGHT_RADIUS
};

int __stdcall vglSetOption(int id, int v)
{
    int layer = id == OPT_BLOOM || id == OPT_GRADE || id == OPT_AO ||
                id == OPT_SHAFTS || id == OPT_SPEED_BLUR || id == OPT_PROPS ||
                (id >= OPT_PROP_SIZE0 && id <= OPT_PROP_SIZE7) ||
                id == OPT_RT || id == OPT_AA;

    if (layer && !s_layered)
        return 0;
    flush_batch();
    switch (id) {
    case OPT_BLOOM: vgl_cfg.bloom = v < 0 ? 0 : v > 3 ? 3 : v; break;
    case OPT_GRADE: vgl_cfg.grade = v < 0 ? 0 : v > 3 ? 3 : v; break;
    case OPT_CRT: vgl_cfg.crt = v < 0 ? 0 : v > 2 ? 2 : v; break;
    case OPT_AO: vgl_cfg.ao = v != 0; break;
    case OPT_SHAFTS: vgl_cfg.shafts = v < 0 ? 0 : v > 2 ? 2 : v; break;
    case OPT_SPEED_BLUR: vgl_cfg.speed_blur = v < 0 ? 0 : v > 3 ? 3 : v; break;
    case OPT_MATERIAL: vgl_cfg.material = v != 0; break;
    case OPT_WATER: vgl_cfg.water = v != 0; break;
    case OPT_WATER_RED: case OPT_WATER_GREEN: case OPT_WATER_BLUE:
    case OPT_WATER_CLARITY:
        vgl_cfg.water_look[id - OPT_WATER_RED] = v < 25 ? 25 : v > 250 ? 250 : v;
        break;
    case OPT_PROPS:
        vgl_cfg.props = v < 0 ? 0 : v > 200 ? 200 : v;
        props_configure(vgl_cfg.props, vgl_cfg.prop_sizes);
        break;
    case OPT_LIGHTS:
        vgl_cfg.lights = v != 0;
        s_nlight = 0;
        break;
    case OPT_RT:
        if ((v != 0) != (vgl_cfg.rt != 0)) {
            vgl_cfg.rt = v != 0;
            s_shadow_have = 0;
            rt_forget();
            /* Which textures are cut out is learned as they load. */
            texture_hd_refresh();
        }
        break;
    case OPT_ANISOTROPY: vgl_cfg.anisotropy = v < 1 ? 1 : v > 16 ? 16 : v; break;
    case OPT_FOG:
        vgl_cfg.fog_distance = v < 100 ? 100 : v > 300 ? 300 : v;
        vgl_cfg.fog_scale = (float)vgl_cfg.fog_distance / 100.0f;
        break;
    case OPT_AA: vgl_cfg.antialias = v != 0; break;
    case OPT_RT_AMBIENT:
        vgl_cfg.rt_ambient = v < 0 ? 0 : v > 300 ? 300 : v;
        break;
    case OPT_LIGHT_RADIUS:
        vgl_cfg.light_radius = v < 25 ? 25 : v > 300 ? 300 : v;
        break;
    case OPT_LIGHT_STRENGTH:
        vgl_cfg.light_strength = v < 0 ? 0 : v > 300 ? 300 : v;
        break;
    default:
        if (id >= OPT_PROP_SIZE0 && id <= OPT_PROP_SIZE7) {
            int k = id - OPT_PROP_SIZE0, lo = (k & 1) ? 0 : 25,
                hi = (k & 1) ? 90 : 300;

            vgl_cfg.prop_sizes[k] = v < lo ? lo : v > hi ? hi : v;
            props_resize(vgl_cfg.prop_sizes);
            break;
        }
        return 0;
    }
    s_draw_state.valid = 0;
    return 1;
}

/* The in-game menu's picture, premultiplied RGBA, laid over the window's
 * top left as it is presented; w 0 takes it away. */
static uint8_t *s_menu_px;
static size_t s_menu_cap;
static int s_menu_w, s_menu_h, s_menu_dirty, s_menu_tex_w, s_menu_tex_h;
static SDL_GPUTexture *s_menu_tex;
static SDL_GPUGraphicsPipeline *s_menu_pipe;

void __stdcall vglMenuImage(int w, int h, const void *rgba)
{
    if (w <= 0 || h <= 0 || !rgba || w > 4096 || h > 4096) {
        s_menu_w = s_menu_h = 0;
        return;
    }
    if ((size_t)w * h * 4 > s_menu_cap) {
        uint8_t *n = (uint8_t *)realloc(s_menu_px, (size_t)w * h * 4);

        if (!n)
            return;
        s_menu_px = n;
        s_menu_cap = (size_t)w * h * 4;
    }
    memcpy(s_menu_px, rgba, (size_t)w * h * 4);
    s_menu_w = w;
    s_menu_h = h;
    s_menu_dirty = 1;
}

static void menu_upload(void)
{
    if (!s_menu_w || !s_menu_dirty || s_lost)
        return;
    if (s_menu_tex && (s_menu_tex_w != s_menu_w || s_menu_tex_h != s_menu_h)) {
        SDL_ReleaseGPUTexture(device(), s_menu_tex);
        s_menu_tex = NULL;
    }
    if (!s_menu_tex) {
        s_menu_tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                  SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                  (unsigned)s_menu_w, (unsigned)s_menu_h, 1);
        if (!s_menu_tex)
            return;
        s_menu_tex_w = s_menu_w;
        s_menu_tex_h = s_menu_h;
    }
    if (queue_rgba(s_menu_tex, 0, (unsigned)s_menu_w, (unsigned)s_menu_h,
                   s_menu_px))
        s_menu_dirty = 0;
}

static void menu_present(SDL_GPUTexture *swap, Uint32 cw, Uint32 ch)
{
    SDL_GPUColorTargetInfo ct;
    SDL_GPURenderPass *pass;
    vgl_rect_t r;
    int s;

    if (!s_menu_w || !s_menu_tex || s_menu_dirty || !cw || !ch)
        return;
    if (!s_menu_pipe && present_sampler())
        s_menu_pipe = swapchain_pipeline(1);
    if (!s_menu_pipe)
        return;
    s = (int)ch / 1100 + 1;
    r.x = 28 * s;
    r.y = 28 * s;
    r.w = s_menu_w * s;
    r.h = s_menu_h * s;
    memset(&ct, 0, sizeof ct);
    ct.texture = swap;
    ct.load_op = SDL_GPU_LOADOP_LOAD;
    ct.store_op = SDL_GPU_STOREOP_STORE;
    pass = SDL_BeginGPURenderPass(s_cmd, &ct, 1, NULL);
    if (!pass)
        return;
    swapchain_quad(pass, s_menu_pipe, s_menu_tex, cw, ch, &r);
    SDL_EndGPURenderPass(pass);
}

/* A picture laid over the game's own: premultiplied RGBA of pw x ph,
 * placed at x, y, w, h in pixels of the game's visible raster, scaled
 * with the picture wherever the layout puts it. w 0 takes it away. For the host's
 * additions to a game screen (hydro_tracks.c's BONUS row). */
static uint8_t *s_pict_px;
static size_t s_pict_cap;
static int s_pict_w, s_pict_h, s_pict_dirty, s_pict_tex_w, s_pict_tex_h;
static int s_pict_at[4];
static SDL_GPUTexture *s_pict_tex;

void __stdcall vglPictureImage(int x, int y, int w, int h, int pw, int ph,
                               const void *rgba)
{
    if (w <= 0 || h <= 0 || pw <= 0 || ph <= 0 || !rgba || pw > 4096 ||
        ph > 4096) {
        s_pict_w = s_pict_h = 0;
        return;
    }
    if ((size_t)pw * ph * 4 > s_pict_cap) {
        uint8_t *n = (uint8_t *)realloc(s_pict_px, (size_t)pw * ph * 4);

        if (!n)
            return;
        s_pict_px = n;
        s_pict_cap = (size_t)pw * ph * 4;
    }
    memcpy(s_pict_px, rgba, (size_t)pw * ph * 4);
    s_pict_w = pw;
    s_pict_h = ph;
    s_pict_at[0] = x;
    s_pict_at[1] = y;
    s_pict_at[2] = w;
    s_pict_at[3] = h;
    s_pict_dirty = 1;
}

static void pict_upload(void)
{
    if (!s_pict_w || !s_pict_dirty || s_lost)
        return;
    if (s_pict_tex && (s_pict_tex_w != s_pict_w || s_pict_tex_h != s_pict_h)) {
        SDL_ReleaseGPUTexture(device(), s_pict_tex);
        s_pict_tex = NULL;
    }
    if (!s_pict_tex) {
        s_pict_tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                  SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                  (unsigned)s_pict_w, (unsigned)s_pict_h, 1);
        if (!s_pict_tex)
            return;
        s_pict_tex_w = s_pict_w;
        s_pict_tex_h = s_pict_h;
    }
    if (queue_rgba(s_pict_tex, 0, (unsigned)s_pict_w, (unsigned)s_pict_h,
                   s_pict_px))
        s_pict_dirty = 0;
}

static void pict_present(SDL_GPUTexture *swap, Uint32 cw, Uint32 ch,
                         const vgl_rect_t *pic)
{
    SDL_GPUColorTargetInfo ct;
    SDL_GPURenderPass *pass;
    vgl_rect_t r;

    if (!s_pict_w || !s_pict_tex || s_pict_dirty || !cw || !ch || !pic ||
        pic->w <= 0 || pic->h <= 0 || s_rw <= 0 || s_rh <= 0)
        return;
    if (!s_menu_pipe && present_sampler())
        s_menu_pipe = swapchain_pipeline(1);
    if (!s_menu_pipe)
        return;
    r.x = pic->x + (int)((long long)s_pict_at[0] * pic->w / s_rw);
    r.y = pic->y + (int)((long long)s_pict_at[1] * pic->h / s_rh);
    r.w = (int)((long long)s_pict_at[2] * pic->w / s_rw);
    r.h = (int)((long long)s_pict_at[3] * pic->h / s_rh);
    memset(&ct, 0, sizeof ct);
    ct.texture = swap;
    ct.load_op = SDL_GPU_LOADOP_LOAD;
    ct.store_op = SDL_GPU_STOREOP_STORE;
    pass = SDL_BeginGPURenderPass(s_cmd, &ct, 1, NULL);
    if (!pass)
        return;
    swapchain_quad(pass, s_menu_pipe, s_pict_tex, cw, ch, &r);
    SDL_EndGPURenderPass(pass);
}

void __stdcall vglSetMaterial(int on)
{
    vgl_cfg.material = on != 0;
    s_draw_state.valid = 0;
}

void __stdcall vglSpeedBlur(int permille)
{
    InterlockedExchange(&s_speed_target,
                        permille < 0 ? 0 : permille > 1000 ? 1000 : permille);
}

/* The blur's amount for this picture: eased toward the target, about 60 ms
 * in and 200 ms out, by the time since the last picture. */
static float speed_amount(void)
{
    LARGE_INTEGER now;
    float target = (float)s_speed_target / 1000.0f, dt = 1.0f / 60.0f, tau;

    QueryPerformanceCounter(&now);
    if (s_speed_last.QuadPart && s_clock_freq.QuadPart &&
        now.QuadPart > s_speed_last.QuadPart)
        dt = (float)((double)(now.QuadPart - s_speed_last.QuadPart) /
                     (double)s_clock_freq.QuadPart);
    s_speed_last = now;
    if (dt > 0.1f)
        dt = 0.1f;
    tau = target > s_speed_now ? 0.06f : 0.2f;
    s_speed_now += (target - s_speed_now) * (1.0f - expf(-dt / tau));
    if (target == 0.0f && s_speed_now < 0.002f)
        s_speed_now = 0.0f;
    return s_speed_now;
}

void __stdcall vglSunScope(int on)
{
    if (on) {
        s_sun_scope = 1;
        s_sun_tris = 0;
        return;
    }
    s_sun_scope = 0;
    if (s_sun_tris && s_rw > 0 && s_rh > 0) {
        s_sun_u = ((s_sun_box[0] + s_sun_box[2]) * 0.5f - (float)s_rx) / (float)s_rw;
        s_sun_v = ((s_sun_box[1] + s_sun_box[3]) * 0.5f - (float)s_ry) / (float)s_rh;
        s_sun_frame = s_frame_index;
        if (!s_sun_seen) {
            s_sun_seen = 1;
            vgl_log(0, "gpu: the game's lens flare places the sun at %.2f, %.2f "
                       "of the picture; the sun shafts start there",
                    (double)s_sun_u, (double)s_sun_v);
        }
    }
}

/* ---- [graphics] prop_density: the props (gpu_props.c places them) ------- */

/* What the scene's ground was drawn with, for the props drawn after it: its
 * pixel uniforms (the fog), depth test and buffer. */
static ps_data_t s_prop_psd;
static int s_prop_seen, s_prop_depth_func, s_prop_buffer, s_props_done;
static int s_prop_clip[4];
static SDL_GPUGraphicsPipeline *s_prop_pipe[8];

/* The palm bark the host hands over (Hydro's own, from the player's
 * archive): kept until a device can take it, then a texture with its mips,
 * and a repeating sampler for it. */
static uint8_t *s_bark_px;
static int s_bark_w, s_bark_h;
static SDL_GPUTexture *s_bark_tex;
static SDL_GPUSampler *s_bark_smp;

void __stdcall vglSetPropTexture(int id, int w, int h, const void *rgba)
{
    if (id != 0 || w <= 0 || h <= 0 || w > 1024 || h > 1024 || !rgba)
        return;
    free(s_bark_px);
    s_bark_px = (uint8_t *)malloc((size_t)w * h * 4);
    if (!s_bark_px)
        return;
    memcpy(s_bark_px, rgba, (size_t)w * h * 4);
    s_bark_w = w;
    s_bark_h = h;
    vgl_log(0, "props: palm bark %dx%d", w, h);
}

static int bark_ready(void)
{
    SDL_GPUSamplerCreateInfo si;
    unsigned levels = 1, l, w, h;
    uint8_t *cur, *next;

    /* The sampler, bark or not: the shader always has one bound. */
    if (!s_bark_smp) {
        memset(&si, 0, sizeof si);
        si.min_filter = SDL_GPU_FILTER_LINEAR;
        si.mag_filter = SDL_GPU_FILTER_LINEAR;
        si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
        si.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        si.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        si.max_lod = 16.0f;
        s_bark_smp = SDL_CreateGPUSampler(device(), &si);
    }
    if (s_bark_tex)
        return 1;
    if (!s_bark_px || !s_bark_smp)
        return 0;
    for (w = (unsigned)s_bark_w, h = (unsigned)s_bark_h; w > 1 || h > 1;
         w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1)
        levels++;
    s_bark_tex = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                              SDL_GPU_TEXTUREUSAGE_SAMPLER,
                              (unsigned)s_bark_w, (unsigned)s_bark_h, levels);
    if (!s_bark_tex)
        return 0;
    /* The chain by box filter, each level from the one above. */
    cur = s_bark_px;
    w = (unsigned)s_bark_w; h = (unsigned)s_bark_h;
    for (l = 0; l < levels; l++) {
        unsigned nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1, x, y, k;

        upload_rgba(s_bark_tex, l, w, h, cur);
        if (l + 1 == levels)
            break;
        next = (uint8_t *)malloc((size_t)nw * nh * 4);
        if (!next)
            break;
        for (y = 0; y < nh; y++)
            for (x = 0; x < nw; x++)
                for (k = 0; k < 4; k++) {
                    unsigned x0 = x * 2, y0 = y * 2;
                    unsigned x1 = x0 + 1 < w ? x0 + 1 : x0;
                    unsigned y1 = y0 + 1 < h ? y0 + 1 : y0;

                    next[(y * nw + x) * 4 + k] = (uint8_t)
                        ((cur[(y0 * w + x0) * 4 + k] + cur[(y0 * w + x1) * 4 + k] +
                          cur[(y1 * w + x0) * 4 + k] + cur[(y1 * w + x1) * 4 + k] + 2) / 4);
                }
        if (cur != s_bark_px)
            free(cur);
        cur = next;
        w = nw; h = nh;
    }
    if (cur != s_bark_px)
        free(cur);
    return 1;
}

/* A ground triangle of a prop class, back in the world: gpu_props.c places
 * its props. */
/* What the scene's ground is drawn with, for the props drawn after it. */
static void props_ground_tri_seen(void)
{
    s_prop_psd = s_draw_state.ps;
    s_prop_depth_func = vgl.depth_func;
    s_prop_buffer = vgl.draw_buffer;
    s_prop_clip[0] = vgl.clip_x0; s_prop_clip[1] = vgl.clip_y0;
    s_prop_clip[2] = vgl.clip_x1; s_prop_clip[3] = vgl.clip_y1;
    s_prop_seen = 1;
}

static void props_ground_tri(const float *const v[3], int cls)
{
    const float *c = s_cam_src;
    float f = water_focal(), P[3][3], cam[3];
    float cx = (float)s_rx + (float)s_rw * 0.5f;
    float cy = (float)s_ry + (float)s_rh * 0.5f;
    int i, k;

    props_ground_tri_seen();
    /* Placing is for one picture in four: a race tick's four pictures see
     * the same ground, and props stay where they are put. */
    if ((s_frame_index & 3u) != 0u) {
        props_ground_seen();
        return;
    }

    for (i = 0; i < 3; i++) {
        float w = v[i][8] > 0.0f ? 1.0f / v[i][8] : 0.0f;
        float y = vgl.origin_lower_left ? (float)vgl.h - v[i][1] : v[i][1];
        float cv[3];

        if (w <= 0.0f)
            return;
        cv[0] = (v[i][0] - cx) * (w / f) * s_w_scale;
        cv[1] = -(y - cy) * (w / f) * s_w_scale;
        cv[2] = w * s_w_scale;
        for (k = 0; k < 3; k++)
            P[i][k] = c[21 + k] + cv[0] * c[12 + k] + cv[1] * c[15 + k] +
                      cv[2] * c[18 + k];
    }
    cam[0] = c[21]; cam[1] = c[22]; cam[2] = c[23];
    if (cls == VGL_MAT_WATER) {
        props_water(P);
        return;
    }
    {
        /* The ground's texture, for the course and the player's props. */
        int unit = vgl.tmu[0].c_func == VGL_CF_SCALE_OTHER ? 1 : 0;

        props_ground(P, cls, cam, texture_class_key(unit));
    }
}

static SDL_GPUGraphicsPipeline *prop_pipeline(int func)
{
    SDL_GPUColorTargetDescription color;
    SDL_GPUGraphicsPipelineCreateInfo ci;

    func &= 7;
    if (s_prop_pipe[func])
        return s_prop_pipe[func];
    if (!s_prop_vs || !s_prop_ps)
        return NULL;
    memset(&color, 0, sizeof color);
    memset(&ci, 0, sizeof ci);
    color.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    color.blend_state.enable_color_write_mask = true;
    color.blend_state.color_write_mask = SDL_GPU_COLORCOMPONENT_R |
        SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B;
    ci.vertex_shader = s_prop_vs; ci.fragment_shader = s_prop_ps;
    ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ci.depth_stencil_state.compare_op = compare_op(func);
    ci.depth_stencil_state.enable_depth_test = true;
    ci.depth_stencil_state.enable_depth_write = true;
    ci.target_info.color_target_descriptions = &color;
    ci.target_info.num_color_targets = 1;
    ci.target_info.has_depth_stencil_target = true;
    ci.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    s_prop_pipe[func] = SDL_CreateGPUGraphicsPipeline(device(), &ci);
    if (!s_prop_pipe[func])
        gpu_failed(GF_PIPELINE);
    else
        vgl_log(0, "gpu: props pipeline (depth test %d) created", func);
    return s_prop_pipe[func];
}

/* The frame's props into the scene, after its last draw and before the
 * buffers swap: one instanced draw per group and per 376 of them. */
/* [graphics] traced_shadows: the props cast shadows through stand-ins
 * traced with the frame's own triangles -- a palm's trunk as a leaning
 * three-sided column and each of its nine fronds as two triangles of the
 * shader's own arc and width (prop_palm), a bush and a boulder as an
 * octahedron each. The shapes follow the shader's own random numbers. */
static float prop_hash(float x, float y)
{
    float px = x * 123.34f, py = y * 456.21f, d;

    px -= floorf(px); py -= floorf(py);
    d = px * (px + 45.32f) + py * (py + 45.32f);
    px += d; py += d;
    d = px * py;
    return d - floorf(d);
}

static float prop_rand_c(float seed, float k)
{
    return prop_hash(seed * 17.13f + k, k * 3.7f + 1.1f);
}

static void proxy_tri(const float a[3], const float b[3], const float c3[3])
{
    float P[3][3];
    int k;

    for (k = 0; k < 3; k++) {
        P[0][k] = a[k]; P[1][k] = b[k]; P[2][k] = c3[k];
    }
    rt_add_proxy(P);
}

/* A point of the prop's own shape into the world: turned, sized, placed. */
static void proxy_pt(const prop_inst_t *e, float x, float y, float z, float o[3])
{
    float cy = cosf(e->a[3]), sy = sinf(e->a[3]), s = e->b[0];

    o[0] = e->a[0] + (x * cy - z * sy) * s;
    o[1] = e->a[1] + y * s;
    o[2] = e->a[2] + (x * sy + z * cy) * s;
}

static void proxy_octa(const prop_inst_t *e, float cx, float cy, float cz,
                       float rx, float ry, float rz)
{
    float p[6][3];
    static const int f[8][3] = { {0,2,4}, {2,1,4}, {1,3,4}, {3,0,4},
                                 {2,0,5}, {1,2,5}, {3,1,5}, {0,3,5} };
    int i;

    proxy_pt(e, cx + rx, cy, cz, p[0]); proxy_pt(e, cx - rx, cy, cz, p[1]);
    proxy_pt(e, cx, cy, cz + rz, p[2]); proxy_pt(e, cx, cy, cz - rz, p[3]);
    proxy_pt(e, cx, cy + ry, cz, p[4]); proxy_pt(e, cx, cy - ry, cz, p[5]);
    for (i = 0; i < 8; i++)
        proxy_tri(p[f[i][0]], p[f[i][1]], p[f[i][2]]);
}

static void props_shadow_proxies(const prop_inst_t *inst, const int *counts,
                                 const float *cam)
{
    int g, i, at = 0;

    for (g = 0; g < PROP_DRAW_GROUPS; g++) {
        for (i = 0; i < counts[g]; i++) {
            const prop_inst_t *e = &inst[at + i];
            float dx = e->a[0] - cam[21], dy = e->a[1] - cam[22];
            float dz = e->a[2] - cam[23], d2 = dx * dx + dy * dy + dz * dz;
            float seed = (e->a[3] * 0.159155f - floorf(e->a[3] * 0.159155f)) *
                         61.0f + 1.0f;

            if (g == PROP_PALMS || g == PROP_PALMS_FAR) {
                float H = 22.0f, lean = 0.18f + 0.25f * prop_rand_c(seed, 1.0f);
                float top[3], base[3][3], mid[3][3], tip[3][3];
                int s, k;

                if (d2 > 2500.0f * 2500.0f)
                    continue;
                /* The trunk: three sides, two lengths. */
                for (s = 0; s < 3; s++) {
                    float a = (float)s * 2.0944f, r0 = 0.7f, r1 = 0.5f, r2 = 0.4f;
                    float t1 = 0.5f;

                    proxy_pt(e, cosf(a) * r0, 0.0f, sinf(a) * r0, base[s]);
                    proxy_pt(e, lean * H * t1 * t1 + cosf(a) * r1, H * t1,
                             sinf(a) * r1, mid[s]);
                    proxy_pt(e, lean * H + cosf(a) * r2, H, sinf(a) * r2, tip[s]);
                }
                for (s = 0; s < 3; s++) {
                    int t = (s + 1) % 3;

                    proxy_tri(base[s], base[t], mid[t]);
                    proxy_tri(base[s], mid[t], mid[s]);
                    proxy_tri(mid[s], mid[t], tip[t]);
                    proxy_tri(mid[s], tip[t], tip[s]);
                }
                /* The fronds: from the crown, out, over and down. */
                proxy_pt(e, lean * H, H, 0.0f, top);
                for (k = 0; k < 9; k++) {
                    float phi = ((float)k + 0.35f * prop_rand_c(seed, (float)k + 2.0f)) /
                                9.0f * 6.2831853f;
                    float L = 8.5f + 2.0f * prop_rand_c(seed, (float)k + 5.0f);
                    float droop = 0.85f + 0.3f * prop_rand_c(seed, (float)k + 11.0f);
                    float dxl = cosf(phi), dzl = sinf(phi), sm = 0.5f;
                    float wid = 1.4f * powf(sinf(3.14159f * (sm * 0.9f + 0.05f)), 0.7f) *
                                (1.0f - 0.35f * sm);
                    float my = H + L * (0.38f * sm - 0.95f * droop * sm * sm);
                    float ty = H + L * (0.38f - 0.95f * droop);
                    float m0[3], m1[3], t0[3];

                    proxy_pt(e, lean * H + dxl * L * sm - dzl * wid, my,
                             dzl * L * sm + dxl * wid, m0);
                    proxy_pt(e, lean * H + dxl * L * sm + dzl * wid, my,
                             dzl * L * sm - dxl * wid, m1);
                    proxy_pt(e, lean * H + dxl * L, ty, dzl * L, t0);
                    proxy_tri(top, m0, m1);
                    proxy_tri(m0, t0, m1);
                }
            } else if (g == PROP_BUSHES) {
                if (d2 > 600.0f * 600.0f)
                    continue;
                proxy_octa(e, 0.0f, 1.5f, 0.0f, 2.0f, 1.6f, 2.0f);
            } else if (g == PROP_BOULDERS) {
                if (d2 > 600.0f * 600.0f)
                    continue;
                proxy_octa(e, 0.0f, 0.9f, 0.0f, 3.1f, 1.9f, 2.6f);
            }
        }
        at += counts[g];
    }
}

/* ---- The player's props: their models and textures (props_user_*) -----
 * Handed over by the host (vglAddUserProp) as the game starts, kept here
 * until the first frame that draws them, then made into a vertex buffer
 * and a mipmapped texture each. */
/* A vertex: position, facing, u v, colour: 11 floats. */
#define UVERT_FLOATS 11
typedef struct {
    float *verts;                       /* UVERT_FLOATS a vertex, until made */
    int nverts;
    uint8_t *px;
    int w, h;
    SDL_GPUBuffer *vbuf;
    SDL_GPUTexture *tex;
    int made, failed;
} umesh_t;

static umesh_t s_umesh[UPROP_MAX];
static SDL_GPUShader *s_uprop_vs, *s_uprop_ps;
static SDL_GPUGraphicsPipeline *s_uprop_pipe[8];

void __stdcall vglSetTextureName(uint32_t key_lo, uint32_t key_hi,
                                 const char *name)
{
    props_texture_name((uint64_t)key_hi << 32 | key_lo, name);
}

int __stdcall vglAddUserProp(const int *params, int nparams, const float *verts,
                             int nverts, const void *rgba, int w, int h)
{
    int id;
    umesh_t *m;

    if (!params || !verts || nverts < 3 || nverts > 3 * 65536 || !rgba ||
        w <= 0 || h <= 0 || w > 8192 || h > 8192)
        return -1;
    id = props_user_add(params, nparams);
    if (id < 0)
        return -1;
    m = &s_umesh[id];
    memset(m, 0, sizeof *m);
    m->verts = (float *)malloc((size_t)nverts * UVERT_FLOATS * 4);
    m->px = (uint8_t *)malloc((size_t)w * h * 4);
    if (!m->verts || !m->px) {
        m->failed = 1;
        return id;
    }
    memcpy(m->verts, verts, (size_t)nverts * UVERT_FLOATS * 4);
    memcpy(m->px, rgba, (size_t)w * h * 4);
    m->nverts = nverts;
    m->w = w;
    m->h = h;
    return id;
}

void __stdcall vglUserPropTexture(int id, uint32_t key_lo, uint32_t key_hi)
{
    props_user_texture(id, (uint64_t)key_hi << 32 | key_lo);
}

/* A texture and its chain, each level a box filter of the one above. */
static SDL_GPUTexture *mipped_texture(const uint8_t *px, unsigned w, unsigned h)
{
    unsigned levels = 1, l, tw, th;
    const uint8_t *cur = px;
    uint8_t *next;
    SDL_GPUTexture *t;

    for (tw = w, th = h; tw > 1 || th > 1;
         tw = tw > 1 ? tw / 2 : 1, th = th > 1 ? th / 2 : 1)
        levels++;
    t = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                     SDL_GPU_TEXTUREUSAGE_SAMPLER, w, h, levels);
    if (!t)
        return NULL;
    for (l = 0; l < levels; l++) {
        unsigned nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1, x, y, k;

        upload_rgba(t, l, w, h, cur);
        if (l + 1 == levels)
            break;
        next = (uint8_t *)malloc((size_t)nw * nh * 4);
        if (!next)
            break;
        for (y = 0; y < nh; y++)
            for (x = 0; x < nw; x++)
                for (k = 0; k < 4; k++) {
                    unsigned x0 = x * 2, y0 = y * 2;
                    unsigned x1 = x0 + 1 < w ? x0 + 1 : x0;
                    unsigned y1 = y0 + 1 < h ? y0 + 1 : y0;

                    next[(y * nw + x) * 4 + k] = (uint8_t)
                        ((cur[(y0 * w + x0) * 4 + k] + cur[(y0 * w + x1) * 4 + k] +
                          cur[(y1 * w + x0) * 4 + k] + cur[(y1 * w + x1) * 4 + k] + 2) / 4);
                }
        if (cur != px)
            free((void *)cur);
        cur = next;
        w = nw; h = nh;
    }
    if (cur != px)
        free((void *)cur);
    return t;
}

/* Its vertex buffer, filled by a copy of its own, waited for. */
static SDL_GPUBuffer *vertex_buffer(const void *data, Uint32 bytes)
{
    SDL_GPUBufferCreateInfo bi;
    SDL_GPUTransferBufferCreateInfo ti;
    SDL_GPUTransferBuffer *tb;
    SDL_GPUBuffer *b;
    SDL_GPUCommandBuffer *cmd;
    SDL_GPUCopyPass *copy;
    SDL_GPUTransferBufferLocation src;
    SDL_GPUBufferRegion dst;
    SDL_GPUFence *fence;
    void *map;
    int ok = 0;

    memset(&bi, 0, sizeof bi);
    bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    bi.size = bytes;
    if (!(b = SDL_CreateGPUBuffer(device(), &bi)))
        return NULL;
    memset(&ti, 0, sizeof ti);
    ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    ti.size = bytes;
    if (!(tb = SDL_CreateGPUTransferBuffer(device(), &ti))) {
        SDL_ReleaseGPUBuffer(device(), b);
        return NULL;
    }
    if ((map = SDL_MapGPUTransferBuffer(device(), tb, false)) != NULL) {
        memcpy(map, data, bytes);
        SDL_UnmapGPUTransferBuffer(device(), tb);
        if ((cmd = SDL_AcquireGPUCommandBuffer(device())) != NULL) {
            if ((copy = SDL_BeginGPUCopyPass(cmd)) != NULL) {
                memset(&src, 0, sizeof src);
                src.transfer_buffer = tb;
                memset(&dst, 0, sizeof dst);
                dst.buffer = b;
                dst.size = bytes;
                SDL_UploadToGPUBuffer(copy, &src, &dst, false);
                SDL_EndGPUCopyPass(copy);
                if ((fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd))) {
                    ok = SDL_WaitForGPUFences(device(), true, &fence, 1);
                    SDL_ReleaseGPUFence(device(), fence);
                }
            } else {
                SDL_CancelGPUCommandBuffer(cmd);
            }
        }
    }
    SDL_ReleaseGPUTransferBuffer(device(), tb);
    if (!ok) {
        SDL_ReleaseGPUBuffer(device(), b);
        return NULL;
    }
    return b;
}

/* Made, before the props' pass: 1 if this one can be drawn. */
static int umesh_ready(int id)
{
    umesh_t *m = &s_umesh[id];

    if (m->made)
        return 1;
    if (m->failed || !m->verts)
        return 0;
    m->vbuf = vertex_buffer(m->verts, (Uint32)m->nverts * UVERT_FLOATS * 4u);
    m->tex = m->vbuf ? mipped_texture(m->px, (unsigned)m->w, (unsigned)m->h)
                     : NULL;
    if (!m->vbuf || !m->tex) {
        vgl_log(0, "props: the player's prop %d could not be made (%s)", id,
                SDL_GetError());
        m->failed = 1;
        return 0;
    }
    free(m->verts);
    free(m->px);
    m->verts = NULL;
    m->px = NULL;
    m->made = 1;
    return 1;
}

static SDL_GPUGraphicsPipeline *uprop_pipeline(int func)
{
    SDL_GPUColorTargetDescription color;
    SDL_GPUGraphicsPipelineCreateInfo ci;
    SDL_GPUVertexBufferDescription vb;
    SDL_GPUVertexAttribute at[4];

    func &= 7;
    if (s_uprop_pipe[func])
        return s_uprop_pipe[func];
    if (!s_uprop_vs) {
        s_uprop_vs = make_shader(DXBC(user_prop_vs), SDL_GPU_SHADERSTAGE_VERTEX,
                                 0, 2);
        s_uprop_ps = make_shader(DXBC(user_prop_ps),
                                 SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    }
    if (!s_uprop_vs || !s_uprop_ps)
        return NULL;
    memset(&color, 0, sizeof color);
    memset(&ci, 0, sizeof ci);
    memset(&vb, 0, sizeof vb);
    memset(at, 0, sizeof at);
    color.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    color.blend_state.enable_color_write_mask = true;
    color.blend_state.color_write_mask = SDL_GPU_COLORCOMPONENT_R |
        SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B;
    vb.slot = 0;
    vb.pitch = UVERT_FLOATS * 4;
    vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    at[0].location = 0; at[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    at[0].offset = 0;
    at[1].location = 1; at[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    at[1].offset = 12;
    at[2].location = 2; at[2].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
    at[2].offset = 24;
    at[3].location = 3; at[3].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    at[3].offset = 32;
    ci.vertex_input_state.vertex_buffer_descriptions = &vb;
    ci.vertex_input_state.num_vertex_buffers = 1;
    ci.vertex_input_state.vertex_attributes = at;
    ci.vertex_input_state.num_vertex_attributes = 4;
    ci.vertex_shader = s_uprop_vs; ci.fragment_shader = s_uprop_ps;
    ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ci.depth_stencil_state.compare_op = compare_op(func);
    ci.depth_stencil_state.enable_depth_test = true;
    ci.depth_stencil_state.enable_depth_write = true;
    ci.target_info.color_target_descriptions = &color;
    ci.target_info.num_color_targets = 1;
    ci.target_info.has_depth_stencil_target = true;
    ci.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    s_uprop_pipe[func] = SDL_CreateGPUGraphicsPipeline(device(), &ci);
    if (!s_uprop_pipe[func])
        vgl_log(0, "props: the player's props' pipeline could not be made (%s)",
                SDL_GetError());
    return s_uprop_pipe[func];
}

/* [graphics] traced_shadows: each near player prop casts as an octahedron
 * of its model's height and width. */
static void user_shadow_proxies(const prop_inst_t *inst, const int *counts,
                                const float *c)
{
    int id, i, at = 0;

    for (id = 0; id < UPROP_MAX; id++) {
        float sway, width;
        int flags;

        if (!counts[id])
            continue;
        props_user_shape(id, &sway, &width, &flags);
        for (i = 0; i < counts[id]; i++) {
            const prop_inst_t *e = &inst[at + i];
            float dx = e->a[0] - c[21], dz = e->a[2] - c[23];

            if ((flags & 2) || dx * dx + dz * dz > 600.0f * 600.0f)
                continue;
            proxy_octa(e, 0.0f, (flags & 16) ? -0.5f : 0.5f, 0.0f,
                       width > 0.02f ? width : 0.02f, 0.5f,
                       width > 0.02f ? width : 0.02f);
        }
        at += counts[id];
    }
}

/* The player's props, in the props' pass: one instanced draw per prop and
 * per 376 of them. vd as props_draw left it, the instances from vd[8]. */
static void user_props_draw(SDL_GPURenderPass *pass, const prop_inst_t *inst,
                            const int *counts, float (*vd)[4],
                            size_t vd_bytes, const ps_data_t *ps)
{
    SDL_GPUGraphicsPipeline *pipe = uprop_pipeline(s_prop_depth_func);
    int id, at = 0;

    if (!pipe)
        return;
    SDL_BindGPUGraphicsPipeline(pass, pipe);
    s_pass_pipe = pipe;
    s_pass_bind_valid = 0;
    SDL_PushGPUFragmentUniformData(s_cmd, 0, ps, sizeof *ps);
    for (id = 0; id < UPROP_MAX; id++) {
        umesh_t *m = &s_umesh[id];
        SDL_GPUBufferBinding bb;
        SDL_GPUTextureSamplerBinding tb;
        float sway, width;
        int flags, left = counts[id], i;

        if (!left)
            continue;
        if (!m->made) {
            at += left;
            continue;
        }
        props_user_shape(id, &sway, &width, &flags);
        bb.buffer = m->vbuf;
        bb.offset = 0;
        SDL_BindGPUVertexBuffers(pass, 0, &bb, 1);
        tb.texture = m->tex;
        tb.sampler = s_bark_smp;
        SDL_BindGPUFragmentSamplers(pass, 0, &tb, 1);
        vd[4][2] = sway;
        vd[4][3] = (flags & 16) ? 1.0f : 0.0f;  /* hang = yes */
        while (left > 0) {
            int k = left > 376 ? 376 : left;

            for (i = 0; i < k; i++) {
                memcpy(vd[8 + i * 2], inst[at + i].a, 16);
                memcpy(vd[8 + i * 2 + 1], inst[at + i].b, 16);
            }
            SDL_PushGPUVertexUniformData(s_cmd, 0, vd, (Uint32)vd_bytes);
            SDL_DrawGPUPrimitives(pass, (Uint32)m->nverts, (Uint32)k, 0, 0);
            at += k;
            left -= k;
        }
    }
}

static void props_draw(void)
{
    /* Vertices per prop, by draw group: palms, bushes, boulders, vines and
     * the far palms; and the shader's own group and detail for each. */
    static const unsigned k_verts[PROP_DRAW_GROUPS] = { 1704, 720, 288, 720,
                                                        288, 648 };
    static const float k_shape[PROP_DRAW_GROUPS] = { 0, 1, 2, 3, 4, 0 };
    static prop_inst_t inst[32768], uinst[8192];
    static float vd[GPU_BATCH_TRIANGLES * 12][4];
    int ucounts[UPROP_MAX], nu = 0, seen, uid;
    float surface[4] = { (float)s_iw, (float)s_ih, 0.0f, 0.0f };
    int counts[PROP_DRAW_GROUPS], n, g, at = 0, i, have_bark;
    const float *c = cam_of_frame();
    float L[3];
    SDL_GPURenderPass *pass;
    SDL_GPUGraphicsPipeline *pipe;
    ps_data_t ps;

    if (!props_on() || !c)
        return;
    seen = s_prop_seen;
    n = seen ? props_collect(c + 21, c + 12, inst, 32768, counts)
             : props_collect(c + 21, c + 12, inst, 0, counts);
    nu = props_collect_user(c + 21, c + 12, uinst, seen ? 8192 : 0, ucounts);
    s_prop_seen = 0;
    if (n <= 0 && nu <= 0)
        return;
    if (vgl_cfg.rt) {
        if (n > 0)
            props_shadow_proxies(inst, counts, c);
        if (nu > 0)
            user_shadow_proxies(uinst, ucounts, c);
    }
    /* Before the pass: the bark's first upload is a copy of its own, and
     * so are the player's props' models and textures. */
    have_bark = bark_ready();
    for (uid = 0; uid < UPROP_MAX && nu > 0; uid++)
        if (ucounts[uid])
            umesh_ready(uid);
    pipe = prop_pipeline(s_prop_depth_func);
    pass = pipe ? draw_pass_for(s_prop_buffer, s_prop_clip[0], s_prop_clip[1],
                                s_prop_clip[2], s_prop_clip[3]) : NULL;
    if (!pass)
        return;
    SDL_BindGPUGraphicsPipeline(pass, pipe);
    s_pass_pipe = pipe;
    {
        SDL_GPUTextureSamplerBinding tb;

        tb.texture = have_bark ? s_bark_tex : s_white;
        tb.sampler = s_bark_smp;
        if (tb.sampler)
            SDL_BindGPUFragmentSamplers(pass, 0, &tb, 1);
        s_pass_bind_valid = 0;
    }
    sun_world(L);
    ps = s_prop_psd;
    memcpy(&ps.u[20][0], L, 12);
    ps.u[20][3] = have_bark ? 1u : 0u;  /* the palm bark is bound */
    for (i = 0; i < 3; i++)
        memcpy(&ps.u[21 + i][3], c + 21 + i, 4);
    SDL_PushGPUFragmentUniformData(s_cmd, 0, &ps, sizeof ps);
    SDL_PushGPUVertexUniformData(s_cmd, 1, surface, sizeof surface);
    memset(vd, 0, sizeof vd);
    for (i = 0; i < 3; i++) {
        memcpy(vd[i], c + 12 + i * 3, 12);
        vd[i][3] = c[21 + i];
    }
    vd[3][0] = 1.0f / s_w_scale;
    vd[3][1] = water_focal() * (float)s_scale;
    vd[3][2] = ((float)s_rx + (float)s_rw * 0.5f) * (float)s_scale;
    vd[3][3] = ((float)s_ry + (float)s_rh * 0.5f) * (float)s_scale;
    vd[4][0] = water_clock();
    vd[4][1] = 1.0f;
    for (g = 0; g < PROP_DRAW_GROUPS; g++) {
        int left = counts[g];

        vd[4][2] = k_shape[g];
        vd[4][3] = g == PROP_PALMS_FAR ? 1.0f : 0.0f;
        while (left > 0) {
            int k = left > 376 ? 376 : left;

            for (i = 0; i < k; i++) {
                memcpy(vd[8 + i * 2], inst[at + i].a, 16);
                memcpy(vd[8 + i * 2 + 1], inst[at + i].b, 16);
            }
            SDL_PushGPUVertexUniformData(s_cmd, 0, vd, sizeof vd);
            SDL_DrawGPUPrimitives(pass, k_verts[g], (Uint32)k, 0, 0);
            at += k;
            left -= k;
        }
    }
    if (nu > 0)
        user_props_draw(pass, uinst, ucounts, vd, sizeof vd, &ps);
}

static void draw_triangle_impl(const float *a, const float *b, const float *c);

void vgl_gpu_draw_triangle(const float *a, const float *b, const float *c)
{
    LARGE_INTEGER t0, t1;

    QueryPerformanceCounter(&t0);
    draw_triangle_impl(a, b, c);
    QueryPerformanceCounter(&t1);
    s_tm_draw += elapsed_ms(t0, t1);
}

static void draw_triangle_impl(const float *a, const float *b, const float *c)
{
    const float *v[3] = { a, b, c };
    if (s_lost) return;
    float vd[12][4], vd1[12][4];
    const ps_data_t *ps;
    SDL_GPUTextureSamplerBinding tri_bind[2], tri_bind1[2];
    const SDL_GPUTextureSamplerBinding *bind;
    SDL_GPUGraphicsPipeline *pipe;
    float area;
    int need_tex, need_tmu1, is2d;

    if (!s_open || !a || !b || !c) return;
    if (s_class_view) {
        texture_class_tell(0, (a[0] + b[0] + c[0]) / 3.0f,
                           (a[1] + b[1] + c[1]) / 3.0f, a[8]);
        texture_class_tell(1, (a[0] + b[0] + c[0]) / 3.0f,
                           (a[1] + b[1] + c[1]) / 3.0f, a[8]);
    }
    if (s_sun_scope && s_sun_tris < 2) {
        int k;
        for (k = 0; k < 3; k++) {
            float x = v[k][0];
            float y = vgl.origin_lower_left ? vgl.h - v[k][1] : v[k][1];
            if (!s_sun_tris && !k) {
                s_sun_box[0] = s_sun_box[2] = x;
                s_sun_box[1] = s_sun_box[3] = y;
            }
            if (x < s_sun_box[0]) s_sun_box[0] = x;
            if (y < s_sun_box[1]) s_sun_box[1] = y;
            if (x > s_sun_box[2]) s_sun_box[2] = x;
            if (y > s_sun_box[3]) s_sun_box[3] = y;
        }
        s_sun_tris++;
    }
    vgl.n_tris++;
    area = (b[0] - a[0]) * (c[1] - a[1]) -
           (c[0] - a[0]) * (b[1] - a[1]);
    if (area == 0.0f || !(area == area)) {
        vgl.n_tris_culled++;
        return;
    }
    if (!s_draw_state.valid ||
        s_draw_state.version != vgl.draw_state_version) {
        need_tex = vgl_needs_texture(&need_tmu1);
        s_draw_state.bind[0].texture = need_tex ? texture_for(0) : s_white;
        s_draw_state.bind[1].texture = need_tmu1 ? texture_for(1) : s_white;
        s_draw_state.pipe = pipeline_for(0);
        s_draw_state.layerable = s_layered &&
            ((vgl.blend_rgb_src == VGL_BLEND_SRC_ALPHA &&
              vgl.blend_rgb_dst == VGL_BLEND_ONE_MINUS_SRC_ALPHA) ||
             (vgl.blend_rgb_src == VGL_BLEND_ONE &&
              vgl.blend_rgb_dst == VGL_BLEND_ZERO));
        s_draw_state.layer_pipe = s_draw_state.layerable ? pipeline_for(1)
                                                         : NULL;
        fill_ps(&s_draw_state.ps, need_tex, need_tmu1);
        s_draw_state.ps_key = s_draw_state.ps;
        s_draw_state.ps_key.u[6][0] = 0; /* constant colour: per vertex */
        s_draw_state.ps_key.u[1][2] = 0; /* alpha reference: per vertex */
        s_draw_state.ps_key.u[7][1] = 0; /* depth bias: per vertex */
        s_draw_state.gen = ++s_draw_state_gen;
        s_draw_state.version = vgl.draw_state_version;
        s_draw_state.valid = 1;
    }
    ps = &s_draw_state.ps;
    pipe = s_draw_state.pipe;

    /* The sampler is per PRIMITIVE, not per draw state, because whether a
     * primitive can tile is a property of its own coordinates. It still
     * travels in `bind`, which the batch key already compares, so a run of
     * triangles that answer alike stays one batch. */
    tri_bind[0] = s_draw_state.bind[0];
    tri_bind[1] = s_draw_state.bind[1];
    tri_bind[0].sampler = sampler_for(&vgl.tmu[0],
                              s_scale > 1 && tri_no_tile(v, 0, ps));
    tri_bind[1].sampler = sampler_for(&vgl.tmu[1],
                              s_scale > 1 && tri_no_tile(v, 1, ps));
    bind = tri_bind;
    if (!pipe || !bind[0].sampler || !bind[1].sampler) return;

    /* 2D (flat w) above 1x joins the open run, drawn at the render scale and
     * at 1x; anything else ends the run as scene and folds the layer. */
    is2d = s_draw_state.layerable && s_draw_state.layer_pipe &&
           a[8] == b[8] && b[8] == c[8];
    if (is2d) {
        run_join(vgl.draw_buffer);
        pipe = s_draw_state.layer_pipe;
        tri_bind1[0] = s_draw_state.bind[0];
        tri_bind1[1] = s_draw_state.bind[1];
        tri_bind1[0].sampler = sampler_for(&vgl.tmu[0], 0);
        tri_bind1[1].sampler = sampler_for(&vgl.tmu[1], 0);
        if (!tri_bind1[0].sampler || !tri_bind1[1].sampler) return;
        build_vertices(vd1, v, ps, 1);
    } else if (s_layered) {
        scene_draws(vgl.draw_buffer);
    }
    build_vertices(vd, v, ps, s_scale);
    if (vgl_cfg.rt && !is2d && ((ps->u[19][0] >> 28) & 7u) == VGL_MAT_WATER) {
        s_water_seen = 1;
        s_water_zmask = vgl.depth_mask;
        s_water_zmode = vgl.depth_mode;
        s_water_bsrc = vgl.blend_rgb_src;
        s_water_bdst = vgl.blend_rgb_dst;
    }
    if (vgl_cfg.rt && s_cam_src && !is2d && vgl.depth_mask &&
        vgl.depth_mode != VGL_DEPTH_DISABLE) {
        unsigned cls = (ps->u[19][0] >> 28) & 7u;

        int unit = vgl.tmu[0].c_func == VGL_CF_SCALE_OTHER ? 1 : 0;
        /* What is cut out by its texture's alpha (the game's palms and
         * vines, fences) would cast the shadow of its whole quad: it casts
         * none. Hydro's solid ground has alpha too, all opaque, so it is
         * the texels that say. */
        int cut = texture_cut(unit);

        if (cls != VGL_MAT_WATER && cls != VGL_MAT_WATERFALL && !cut)
            rt_tri(v);
    }
    if (vgl_cfg.lights && s_cam_src && !is2d &&
        ((ps->u[19][0] >> 28) & 7u) == VGL_MAT_EMISSIVE)
        emit_tri(v, ps);
    if (s_cam_src && !is2d && props_on()) {
        unsigned cls = (ps->u[19][0] >> 28) & 7u;

        if (cls == VGL_MAT_GRASS || cls == VGL_MAT_SAND ||
            cls == VGL_MAT_ROCK || cls == VGL_MAT_WATER)
            props_ground_tri(v, (int)cls);
    }
    /* The props go in before the frame's first see-through 3D triangle
     * (spray, smoke, the water's sheen): they write depth, so what is
     * drawn over them blends over them as it does over the ground,
     * rather than the props being painted over it at the end. */
    if (!is2d && s_prop_seen && !s_props_done && props_on() &&
        !(vgl.depth_mask && vgl.depth_mode != VGL_DEPTH_DISABLE)) {
        LARGE_INTEGER t0, t1;

        flush_batch();
        QueryPerformanceCounter(&t0);
        props_draw();
        QueryPerformanceCounter(&t1);
        s_tm_props += elapsed_ms(t0, t1);
        s_tm_draw -= elapsed_ms(t0, t1);  /* counted as the props' */
        s_props_done = 1;
    }
    /* Compare the batch's key with this fill of the draw state once; when
     * they match, the gen says so for every later triangle of the fill. */
    if (s_batch.triangles && s_batch.ps_gen != s_draw_state.gen &&
        memcmp(&s_batch.ps, &s_draw_state.ps_key, sizeof s_batch.ps) == 0)
        s_batch.ps_gen = s_draw_state.gen;
    if (s_batch.triangles &&
        (s_batch.pipe != pipe ||
         s_batch.ps_gen != s_draw_state.gen ||
         memcmp(s_batch.bind, bind, sizeof s_batch.bind) != 0 ||
         s_batch.is2d != is2d ||
         (is2d && memcmp(s_batch.bind1, tri_bind1,
                         sizeof s_batch.bind1) != 0) ||
         s_batch.buffer != vgl.draw_buffer ||
         s_batch.clip_x0 != vgl.clip_x0 ||
         s_batch.clip_y0 != vgl.clip_y0 ||
         s_batch.clip_x1 != vgl.clip_x1 ||
         s_batch.clip_y1 != vgl.clip_y1))
        flush_batch();
    if (!s_batch.triangles) {
        s_batch.pipe = pipe;
        s_batch.ps = s_draw_state.ps_key;
        s_batch.ps_gen = s_draw_state.gen;
        memcpy(s_batch.bind, bind, sizeof s_batch.bind);
        s_batch.is2d = is2d;
        if (is2d)
            memcpy(s_batch.bind1, tri_bind1, sizeof s_batch.bind1);
        s_batch.buffer = vgl.draw_buffer;
        s_batch.clip_x0 = vgl.clip_x0; s_batch.clip_y0 = vgl.clip_y0;
        s_batch.clip_x1 = vgl.clip_x1; s_batch.clip_y1 = vgl.clip_y1;
    }
    memcpy(s_batch.vertex + s_batch.triangles * 12, vd, sizeof vd);
    if (is2d)
        memcpy(s_batch.vertex1 + s_batch.triangles * 12, vd1, sizeof vd1);
    s_batch.triangles++;
    if (s_batch.triangles == GPU_BATCH_TRIANGLES)
        flush_batch();
    s_dirty[vgl.draw_buffer] = 1;
    s_depth_dirty = 1;
}

/* One clear rectangle in surface coordinates, on the buffer being drawn. */
static void clear_rect(int x0, int y0, int x1, int y1,
                       uint32_t color, uint32_t depth)
{
    float vd[10][4];
    ps_data_t ps;
    SDL_GPURenderPass *pass;
    if (!s_open || x0 >= x1 || y0 >= y1) return;
    flush_batch();
    if (s_layered)
        layer_clear(x0, y0, x1, y1, depth);
    end_pass();
    pass = draw_pass();
    if (!pass) return;
    memset(vd, 0, sizeof vd); memset(&ps, 0, sizeof ps);
    vd[0][0] = (float)x0 / vgl.w;
    vd[0][1] = (float)y0 / vgl.h;
    vd[0][2] = (float)x1 / vgl.w;
    vd[0][3] = (float)y1 / vgl.h;
    ps.u[0][0] = color; ps.u[0][1] = depth;
    SDL_BindGPUGraphicsPipeline(pass, s_clear_pipe);
    SDL_PushGPUVertexUniformData(s_cmd, 0, vd, sizeof vd);
    SDL_PushGPUFragmentUniformData(s_cmd, 0, &ps, sizeof ps);
    SDL_DrawGPUPrimitives(pass, 4, 1, 0, 0);
    s_dirty[vgl.draw_buffer] = 1;
    s_depth_dirty = 1;
}

void vgl_gpu_clear(uint32_t color, uint32_t depth)
{
    if (s_lost) return;
    clear_rect(vgl.clip_x0, vgl.clip_y0, vgl.clip_x1, vgl.clip_y1,
               color, depth);
}

void vgl_gpu_clear_margins(int x0, int x1, int y0, int y1, int field_x0,
                           int field_x1)
{
    if (s_lost) return;
    /* Black at the far plane, which is what an untouched strip means: nothing
     * is there, and nothing that draws later may be occluded by it. */
    clear_rect(x0, y0, field_x0 < x1 ? field_x0 : x1, y1, 0u, 0xffffu);
    clear_rect(field_x1 > x0 ? field_x1 : x0, y0, x1, y1, 0u, 0xffffu);
}

void blit(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *src,
                 int sx, int sy, int sw, int sh, SDL_GPUTexture *dst,
                 int dx, int dy, int dw, int dh, SDL_GPULoadOp load,
                 SDL_GPUFilter filter)
{
    SDL_GPUBlitInfo bi;
    memset(&bi, 0, sizeof bi);
    bi.source.texture = src; bi.source.x = sx; bi.source.y = sy;
    bi.source.w = sw; bi.source.h = sh;
    bi.destination.texture = dst; bi.destination.x = dx; bi.destination.y = dy;
    bi.destination.w = dw; bi.destination.h = dh;
    bi.load_op = load; bi.clear_color.a = 1.0f; bi.filter = filter;
    SDL_BlitGPUTexture(cmd, &bi);
}

/* Where the display is composed. With a gamma table, into s_gamma_src, which
 * gamma_apply() then draws into s_display through the table; otherwise into
 * s_display itself. */
static SDL_GPUTexture *gamma_source(void)
{
    unsigned w = (unsigned)(s_rw * s_scale), h = (unsigned)(s_rh * s_scale);

    if (!vgl_gamma.on || !s_gamma_pipe || !s_display || s_lost)
        return s_display;
    /* Released with the display (recreate_display), so a size change never
     * frees it under the frame being recorded. */
    if (!s_gamma_src) {
        s_gamma_src = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                   SDL_GPU_TEXTUREUSAGE_COLOR_TARGET |
                                   SDL_GPU_TEXTUREUSAGE_SAMPLER, w, h, 1);
        if (!s_gamma_src) {
            VGL_LOG_CAPPED(3, "gpu: cannot allocate the %ux%u gamma source: %s",
                           w, h, SDL_GetError());
            return s_display;
        }
    }
    return s_gamma_src;
}

/* The DAC's table over the finished display, after the 2D layer and the
 * margins: `pre` drawn into s_display through the table. If the table cannot
 * be uploaded, the display shows `pre` as it is. */
static void gamma_apply(SDL_GPUTexture *pre)
{
    unsigned w = (unsigned)(s_rw * s_scale), h = (unsigned)(s_rh * s_scale);
    SDL_GPUTexture *src[2];
    ps_data_t ps;
    uint8_t rgba[256 * 4];
    int i;

    if (s_gamma_gen != vgl_gamma.gen) {
        for (i = 0; i < 256; i++) {
            rgba[i * 4 + 0] = vgl_gamma.lut[0][i];
            rgba[i * 4 + 1] = vgl_gamma.lut[1][i];
            rgba[i * 4 + 2] = vgl_gamma.lut[2][i];
            rgba[i * 4 + 3] = 255;
        }
        if (queue_rgba(s_gamma_lut, 0, 256, 1, rgba))
            s_gamma_gen = vgl_gamma.gen;
    }
    end_pass();
    if (!command())
        return;
    if (s_gamma_gen != vgl_gamma.gen) {
        blit(s_cmd, pre, 0, 0, (int)w, (int)h, s_display, 0, 0, (int)w,
             (int)h, SDL_GPU_LOADOP_DONT_CARE, SDL_GPU_FILTER_NEAREST);
        return;
    }
    memset(&ps, 0, sizeof ps);
    src[0] = pre;
    src[1] = s_gamma_lut;
    layer_quadn(s_display, SDL_GPU_LOADOP_DONT_CARE, NULL, s_gamma_pipe, src, 2,
                &ps, NULL);
}

/* A post-processing picture, made the first time it is needed. */
/* A half-float target, for the traced light's accumulating. */
static SDL_GPUTexture *post_tex16(SDL_GPUTexture **t, unsigned w, unsigned h)
{
    if (!*t && !s_lost) {
        *t = make_texture(SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT,
                          SDL_GPU_TEXTUREUSAGE_COLOR_TARGET |
                          SDL_GPU_TEXTUREUSAGE_SAMPLER, w ? w : 1, h ? h : 1, 1);
        if (!*t)
            VGL_LOG_CAPPED(3, "gpu: cannot allocate a %ux%u half-float "
                              "picture: %s", w, h, SDL_GetError());
    }
    return *t;
}

static SDL_GPUTexture *post_tex(SDL_GPUTexture **t, unsigned w, unsigned h)
{
    if (!*t && !s_lost) {
        *t = make_texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                          SDL_GPU_TEXTUREUSAGE_COLOR_TARGET |
                          SDL_GPU_TEXTUREUSAGE_SAMPLER, w ? w : 1, h ? h : 1, 1);
        if (!*t)
            VGL_LOG_CAPPED(3, "gpu: cannot allocate a %ux%u post-processing "
                              "picture: %s", w, h, SDL_GetError());
    }
    return *t;
}

/* [graphics] colour_grading: contrast, saturation and a tint. */
static void grade_params(ps_data_t *ps)
{
    static const float k[4][5] = {
        { 0.0f,  0.0f,  1.0f,  1.0f,  1.0f  },
        { 1.10f, 1.28f, 1.0f,  1.0f,  1.0f  },  /* vivid */
        { 1.06f, 1.12f, 1.06f, 1.0f,  0.90f },  /* warm  */
        { 1.06f, 1.06f, 0.92f, 1.0f,  1.08f },  /* cool  */
    };
    int g = vgl_cfg.grade;
    unsigned j;

    for (j = 0; j < 2; j++)
        memcpy(&ps->u[1][j], &k[g][j], 4);
    for (j = 0; j < 3; j++)
        memcpy(&ps->u[2][j], &k[g][2 + j], 4);
}

/* A blur both ways of t[0], through t[1], back into t[0]. */
static void blur2(SDL_GPUTexture **t, unsigned w, unsigned h)
{
    ps_data_t b;

    memset(&b, 0, sizeof b);
    b.u[0][0] = w;
    b.u[0][1] = h;
    layer_quadn(t[1], SDL_GPU_LOADOP_DONT_CARE, NULL, s_bloom_blur_pipe, &t[0],
                1, &b, NULL);
    b.u[0][2] = 1;
    layer_quadn(t[0], SDL_GPU_LOADOP_DONT_CARE, NULL, s_bloom_blur_pipe, &t[1],
                1, &b, NULL);
}

static void put_f(ps_data_t *ps, int row, int col, float f)
{
    memcpy(&ps->u[row][col], &f, 4);
}

/* The scene, rw x rh from the target's raster rectangle, into pre through
 * whichever of anti-aliasing, ambient occlusion, bloom, sun shafts and
 * grading are on, in that order. 0 when none is (or none can
 * run): the caller copies it as it is. */
/* [graphics] traced_shadows: the frame's hierarchy built and copied to the
 * GPU, before the passes that trace it. 0 when there is nothing to trace. */
static SDL_GPUBuffer *s_rt_nodes, *s_rt_tris;
static SDL_GPUTransferBuffer *s_rt_xfer;

static unsigned s_rt_flags;             /* bit 0 the frame's, 1 the static */

static int rt_upload(SDL_GPUCommandBuffer *cmd)
{
    static const Uint32 node_bytes =
        (RT_STATIC_NODE_BASE + RT_STATIC_TRIS * 2u) * 32u;
    static const Uint32 tri_bytes = (RT_STATIC_TRI_BASE + RT_STATIC_TRIS) * 48u;
    static unsigned since_static = 1000;
    const float *dn = NULL, *dt = NULL, *sn = NULL, *st = NULL;
    int dnn = 0, dnt = 0, snn = 0, snt = 0, do_static;
    const float *c = cam_of_frame();
    uint8_t *map;
    SDL_GPUCopyPass *copy;
    SDL_GPUTransferBufferLocation from;
    SDL_GPUBufferRegion to;
    LARGE_INTEGER t0, t1;
    static double build_ms;
    static unsigned build_n;

    QueryPerformanceCounter(&t0);
    if (rt_build_dyn(&dn, &dnn, &dt, &dnt))
        s_rt_flags |= 1u;
    else
        s_rt_flags &= ~1u;
    /* The slow part, every tenth frame. */
    do_static = c && ++since_static >= 10;
    if (do_static) {
        since_static = 0;
        if (rt_build_static(c, water_focal(),
                            (float)s_rx + (float)s_rw * 0.5f,
                            (float)s_ry + (float)s_rh * 0.5f,
                            (float)s_rw * 0.5f, (float)s_rh * 0.5f,
                            &sn, &snn, &st, &snt))
            s_rt_flags |= 2u;
        else
            s_rt_flags &= ~2u;
    }
    QueryPerformanceCounter(&t1);
    build_ms += elapsed_ms(t0, t1);
    s_tm_world += elapsed_ms(t0, t1);
    if (++build_n == 600) {
        vgl_log(0, "rt: building the traced world took %.2f ms a frame (%d "
                "of the frame's triangles now)", build_ms / 600.0, dnt);
        build_ms = 0.0;
        build_n = 0;
    }
    if (!s_rt_flags)
        return 0;
    if (!s_rt_nodes) {
        SDL_GPUBufferCreateInfo bi;
        SDL_GPUTransferBufferCreateInfo ti;

        memset(&bi, 0, sizeof bi);
        bi.usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
        bi.size = node_bytes;
        s_rt_nodes = SDL_CreateGPUBuffer(device(), &bi);
        bi.size = tri_bytes;
        s_rt_tris = SDL_CreateGPUBuffer(device(), &bi);
        memset(&ti, 0, sizeof ti);
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        ti.size = node_bytes + tri_bytes;
        s_rt_xfer = SDL_CreateGPUTransferBuffer(device(), &ti);
        if (!s_rt_nodes || !s_rt_tris || !s_rt_xfer) {
            vgl_log(0, "gpu: traced shadows: no buffers (%s)", SDL_GetError());
            return 0;
        }
    }
    if (!s_rt_xfer || !s_rt_nodes || !s_rt_tris)
        return 0;
    map = (uint8_t *)SDL_MapGPUTransferBuffer(device(), s_rt_xfer, true);
    if (!map)
        return 0;
    if (dnn)
        memcpy(map, dn, (size_t)dnn * 32u);
    if (dnt)
        memcpy(map + node_bytes, dt, (size_t)dnt * 48u);
    if (snn)
        memcpy(map + (size_t)RT_STATIC_NODE_BASE * 32u, sn, (size_t)snn * 32u);
    if (snt)
        memcpy(map + node_bytes + (size_t)RT_STATIC_TRI_BASE * 48u, st,
               (size_t)snt * 48u);
    SDL_UnmapGPUTransferBuffer(device(), s_rt_xfer);
    end_pass();
    copy = SDL_BeginGPUCopyPass(cmd);
    if (!copy) {
        gpu_failed(GF_COPYPASS);
        return 0;
    }
    memset(&from, 0, sizeof from);
    memset(&to, 0, sizeof to);
    from.transfer_buffer = s_rt_xfer;
    if (dnn) {
        from.offset = 0;
        to.buffer = s_rt_nodes; to.offset = 0; to.size = (Uint32)dnn * 32u;
        SDL_UploadToGPUBuffer(copy, &from, &to, false);
        from.offset = node_bytes;
        to.buffer = s_rt_tris; to.offset = 0; to.size = (Uint32)dnt * 48u;
        SDL_UploadToGPUBuffer(copy, &from, &to, false);
    }
    if (snn) {
        from.offset = (Uint32)RT_STATIC_NODE_BASE * 32u;
        to.buffer = s_rt_nodes; to.offset = from.offset;
        to.size = (Uint32)snn * 32u;
        SDL_UploadToGPUBuffer(copy, &from, &to, false);
        from.offset = node_bytes + (Uint32)RT_STATIC_TRI_BASE * 48u;
        to.buffer = s_rt_tris; to.offset = (Uint32)RT_STATIC_TRI_BASE * 48u;
        to.size = (Uint32)snt * 48u;
        SDL_UploadToGPUBuffer(copy, &from, &to, false);
    }
    SDL_EndGPUCopyPass(copy);
    return 1;
}

static int post_scene(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *pre,
                      int rw, int rh)
{
    static const float ao_strength = 0.55f;   /* at most 55% darker */
    static const float bloom_th[4] = { 1.0f, 0.78f, 0.70f, 0.60f };
    static const float bloom_k[4] = { 0.0f, 0.45f, 0.8f, 1.3f };
    static const float shaft_k[3] = { 0.0f, 0.6f, 0.88f };
    int aa = vgl_cfg.antialias && s_aa_pipe;
    int ao = vgl_cfg.ao && s_ao_pipe && s_depth_fx_pipe && s_bloom_blur_pipe;
    int bloom = vgl_cfg.bloom && s_bloom_down_pipe && s_bloom_blur_pipe;
    int shafts = vgl_cfg.shafts && s_sky_mask_pipe && s_sun_find_pipe &&
                 s_shafts_pipe;
    int grade = vgl_cfg.grade != 0;
    int final = (bloom || shafts || grade) && s_post_final_pipe;
    int depthfx = ao;
    float speed = vgl_cfg.speed_blur && s_speed_blur_pipe ? speed_amount() : 0.0f;
    int blur = speed > 0.0f;
    int shadow = vgl_cfg.rt && s_shadow_pipe && s_shadow_apply_pipe &&
                 s_svgf_pipe && s_gi_pipe &&
                 s_cam_src && rt_upload(cmd);
    /* The shadows are traced at the raster's own size, one ray a game
     * pixel, and laid over the scene smoothly. */
    unsigned sw = (unsigned)s_rw, sh = (unsigned)s_rh;
    int passes = shadow + aa + depthfx + blur + final, n = 0, ok = 1;
    unsigned bw = (unsigned)(rw + 3) / 4u, bh = (unsigned)(rh + 3) / 4u;
    unsigned hw = (unsigned)(rw + 1) / 2u, hh = (unsigned)(rh + 1) / 2u;
    unsigned ox = (unsigned)(s_rx * s_scale), oy = (unsigned)(s_ry * s_scale);
    SDL_GPUTexture *cur, *src[3];
    ps_data_t ps;
    int k;

    if (!s_layered || s_lost || !passes)
        return 0;
    for (k = 0; k < 2 && ok; k++) {
        ok = post_tex(&s_post[k], (unsigned)rw, (unsigned)rh) != NULL;
        if (ok && depthfx)
            ok = post_tex(&s_ao_tex[k], hw, hh) != NULL;
        if (ok && (bloom || final))
            ok = post_tex(&s_bloom_tex[k], bw, bh) != NULL;
        if (ok && (shafts || final))
            ok = post_tex(&s_shaft_tex[k], bw, bh) != NULL;
    }
    if (ok && shafts)
        ok = post_tex(&s_sun_tex, 1, 1) != NULL;
    if (ok && shadow)
        ok = post_tex16(&s_shadow_tex, sw, sh) != NULL &&
             post_tex16(&s_shadow_hist, sw, sh) != NULL &&
             post_tex16(&s_shadow_filt, sw, sh) != NULL &&
             post_tex16(&s_gi_tex, sw, sh) != NULL &&
             post_tex16(&s_gi_hist, sw, sh) != NULL &&
             post_tex16(&s_gi_filt, sw, sh) != NULL;
    if (!ok)
        return 0;
    blit(cmd, s_color[0], ox, oy, rw, rh, s_post[0], 0, 0, rw, rh,
         SDL_GPU_LOADOP_DONT_CARE, SDL_GPU_FILTER_NEAREST);
    cur = s_post[0];
#define NEXT() (++n == passes ? pre : (cur == s_post[0] ? s_post[1] : s_post[0]))
    if (shadow) {
        SDL_GPUTexture *dst;
        const float *c = cam_of_frame();
        float L[3], f = water_focal() * (float)s_scale;
        float cx = (float)s_rw * 0.5f * (float)s_scale;
        float cy = (float)s_rh * 0.5f * (float)s_scale;
        int r;

        memset(&ps, 0, sizeof ps);
        ps.u[0][0] = (unsigned)rw; ps.u[0][1] = (unsigned)rh;
        ps.u[0][2] = ox; ps.u[0][3] = oy;
        put_f(&ps, 1, 0, cx); put_f(&ps, 1, 1, cy);
        put_f(&ps, 1, 2, f); put_f(&ps, 1, 3, s_w_scale);
        for (r = 0; r < 3; r++) {
            memcpy(&ps.u[2 + r][0], c + 12 + r * 3, 12);
            memcpy(&ps.u[2 + r][3], c + 21 + r, 4);
        }
        sun_world(L);
        memcpy(&ps.u[5][0], L, 12);
        ps.u[6][0] = (unsigned)s_scale;
        ps.u[6][1] = (unsigned)s_frame_index;
        ps.u[6][3] = s_rt_flags;
        /* The last mask, if it is of this course and the camera has not
         * jumped (a cut, a restart). */
        {
            float jx = c[21] - s_shadow_cam[21], jy = c[22] - s_shadow_cam[22];
            float jz = c[23] - s_shadow_cam[23];

            ps.u[6][2] = s_shadow_have &&
                         jx * jx + jy * jy + jz * jz < 60.0f * 60.0f;
        }
        for (r = 0; r < 3; r++) {
            memcpy(&ps.u[7 + r][0], s_shadow_cam + 12 + r * 3, 12);
            memcpy(&ps.u[7 + r][3], s_shadow_cam + 21 + r, 4);
        }
        memcpy(s_shadow_cam, c, sizeof s_shadow_cam);
        s_shadow_have = 1;
        /* Ping-pong: last frame's mask is this frame's history. */
        {
            SDL_GPUTexture *t = s_shadow_tex;

            s_shadow_tex = s_shadow_hist;
            s_shadow_hist = t;
        }
        src[0] = s_shadow_hist;
        src[1] = s_depth;
        g_quad_storage[0] = s_rt_nodes;
        g_quad_storage[1] = s_rt_tris;
        g_quad_nstorage = 2;
        layer_quadn(s_shadow_tex, SDL_GPU_LOADOP_DONT_CARE, NULL, s_shadow_pipe,
                    src, 2, &ps, NULL);
        /* The light bounced: the same uniforms; its last frames, the
         * depth, the scene and this frame's shadow_ps. */
        {
            SDL_GPUTexture *t = s_gi_tex;
            SDL_GPUTexture *gsrc[4];

            s_gi_tex = s_gi_hist;
            s_gi_hist = t;
            gsrc[0] = s_gi_hist;
            gsrc[1] = s_depth;
            gsrc[2] = cur;
            gsrc[3] = s_shadow_tex;
            layer_quadn(s_gi_tex, SDL_GPU_LOADOP_DONT_CARE, NULL, s_gi_pipe,
                        gsrc, 4, &ps, NULL);
        }
        g_quad_nstorage = 0;
        /* Smoothed, three widening steps, into s_shadow_filt. */
        {
            static const unsigned k_step[3] = { 1, 2, 4 };
            SDL_GPUTexture *out[3] = { s_shadow_filt, s_gi_filt, s_shadow_filt };
            SDL_GPUTexture *in = s_gi_filt;
            int k2;

            for (k2 = 0; k2 < 3; k2++) {
                memset(&ps, 0, sizeof ps);
                ps.u[0][0] = sw; ps.u[0][1] = sh;
                ps.u[0][2] = k_step[k2];
                ps.u[0][3] = k2 == 0;
                src[0] = in;
                src[1] = s_gi_tex;
                src[2] = s_shadow_tex;
                layer_quadn(out[k2], SDL_GPU_LOADOP_DONT_CARE, NULL,
                            s_svgf_pipe, src, 3, &ps, NULL);
                in = out[k2];
            }
        }
        memset(&ps, 0, sizeof ps);
        ps.u[0][0] = (unsigned)rw; ps.u[0][1] = (unsigned)rh;
        ps.u[0][2] = sw; ps.u[0][3] = sh;
        ps.u[1][0] = (unsigned)s_scale;
        {
            /* 100% is two fifths of full light where none is traced. */
            float amb = 0.40f * (float)vgl_cfg.rt_ambient / 100.0f;

            /* No brighter than full light: past it, the dark would
             * outshine the lit. */
            if (amb > 1.0f)
                amb = 1.0f;

            memcpy(&ps.u[1][1], &amb, 4);
        }
        src[0] = cur;
        src[1] = s_shadow_filt;
        dst = NEXT();
        layer_quadn(dst, SDL_GPU_LOADOP_DONT_CARE, NULL, s_shadow_apply_pipe,
                    src, 2, &ps, NULL);
        cur = dst;
    }
    if (aa) {
        SDL_GPUTexture *dst = NEXT();
        memset(&ps, 0, sizeof ps);
        ps.u[0][0] = (unsigned)rw;
        ps.u[0][1] = (unsigned)rh;
        layer_quadn(dst, SDL_GPU_LOADOP_DONT_CARE, NULL, s_aa_pipe, &cur, 1,
                    &ps, NULL);
        cur = dst;
    }
    if (depthfx) {
        SDL_GPUTexture *dst;

        memset(&ps, 0, sizeof ps);
        ps.u[0][0] = hw; ps.u[0][1] = hh; ps.u[0][2] = ox; ps.u[0][3] = oy;
        ps.u[1][0] = 2;
        put_f(&ps, 1, 1, ao_strength);
        layer_quadn(s_ao_tex[0], SDL_GPU_LOADOP_DONT_CARE, NULL, s_ao_pipe,
                    &s_depth, 1, &ps, NULL);
        blur2(s_ao_tex, hw, hh);
        memset(&ps, 0, sizeof ps);
        ps.u[0][0] = (unsigned)rw; ps.u[0][1] = (unsigned)rh;
        ps.u[0][2] = hw; ps.u[0][3] = hh;
        src[0] = cur;
        src[1] = s_ao_tex[0];
        dst = NEXT();
        layer_quadn(dst, SDL_GPU_LOADOP_DONT_CARE, NULL, s_depth_fx_pipe, src,
                    2, &ps, NULL);
        cur = dst;
    }
    if (blur) {
        static const float blur_k[4] = { 0.0f, 0.045f, 0.08f, 0.12f };
        SDL_GPUTexture *dst = NEXT();

        memset(&ps, 0, sizeof ps);
        ps.u[0][0] = (unsigned)rw;
        ps.u[0][1] = (unsigned)rh;
        put_f(&ps, 0, 2, speed * blur_k[vgl_cfg.speed_blur]);
        layer_quadn_s(dst, SDL_GPU_LOADOP_DONT_CARE, NULL, s_speed_blur_pipe,
                      &cur, 1, &ps, NULL, present_sampler());
        cur = dst;
    }
    if (!final)
        return 1;
    if (bloom) {
        memset(&ps, 0, sizeof ps);
        ps.u[0][0] = (unsigned)rw;
        ps.u[0][1] = (unsigned)rh;
        put_f(&ps, 0, 2, bloom_th[vgl_cfg.bloom]);
        layer_quadn(s_bloom_tex[0], SDL_GPU_LOADOP_DONT_CARE, NULL,
                    s_bloom_down_pipe, &cur, 1, &ps, NULL);
        blur2(s_bloom_tex, bw, bh);
    }
    if (shafts) {
        memset(&ps, 0, sizeof ps);
        ps.u[0][0] = (unsigned)rw; ps.u[0][1] = (unsigned)rh;
        ps.u[0][2] = ox; ps.u[0][3] = oy;
        src[0] = cur;
        src[1] = s_depth;
        layer_quadn(s_shaft_tex[0], SDL_GPU_LOADOP_DONT_CARE, NULL,
                    s_sky_mask_pipe, src, 2, &ps, NULL);
        memset(&ps, 0, sizeof ps);
        ps.u[0][0] = bw; ps.u[0][1] = bh;
        ps.u[0][2] = ox; ps.u[0][3] = oy;
        /* The game's own sun when it drew one lately (it skips the flare
         * when the sun is hidden: then there is none); else the picture's. */
        if (s_sun_seen && s_sun_frame + 4 >= s_frame_index) {
            ps.u[1][3] = 1;
            put_f(&ps, 1, 0, s_sun_u);
            put_f(&ps, 1, 1, s_sun_v);
        } else if (s_sun_seen) {
            ps.u[1][3] = 2;             /* the game's flare is off: no sun */
        } else {
            layer_quadn(s_sun_tex, SDL_GPU_LOADOP_DONT_CARE, NULL,
                        s_sun_find_pipe, &s_shaft_tex[0], 1, &ps, NULL);
        }
        src[0] = s_shaft_tex[0];
        src[1] = s_sun_tex;
        src[2] = s_depth;
        layer_quadn(s_shaft_tex[1], SDL_GPU_LOADOP_DONT_CARE, NULL,
                    s_shafts_pipe, src, 3, &ps, NULL);
    }
    memset(&ps, 0, sizeof ps);
    ps.u[0][0] = (unsigned)rw;
    ps.u[0][1] = (unsigned)rh;
    put_f(&ps, 0, 2, bloom ? bloom_k[vgl_cfg.bloom] : 0.0f);
    ps.u[0][3] = bw;
    ps.u[1][2] = bh;
    if (grade)
        grade_params(&ps);
    put_f(&ps, 1, 3, shafts ? shaft_k[vgl_cfg.shafts] : 0.0f);
    src[0] = cur;
    src[1] = bloom ? s_bloom_tex[0] : cur;
    src[2] = shafts ? s_shaft_tex[1] : cur;
    layer_quadn(NEXT(), SDL_GPU_LOADOP_DONT_CARE, NULL, s_post_final_pipe, src,
                3, &ps, NULL);
#undef NEXT
    return 1;
}

static void prepare_display(SDL_GPUCommandBuffer *cmd)
{
    SDL_GPUTexture *pre = gamma_source();
    int vx0 = s_vx0, vy0 = s_vy0, vx1 = s_vx1, vy1 = s_vy1;
    int rw = s_rw * s_scale, rh = s_rh * s_scale;
    /* The water's clock moves on with each frame; see water_clock(). */
    if (vgl_cfg.water || vgl_cfg.lights || vgl_cfg.rt)
        s_draw_state.valid = 0;
    if (vx0 >= vx1 || vy0 >= vy1) {
        vx0 = vy0 = 0; vx1 = s_rw; vy1 = s_rh;
    }
    /* First copy the honest raster and lay the magnified 2D layer over it,
     * then overwrite only undrawn margins with their nearest valid
     * row/column. The display seam is hidden without altering LFB readback
     * or conformance captures. */
    /* The scene through anti-aliasing, bloom and grading into pre; the 2D
     * layer goes over it after, untouched by them. */
    if (!post_scene(cmd, pre, rw, rh)) {
        blit(cmd, s_color[0], s_rx * s_scale, s_ry * s_scale, rw, rh,
             pre, 0, 0, rw, rh, SDL_GPU_LOADOP_DONT_CARE,
             SDL_GPU_FILTER_NEAREST);
    }
    if (layer_used(0))
        layer_compose(0, pre, s_rx * s_scale, s_ry * s_scale);
    if (vy0 > 0)
        blit(cmd, pre, vx0 * s_scale, vy0 * s_scale,
             (vx1 - vx0) * s_scale, s_scale,
             pre, vx0 * s_scale, 0, (vx1 - vx0) * s_scale,
             vy0 * s_scale, SDL_GPU_LOADOP_LOAD, SDL_GPU_FILTER_NEAREST);
    if (vy1 < s_rh)
        blit(cmd, pre, vx0 * s_scale, (vy1 - 1) * s_scale,
             (vx1 - vx0) * s_scale, s_scale,
             pre, vx0 * s_scale, vy1 * s_scale,
             (vx1 - vx0) * s_scale, (s_rh - vy1) * s_scale,
             SDL_GPU_LOADOP_LOAD, SDL_GPU_FILTER_NEAREST);
    if (vx0 > 0)
        blit(cmd, pre, vx0 * s_scale, 0, s_scale, rh,
             pre, 0, 0, vx0 * s_scale, rh,
             SDL_GPU_LOADOP_LOAD, SDL_GPU_FILTER_NEAREST);
    if (vx1 < s_rw)
        blit(cmd, pre, (vx1 - 1) * s_scale, 0, s_scale, rh,
             pre, vx1 * s_scale, 0, (s_rw - vx1) * s_scale, rh,
             SDL_GPU_LOADOP_LOAD, SDL_GPU_FILTER_NEAREST);
    if (pre != s_display)
        gamma_apply(pre);
}

static int borderless_fullscreen(void)
{
    LONG style = s_hwnd ? GetWindowLongA(s_hwnd, GWL_STYLE) : 0;
    return (style & WS_POPUP) != 0 && (style & WS_CAPTION) == 0;
}

/* Alt+Enter belongs to the host and changes the Win32 handle directly. SDL
 * normally learns the new client size from WM_SIZE, but an externally restored
 * HWND can briefly leave its cached pixel extent at the old monitor size. If
 * pumping did not reconcile the two, repeat the native size through SDL in
 * window coordinates and make that request synchronous before acquiring the
 * next swapchain image. This does not choose geometry: Win32 remains the source
 * of truth, including DPI and the host's saved window placement. */
static void sync_adopted_window_size(void)
{
    RECT r;
    int nw, nh, pw, ph, lw, lh, want_w, want_h;

    vgl_gpu_pump();
    if (s_quit_posted) return;
    if (!s_hwnd || !GetClientRect(s_hwnd, &r)) return;
    nw = r.right - r.left; nh = r.bottom - r.top;
    if (nw <= 0 || nh <= 0 ||
        !SDL_GetWindowSizeInPixels(s_window, &pw, &ph) ||
        (pw == nw && ph == nh))
        return;
    if (!SDL_GetWindowSize(s_window, &lw, &lh) ||
        pw <= 0 || ph <= 0 || lw <= 0 || lh <= 0)
        return;
    want_w = MulDiv(nw, lw, pw);
    want_h = MulDiv(nh, lh, ph);
    /* Capped: this runs from present_frame(), so it is once per FRAME, and a
     * failure does not reconcile the two sizes, so the next frame tries again
     * and fails again. The success line below is self-limiting, once the
     * sizes agree the early return above takes it. */
    if (want_w <= 0 || want_h <= 0 ||
        !SDL_SetWindowSize(s_window, want_w, want_h)) {
        VGL_LOG_CAPPED(3, "gpu: could not synchronize adopted window from SDL "
                          "%dx%d to Win32 %dx%d: %s", pw, ph, nw, nh,
                       SDL_GetError());
        return;
    }
    if (!SDL_SyncWindow(s_window))
        VGL_LOG_CAPPED(3, "gpu: adopted-window resize synchronization timed "
                          "out: %s", SDL_GetError());
    vgl_gpu_pump();
    vgl_log(0, "gpu: synchronized adopted window from SDL %dx%d to Win32 "
               "%dx%d", pw, ph, nw, nh);
}

static void present_frame(void)
{
    SDL_GPUCommandBuffer *cmd;
    SDL_GPUTexture *swap = NULL;
    Uint32 cw = 0, ch = 0;
    vgl_rect_t pic, canvas;
    LARGE_INTEGER begin, end;
    if (!s_present || !s_window) return;
    /* Keep the scene and its presentation in one command buffer. SDL's GPU
     * API is designed around one command buffer per frame; submitting the
     * offscreen scene first made D3D12 recycle its per-command-buffer upload
     * storage before the following present, serializing busy Hydro frames.
     * Taken before the window is touched, so a frame that drew nothing has
     * still settled the last one before SDL resizes anything. */
    cmd = command();
    /* The host changes the adopted HWND directly for Alt+Enter. Process its
     * WM_SIZE before asking SDL for a swapchain image, otherwise SDL can keep
     * presenting at the just-left fullscreen extent after Win32 has restored
     * the configured client size. */
    sync_adopted_window_size();
    if (s_quit_posted) { submit(); return; }
    QueryPerformanceCounter(&begin);
    if (!cmd || !SDL_WaitAndAcquireGPUSwapchainTexture(cmd, s_window,
                                                       &swap, &cw, &ch)) {
        if (cmd) {
            SDL_CancelGPUCommandBuffer(cmd);
            s_cmd = NULL;
            if (s_upload_used) {
                s_upload_offset = 0;
                s_upload_cycle = 1;
                s_upload_used = 0;
            }
        }
        gpu_failed(GF_SWAPCHAIN);
        return;
    }
    QueryPerformanceCounter(&end);
    if (elapsed_ms(begin, end) >= GPU_HITCH_LOG_MS)
        vgl_log(0, "gpu: slow swapchain acquisition at frame %llu: %.3f ms",
                (unsigned long long)s_frame_index,
                elapsed_ms(begin, end));
    s_tm_acquire += elapsed_ms(begin, end);
    if (!swap) { submit(); return; }
    {
        LARGE_INTEGER t0, t1;

        QueryPerformanceCounter(&t0);
        menu_upload();
        pict_upload();
        prepare_display(cmd);
        QueryPerformanceCounter(&t1);
        s_tm_post += elapsed_ms(t0, t1);
    }
    if (vgl_present_layout(borderless_fullscreen(), s_rw, s_rh, (int)cw,
                           (int)ch, bezel_ready(), &pic, &canvas))
        bezel_present(swap, cw, ch, &pic, &canvas);
    else if (crt_pipeline())
        crt_present(swap, cw, ch, &pic);
    else
        blit(cmd, s_display, 0, 0, s_rw * s_scale, s_rh * s_scale,
             swap, pic.x, pic.y, pic.w, pic.h, SDL_GPU_LOADOP_CLEAR,
             SDL_GPU_FILTER_LINEAR);
    pict_present(swap, cw, ch, &pic);
    menu_present(swap, cw, ch);
    {
        LARGE_INTEGER t0, t1;

        QueryPerformanceCounter(&t0);
        submit();
        QueryPerformanceCounter(&t1);
        s_tm_submit += elapsed_ms(t0, t1);
    }
}

/* VCGLIDE_DISPLAY_DUMP: the picture as displayed, at the render scale and
 * eight bits a channel, for the frames VCGLIDE_DISPLAY_FRAMES ("A:B" or
 * "A:B:STEP") names.
 * Every readback is native-size, so this is the only instrument that sees
 * what the scale and the 2D layer put on screen. Headless too. */
static void dump_display(void)
{
    static SDL_GPUTransferBuffer *tb;
    static Uint32 tb_bytes;
    static unsigned lo, hi, step;
    static int parsed;
    SDL_GPUTextureTransferInfo out;
    SDL_GPUTextureRegion src;
    SDL_GPUCopyPass *copy;
    unsigned frame = vgl.frames ? vgl.frames - 1u : 0u;
    unsigned w = (unsigned)(s_rw * s_scale), h = (unsigned)(s_rh * s_scale);
    Uint32 bytes = w * h * 4u;
    const uint8_t *map;
    char path[MAX_PATH];
    FILE *f;
    unsigned i;

    if (!vgl_cfg.display_dump[0] || !s_display || s_lost)
        return;
    if (!parsed) {
        parsed = 1;
        lo = 0; hi = ~0u; step = 1;
        if (vgl_cfg.display_frames[0])
            sscanf(vgl_cfg.display_frames, "%u:%u:%u", &lo, &hi, &step);
        if (!step)
            step = 1;
        CreateDirectoryA(vgl_cfg.display_dump, NULL);
    }
    if (frame < lo || frame >= hi || (frame - lo) % step)
        return;
    if (tb && tb_bytes < bytes) {
        SDL_ReleaseGPUTransferBuffer(device(), tb);
        tb = NULL;
    }
    if (!tb) {
        SDL_GPUTransferBufferCreateInfo tci;
        memset(&tci, 0, sizeof tci);
        tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        tci.size = bytes;
        tb = SDL_CreateGPUTransferBuffer(device(), &tci);
        tb_bytes = bytes;
        if (!tb)
            return;
    }
    if (!command())
        return;
    prepare_display(s_cmd);
    copy = SDL_BeginGPUCopyPass(s_cmd);
    if (!copy) {
        gpu_failed(GF_COPYPASS);
        return;
    }
    memset(&src, 0, sizeof src);
    src.texture = s_display; src.w = w; src.h = h; src.d = 1;
    memset(&out, 0, sizeof out);
    out.transfer_buffer = tb; out.pixels_per_row = w; out.rows_per_layer = h;
    SDL_DownloadFromGPUTexture(copy, &src, &out);
    SDL_EndGPUCopyPass(copy);
    submit();
    map = (const uint8_t *)SDL_MapGPUTransferBuffer(device(), tb, false);
    if (!map)
        return;
    snprintf(path, sizeof path, "%.*s\\disp%05u.ppm",
             (int)(sizeof path - sizeof "\\disp.ppm" - 10),
             vgl_cfg.display_dump, frame);
    f = fopen(path, "wb");
    if (f) {
        fprintf(f, "P6\n%u %u\n255\n", w, h);
        for (i = 0; i < w * h; i++)
            fwrite(map + (size_t)i * 4u, 1, 3, f);
        fclose(f);
    } else {
        VGL_LOG_CAPPED(3, "gpu: cannot write %s", path);
    }
    SDL_UnmapGPUTransferBuffer(device(), tb);
}

static void pace(int interval)
{
    LARGE_INTEGER now;
    LONGLONG step, remain;
    if (interval <= 0 || !s_clock_freq.QuadPart) return;
    step = s_clock_freq.QuadPart * interval / s_refresh_hz;
    QueryPerformanceCounter(&now);
    if (s_next_present.QuadPart < now.QuadPart - step)
        s_next_present = now;
    s_next_present.QuadPart += step;
    for (;;) {
        QueryPerformanceCounter(&now);
        remain = s_next_present.QuadPart - now.QuadPart;
        if (remain <= 0) break;
        if (remain * 1000 / s_clock_freq.QuadPart > 1) Sleep(1);
        else SwitchToThread();
    }
}

void vgl_gpu_swap(int interval)
{
    SDL_GPUTexture *t;
    int d;
    if (!s_open) return;
    s_frame_index++;
    if (s_lost) {
        /* Latched. Keep the game's pacing and its message pump, and let the
         * host's next health check take it down. */
        pace(interval);
        vgl_gpu_pump();
        return;
    }
    /* The physical front/back handles are about to swap, so finish encoding
    * all draws against the old mapping without submitting them yet. */
    flush_batch();
    run_commit();
    {
        LARGE_INTEGER t0, t1;

        /* A frame with nothing see-through has its props drawn here. */
        QueryPerformanceCounter(&t0);
        if (!s_props_done)
            props_draw();
        s_props_done = 0;
        QueryPerformanceCounter(&t1);
        s_tm_props += elapsed_ms(t0, t1);
    }
    if (vgl_cfg.lights)
        emit_frame();
    end_pass();
    t = s_color[0]; s_color[0] = s_color[1]; s_color[1] = t;
    d = s_dirty[0]; s_dirty[0] = s_dirty[1]; s_dirty[1] = d;
    layer_swap();
    dump_display();
    if (s_present) present_frame();
    else submit();
    if (vgl_cfg.rt && s_frame_index % 600 == 0) {
        float L[3];

        sun_world(L);
        vgl_log(0, "rt: sun %.2f %.2f %.2f; %d of the frame's triangles; "
                "shadow pass %s", L[0], L[1], L[2], rt_count(),
                s_shadow_pipe ? "ready" : "MISSING");
    }
    {
        const float *c = cam_of_frame();
        static int bare;

        /* A frame without a solid triangle is a menu: what was kept
         * belongs to the course before. */
        if (c && vgl_cfg.rt)
            rt_keep(c + 21);
        if (vgl_cfg.rt && rt_count() == 0) {
            if (++bare > 60)
                rt_forget();
        } else {
            bare = 0;
        }
    }
    rt_reset();
    {
        static LARGE_INTEGER last;
        LARGE_INTEGER t0, t1;

        QueryPerformanceCounter(&t0);
        pace(interval);
        QueryPerformanceCounter(&t1);
        s_tm_pace += elapsed_ms(t0, t1);
        if (last.QuadPart)
            s_tm_frame += elapsed_ms(last, t1);
        last = t1;
        if (++s_tm_n == 600) {
            double n = 600.0;

            vgl_log(0, "time: a frame %.2f ms (%.0f fps): the game's drawing "
                    "%.2f, props %.2f, the traced world %.2f, after the scene "
                    "%.2f (of which the world's build is part), waiting for the "
                    "swapchain %.2f, submitting %.2f, pacing %.2f; the game "
                    "itself and the rest %.2f",
                    s_tm_frame / n, n * 1000.0 / (s_tm_frame > 0 ? s_tm_frame : 1),
                    s_tm_draw / n, s_tm_props / n, s_tm_world / n,
                    s_tm_post / n, s_tm_acquire / n, s_tm_submit / n,
                    s_tm_pace / n,
                    (s_tm_frame - s_tm_draw - s_tm_props - s_tm_post -
                     s_tm_acquire - s_tm_submit - s_tm_pace) / n);
            s_tm_draw = s_tm_props = s_tm_world = s_tm_post = 0.0;
            s_tm_acquire = s_tm_submit = s_tm_pace = s_tm_frame = 0.0;
            s_tm_n = 0;
        }
    }
    s_fps_frames++;
    if (s_frame_index % 300 == 0) {
        vgl_log(0, "gpu: last 300 frames: %.1f triangles, %.1f draw batches, "
                   "%.1f texture lookups, %.2f mip uploads per frame (%.2f MiB in "
                   "all), %.2f submissions per frame",
                (double)(s_batched_triangles - s_report_triangles) / 300.0,
                (double)(s_draw_batches - s_report_batches) / 300.0,
                (double)(s_tex_lookups - s_report_lookups) / 300.0,
                (double)(s_tex_uploads - s_report_uploads) / 300.0,
                (double)(s_tex_upload_bytes - s_report_upload_bytes) /
                    (1024.0 * 1024.0),
                (double)(s_submissions - s_report_submissions) / 300.0);
        s_report_triangles = s_batched_triangles;
        s_report_batches = s_draw_batches;
        s_report_lookups = s_tex_lookups;
        s_report_submissions = s_submissions;
        s_report_uploads = s_tex_uploads;
        s_report_upload_bytes = s_tex_upload_bytes;
    }
    if (s_window && !s_quit_posted) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (now.QuadPart - s_fps_start.QuadPart >= s_clock_freq.QuadPart) {
            char title[96];
            double sec = (double)(now.QuadPart - s_fps_start.QuadPart) /
                         (double)s_clock_freq.QuadPart;
            /* The backend and the internal scale are in vcglide.log, where they
             * can be read without watching a title bar go by. The window says
             * which game it is and how fast it is running. */
            vgl_window_title(title, sizeof title, s_fps_frames / sec);
            SDL_SetWindowTitle(s_window, title);
            s_fps_start = now; s_fps_frames = 0;
        }
    }
    device_frame_verdict();
    vgl_gpu_pump();
}

/* Copy a native-size target into s_download, submit, wait and map it. Takes
 * cmd whatever happens; the caller unmaps on success. */
static const uint8_t *download_native(SDL_GPUCommandBuffer *cmd,
                                      SDL_GPUTexture *texture)
{
    SDL_GPUTextureTransferInfo out;
    SDL_GPUTextureRegion src;
    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
    if (!copy) {
        gpu_failed(GF_COPYPASS);
        SDL_CancelGPUCommandBuffer(cmd);
        return NULL;
    }
    memset(&src, 0, sizeof src); src.texture = texture;
    src.w = s_w; src.h = s_h; src.d = 1;
    memset(&out, 0, sizeof out); out.transfer_buffer = s_download;
    out.pixels_per_row = s_w; out.rows_per_layer = s_h;
    SDL_DownloadFromGPUTexture(copy, &src, &out);
    SDL_EndGPUCopyPass(copy);
    if (!submit_wait(cmd)) return NULL;
    return (const uint8_t *)SDL_MapGPUTransferBuffer(device(), s_download,
                                                     false);
}

int vgl_gpu_sync_color(int buffer, uint32_t *dst, int w, int h)
{
    SDL_GPUCommandBuffer *cmd;
    const uint8_t *map;
    int x, y;
    if (!s_open || s_lost || !dst || w != s_w || h != s_h ||
        buffer < 0 || buffer > 1)
        return 0;
    s_lfb_syncs++;
    run_commit_on(buffer);
    if (layer_used(buffer)) {
        /* The caller reads the picture: the target with the layer over it,
         * both at native resolution. */
        flush_batch();
        run_draw();
        end_pass();
        if (!command()) return 0;
        blit(s_cmd, s_color[buffer], 0, 0, s_iw, s_ih, s_native,
             0, 0, s_w, s_h, SDL_GPU_LOADOP_DONT_CARE, SDL_GPU_FILTER_LINEAR);
        layer_over(s_native, buffer);
        submit();
        cmd = SDL_AcquireGPUCommandBuffer(device());
        if (!cmd) return 0;
    } else {
        submit();
        cmd = SDL_AcquireGPUCommandBuffer(device());
        if (!cmd) return 0;
        blit(cmd, s_color[buffer], 0, 0, s_iw, s_ih, s_native,
             0, 0, s_w, s_h, SDL_GPU_LOADOP_DONT_CARE, SDL_GPU_FILTER_LINEAR);
    }
    map = download_native(cmd, s_native);
    if (!map) return 0;
    for (y = 0; y < s_h; y++) for (x = 0; x < s_w; x++) {
        const uint8_t *p = map + ((size_t)y * s_w + x) * 4;
        dst[(size_t)y * s_w + x] =
            ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
    }
    SDL_UnmapGPUTransferBuffer(device(), s_download);
    s_dirty[buffer] = 0;
    return 1;
}

/* The depth buffer read back for a lock, at native resolution and exact.
 * Hydro's lens flare decides visibility from one depth word: 0xffff, nothing
 * drawn there, shows the flare and anything else hides it. dst keeps the last
 * readback, so one with nothing drawn since is skipped. */
int vgl_gpu_sync_depth(uint16_t *dst, int w, int h)
{
    SDL_GPUTextureSamplerBinding bind;
    SDL_GPUColorTargetInfo ct;
    SDL_GPUCommandBuffer *cmd;
    SDL_GPURenderPass *pass;
    float vd[10][4];
    ps_data_t ps;
    vgl_tmu_t point;
    const uint8_t *map;
    if (!s_open || s_lost || !dst || w != s_w || h != s_h)
        return 0;
    if (!s_depth_dirty)
        return 1;
    s_lfb_syncs++;
    submit();
    cmd = SDL_AcquireGPUCommandBuffer(device());
    if (!cmd) return 0;
    memset(&ct, 0, sizeof ct); ct.texture = s_native_depth;
    ct.load_op = SDL_GPU_LOADOP_DONT_CARE; ct.store_op = SDL_GPU_STOREOP_STORE;
    pass = SDL_BeginGPURenderPass(cmd, &ct, 1, NULL);
    if (!pass) {
        gpu_failed(GF_RENDERPASS);
        SDL_CancelGPUCommandBuffer(cmd);
        return 0;
    }
    memset(vd, 0, sizeof vd); memset(&ps, 0, sizeof ps);
    vd[0][2] = 1.0f; vd[0][3] = 1.0f;
    ps.u[0][0] = (unsigned)s_scale;
    memset(&point, 0, sizeof point);
    point.min_filter = VGL_TEXFILTER_POINT;
    point.mag_filter = VGL_TEXFILTER_POINT;
    bind.texture = s_depth; bind.sampler = sampler_for(&point, 1);
    SDL_BindGPUGraphicsPipeline(pass, s_depth_resolve_pipe);
    SDL_BindGPUFragmentSamplers(pass, 0, &bind, 1);
    SDL_PushGPUVertexUniformData(cmd, 0, vd, sizeof vd);
    SDL_PushGPUFragmentUniformData(cmd, 0, &ps, sizeof ps);
    SDL_DrawGPUPrimitives(pass, 4, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
    map = download_native(cmd, s_native_depth);
    if (!map) return 0;
    memcpy(dst, map, (size_t)s_w * s_h * 2);
    SDL_UnmapGPUTransferBuffer(device(), s_download);
    s_depth_dirty = 0;
    return 1;
}

void vgl_gpu_upload_lfb(int buffer, const uint32_t *rgba_masked, int w, int h)
{
    SDL_GPUColorTargetInfo ct;
    SDL_GPUTextureSamplerBinding bind;
    SDL_GPUCommandBuffer *cmd;
    SDL_GPURenderPass *pass;
    float vd[10][4];
    ps_data_t ps;
    SDL_GPUSampler *sampler;
    vgl_tmu_t point;
    if (!s_open || s_lost || !rgba_masked || w != s_w || h != s_h ||
        buffer < 0 || buffer > 1) return;
    flush_batch();
    if (s_layered) {
        /* Above 1x a written LFB pixel is 2D: it goes over the layer. */
        run_commit();
        if (!queue_rgba(s_lfb_tex, 0, s_w, s_h, rgba_masked)) return;
        layer_lfb(buffer, s_lfb_tex);
        s_lfb_uploads++;
        s_dirty[buffer] = 0;
        return;
    }
    end_pass();
    if (!queue_rgba(s_lfb_tex, 0, s_w, s_h, rgba_masked)) return;
    cmd = command();
    if (!cmd) return;
    memset(&ct, 0, sizeof ct); ct.texture = s_color[buffer];
    ct.load_op = SDL_GPU_LOADOP_LOAD; ct.store_op = SDL_GPU_STOREOP_STORE;
    pass = SDL_BeginGPURenderPass(cmd, &ct, 1, NULL);
    if (!pass) {
        gpu_failed(GF_RENDERPASS);
        return;
    }
    memset(vd, 0, sizeof vd); memset(&ps, 0, sizeof ps);
    vd[0][2] = 1.0f; vd[0][3] = 1.0f;
    /* Point-sample and clamp LFB page overlays. Their alpha is a written-pixel
     * flag and must not be interpolated during render-scale magnification. */
    memset(&point, 0, sizeof point);
    point.min_filter = VGL_TEXFILTER_POINT;
    point.mag_filter = VGL_TEXFILTER_POINT;
    sampler = sampler_for(&point, 1);
    bind.texture = s_lfb_tex; bind.sampler = sampler;
    SDL_BindGPUGraphicsPipeline(pass, s_overlay_pipe);
    SDL_BindGPUFragmentSamplers(pass, 0, &bind, 1);
    SDL_PushGPUVertexUniformData(cmd, 0, vd, sizeof vd);
    SDL_PushGPUFragmentUniformData(cmd, 0, &ps, sizeof ps);
    SDL_DrawGPUPrimitives(pass, 4, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
    s_lfb_uploads++;
    s_dirty[buffer] = 0;
}

void vgl_gpu_pump(void)
{
    SDL_Event ev;
    if (s_quit_posted) return;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT ||
            ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            /* SDL_PollEvent pumps the Win32 queue when its own queue empties.
             * Reposting WM_QUIT and continuing the loop lets SDL consume that
             * quit, emit SDL_EVENT_QUIT, repost it, and repeat forever. Post
             * once, stop touching the closing swapchain, and return to the
             * host; its swap wrapper owns the orderly NVRAM/audio shutdown. */
            s_quit_posted = 1;
            PostQuitMessage(0);
            break;
        }
    }
}
