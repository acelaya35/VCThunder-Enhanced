/* asset_codec.h -- Hydro Thunder's R2 assets, decoded without the game.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * Pure byte-in, byte-out code with no Win32 and no globals, so the same file
 * is the extractor's decoder, the loader's encoder and a unit test's subject.
 * Every reader takes a length and refuses what does not fit in it: these
 * bytes come from a file the user supplied.
 *
 * Layouts (all little-endian; "base" is an object's first byte after its
 * 4-byte u24 size + type-letter header, and every offset an object stores is
 * relative to its base):
 *
 *   HT.R2      header 0x88 bytes: +0x20 directory offset, +0x2c entry count.
 *              Directory entries are 76 bytes: offset, size (excludes the
 *              4-byte header), reference count, then a 12-byte name. An
 *              object's references follow it at offset+size+8, 16 bytes
 *              each: a 12-byte name and the base offset its pointer patches.
 *   texture    T/M objects. Base +0x0c Glide format, +0x10 width, +0x14
 *              height, +0x18 large LOD, +0x1c small LOD, +0x20 aspect, then
 *              a 1024-byte palette for P_8/AP_88, then every LOD's texels
 *              from the largest down.
 *   model      G objects. Base u32 words: [1] groups, [2] batches,
 *              [3] polygons, [4] materials, [5] vertices, [6] UVs, [10] group table,
 *              [12] polygons, [13] materials, [14] vertices, [15] UVs.
 *              Groups are 196 bytes (id, batch count, batch table); a batch
 *              is 12 bytes (polygon count, first polygon, material); a
 *              polygon is 48 bytes with its normal at +16 and corners at
 *              +28 as (vertex, colour, uv) u16 triples; a vertex is 24 bytes
 *              with x,y,z first; a UV is two floats; a material is 44 bytes
 *              with its texture pointer at +20.
 *   CSH        "CASH", entry count at +12, lengths from +16, and the sounds
 *              packed at the end of the file: 16-bit mono at 31250 Hz.
 *   S object   in HT.R2: an engine loop, u32 byte count then 16-bit mono at
 *              15625 Hz.
 */
#ifndef ASSET_CODEC_H
#define ASSET_CODEC_H

#include <stddef.h>
#include <stdint.h>

#define R2_HEADER_SIZE   0x88u
#define R2_DIRENT_SIZE   76u
#define R2_REF_SIZE      16u
#define R2_NAME_LEN      12u

#define CSH_RATE         31250u
#define ENGINE_RATE      15625u

/* ---- growable byte buffer ---------------------------------------------- */
typedef struct {
    uint8_t *p;
    size_t   n, cap;
    int      oom;                       /* sticky: a failed grow            */
} abuf_t;

void abuf_free(abuf_t *b);
void abuf_put(abuf_t *b, const void *p, size_t n);
void abuf_printf(abuf_t *b, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

/* ---- archive ------------------------------------------------------------ */
typedef struct {
    char     name[R2_NAME_LEN + 1];
    uint32_t off, size, nref;
} r2_entry_t;

/* 0 when the header is not an R2's. */
int  r2_header(const uint8_t *hdr, size_t n, uint32_t *dir_off,
               uint32_t *count);
void r2_entry(const uint8_t rec[R2_DIRENT_SIZE], r2_entry_t *e);

/* Where an asset goes under the export root: a category ("tracks", "boats",
 * "shared", "menus", "attract", "hud" or "other") and a display group
 * ("Thunder Park", "Banshee", "Common"...). From an R2 name, or a CSH file
 * name such as SBANSAA0.CSH. */
typedef struct {
    const char *category;
    const char *group;
} asset_place_t;

void asset_place_r2(const char *name, asset_place_t *out);
void asset_place_csh(const char *file, asset_place_t *out);
/* Offroad Thunder's GD3.R2: tracks by the second letter, trucks (V) by the
 * model code, menus (W), the HUD (H), shared (_) and the battle modes (G). */
void asset_place_offroad(const char *name, asset_place_t *out);

/* Offroad's sample records: tagged D objects (BEGIN_RECORD, then a name,
 * a type byte -- 0 a string, 2 a u32 -- and the value) giving each sample's
 * source path, size and rate. stem is the path's file name without its
 * extension, upper case, cut to 11: the S object's name. Returns how many
 * were written. */
typedef struct {
    char     stem[R2_NAME_LEN + 1];
    uint32_t size, rate;
} sample_info_t;

int tagrec_samples(const uint8_t *p, size_t n, sample_info_t *out, int max);

#define OFFROAD_GUESS_RATE 22050u       /* a sample no record gives a rate */

/* ---- textures ----------------------------------------------------------- */
enum {
    TEX_RGB_332 = 0, TEX_YIQ_422 = 1, TEX_A_8 = 2, TEX_I_8 = 3, TEX_AI_44 = 4, TEX_P_8 = 5,
    TEX_ARGB_8332 = 8, TEX_AYIQ_8422 = 9, TEX_RGB_565 = 10, TEX_ARGB_1555 = 11,
    TEX_ARGB_4444 = 12, TEX_AI_88 = 13, TEX_AP_88 = 14
};

typedef struct {
    uint32_t fmt, w, h;                 /* w, h: the largest level          */
    uint32_t lod_large, lod_small, aspect;
    uint32_t bpp;                       /* bytes per texel                  */
    uint32_t levels;
    size_t   texel_bytes;               /* every level                      */
    size_t   pal_off, texel_off;        /* in the object, header included   */
} tex_info_t;

/* obj is the whole object, header included. 0 on any inconsistency. */
int    tex_parse(const uint8_t *obj, size_t n, tex_info_t *t);
void   tex_level_dims(const tex_info_t *t, uint32_t level, uint32_t *w,
                      uint32_t *h);
/* The largest level as RGBA8, w*h*4 bytes. */
int    tex_decode(const tex_info_t *t, const uint8_t *obj, size_t n,
                  uint8_t *rgba);
/* RGBA8 of the largest level back into the object's own format, every
 * level rebuilt by 2x2 averaging; paletted formats keep the object's
 * palette and take the nearest entry. Writes t->texel_bytes into texels. */
int    tex_encode(const tex_info_t *t, const uint8_t *obj, size_t n,
                  const uint8_t *rgba, uint8_t *texels);

/* A new mipmapped ('M') texture object from RGBA8 of any size: the largest
 * power of two in each direction up to 256, no more than 8:1, area
 * averaged; ARGB 1555, or 4444 for soft alpha, as the game's own are,
 * mipmapped down to a short side of 1. The whole object, header included,
 * is appended to out. */
int tex_build(const uint8_t *rgba, uint32_t w, uint32_t h, abuf_t *out,
              uint32_t *ow, uint32_t *oh, uint32_t *ofmt);

/* The key the renderer knows a texture by in texture memory: FNV-1a 64 over
 * its Glide format, its largest level's width and height (each a u32,
 * little-endian) and that level's texel bytes. renderer/core/hd.c's
 * vgl_hd_key is the same function. */
uint64_t tex_hd_key(uint32_t fmt, uint32_t w, uint32_t h, const uint8_t *texels,
                    size_t bytes);
/* RGBA8 of w x h, area-averaged into tw x th (no larger). */
void rgba_shrink(const uint8_t *src, uint32_t w, uint32_t h, uint8_t *dst,
                 uint32_t tw, uint32_t th);

/* Arctic Thunder's .wms: a 40-byte header (u32s: +0x10 width, +0x14
 * height, +0x18 small LOD, +0x1c large LOD, +0x20 aspect, +0x24 Glide
 * format), the 48-byte packed NCC table for the YIQ formats, then each
 * level's texels from the largest. tex_decode and tex_encode take the file
 * as the object; YIQ texels are matched against the file's own table. */
int wms_parse(const uint8_t *f, size_t n, tex_info_t *t);

/* ---- PNG ---------------------------------------------------------------- */
/* A Hydro course's letter (the second of its textures' names) from its
 * name, code or letter, 0 if none; and its name from the letter. */
char asset_track_letter(const char *name);
const char *asset_track_name(char letter);

/* RGBA8 in, a PNG out (deflate with fixed codes). */
int png_write(abuf_t *out, const uint8_t *rgba, uint32_t w, uint32_t h);
/* Any non-interlaced 8- or 16-bit PNG to RGBA8; *rgba is malloc'd. A
 * message for the user in why on failure. */
int png_read(const uint8_t *png, size_t n, uint8_t **rgba, uint32_t *w,
             uint32_t *h, char *why, size_t whysz);

/* zlib stream inflate, for png_read and its test. *out is malloc'd. */
int zinflate(const uint8_t *z, size_t n, uint8_t **out, size_t *outn);

/* ---- models ------------------------------------------------------------- */
/* Texture names a model's materials use, in material order; "" for an
 * untextured one. names must hold nmat entries; returns nmat or -1. */
int model_materials(const uint8_t *obj, size_t n, const uint8_t *refs,
                    uint32_t nref, char (*names)[R2_NAME_LEN + 1],
                    int max_names);
/* OBJ and MTL text. mtl_name is the .mtl file name the OBJ refers to;
 * tex_path(name) gives the path an MTL map_Kd uses for a texture, or NULL
 * to leave the material untextured. Right-handed, +Y up. */
int model_to_obj(const uint8_t *obj, size_t n, const uint8_t *refs,
                 uint32_t nref, const char *model_name, const char *mtl_name,
                 const char *(*tex_path)(void *ctx, const char *name),
                 void *ctx, abuf_t *obj_out, abuf_t *mtl_out);

/* A model rebuilt from an edited OBJ (as model_to_obj wrote it, or as
 * Blender exports it): the whole object, header included, and its new
 * reference table. Groups and materials are those of the original; a face
 * names its material as m<k>_..., and a group as group<id>. */
typedef struct {
    uint8_t *obj;
    size_t   obj_n;
    uint8_t *refs;
    uint32_t nref;
} model_built_t;

/* A material the model did not have: the OBJ's usemtl name, and the HT.R2
 * texture it shows (one of the game's, or one the caller adds). It copies
 * the model's first textured material. */
typedef struct {
    const char *mtl;
    char        tex[R2_NAME_LEN + 1];
} model_newmat_t;

int  model_from_obj(const uint8_t *obj, size_t n, const uint8_t *refs,
                    uint32_t nref, const char *text, size_t text_n,
                    const model_newmat_t *extra, unsigned nextra,
                    model_built_t *out, char *why, size_t whysz);
void model_built_free(model_built_t *b);

/* ---- material classes --------------------------------------------------- */
/* What a texture is a picture of, for the renderer's material effects; the
 * numbers are the renderer's VGL_MAT_*. */
enum { MAT_NONE, MAT_WATER, MAT_WATERFALL, MAT_GRASS, MAT_SAND, MAT_ROCK,
       MAT_EMISSIVE, MAT_COUNT };
/* A guess from the largest level's RGBA: its colour (hue, saturation and
 * brightness, weighted by saturation), how rough it is, whether its detail
 * runs in vertical streaks, and whether it is a cut-out (then none). */
int         tex_material_class(const uint8_t *rgba, uint32_t w, uint32_t h);
/* A ground texture's kind: grass, sand or rock, by which its pixels
 * mostly are (grass from a quarter green). */
int         tex_terrain_class(const uint8_t *rgba, uint32_t w, uint32_t h);
/* Hydro's track textures: water by their names' group (the four letters
 * after the track and kind: WAT1, WATR), none for the groups that are
 * made things (buildings, signs, the sky...) and for any cut-out (the
 * game's own vines and palms); everything else by tex_terrain_class, rock
 * only where rough. -1 when there is nothing to go on. */
int         hydro_material_class(const char *name, const uint8_t *rgba,
                                 uint32_t w, uint32_t h);
const char *tex_material_name(int cls);
/* "water", "grass"...; -1 when the word is not one. */
int         tex_material_parse(const char *word);

/* ---- Arctic's .mif models ----------------------------------------------- */
/* A .mif is chunks (tag 0xccc0..0xccc9, size, then size bytes); the models
 * are 0xccc1 chunks: a 96-byte header (name at 8, (vertices-1)*7 at 60,
 * faces at 80, textures at 88), 28-byte vertices (flag, x y z, s t in
 * texels of a 256-wide long side, ARGB), a word, 24-byte faces (flag, three
 * vertex word offsets, texture twice), 36-byte texture names, and maybe a
 * sphere count and spheres. A texture's size, for its s and t: 0 when the
 * name is unknown (it is then taken as square). */
typedef int (*mif_dims_fn)(void *ctx, const char *tex, uint32_t *w, uint32_t *h);
/* A texture's path for the MTL, relative to the OBJ. */
typedef const char *(*mif_path_fn)(void *ctx, const char *tex);
/* Its models with faces (0: none, so no OBJ). */
int mif_models(const uint8_t *f, size_t n);
/* Every model as one OBJ, an "o NN_NAME" each, z negated and v flipped,
 * with its vertex colours; materials named after their textures. */
int mif_to_obj(const uint8_t *f, size_t n, const char *mtl_name,
               mif_dims_fn dims, mif_path_fn path, void *ctx,
               abuf_t *obj, abuf_t *mtl);
/* The .mif with each model the OBJ has (by its NN_) rebuilt from it; the
 * rest as they were. A material's texture is its map_Kd's file name as a
 * .wms, else the material's name. why: what failed. */
int mif_from_obj(const uint8_t *f, size_t n, const char *obj, size_t obj_n,
                 const char *mtl, size_t mtl_n, mif_dims_fn dims, void *ctx,
                 abuf_t *out, char *why, size_t why_sz);
/* Each texture the MTL's materials draw from: its .wms name and the
 * map_Kd path as written. */
void mtl_maps(const char *mtl, size_t n,
              void (*cb)(void *ctx, const char *tex, const char *path),
              void *ctx);
/* A new texture's size for a w x h picture: powers of two, at most 256,
 * no more than 8:1. */
void wms_new_dims(uint32_t pw, uint32_t ph, uint32_t *w, uint32_t *h);
/* A blank ARGB4444 .wms of that size, with its levels, for tex_encode. */
int wms_blank(uint32_t w, uint32_t h, abuf_t *out);

/* ---- sounds ------------------------------------------------------------- */
/* A WAV's format and samples: 0 unless it is PCM. */
int wav_parse(const uint8_t *w, size_t n, uint32_t *rate, uint32_t *channels,
              uint32_t *bits, size_t *data_off, size_t *data_n);
/* A 16-bit PCM WAV, mono or stereo, as 16-bit mono at rate (linear
 * resampling); malloc'd, *frames set. NULL when it is not one. */
int16_t *wav_to_mono16(const uint8_t *w, size_t n, uint32_t rate,
                       uint32_t *frames);
/* Arctic's .bnk sound banks: a playlist header, then the sounds as whole
 * RIFF WAVs, back to back. Each one's offset and length (header to end). */
int bnk_wavs(const uint8_t *f, size_t n, uint32_t *off, uint32_t *len, int max);

/* The content key a sound is replaced by: FNV-1a 64 of its PCM bytes. */
uint64_t snd_key(const void *pcm, size_t bytes);
/* A 16-bit mono WAV. */
void wav_write(abuf_t *out, const int16_t *pcm, uint32_t frames,
               uint32_t rate);

typedef struct {
    uint32_t count;
    size_t   data_off;                  /* first sound                      */
} csh_info_t;

int csh_parse(const uint8_t *f, size_t n, csh_info_t *c);
/* Sound i's position and length in bytes. */
int csh_sound(const uint8_t *f, size_t n, const csh_info_t *c, uint32_t i,
              size_t *off, size_t *len);
/* An engine S object's PCM, from its whole object. */
int engine_pcm(const uint8_t *obj, size_t n, size_t *off, size_t *len);

#endif
