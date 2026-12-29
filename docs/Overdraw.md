# Overdraw

How often each pixel is drawn, pass by pass: numbers, and the picture coloured by them. In any program made with the engine.

```
SE_OVERDRAW=1  <game>
```

| Variable | Values |
|----------|--------|
| `SE_OVERDRAW` | `1`: the picture shows every pass with depth that is as large as the window. A label from the table (`gbuffer`, `scene #2`): that pass alone |
| `SE_OVERDRAW_SHOW` | what is coloured: `shaded` (default), `layers`, `written`, `lanes` |
| `SE_OVERDRAW_FILE` | `<file>`: the last frame's numbers as JSON, when the program ends |

The console has `overdraw [off | on | list | <pass>]` and `overdraw.show <what>`. The table is printed when the program ends. With
`SE_FRAME_LOG` the counts of every frame go into the log too, by pass.

In the editor: *Debug > Overdraw* colours the viewport, with a bar for the colours and the mean; its menu picks one pass.

From code, while the program runs (`engine/renderer/OverdrawView.h`): `OverdrawView::Get().Set(true, "gbuffer")`, `SetShown`, and `Panel()`,
which draws the switches and the table into the ImGui window that is open. `se::vkgl::OverdrawPasses()` gives the numbers alone.

## The numbers

Each is a mean of the pixels the pass covers:

| Column | What it counts |
|--------|----------------|
| `layers` | every fragment, hidden ones too: what is there without a depth test |
| `shaded` | those that pass the depth test when their turn comes: the least the GPU has to run in this order of drawing |
| `written` | those also not cut out by the shader |
| `lanes` | `shaded` in whole blocks of 2x2, which is how the GPU runs them: a triangle of one pixel costs 4. `lanes` / `shaded` is the price of small triangles |
| `GPU's` | what the GPU says it ran, without the rest of the blocks. Above `shaded`: the depth test came too late, as with shaders that cut out |
| `wrong` | pixels whose depth, as counted, is not the depth the GPU came to. They have to be 0, or few, for the pass to be believed |
| `skipped` | draws left out |

## How it counts

Each draw is recorded twice. The first time its fragment shader is wrapped in one that counts: no depth test, no output, one fragment of a
pixel at a time in the order of the triangles (fragment shader interlock), each tested against a copy of the depth. The second is the real
one. `overdraw_check` holds the counts against scenes whose answer is worked out on the CPU, and exits with 1 when one is off.

## What it does not count

- Anything on OpenGL, or on a GPU without `VK_EXT_fragment_shader_interlock`.
- What compute shaders draw, and the vertex work.
- Draws into several layers at once, and those inside an occlusion query: `skipped`.
- Cut-outs of a shader that also stores to an image or a counter: they count as written.
- Time. A counted frame is many times slower, so frame times with it on mean nothing. `SE_FRAME_DETAIL`'s counts are off with it.
