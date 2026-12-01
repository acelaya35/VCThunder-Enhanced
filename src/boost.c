/* boost.c -- [graphics] boost_effect: what a long boost feels like.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * Three effects, at the one level, all off by default and both driven by the local racer's boost
 * as game.h's boost_* chain reports it (boost_detect(), the detector the
 * force feedback uses, with a state of its own):
 *
 *  - The field of view widens while the boost fires and eases back after.
 *    Hydro only: it sets its FOV when a camera starts and never again, so the
 *    viewport is re-set here as the widening moves, through widescreen.c's
 *    hook on _viewport_InitToFullScreen, the block's only writer. Offroad
 *    already widens its own -- _race_UpdateDynamics adds _Racer_fDeltaFOV
 *    times a racer term every frame -- and a second widening on top of the
 *    game's would count the same speed twice.
 *  - The picture's edges streak outward while the boost fires: the GPU
 *    renderer's speed blur (vglSpeedBlur), which eases it in and out.
 *  - The sound muffles as a boost goes on: a low-pass that closes over
 *    BOOST_G_RAMP_S of continuous boost and opens again quickly after
 *    (audio.c). Both titles; it shapes the mix, never a voice.
 *
 * Once a tick, from the game's own swap: the viewport is game state, so the
 * in-between pictures blend its frustum between two ticks' widenings and the
 * change is as smooth at 240 Hz as at 30. The times are the game's clock,
 * which a pause holds.
 */
#include "vcthunder.h"
#include "glide_int.h"
#include "io.h"

#include <math.h>
#include <string.h>

#define BOOST_FOV_TAU_IN_S   0.14f      /* widening: about half in 0.1 s     */
#define BOOST_FOV_TAU_OUT_S  0.28f
#define BOOST_G_RAMP_S      20.0f       /* the muffle closes over this boost */
#define BOOST_G_TAU_OUT_S    0.42f

static const struct {
    const char *name;
    float fov_deg, muffle;
} k_levels[] = {
    { "subtle",   6.0f, 0.45f },
    { "normal",  12.0f, 0.72f },
    { "intense", 18.0f, 0.95f },
};

static int            s_on, s_fov_on, s_blur_on;
static int            s_blur_sent = -1;
static float          s_fov_max_deg, s_muffle_max;
static float          s_fov_deg, s_g, s_g_sent = -1.0f;
static int            s_bin_sent;
static uint64_t       s_last_ticks;
static boost_detect_t s_det;
static unsigned       s_fired;

static int level(float *fov_deg, float *muffle)
{
    unsigned i;

    for (i = 0; i < sizeof k_levels / sizeof k_levels[0]; i++)
        if (!_stricmp(g_cfg.boost_effect, k_levels[i].name)) {
            *fov_deg = k_levels[i].fov_deg;
            *muffle = k_levels[i].muffle;
            return 1;
        }
    return 0;
}

int boost_wants_fov(void)
{
    float f, m;

    return G && !strcmp(G->id, "hydro") && level(&f, &m) && f > 0.0f;
}

void boost_install(void)
{
    if (!level(&s_fov_max_deg, &s_muffle_max))
        return;                         /* off: nothing runs */
    s_blur_on = 1;
    if (!game_require("boost effect", "the boost chain (game.h boost_*)",
                      G->boost_root && G->boost_kind ? G->boost_root : 0))
        return;
    s_on = 1;
    s_fov_on = boost_wants_fov();
    LOGI("boost effect: the picture's edges streak while boosting (the GPU "
         "renderer's speed blur)");
    LOGI("boost effect: %s; %s, the sound muffled by up to %.0f%% over a "
         "%.0f s boost", g_cfg.boost_effect,
         s_fov_on ? "the view widens while boosting" :
         "the game's own FOV (it already widens with speed)",
         100.0 * s_muffle_max, (double)BOOST_G_RAMP_S);
}

void boost_frame(void)
{
    uint64_t now = timebase_ticks();
    float dt = 1.0f / 30.0f, target, tau;
    int firing, bin;

    if (!s_on)
        return;
    if (s_last_ticks && now > s_last_ticks)
        dt = (float)((double)(now - s_last_ticks) / (double)timebase_hz());
    s_last_ticks = now;
    if (dt > 0.1f)
        dt = 0.1f;                      /* a load or a pause is not a ramp */

    firing = boost_detect(&s_det, io_clock_ms());
    if (firing && s_g == 0.0f)
        s_fired++;

    s_g = firing ? s_g + dt / BOOST_G_RAMP_S
                 : s_g * expf(-dt / BOOST_G_TAU_OUT_S);
    if (s_g > 1.0f)
        s_g = 1.0f;
    if (!firing && s_g < 0.002f)
        s_g = 0.0f;
    /* The speed blur: on while the boost fires, the renderer easing it at
     * the level the host passed it (VCGLIDE_SPEED_BLUR). */
    if (s_blur_on) {
        int want = firing ? 1000 : 0;
        if (want != s_blur_sent) {
            s_blur_sent = want;
            glide_speed_blur(want);
        }
    }
    if (fabsf(s_g - s_g_sent) > 0.001f || (s_g == 0.0f && s_g_sent != 0.0f)) {
        s_g_sent = s_g;
        audio_set_boost_muffle(s_g * s_muffle_max);
    }

    if (!s_fov_on)
        return;
    target = firing ? s_fov_max_deg : 0.0f;
    tau = target > s_fov_deg ? BOOST_FOV_TAU_IN_S : BOOST_FOV_TAU_OUT_S;
    s_fov_deg += (target - s_fov_deg) * (1.0f - expf(-dt / tau));
    if (!firing && s_fov_deg < 0.02f)
        s_fov_deg = 0.0f;
    bin = (int)lroundf(s_fov_deg * (65536.0f / 360.0f));
    if (bin != s_bin_sent && ws_set_fov_boost(bin))
        s_bin_sent = bin;
}
