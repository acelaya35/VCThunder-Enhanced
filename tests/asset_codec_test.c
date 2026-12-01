/* asset_codec_test.c -- asset_codec.c on objects built in memory.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * No game data: every texture, model and sound bank here is made by the test
 * in the layout asset_codec.h documents, so the decoder is checked against
 * the layout and the encoder against the decoder.
 */
#include "../src/asset_codec.c"

#include <stdio.h>

static int s_fail, s_pass;

static const char *mtl_tex_path_test(void *ctx, const char *name);

#define CHECK(cond, ...)                                                     \
    do {                                                                     \
        if (cond) {                                                          \
            s_pass++;                                                        \
        } else {                                                             \
            s_fail++;                                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                      \
            printf(__VA_ARGS__);                                             \
            printf("\n");                                                    \
        }                                                                    \
    } while (0)

static void w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void w16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wf(uint8_t *p, float f) { uint32_t u; memcpy(&u, &f, 4); w32(p, u); }

static uint32_t s_rng = 1;
static uint32_t rnd(void)
{
    s_rng = s_rng * 1103515245u + 12345u;
    return s_rng >> 16;
}

/* zlib level 9 of the 2000 bytes rnd() draws from k_alpha: a dynamic-code
 * block, which the PNG writer never makes but every editor does. */
static const char k_alpha[] = "eeeeeeettaaoinshr";
static const uint8_t k_dyn[] = {
    0x78, 0xda, 0x3d, 0x55, 0xcb, 0x8e, 0xc3, 0x40, 0x08, 0xfb, 0x56, 0x0e,
    0x48, 0x70, 0x19, 0x24, 0xe0, 0xff, 0xb5, 0xb6, 0x49, 0xb7, 0xab, 0x6d,
    0x93, 0x0c, 0x4f, 0x63, 0x9c, 0xf5, 0x18, 0x37, 0x6f, 0xf7, 0x74, 0x6f,
    0x5b, 0x5c, 0xef, 0x73, 0xb3, 0x8a, 0x79, 0xb8, 0xf3, 0xe7, 0xfc, 0x6c,
    0xf8, 0x7a, 0xce, 0xc2, 0x6e, 0xbc, 0xdc, 0x82, 0x0f, 0x3b, 0x13, 0xd6,
    0xe3, 0x74, 0x85, 0x3f, 0xae, 0x0b, 0xf6, 0xf0, 0x29, 0x33, 0xdc, 0xe0,
    0xab, 0xd2, 0xf5, 0x7c, 0x91, 0x22, 0x1e, 0x8c, 0x90, 0x6b, 0x9b, 0x36,
    0xaf, 0x0c, 0x51, 0xe5, 0x8c, 0x1f, 0xfe, 0x67, 0x37, 0x93, 0x23, 0x34,
    0x6c, 0xd6, 0x72, 0xbe, 0x93, 0xc2, 0x17, 0x0b, 0xd9, 0x33, 0x45, 0x4e,
    0xb8, 0x2d, 0x42, 0x0c, 0x83, 0x5b, 0x75, 0x33, 0x24, 0xea, 0x0c, 0xdc,
    0x23, 0xcf, 0x33, 0xda, 0xad, 0xb3, 0x81, 0x42, 0x65, 0x4c, 0x54, 0x28,
    0x7b, 0xb6, 0x16, 0x67, 0x31, 0xa8, 0x3d, 0x91, 0x67, 0x18, 0x97, 0x0d,
    0xeb, 0xb8, 0x9f, 0x9c, 0x8d, 0x28, 0xa0, 0x8c, 0x0d, 0x16, 0x8d, 0x92,
    0xd4, 0x17, 0xa2, 0x29, 0xbb, 0xe7, 0xb2, 0x45, 0x7c, 0x66, 0x9b, 0x17,
    0x76, 0xe8, 0xd0, 0xd9, 0x19, 0xd7, 0x97, 0x00, 0xda, 0x35, 0x6d, 0x96,
    0xb0, 0x89, 0x86, 0x7f, 0x3f, 0x34, 0xee, 0x9b, 0xed, 0x05, 0x48, 0x16,
    0xa0, 0x59, 0x5f, 0x44, 0xa7, 0x57, 0x65, 0xb6, 0x09, 0x27, 0x83, 0x07,
    0x50, 0x7a, 0xbd, 0x8d, 0xa4, 0x09, 0x50, 0xce, 0x2a, 0xa3, 0x90, 0xd3,
    0xb7, 0xc2, 0xdf, 0x9c, 0xe7, 0xe6, 0xe1, 0x92, 0x77, 0x8b, 0x82, 0x59,
    0x3b, 0x71, 0xb0, 0xc3, 0x75, 0x47, 0xa0, 0x3d, 0x0e, 0xab, 0x9d, 0x69,
    0xf9, 0xe1, 0x00, 0x99, 0x0b, 0x13, 0xe5, 0x0d, 0xaf, 0x55, 0x7e, 0x05,
    0x87, 0x65, 0xc2, 0x66, 0x01, 0xa2, 0xb1, 0xf5, 0x17, 0x98, 0xf8, 0xbb,
    0x26, 0xfd, 0xbd, 0xad, 0x23, 0x89, 0x83, 0x1a, 0x87, 0xd7, 0x3d, 0x71,
    0x8d, 0x09, 0x40, 0x9b, 0x78, 0x82, 0x9e, 0x16, 0x1c, 0x42, 0x52, 0x8c,
    0x86, 0x53, 0x41, 0x2c, 0x15, 0x9d, 0x06, 0xb7, 0x9d, 0x0e, 0x3a, 0x12,
    0xfe, 0x20, 0x73, 0x06, 0x5f, 0x76, 0xb0, 0x3e, 0x4c, 0xeb, 0x65, 0x8f,
    0x70, 0xc1, 0xac, 0x1c, 0x08, 0xee, 0xf5, 0x62, 0x61, 0xc3, 0xfa, 0x12,
    0xa6, 0xab, 0x11, 0xd9, 0xa0, 0xda, 0xc0, 0xec, 0x71, 0x4b, 0xa3, 0x4e,
    0x3e, 0x05, 0x42, 0x0b, 0xee, 0x68, 0x62, 0xa0, 0x75, 0x8b, 0x0a, 0x84,
    0x96, 0xd1, 0xd9, 0x6f, 0xbd, 0x63, 0x9d, 0x15, 0xf8, 0xf1, 0x5a, 0xf5,
    0xae, 0x20, 0xf1, 0x03, 0x2a, 0x05, 0x10, 0xfb, 0xcb, 0x4e, 0x57, 0xe1,
    0xff, 0xf1, 0xc8, 0xbd, 0xca, 0x1f, 0x65, 0x41, 0x63, 0x56, 0x14, 0x87,
    0xc0, 0xb6, 0x4c, 0x70, 0x1a, 0x41, 0x80, 0x49, 0x85, 0x46, 0xcb, 0x28,
    0x0c, 0x66, 0x65, 0x00, 0x76, 0x06, 0xed, 0xdd, 0x00, 0x50, 0x17, 0x16,
    0x61, 0x82, 0x11, 0x86, 0x47, 0x7b, 0x18, 0xbb, 0x28, 0x86, 0x31, 0x9b,
    0x5f, 0x42, 0x18, 0xbc, 0xe5, 0xb0, 0x77, 0x3e, 0xf2, 0x19, 0x07, 0x20,
    0x12, 0x82, 0x74, 0x56, 0x6c, 0x57, 0xa5, 0x00, 0x9b, 0x51, 0xa7, 0x5a,
    0x4f, 0x02, 0xb3, 0x2b, 0x72, 0x13, 0xe9, 0xb5, 0x2f, 0xbe, 0x92, 0x8f,
    0x6b, 0x77, 0x41, 0x70, 0x41, 0x9f, 0xb0, 0x6c, 0x96, 0xce, 0x33, 0xe0,
    0x5b, 0x28, 0xf7, 0x05, 0x67, 0xf9, 0x44, 0x01, 0x2d, 0xbe, 0xc2, 0x70,
    0x58, 0x78, 0x82, 0xa0, 0x70, 0xab, 0x29, 0xc2, 0xcb, 0x19, 0x93, 0x57,
    0xcd, 0xba, 0xc9, 0xd8, 0x42, 0x31, 0xcb, 0xc8, 0x26, 0x90, 0xd8, 0x99,
    0xe5, 0xc6, 0xa2, 0xdb, 0xe2, 0x21, 0x27, 0x90, 0x35, 0x27, 0x19, 0xbb,
    0xb7, 0xaf, 0xa2, 0x00, 0x09, 0x8d, 0x76, 0xf3, 0x5b, 0x46, 0xd7, 0x3a,
    0x03, 0xc1, 0xdb, 0x7f, 0xee, 0x0f, 0xec, 0x0a, 0x04, 0xc2, 0x1f, 0x50,
    0x01, 0x9c, 0xce, 0xce, 0x8e, 0x2c, 0x38, 0xc4, 0xe3, 0x42, 0xa9, 0xc0,
    0xa1, 0x25, 0x3e, 0xa3, 0x9a, 0x09, 0x79, 0x9c, 0x70, 0x75, 0xd4, 0x9b,
    0x46, 0xd0, 0x11, 0x2e, 0xc3, 0xba, 0x98, 0xb8, 0x39, 0xee, 0x29, 0xcc,
    0x10, 0x08, 0xd5, 0x4b, 0xb5, 0x32, 0x0a, 0xe0, 0xe4, 0xd9, 0x1e, 0x83,
    0x16, 0x04, 0x77, 0x06, 0xe7, 0x2e, 0xf2, 0x18, 0x68, 0x3c, 0x92, 0x45,
    0xeb, 0x10, 0x90, 0x25, 0x6c, 0x2d, 0xea, 0x37, 0xc6, 0x19, 0x81, 0x46,
    0x42, 0x3e, 0xa9, 0x05, 0x92, 0x69, 0xc1, 0x30, 0xb5, 0x96, 0x78, 0x01,
    0x37, 0xed, 0x16, 0x4a, 0xa1, 0x76, 0x7e, 0xd3, 0xe5, 0x3e, 0x02, 0x8e,
    0x44, 0xd3, 0x58, 0x44, 0xb1, 0xe5, 0x9d, 0x2c, 0xb2, 0x48, 0x30, 0x96,
    0x70, 0x88, 0x58, 0x09, 0xc8, 0x7b, 0xfc, 0x18, 0x1a, 0xd9, 0xa5, 0x81,
    0xe1, 0x7a, 0xa2, 0xc8, 0x01, 0x48, 0x9e, 0xdf, 0xf2, 0x88, 0xef, 0xfe,
    0x93, 0xdb, 0x15, 0x4b, 0x4f, 0xc4, 0x39, 0xd9, 0xe4, 0x3d, 0x90, 0x31,
    0x11, 0xe6, 0x68, 0x4e, 0x21, 0x51, 0x4b, 0x75, 0x42, 0x0c, 0x45, 0x44,
    0x97, 0x80, 0xa4, 0x20, 0x9a, 0x0c, 0x05, 0xce, 0xbc, 0x14, 0x12, 0x3a,
    0x5e, 0x21, 0xc0, 0xdd, 0xb1, 0x6f, 0x5a, 0x30, 0x81, 0x37, 0x5a, 0x94,
    0xc6, 0x0e, 0x90, 0xcb, 0x05, 0x9b, 0xd6, 0xd4, 0x1f, 0xb5, 0xb8, 0x38,
    0x08, 0x5c, 0x07, 0x87, 0x4c, 0xd5, 0xff, 0x54, 0x60, 0xa9, 0x71, 0xdf,
    0xde, 0x1e, 0x2f, 0xb0, 0x88, 0xd5, 0xf6, 0xbd, 0x2c, 0x42, 0x02, 0xa2,
    0xdd, 0x8b, 0x60, 0xb3, 0x3b, 0x20, 0x6b, 0x2a, 0x6b, 0x9d, 0xc4, 0xdc,
    0x7a, 0x49, 0xab, 0xd2, 0xb8, 0x3b, 0x90, 0x7b, 0x1d, 0x9e, 0x5e, 0xc7,
    0x03, 0x73, 0x70, 0x56, 0x85, 0x51, 0xd8, 0xd7, 0x30, 0xb4, 0x26, 0x57,
    0x9b, 0x03, 0xf0, 0xf9, 0x9a, 0x69, 0x28, 0xcc, 0x92, 0xf0, 0x48, 0xce,
    0x15, 0xfd, 0x52, 0x7e, 0xb2, 0xad, 0x79, 0x71, 0x40, 0xb4, 0x8c, 0x86,
    0x96, 0xf8, 0xbd, 0x05, 0xd4, 0xae, 0x4b, 0xfc, 0x09, 0x27, 0x62, 0xb4,
    0x25, 0x89, 0xa1, 0x5d, 0x27, 0xf8, 0x7a, 0xab, 0xa0, 0xae, 0x84, 0xce,
    0x33, 0x1e, 0x92, 0xb4, 0x64, 0xd3, 0x42, 0x6c, 0x22, 0x23, 0xc7, 0x86,
    0xea, 0x59, 0xdc, 0x27, 0x91, 0x0e, 0x61, 0xe8, 0x27, 0xe1, 0x3c, 0x2d,
    0xd2, 0x2f, 0x1a, 0xb9, 0x77, 0x89, 0x44, 0x7f, 0xfb, 0x0f, 0x6b, 0xb5,
    0x38, 0xa1,
};

static void test_inflate(void)
{
    uint8_t want[2000], *out = NULL;
    size_t n = 0, i;

    s_rng = 1;
    for (i = 0; i < sizeof want; i++)
        want[i] = (uint8_t)k_alpha[rnd() % 17];
    CHECK((k_dyn[2] >> 1 & 3) == 2, "fixture is a dynamic block");
    CHECK(zinflate(k_dyn, sizeof k_dyn, &out, &n), "dynamic block inflates");
    CHECK(n == sizeof want && out && !memcmp(out, want, n), "dynamic bytes");
    free(out);
    CHECK(!zinflate(k_dyn, sizeof k_dyn / 2, &out, &n), "truncated refused");
    free(out);
}

static void test_png(void)
{
    static const uint32_t dims[][2] = { { 1, 1 }, { 3, 7 }, { 64, 64 },
                                        { 256, 8 } };
    size_t d;

    for (d = 0; d < sizeof dims / sizeof dims[0]; d++) {
        uint32_t w = dims[d][0], h = dims[d][1], bw = 0, bh = 0, i;
        uint8_t *rgba = (uint8_t *)malloc((size_t)w * h * 4), *back = NULL;
        abuf_t png = { 0 };
        char why[64] = "";

        /* Half noise, half flat: both of the matcher's paths. */
        for (i = 0; i < w * h * 4; i++)
            rgba[i] = (uint8_t)(i < w * h * 2 ? rnd() : (i / 4) % 5 * 40);
        CHECK(png_write(&png, rgba, w, h), "png_write %ux%u", w, h);
        CHECK(png_read(png.p, png.n, &back, &bw, &bh, why, sizeof why),
              "png_read %ux%u: %s", w, h, why);
        CHECK(back && bw == w && bh == h && !memcmp(back, rgba, (size_t)w * h * 4),
              "png round trip %ux%u", w, h);
        free(back);
        back = NULL;
        png.p[20] ^= 1;                 /* width, under the CRC we ignore   */
        if (png.n > 60) {
            png.p[png.n - 20] ^= 0xff;  /* inside IDAT                      */
            CHECK(!png_read(png.p, png.n, &back, &bw, &bh, why, sizeof why) ||
                      bw != w,
                  "a damaged PNG is not read as the original");
        }
        free(back);
        abuf_free(&png);
        free(rgba);
    }
}

/* A texture object: header, palette if any, texels from rnd(). */
static uint8_t *make_tex(uint32_t fmt, uint32_t lod_large, uint32_t lod_small,
                         uint32_t aspect, size_t *n, tex_info_t *t)
{
    tex_info_t probe;
    uint8_t *obj;
    uint32_t w, h;
    size_t i, texels = 0, pal;

    memset(&probe, 0, sizeof probe);
    probe.lod_large = lod_large;
    probe.aspect = aspect;
    tex_level_dims(&probe, 0, &w, &h);
    for (i = lod_large; i <= lod_small; i++) {
        uint32_t lw, lh;
        probe.lod_large = (uint32_t)i;
        tex_level_dims(&probe, 0, &lw, &lh);
        texels += (size_t)lw * lh * fmt_bpp(fmt);
    }
    pal = fmt_paletted(fmt) ? 1024 : 0;
    *n = 0x28 + pal + texels;
    obj = (uint8_t *)calloc(1, *n);
    w32(obj, (uint32_t)(*n - 4) | (uint32_t)'T' << 24);
    w32(obj + 0x10, fmt);
    w32(obj + 0x14, w);
    w32(obj + 0x18, h);
    w32(obj + 0x1c, lod_large);
    w32(obj + 0x20, lod_small);
    w32(obj + 0x24, aspect);
    for (i = 0; i < 256 && pal; i++)    /* distinct colours                 */
        w32(obj + 0x28 + 4 * i, 0xff000000u | (uint32_t)(i * 0x010307u & 0xffffffu));
    for (i = 0x28 + pal; i < *n; i++)
        obj[i] = (uint8_t)rnd();
    CHECK(tex_parse(obj, *n, t), "parse fmt %u", fmt);
    return obj;
}

static void test_textures(void)
{
    static const uint32_t fmts[] = { TEX_RGB_332, TEX_A_8, TEX_I_8, TEX_AI_44,
                                     TEX_P_8, TEX_ARGB_8332, TEX_RGB_565,
                                     TEX_ARGB_1555, TEX_ARGB_4444, TEX_AI_88,
                                     TEX_AP_88 };
    size_t f;

    for (f = 0; f < sizeof fmts / sizeof fmts[0]; f++) {
        uint32_t asp;

        for (asp = 0; asp <= 6; asp += 3) {
            tex_info_t t;
            size_t n;
            uint8_t *obj = make_tex(fmts[f], 3, 8, asp, &n, &t);
            uint8_t *rgba = (uint8_t *)malloc((size_t)t.w * t.h * 4);
            uint8_t *rgba2 = (uint8_t *)malloc((size_t)t.w * t.h * 4);
            uint8_t *tx = (uint8_t *)malloc(t.texel_bytes);
            size_t lvl0 = (size_t)t.w * t.h * t.bpp;

            CHECK(t.levels == 6, "fmt %u levels %u", fmts[f], t.levels);
            CHECK(tex_decode(&t, obj, n, rgba), "decode fmt %u", fmts[f]);
            /* Unedited: the game's own texels come back exactly. */
            CHECK(tex_encode(&t, obj, n, rgba, tx), "encode fmt %u", fmts[f]);
            CHECK(!memcmp(tx, obj + t.texel_off, lvl0),
                  "fmt %u aspect %u unedited level 0 is the original", fmts[f], asp);
            /* Edited: whatever is written decodes to what was asked, to the
             * format's precision; re-encoding that is stable. */
            memset(rgba, 0x80, 4);
            CHECK(tex_encode(&t, obj, n, rgba, tx), "encode edited fmt %u", fmts[f]);
            memcpy(obj + t.texel_off, tx, t.texel_bytes);
            CHECK(tex_decode(&t, obj, n, rgba2), "decode edited fmt %u", fmts[f]);
            CHECK(!memcmp(rgba + 4, rgba2 + 4, (size_t)t.w * t.h * 4 - 4),
                  "fmt %u: the untouched texels survive an edit", fmts[f]);
            CHECK(!tex_parse(obj, n - 1, &t), "fmt %u short object refused", fmts[f]);
            free(obj);
            free(rgba);
            free(rgba2);
            free(tx);
        }
    }
    {
        tex_info_t t;
        size_t n;
        uint8_t *obj = make_tex(TEX_RGB_565, 2, 2, 2, &n, &t);

        CHECK(t.w == 64 && t.h == 32, "aspect 2 is 2:1 (%ux%u)", t.w, t.h);
        w32(obj + 0x10, 1);             /* YIQ: not one this reads          */
        CHECK(!tex_parse(obj, n, &t), "unknown format refused");
        free(obj);
    }
}

/* One group, one batch, two triangles over four vertices, one material
 * textured through a reference. The second triangle's stored normal points
 * against its corner order, so it is written the other way round. */
static void test_model(void)
{
    enum { HDR = 17 * 4, GRP = 0xcc, BAT = GRP + 196, POLY = BAT + 12,
           MAT = POLY + 2 * 48, VERT = MAT + 44, UV = VERT + 4 * 24,
           END = UV + 4 * 8 };
    uint8_t obj[4 + END], refs[2 * 16];
    uint8_t *b = obj + 4;
    abuf_t o = { 0 }, m = { 0 };
    static const float v[4][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 },
                                   { 1, 1, 0 } };
    char names[4][R2_NAME_LEN + 1];
    int i;

    memset(obj, 0, sizeof obj);
    memset(refs, 0, sizeof refs);
    w32(obj, END | (uint32_t)'G' << 24);
    w32(b + 4, 1);                      /* groups                           */
    w32(b + 8, 1);                      /* batches                          */
    w32(b + 12, 2);                     /* polygons                         */
    w32(b + 16, 1);                     /* materials                        */
    w32(b + 20, 4);                     /* vertices                         */
    w32(b + 24, 4);                     /* UVs                              */
    w32(b + 40, GRP);
    w32(b + 48, POLY);
    w32(b + 52, MAT);
    w32(b + 56, VERT);
    w32(b + 60, UV);
    w32(b + GRP, 7);                    /* group id                         */
    w32(b + GRP + 4, 1);
    w32(b + GRP + 8, BAT);
    w32(b + BAT, 2);
    w32(b + BAT + 4, POLY);
    w32(b + BAT + 8, MAT);
    w16(b + MAT + 2, 0);                /* UV range 0..3                    */
    w32(b + MAT + 4, 4);
    for (i = 0; i < 4; i++) {
        wf(b + VERT + 24 * i, v[i][0]);
        wf(b + VERT + 24 * i + 4, v[i][1]);
        wf(b + VERT + 24 * i + 8, v[i][2]);
        wf(b + UV + 8 * i, v[i][0]);
        wf(b + UV + 8 * i + 4, v[i][1]);
    }
    /* Game z is negated on export, so a game normal of -z is +z in the OBJ,
     * which is what corners 0,1,2 face there. */
    wf(b + POLY + 24, -1.0f);
    w16(b + POLY + 28, 0); w16(b + POLY + 32, 0);
    w16(b + POLY + 34, 1); w16(b + POLY + 38, 1);
    w16(b + POLY + 40, 2); w16(b + POLY + 44, 2);
    /* Corners 1,2,3 face +z too, but this one says the other side. */
    wf(b + POLY + 48 + 24, 1.0f);
    w16(b + POLY + 48 + 28, 1); w16(b + POLY + 48 + 32, 1);
    w16(b + POLY + 48 + 34, 3); w16(b + POLY + 48 + 38, 3);
    w16(b + POLY + 48 + 40, 2); w16(b + POLY + 48 + 44, 2);
    memcpy(refs, "TBBTESTTX10", 11);
    w32(refs + 12, MAT + 20);
    w32(refs + 16 + 12, POLY);          /* an unnamed fixup is ignored      */

    CHECK(model_materials(obj, sizeof obj, refs, 2, names, 4) == 1, "one material");
    CHECK(!strcmp(names[0], "TBBTESTTX10"), "material texture '%s'", names[0]);
    CHECK(model_to_obj(obj, sizeof obj, refs, 2, "GBBTEST_AH0", "t.mtl",
                       mtl_tex_path_test, NULL, &o, &m), "model converts");
    abuf_put(&o, "", 1);
    abuf_put(&m, "", 1);
    CHECK(strstr((char *)o.p, "mtllib t.mtl\n") != NULL, "mtllib");
    CHECK(strstr((char *)o.p, "v 1 1 -0\n") || strstr((char *)o.p, "v 1 1 0\n"),
          "vertex 3:\n%s", (char *)o.p);
    CHECK(strstr((char *)o.p, "vt 1 0\n") != NULL, "v is flipped for an image");
    CHECK(strstr((char *)o.p, "g group7\n") != NULL, "group named by id");
    CHECK(strstr((char *)o.p, "usemtl m0_TBBTESTTX10\n") != NULL, "usemtl");
    CHECK(strstr((char *)o.p, "f 1/1/1 2/2/1 3/3/1\n") != NULL,
          "agreeing triangle kept:\n%s", (char *)o.p);
    CHECK(strstr((char *)o.p, "f 2/2/2 3/3/2 4/4/2\n") != NULL,
          "disagreeing triangle turned round:\n%s", (char *)o.p);
    CHECK(strstr((char *)m.p, "map_Kd tex/TBBTESTTX10.png\n") != NULL,
          "map_Kd:\n%s", (char *)m.p);
    /* Back again, unedited: the same model. */
    {
        model_built_t mb;
        abuf_t o2 = { 0 }, m2 = { 0 };
        char why[160];

        if (!model_from_obj(obj, sizeof obj, refs, 2, (char *)o.p, o.n - 1, NULL, 0, &mb,
                            why, sizeof why)) {
            CHECK(0, "unedited OBJ rebuilds: %s", why);
            return;
        }
        CHECK(mb.nref == 4, "refs: two batch fixups, the texture, the other fixup (%u)",
              mb.nref);
        CHECK(model_to_obj(mb.obj, mb.obj_n, mb.refs, mb.nref, "GBBTEST_AH0",
                           "t.mtl", mtl_tex_path_test, NULL, &o2, &m2),
              "rebuilt model converts");
        abuf_put(&o2, "", 1);
        CHECK(strstr((char *)o2.p, "f 1/1/1 2/2/1 3/3/1\n") &&
              strstr((char *)o2.p, "f 2/2/2 3/3/2 4/4/2\n"),
              "same faces, same fronts:\n%s", (char *)o2.p);
        CHECK(rd32(mb.obj) >> 24 == 'G' && (rd32(mb.obj) & 0xffffff) == mb.obj_n - 4,
              "object header carries the new size");
        model_built_free(&mb);
        abuf_free(&o2);
        abuf_free(&m2);
    }
    /* As Blender writes it: renumbered, a quad, an object line, a suffixed
     * material, and a new triangle above in a group of its own. */
    {
        static const char blender[] =
            "# Blender\no GBBTEST_AH0_group7\n"
            "v 1 1 -0\nv 0 0 -0\nv 1 0 -0\nv 0 1 -0\nv 0.5 0.5 -2\n"
            "vt 1 0\nvt 0 1\nvt 1 1\nvt 0 0\n"
            "usemtl m0_TBBTESTTX10.001\n"
            "f 2/2 3/3 1/1 4/4\n"
            "o ball\nf 2/2 3/3 5/1\n";
        model_built_t mb;
        abuf_t o2 = { 0 }, m2 = { 0 };
        char why[160];
        const uint8_t *nbase;

        if (!model_from_obj(obj, sizeof obj, refs, 2, blender, sizeof blender - 1,
                            NULL, 0, &mb, why, sizeof why)) {
            CHECK(0, "Blender's OBJ rebuilds: %s", why);
            return;
        }
        nbase = mb.obj + 4;
        CHECK(rd32(nbase + 12) == 3 && rd32(nbase + 20) == 5,
              "3 faces over 5 vertices (%u, %u)", rd32(nbase + 12), rd32(nbase + 20));
        CHECK(rd32(nbase + 8) == 1 && rd32(nbase + 16) == 1,
              "the new face joins the batch of its material");
        /* The new vertex reaches the group's bounds: z -2 in the OBJ is +2. */
        CHECK(rdf(nbase + GRP + 12 + 8) > 0.5f, "group bounds grew (cz %g)",
              rdf(nbase + GRP + 12 + 8));
        CHECK(model_to_obj(mb.obj, mb.obj_n, mb.refs, mb.nref, "GBBTEST_AH0",
                           "t.mtl", NULL, NULL, &o2, &m2), "it converts back");
        abuf_put(&o2, "", 1);
        CHECK(strstr((char *)o2.p, "v 0.5 0.5 -2\n") != NULL, "new vertex kept");
        model_built_free(&mb);
        abuf_free(&o2);
        abuf_free(&m2);
    }
    /* A material of Blender's own, given a texture by the caller. */
    {
        static const char added[] =
            "o GBBTEST_AH0_group7\n"
            "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 1 1 0\nv 0 0 -3\n"
            "vt 0 0\nvt 1 0\nvt 0 1\nvt 1 1\n"
            "usemtl m0_TBBTESTTX10\nf 1/1 2/2 3/3\nf 2/2 4/4 3/3\n"
            "usemtl Material.001\nf 1/1 2/2 5/3\n";
        model_newmat_t nm[2] = { { "Unused", "TNOTUSED_10" },
                                 { "Material.001", "MBBX0000001" } };
        model_built_t mb;
        abuf_t o2 = { 0 }, m2 = { 0 };
        char why[160], names2[4][R2_NAME_LEN + 1];

        if (!model_from_obj(obj, sizeof obj, refs, 2, added, sizeof added - 1,
                            nm, 2, &mb, why, sizeof why)) {
            CHECK(0, "a new material builds: %s", why);
            return;
        }
        CHECK(model_materials(mb.obj, mb.obj_n, mb.refs, mb.nref, names2, 4) == 2,
              "two materials");
        CHECK(!strcmp(names2[0], "TBBTESTTX10") && !strcmp(names2[1], "MBBX0000001"),
              "the old texture follows its table, the new one is named (%s, %s)",
              names2[0], names2[1]);
        CHECK(rd32(mb.obj + 4 + 8) == 2, "a batch for the new material");
        CHECK(model_to_obj(mb.obj, mb.obj_n, mb.refs, mb.nref, "GBBTEST_AH0",
                           "t.mtl", mtl_tex_path_test, NULL, &o2, &m2), "converts back");
        abuf_put(&o2, "", 1);
        abuf_put(&m2, "", 1);
        CHECK(strstr((char *)o2.p, "usemtl m1_MBBX0000001\n") &&
              strstr((char *)m2.p, "map_Kd tex/MBBX0000001.png\n"),
              "exported as the model's own material m1:\n%s", (char *)m2.p);
        CHECK(!strstr((char *)mb.refs, "TNOTUSED"), "an unused material adds nothing");
        model_built_free(&mb);
        abuf_free(&o2);
        abuf_free(&m2);
    }
    {
        model_built_t mb;
        char why[160] = "";
        static const char bad[] = "v 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl m5_X\nf 1 2 3\n";
        CHECK(!model_from_obj(obj, sizeof obj, refs, 2, bad, sizeof bad - 1, NULL, 0, &mb,
                              why, sizeof why) && strstr(why, "material"),
              "a material the model lacks is refused: %s", why);
    }
    abuf_free(&o);
    abuf_free(&m);

    /* A vertex index past the table is refused, not read. */
    w16(b + POLY + 28, 9);
    CHECK(!model_to_obj(obj, sizeof obj, refs, 2, "x", "x.mtl", NULL, NULL,
                        &o, &m), "out-of-range vertex refused");
    abuf_free(&o);
    abuf_free(&m);
    w32(b + 56, 0xfffffff0u);
    CHECK(model_materials(obj, sizeof obj, refs, 2, names, 4) < 0,
          "a table outside the object refused");
}

static void test_tex_build(void)
{
    static const struct { uint32_t w, h, a; uint32_t tw, th, fmt; } cases[] = {
        { 300, 100, 255, 256, 64, TEX_ARGB_1555 },
        { 64, 64, 0, 64, 64, TEX_ARGB_1555 },
        { 10, 200, 128, 8, 64, TEX_ARGB_4444 },     /* 8:1 at most */
        { 1, 1, 255, 1, 1, TEX_ARGB_1555 },
        { 1024, 512, 255, 256, 128, TEX_ARGB_1555 },  /* proportions kept */
    };
    size_t c;

    for (c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        uint32_t w = cases[c].w, h = cases[c].h, tw, th, fmt, i;
        uint8_t *rgba = (uint8_t *)malloc((size_t)w * h * 4), *back;
        abuf_t o = { 0 };
        tex_info_t t;

        for (i = 0; i < w * h; i++) {
            rgba[4 * i] = 200; rgba[4 * i + 1] = 100; rgba[4 * i + 2] = 50;
            rgba[4 * i + 3] = (uint8_t)(i % 2 ? cases[c].a : 255);
        }
        CHECK(tex_build(rgba, w, h, &o, &tw, &th, &fmt), "tex_build %ux%u", w, h);
        CHECK(tw == cases[c].tw && th == cases[c].th && fmt == cases[c].fmt,
              "%ux%u -> %ux%u format %u", w, h, tw, th, fmt);
        CHECK(o.n > 4 && o.p[3] == 'M' && (rd32(o.p) & 0xffffff) == o.n - 4,
              "an M object of its own size");
        CHECK(tex_parse(o.p, o.n, &t) && t.levels >= 1,
              "it parses (%u levels)", t.levels);
        {
            uint32_t lw, lh;
            tex_level_dims(&t, t.levels - 1, &lw, &lh);
            CHECK((lw == 1 || lh == 1) && (t.levels == 1 || lw * lh > 1 ||
                                           tw == th),
                  "smallest level has a short side of 1 (%ux%u)", lw, lh);
        }
        back = (uint8_t *)malloc((size_t)t.w * t.h * 4);
        CHECK(tex_decode(&t, o.p, o.n, back) && abs(back[0] - 200) < 9 &&
              abs(back[1] - 100) < 9 && abs(back[2] - 50) < 9,
              "colour survives (%u %u %u)", back[0], back[1], back[2]);
        free(back);
        free(rgba);
        abuf_free(&o);
    }
}

static void test_places(void)
{
    static const struct { const char *name, *cat, *grp; } r2[] = {
        { "GBBBANSHUP2", "boats", "Banshee" },
        { "TBBDTIDDM10", "boats", "Tidal Blade" },
        { "TBBEXHABU54", "boats", "Common" },
        { "S_SMIDWLOA0", "boats", "Midway" },
        { "TXTTUBEGL40", "tracks", "Thunder Park" },
        { "MZTBLDG__16", "tracks", "Hydro Speedway" },
        { "TJXWATER_10", "tracks", "Lost Island" },
        { "T_FSHARK_10", "shared", "Common" },
        { "GWWHISCSPH0", "menus", "Menus" },
        { "THWHUD_MP60", "hud", "HUD" },
        { "M2WSANDRD20", "attract", "Attract" },
        { "TQ_UNKNOWN0", "other", "Unsorted" },
    };
    static const struct { const char *file, *cat, *grp; } csh[] = {
        { "SAMAZAA0.CSH", "tracks", "Lost Island" },
        { "SLOO1AA0.CSH", "tracks", "Thunder Park" },
        { "SBANSAA0.CSH", "boats", "Banshee" },
        { "SSEC3AA0.CSH", "boats", "Secret 3" },
        { "SCOMMAA0.CSH", "shared", "Common" },
        { "SWRAPAA0.CSH", "menus", "Menus" },
        { "SDIAGAA0.CSH", "other", "Diagnostics" },
    };
    size_t i;

    for (i = 0; i < sizeof r2 / sizeof r2[0]; i++) {
        asset_place_t p;
        asset_place_r2(r2[i].name, &p);
        CHECK(!strcmp(p.category, r2[i].cat) && !strcmp(p.group, r2[i].grp),
              "%s -> %s/%s", r2[i].name, p.category, p.group);
    }
    for (i = 0; i < sizeof csh / sizeof csh[0]; i++) {
        asset_place_t p;
        asset_place_csh(csh[i].file, &p);
        CHECK(!strcmp(p.category, csh[i].cat) && !strcmp(p.group, csh[i].grp),
              "%s -> %s/%s", csh[i].file, p.category, p.group);
    }
}

static void test_offroad(void)
{
    static const struct { const char *name, *cat, *grp; } r2[] = {
        { "GVVKODIAKP0", "trucks", "Kodiak (unlisted)" },
        { "GVVHUMMERH0", "trucks", "Thrasher" },
        { "GVC_RALL1P0", "trucks", "Stinger" },
        { "GVV_NINFL1P", "trucks", "Nitro Ninja" },
        { "GVVNEWRAVP0", "trucks", "Hyena" },
        { "TVX_FLAG_10", "trucks", "Common" },
        { "HJTCNNBALH0", "tracks", "Alpine Air" },
        { "MATSTCAGE10", "tracks", "Cliffhanger" },
        { "T_WDRPC_A20", "shared", "Common" },
        { "TW_NOAI_A10", "menus", "Menus" },
    };
    /* Two records as the game's D objects hold them. */
    static const uint8_t rec[] =
        "BEGIN_RECORD\0\0NO_KEY\0SAMPLE_FULL_PATH\0\0C:\\snd\\sthrashpit-.raw\0"
        "SAMPLE_SIZE\0\2\x10\x00\x00\x00SAMPLE_RATE\0\2\x22\x56\x00\x00"
        "BEGIN_RECORD\0\0NO_KEY\0SAMPLE_FULL_PATH\0\0D:/x/s_harley1--long.raw\0"
        "SAMPLE_RATE\0\2\x09\x3d\x00\x00";
    sample_info_t si[4];
    size_t i;

    for (i = 0; i < sizeof r2 / sizeof r2[0]; i++) {
        asset_place_t p;
        asset_place_offroad(r2[i].name, &p);
        CHECK(!strcmp(p.category, r2[i].cat) && !strcmp(p.group, r2[i].grp),
              "%s -> %s/%s", r2[i].name, p.category, p.group);
    }
    CHECK(tagrec_samples(rec, sizeof rec - 1, si, 4) == 2, "two sample records");
    CHECK(!strcmp(si[0].stem, "STHRASHPIT-") && si[0].size == 16 &&
          si[0].rate == 22050, "first: %s %u %u", si[0].stem, si[0].size, si[0].rate);
    CHECK(!strcmp(si[1].stem, "S_HARLEY1--") && si[1].rate == 15625,
          "second: %s %u (cut to 11)", si[1].stem, si[1].rate);
}

/* An Arctic .wms in YIQ: Y ramps, I adds red, Q adds blue. */
static void test_wms(void)
{
    uint8_t f[40 + 48 + 64 * 64 + 32 * 32];
    uint8_t rgba[64 * 64 * 4], tx[64 * 64 + 32 * 32];
    tex_info_t t;
    int i;

    memset(f, 0, sizeof f);
    w32(f, 0x8005);
    w32(f + 0x10, 64); w32(f + 0x14, 64);
    w32(f + 0x18, 3); w32(f + 0x1c, 2);           /* LODs 2..3: 64, 32  */
    w32(f + 0x20, 3); w32(f + 0x24, TEX_YIQ_422);
    for (i = 0; i < 16; i++)
        f[40 + i] = (uint8_t)(i * 16);
    for (i = 0; i < 4; i++) {
        w32(f + 40 + 16 + 4 * i, (uint32_t)(i * 20) << 18);   /* I: red  */
        w32(f + 40 + 32 + 4 * i, (uint32_t)(i * 20));         /* Q: blue */
    }
    for (i = 0; i < 64 * 64 + 32 * 32; i++)
        f[88 + i] = (uint8_t)rnd();
    CHECK(wms_parse(f, sizeof f, &t) && t.levels == 2 && t.texel_off == 88,
          "wms parses (%u levels, texels at %u)", t.levels, (unsigned)t.texel_off);
    CHECK(tex_decode(&t, f, sizeof f, rgba), "wms decodes");
    {
        uint8_t v = f[88];
        int y = (v >> 4) * 16, r = y + ((v >> 2) & 3) * 20, b = y + (v & 3) * 20;
        CHECK(rgba[0] == (r > 255 ? 255 : r) && rgba[1] == y &&
              rgba[2] == (b > 255 ? 255 : b), "YIQ texel %02x -> %u %u %u", v,
              rgba[0], rgba[1], rgba[2]);
    }
    CHECK(tex_encode(&t, f, sizeof f, rgba, tx) && !memcmp(tx, f + 88, 64 * 64),
          "unedited YIQ comes back exactly");
    rgba[0] = 255; rgba[1] = 0; rgba[2] = 0;
    CHECK(tex_encode(&t, f, sizeof f, rgba, tx), "edited YIQ encodes");
    CHECK(((tx[0] >> 2) & 3) == 3, "pure red takes the most red I (%02x)", tx[0]);
    w32(f + 0x24, TEX_P_8);
    CHECK(!wms_parse(f, sizeof f, &t), "a paletted .wms (none exist) is refused");
}

static void test_sounds(void)
{
    uint8_t bank[16 + 8 + 6 + 10];
    csh_info_t c;
    size_t off, len;
    abuf_t w = { 0 };
    int16_t pcm[3] = { 1, -2, 32767 };
    uint8_t eng[8 + 6];

    memset(bank, 0, sizeof bank);
    memcpy(bank, "CASH", 4);
    w32(bank + 12, 2);
    w32(bank + 16, 6);
    w32(bank + 20, 10);
    CHECK(csh_parse(bank, sizeof bank, &c) && c.count == 2, "bank parses");
    CHECK(c.data_off == 24, "sounds at the end (%u)", (unsigned)c.data_off);
    CHECK(csh_sound(bank, sizeof bank, &c, 1, &off, &len) && off == 30 &&
          len == 10, "second sound at %u+%u", (unsigned)off, (unsigned)len);
    w32(bank + 20, 1000);
    CHECK(!csh_parse(bank, sizeof bank, &c), "lengths past the file refused");

    wav_write(&w, pcm, 3, CSH_RATE);
    CHECK(w.n == 44 + 6 && !memcmp(w.p, "RIFF", 4) && rd32(w.p + 24) == CSH_RATE &&
          rd16(w.p + 44 + 4) == 0x7fff, "wav header and samples");
    abuf_free(&w);

    /* Two WAVs in a bank after a header; one resampled and mixed down. */
    {
        abuf_t bk = { 0 }, a = { 0 }, st = { 0 };
        int16_t s1[4] = { 100, 200, 300, 400 }, s2[8] = { 1, 1, 2, 2, 3, 3, 4, 4 };
        int16_t *m;
        uint32_t bo[4], bl[4], fr = 0;
        uint8_t hdr[64];

        memset(hdr, 0xff, sizeof hdr);
        memcpy(hdr, "DCS 4.0W TEST", 13);
        abuf_put(&bk, hdr, sizeof hdr);
        wav_write(&a, s1, 4, 31250);
        abuf_put(&bk, a.p, a.n);
        abuf_put(&bk, a.p, a.n);
        CHECK(bnk_wavs(bk.p, bk.n, bo, bl, 4) == 2 && bo[0] == 64 &&
              bo[1] == 64 + a.n && bl[1] == a.n, "two WAVs in a bank");
        m = wav_to_mono16(a.p, a.n, 15625, &fr);
        CHECK(m && fr == 2 && m[0] == 100 && m[1] == 300,
              "halved rate takes every other sample (%u: %d %d)", fr,
              m ? m[0] : 0, m ? m[1] : 0);
        free(m);
        /* A stereo WAV: two channels averaged. */
        wav_write(&st, s2, 8, 31250);
        st.p[22] = 2;                   /* mark it stereo: 4 frames of 2   */
        m = wav_to_mono16(st.p, st.n, 31250, &fr);
        CHECK(m && fr == 4 && m[0] == 1 && m[3] == 4, "stereo mixed down");
        free(m);
        abuf_free(&bk);
        abuf_free(&a);
        abuf_free(&st);
    }

    memset(eng, 0, sizeof eng);
    w32(eng + 4, 5);                    /* an odd count rounds down         */
    CHECK(engine_pcm(eng, sizeof eng, &off, &len) && off == 8 && len == 4,
          "engine pcm %u+%u", (unsigned)off, (unsigned)len);
    /* The key is FNV-1a 64, the hash sound_mods.c matches on. */
    CHECK(snd_key("", 0) == 14695981039346656037ULL, "empty key");
    CHECK(snd_key("a", 1) == 0xaf63dc4c8601ec8cULL, "key of 'a'");
}

static const char *mtl_tex_path_test(void *ctx, const char *name)
{
    static char buf[64];
    (void)ctx;
    snprintf(buf, sizeof buf, "tex/%s.png", name);
    return buf;
}

/* A .mif: a header chunk, one model (a quad of two triangles on a 128x64
 * texture, with a bounding sphere), and a chunk that is not a model. */
static int mif_dims_t(void *ctx, const char *tex, uint32_t *w, uint32_t *h)
{
    (void)ctx;
    if (!strcmp(tex, "quad.wms")) { *w = 128; *h = 64; return 1; }
    if (!strcmp(tex, "big.wms")) { *w = 256; *h = 256; return 1; }
    return 0;
}

static const char *mif_path_t(void *ctx, const char *tex)
{
    (void)ctx;
    return !strcmp(tex, "quad.wms") ? "../tex/quad.png" : NULL;
}

static void put32(abuf_t *b, uint32_t v)
{
    uint8_t p[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    abuf_put(b, p, 4);
}

static void putf(abuf_t *b, float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    put32(b, u);
}

static void map_cb(void *ctx, const char *tex, const char *path)
{
    char *out = (char *)ctx;
    snprintf(out, 128, "%s|%s", tex, path);
}

static void test_mif(void)
{
    abuf_t f = { 0 }, o = { 0 }, m = { 0 }, r = { 0 };
    static const float vx[4][5] = {
        { 0, 0, 0, 0, 128 }, { 2, 0, 0, 256, 128 }, { 2, 1, 0, 256, 0 },
        { 0, 1, 0, 0, 0 },
    };
    static const uint32_t tri[2][3] = { { 0, 2, 1 }, { 0, 3, 2 } };
    uint8_t head[96];
    char why[160], maps[128] = "";
    uint32_t i, w, h;
    size_t at;

    memset(head, 0, sizeof head);
    put32(&f, 0xccc0); put32(&f, 8); put32(&f, 7); put32(&f, 0);
    /* the model */
    at = f.n;
    memcpy(head, "\xc1\xcc\0\0", 4);
    memcpy(head + 8, "QUAD", 4);
    head[60] = 21;                      /* (4 - 1) * 7 */
    head[80] = 2;
    head[88] = 1;
    abuf_put(&f, head, sizeof head);
    for (i = 0; i < 4; i++) {
        put32(&f, i ? 0 : 0xffffffffu);
        putf(&f, vx[i][0]); putf(&f, vx[i][1]); putf(&f, vx[i][2]);
        putf(&f, vx[i][3]); putf(&f, vx[i][4]);
        put32(&f, 0xff102030u + i);
    }
    put32(&f, 0);
    for (i = 0; i < 2; i++) {
        put32(&f, i ? 0x80000000u : 0);
        put32(&f, tri[i][0] * 7); put32(&f, tri[i][1] * 7); put32(&f, tri[i][2] * 7);
        put32(&f, 0); put32(&f, 0);
    }
    {
        uint8_t name[36] = "quad.wms";
        abuf_put(&f, name, sizeof name);
    }
    put32(&f, 1); putf(&f, 1); putf(&f, 0.5f); putf(&f, 0); putf(&f, 1.2f);
    f.p[at + 4] = (uint8_t)(f.n - at - 8);
    f.p[at + 5] = (uint8_t)((f.n - at - 8) >> 8);
    put32(&f, 0xccc3); put32(&f, 4); put32(&f, 0x12345678);

    CHECK(mif_models(f.p, f.n) == 1, "one model in the .mif");
    CHECK(mif_to_obj(f.p, f.n, "q.mtl", mif_dims_t, mif_path_t, NULL, &o, &m),
          "a .mif to OBJ");
    abuf_put(&o, "", 1);
    abuf_put(&m, "", 1);
    CHECK(strstr((char *)o.p, "o 01_QUAD\n") && strstr((char *)o.p, "usemtl quad\n") &&
          strstr((char *)o.p, "v 2 1 -0 "), "OBJ names the model and negates z");
    /* 128x64: s 256 is u 1, t 128 is v 1 - 1 */
    CHECK(strstr((char *)o.p, "vt 1 0\n") && strstr((char *)o.p, "vt 0 1\n"),
          "u and v from the texture's size");
    CHECK(strstr((char *)m.p, "newmtl quad\n") && strstr((char *)m.p, "map_Kd ../tex/quad.png"),
          "MTL maps the texture");
    CHECK(mif_from_obj(f.p, f.n, (char *)o.p, o.n - 1, (char *)m.p, m.n - 1,
                       mif_dims_t, NULL, &r, why, sizeof why) &&
          r.n == f.n && !memcmp(r.p, f.p, f.n),
          "an unedited OBJ rebuilds the same .mif (%s)", why);
    abuf_free(&r);

    /* Moved up by 10, and the second triangle on a new 256x256 texture. */
    {
        abuf_t o2 = { 0 };
        const char *p = (const char *)o.p;
        float y;
        const uint8_t *v;

        while (*p) {
            const char *e = strchr(p, '\n');
            size_t l = e ? (size_t)(e - p) + 1 : strlen(p);
            float a, b, c, d, g, k;
            if (sscanf(p, "v %f %f %f %f %f %f", &a, &b, &c, &d, &g, &k) == 6)
                abuf_printf(&o2, "v %g %g %g\n", a, b + 10, c);
            else if (!strncmp(p, "f 1/1 3/3 4/4", 13))
                abuf_printf(&o2, "usemtl shiny\n%.*s", (int)l, p);
            else
                abuf_put(&o2, p, l);
            p += l;
        }
        m.n--;                          /* the test's NUL */
        abuf_printf(&m, "\nnewmtl shiny\nmap_Kd -s 1 1 1 textures/big.png\n");
        CHECK(mif_from_obj(f.p, f.n, (char *)o2.p, o2.n, (char *)m.p, m.n,
                           mif_dims_t, NULL, &r, why, sizeof why),
              "an edited OBJ rebuilds (%s)", why);
        v = r.p + at + 96;
        memcpy(&y, v + 8, 4);
        CHECK(r.p[at + 88] == 2 && y == 10.0f && rd32(v) == 0xffffffffu &&
              rd32(v + 24) == 0xff102030u,
              "two textures; moved; flag and colour kept (%g)", y);
        /* five vertices now: the shared corner has a t for each size */
        CHECK(rd32(r.p + at + 60) / 7 + 1 == 5 && rd32(r.p + at + 80) == 2,
              "vertices %u", rd32(r.p + at + 60) / 7 + 1);
        CHECK(!memcmp(r.p + at + 96 + 5 * 28 + 4 + 2 * 24 + 36, "big.wms", 8),
              "the new texture is named after its map");
        CHECK(!memcmp(r.p + r.n - 12, "\xc3\xcc\0\0", 4), "the other chunk kept");
        /* moved out of the sphere: a new one */
        {
            float cy;
            size_t sp = at + 96 + 5 * 28 + 4 + 2 * 24 + 2 * 36;
            memcpy(&cy, r.p + sp + 8, 4);
            CHECK(rd32(r.p + sp) == 1 && cy == 10.5f, "sphere made again (%g)", cy);
        }
        abuf_free(&o2);
        abuf_free(&r);
    }
    mtl_maps("newmtl a\nmap_Kd -bm 0.5 sub/Hello.PNG\n", 38, map_cb, maps);
    CHECK(!strcmp(maps, "Hello.wms|sub/Hello.PNG"), "map_Kd options skipped (%s)", maps);
    wms_new_dims(300, 40, &w, &h);
    CHECK(w == 256 && h == 32, "new texture size %ux%u", w, h);
    wms_new_dims(1024, 1024, &w, &h);
    CHECK(w == 256 && h == 256, "new texture size capped %ux%u", w, h);
    {
        tex_info_t t;
        abuf_t b = { 0 };
        CHECK(wms_blank(128, 64, &b) && wms_parse(b.p, b.n, &t) && t.w == 128 &&
              t.h == 64 && t.fmt == TEX_ARGB_4444 && t.levels == 4,
              "a blank .wms parses");
        abuf_free(&b);
    }
    abuf_free(&f);
    abuf_free(&o);
    abuf_free(&m);
}

/* A track's ground: one section, two faces, four vertices. */
static void test_ground(void)
{
    abuf_t f = { 0 }, o = { 0 }, m = { 0 }, r = { 0 }, o2 = { 0 };
    uint8_t *head = (uint8_t *)calloc(1, 0x2038 + 8);
    static const float vx[4][5] = {
        { 0, 0, 0, 0, 0 }, { 20, 0, 0, 256, 0 }, { 20, 0, 20, 256, 256 },
        { 0, 0, 20, 0, 256 },
    };
    static const uint32_t tri[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
    uint32_t i;
    char why[200] = "";
    size_t d;
    const char *p;

    if (!head)
        return;
    head[0] = 0xc9; head[1] = 0xcc;
    head[12] = 4; head[16] = 1; head[20] = 1; head[24] = 2; head[28] = 4;
    memcpy(head + 8 + 0x38, "g.wms", 5);
    put32(&f, 0xccc0); put32(&f, 0);
    d = f.n + 8;
    abuf_put(&f, head, 0x2038 + 8);
    put32(&f, 0);                       /* the section: a word, a box */
    for (i = 0; i < 24; i++)
        putf(&f, (float)i);
    put32(&f, 1); put32(&f, 0);         /* count 1: two face numbers */
    put32(&f, 0); put32(&f, 1);
    for (i = 0; i < 2; i++) {
        put32(&f, 0); put32(&f, 0);
        put32(&f, tri[i][0]); put32(&f, tri[i][1]); put32(&f, tri[i][2]);
        put32(&f, 0);
    }
    for (i = 0; i < 4; i++) {
        putf(&f, vx[i][0]); putf(&f, vx[i][1]); putf(&f, vx[i][2]);
        putf(&f, vx[i][3]); putf(&f, vx[i][4]);
        put32(&f, 0xff808080u); put32(&f, 0); put32(&f, 0);
    }
    put32(&f, 7); put32(&f, 7);         /* the grids, as far as this goes */
    wr32(f.p + d - 4, (uint32_t)(f.n - d));
    free(head);

    CHECK(mif_models(f.p, f.n) == 1, "the ground counts as a model");
    CHECK(mif_to_obj(f.p, f.n, "g.mtl", NULL, NULL, NULL, &o, &m), "ground to OBJ");
    abuf_put(&o, "", 1);
    CHECK(strstr((char *)o.p, "o 00_ground\n") != NULL, "named 00_ground");
    CHECK(mif_from_obj(f.p, f.n, (char *)o.p, o.n - 1, (char *)m.p, m.n,
                       NULL, NULL, &r, why, sizeof why) &&
          r.n == f.n && !memcmp(r.p, f.p, f.n), "unedited ground the same (%s)", why);
    abuf_free(&r);
    /* vertex 3 up by 5, and the second face on a new texture */
    for (p = (const char *)o.p; *p; ) {
        const char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) + 1 : strlen(p);
        if (!strncmp(p, "v 0 0 -20 ", 10))
            abuf_printf(&o2, "v 0 5 -20 1 0 0\n");
        else if (!strncmp(p, "f 1/1 4/", 8))
            abuf_printf(&o2, "usemtl new\n%.*s", (int)l, p);
        else
            abuf_put(&o2, p, l);
        p += l;
    }
    abuf_printf(&m, "\nnewmtl new\nmap_Kd snow.png\n");
    CHECK(mif_from_obj(f.p, f.n, (char *)o2.p, o2.n, (char *)m.p, m.n,
                       NULL, NULL, &r, why, sizeof why) && r.n == f.n,
          "edited ground rebuilds (%s)", why);
    if (r.n == f.n) {
        size_t sect = d + 0x2038, face = sect + 108 + 8, vtx = face + 48;
        float y, hy;
        memcpy(&y, r.p + vtx + 3 * 32 + 4, 4);
        memcpy(&hy, r.p + sect + 4 + 12 * 2 + 4, 4);   /* corner 2: hi y */
        CHECK(rd32(r.p + d + 12) == 2 && !memcmp(r.p + d + 0x38 + 32, "snow.wms", 9),
              "a second texture name");
        CHECK(rd32(r.p + face + 24 + 20) == 1 && rd32(r.p + face + 20) == 0,
              "the second face on it");
        CHECK(y == 5.0f && rd32(r.p + vtx + 3 * 32 + 20) == 0xffff0000u,
              "moved and recoloured");
        CHECK(hy == 5.0f, "the section's box grew (%g)", hy);
    }
    abuf_free(&r);
    abuf_free(&o2);
    abuf_free(&f);
    abuf_free(&o);
    abuf_free(&m);
}

int main(void)
{
    test_inflate();
    test_png();
    test_textures();
    test_model();
    test_tex_build();
    test_places();
    test_offroad();
    test_wms();
    test_sounds();
    test_mif();
    test_ground();
    printf("asset codec: %d passed, %d failed\n", s_pass, s_fail);
    return s_fail != 0;
}
