# Your own shaders

The GPU renderer's shaders are built into `vcglide.dll`. You can replace any of them with your own
by putting a file with that shader's name in a `shaders` folder beside `VCThunder.exe`:

```
VCThunder.exe
vcglide.dll
shaders\
    post_final_ps.hlsl     <- your source, compiled when the game starts
    crt_ps.cso             <- or your compiled bytecode
    reference\
        gpu_shader.hlsl    <- the built-in shaders' source, to start from
```

- **`<name>.cso`**: compiled DXBC bytecode, shader model 5.1 (`fxc /T ps_5_1 /E <name>` or
  `D3DCompile`). It works everywhere the GPU renderer does, Wine and Proton included.
- **`<name>.hlsl`**: source. It is compiled as the game starts with Windows' own
  `d3dcompiler_47.dll`, at the entry point `<name>` and profile `vs_5_1` or `ps_5_1`, with full
  optimisation. `#include "something.hlsli"` reads files beside it. Under Wine or Proton,
  `d3dcompiler_47` has to be installed (winetricks `d3dcompiler_47`); otherwise use a `.cso`.

A `.cso` is used before an `.hlsl` of the same name. The renderer only looks for a file when the
game starts, so restart the game after changing one.

**Nothing breaks if a shader is wrong.** A file that does not compile, is not DXBC, or that the
graphics driver refuses is skipped, and the built-in shader is used. `vcglide.log` in the
VCThunder folder says which shaders were replaced and why any were not, including the compiler's
error messages.

## Starting from the built-in shaders

`shaders\reference\gpu_shader.hlsl` is the source of every built-in shader, in one file. The easy
way to change one is to copy that whole file to `shaders\<name>.hlsl` and edit the function called
`<name>`: only that entry point is compiled from it, and the rest stays as it was. `reference\`
itself is never loaded.

A replacement must take **exactly what the built-in shader takes**: the same textures and samplers
(`tex0`..., `smp0`...), storage buffers and constant blocks, at the same registers, and the same
inputs and outputs. The reference source declares all of them; keep those declarations as they
are and change what the function does with them. The numbers below are what the renderer binds.

| Shader | Stage | Textures | Storage buffers | Uniform blocks | What it does |
|---|---|---|---|---|---|
| `main_vs` / `main_ps` | vertex / pixel | 2 | | 2 / 1 | every 3D and 2D triangle the game draws, with the Glide combiners, fog and the enhancements |
| `prop_vs` / `prop_ps` | vertex / pixel | 1 | | 2 / 1 | the built-in props: their shapes, wind and lighting |
| `copy_vs` | vertex | | | 1 | the full-screen quad every pass below is drawn with |
| `aa_ps` | pixel | 1 | | 1 | anti-aliasing |
| `bloom_down_ps`, `bloom_blur_ps` | pixel | 1 | | 1 | bloom's bright pass and blur |
| `post_final_ps` | pixel | 3 | | 1 | bloom laid over the scene, and colour grading |
| `ao_ps`, `depth_fx_ps` | pixel | 1, 2 | | 1 | ambient occlusion |
| `sky_mask_ps`, `sun_find_ps`, `shafts_ps` | pixel | 2, 1, 3 | | 1 | sun shafts |
| `speed_blur_ps` | pixel | 1 | | 1 | the boost's speed blur |
| `shadow_ps`, `gi_ps` | pixel | 2, 4 | 2, 2 | 1 | Path Tracing's sun and sky, and its bounced light |
| `svgf_ps`, `shadow_apply_ps` | pixel | 3, 2 | | 1 | Path Tracing's denoiser, and its light laid over the scene |
| `crt_ps` | pixel | 1 | | 1 | the CRT effect |
| `gamma_ps` | pixel | 2 | | 1 | the game's gamma |
| `overlay_ps`, `clear_ps`, `depth_resolve_ps`, `bezel_ps` | pixel | 1, 0, 1, 1 | | 1, 1, 1, 0 | presentation and the bezel |
| `over_ps`, `upscale_bilinear_ps`, `upscale_catmull_ps`, `fsr_easu_ps`, `fsr_rcas_ps`, `compose_ps`, `clear_layer_ps`, `clear_layer_color_ps`, `layer_depth_ps` | pixel | 1 (3 for `compose_ps`, 0 for the clears) | | 1 | the 2D layer and upscaling |

The post effects (`post_final_ps`, `bloom_*`, `aa_ps`, `crt_ps`, `speed_blur_ps`) are the easiest
place to start. `main_ps` draws everything, so a mistake there shows everywhere.

Only share shaders you wrote or are allowed to share. Nothing taken from the games belongs in
this folder.
