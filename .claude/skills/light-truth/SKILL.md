---
name: light-truth
description: How to judge light and colour by numbers - against a reference that traces rays, a colour chart, and measured values of the real world, never by eye alone. Use it for global illumination, baked light, exposure, tone curve, white balance, sun, sky, lamps, fog or materials in the engine or in a game made with it, and when someone says in any language that a scene is too dark, too bright, washed out, too blue, flat or not realistic. For an artefact such as a leak or flicker, start with render-fault.
---

# Light truth

"Looks better" goes round in circles. Each question about light has a reference; find it first.

| Question | Reference |
|----------|-----------|
| Is the indirect light right in this scene? | `SE_GI_REFERENCE=1`: each pixel's light from rays of its own, gathered over frames |
| Is the method right at all? | `gi_lab`: two rooms, the same by path tracing beside it |
| Is the baked light right? | `light_bake_sample --check`, and path tracing of the same scene |
| Are exposure and colour right? | A colour chart in the scene, read with the picture meter |
| Is this lamp or sun as strong as a real one? | Published values: lux, candela, nits, EV (the `research-first` skill) |

## Compare with the reference

```powershell
$env:SE_EXPOSURE = "1"                                    # the same exposure for both, or it hides the difference
MyGame.exe --frames 1500 --shot ours.png | Out-Host
$env:SE_GI_REFERENCE = "1"
MyGame.exe --frames 1500 --shot truth.png | Out-Host
Remove-Item env:SE_GI_REFERENCE, env:SE_EXPOSURE
python tools/picture_diff.py truth.png ours.png --out off.png
```

`light` is how much more light there is in all; `off.png` shows where. The numbers are of the finished picture, after the tone curve:
good to rank two versions, not to state an error in per cent. For that, compare linear values (`se::StageDump`, `gi_lab`).
`SE_EXPOSURE` holds the exposure only in a scene with a sky.

Settle first. Voxels in a dark room can fill for 24 s (1500 frames of 1/60 s), and a value read after 6 s has led to a wrong
conclusion. Read twice, some seconds apart: settled means that they agree. Do the same for the reference.

## Four things to check each time

1. **Settled error**, dark rooms included: a closed room with one small window is the hardest case.
2. **Time to settle** after a lamp is switched or a door opens. Right but slow is a different fault from wrong.
3. **Motion**: ghosting and trails behind what moves, a moving lamp too.
4. **Cost** in ms (the `frame-cost` skill).

A change that wins one and loses another is the owner's choice: bring the four numbers for both.

Judge indirect light in the *GI alone* view (*Debug > Global illumination*, `debug_view gi`), on white: textures hide errors there. Use the
finished picture only for the final look.

## Exposure and colour

- Put a colour chart and grey, mirror and rough balls in the scene, the chart facing the light.
- Read the picture meter (`debug_meter` in the editor's console). *Light* is before grading and the tone curve: judge the lighting
  there. *Picture* is what is shown. From code, `se::PatchReader` gives each patch's mean at both points.
- Fix the light first, then the exposure, then the curve. Grading never repairs light that is wrong.
- Wait for the auto exposure to settle, about 6 s.
- Compare ratios with photographs of real places, such as sun to shade in stops, or the blue of a shade against its red. A photograph's own
  exposure is unknown, so its absolute brightness says nothing.

## Rules

- Correct causes. No filter, no fill light and no value tuned for one level to hide an error.
- One change at a time, each with a switch, and a picture before and after.
- A new method is first built alone in a small scene with a known answer, and goes into the renderer when it holds there.
- How the final picture looks is the owner's decision. Show both, side by side, with the numbers.
