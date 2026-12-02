#!/usr/bin/env python3
# SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
"""export-props.py -- the built-in props as user props: .obj, .png, prop.txt.

    python3 tools/export-props.py OUT_DIR

Writes one folder per built-in prop (palm, bush, boulder, six vines, fern,
broad leaf, grass tuft) under OUT_DIR, each a prop of the kind props\\ takes
(docs/props.md), set to grow where and as the built-in one does. They are
examples to start from: the shapes are the shader's own (prop_palm,
prop_bush... in renderer/win32/gpu_shader.hlsl), evaluated here vertex by
vertex, and the textures are drawn here as prop_ps draws them. Nothing is
read from the games.

Keep this in step with the shader: it is a transcription, by hand.
"""
import math
import os
import struct
import sys
import zlib

TAU = 6.2831853

# ---- HLSL's arithmetic ---------------------------------------------------


def frac(x):
    return x - math.floor(x)


def saturate(x):
    return 0.0 if x < 0.0 else 1.0 if x > 1.0 else x


def smoothstep(a, b, x):
    t = saturate((x - a) / (b - a))
    return t * t * (3.0 - 2.0 * t)


def lerp(a, b, t):
    if isinstance(a, tuple):
        return tuple(x + (y - x) * t for x, y in zip(a, b))
    return a + (b - a) * t


def add(a, b):
    return tuple(x + y for x, y in zip(a, b))


def sub(a, b):
    return tuple(x - y for x, y in zip(a, b))


def mul(a, k):
    if isinstance(k, tuple):
        return tuple(x * y for x, y in zip(a, k))
    return tuple(x * k for x in a)


def normalize(a):
    l = math.sqrt(sum(x * x for x in a))
    return tuple(x / l for x in a) if l > 0 else a


def w_hash(px, py):
    px = frac(px * 123.34)
    py = frac(py * 456.21)
    d = px * (px + 45.32) + py * (py + 45.32)
    px += d
    py += d
    return frac(px * py)


def w_noise(x, y):
    ix, iy = math.floor(x), math.floor(y)
    fx, fy = x - ix, y - iy
    fx = fx * fx * (3.0 - 2.0 * fx)
    fy = fy * fy * (3.0 - 2.0 * fy)
    a = w_hash(ix, iy)
    b = w_hash(ix + 1.0, iy)
    c = w_hash(ix, iy + 1.0)
    d = w_hash(ix + 1.0, iy + 1.0)
    return lerp(lerp(a, b, fx), lerp(c, d, fx), fy)


def prop_rand(seed, k):
    return w_hash(seed * 17.13 + k, k * 3.7 + 1.1)


CORNERS = [(0, 0), (1, 0), (1, 1), (0, 0), (1, 1), (0, 1)]

# ---- the shapes: gpu_shader.hlsl's prop_palm, prop_bush... -----------------
# Each returns (p, n, col, tuv), tuv = (u, v, material) as prop_ps takes it,
# or None for a quad the shape leaves empty.


def prop_palm(q, uv, seed):
    H, lean = 22.0, 0.18 + 0.25 * prop_rand(seed, 1.0)
    sides, rings = 8, 16
    ntrunk = sides * rings
    if q < ntrunk:
        a = (q % sides + uv[0]) / sides * TAU
        t = (q // sides + uv[1]) / rings
        swell = 1.0 + 0.08 * pow(1.0 - abs(frac(t * 16.0) * 2.0 - 1.0), 3.0)
        r = 0.62 * (1.0 - 0.38 * t) * (1.0 + 0.25 * saturate(0.15 - t) / 0.15) * swell
        c = (lean * H * t * t, H * t, 0.0)
        return (add(c, (math.cos(a) * r, 0.0, math.sin(a) * r)),
                (math.cos(a), 0.15, math.sin(a)), (1.0, 1.0, 1.0),
                (a / TAU, t * 16.0, 1))
    q -= ntrunk
    top = (lean * H, H, 0.0)
    if q < 48:
        k, qq = q // 12, q % 12
        th = (qq // 4 + uv[1]) / 3.0 * 3.14159
        ph = (qq % 4 + uv[0]) / 4.0 * TAU
        ang = k * 1.5708 + seed
        cen = add(top, (math.cos(ang) * 0.75, -0.75, math.sin(ang) * 0.75))
        sn = (math.sin(th) * math.cos(ph), math.cos(th), math.sin(th) * math.sin(ph))
        col = lerp((0.30, 0.34, 0.12), (0.38, 0.26, 0.12), prop_rand(seed, k + 40.0))
        return add(cen, mul(sn, 0.5)), sn, col, (0, 0, 0)
    q -= 48
    nf, per, fsegs = 9, 12, 6
    k, rem = q // per, q % per
    phi = (k + 0.35 * prop_rand(seed, k + 2.0)) / nf * TAU
    L = 8.5 + 2.0 * prop_rand(seed, k + 5.0)
    droop = 0.85 + 0.3 * prop_rand(seed, k + 11.0)
    d = (math.cos(phi), 0.0, math.sin(phi))
    side_d = (-math.sin(phi), 0.0, math.cos(phi))
    leafc = lerp((0.15, 0.40, 0.10), (0.22, 0.46, 0.12), prop_rand(seed, k + 9.0))
    side, seg = rem // fsegs, rem % fsegs
    s = (seg + uv[1]) / fsegs
    wid = 1.4 * pow(math.sin(3.14159 * saturate(s * 0.9 + 0.05)), 0.7) * (1.0 - 0.35 * s)
    across = uv[0] * (-1.0 if side == 0 else 1.0)
    rib = add(add(top, mul(d, L * s)), (0.0, L * (0.38 * s - 0.95 * droop * s * s), 0.0))
    p = sub(add(rib, mul(side_d, wid * across)), (0.0, wid * abs(across) * 0.45, 0.0))
    n = normalize(sub(add((0.0, 1.0, 0.0), mul(side_d, across * 0.6)), mul(d, 0.3)))
    col = lerp(leafc, (0.42, 0.50, 0.16), s * s)
    return p, n, col, (abs(across), s, 2)


def prop_bush(q, uv, seed):
    b, qq = q // 40, q % 40
    th = (qq // 8 + uv[1]) / 5.0 * 3.14159
    ph = (qq % 8 + uv[0]) / 8.0 * TAU
    cen = (0.0, 1.5, 0.0) if b == 0 else (1.5, 1.1, 0.6) if b == 1 else (-1.3, 1.0, -0.8)
    rad = (2.0 if b == 0 else 1.5) * (0.85 + 0.3 * prop_rand(seed, b))
    sn = (math.sin(th) * math.cos(ph), math.cos(th), math.sin(th) * math.sin(ph))
    lump = (1.0 + 0.16 * math.sin(ph * 3.0 + th * 4.0 + seed * 9.0) +
            0.1 * math.sin(ph * 7.0 - th * 5.0 + seed * 3.0))
    p = add(cen, mul(mul(sn, rad * lump), (1.0, 0.8, 1.0)))
    col = mul(lerp((0.10, 0.27, 0.08), (0.22, 0.40, 0.12), prop_rand(seed, b + 4.0)),
              0.8 + 0.25 * saturate(sn[1] + 0.5))
    return p, sn, col, (0, 0, 0)


def prop_boulder(q, uv, seed):
    th = (q // 8 + uv[1]) / 6.0 * 3.14159
    ph = (q % 8 + uv[0]) / 8.0 * TAU
    sn = (math.sin(th) * math.cos(ph), math.cos(th), math.sin(th) * math.sin(ph))
    lump = (1.0 + 0.22 * math.sin(ph * 2.0 + seed * 11.0) * math.sin(th * 3.0 + seed * 5.0) +
            0.1 * math.sin(ph * 5.0 + th * 2.0 + seed * 7.0))
    p = add(mul(mul(sn, 2.6 * lump), (1.2, 0.72, 1.0)), (0.0, 0.9, 0.0))
    n = normalize(mul(sn, (0.8, 1.4, 1.0)))
    g = 0.85 + 0.3 * prop_rand(seed, 2.0)
    col = mul(lerp((0.42, 0.40, 0.37), (0.50, 0.44, 0.35), prop_rand(seed, 3.0)), g)
    return p, n, col, (0, 0, 0)


K_V = [(3, 10.0, 0.14, 0.55), (6, 14.0, 0.26, 0.75), (4, 6.0, 0.16, 1.05),
       (4, 9.0, 0.13, 0.65), (5, 12.0, 0.18, 0.0), (6, 4.5, 0.10, 0.30)]
K_C = [(0.16, 0.36, 0.10), (0.10, 0.27, 0.08), (0.24, 0.48, 0.12),
       (0.15, 0.38, 0.10), (0.33, 0.24, 0.15), (0.42, 0.46, 0.16)]


def prop_vine(q, uv, seed, kind):
    v = K_V[kind]
    j, qq = q // 20, q % 20
    part, seg = qq // 10, qq % 10
    if j >= v[0] or (part == 1 and v[3] <= 0.0):
        return None
    ln = v[1] * (0.6 + 0.5 * prop_rand(seed, j))
    x0 = (j - (v[0] - 1.0) * 0.5) * 0.85 + 0.3 * (prop_rand(seed, j + 7.0) - 0.5)
    s = (seg + uv[1]) / 10.0 if part == 0 else (seg + 0.5) / 10.0
    turns = 1.2 + 1.6 * prop_rand(seed, j + 13.0)
    tw = s * turns * TAU + j * 1.7
    hr = 0.28 + 0.12 * prop_rand(seed, j + 17.0)
    c = (x0 + hr * math.cos(tw) + 0.2 * math.sin(s * 5.0 + j * 2.0), -ln * s,
         0.4 + hr * math.sin(tw) + 0.15 * math.sin(s * 3.0 + j))
    col = mul(K_C[kind], 0.85 + 0.3 * prop_rand(seed, j + 3.0))
    if part == 0:
        across = (math.cos(tw * 1.5), 0.0, math.sin(tw * 1.5))
        p = add(c, mul(across, (uv[0] - 0.5) * v[2] * (1.0 - 0.6 * s)))
        return p, (0.0, 0.0, 1.0), col if kind == 4 else mul(col, 0.8), (0, 0, 0)
    sz = v[3] * 0.75 * (0.6 + 0.6 * prop_rand(seed, q))
    tilt = (prop_rand(seed, q + 1.0) - 0.5) * 1.6
    dx, dy = (uv[0] - 0.5) * sz, (uv[1] - 0.5) * sz
    p = add(c, (dx * math.cos(tilt) - dy * math.sin(tilt),
                dx * math.sin(tilt) + dy * math.cos(tilt), 0.12))
    if kind == 3 and seg % 3 == 1:
        col = (0.85, 0.16, 0.12) if prop_rand(seed, j) > 0.5 else (0.95, 0.78, 0.18)
    return p, normalize((0.0, 0.3, 1.0)), col, (uv[0], uv[1], 4)


def prop_cover(q, uv, seed, kind):
    nb = 7 if kind == 0 else 5 if kind == 1 else 8
    b, seg = q // 6, q % 6
    if b >= nb:
        return None
    phi = (b + 0.4 * prop_rand(seed, b)) / nb * TAU
    d = (math.cos(phi), 0.0, math.sin(phi))
    side = (-math.sin(phi), 0.0, math.cos(phi))
    s = (seg + uv[1]) / 6.0
    if kind == 0:
        L, rise, fall, wid = 2.6, 1.1, 1.4, 0.55 * (1.0 - 0.75 * s)
        col = (0.16, 0.38, 0.10)
    elif kind == 1:
        L, rise, fall = 2.2, 1.6, 1.1
        wid = 0.06 if s < 0.35 else 0.75 * math.sin(3.14159 * saturate((s - 0.35) / 0.65))
        col = (0.20, 0.30, 0.10) if s < 0.35 else (0.12, 0.34, 0.09)
    else:
        L, rise, fall, wid = 0.6, 2.2, 0.5, 0.12 * (1.0 - s)
        col = (0.24, 0.42, 0.13)
    ln = 0.75 + 0.5 * prop_rand(seed, b + 3.0)
    spine = add(mul(d, L * ln * s), (0.0, ln * (rise * s - fall * s * s), 0.0))
    p = add(spine, mul(side, (uv[0] - 0.5) * wid * 2.0))
    n = normalize(sub((0.0, 1.0, 0.0), mul(d, 0.3)))
    col = mul(mul(col, 0.85 + 0.3 * prop_rand(seed, b + 7.0)), 0.8 + 0.3 * s)
    if kind == 0:
        tuv = (uv[0], s, 5)
    elif kind == 1 and s >= 0.35:
        tuv = (uv[0], (s - 0.35) / 0.65, 4)
    else:
        tuv = (0, 0, 0)
    return p, n, col, tuv

# ---- the texture: an atlas of what prop_ps draws ---------------------------
# 512 x 512: top left a frond's shading (material 2), top right a cut-out
# leaf (4, a vine's or a broad leaf's) or a fern's frond (5), bottom left
# the palm's bark (1, sixteen rings), bottom right plain white (0).

SIZE = 512
REGION = {2: (0.0, 0.0), 4: (0.5, 0.0), 5: (0.5, 0.0), 1: (0.0, 0.5), 0: (0.5, 0.5)}
INSET = 3.0 / SIZE


def atlas_uv(tuv):
    u, v, mat = tuv
    ox, oy = REGION[mat]
    if mat == 0:
        return ox + 0.25, oy + 0.25
    if mat == 1:
        u, v = frac(u) if u < 1.0 else 1.0, v / 16.0
    u = INSET + saturate(u) * (0.5 - 2 * INSET)
    v = INSET + saturate(v) * (0.5 - 2 * INSET)
    return ox + u, oy + v


def bark(u, v):
    ring = frac(v)
    seam = smoothstep(0.0, 0.12, ring) * smoothstep(1.0, 0.82, ring)
    uu = u * 10.0
    dia = abs(frac(uu + ring) - 0.5) + abs(frac(uu - ring) - 0.5)
    scar = smoothstep(0.42, 0.5, dia)
    fib = w_noise(u * 60.0, v * 2.0)
    blot = w_noise(u * 6.0, v * 0.7)
    c = lerp((0.24, 0.17, 0.11), (0.55, 0.45, 0.33), 0.35 + 0.45 * fib + 0.2 * blot)
    c = mul(c, (0.55 + 0.45 * seam) * (1.0 - 0.28 * scar))
    low = saturate(1.0 - v / 5.0)
    g = (c[0] * 0.33 + c[1] * 0.34 + c[2] * 0.33)
    c = lerp(c, (g * 1.08, g * 1.04, g), 0.35 * low)
    return mul(c, 1.25) + (1.0,)


def texel(mat, u, v, cut):
    """One texel of material mat at its own u, v (0..1, bark 0..16)."""
    if mat == 1:
        return bark(u, v)
    if mat == 2:
        mid = abs(u - 0.5) * 2.0
        k = (lerp(0.78, 1.0, smoothstep(0.0, 0.18, mid)) * (0.92 + 0.16 * mid) *
             (0.9 + 0.2 * w_noise(u * 6.0, v * 18.0)))
        return (k, k, k, 1.0)
    if cut == 5:
        x, y = abs(u - 0.5) * 2.0, v
        comb = frac(y * 11.0)
        leaflet = 0.25 + 0.75 * smoothstep(0.0, 0.35, comb) * smoothstep(1.0, 0.75, comb)
        a = 0.0 if (x > leaflet and x > 0.12) else 1.0
        k = lerp(0.8, 1.0, smoothstep(0.05, 0.2, x))
        return (k, k, k, a)
    x, y = (u - 0.5) * 2.0, v
    half = pow(saturate(math.sin(3.14159 * y)), 0.7) * (1.0 - 0.35 * y)
    a = 0.0 if abs(x) > half else 1.0
    k = (lerp(0.8, 1.0, smoothstep(0.0, 0.15, abs(x))) *
         (0.88 + 0.24 * w_noise(u * 5.0, v * 9.0)))
    return (k, k, k, a)


def draw_atlas(cut):
    px = bytearray(SIZE * SIZE * 4)
    half = SIZE // 2
    for y in range(SIZE):
        for x in range(SIZE):
            if y < half:
                mat = 2 if x < half else cut
            else:
                mat = 1 if x < half else 0
            if mat == 0:
                c = (1.0, 1.0, 1.0, 1.0)
            else:
                lx = ((x % half) + 0.5) / half
                ly = ((y % half) + 0.5) / half
                u = (lx - INSET * 2) / (1.0 - 4 * INSET)
                v = (ly - INSET * 2) / (1.0 - 4 * INSET)
                c = texel(mat, u, v * 16.0 if mat == 1 else v, cut)
            i = (y * SIZE + x) * 4
            for k in range(4):
                px[i + k] = max(0, min(255, int(c[k] * 255.0 + 0.5)))
    return px


def write_png(path, w, h, rgba):
    raw = b"".join(b"\x00" + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))

# ---- the props: shape, size and where the built-in ones grow ---------------
# size: gpu_props.c's k_kind size (the shader's units to the world's);
# the rest as k_kind places them.


PROPS = [
    # name, function, quads, size, prop.txt lines, cut-out material
    ("palm", lambda q, uv, s: prop_palm(q, uv, s), 284, 5.52, 2,
     dict(grows_on="grass", slope_max=31, spacing=54, density=70, variation=13,
          sway=100, clear_of_water="yes", reach=7500, thin_from=0)),
    ("bush", lambda q, uv, s: prop_bush(q, uv, s), 120, 2.05, 4,
     dict(grows_on="grass", slope_max=41, spacing=11, density=60, variation=50,
          sway=54, reach=7500, thin_from=1400)),
    ("boulder", lambda q, uv, s: prop_boulder(q, uv, s), 48, 2.325, 4,
     dict(grows_on="sand", slope_max=45, spacing=16, density=22, variation=50,
          sway=0, reach=7500, thin_from=1400)),
] + [
    ("vine_" + nm, (lambda kk: lambda q, uv, s: prop_vine(q, uv, s, kk))(k), 120,
     7.6875, 4,
     dict(grows_on="rock", slope_min=57, slope_max=123, spacing=22, density=45,
          variation=50, sway=104, hang="yes", reach=7500, thin_from=0))
    for k, nm in enumerate(["ivy", "curtain", "cluster", "flowering", "roots", "moss"])
] + [
    ("fern", lambda q, uv, s: prop_cover(q, uv, s, 0), 48, 12.6, 5,
     dict(grows_on="grass", slope_max=45, spacing=6, density=30, variation=50,
          sway=75, reach=2000, thin_from=500)),
    ("broadleaf", lambda q, uv, s: prop_cover(q, uv, s, 1), 48, 12.6, 4,
     dict(grows_on="grass", slope_max=45, spacing=6, density=30, variation=50,
          sway=75, reach=2000, thin_from=500)),
    ("grass_tuft", lambda q, uv, s: prop_cover(q, uv, s, 2), 48, 12.6, 4,
     dict(grows_on="grass", slope_max=45, spacing=6, density=30, variation=50,
          sway=75, reach=2000, thin_from=500)),
]

SEED = 23.0


def export(out_dir):
    atlases = {}
    for name, fn, quads, size, cut, rules in PROPS:
        d = os.path.join(out_dir, name)
        os.makedirs(d, exist_ok=True)
        verts, faces = [], []
        for q in range(quads):
            corners = []
            for c in CORNERS:
                r = fn(q, c, SEED)
                if r is None:
                    break
                corners.append(r)
            if len(corners) < 6:
                continue
            idx = []
            for p, n, col, tuv in corners:
                verts.append((p, normalize(n), col, atlas_uv(tuv)))
                idx.append(len(verts))
            faces.append(idx[0:3])
            faces.append(idx[3:6])
        ys = [v[0][1] for v in verts]
        height = (max(ys) - min(ys)) * size
        with open(os.path.join(d, name + ".obj"), "w", newline="\n") as f:
            f.write("# VCThunder's built-in %s, as the shader builds it (seed %g),\n"
                    "# exported by tools/export-props.py. Vertex colours (v x y z r g b)\n"
                    "# tint its texture. Free to copy and change.\n" % (name, SEED))
            for p, n, col, uv in verts:
                f.write("v %.4f %.4f %.4f %.3f %.3f %.3f\n" % (p + col))
            for p, n, col, uv in verts:
                f.write("vt %.5f %.5f\n" % (uv[0], 1.0 - uv[1]))
            for p, n, col, uv in verts:
                f.write("vn %.4f %.4f %.4f\n" % n)
            for a, b, c in faces:
                f.write("f %d/%d/%d %d/%d/%d %d/%d/%d\n" % (a, a, a, b, b, b, c, c, c))
        if cut not in atlases:
            atlases[cut] = draw_atlas(cut)
        write_png(os.path.join(d, name + ".png"), SIZE, SIZE, atlases[cut])
        with open(os.path.join(d, "prop.txt"), "w", newline="\n") as f:
            f.write("# VCThunder's built-in %s, as a prop of your own: it grows where\n"
                    "# and as the built-in one does. Copy this folder out of _examples\n"
                    "# into props\\ to use it; see props\\README.md.\n" % name)
            f.write("model     = %s.obj\n" % name)
            f.write("texture   = %s.png\n" % name)
            f.write("height    = %.0f\n" % height)
            for k, v in rules.items():
                f.write("%-9s = %s\n" % (k, v))
        print("export-props: %s, %d triangles, height %.0f" % (name, len(faces), height))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: export-props.py OUT_DIR")
    export(sys.argv[1])
