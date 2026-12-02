/* gpu_shader.hlsl -- SDL GPU implementation of vcglide's measured pipeline.
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * This is project-authored HLSL, compiled to DXBC by Microsoft's D3DCompiler
 * at build time (`make shaders`, committed as gpu_shader_dxbc.h; every entry
 * point is listed in gpu_shaders.def). SDL_GPU consumes that DXBC on its
 * Direct3D 12 backend. The C side deliberately sends decoded RGBA texture
 * levels, so Glide texture-memory formats continue to have one authority:
 * core/tex.c.
 */

/* Consecutive triangles which share resolved GPU state are submitted as one
 * draw. 64 is a command-amortisation capacity, not a Glide constant: the
 * measured Offroad race trace has runs as long as 240 triangles, while its
 * mean strict run is 6.52. The C side pushes only the vectors actually used. */
#define GPU_BATCH_TRIANGLES 64

cbuffer VSData : register(b0, space1)
{
    float4 vd[GPU_BATCH_TRIANGLES * 12];
};

cbuffer VSSurface : register(b1, space1)
{
    float4 vs_surface;
};

cbuffer PSData : register(b0, space3)
{
    uint4 pd[58];
};

Texture2D tex0 : register(t0, space2);
SamplerState smp0 : register(s0, space2);
Texture2D tex1 : register(t1, space2);
SamplerState smp1 : register(s1, space2);
Texture2D tex2 : register(t2, space2);
SamplerState smp2 : register(s2, space2);
Texture2D tex3 : register(t3, space2);
SamplerState smp3 : register(s3, space2);

struct MainOut
{
    float4 pos   : SV_Position;
    float4 color : TEXCOORD0;
    float  oow   : TEXCOORD1;
    float4 stw   : TEXCOORD2;
    nointerpolation uint3 dynamic_state : TEXCOORD3;
};

MainOut main_vs(uint id : SV_VertexID)
{
    MainOut o;
    float4 a = vd[id * 4 + 0];
    float4 b = vd[id * 4 + 1];
    float4 c = vd[id * 4 + 2];
    float4 d = vd[id * 4 + 3];
    float2 surface = vs_surface.xy;

    o.pos = float4(a.x * (2.0 / surface.x) - 1.0,
                   1.0 - a.y * (2.0 / surface.y), 0.0, 1.0);
    o.color = float4(a.z, a.w, b.x, b.y);
    o.oow = b.z;
    o.stw = float4(b.w, c.x, c.y, c.z);
    o.dynamic_state = asuint(d.xyz);
    return o;
}

struct CopyOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

CopyOut copy_vs(uint id : SV_VertexID)
{
    CopyOut o;
    float2 xy;
    if (id == 0) xy = float2(vd[0].x, vd[0].y);
    else if (id == 1) xy = float2(vd[0].z, vd[0].y);
    else if (id == 2) xy = float2(vd[0].x, vd[0].w);
    else xy = float2(vd[0].z, vd[0].w);
    o.uv = float2(id == 1 || id == 3, id >= 2);
    o.pos = float4(xy.x * 2.0 - 1.0, 1.0 - xy.y * 2.0, 0.0, 1.0);
    return o;
}

uint mul8(uint a, uint b)
{
    uint p = a * b;
    return (p + 128 + ((p + 128) >> 8)) >> 8;
}

int combine_i(uint fn, uint fac, int other, int local, int local_a, uint inv)
{
    int a = 0, b = 0;
    if (fn == 1) b = local;
    else if (fn == 2) b = local_a;
    else if (fn == 3) a = other;
    else if (fn == 4) { a = other; b = local; }
    else if (fn == 5) { a = other; b = local_a; }
    else if (fn == 6) a = other - local;
    else if (fn == 7) { a = other - local; b = local; }
    else if (fn == 8) { a = other - local; b = local_a; }
    else if (fn == 9) { a = -local; b = local; }
    else if (fn == 10) { a = -local; b = local_a; }
    int scaled = a >= 0 ? int(mul8(fac, uint(a))) : -int(mul8(fac, uint(-a)));
    int outv = clamp(scaled + b, 0, 255);
    return inv != 0 ? 255 - outv : outv;
}

uint factor_i(uint fac, int local, int local_a, int other_a,
              int sel4, int sel5)
{
    int v = 0;
    uint sel = fac & 7;
    if (sel == 1) v = local;
    else if (sel == 2) v = other_a;
    else if (sel == 3) v = local_a;
    else if (sel == 4) v = sel4;
    else if (sel == 5) v = sel5;
    return uint((fac & 8) != 0 ? 255 - v : v);
}

bool cmp_i(uint fn, uint src, uint dst)
{
    if (fn == 0) return false;
    if (fn == 1) return src < dst;
    if (fn == 2) return src == dst;
    if (fn == 3) return src <= dst;
    if (fn == 4) return src > dst;
    if (fn == 5) return src != dst;
    if (fn == 6) return src >= dst;
    return true;
}

uint first_level(uint mask)
{
    [unroll] for (uint i = 0; i <= 8; ++i)
        if ((mask & (1u << i)) != 0) return i;
    return 0;
}

/* The nearest level this unit HOLDS to a requested one, with the tie going to
 * the sharper level, which is what select_level's strict `<` does on the
 * reference side. A forced level may be absent from one half of a split
 * chain, which is the whole reason this is not `want`. */
uint forced_level(uint mask, uint want)
{
    uint best = 99, level = first_level(mask);
    [unroll] for (uint i = 0; i <= 8; ++i) {
        if ((mask & (1u << i)) != 0) {
            uint d = i > want ? i - want : want - i;
            if (d < best) { best = d; level = i; }
        }
    }
    return level;
}

uint nearest_level(float lod, uint mask, uint large_lod, uint small_lod,
                   bool mipmap, out uint frac)
{
    /* FORCELOD: always the sharpest level the unit holds, or, above one, the
     * diagnostic level N-1. Mipmapping being disabled asks for the same thing.
     * tex.c select_level is the authority and this mirrors it. */
    uint forcelod = pd[18].x;
    if (forcelod != 0 || !mipmap) {
        frac = 0;
        return forced_level(mask, min(forcelod > 1u ? forcelod - 1u
                                                    : first_level(mask), 8u));
    }
    lod = clamp(lod, float(large_lod), float(small_lod));
    float best = 1.0e30;
    uint level = first_level(mask);
    [unroll] for (uint i = 0; i <= 8; ++i) {
        if ((mask & (1u << i)) != 0) {
            float d = abs(lod - float(i));
            if (d < best) { best = d; level = i; }
        }
    }
    frac = uint(clamp(best, 0.0, 1.0) * 255.0 + 0.5);
    return level;
}

struct TexResult { uint4 c; uint frac; float2 uv; float mip; };

/* Catmull-Rom from nine bilinear taps (the two middle taps of each axis
 * merged into one, their weights being both positive), so the sampler's own
 * address mode holds at the texture's edges exactly as for the plain tap. */
float3 catmull_rom_tex(Texture2D t, SamplerState s, float2 uv, float2 size,
                       float level)
{
    float2 p = uv * size;
    float2 p1 = floor(p - 0.5) + 0.5;
    float2 f = p - p1;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;
    float2 p0 = (p1 - 1.0) / size, p3 = (p1 + 2.0) / size;
    float2 p12 = (p1 + w2 / w12) / size;
    float3 c = 0.0;
    c += (t.SampleLevel(s, float2(p0.x,  p0.y), level).rgb * w0.x +
          t.SampleLevel(s, float2(p12.x, p0.y), level).rgb * w12.x +
          t.SampleLevel(s, float2(p3.x,  p0.y), level).rgb * w3.x) * w0.y;
    c += (t.SampleLevel(s, float2(p0.x,  p12.y), level).rgb * w0.x +
          t.SampleLevel(s, float2(p12.x, p12.y), level).rgb * w12.x +
          t.SampleLevel(s, float2(p3.x,  p12.y), level).rgb * w3.x) * w12.y;
    c += (t.SampleLevel(s, float2(p0.x,  p3.y), level).rgb * w0.x +
          t.SampleLevel(s, float2(p12.x, p3.y), level).rgb * w12.x +
          t.SampleLevel(s, float2(p3.x,  p3.y), level).rgb * w3.x) * w3.y;
    return saturate(c);
}

/* [graphics] anisotropy. Glide takes its level from the largest texture
 * step of either screen axis, so a surface seen edge-on -- the track ahead --
 * is drawn from a level as coarse as its long step asks for. With taps > 1
 * the level is taken that many times finer and that many samples are spread
 * along the long step instead, the footprint the pixel covers. The level a
 * unit holds, its parity and the blend between the two units' halves of a
 * chain are all still chosen from that one LOD. */
struct Aniso { float2 axis; uint taps; float shift; };

Aniso aniso_for(float2 dxv, float2 dyv, uint most, bool flat)
{
    Aniso a;
    float lx = length(dxv), ly = length(dyv);
    float major = max(lx, ly), minor = min(lx, ly);
    a.axis = lx >= ly ? dxv : dyv;
    a.taps = 1;
    a.shift = 0.0;
    if (most > 1 && !flat && minor > 0.0) {
        float n = min(major / minor, float(most));
        if (n > 1.0) {
            a.taps = min(uint(ceil(n)), most);
            a.shift = log2(n);
        }
    }
    return a;
}


TexResult sample_unit_a(uint unit, float2 st, float lod, bool flat, Aniso an)
{
    TexResult r;
    uint base = unit == 0 ? 8 : 11;
    uint4 a = pd[base + 0]; /* valid, level mask, large, small */
    uint4 b = pd[base + 1]; /* parity, mip mode, lod0 w, lod0 h */
    float bias = asfloat(pd[base + 2].x);
    if (a.x == 0 || a.y == 0) {
        r.c = uint4(255, 255, 255, 255); r.frac = 0; return r;
    }
    uint frac;
    uint level = nearest_level(lod + bias, a.y, a.z, a.w, b.y != 0, frac);
    float2 uv = st / float2(max(b.z, 1u), max(b.w, 1u));
    /* An HD replacement (pd[base + 2].z = log2 of how much larger, .w the
     * Glide level its mip 0 doubles): mip m stands for Glide level
     * w + m - z. Never a coarser picture than the game's choice; a finer one
     * wherever the surface is magnified past the level it holds. */
    float mip = float(level);
    float want = lod + bias;
    uint hd = pd[base + 2].z;
    if (hd != 0) {
        float shift = float(hd), large = float(pd[base + 2].w);
        float chosen = float(level) - large + shift;
        want = want - large + shift;
        mip = clamp(round(want), 0.0, chosen);
    }
    float4 c = 0.0;
    if (an.taps > 1) {
        float2 step = an.axis / float2(max(b.z, 1u), max(b.w, 1u));
        float inv = 1.0 / float(an.taps);
        for (uint k = 0; k < an.taps; ++k) {
            float2 o = step * ((float(k) + 0.5) * inv - 0.5);
            c += unit == 0 ? tex0.SampleLevel(smp0, uv + o, mip)
                           : tex1.SampleLevel(smp1, uv + o, mip);
        }
        c *= inv;
    } else {
        c = unit == 0 ? tex0.SampleLevel(smp0, uv, mip)
                      : tex1.SampleLevel(smp1, uv, mip);
    }
    /* Magnified 3D only, and only its colour: alpha stays bilinear, so
     * coverage, the alpha test and blending see what they saw. The weight
     * rises from bilinear at 1:1 to Catmull-Rom at 2x, so no contour marks
     * where a surface crosses 1:1. Flat-w primitives are 2D and keep their
     * texels; the 2D layer has its own magnifier. */
    float m = mip - want;
    if (pd[base + 2].y != 0 && !flat && m > 0.0 && an.taps == 1) {
        uint mw, mh, mlevels;
        if (unit == 0) tex0.GetDimensions(uint(mip), mw, mh, mlevels);
        else           tex1.GetDimensions(uint(mip), mw, mh, mlevels);
        float2 size = float2(max(mw, 1u), max(mh, 1u));
        float3 cr = unit == 0
            ? catmull_rom_tex(tex0, smp0, uv, size, mip)
            : catmull_rom_tex(tex1, smp1, uv, size, mip);
        c.rgb = lerp(c.rgb, cr, saturate(m));
    }
    r.c = uint4(clamp(c * 255.0 + 0.5, 0.0, 255.0));
    r.frac = frac;
    r.uv = uv;
    r.mip = mip;
    return r;
}

uint wdepth_i(float oow)
{
    if (!(oow > 0.0)) return 65535;
    if (oow >= 1.0) return 0;
    uint bits = asuint(oow);
    int k = 126 - int((bits >> 23) & 255);
    if (k < 0) return 0;
    if (k > 15) return 65535;
    int mant = 4095 - int((bits & 0x007fffff) >> 11);
    return uint((k << 12) | max(mant, 0));
}

uint fog_byte(uint idx)
{
    uint word = pd[14 + idx / 16][(idx / 4) & 3];
    return (word >> ((idx & 3) * 8)) & 255;
}

uint fog_factor_i(float oow)
{
    if (!(oow > 0.0)) return fog_byte(63);
    if (oow >= 1.0) return fog_byte(0);
    uint bits = asuint(oow);
    int k = 126 - int((bits >> 23) & 255);
    if (k < 0) return fog_byte(0);
    if (k > 15) return fog_byte(63);
    float t = 1.0 - float(bits & 0x007fffff) / 8388608.0;
    float pos = float(k) * 4.0 + t * 4.0;
    uint i = min(uint(pos), 63u);
    uint n = min(i + 1, 63u);
    uint f = uint(clamp((pos - float(i)) * 256.0, 0.0, 255.0));
    int d = int(fog_byte(n)) - int(fog_byte(i));
    return uint(clamp(int(fog_byte(i)) + ((d * int(f)) >> 8), 0, 255));
}

struct MainPSOut
{
    float4 color : SV_Target0;
    float depth : SV_Depth;
};

/* [graphics] material_lighting. pd[19]: .x the picture's centre in target
 * pixels (x in bits 0-13, y in 14-26), bit 27 the light's z toward the
 * viewer, bits 28-30 unit 0's material class (VGL_MAT_*), bit 31 F10's
 * class view; .y the focal length in target pixels (asfloat, 0 when
 * material lighting is off); .zw the light's direction x and y (asfloat). */
float height_at(float2 uv, float mip)
{
    float3 c = tex0.SampleLevel(smp0, uv, mip).rgb;
    return dot(c, float3(0.299, 0.587, 0.114));
}

uint3 material_light(uint4 tex, TexResult t0, float2 dxv, float2 dyv,
                     float2 px, float oow)
{
    float2 size0 = float2(max(pd[9].z, 1u), max(pd[9].w, 1u));
    uint mw, mh, ml;
    tex0.GetDimensions(uint(t0.mip), mw, mh, ml);
    float2 e = 1.0 / float2(max(mw, 1u), max(mh, 1u));
    /* The height's slope across the texture, per uv. */
    float hx = (height_at(t0.uv + float2(e.x, 0.0), t0.mip) -
                height_at(t0.uv - float2(e.x, 0.0), t0.mip)) / (2.0 * e.x);
    float hy = (height_at(t0.uv + float2(0.0, e.y), t0.mip) -
                height_at(t0.uv - float2(0.0, e.y), t0.mip)) / (2.0 * e.y);
    float2 duvx = dxv / size0, duvy = dyv / size0;
    /* The surface, back in the camera's space: the target pixel and w. */
    float f = asfloat(pd[19].y);
    float2 c = float2(pd[19].x & 16383u, (pd[19].x >> 14) & 8191u);
    float w = oow > 0.0 ? 1.0 / oow : 1.0;
    float3 P = float3((px - c) * (w / f), w);
    float3 sx = ddx(P), sy = ddy(P);
    float3 N = cross(sx, sy);
    float nl = length(N);
    if (!(nl > 0.0))
        return tex.rgb;
    N /= nl;
    if (dot(N, P) > 0.0)
        N = -N;
    /* A texel's height in the surface's own units: the bump is as deep as
     * a texel is wide, scaled. */
    float texel = length(sx) / max(length(duvx * float2(mw, mh)), 1.0e-6);
    float k = 1.6 * texel;
    float dbx = dot(float2(hx, hy), duvx) * k;
    float dby = dot(float2(hx, hy), duvy) * k;
    /* Mikkelsen's surface gradient: no tangent frame needed. */
    float3 r1 = cross(sy, N), r2 = cross(N, sx);
    float det = dot(sx, r1);
    float3 grad = sign(det) * (dbx * r1 + dby * r2);
    float3 Nb = normalize(abs(det) * N - grad);
    float2 lxy = asfloat(pd[19].zw);
    float3 L = float3(lxy, sqrt(saturate(1.0 - dot(lxy, lxy))) *
                           ((pd[19].x & 0x08000000u) != 0 ? -1.0 : 1.0));
    float base = saturate(dot(N, L)), bumped = saturate(dot(Nb, L));
    float shade = clamp(1.0 + 1.4 * (bumped - base), 0.55, 1.45);
    float3 V = -normalize(P);
    float3 H = normalize(L + V);
    float lum = dot(float3(tex.rgb) / 255.0, float3(0.299, 0.587, 0.114));
    float shine = smoothstep(0.45, 0.95, lum) * 0.55;
    float spec = pow(saturate(dot(Nb, H)), 40.0) * shine;
    float3 col = float3(tex.rgb) * shade + 255.0 * spec * float3(1.0, 0.97, 0.9);
    return uint3(clamp(col + 0.5, 0.0, 255.0));
}

/* [graphics] water_effects. pd[20]: .x the water's clock in seconds
 * (asfloat), .y bit 0 water effects on, bit 1 material lighting on, bit 2
 * the camera known (pd[21..23]). */
float w_hash(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float w_noise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = w_hash(i), b = w_hash(i + float2(1.0, 0.0));
    float c = w_hash(i + float2(0.0, 1.0)), d = w_hash(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

/* Cells: the distance to the nearest of one jittered point per cell, and
 * that point's own random value. */
float2 w_cells(float2 p)
{
    float2 i = floor(p), f = frac(p);
    float best = 8.0, id = 0.0;
    [loop] for (int y = -1; y <= 1; y++)
    [loop] for (int x = -1; x <= 1; x++) {
        float2 g = float2(x, y);
        float2 o = float2(w_hash(i + g), w_hash(i + g + 17.0));
        float d = length(g + o - f);
        if (d < best) { best = d; id = w_hash(i + g + 31.0); }
    }
    return float2(best, id);
}

/* Light focused by the surface's ripples onto the bed: bright threads. */
float w_caustic(float2 p, float t)
{
    float2 q = p + 0.6 * float2(w_noise(p * 0.7 + t * 0.35),
                                w_noise(p * 0.7 - t * 0.3 + 7.0));
    float a = 1.0 - abs(w_noise(q * 1.6 + t * 0.25) * 2.0 - 1.0);
    float b = 1.0 - abs(w_noise(q * 2.3 - t * 0.2 + 3.0) * 2.0 - 1.0);
    return pow(saturate(a), 7.0) + 0.6 * pow(saturate(b), 7.0);
}

/* The water is drawn anew in the world: the game's triangles say only
 * where it is. pd[21..23]: the camera's rotation, row by row in .xyz (the
 * world to its space), and its position in the three .w; pd[20].z the world
 * units per unit of w. A pixel's place in the camera's space is
 * v = (P.x, -P.y, P.z) times that, for P = ((px - c) w / f, w), and in the
 * world sum(v[i] * row[i]) + position. World y is up. */
float3 w_world_ray(float2 px, float oow)
{
    float f = asfloat(pd[19].y);
    float2 c = float2(pd[19].x & 16383u, (pd[19].x >> 14) & 8191u);
    float w = oow > 0.0 ? 1.0 / oow : 1.0;
    float3 v = float3((px.x - c.x) * (w / f), -(px.y - c.y) * (w / f), w) *
               asfloat(pd[20].z);
    return v.x * asfloat(pd[21].xyz) + v.y * asfloat(pd[22].xyz) +
           v.z * asfloat(pd[23].xyz);
}

float3 w_world_dir(float3 d)            /* the camera's space to the world's */
{
    float3 v = float3(d.x, -d.y, d.z);
    return v.x * asfloat(pd[21].xyz) + v.y * asfloat(pd[22].xyz) +
           v.z * asfloat(pd[23].xyz);
}

float3 w_camera()
{
    return float3(asfloat(pd[21].w), asfloat(pd[22].w), asfloat(pd[23].w));
}

/* The riverbed as a height field, in world units below the surface: sand
 * in long dunes, with boulders standing up out of it. .x the depth of the
 * bed there, .y how much of it is rock, .z the rock's own random value. */
static const float W_FLOOR = 60.0;     /* the deepest the bed goes         */
static const float W_RELIEF = 40.0;    /* how far up from it the bed rises */

float3 w_bed_at(float2 q)
{
    float dune = 0.65 * w_noise(q / 95.0) + 0.35 * w_noise(q / 33.0 + 3.1);
    float sand = 0.55 * dune + 0.03 * w_noise(q / 4.0);
    float2 c = w_cells(q / 20.0);
    float r = 0.30 + 0.16 * frac(c.y * 13.0);
    float dd = saturate(1.0 - (c.x / r) * (c.x / r));
    float dome = c.y > 0.42 ? dd * dd : 0.0;
    float h = max(sand, sand + 0.35 * dome);
    return float3(W_FLOOR - W_RELIEF * h, saturate(dome * 4.0), c.y);
}

float3 w_bed_colour(float2 q, float3 b, float fp)
{
    float n = 0.6 * w_noise(q / 13.0) + 0.4 * w_noise(q / 3.0);
    float detail = saturate(1.6 - fp * 0.7);
    n = lerp(0.5, n, detail);
    float3 sand = lerp(float3(0.52, 0.45, 0.31), float3(0.72, 0.64, 0.46), n);
    float3 rock = lerp(float3(0.28, 0.27, 0.25), float3(0.50, 0.46, 0.40),
                       frac(b.z * 7.0));
    rock *= lerp(1.0, 0.8 + 0.4 * w_noise(q / 2.2), detail);
    return lerp(sand, rock, b.y);
}

/* The surface's swell: a few long waves across each other, as a slope in
 * the world's x and z, faded as they get smaller than a pixel (fp: world
 * units per pixel). */
float2 w_waves(float2 x, float t, float fp)
{
    static const float4 k_w[6] = {      /* direction xy, length, speed */
        float4(0.80, 0.60, 52.0, 1.3), float4(-0.45, 0.89, 35.0, 1.6),
        float4(0.20, -0.98, 22.0, 1.9), float4(-0.93, -0.37, 13.5, 2.4),
        float4(0.62, -0.78, 8.5, 3.0), float4(0.99, 0.12, 5.2, 3.7),
    };
    float2 g = 0.0;
    [unroll] for (int j = 0; j < 6; j++) {
        float k = 6.2831853 / k_w[j].z;
        float a = 0.045 * k_w[j].z * saturate(k_w[j].z / (fp * 6.0) - 0.5);
        float ph = dot(k_w[j].xy, x) * k + t * k_w[j].w;
        g += k_w[j].xy * (a * k * cos(ph));
    }
    return g;
}

/* Water: what the surface reflects (the sky, and the sun), and what it
 * lets through, down to the bed; tex is the game's water, kept only as the
 * river's colour, from the coarsest of its levels. */
uint3 water_clear(uint4 tex, TexResult t, float2 px, float oow, float time)
{
    if (!(asfloat(pd[19].y) > 0.0) || (pd[20].y & 4u) == 0)
        return tex.rgb;
    float3 rel = w_world_ray(px, oow);
    float3 W = rel + w_camera();
    float3 D = normalize(rel);
    float fpw = max(length(ddx(W)), length(ddy(W)));
    float2 g = w_waves(W.xz, time, fpw);
    float3 n = normalize(float3(-g.x, 1.0, -g.y));
    if (dot(n, D) > 0.0)
        n = normalize(float3(0.0, 1.0, 0.0) + n * 0.2);
    float cosv = saturate(-dot(D, n));
    /* The river's own colour: the game's water texture, far down its chain
     * so neither its seams nor its motion show. */
    float3 river = tex0.SampleLevel(smp0, t.uv, t.mip + 5.0).rgb;
    river = lerp(float3(0.10, 0.30, 0.34), river, 0.5);
    /* What it reflects: a sky from the horizon up, and the sun. */
    float3 R = reflect(D, n);
    float3 sky = lerp(float3(0.78, 0.86, 0.93), float3(0.30, 0.52, 0.86),
                      saturate(R.y * 1.6));
    float2 lxy = asfloat(pd[19].zw);
    float3 Lv = float3(lxy, sqrt(saturate(1.0 - dot(lxy, lxy))) *
                            ((pd[19].x & 0x08000000u) != 0 ? -1.0 : 1.0));
    float3 L = normalize(w_world_dir(Lv));
    if (L.y < 0.1) L = normalize(float3(L.x, 0.1, L.z));
    float spec = pow(saturate(dot(R, L)), 90.0) * 1.52 +
                 pow(saturate(dot(R, L)), 20.0) * 0.114;
    float3 refl = sky + spec * float3(1.0, 0.95, 0.85);
    /* Down through it: bent at the surface, marched into the bed. */
    float3 T = refract(D, n, 1.0 / 1.33);
    float down = max(-T.y, 0.08);
    float2 step_q = T.xz / down;
    float d0 = W_FLOOR - W_RELIEF, d1 = W_FLOOR;
    float lo = d0, hi = d1, d = d0;
    float3 b = 0.0, bh = 0.0;
    bool hit = false;
    [loop] for (int k = 0; k <= 37; k++) {
        if (k <= 32 && hit)
            k = 33;
        d = k <= 32 ? d0 + (d1 - d0) * (float(k) / 32.0) : 0.5 * (lo + hi);
        b = w_bed_at(W.xz + step_q * d);
        bool in_bed = b.x <= d;
        if (k <= 32) {
            if (in_bed) { hit = true; hi = d; bh = b; }
            else lo = d;
        } else if (in_bed) { hi = d; bh = b; }
        else lo = d;
    }
    if (hit) { d = hi; b = bh; } else d = d1;
    float2 q = W.xz + step_q * d;
    float2 qx = ddx(q), qy = ddy(q);
    float fp = max(length(qx), length(qy));
    /* The bed's slope, for its own light from above. */
    float hdx = ddx(b.x), hdy = ddy(b.x);
    float qd = qx.x * qy.y - qx.y * qy.x;
    float hx = 0.0, hy = 0.0;
    if (abs(qd) > 1.0e-6) {
        hx = (hdx * qy.y - hdy * qx.y) / qd;
        hy = (hdy * qx.x - hdx * qy.x) / qd;
    }
    float3 bn = normalize(float3(hx, 1.0, hy));
    float lit = 0.4 + 0.8 * saturate(dot(bn, L));
    float3 bed = w_bed_colour(q, b, fp) * lit * float3(1.0, 1.0, 1.1);
    float cst = lerp(0.5, w_caustic(q / 9.5, time), saturate(1.6 - fp * 0.8));
    bed *= 0.75 + 1.1 * cst * saturate(1.2 - d / W_FLOOR * 0.6);
    float path = d / down;
    /* [graphics] water_clarity (pd[20].w's top byte, percent). */
    float clarity = float(pd[20].w >> 24) / 100.0;
    float3 tr = exp(-path * float3(0.0104, 0.0041, 0.0028) / clarity);
    float3 under = bed * tr + river * (1.0 - tr);
    /* Schlick's Fresnel for water. */
    float F = (0.02 + 0.98 * pow(1.0 - cosv, 5.0)) * 0.78 *
              min(1.0, rsqrt(clarity));
    float3 col = lerp(under, refl, F) * float3(0.97, 0.99, 1.03);
    /* A little more vivid, toward the blue. */
    float lum = dot(col, float3(0.299, 0.587, 0.114));
    col = lerp(float3(lum, lum, lum), col, 1.07) * float3(0.97, 0.945, 1.092);
    /* [graphics] water_red, _green, _blue: pd[20].w's low bytes, percent. */
    col *= float3(pd[20].w & 255u, (pd[20].w >> 8) & 255u,
                  (pd[20].w >> 16) & 255u) / 100.0;
    return uint3(clamp(col * 255.0 + 0.5, 0.0, 255.0));
}

/* A waterfall: streaks falling down the world's up, across the sheet's own
 * width, whiter where they gather; the game's sheet keeps only its shape
 * (its alpha). */
uint4 water_fall(uint4 tex, float2 px, float oow, float time)
{
    if (!(asfloat(pd[19].y) > 0.0) || (pd[20].y & 4u) == 0)
        return tex;
    float3 W = w_world_ray(px, oow) + w_camera();
    float3 Ng = cross(ddx(W), ddy(W));
    float3 across = cross(float3(0.0, 1.0, 0.0), Ng);
    float al = length(across);
    across = al > 0.0 ? across / al : float3(1.0, 0.0, 0.0);
    float u = dot(W, across);
    float vy = W.y + time * 45.0;
    float s1 = w_noise(float2(u / 1.1, vy / 14.0));
    float s2 = w_noise(float2(u / 0.5 + 11.0, vy / 6.5));
    float streak = 0.6 * s1 + 0.4 * s2;
    float foam = smoothstep(0.45, 0.8, streak);
    float3 c = lerp(float3(0.62, 0.74, 0.82), float3(0.97, 0.99, 1.0), foam);
    float a = float(tex.a) / 255.0 * saturate(0.55 + 0.7 * streak);
    return uint4(uint3(clamp(c * 255.0 + 0.5, 0.0, 255.0)),
                 uint(clamp(a * 255.0 + 0.5, 0.0, 255.0)));
}

/* [graphics] traced_shadows: sunlight. The sky's share is more for what
 * faces up (0.16 to 0.32), the sun's 0.70 by facing; shadow_mask_ps takes
 * the sun's away where it is blocked, so both must agree. */
float rt_sky(float3 N) { return 0.16 + 0.16 * saturate(N.y * 0.5 + 0.5); }
float rt_light(float3 N, float ndl) { return rt_sky(N) + 0.70 * ndl; }

MainPSOut main_ps(MainOut i)
{
    MainPSOut o;
    uint4 f0 = pd[0]; /* need tex, need tmu1, itrgb option, lodfrac option */
    uint4 f1 = pd[1]; /* lodf+1, alpha function, alpha ref, alpha test */
    uint4 cc0 = pd[2];
    uint4 ac0 = pd[3];
    uint4 mix0 = pd[4];
    uint4 tc0 = pd[5];
    uint constant_color = i.dynamic_state.x;
    uint chroma_on = pd[6].y, chroma_color = pd[6].z, fog_on = pd[6].w;
    uint fog_color = pd[7].x;
    int depth_bias = asint(i.dynamic_state.z);
    f1.z = i.dynamic_state.y;
    uint4 iter = uint4(clamp(i.color + 0.5, 0.0, 255.0));
    uint4 tex = uint4(255, 255, 255, 255);

    if (f0.x != 0) {
        float invw = i.oow > 0.0 ? rcp(i.oow) : 0.0;
        float2 st0 = i.stw.xy * invw;
        float2 dxv = ddx(st0), dyv = ddy(st0);
        /* LOD from the maximum x/y texture-coordinate derivative. LODGRAD 0
         * retains the x-only diagnostic, as raster.c does. */
        float footprint = max(abs(dxv.x), abs(dxv.y));
        if (pd[7].w != 0)
            footprint = max(footprint, max(abs(dyv.x), abs(dyv.y)));
        float lod = log2(max(footprint, 1.0e-20));
        bool flat = ddx(i.oow) == 0.0 && ddy(i.oow) == 0.0;
        Aniso an0 = aniso_for(dxv, dyv, pd[18].w, flat);
        lod -= an0.shift;
        TexResult t0 = sample_unit_a(0, st0, lod, flat, an0);
        if (f0.y != 0) {
            float2 st1 = i.stw.zw * invw;
            Aniso an1 = an0;
            an1.axis = ddx(st1);
            if (length(ddy(st1)) > length(an1.axis)) an1.axis = ddy(st1);
            TexResult t1 = sample_unit_a(1, st1, lod, flat, an1);
            /* Inside the chain: the measured plain fractional LOD. Past
             * either end the answer is one present level outright, and which
             * unit carries it is a parity question; this weight is 0 for the
             * unit holding the EVEN half and 255 for the ODD one. frac()
             * answers 0 at both ends, which is right only when that end's
             * level is even, and unclamped it is a sawtooth under
             * magnification. pd[8] is TMU0's declared range; both halves of a
             * split chain are downloaded from one GrTexInfo. */
            uint lo = pd[8].z, hi = pd[8].w;
            uint lf;
            if (pd[7].z != 0 && lod <= float(lo))
                lf = (lo & 1u) != 0u ? 255u : 0u;
            else if (pd[7].z != 0 && lod >= float(hi))
                lf = (hi & 1u) != 0u ? 255u : 0u;
            else
                lf = uint(frac(lod) * 255.0);
            if (f0.w != 0) {
                lf = t0.frac;
                if (pd[9].x == 2) lf = 255 - lf; /* ODD half on TMU0 */
            }
            if (f1.x != 0) lf = f1.x - 1;
            uint4 fac;
            fac.r = factor_i(mix0.w, t0.c.r, t0.c.a, t1.c.a, 255, lf);
            fac.g = factor_i(mix0.w, t0.c.g, t0.c.a, t1.c.a, 255, lf);
            fac.b = factor_i(mix0.w, t0.c.b, t0.c.a, t1.c.a, 255, lf);
            fac.a = factor_i(tc0.y, t0.c.a, t0.c.a, t1.c.a, 255, lf);
            tex.r = combine_i(mix0.z, fac.r, t1.c.r, t0.c.r, t0.c.a, tc0.z);
            tex.g = combine_i(mix0.z, fac.g, t1.c.g, t0.c.g, t0.c.a, tc0.z);
            tex.b = combine_i(mix0.z, fac.b, t1.c.b, t0.c.b, t0.c.a, tc0.z);
            tex.a = combine_i(tc0.x, fac.a, t1.c.a, t0.c.a, t0.c.a, tc0.w);
        } else if (mix0.z == 1 && tc0.x == 1) {
            tex = t0.c;
        } else {
            uint4 fac;
            fac.r = factor_i(mix0.w, t0.c.r, t0.c.a, 0, 255, t0.frac);
            fac.g = factor_i(mix0.w, t0.c.g, t0.c.a, 0, 255, t0.frac);
            fac.b = factor_i(mix0.w, t0.c.b, t0.c.a, 0, 255, t0.frac);
            fac.a = factor_i(tc0.y, t0.c.a, t0.c.a, 0, 255, t0.frac);
            tex.r = combine_i(mix0.z, fac.r, 0, t0.c.r, t0.c.a, tc0.z);
            tex.g = combine_i(mix0.z, fac.g, 0, t0.c.g, t0.c.a, tc0.z);
            tex.b = combine_i(mix0.z, fac.b, 0, t0.c.b, t0.c.a, tc0.z);
            tex.a = combine_i(tc0.x, fac.a, 0, t0.c.a, t0.c.a, tc0.w);
        }
        /* [graphics] material_lighting: the texture's own detail read as
         * a height, lit by the sun. Applied as a difference from the flat
         * surface's lighting, so the game's baked light stays as it was
         * on average and only the bumps and a highlight are added. */
        uint wcl = (pd[19].x >> 28) & 7u;
        /* Only on surfaces (they write depth): on spray and smoke, its
         * bumps are the magnified texels, and they shimmer in blocks. */
        if ((pd[20].y & 66u) == 66u && !flat &&
            ((pd[20].y & 1u) == 0 || (wcl != 1u && wcl != 2u)))
            tex.rgb = material_light(tex, t0, dxv, dyv, i.pos.xy, i.oow);
        /* [graphics] water_effects: the water made clear, and the
         * waterfalls' sheets set moving. A sheet drawn from unit 1 (unit
         * 0 only passing it on) is measured in unit 1's coordinates. */
        if ((pd[20].y & 1u) != 0 && !flat) {
            float time = asfloat(pd[20].x);
            if (wcl == 1u)
                tex.rgb = water_clear(tex, t0, i.pos.xy, i.oow, time);
            else if (wcl == 2u)
                tex = water_fall(tex, i.pos.xy, i.oow, time);
        }
        /* [graphics] glowing_lights: an emissive surface's bright parts
         * brighter, so they glow (and bloom, where it is on). */
        if ((pd[20].y & 8u) != 0 && wcl == 6u) {
            float l = dot(float3(tex.rgb), float3(0.299, 0.587, 0.114)) / 255.0;
            tex.rgb = uint3(min(float3(tex.rgb) * (1.0 + 0.6 * smoothstep(0.3, 0.9, l)),
                                255.0));
        }
        /* F10: each class its own tint, over the texture's brightness. */
        if ((pd[19].x & 0x80000000u) != 0 && !flat) {
            static const float3 tint[8] = {
                float3(0.5, 0.5, 0.5), float3(0.1, 0.35, 1.0),
                float3(0.3, 1.0, 1.0), float3(0.15, 0.9, 0.15),
                float3(1.0, 0.85, 0.2), float3(1.0, 0.2, 0.15),
                float3(1.0, 0.3, 1.0), float3(0.5, 0.5, 0.5),
            };
            uint cl = (pd[19].x >> 28) & 7u;
            float l = dot(float3(tex.rgb), float3(0.299, 0.587, 0.114)) / 255.0;
            float3 v = cl == 0 ? float3(l, l, l) * 0.6
                               : tint[cl] * (0.35 + 0.65 * l);
            tex.rgb = uint3(clamp(v * 255.0 + 0.5, 0.0, 255.0));
        }
    }

    /* [graphics] traced_shadows: the game's own shading (its iterated
     * colour) on solid textured 3D surfaces replaced by sunlight: an even
     * sky, and the sun by the surface's facing (pd[56], in the world). The
     * shadow pass takes the sun away where it is blocked. */
    if ((pd[20].y & 52u) == 52u && f0.x != 0 &&
        !(ddx(i.oow) == 0.0 && ddy(i.oow) == 0.0)) {
        uint rcl = (pd[19].x >> 28) & 7u;
        if (rcl != 1u && rcl != 2u && rcl != 6u) {
            float3 W = w_world_ray(i.pos.xy, i.oow) + w_camera();
            float3 Ng = cross(ddx(W), ddy(W));
            float ngl = length(Ng);
            Ng = ngl > 0.0 ? Ng / ngl : float3(0.0, 1.0, 0.0);
            if (dot(Ng, W - w_camera()) > 0.0)
                Ng = -Ng;
            float ndl = saturate(dot(Ng, asfloat(pd[56].xyz)));
            uint lv = uint(clamp(rt_light(Ng, ndl) * 255.0 + 0.5, 0.0, 255.0));
            iter.rgb = uint3(lv, lv, lv);
        }
    }
    uint4 k = uint4((constant_color >> 16) & 255,
                    (constant_color >> 8) & 255,
                    constant_color & 255, constant_color >> 24);
    uint3 localc = cc0.z == 1 ? k.rgb : iter.rgb;
    /* grAlphaControlsITRGBLighting overrides Clocal outright: MSB of Atexture
     * 0 -> iterated RGB, 1 -> grConstantColorValue (the published semantic,
     * option 1).  Option 3 is that inverted, option 2 zeroes the iterated
     * colour.  Kept identical to raster.c's copy in renderer/core. */
    if (f0.z == 1)
        localc = (tex.a & 128) != 0 ? k.rgb : iter.rgb;
    else if (f0.z != 0 && (tex.a & 128) == 0)
        localc = f0.z == 3 ? k.rgb : uint3(0, 0, 0);
    uint alocal = ac0.w == 1 ? k.a : iter.a;
    uint3 otherc = cc0.w == 1 ? tex.rgb :
                   cc0.w == 2 ? k.rgb :
                   cc0.w == 0 ? iter.rgb : uint3(0, 0, 0);
    if (chroma_on != 0 && otherc.r == ((chroma_color >> 16) & 255) &&
        otherc.g == ((chroma_color >> 8) & 255) &&
        otherc.b == (chroma_color & 255)) discard;
    uint aother = mix0.x == 1 ? tex.a : mix0.x == 2 ? k.a :
                  mix0.x == 0 ? iter.a : 0;
    uint4 fac;
    fac.r = factor_i(cc0.y, localc.r, alocal, aother, tex.a, tex.r);
    fac.g = factor_i(cc0.y, localc.g, alocal, aother, tex.a, tex.g);
    fac.b = factor_i(cc0.y, localc.b, alocal, aother, tex.a, tex.b);
    fac.a = factor_i(ac0.z, alocal, alocal, aother, tex.a, tex.a);
    uint4 src;
    src.r = combine_i(cc0.x, fac.r, otherc.r, localc.r, alocal, ac0.x);
    src.g = combine_i(cc0.x, fac.g, otherc.g, localc.g, alocal, ac0.x);
    src.b = combine_i(cc0.x, fac.b, otherc.b, localc.b, alocal, ac0.x);
    src.a = combine_i(ac0.y, fac.a, aother, alocal, alocal, mix0.y);

    /* [graphics] glowing_lights: the light the emissive surfaces near give
     * off (pd[24..55]: 16 of position and reach, then colour), on any 3D
     * surface but theirs. */
    uint nlit = (pd[20].y >> 8) & 31u;
    if (nlit > 0 && (pd[20].y & 12u) == 12u && f0.x != 0 &&
        ((pd[19].x >> 28) & 7u) != 6u &&
        !(ddx(i.oow) == 0.0 && ddy(i.oow) == 0.0)) {
        float3 W = w_world_ray(i.pos.xy, i.oow) + w_camera();
        float3 Ng = cross(ddx(W), ddy(W));
        float ngl = length(Ng);
        Ng = ngl > 0.0 ? Ng / ngl : float3(0.0, 1.0, 0.0);
        if (dot(Ng, W - w_camera()) > 0.0)
            Ng = -Ng;
        float3 acc = 0.0;
        [loop] for (uint k = 0; k < nlit; k++) {
            float4 lp = asfloat(pd[24 + k * 2]);
            float3 lc = asfloat(pd[25 + k * 2].xyz);
            float3 d = lp.xyz - W;
            float dist = length(d);
            float att = saturate(1.0 - dist / lp.w);
            float ndl = 0.25 + 0.75 * saturate(dot(Ng, d / max(dist, 1.0e-3)));
            acc += lc * (att * att * ndl);
        }
        /* Past full, scaled down as a whole rather than clipped channel by
         * channel: clipping turns a strongly lit surface white, scaling
         * keeps the light's own colour on it. */
        float3 lit = float3(src.rgb) / 255.0 * (1.0 + acc) + acc * 0.05;
        float top = max(lit.r, max(lit.g, lit.b));
        if (top > 1.0)
            lit /= top;
        src.rgb = uint3(saturate(lit) * 255.0 + 0.5);
    }
    if (fog_on != 0) {
        /* fog_scale, raster.c's: 1 at the default multiplies exactly. */
        uint ff = fog_factor_i(i.oow * asfloat(pd[18].y));
        uint3 fc = uint3((fog_color >> 16) & 255,
                         (fog_color >> 8) & 255, fog_color & 255);
        src.rgb = uint3((int3(src.rgb) +
            int3((int3(fc) - int3(src.rgb)) * int(ff) / 255)));
    }
    if (f1.w != 0 && !cmp_i(f1.y, src.a, f1.z)) discard;

    int zd = int(wdepth_i(i.oow)) + depth_bias;
    o.depth = float(clamp(zd, 0, 65535)) / 65535.0;
    o.color = float4(src) / 255.0;
    /* Alpha reaches only the 2D layer, where it is coverage: a draw that
     * replaces (ONE/ZERO) covers whatever its own alpha says. */
    if (pd[18].z != 0)
        o.color.a = 1.0;
    return o;
}

float4 overlay_ps(CopyOut i) : SV_Target0
{
    float4 c = tex0.SampleLevel(smp0, i.uv, 0.0);
    if (c.a < 0.5) discard;
    return float4(c.rgb, 1.0);
}

struct ClearOut
{
    float4 color : SV_Target0;
    float depth : SV_Depth;
};

/* A premultiplied layer laid over the target, texel for pixel: pd[0].xy is
 * the source offset. The pipeline blends ONE / ONE_MINUS_SRC_ALPHA. */
float4 over_ps(CopyOut i) : SV_Target0
{
    int2 p = int2(i.pos.xy) + asint(pd[0].xy);
    return tex0.Load(int3(p, 0));
}

/* The display's gamma table, as the DAC applies it on the way out: tex0 the
 * display, texel for pixel; tex1 the table, 256x1, entry i of each channel at
 * x = i (gpu.c, gamma_apply). The display is 8 bits a channel, so the index is
 * exact. */
float4 gamma_ps(CopyOut i) : SV_Target0
{
    float4 c = tex0.Load(int3(int2(i.pos.xy), 0));
    uint3 k = uint3(c.rgb * 255.0 + 0.5);
    return float4(tex1.Load(int3(k.r, 0, 0)).r, tex1.Load(int3(k.g, 0, 0)).g,
                  tex1.Load(int3(k.b, 0, 0)).b, 1.0);
}

/* [graphics] anti_aliasing: the scene, before the 2D layer goes over it,
 * smoothed where an edge crosses it. Authored here after the published idea
 * of directional edge blending: where the 3x3 neighbourhood's brightness
 * spans enough, the pixel is averaged along the edge, the direction taken
 * from the diagonal neighbours' brightness; a wide blend that overshoots the
 * neighbourhood falls back to the narrow one. tex0 is the scene, texel for
 * pixel; pd[0].xy its size. */
float aa_luma(float4 c)
{
    return dot(c.rgb, float3(0.299, 0.587, 0.114));
}

float4 aa_at(int2 p, int2 hi)
{
    return tex0.Load(int3(clamp(p, int2(0, 0), hi), 0));
}

float4 aa_bilinear(float2 q, int2 hi)
{
    float2 c = q - 0.5;
    int2 a = int2(floor(c));
    float2 f = c - float2(a);
    float4 top = lerp(aa_at(a, hi), aa_at(a + int2(1, 0), hi), f.x);
    float4 bot = lerp(aa_at(a + int2(0, 1), hi), aa_at(a + int2(1, 1), hi), f.x);
    return lerp(top, bot, f.y);
}

float4 aa_ps(CopyOut i) : SV_Target0
{
    int2 p = int2(i.pos.xy);
    int2 hi = int2(pd[0].xy) - 1;
    float4 m = aa_at(p, hi);
    float lm = aa_luma(m);
    float ln = aa_luma(aa_at(p + int2(0, -1), hi));
    float ls = aa_luma(aa_at(p + int2(0, 1), hi));
    float lw = aa_luma(aa_at(p + int2(-1, 0), hi));
    float le = aa_luma(aa_at(p + int2(1, 0), hi));
    float lnw = aa_luma(aa_at(p + int2(-1, -1), hi));
    float lne = aa_luma(aa_at(p + int2(1, -1), hi));
    float lsw = aa_luma(aa_at(p + int2(-1, 1), hi));
    float lse = aa_luma(aa_at(p + int2(1, 1), hi));
    float lo = min(min(min(lm, ln), min(ls, lw)),
                   min(min(le, lnw), min(lne, min(lsw, lse))));
    float top = max(max(max(lm, ln), max(ls, lw)),
                    max(max(le, lnw), max(lne, max(lsw, lse))));
    if (top - lo < max(0.0625, top * 0.166))
        return m;
    float2 dir;
    dir.x = (lsw + lse) - (lnw + lne);
    dir.y = (lnw + lsw) - (lne + lse);
    float reduce = max((lnw + lne + lsw + lse) * 0.03125, 1.0 / 128.0);
    dir = clamp(dir / (min(abs(dir.x), abs(dir.y)) + reduce), -8.0, 8.0);
    float2 q = i.pos.xy;
    float4 a = 0.5 * (aa_bilinear(q - dir / 6.0, hi) +
                      aa_bilinear(q + dir / 6.0, hi));
    float4 b = 0.5 * a + 0.25 * (aa_bilinear(q - dir * 0.5, hi) +
                                 aa_bilinear(q + dir * 0.5, hi));
    float lb = aa_luma(b);
    float4 r = (lb < lo || lb > top) ? a : b;
    return float4(r.rgb, m.a);
}

/* [graphics] bloom. bloom_down_ps: a quarter-size picture of what is bright
 * in the scene, each texel the 4x4 block under it with everything below the
 * threshold (pd[0].z, asfloat) taken out. tex0 the scene, pd[0].xy its
 * size. */
float4 bloom_down_ps(CopyOut i) : SV_Target0
{
    int2 hi = int2(pd[0].xy) - 1;
    int2 b = int2(i.pos.xy) * 4;
    float th = asfloat(pd[0].z);
    float3 sum = 0.0;
    [unroll] for (int y = 0; y < 4; y++)
        [unroll] for (int x = 0; x < 4; x++) {
            float3 c = aa_at(b + int2(x, y), hi).rgb;
            float l = max(c.r, max(c.g, c.b));
            sum += c * saturate((l - th) / max(1.0 - th, 0.01));
        }
    return float4(sum / 16.0, 1.0);
}

/* One direction of a 9-tap Gaussian (sigma about 2): pd[0].xy the size,
 * pd[0].z 0 across, 1 down. */
float4 bloom_blur_ps(CopyOut i) : SV_Target0
{
    static const float w[5] = { 0.2042, 0.1802, 0.1238, 0.0663, 0.0276 };
    int2 hi = int2(pd[0].xy) - 1;
    int2 p = int2(i.pos.xy);
    int2 d = pd[0].z != 0 ? int2(0, 1) : int2(1, 0);
    float3 sum = aa_at(p, hi).rgb * w[0];
    [unroll] for (int k = 1; k < 5; k++)
        sum += (aa_at(p + d * k, hi).rgb + aa_at(p - d * k, hi).rgb) * w[k];
    return float4(sum, 1.0);
}

/* THE DEPTH EFFECTS read the scene's depth target, which holds Glide's
 * w-buffer word (wdepth_i above) at the render scale: 4 bits of 1/w's
 * exponent and 12 of its mantissa, inverted. depth_w undoes it to w, the
 * distance along the view, in the game's own units, which neither effect
 * needs to know: they compare distances as ratios. */
float depth_w(float d)
{
    uint z = uint(d * 65535.0 + 0.5);
    if (z >= 65535u)
        return 1.0e9;
    uint k = z >> 12;
    uint mant = 4095u - (z & 4095u);
    float oow = asfloat(((126u - k) << 23) | (mant << 11));
    return oow > 0.0 ? 1.0 / oow : 1.0e9;
}

/* [graphics] ambient_occlusion, at half size: .r how open the pixel is (1
 * open, less in a crease or corner). tex0 the depth target; pd[0].xy the
 * half picture's size, pd[0].zw the raster's origin in the depth target at
 * the render scale; pd[1].x the scale from a half pixel to a depth texel
 * (2), pd[1].y the strength (asfloat).
 *
 * THE OCCLUSION IS A CREASE TEST, NOT A "NEARER" TEST. On any flat surface
 * 1/w is linear across the screen, so the mean of 1/w at two taps opposite
 * each other equals the centre's however steeply the surface is seen: Hydro's
 * water and a cliff face score nothing. Only where the surface folds toward
 * the viewer -- a corner, a hull meeting the water, the inside of a bend --
 * is that mean nearer than the centre, and only that darkens.
 *
 * AN OBJECT IN FRONT LOOKS LIKE A FOLD to depth alone (a hull over the water
 * would draw a dark outline round it), and what tells them apart is size:
 * inside the small radius a real crease moves 1/w by a few percent, an
 * object in front jumps it. A pair moving it by more than 5% is left out,
 * and pairs fade out as they near that. */
float4 ao_ps(CopyOut i) : SV_Target0
{
    int2 org = int2(pd[0].zw);
    float sc = float(pd[1].x);
    float2 hp = floor(i.pos.xy) + 0.5;
    int2 dp = org + int2(hp * sc);
    float w = depth_w(tex0.Load(int3(dp, 0)).r);
    float strength = asfloat(pd[1].y);
    float open = 1.0;
    if (strength > 0.0 && w < 1.0e8) {
        static const float2 k[6] = {
            float2(1.0, 0.0), float2(0.5, 0.866), float2(-0.5, 0.866),
            float2(0.45, 0.26), float2(0.0, 0.52), float2(-0.45, 0.26),
        };
        /* A rotation per pixel of a 4x4 tile, blurred away afterwards. */
        uint2 t = uint2(hp) & 3u;
        float ang = float(t.x * 4u + t.y) * 0.19635;
        float2x2 rot = float2x2(cos(ang), -sin(ang), sin(ang), cos(ang));
        float radius = float(pd[0].y) * 0.02 * sc;
        float c = 1.0 / w;
        float occ = 0.0, used = 0.0;
        [unroll] for (int n = 0; n < 6; n++) {
            int2 o = int2(mul(rot, k[n]) * radius);
            float a = 1.0 / depth_w(tex0.Load(int3(dp + o, 0)).r);
            float b = 1.0 / depth_w(tex0.Load(int3(dp - o, 0)).r);
            float da = abs(a - c) / c, db = abs(b - c) / c;
            float trust = saturate((0.05 - max(da, db)) / 0.02);
            float crease = ((a + b) * 0.5 - c) / c;
            occ += saturate((crease - 0.0015) * 60.0) * trust;
            used += 1.0;
        }
        open = 1.0 - saturate(occ / max(used, 1.0) * strength);
    }
    return float4(open, open, open, 1.0);
}

float3 tex_bilinear(Texture2D t, float2 q, int2 hi)
{
    float2 c = q - 0.5;
    int2 a = int2(floor(c));
    float2 f = c - float2(a);
    float3 t0 = lerp(t.Load(int3(clamp(a, 0, hi), 0)).rgb,
                     t.Load(int3(clamp(a + int2(1, 0), 0, hi), 0)).rgb, f.x);
    float3 t1 = lerp(t.Load(int3(clamp(a + int2(0, 1), 0, hi), 0)).rgb,
                     t.Load(int3(clamp(a + int2(1, 1), 0, hi), 0)).rgb, f.x);
    return lerp(t0, t1, f.y);
}

/* The occlusion applied: tex0 the scene, tex1 ao_ps's picture (blurred)
 * at half size. pd[0].xy the scene's size, pd[0].zw the half's. */
float4 depth_fx_ps(CopyOut i) : SV_Target0
{
    int2 p = int2(i.pos.xy);
    float4 m = tex0.Load(int3(p, 0));
    float open = tex_bilinear(tex1, (float2(p) + 0.5) / 2.0,
                              int2(pd[0].zw) - 1).r;
    return float4(m.rgb * open, m.a);
}

/* [graphics] sun_shafts. sky_mask_ps: the bright parts of the sky, at a
 * quarter size: bright texels where nothing nearer than the far distance
 * was drawn. tex0 the scene, tex1 the depth target; pd[0].xy the scene's
 * size, pd[0].zw the raster's origin in the depth target, pd[1].x the
 * render scale. */
float4 sky_mask_ps(CopyOut i) : SV_Target0
{
    int2 hi = int2(pd[0].xy) - 1;
    int2 org = int2(pd[0].zw);
    int2 b = int2(i.pos.xy) * 4;
    float3 sum = 0.0;
    [unroll] for (int y = 0; y < 4; y += 2)
        [unroll] for (int x = 0; x < 4; x += 2) {
            int2 p = clamp(b + int2(x, y), int2(0, 0), hi);
            float3 c = tex0.Load(int3(p, 0)).rgb;
            uint z = uint(tex1.Load(int3(org + p, 0)).r * 65535.0 + 0.5);
            float l = max(c.r, max(c.g, c.b));
            float far = saturate(float(int(z) - 0xC000) / 4096.0);
            sum += c * saturate((l - 0.72) / 0.28) * far;
        }
    return float4(sum / 4.0, 1.0);
}

/* Where the sun is, into one texel: .xy its centre (0..1 of the picture),
 * .z how clearly there is one. A sun is a small spot far brighter than the
 * sky around it; a cloud is as bright as its own surroundings, so on a grid
 * of at most 48 x 27 points of the sky mask each scores its brightness above
 * the mean of a ring around it, and the centre is weighted by that score to
 * the fourth power, so the sun outweighs every cloud. tex0 the mask,
 * pd[0].xy its size. */
float sky_l(int2 p, int2 hi)
{
    float3 c = tex0.Load(int3(clamp(p, int2(0, 0), hi), 0)).rgb;
    return dot(c, float3(0.333, 0.333, 0.333));
}

float4 sun_find_ps(CopyOut i) : SV_Target0
{
    int2 n = int2(pd[0].xy);
    int2 hi = n - 1;
    int2 g = min(n, int2(48, 27));
    float ring = max(float(n.y) * 0.07, 2.0);
    float3 acc = 0.0;
    float best = 0.0;
    for (int y = 0; y < g.y; y++)
        for (int x = 0; x < g.x; x++) {
            int2 p = int2((float2(x, y) + 0.5) * float2(n) / float2(g));
            float core = sky_l(p, hi);
            if (core < 0.2)
                continue;
            float around = 0.0;
            [unroll] for (int k = 0; k < 8; k++) {
                float ang = float(k) * 0.7853982;
                around += sky_l(p + int2(float2(cos(ang), sin(ang)) * ring), hi);
            }
            float score = saturate((core - around / 8.0) * 2.5) * core;
            float wgt = score * score * score * score;
            float2 u = (float2(p) + 0.5) / float2(n);
            acc += float3(u * wgt, wgt);
            best = max(best, score);
        }
    if (acc.z <= 1.0e-6)
        return float4(0.5, 0.5, 0.0, 1.0);
    return float4(acc.xy / acc.z, saturate(best * 1.6), 1.0);
}

/* The shafts: light from the sun, smeared toward it and fading along the
 * way, so what stands in front of the sun casts them and the clouds
 * elsewhere do not. The light is the bright sky near the sun and a disc at
 * the sun itself wherever nothing nearer than the sky was drawn there. tex0
 * the mask, tex1 the sun's texel, tex2 the depth target; pd[0].xy the
 * mask's size, pd[0].zw the raster's origin in the depth target (a mask
 * texel is 4x4 of its texels); pd[1].w 1 when pd[1].xy is the game's own sun (0..1),
 * 2 when the game drew no sun, 0 to use tex1. */
float4 shafts_ps(CopyOut i) : SV_Target0
{
    int2 hi = int2(pd[0].xy) - 1;
    float4 sun = tex1.Load(int3(0, 0, 0));
    if (pd[1].w == 1u)
        sun = float4(asfloat(pd[1].xy), 1.0, 1.0);
    else if (pd[1].w == 2u)
        sun.z = 0.0;
    if (sun.z <= 0.0)
        return float4(0.0, 0.0, 0.0, 1.0);
    float2 size = float2(pd[0].xy);
    float2 sp = sun.xy * size;
    float reach = size.y * 0.16, disc = size.y * 0.035;
    int2 org = int2(pd[0].zw);
    float2 q = i.pos.xy;
    float2 step = (sp - q) / 40.0;
    float3 sum = 0.0;
    float decay = 1.0;
    [loop] for (int k = 0; k < 40; k++) {
        float2 d = (q - sp) / reach;
        float3 l = tex_bilinear(tex0, q, hi) * exp(-dot(d, d));
        float2 e = (q - sp) / disc;
        float r2 = dot(e, e);
        if (r2 < 4.0) {
            uint z = uint(tex2.Load(int3(org + int2(q * 4.0), 0)).r * 65535.0 + 0.5);
            if (z >= 0xC000u)
                l += float3(1.0, 0.95, 0.85) * exp(-r2);
        }
        sum += l * decay;
        decay *= 0.965;
        q += step;
    }
    return float4(sum / 40.0 * 3.0 * sun.z, 1.0);
}

/* [graphics] speed_blur: while boosting, the scene streaked outward from
 * the point ahead, nothing at the centre and most at the edges, as at
 * speed the world passes fastest at the sides. tex0 the scene through a
 * filtered sampler; pd[0].xy its size, pd[0].z the streak's length as a
 * share of the distance from the centre (asfloat). */
float4 speed_blur_ps(CopyOut i) : SV_Target0
{
    float2 size = float2(pd[0].xy);
    float2 uv = i.pos.xy / size;
    float len = asfloat(pd[0].z);
    float4 m = tex0.SampleLevel(smp0, uv, 0.0);
    float2 c = float2(0.5, 0.45);
    float2 d = uv - c;
    float r = length(d * float2(size.x / size.y, 1.0));
    float edge = smoothstep(0.12, 0.6, r);
    if (len * edge <= 0.0005)
        return m;
    float3 sum = 0.0;
    [unroll] for (int k = 0; k < 12; k++) {
        float t = float(k) / 11.0;
        sum += tex0.SampleLevel(smp0, uv - d * (len * edge * t), 0.0).rgb;
    }
    return float4(sum / 12.0, m.a);
}

/* The scene on its way to the display: tex0 the scene, texel for pixel;
 * tex1 the blurred bloom and tex2 the shafts, both at a quarter of its size,
 * screened over it at pd[0].z and pd[1].w (asfloat); then [graphics]
 * colour_grading, pd[1]: contrast, saturation (asfloat), and the tint in
 * pd[2].xyz. pd[0].xy the scene's size, pd[0].w the quarter's width and
 * pd[1].z its height. */
float4 post_final_ps(CopyOut i) : SV_Target0
{
    int2 p = int2(i.pos.xy);
    float4 m = tex0.Load(int3(p, 0));
    float3 c = m.rgb;
    float bloom = asfloat(pd[0].z), shafts = asfloat(pd[1].w);
    int2 qhi = int2(pd[0].w, pd[1].z) - 1;
    float2 q = (float2(p) + 0.5) / 4.0;
    /* Screen, not add: a bright pixel glows without clipping flat. */
    if (bloom > 0.0) {
        float3 g = saturate(tex_bilinear(tex1, q, qhi) * bloom);
        c = 1.0 - (1.0 - c) * (1.0 - g);
    }
    if (shafts > 0.0) {
        float3 g = saturate(tex_bilinear(tex2, q, qhi) * shafts);
        c = 1.0 - (1.0 - c) * (1.0 - g);
    }
    float contrast = asfloat(pd[1].x), sat = asfloat(pd[1].y);
    if (contrast > 0.0) {
        c = saturate((c - 0.5) * contrast + 0.5);
        float l = dot(c, float3(0.299, 0.587, 0.114));
        c = saturate(lerp(float3(l, l, l), c, sat) * asfloat(pd[2].xyz));
    }
    return float4(c, m.a);
}

/* [graphics] crt: the finished picture, HUD and all, drawn into the window
 * like a cabinet's monitor. pd[0].x 1 scanlines, 2 scanlines with the
 * tube's curve, mask and corners; pd[0].y the game's rows; pd[0].z the
 * picture's height in window pixels, pd[0].w its width (asfloat). */
float4 crt_ps(CopyOut i) : SV_Target0
{
    uint mode = pd[0].x;
    float rows = float(pd[0].y), outh = asfloat(pd[0].z), outw = asfloat(pd[0].w);
    float2 uv = i.uv;
    float edge = 1.0;
    if (mode >= 2) {
        float2 c = uv * 2.0 - 1.0;
        c *= 1.0 + float2(c.y * c.y * 0.045, c.x * c.x * 0.06);
        uv = c * 0.5 + 0.5;
        if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0)
            return float4(0.0, 0.0, 0.0, 1.0);
        /* Rounded, darkened corners. */
        float2 e = min(uv, 1.0 - uv) * float2(outw, outh);
        edge = saturate(min(e.x, e.y) / 6.0);
        float2 v = uv * (1.0 - uv);
        edge *= pow(saturate(v.x * v.y * 16.0), 0.18);
    }
    float3 col = tex0.Sample(smp0, uv).rgb;
    /* A row is lit at its middle and dark between rows, once a row has the
     * window pixels to show it. */
    float per = outh / max(rows, 1.0);
    if (per >= 1.5) {
        float strength = mode >= 2 ? 0.5 : 0.38;
        float f = frac(uv.y * rows) - 0.5;
        float beam = 0.5 + 0.5 * cos(6.2831853 * f);
        col *= lerp(1.0, beam, strength) * (1.0 + strength * 0.55);
    }
    if (mode >= 2) {
        uint k = uint(i.pos.x) % 3u;
        float3 mask = k == 0 ? float3(1.08, 0.94, 0.94)
                    : k == 1 ? float3(0.94, 1.08, 0.94)
                             : float3(0.94, 0.94, 1.08);
        col *= mask;
    }
    return float4(saturate(col) * edge, 1.0);
}

/* Under a bezel, the presented picture and the art over it: one filtered
 * sample, the art premultiplied with its mips; the pipeline blends or not. */
float4 bezel_ps(CopyOut i) : SV_Target0
{
    return tex0.Sample(smp0, i.uv);
}

/* The magnified layer laid over the target. pd[0].xy is the offset into the
 * magnified pictures, pd[0].z the scale; tex0 is the magnified layer, tex1
 * the layer, tex2 the magnified native picture (target and layer composed at
 * 1x). A native pixel the layer covers completely hides the target, as at
 * 1x, so a sample inside one is the magnified native picture, which never
 * sees what lies under it: under an opaque page is whatever an earlier
 * screen left there. Elsewhere the magnified layer goes over the target at
 * the render scale. The pipeline blends ONE / ONE_MINUS_SRC_ALPHA. */
float4 compose_ps(CopyOut i) : SV_Target0
{
    int2 p = int2(i.pos.xy) + asint(pd[0].xy);
    float4 t = tex1.Load(int3(p / asint(pd[0].z), 0));
    if (t.a >= 1.0)
        return float4(tex2.Load(int3(p, 0)).rgb, 1.0);
    return tex0.Load(int3(p, 0));
}

/* The 2D layer magnified to the render scale, premultiplied in and out.
 * pd[0].x is the scale; pd[1] the valid field (x0, y0, x1, y1) in native
 * pixels. Inside the field a sample is bilinear with its taps held inside
 * the field, so nothing beyond the picture bleeds into its edge; outside it
 * a sample replicates its native pixel. */
float4 upscale_bilinear_ps(CopyOut i) : SV_Target0
{
    float n = float(pd[0].x);
    int4 f = asint(pd[1]);
    float2 u = (floor(i.pos.xy) + 0.5) / n;
    if (u.x < float(f.x) || u.y < float(f.y) ||
        u.x >= float(f.z) || u.y >= float(f.w))
        return tex0.Load(int3(int2(u), 0));
    float2 c = clamp(u - 0.5, float2(f.xy), float2(f.zw - 1));
    int2 a = int2(floor(c));
    int2 b = min(a + 1, f.zw - 1);
    float2 t = c - float2(a);
    float4 c00 = tex0.Load(int3(a.x, a.y, 0));
    float4 c10 = tex0.Load(int3(b.x, a.y, 0));
    float4 c01 = tex0.Load(int3(a.x, b.y, 0));
    float4 c11 = tex0.Load(int3(b.x, b.y, 0));
    return lerp(lerp(c00, c10, t.x), lerp(c01, c11, t.x), t.y);
}

/* The 2D layer's sharper magnifiers, beside upscale_bilinear_ps and with its
 * conventions: pd[0].x is the scale, pd[1] the valid field in native pixels,
 * taps are held inside the field and a sample outside it replicates its
 * native pixel. pd[0].z set means the picture is opaque: its alpha is
 * coverage, not picture. Premultiplied in and out. */
float4 mag_at(int2 p, int4 f)
{
    float4 c = tex0.Load(int3(clamp(p, f.xy, f.zw - 1), 0));
    if (pd[0].z != 0u)
        c.a = 1.0;
    return c;
}

float4 mag_out(float4 c)
{
    c = saturate(c);
    c.rgb = min(c.rgb, c.a);
    return c;
}

/* The native position of this sample, or false outside the field. */
bool mag_inside(float2 pos, out float2 u, out int4 f)
{
    f = asint(pd[1]);
    u = (floor(pos) + 0.5) / float(pd[0].x);
    return u.x >= float(f.x) && u.y >= float(f.y) &&
           u.x < float(f.z) && u.y < float(f.w);
}

float4 mag_replicate(float2 u)
{
    float4 c = tex0.Load(int3(int2(u), 0));
    if (pd[0].z != 0u)
        c.a = 1.0;
    return c;
}

/* Catmull-Rom weights for the taps at -1, 0, 1, 2 from a fraction t. */
float4 catmull_rom_w(float t)
{
    float t2 = t * t, t3 = t2 * t;
    return float4(-0.5 * t3 + t2 - 0.5 * t,
                   1.5 * t3 - 2.5 * t2 + 1.0,
                  -1.5 * t3 + 2.0 * t2 + 0.5 * t,
                   0.5 * t3 - 0.5 * t2);
}

float4 upscale_catmull_ps(CopyOut i) : SV_Target0
{
    float2 u;
    int4 f;
    if (!mag_inside(i.pos.xy, u, f))
        return mag_replicate(u);
    float2 c = u - 0.5;
    int2 a = int2(floor(c));
    float4 wx = catmull_rom_w(c.x - float(a.x));
    float4 wy = catmull_rom_w(c.y - float(a.y));
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    [unroll] for (int y = 0; y < 4; y++) {
        float4 row = float4(0.0, 0.0, 0.0, 0.0);
        [unroll] for (int x = 0; x < 4; x++)
            row += wx[x] * mag_at(a + int2(x - 1, y - 1), f);
        sum += wy[y] * row;
    }
    return mag_out(sum);
}

/* AMD FidelityFX Super Resolution 1, condensed to the 2D layer's needs: one
 * static picture, any integer scale, 32-bit floats, full RGBA. From AMD's
 * ffx_fsr1.h v1.20210629 (https://github.com/GPUOpen-Effects/FidelityFX-FSR).
 * EASU upscales along the local edge with a windowed Lanczos-2 approximation;
 * RCAS then sharpens at 0.2 stops, as far as the neighbourhood allows without
 * clipping. Everything from here to the end of fsr_rcas_ps is under AMD's
 * licence:
 *
 * Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to
 * deal in the Software without restriction, including without limitation the
 * rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE. */
float fsr_luma(float4 c)
{
    return c.b * 0.5 + (c.r * 0.5 + c.g);
}

/* One bilinear corner's share of the edge direction and length, from the
 * '+' around its centre c: a above, b left, d right, e below. */
void easu_edge(inout float2 dir, inout float len, float w,
               float a, float b, float c, float d, float e)
{
    float dx = d - b, dy = e - a;
    float mx = max(abs(d - c), abs(c - b));
    float my = max(abs(e - c), abs(c - a));
    float lx = mx > 0.0 ? saturate(abs(dx) / mx) : 0.0;
    float ly = my > 0.0 ? saturate(abs(dy) / my) : 0.0;
    dir += float2(dx, dy) * w;
    len += (lx * lx + ly * ly) * w;
}

void easu_tap(inout float4 sum, inout float wsum, float2 off, float2 dir,
              float2 len2, float lob, float clp, float4 c)
{
    float2 v = float2(off.x * dir.x + off.y * dir.y,
                      off.y * dir.x - off.x * dir.y) * len2;
    float d2 = min(dot(v, v), clp);
    float wb = 0.4 * d2 - 1.0, wa = lob * d2 - 1.0;
    float w = (25.0 / 16.0 * wb * wb - (25.0 / 16.0 - 1.0)) * (wa * wa);
    sum += c * w;
    wsum += w;
}

float4 fsr_easu_ps(CopyOut i) : SV_Target0
{
    float2 u;
    int4 f;
    if (!mag_inside(i.pos.xy, u, f))
        return mag_replicate(u);
    float2 pp = u - 0.5;
    int2 p = int2(floor(pp));
    pp -= float2(p);

    /*   b c
     * e F g h
     * I j k l
     *   n o    F is the native pixel up and left of the sample. */
    float4 b = mag_at(p + int2(0, -1), f), c = mag_at(p + int2(1, -1), f);
    float4 e = mag_at(p + int2(-1, 0), f), F = mag_at(p, f);
    float4 g = mag_at(p + int2(1, 0), f), h = mag_at(p + int2(2, 0), f);
    float4 I = mag_at(p + int2(-1, 1), f), j = mag_at(p + int2(0, 1), f);
    float4 k = mag_at(p + int2(1, 1), f), l = mag_at(p + int2(2, 1), f);
    float4 n = mag_at(p + int2(0, 2), f), o = mag_at(p + int2(1, 2), f);
    float bL = fsr_luma(b), cL = fsr_luma(c), eL = fsr_luma(e);
    float fL = fsr_luma(F), gL = fsr_luma(g), hL = fsr_luma(h);
    float iL = fsr_luma(I), jL = fsr_luma(j), kL = fsr_luma(k);
    float lL = fsr_luma(l), nL = fsr_luma(n), oL = fsr_luma(o);

    float2 dir = float2(0.0, 0.0);
    float len = 0.0;
    easu_edge(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);
    easu_edge(dir, len, pp.x * (1.0 - pp.y), cL, fL, gL, hL, kL);
    easu_edge(dir, len, (1.0 - pp.x) * pp.y, fL, iL, jL, kL, nL);
    easu_edge(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);

    float r2 = dot(dir, dir);
    dir = r2 < 1.0 / 32768.0 ? float2(1.0, 0.0) : dir * rsqrt(r2);
    len = 0.5 * len;
    len *= len;
    /* The kernel stretches along an edge, up to sqrt(2) on a diagonal, and
     * narrows across it; its window shifts with how much edge there is. */
    float stretch = 1.0 / max(abs(dir.x), abs(dir.y));
    float2 len2 = float2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    float wsum = 0.0;
    easu_tap(sum, wsum, float2(0.0, -1.0) - pp, dir, len2, lob, clp, b);
    easu_tap(sum, wsum, float2(1.0, -1.0) - pp, dir, len2, lob, clp, c);
    easu_tap(sum, wsum, float2(-1.0, 1.0) - pp, dir, len2, lob, clp, I);
    easu_tap(sum, wsum, float2(0.0, 1.0) - pp, dir, len2, lob, clp, j);
    easu_tap(sum, wsum, float2(0.0, 0.0) - pp, dir, len2, lob, clp, F);
    easu_tap(sum, wsum, float2(-1.0, 0.0) - pp, dir, len2, lob, clp, e);
    easu_tap(sum, wsum, float2(1.0, 1.0) - pp, dir, len2, lob, clp, k);
    easu_tap(sum, wsum, float2(2.0, 1.0) - pp, dir, len2, lob, clp, l);
    easu_tap(sum, wsum, float2(2.0, 0.0) - pp, dir, len2, lob, clp, h);
    easu_tap(sum, wsum, float2(1.0, 0.0) - pp, dir, len2, lob, clp, g);
    easu_tap(sum, wsum, float2(1.0, 2.0) - pp, dir, len2, lob, clp, o);
    easu_tap(sum, wsum, float2(0.0, 2.0) - pp, dir, len2, lob, clp, n);
    /* No ringing: held to the range of the four nearest pixels. */
    float4 mn = min(min(F, g), min(j, k)), mx = max(max(F, g), max(j, k));
    return mag_out(clamp(sum / wsum, mn, mx));
}

/* RCAS over EASU's output (tex0, at the render scale). The field is pd[1]
 * times the scale; outside it a sample passes through. */
float4 fsr_rcas_ps(CopyOut i) : SV_Target0
{
    const float limit = 0.25 - 1.0 / 16.0;
    const float sharpness = 0.8705506;          /* 0.2 stops: exp2(-0.2) */
    int2 p = int2(i.pos.xy);
    int4 g = asint(pd[1]) * int(pd[0].x);
    float4 e = tex0.Load(int3(p, 0));
    if (p.x < g.x || p.y < g.y || p.x >= g.z || p.y >= g.w)
        return e;
    float4 b = tex0.Load(int3(clamp(p + int2(0, -1), g.xy, g.zw - 1), 0));
    float4 d = tex0.Load(int3(clamp(p + int2(-1, 0), g.xy, g.zw - 1), 0));
    float4 f = tex0.Load(int3(clamp(p + int2(1, 0), g.xy, g.zw - 1), 0));
    float4 h = tex0.Load(int3(clamp(p + int2(0, 1), g.xy, g.zw - 1), 0));

    /* Less sharpening where the centre stands out alone: likely grain. */
    float bL = fsr_luma(b), dL = fsr_luma(d), eL = fsr_luma(e);
    float fL = fsr_luma(f), hL = fsr_luma(h);
    float range = max(max(max(bL, dL), max(eL, fL)), hL) -
                  min(min(min(bL, dL), min(eL, fL)), hL);
    float nz = range > 0.0
        ? saturate(abs(0.25 * (bL + dL + fL + hL) - eL) / range) : 0.0;
    nz = 1.0 - 0.5 * nz;

    /* The strongest negative lobe that keeps every channel in 0..1; a
     * channel that does not vary sets no limit. */
    float4 mn = min(min(b, d), min(f, h)), mx = max(max(b, d), max(f, h));
    float4 hit = max(-min(mn, e) / (4.0 * mx),
                     (1.0 - max(mx, e)) / (4.0 * mn - 4.0));
    hit = max(mx, e) - min(mn, e) > 1.0 / 1024.0 ? hit : -1.0;
    float lobe = max(-limit, min(max(max(hit.x, hit.y), max(hit.z, hit.w)),
                                 0.0)) * sharpness * nz;
    return mag_out((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0));
}

/* An empty stretch of a layer: transparent, with pd[0].y as its depth. */
ClearOut clear_layer_ps(CopyOut i)
{
    ClearOut o;
    o.color = float4(0.0, 0.0, 0.0, 0.0);
    o.depth = float(pd[0].y & 65535) / 65535.0;
    return o;
}

float4 clear_layer_color_ps(CopyOut i) : SV_Target0
{
    return float4(0.0, 0.0, 0.0, 0.0);
}

/* The 2D layer's depth: the scaled depth taken at each native pixel's
 * centre sub-pixel, as depth_resolve_ps takes it, written as depth. */
ClearOut layer_depth_ps(CopyOut i)
{
    ClearOut o;
    uint scale = pd[0].x;
    int2 p = int2(i.pos.xy) * int(scale) + int(scale / 2);
    o.color = float4(0.0, 0.0, 0.0, 0.0);
    o.depth = tex0.Load(int3(p, 0)).r;
    return o;
}

/* The depth buffer at native resolution, for a caller that locks it. Each
 * native pixel takes the sub-pixel at the centre of its scale x scale block,
 * the one a 1x surface would have rasterised, and loads it unfiltered: a depth
 * word is compared for equality, so it must come back exact. */
float4 depth_resolve_ps(CopyOut i) : SV_Target0
{
    uint scale = pd[0].x;
    int2 p = int2(i.pos.xy) * int(scale) + int(scale / 2);
    return float4(tex0.Load(int3(p, 0)).r, 0.0, 0.0, 1.0);
}


ClearOut clear_ps(CopyOut i)
{
    ClearOut o;
    /* The interpolant stays in the signature so this stage pairs with copy_vs;
     * the clear value itself is uniform across the rectangle. */
    uint c = pd[0].x;
    o.color = float4(float((c >> 16) & 255), float((c >> 8) & 255),
                     float(c & 255), 255.0) / 255.0;
    o.depth = float(pd[0].y & 65535) / 65535.0;
    return o;
}

/* ---- [graphics] prop_density: the props ----------------------------------
 * Palm trees, bushes, boulders and six kinds of hanging vine, each made
 * here from the vertex's number alone, so no mesh is stored: a prop is a
 * set of grids of quads (six vertices each) laid over its own parametric
 * shape. One instanced draw per group; vd holds the camera and the
 * instances (gpu.c): vd[0..2] the camera's rows (world to camera) and its
 * position in .w, vd[3] (w per world unit, the focal length and the
 * picture's centre in target pixels), vd[4] (clock, wind, group), vd[5] the
 * sun in the world, and from vd[8] two float4 per prop (gpu_int.h). */

struct PropOut
{
    float4 pos  : SV_Position;
    float3 n    : TEXCOORD0;
    float3 col  : TEXCOORD1;
    float  w    : TEXCOORD2;
    float3 wpos : TEXCOORD3;
    float3 tuv  : TEXCOORD4;            /* the surface's own u, v, material */
    nointerpolation float fade : TEXCOORD5;
};

/* mat: 0 plain, 1 bark, 2 leaf, 3 rib */
struct PropVert { float3 p; float3 n; float3 col; float flex; float3 tuv; };

float2 prop_corner(uint c)
{
    /* Two triangles: (0,0) (1,0) (1,1), (0,0) (1,1) (0,1). */
    return c == 0 ? float2(0, 0) : c == 1 ? float2(1, 0) : c == 2 ? float2(1, 1)
         : c == 3 ? float2(0, 0) : c == 4 ? float2(1, 1) : float2(0, 1);
}

float prop_rand(float seed, float k) { return w_hash(float2(seed * 17.13 + k, k * 3.7 + 1.1)); }

/* A palm tree, about 22 units tall before its size. Near (lod 0): a
 * leaning trunk of 8 sides by 16 swollen rings (128 quads), four coconuts
 * (48) and nine fronds folded along their rib, 2 by 6 (108): 284 quads.
 * Far (lod 1): 6 by 6 rings and the fronds 2 by 4 (108). */
PropVert prop_palm(uint q, float2 uv, float seed, uint lod)
{
    PropVert o;
    float H = 22.0, lean = 0.18 + 0.25 * prop_rand(seed, 1.0);
    uint sides = lod == 0 ? 8u : 6u, rings = lod == 0 ? 16u : 6u;
    uint ntrunk = sides * rings;
    o.tuv = 0.0;
    if (q < ntrunk) {
        float a = (float(q % sides) + uv.x) / float(sides) * 6.2831853;
        float t = (float(q / sides) + uv.y) / float(rings);
        float swell = lod == 0 ? 1.0 + 0.08 * pow(1.0 - abs(frac(t * 16.0) * 2.0 - 1.0), 3.0) : 1.0;
        float r = 0.62 * (1.0 - 0.38 * t) * (1.0 + 0.25 * saturate(0.15 - t) / 0.15) * swell;
        float3 c = float3(lean * H * t * t, H * t, 0.0);
        o.n = float3(cos(a), 0.15, sin(a));
        o.p = c + float3(cos(a) * r, 0.0, sin(a) * r);
        o.col = float3(0.42, 0.33, 0.22);
        o.flex = t * t;
        o.tuv = float3(a / 6.2831853, t * 16.0, 1.0);
        return o;
    }
    q -= ntrunk;
    float3 top = float3(lean * H, H, 0.0);
    if (lod == 0 && q < 48) {
        uint k = q / 12, qq = q % 12;
        float th = (float(qq / 4) + uv.y) / 3.0 * 3.14159;
        float ph = (float(qq % 4) + uv.x) / 4.0 * 6.2831853;
        float ang = float(k) * 1.5708 + seed;
        float3 cen = top + float3(cos(ang) * 0.75, -0.75, sin(ang) * 0.75);
        float3 sn = float3(sin(th) * cos(ph), cos(th), sin(th) * sin(ph));
        o.p = cen + sn * 0.5;
        o.n = sn;
        o.col = lerp(float3(0.30, 0.34, 0.12), float3(0.38, 0.26, 0.12), prop_rand(seed, float(k) + 40.0));
        o.flex = 1.0;
        return o;
    }
    if (lod == 0)
        q -= 48;
    uint nf = 9u, per = lod == 0 ? 12u : 8u, fsegs = lod == 0 ? 6u : 4u;
    uint k = q / per, rem = q % per;
    float phi = (float(k) + 0.35 * prop_rand(seed, float(k) + 2.0)) / float(nf) * 6.2831853;
    float L = 8.5 + 2.0 * prop_rand(seed, float(k) + 5.0);
    float droop = 0.85 + 0.3 * prop_rand(seed, float(k) + 11.0);
    float3 dir = float3(cos(phi), 0.0, sin(phi)), side_d = float3(-sin(phi), 0.0, cos(phi));
    float3 leafc = lerp(float3(0.15, 0.40, 0.10), float3(0.22, 0.46, 0.12), prop_rand(seed, float(k) + 9.0));
    {
        uint side = rem / fsegs, seg = rem % fsegs;
        float s = (float(seg) + uv.y) / float(fsegs);
        float wid = 1.4 * pow(sin(3.14159 * saturate(s * 0.9 + 0.05)), 0.7) * (1.0 - 0.35 * s);
        float across = uv.x * (side == 0 ? -1.0 : 1.0);
        float3 rib = top + dir * (L * s) + float3(0.0, L * (0.38 * s - 0.95 * droop * s * s), 0.0);
        o.p = rib + side_d * (wid * across) - float3(0.0, wid * abs(across) * 0.45, 0.0);
        o.n = normalize(float3(0.0, 1.0, 0.0) + side_d * (across * 0.6) - dir * 0.3);
        o.col = lerp(leafc, float3(0.42, 0.50, 0.16), s * s);
        o.flex = 1.0 + s * 0.5;
        o.tuv = float3(abs(across), s, 2.0);
        return o;
    }
}

/* A bush: three lumpy blobs of 8 by 5 quads each (120). */
PropVert prop_bush(uint q, float2 uv, float seed)
{
    PropVert o;
    o.tuv = 0.0;
    uint b = q / 40, qq = q % 40;
    float th = (float(qq / 8) + uv.y) / 5.0 * 3.14159;
    float ph = (float(qq % 8) + uv.x) / 8.0 * 6.2831853;
    float3 cen = b == 0 ? float3(0.0, 1.5, 0.0) : b == 1 ? float3(1.5, 1.1, 0.6)
                                                       : float3(-1.3, 1.0, -0.8);
    float rad = (b == 0 ? 2.0 : 1.5) * (0.85 + 0.3 * prop_rand(seed, float(b)));
    float3 sn = float3(sin(th) * cos(ph), cos(th), sin(th) * sin(ph));
    float lump = 1.0 + 0.16 * sin(ph * 3.0 + th * 4.0 + seed * 9.0) +
                 0.1 * sin(ph * 7.0 - th * 5.0 + seed * 3.0);
    o.p = cen + sn * rad * lump * float3(1.0, 0.8, 1.0);
    o.n = sn;
    o.col = lerp(float3(0.10, 0.27, 0.08), float3(0.22, 0.40, 0.12),
                 prop_rand(seed, float(b) + 4.0)) * (0.8 + 0.25 * saturate(sn.y + 0.5));
    o.flex = saturate(o.p.y / 3.5);
    return o;
}

/* A boulder: a sphere of 8 by 6 quads (48), flattened, knocked about and
 * sunk a little into the sand. */
PropVert prop_boulder(uint q, float2 uv, float seed)
{
    PropVert o;
    o.tuv = 0.0;
    float th = (float(q / 8) + uv.y) / 6.0 * 3.14159;
    float ph = (float(q % 8) + uv.x) / 8.0 * 6.2831853;
    float3 sn = float3(sin(th) * cos(ph), cos(th), sin(th) * sin(ph));
    float lump = 1.0 + 0.22 * sin(ph * 2.0 + seed * 11.0) * sin(th * 3.0 + seed * 5.0) +
                 0.1 * sin(ph * 5.0 + th * 2.0 + seed * 7.0);
    float r = 2.6 * lump;
    o.p = sn * r * float3(1.2, 0.72, 1.0) + float3(0.0, 0.9, 0.0);
    o.n = normalize(sn * float3(0.8, 1.4, 1.0));
    float g = 0.85 + 0.3 * prop_rand(seed, 2.0);
    o.col = lerp(float3(0.42, 0.40, 0.37), float3(0.50, 0.44, 0.35),
                 prop_rand(seed, 3.0)) * g;
    o.flex = 0.0;
    return o;
}

/* Vines hanging down a rock face from where they grow: up to six strands
 * of 10 segments, each a narrow ribbon with a leaf at each segment (120
 * quads). x along the face, y up, z out of it. Six kinds: thin ivy, a
 * thick curtain, a leafy cluster, a flowering vine, bare roots and a beard
 * of moss. */
PropVert prop_vine(uint q, float2 uv, float seed, uint kind)
{
    static const float4 k_v[6] = {      /* strands, length, width, leaf */
        float4(3, 10.0, 0.14, 0.55), float4(6, 14.0, 0.26, 0.75),
        float4(4, 6.0, 0.16, 1.05), float4(4, 9.0, 0.13, 0.65),
        float4(5, 12.0, 0.18, 0.0), float4(6, 4.5, 0.10, 0.30),
    };
    static const float3 k_c[6] = {
        float3(0.16, 0.36, 0.10), float3(0.10, 0.27, 0.08),
        float3(0.24, 0.48, 0.12), float3(0.15, 0.38, 0.10),
        float3(0.33, 0.24, 0.15), float3(0.42, 0.46, 0.16),
    };
    PropVert o;
    o.tuv = 0.0;
    float4 v = k_v[kind];
    uint j = q / 20, qq = q % 20, part = qq / 10, seg = qq % 10;
    if (float(j) >= v.x || (part == 1 && v.w <= 0.0)) {
        o.p = 0.0; o.n = float3(0, 0, 1); o.col = 0.0; o.flex = 0.0;
        return o;
    }
    float len = v.y * (0.6 + 0.5 * prop_rand(seed, float(j)));
    float x0 = (float(j) - (v.x - 1.0) * 0.5) * 0.85 + 0.3 * (prop_rand(seed, float(j) + 7.0) - 0.5);
    float s = part == 0 ? (float(seg) + uv.y) / 10.0 : (float(seg) + 0.5) / 10.0;
    /* Each strand twists round as it hangs: a helix about its line, and
     * its stem turning with it. */
    float turns = 1.2 + 1.6 * prop_rand(seed, float(j) + 13.0);
    float tw = s * turns * 6.2831853 + float(j) * 1.7;
    float hr = 0.28 + 0.12 * prop_rand(seed, float(j) + 17.0);
    float3 c = float3(x0 + hr * cos(tw) + 0.2 * sin(s * 5.0 + float(j) * 2.0),
                      -len * s, 0.4 + hr * sin(tw) + 0.15 * sin(s * 3.0 + float(j)));
    float3 col = k_c[kind] * (0.85 + 0.3 * prop_rand(seed, float(j) + 3.0));
    if (part == 0) {
        /* A stem, tapering, turned to the view a little either way. */
        float3 across = float3(cos(tw * 1.5), 0.0, sin(tw * 1.5));
        o.p = c + across * ((uv.x - 0.5) * v.z * (1.0 - 0.6 * s));
        o.n = float3(0.0, 0.0, 1.0);
        o.col = kind == 4 ? col : col * 0.8;
    } else {
        float sz = v.w * 0.75 * (0.6 + 0.6 * prop_rand(seed, float(q)));
        float tilt = (prop_rand(seed, float(q) + 1.0) - 0.5) * 1.6;
        float2 d = float2(uv.x - 0.5, uv.y - 0.5) * sz;
        o.p = c + float3(d.x * cos(tilt) - d.y * sin(tilt),
                         d.x * sin(tilt) + d.y * cos(tilt), 0.12);
        o.n = normalize(float3(0.0, 0.3, 1.0));
        o.col = col;
        o.tuv = float3(uv.x, uv.y, 4.0);
        /* The flowering kind: every third leaf a red or yellow flower. */
        if (kind == 3 && (seg % 3) == 1)
            o.col = prop_rand(seed, float(j)) > 0.5 ? float3(0.85, 0.16, 0.12)
                                                    : float3(0.95, 0.78, 0.18);
    }
    o.flex = s;
    return o;
}

/* Ground cover, about 2 units across before its size, 48 quads: a fern
 * (seven arching fronds cut into leaflets), a broad-leaved plant (five big
 * leaves on stems) or a tuft of grass (eight blades), each blade or frond
 * 6 segments of 1 quad. */
PropVert prop_cover(uint q, float2 uv, float seed, uint kind)
{
    PropVert o;
    o.tuv = 0.0;
    uint nb = kind == 0 ? 7u : kind == 1 ? 5u : 8u;
    uint b = q / 6, seg = q % 6;
    if (b >= nb) {
        o.p = 0.0; o.n = float3(0, 1, 0); o.col = 0.0; o.flex = 0.0;
        return o;
    }
    float phi = (float(b) + 0.4 * prop_rand(seed, float(b))) / float(nb) * 6.2831853;
    float3 dir = float3(cos(phi), 0.0, sin(phi)), side = float3(-sin(phi), 0.0, cos(phi));
    float s = (float(seg) + uv.y) / 6.0;
    float L, rise, fall, wid;
    float3 col;
    if (kind == 0) {            /* fern */
        L = 2.6; rise = 1.1; fall = 1.4; wid = 0.55 * (1.0 - 0.75 * s);
        col = float3(0.16, 0.38, 0.10);
    } else if (kind == 1) {     /* broad leaf: a bare stem, then the leaf */
        L = 2.2; rise = 1.6; fall = 1.1;
        wid = s < 0.35 ? 0.06 : 0.75 * sin(3.14159 * saturate((s - 0.35) / 0.65));
        col = s < 0.35 ? float3(0.20, 0.30, 0.10) : float3(0.12, 0.34, 0.09);
    } else {                    /* grass: nearly upright blades */
        L = 0.6; rise = 2.2; fall = 0.5; wid = 0.12 * (1.0 - s);
        col = float3(0.24, 0.42, 0.13);
    }
    float len = 0.75 + 0.5 * prop_rand(seed, float(b) + 3.0);
    float3 spine = dir * (L * len * s) + float3(0.0, len * (rise * s - fall * s * s), 0.0);
    o.p = spine + side * ((uv.x - 0.5) * wid * 2.0);
    o.n = normalize(float3(0.0, 1.0, 0.0) - dir * 0.3);
    o.col = col * (0.85 + 0.3 * prop_rand(seed, float(b) + 7.0)) * (0.8 + 0.3 * s);
    o.flex = saturate(o.p.y / 1.5) * 1.2;
    /* The fern's fronds are cut into leaflets, the broad leaf to an oval. */
    if (kind == 0)
        o.tuv = float3(uv.x, s, 5.0);
    else if (kind == 1 && s >= 0.35)
        o.tuv = float3(uv.x, (s - 0.35) / 0.65, 4.0);
    return o;
}

PropOut prop_vs(uint id : SV_VertexID, uint inst : SV_InstanceID)
{
    PropOut o;
    float4 ia = vd[8 + inst * 2], ib = vd[8 + inst * 2 + 1];
    uint group = uint(vd[4].z);
    uint q = id / 6;
    float2 uv = prop_corner(id % 6);
    float seed = frac(ia.w * 0.159155) * 61.0 + 1.0;
    /* The kind, with its fade (0..1, as a dissolve) in the fraction. */
    uint kind = uint(floor(ib.y));
    float fade = saturate(frac(ib.y) / 0.9);
    PropVert v;
    if (group == 0) v = prop_palm(q, uv, seed, uint(vd[4].w));
    else if (group == 1) v = prop_bush(q, uv, seed);
    else if (group == 2) v = prop_boulder(q, uv, seed);
    else if (group == 3) v = prop_vine(q, uv, seed, min(kind - 3u, 5u));
    else v = prop_cover(q, uv, seed, min(kind - 9u, 2u));
    float3 wp, wn;
    if (group == 3) {
        /* Onto the face: z out along its facing, x along it, y up. */
        float3 out_d = normalize(float3(ib.z, 0.0, ib.w) + float3(1e-4, 0.0, 0.0));
        float3 along = float3(-out_d.z, 0.0, out_d.x);
        wp = along * v.p.x + float3(0.0, v.p.y, 0.0) + out_d * v.p.z;
        wn = along * v.n.x + float3(0.0, v.n.y, 0.0) + out_d * v.n.z;
        wp *= ib.x;
    } else {
        float cy = cos(ia.w), sy = sin(ia.w);
        wp = float3(v.p.x * cy - v.p.z * sy, v.p.y, v.p.x * sy + v.p.z * cy) * ib.x;
        wn = float3(v.n.x * cy - v.n.z * sy, v.n.y, v.n.x * sy + v.n.z * cy);
    }
    /* The wind: a steady lean with gusts, from one quarter, more where the
     * prop bends (flex), and a flutter of its own for leaves. */
    float t = vd[4].x, phase = dot(ia.xz, float2(0.013, 0.017)) + seed;
    /* A lean, a sway about it (a second or two each way) and gusts
     * rolling across the course, each prop a little out of step. */
    float gust = 0.45 + 0.35 * sin(t * 1.4 + phase) +
                 0.30 * sin(t * 3.1 + phase * 1.7) +
                 0.15 * sin(t * 5.3 + phase * 2.3);
    float amp = group == 0 ? 0.48 : group == 1 ? 0.26 : group == 3 ? 0.50 :
                group == 4 ? 0.36 : 0.0;
    float3 wind_d = normalize(float3(1.0, 0.0, 0.35));
    float3 side_d = float3(-wind_d.z, 0.0, wind_d.x);
    float fl = min(v.flex, 1.6);
    float bend = fl * fl * amp * gust * vd[4].y;
    float side = fl * fl * amp * 0.35 * sin(t * 1.9 + phase * 1.3) * vd[4].y;
    wp += (wind_d * bend + side_d * side) * ib.x;
    /* The leaves' own flutter: smooth along each one, so a leaf bends rather
     * than tears; only where it is free (flex past 1). */
    float free_ = saturate(v.flex - 1.0);
    wp.y += sin(t * 5.2 + phase * 3.0 + v.p.y * 0.35) * 0.22 * free_ * amp * vd[4].y * ib.x;
    wp += ia.xyz;
    /* Into the picture as the game projects: the camera's space, then
     * Glide's x, y and w. */
    float3 rel = wp - float3(vd[0].w, vd[1].w, vd[2].w);
    float3 cv = float3(dot(rel, vd[0].xyz), dot(rel, vd[1].xyz), dot(rel, vd[2].xyz));
    float3 P = float3(cv.x, -cv.y, cv.z) * vd[3].x;
    /* Kept homogeneous, undivided, so a corner behind the camera is cut
     * at the near plane rather than flung across the picture. */
    float wz = P.z;
    float2 pxw = vd[3].zw * wz + P.xy * vd[3].y;
    o.pos = float4(pxw.x * (2.0 / vs_surface.x) - wz,
                   wz - pxw.y * (2.0 / vs_surface.y), (wz - 8.0) * 0.5, wz);
    o.n = wn;
    o.col = v.col * (0.9 + 0.2 * prop_rand(seed, 77.0));
    o.w = wz;
    o.wpos = wp;
    o.tuv = v.tuv;
    o.fade = fade;
    return o;
}

/* The props' light: the sun (pd[20].xyz, the world's) and the sky, then the
 * game's own fog, and the depth as the game's w-buffer has it. */
MainPSOut prop_ps(PropOut i)
{
    MainPSOut o;
    /* Fading in or out: a dissolve, pixel by pixel, over a 4 by 4 pattern. */
    static const float k_bayer[16] = {
        0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0,
        3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0,
    };
    uint2 bp = uint2(i.pos.xy) & 3u;
    if (i.fade < (k_bayer[bp.y * 4 + bp.x] + 0.5) / 16.0)
        discard;
    float3 N = normalize(i.n);
    float3 V = normalize(float3(asfloat(pd[21].w), asfloat(pd[22].w), asfloat(pd[23].w)) - i.wpos);
    if (dot(N, V) < 0.0)
        N = -N;
    float3 L = asfloat(pd[20].xyz);
    float diff = saturate(dot(N, L));
    float sky = 0.5 + 0.5 * N.y;
    float3 alb = i.col;
    uint mat = uint(i.tuv.z + 0.5);
    if (mat == 1) {
        float ring = frac(i.tuv.y);
        float seam = smoothstep(0.0, 0.12, ring) * smoothstep(1.0, 0.82, ring);
        if (pd[20].w != 0) {
            /* The game's own palm bark (tex0), twice round the trunk and
             * square along it. */
            float3 bark = tex0.Sample(smp0, float2(i.tuv.x * 2.0, i.tuv.y * 0.72)).rgb;
            alb = bark * 1.1 * (0.85 + 0.15 * seam);
        } else {
            /* Bark of its own: each ring a band of old leaf bases, their
             * scars crossing in diamonds, a dark seam between rings, and
             * fibres running up it; greyer and paler toward the ground. */
            float u = i.tuv.x * 10.0;
            float dia = abs(frac(u + ring) - 0.5) + abs(frac(u - ring) - 0.5);
            float scar = smoothstep(0.42, 0.5, dia);
            float fib = w_noise(float2(i.tuv.x * 60.0, i.tuv.y * 2.0));
            float blot = w_noise(float2(i.tuv.x * 6.0, i.tuv.y * 0.7));
            float3 dark = float3(0.24, 0.17, 0.11), light = float3(0.55, 0.45, 0.33);
            float3 bark = lerp(dark, light, 0.35 + 0.45 * fib + 0.2 * blot);
            bark *= (0.55 + 0.45 * seam) * (1.0 - 0.28 * scar);
            float low = saturate(1.0 - i.tuv.y / 5.0);
            bark = lerp(bark, dot(bark, float3(0.33, 0.34, 0.33)) * float3(1.08, 1.04, 1.0), 0.35 * low);
            alb = bark * 1.25;
        }
    } else if (mat == 4) {
        /* A vine's leaf: a pointed oval cut from its quad, veined. */
        float x = (i.tuv.x - 0.5) * 2.0, y = i.tuv.y;
        float half_w = pow(saturate(sin(3.14159 * y)), 0.7) * (1.0 - 0.35 * y);
        if (abs(x) > half_w)
            discard;
        alb *= lerp(0.8, 1.0, smoothstep(0.0, 0.15, abs(x))) *
               (0.88 + 0.24 * w_noise(i.tuv.xy * float2(5.0, 9.0)));
    } else if (mat == 5) {
        /* A fern's frond: a rib with leaflets, pairs of notches cut in. */
        float x = abs(i.tuv.x - 0.5) * 2.0, y = i.tuv.y;
        float comb = frac(y * 11.0);
        float leaflet = 0.25 + 0.75 * smoothstep(0.0, 0.35, comb) * smoothstep(1.0, 0.75, comb);
        if (x > leaflet && x > 0.12)
            discard;
        alb *= lerp(0.8, 1.0, smoothstep(0.05, 0.2, x));
    } else if (mat == 2) {
        /* A leaf: its midrib darker, its edges and tip lighter. */
        float mid = abs(i.tuv.x - 0.5) * 2.0;
        alb *= lerp(0.78, 1.0, smoothstep(0.0, 0.18, mid)) * (0.92 + 0.16 * mid) *
               (0.9 + 0.2 * w_noise(i.tuv.xy * float2(6.0, 18.0)));
    }
    float3 c = alb * (0.30 + 0.22 * sky + 0.78 * diff);
    uint3 src = uint3(clamp(c * 255.0 + 0.5, 0.0, 255.0));
    float oow = 1.0 / max(i.w, 1.0e-3);
    if (pd[6].w != 0) {
        uint ff = fog_factor_i(oow * asfloat(pd[18].y));
        uint fog_color = pd[7].x;
        uint3 fc = uint3((fog_color >> 16) & 255, (fog_color >> 8) & 255, fog_color & 255);
        src = uint3(int3(src) + (int3(fc) - int3(src)) * int(ff) / 255);
    }
    o.color = float4(float3(src) / 255.0, 1.0);
    o.depth = float(min(wdepth_i(oow), 65535u)) / 65535.0;
    return o;
}

/* ---- The player's props (props\<name>\prop.txt) --------------------------
 * A model of the player's, as a vertex buffer (position stood on its base
 * at a height of 1, facing, and its texture's u and v), drawn instanced as
 * the built-in props are: vd as prop_vs's, vd[4].z its sway. */
struct UPropIn
{
    float3 p   : TEXCOORD0;
    float3 n   : TEXCOORD1;
    float2 uv  : TEXCOORD2;
    float3 col : TEXCOORD3;             /* the .obj's vertex colour, or 1   */
};

PropOut user_prop_vs(UPropIn v, uint inst : SV_InstanceID)
{
    PropOut o;
    float4 ia = vd[8 + inst * 2], ib = vd[8 + inst * 2 + 1];
    float seed = frac(ia.w * 0.159155) * 61.0 + 1.0;
    float fade = saturate(frac(ib.y) / 0.9);
    float3 wp, wn;
    float fl;
    if (vd[4].w > 0.5) {
        /* Hanging (hang = yes): from its top, onto the face it grows on,
         * z out along the face's facing, as the built-in vines. */
        float3 out_d = normalize(float3(ib.z, 0.0, ib.w) + float3(1e-4, 0.0, 0.0));
        float3 along = float3(-out_d.z, 0.0, out_d.x);
        wp = (along * v.p.x + float3(0.0, v.p.y, 0.0) + out_d * v.p.z) * ib.x;
        wn = along * v.n.x + float3(0.0, v.n.y, 0.0) + out_d * v.n.z;
        fl = saturate(-v.p.y);
    } else {
        float cy = cos(ia.w), sy = sin(ia.w);
        wp = float3(v.p.x * cy - v.p.z * sy, v.p.y, v.p.x * sy + v.p.z * cy) * ib.x;
        wn = float3(v.n.x * cy - v.n.z * sy, v.n.y, v.n.x * sy + v.n.z * cy);
        fl = saturate(v.p.y);
    }
    /* The wind, as the built-in props have it: more the further from where
     * it is fixed; sway 100% moves it as a palm moves. */
    float t = vd[4].x, phase = dot(ia.xz, float2(0.013, 0.017)) + seed;
    float gust = 0.45 + 0.35 * sin(t * 1.4 + phase) +
                 0.30 * sin(t * 3.1 + phase * 1.7) +
                 0.15 * sin(t * 5.3 + phase * 2.3);
    float3 wind_d = normalize(float3(1.0, 0.0, 0.35));
    float3 side_d = float3(-wind_d.z, 0.0, wind_d.x);
    float amp = 0.056 * vd[4].z;
    wp += (wind_d * (fl * fl * amp * gust) +
           side_d * (fl * fl * amp * 0.35 * sin(t * 1.9 + phase * 1.3))) * ib.x;
    wp += ia.xyz;
    float3 rel = wp - float3(vd[0].w, vd[1].w, vd[2].w);
    float3 cv = float3(dot(rel, vd[0].xyz), dot(rel, vd[1].xyz), dot(rel, vd[2].xyz));
    float3 P = float3(cv.x, -cv.y, cv.z) * vd[3].x;
    float wz = P.z;
    float2 pxw = vd[3].zw * wz + P.xy * vd[3].y;
    o.pos = float4(pxw.x * (2.0 / vs_surface.x) - wz,
                   wz - pxw.y * (2.0 / vs_surface.y), (wz - 8.0) * 0.5, wz);
    o.n = wn;
    o.col = v.col * (0.94 + 0.12 * prop_rand(seed, 77.0));
    o.w = wz;
    o.wpos = wp;
    o.tuv = float3(v.uv, 0.0);
    o.fade = fade;
    return o;
}

MainPSOut user_prop_ps(PropOut i)
{
    MainPSOut o;
    static const float k_bayer[16] = {
        0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0,
        3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0,
    };
    uint2 bp = uint2(i.pos.xy) & 3u;
    if (i.fade < (k_bayer[bp.y * 4 + bp.x] + 0.5) / 16.0)
        discard;
    float4 tc = tex0.Sample(smp0, i.tuv.xy);
    if (tc.a < 0.5)
        discard;
    float3 N = normalize(i.n);
    float3 V = normalize(float3(asfloat(pd[21].w), asfloat(pd[22].w), asfloat(pd[23].w)) - i.wpos);
    if (dot(N, V) < 0.0)
        N = -N;
    float3 L = asfloat(pd[20].xyz);
    float diff = saturate(dot(N, L));
    float sky = 0.5 + 0.5 * N.y;
    float3 c = tc.rgb * i.col * (0.30 + 0.22 * sky + 0.78 * diff);
    uint3 src = uint3(clamp(c * 255.0 + 0.5, 0.0, 255.0));
    float oow = 1.0 / max(i.w, 1.0e-3);
    if (pd[6].w != 0) {
        uint ff = fog_factor_i(oow * asfloat(pd[18].y));
        uint fog_color = pd[7].x;
        uint3 fc = uint3((fog_color >> 16) & 255, (fog_color >> 8) & 255, fog_color & 255);
        src = uint3(int3(src) + (int3(fc) - int3(src)) * int(ff) / 255);
    }
    o.color = float4(float3(src) / 255.0, 1.0);
    o.depth = float(min(wdepth_i(oow), 65535u)) / 65535.0;
    return o;
}

/* ---- [graphics] traced_shadows: the shadow pass -------------------------
 * tex0 the scene, tex1 the depth target; pd[0] (the scene's size, the
 * raster's origin in the depth target), pd[1] (the picture's centre and
 * focal length in target pixels, world units per w), pd[2..4] the camera's
 * rows and position, pd[5] the sun in the world. The frame's world is the
 * hierarchy gpu_rt.c builds: two float4 a node, three a triangle. */
StructuredBuffer<float4> rt_nodes : register(t2, space2);
StructuredBuffer<float4> rt_tris  : register(t3, space2);

float3 sh_world(int2 p)
{
    float d = tex1.Load(int3(int2(pd[0].zw) + p, 0)).r;
    float w = depth_w(d);
    float2 c = asfloat(pd[1].xy);
    float f = asfloat(pd[1].z);
    float3 v = float3((float(p.x) + 0.5 - c.x) * (w / f),
                      -(float(p.y) + 0.5 - c.y) * (w / f), w) * asfloat(pd[1].w);
    return v.x * asfloat(pd[2].xyz) + v.y * asfloat(pd[3].xyz) +
           v.z * asfloat(pd[4].xyz) +
           float3(asfloat(pd[2].w), asfloat(pd[3].w), asfloat(pd[4].w));
}

/* Any triangle between o and o + d * tmax. */
bool sh_blocked(float3 o, float3 d, float tmax)
{
    float3 inv = 1.0 / (abs(d) > 1.0e-6 ? d : float3(1.0e-6, 1.0e-6, 1.0e-6));
    uint stack[48];
    int sp = 0;
    /* Two trees: the frame's own (pd[6].w bit 0) and the static (bit 1),
     * whose indices start at its place in the buffers. */
    [loop] for (uint tree = 0; tree < 2; tree++) {
    if ((pd[6].w & (1u << tree)) == 0)
        continue;
    uint nb = tree == 0 ? 0u : 32768u, tb = tree == 0 ? 0u : 16384u;
    sp = 0;
    stack[sp++] = nb;
    [loop] while (sp > 0) {
        uint ni = stack[--sp];
        float4 a = rt_nodes[ni * 2], b = rt_nodes[ni * 2 + 1];
        float3 t0 = (a.xyz - o) * inv, t1 = (b.xyz - o) * inv;
        float3 tmn = min(t0, t1), tmx = max(t0, t1);
        float tn = max(max(tmn.x, tmn.y), max(tmn.z, 0.0));
        float tf = min(min(tmx.x, tmx.y), min(tmx.z, tmax));
        if (tn > tf)
            continue;
        uint first = asuint(a.w), cnt = asuint(b.w);
        if (cnt == 0) {
            if (sp < 46) {
                stack[sp++] = nb + first;
                stack[sp++] = nb + first + 1;
            }
            continue;
        }
        [loop] for (uint k = 0; k < cnt; k++) {
            uint ti = (tb + first + k) * 3;
            float3 v0 = rt_tris[ti].xyz, e1 = rt_tris[ti + 1].xyz, e2 = rt_tris[ti + 2].xyz;
            float3 pv = cross(d, e2);
            float det = dot(e1, pv);
            if (abs(det) < 1.0e-9)
                continue;
            float id = 1.0 / det;
            float3 tv = o - v0;
            float u = dot(tv, pv) * id;
            if (u < 0.0 || u > 1.0)
                continue;
            float3 qv = cross(tv, e1);
            float vv = dot(d, qv) * id;
            if (vv < 0.0 || u + vv > 1.0)
                continue;
            float t = dot(e2, qv) * id;
            if (t > 0.05 && t < tmax)
                return true;
        }
    }
    }
    return false;
}

/* ---- [graphics] traced_shadows: tracing, accumulating, denoising ---------
 * All at the raster's own size (pd[6].x target pixels to one of its
 * pixels), in half floats. shadow_ps traces each pixel's sun and sky; its
 * target: .r the part of its light that stays (mean over the frames it
 * has been seen), .g that squared (for its variance), .b how many frames
 * (to 32), .a log2 of its w, for finding it again. gi_ps traces the light
 * bounced: .rgb (a part of what the scene was lit with), .a log2 w.
 * Each is blended with its last frames' at the same place in the world
 * (pd[7..9] the last camera, pd[6].z whether there is a last), the new
 * counting 1/frames, at least 5%: a pixel just seen settles at once.
 * Then svgf_ps, three times at widening steps (1, 2, 4), smooths both
 * where depth agrees and, for the sun and sky, where the difference is
 * more than the pixel's own noise would make (its variance): the noisy
 * get smoothed, the settled and the edges keep. shadow_apply_ps lays the
 * result over the scene. pd[6].y the frame, for the random points. */
float sh_rand(uint2 p, uint frame, uint k)
{
    uint h = p.x * 1973u + p.y * 9277u + frame * 26699u + k * 3191u;
    h = (h ^ 61u) ^ (h >> 16);
    h *= 9u;
    h ^= h >> 4;
    h *= 0x27d4eb2du;
    h ^= h >> 15;
    return float(h & 0xffffu) / 65536.0;
}

/* The pixel this mask pixel stands for: its place in the target, its
 * world position and facing; false where nothing was drawn. */
bool sh_surface(uint2 mp, out int2 p, out float wg, out float3 W, out float3 N)
{
    int st = int(max(pd[6].x, 1u));
    int2 hi = int2(pd[0].xy) - 1;
    p = min(int2(mp) * st + st / 2, hi);
    W = 0.0; N = float3(0, 1, 0); wg = 1.0e9;
    float d = tex1.Load(int3(int2(pd[0].zw) + p, 0)).r;
    if (d >= 0.99998)
        return false;
    wg = depth_w(d);
    float3 cam = float3(asfloat(pd[2].w), asfloat(pd[3].w), asfloat(pd[4].w));
    W = sh_world(p);
    float3 ax = sh_world(min(p + int2(st, 0), hi)) - W;
    float3 bx = W - sh_world(max(p - int2(st, 0), int2(0, 0)));
    float3 ay = sh_world(min(p + int2(0, st), hi)) - W;
    float3 by = W - sh_world(max(p - int2(0, st), int2(0, 0)));
    float3 dx = dot(ax, ax) < dot(bx, bx) ? ax : bx;
    float3 dy = dot(ay, ay) < dot(by, by) ? ay : by;
    float3 n = cross(dx, dy);
    float nl = length(n);
    if (nl > 0.0) {
        N = n / nl;
        if (dot(N, W - cam) > 0.0)
            N = -N;
    }
    return true;
}

/* Where W was in the last frame's mask, if it was there: its pixel. */
bool sh_last(float3 W, out int2 mq, out float lw)
{
    mq = 0; lw = 0.0;
    if (pd[6].z == 0)
        return false;
    int st = int(max(pd[6].x, 1u));
    float3 r = W - float3(asfloat(pd[7].w), asfloat(pd[8].w), asfloat(pd[9].w));
    float3 v = float3(dot(r, asfloat(pd[7].xyz)), dot(r, asfloat(pd[8].xyz)),
                      dot(r, asfloat(pd[9].xyz)));
    float s = asfloat(pd[1].w), f = asfloat(pd[1].z);
    float pz = v.z / s;
    if (!(pz > 1.0))
        return false;
    float2 q = asfloat(pd[1].xy) + float2(v.x, -v.y) / s * (f / pz);
    mq = int2(floor(q / float(st)));
    int2 mh = int2(pd[0].xy) / st - 1;
    lw = log2(pz);
    return all(mq >= 0) && all(mq <= mh);
}

float3 sh_cosine(float3 N, uint2 mp, uint frame, uint k)
{
    float3 t = normalize(cross(N, abs(N.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
    float3 b = cross(N, t);
    float u1 = sh_rand(mp, frame, k), u2 = sh_rand(mp, frame, k + 1u);
    float rr = sqrt(u1), ph = u2 * 6.2831853;
    return normalize(t * (rr * cos(ph)) + b * (rr * sin(ph)) +
                     N * sqrt(max(0.0, 1.0 - u1)));
}

/* tex0 the last frame's, tex1 the depth target. */
float4 shadow_ps(CopyOut i) : SV_Target0
{
    uint2 mp = uint2(i.pos.xy);
    int2 p;
    float wg;
    float3 W, N;
    if (!sh_surface(mp, p, wg, W, N))
        return float4(1.0, 1.0, 1.0, 40.0);  /* nothing drawn: sky */
    float3 cam = float3(asfloat(pd[2].w), asfloat(pd[3].w), asfloat(pd[4].w));
    uint frame = pd[6].y;
    float3 L = asfloat(pd[5].xyz);
    float ndl = saturate(dot(N, L));
    float dist = length(W - cam);
    float bias = 0.5 + dist * 0.004;
    float3 O = W + N * bias;
    /* The sun: a point of its disc (about 1.5 degrees across). */
    float sunvis = 0.0;
    if (ndl > 0.02) {
        float3 t = normalize(cross(L, abs(L.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
        float3 b = cross(L, t);
        float r = sqrt(sh_rand(mp, frame, 1u)) * 0.013;
        float a = sh_rand(mp, frame, 2u) * 6.2831853;
        float3 Lj = normalize(L + t * (r * cos(a)) + b * (r * sin(a)));
        sunvis = sh_blocked(O + Lj * bias, Lj, 4000.0) ? 0.0 : 1.0;
    }
    /* The sky: about the facing, out to 150; below the horizon, the
     * undrawn ground, a quarter. */
    float3 sdir = sh_cosine(N, mp, frame, 3u);
    float skyvis = sdir.y < -0.05 ? 0.25 : (sh_blocked(O, sdir, 150.0) ? 0.0 : 1.0);
    float keep = (rt_sky(N) * skyvis + 0.70 * ndl * sunvis) /
                 max(rt_light(N, ndl), 1.0e-3);
    float lw = log2(max(wg, 1.0));
    int2 mq;
    float plw;
    if (sh_last(W, mq, plw)) {
        float4 h = tex0.Load(int3(mq, 0));
        if (abs(h.a - plw) < 0.04) {
            float n = min(h.b + 1.0, 32.0);
            float a = max(1.0 / n, 0.05);
            return float4(lerp(h.r, keep, a), lerp(h.g, keep * keep, a), n, lw);
        }
    }
    return float4(keep, keep * keep, 1.0, lw);
}

/* ---- [graphics] traced_shadows: the light bounced -----------------------
 * At the mask's size, each frame for half the pixels (the checkerboard):
 * one ray about the facing (cosine), to the nearest triangle within 300.
 * What it meets gives back the light it shows on the screen (tex2, the
 * scene, times what the mask, tex3, left of it), where it is on the
 * screen and not hidden; a little otherwise. That light, as a part of
 * what the scene was lit with, halved, is .rgb; .a the pixel's distance
 * (log2 w / 24) for the next frame. Blended with the last frames' (tex0)
 * where the world agrees. tex1 the depth target; pd as shadow_ps's. The
 * frame's world here in t4 and t5, after the four textures. */
StructuredBuffer<float4> gi_nodes : register(t4, space2);
StructuredBuffer<float4> gi_tris  : register(t5, space2);

float gi_closest(float3 o, float3 d, float tmax)
{
    float3 inv = 1.0 / (abs(d) > 1.0e-6 ? d : float3(1.0e-6, 1.0e-6, 1.0e-6));
    uint stack[48];
    int sp = 0;
    float best = tmax;
    /* Two trees: the frame's own (pd[6].w bit 0) and the static (bit 1),
     * whose indices start at its place in the buffers. */
    [loop] for (uint tree = 0; tree < 2; tree++) {
    if ((pd[6].w & (1u << tree)) == 0)
        continue;
    uint nb = tree == 0 ? 0u : 32768u, tb = tree == 0 ? 0u : 16384u;
    sp = 0;
    stack[sp++] = nb;
    [loop] while (sp > 0) {
        uint ni = stack[--sp];
        float4 a = gi_nodes[ni * 2], b = gi_nodes[ni * 2 + 1];
        float3 t0 = (a.xyz - o) * inv, t1 = (b.xyz - o) * inv;
        float3 tmn = min(t0, t1), tmx = max(t0, t1);
        float tn = max(max(tmn.x, tmn.y), max(tmn.z, 0.0));
        float tf = min(min(tmx.x, tmx.y), min(tmx.z, best));
        if (tn > tf)
            continue;
        uint first = asuint(a.w), cnt = asuint(b.w);
        if (cnt == 0) {
            if (sp < 46) {
                stack[sp++] = nb + first;
                stack[sp++] = nb + first + 1;
            }
            continue;
        }
        [loop] for (uint k = 0; k < cnt; k++) {
            uint ti = (tb + first + k) * 3;
            float3 v0 = gi_tris[ti].xyz, e1 = gi_tris[ti + 1].xyz, e2 = gi_tris[ti + 2].xyz;
            float3 pv = cross(d, e2);
            float det = dot(e1, pv);
            if (abs(det) < 1.0e-9)
                continue;
            float id = 1.0 / det;
            float3 tv = o - v0;
            float u = dot(tv, pv) * id;
            if (u < 0.0 || u > 1.0)
                continue;
            float3 qv = cross(tv, e1);
            float vv = dot(d, qv) * id;
            if (vv < 0.0 || u + vv > 1.0)
                continue;
            float t = dot(e2, qv) * id;
            if (t > 0.05 && t < best)
                best = t;
        }
    }
    }
    return best < tmax ? best : -1.0;
}

/* tex0 the last frame's bounced light, tex1 the depth target, tex2 the
 * scene, tex3 this frame's shadow_ps (what of the light stays where a ray
 * lands; and how many frames this pixel has, for the blend). */
float4 gi_ps(CopyOut i) : SV_Target0
{
    uint2 mp = uint2(i.pos.xy);
    int2 p;
    float wg;
    float3 W, N;
    if (!sh_surface(mp, p, wg, W, N))
        return float4(0.0, 0.0, 0.0, 40.0);
    int st = int(max(pd[6].x, 1u));
    int2 hi = int2(pd[0].xy) - 1;
    int2 org = int2(pd[0].zw);
    int2 mh = int2(pd[0].xy) / st - 1;
    float3 cam = float3(asfloat(pd[2].w), asfloat(pd[3].w), asfloat(pd[4].w));
    float s = asfloat(pd[1].w), f = asfloat(pd[1].z);
    float2 c = asfloat(pd[1].xy);
    uint frame = pd[6].y;
    float3 L = asfloat(pd[5].xyz);
    float ndl = saturate(dot(N, L));
    float dist = length(W - cam);
    float bias = 0.5 + dist * 0.004;
    float3 O = W + N * bias;
    float3 dir = sh_cosine(N, mp, frame, 9u);
    float3 rad = 0.0;
    float th = gi_closest(O, dir, 300.0);
    if (th > 0.0) {
        float3 H = O + dir * th;
        float3 r = H - cam;
        float3 v = float3(dot(r, asfloat(pd[2].xyz)), dot(r, asfloat(pd[3].xyz)),
                          dot(r, asfloat(pd[4].xyz)));
        float pz = v.z / s;
        rad = float3(0.10, 0.11, 0.09);     /* off the screen or hidden */
        if (pz > 1.0) {
            float2 q = c + float2(v.x, -v.y) / s * (f / pz);
            int2 qi = int2(floor(q));
            if (all(qi >= 0) && all(qi <= hi)) {
                float wq = depth_w(tex1.Load(int3(org + qi, 0)).r);
                if (abs(wq / pz - 1.0) < 0.06) {
                    int2 mq2 = clamp(qi / st, int2(0, 0), mh);
                    rad = tex2.Load(int3(qi, 0)).rgb * tex3.Load(int3(mq2, 0)).r;
                }
            }
        }
    }
    float3 gi = rad * 0.9 / max(rt_light(N, ndl), 0.05);
    float lw = log2(max(wg, 1.0));
    int2 mq;
    float plw;
    if (sh_last(W, mq, plw)) {
        float4 h = tex0.Load(int3(mq, 0));
        if (abs(h.a - plw) < 0.04) {
            float n = tex3.Load(int3(mp, 0)).b;
            gi = lerp(h.rgb, gi, max(1.0 / max(n, 1.0), 0.05));
        }
    }
    return float4(gi, lw);
}

/* One step of the smoothing (an a-trous wavelet: a 5 by 5 B3 kernel at
 * pd[0].z pixels apart). tex2 shadow_ps's (variance, frames, depth). The
 * first step (pd[0].w 1) takes the sun and sky from tex2 and the bounced
 * light from tex1; later ones .r and .gba of tex0, the step before.
 * pd[0].xy the size. */
float4 svgf_ps(CopyOut i) : SV_Target0
{
    static const float k_h[3] = { 0.375, 0.25, 0.0625 };
    int2 p = int2(i.pos.xy);
    int2 hi = int2(pd[0].xy) - 1;
    int step = int(max(pd[0].z, 1u));
    bool first = pd[0].w != 0;
    float4 m0 = tex2.Load(int3(p, 0));
    if (m0.a > 39.0)
        return first ? float4(m0.r, tex1.Load(int3(p, 0)).rgb)
                     : tex0.Load(int3(p, 0));
    float4 c0 = first ? float4(m0.r, tex1.Load(int3(p, 0)).rgb)
                      : tex0.Load(int3(p, 0));
    /* The pixel's own noise: what its frames vary by, more while it is
     * new. */
    float var = max(m0.g - m0.r * m0.r, 0.0);
    if (m0.b < 4.0)
        var = max(var, 0.2 / m0.b);
    float sig = 4.0 * sqrt(var) + 0.02;
    float gl0 = dot(c0.gba, float3(0.33, 0.34, 0.33));
    float ks = 0.0, kw = 0.0;
    float3 gs = 0.0;
    float gw = 0.0;
    [unroll] for (int y = -2; y <= 2; y++)
    [unroll] for (int x = -2; x <= 2; x++) {
        int2 q = clamp(p + int2(x, y) * step, int2(0, 0), hi);
        float4 m = tex2.Load(int3(q, 0));
        float4 cq = first ? float4(m.r, tex1.Load(int3(q, 0)).rgb)
                          : tex0.Load(int3(q, 0));
        float h = k_h[abs(x)] * k_h[abs(y)];
        /* The same surface: its depth agrees, the more loosely the wider
         * the step. */
        float wz = abs(m.a - m0.a) < 0.03 * float(step) ? 1.0 : 0.0;
        float wk = h * wz * exp(-abs(cq.r - c0.r) / sig);
        float wgi = h * wz * exp(-abs(dot(cq.gba, float3(0.33, 0.34, 0.33)) - gl0) /
                                 (0.25 + gl0));
        ks += cq.r * wk; kw += wk;
        gs += cq.gba * wgi; gw += wgi;
    }
    return float4(kw > 0.0 ? ks / kw : c0.r, gw > 0.0 ? gs / gw : c0.gba);
}

/* The smoothed light over the scene: tex0 the scene, tex1 the smoothed
 * (.r the sun and sky's part, .gba the bounced); pd[0].xy the scene's
 * size, pd[0].zw the mask's, pd[1].x target pixels to a mask pixel. */
float4 shadow_apply_ps(CopyOut i) : SV_Target0
{
    int2 p = int2(i.pos.xy);
    float4 m = tex0.Load(int3(p, 0));
    float st = float(max(pd[1].x, 1u));
    int2 mh = int2(pd[0].zw) - 1;
    float2 q = (float2(p) + 0.5) / st - 0.5;
    int2 q0 = int2(floor(q));
    float2 fq = q - float2(q0);
    float4 a = tex1.Load(int3(clamp(q0, int2(0, 0), mh), 0));
    float4 b = tex1.Load(int3(clamp(q0 + int2(1, 0), int2(0, 0), mh), 0));
    float4 c = tex1.Load(int3(clamp(q0 + int2(0, 1), int2(0, 0), mh), 0));
    float4 d = tex1.Load(int3(clamp(q0 + int2(1, 1), int2(0, 0), mh), 0));
    float4 l = lerp(lerp(a, b, fq.x), lerp(c, d, fq.x), fq.y);
    /* [graphics] rt_ambient (pd[1].y, asfloat): a floor of light where
     * neither the sun, the sky nor the bounce reaches, as in a cave; it
     * fades out as the traced light comes up. */
    float3 L = l.r + l.gba;
    L += asfloat(pd[1].y) * saturate(1.0 - L);
    return float4(m.rgb * L, m.a);
}
