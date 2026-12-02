# Your own props

Beside the built-in props (palms, bushes, ferns, boulders and vines), Hydro Thunder can grow props
you make yourself: any model, with its own texture, on the ground you choose, on the courses you
choose. They are placed, lit, fogged, faded in and moved by the wind like the built-in ones, and
cast shadows under Path Tracing.

They need the GPU renderer and a **Prop density** above 0%. Prop density scales them as it scales
the built-in props.

## A prop's folder

Each prop is a folder in `props\` beside `VCThunder.exe`, named as you like:

```
VCThunder.exe
props\
    pine\
        prop.txt     <- where and how it grows
        pine.obj     <- its model
        pine.png     <- its texture
    README.md
    _examples\       <- the built-in props as examples; a folder starting
                        with _ is skipped
```

Props are read when Hydro starts, so restart the game after changing one. `vcthunder.log` says
which props were read, how many triangles each has and which ground it grows on, and names any
mistake in a `prop.txt`. Up to 32 props are used.

**The model** is a Wavefront `.obj`: positions, texture coordinates and normals (`v`, `vt`, `vn`)
and faces (`f`, any number of corners). A position may carry a colour after it
(`v x y z r g b`, 0..1), as Blender and MeshLab write vertex colours; it tints the texture there. Materials (`mtllib`, `usemtl`) are ignored: the whole
model uses the one texture. The model's size and position don't matter. It is stood on its
lowest point, centred, and scaled to `height`. Its "up" is the model's +Y. With `hang = yes` it
hangs from its highest point instead, onto the face it grows on, its +Z out of the face, as the
built-in vines do. Faces without normals
are shaded flat. Keep models light, a few hundred to a few thousand triangles, because there can be
hundreds of each prop on screen.

**The texture** is a `.png`. Where its alpha is under half, the model is cut away, as leaves are.
Without a texture, the model is drawn in its `color`.

## prop.txt

`key = value`, one a line. `#` starts a comment, to the end of the line.

| Key | Default | What it does |
|---|---|---|
| `model` | (required) | the `.obj`, in the prop's folder |
| `texture` | none | the `.png`, in the prop's folder |
| `color` | `0.7, 0.7, 0.7` | its colour without a texture: red, green, blue, 0..1 (or 0..255) |
| `grows_on` | `grass` | `grass`, `sand` and/or `rock`, separated by commas: the ground it stands on, as VCThunder sorts the course's textures (F10 in a race shows them) |
| `tracks` | every course | only on these courses, separated by commas |
| `not_tracks` | none | never on these courses |
| `textures` | any | only on ground drawn with these textures, by name, separated by commas; `*` matches any run of letters and `?` one (`TJTGRAS*`) |
| `density` | `30` | the share of the grid's cells that get one, % (up to 95) |
| `spacing` | `30` | the grid's cell size, in world units: one prop at most per cell |
| `height` | `30` | its height in world units. For scale, a built-in palm stands about 120 |
| `variation` | `20` | how far each one's size strays from `height`, either way, % (0..90) |
| `sway` | `0` | how much it moves in the wind, % of a palm's (0 still, up to 300) |
| `slope_min`, `slope_max` | `0`, `35` | the ground's tilt it grows on, in degrees from level (90 is a wall) |
| `reach` | `4000` | how far away it is drawn, in world units (up to 7500) |
| `thin_from` | `1400` | past this distance they thin out, so far ones cost little; 0 never |
| `clear_of_water` | `no` | `yes` keeps it off the water's edge |
| `hang` | `no` | `yes` hangs it from its top on the face it grows on (give it `grows_on = rock` and `slope_min = 57`, `slope_max = 123` for walls) |
| `shadow` | `yes` | `no` casts no shadow under Path Tracing |

### Courses

`tracks` and `not_tracks` take a course's name as the game shows it, in any case and with or
without spaces (`Lost Island`, `lost_island`, `lostisland`), its four-letter code (`AMAZ`), or its
letter (`J`):

| Course | Code | Letter |
|---|---|---|
| Thunder Park | LOO1 | X |
| Lake Powell | PWEL | P |
| Arctic Circle | ARCT | A |
| Greek Isles | GREE | R |
| Ship Graveyard | GRAV | G |
| Venice Canals | VENI | V |
| Lost Island | AMAZ | J |
| New York Disaster | NEWY | Y |
| Nile Adventure | NILE | N |
| Far East | CHIN | C |
| Hydro Speedway | LOO2 | Z |
| Loop 3 | LOO3 | M |

VCThunder tells which course is being raced from the textures its ground is drawn with: the
second letter of a Hydro track texture's name is its course (`TJT...` is Lost Island). A second or
so into a race it knows, and writes it to `vcglide.log` ("props: the course is J"). Until then, and
in front-end screens, props with `tracks` wait. Props without `tracks` grow everywhere at once.

### The same texture on two courses

Some textures are used on more than one course. A prop can still be on one and not the other:
give it `tracks`, and it grows only there, whatever the texture. `textures` narrows it further, to
particular ground on that course. Two props can share ground: on Lost Island's grass, a prop with
`tracks = Lost Island` and another without `tracks` both grow.

## The built-in props, as examples

`props\_examples\` holds every built-in prop as a prop of this kind, to start from: the palm, the
bush, the boulder, the six vines (`vine_ivy`, `vine_curtain`, `vine_cluster`, `vine_flowering`,
`vine_roots`, `vine_moss`), the fern, the broad-leaved plant and the grass tuft. Each folder has
the model, as the shader builds it, with its vertex colours; a texture, drawn as the shader draws
it; and a `prop.txt` that grows it where and as the built-in one does. Copy a folder up into
`props\`, rename it, and change what you like: open the `.obj` in Blender, repaint the `.png`, or
give it `tracks`. With the built-in props on as well, a copied one grows beside its original.

Each texture is an atlas of four quarters: a frond's shading top left, a cut-out leaf or fern frond
top right, the palm's bark bottom left (sixteen rings), and white bottom right, for the parts
coloured only by their vertices.

`tools/export-props.py` writes them (`make pack` runs it); it is a transcription of the shader's
props, by hand.

Only share props you made or are allowed to share. Nothing taken from the games belongs in these
folders.
