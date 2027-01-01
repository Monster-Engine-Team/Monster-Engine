"""Render light_bake_sample --rooms, --cabins, --costs or --probes exports and compare linear RGB.

blender -b --factory-startup --python-exit-code 1 -P tools/bake_cycles.py -- build/rooms
"""
import argparse
import json
import math
from pathlib import Path
import sys
import time

import bpy
import numpy as np
import OpenImageIO as oiio


def setup(path, samples, device):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    header, *objects = path.read_text().splitlines()
    width, height, angle, straight, *values = map(float, header.split())
    render = scene.render
    render.engine = "CYCLES"
    cycles = scene.cycles
    if device != "CPU":
        options = bpy.context.preferences.addons["cycles"].preferences
        options.compute_device_type = device
        options.refresh_devices()
        for card in options.devices:
            card.use = card.type == device
        if not any(card.use for card in options.devices):
            raise RuntimeError(f"No {device} device. Use --device CPU.")
        cycles.device = "GPU"
    cycles.samples = samples
    cycles.max_bounces = cycles.diffuse_bounces = 32
    cycles.transparent_max_bounces = 128
    cycles.use_adaptive_sampling = cycles.use_denoising = False
    cycles.sample_clamp_direct = cycles.sample_clamp_indirect = 0
    cycles.light_sampling_threshold = 0
    cycles.pixel_filter_type = "GAUSSIAN"
    cycles.filter_width = 0.01
    render.resolution_x, render.resolution_y, render.resolution_percentage = int(width), int(height), 100
    render.image_settings.media_type = "MULTI_LAYER_IMAGE"
    render.image_settings.file_format = "OPEN_EXR_MULTILAYER"
    render.image_settings.color_depth = "32"
    scene.view_layers[0].use_pass_diffuse_indirect = True

    def attach(data):
        obj = bpy.data.objects.new(data.name, data)
        scene.collection.objects.link(obj)
        return obj

    # Both cameras look down -Z with +Y up. Only camera rays see white, so bounces keep their colour.
    camera = bpy.data.cameras.new("Camera")
    camera.sensor_fit = "VERTICAL"
    camera.angle_y = math.radians(angle)
    scene.camera = attach(camera)
    scene.camera.location = values[:3]
    scene.world = bpy.data.worlds.new("World")
    scene.world.node_tree.nodes["Background"].inputs["Color"].default_value = (*values[3:], 1)
    for line in objects:
        kind, *fields = line.split()
        data = list(map(float, fields))
        if kind == "lamp":
            lamp = bpy.data.lights.new(kind, "POINT")
            radius, rgb = data[0], data[4:]
            lamp.shadow_soft_size = radius
            lamp.use_soft_falloff = False
            lamp.energy = 4 * math.pi**2 * radius**2 * max(rgb)
            lamp.color = [c / max(rgb) for c in rgb]
            attach(lamp).location = data[1:4]
            continue
        smooth, count = map(int, data[:2])
        through = data[2]
        data = data[3:]
        end = 6 + 3 * count
        positions = np.array(data[6:end], np.float32).reshape(-1, 3)
        if smooth:
            normals = np.array(data[end:end + 3 * count], np.float32)
            end += 3 * count
        indices = np.array(data[end:], np.int32).reshape(-1, 3)
        mesh = bpy.data.meshes.new(kind)
        mesh.from_pydata(positions.tolist(), [], indices.tolist())
        if smooth:
            mesh.shade_smooth()
            mesh.attributes.new("custom_normal", "FLOAT_VECTOR", "POINT").data.foreach_set("vector", normals)
        mesh.update()
        obj = attach(mesh)
        obj.visible_camera = kind == "receiver"
        obj.shadow_terminator_geometry_offset = 0
        mat = bpy.data.materials.new(kind)
        tree = mat.node_tree
        tree.nodes.clear()
        # The fixtures have either emission or reflection, never both.
        emitting = any(data[3:6])
        node = tree.nodes.new("ShaderNodeEmission" if emitting else "ShaderNodeBsdfDiffuse")
        node.inputs["Color"].default_value = (*(data[3:6] if emitting else data[:3]), 1)
        if not emitting and obj.visible_camera:
            tint = tree.nodes.new("ShaderNodeMixRGB")
            tint.inputs[1].default_value = (*data[:3], 1)
            tint.inputs[2].default_value = (1, 1, 1, 1)
            tree.links.new(tree.nodes.new("ShaderNodeLightPath").outputs["Is Camera Ray"], tint.inputs[0])
            tree.links.new(tint.outputs[0], node.inputs["Color"])
        if through:
            solid, node = node, tree.nodes.new("ShaderNodeMixShader")
            node.inputs[0].default_value = through
            tree.links.new(solid.outputs[0], node.inputs[1])
            tree.links.new(tree.nodes.new("ShaderNodeBsdfTransparent").outputs[0], node.inputs[2])
        tree.links.new(node.outputs[0], tree.nodes.new("ShaderNodeOutputMaterial").inputs["Surface"])
        mesh.materials.append(mat)
    return scene, ("Combined" if straight else "Diffuse Indirect")


def reference(scene, layer, path, seed):
    scene.cycles.seed = seed
    scene.render.filepath = str(path)
    bpy.ops.render.render(write_still=True)
    source = oiio.ImageInput.open(str(path))
    try:
        part = 0
        while source.seek_subimage(part, 0):
            spec = source.spec()
            channels = {name.split(".")[-1]: i for i, name in enumerate(spec.channelnames)
                        if name.split(".")[-2] == layer}
            if channels:
                image = source.read_image(part, 0, 0, spec.nchannels, oiio.FLOAT)
                return image[..., [channels[c] for c in "RGB"]]
            part += 1
        raise RuntimeError(f"Missing {layer} in {path}")
    finally:
        source.close()


def compare(folder, name, args, references):
    room = folder / (name + ".room")
    sealed = name.split("_")[0] in ("covered", "remote", "translated", "distant", "sealed", "thin")
    # A small opening lights the room almost entirely through indirect paths. Use the
    # same quality for the full view as for a close inspection of its dark corners.
    indirect = name.split("_")[0] in ("window", "crack", "lantern")
    samples = args.samples or (32768 if indirect else 1024)
    if sealed:
        samples = min(samples, 8)
    step = args.stride
    # Grid variants must see exactly the same reference, down to the sampling noise.
    key = (room.read_bytes(), samples)
    if key not in references:
        scene, layer = setup(room, samples, args.device)
        width, height = scene.render.resolution_x, scene.render.resolution_y
        # An odd divisor keeps the centre rays identical, even at the edge of a cast shadow.
        scene.render.resolution_x, scene.render.resolution_y = width // step, height // step
        metres = 2 * scene.camera.location.z * math.tan(scene.camera.data.angle_y / 2) / height
        pair = [reference(scene, layer, folder / f"{name}-{seed}.exr", seed) for seed in (17, 83)]
        references[key] = width, height, metres, pair
    width, height, metres, (a, b) = references[key]
    truth = (a + b) * 0.5
    engine = np.fromfile(folder / (name + ".f32"), np.float32).reshape(height, width, 3)
    if not all(np.isfinite(image).all() for image in (engine, a, b)):
        raise ValueError(f"Non-finite light in {name}")
    truth.tofile(folder / (name + ".cycles.f32"))
    peak = float(abs(engine).max())
    lit_pixels = int(np.count_nonzero(np.any(engine != 0, axis=2)))
    # For a complete partition the shadow side must stay black at full resolution.
    leak = peak if sealed else 0.0
    if name in ("wall", "reverse", "diagonal", "solid"):
        y, x = np.indices((height, width))
        boundary = (height / 2 - y - .5) * (.25 if name == "diagonal" else 0)
        if name == "solid":
            boundary += .01 / metres
        leak = float(abs(engine[x + .5 - width / 2 > boundary]).max())
    engine = engine[step//2::step, step//2::step]
    delta = engine - truth
    level = float(truth.mean())
    result = dict(engine=float(engine.mean()), cycles=level, peak=peak, leak=leak, samples=2*samples,
                  mean_error=float(abs(delta).mean()), lit_pixels=lit_pixels, pixels=width * height,
                  max_error=float(abs(delta).max()), noise=float(abs(a - b).mean() * 0.5))
    # The half difference estimates noise in the average of the two equal-sized renders.
    # Keep noisy comparisons distinct from failures with a stable reference.
    result["relative_noise"] = result["noise"] / level if level > 0 else None
    result["noisy"] = level > 0 and result["relative_noise"] > .01
    if sealed:
        result["ok"] = bool(np.all(truth == 0) and not lit_pixels)
    elif level <= 0:
        result["ok"] = False
    else:
        error = abs(delta).mean(axis=2) / np.maximum(truth.mean(axis=2), 0.01 * level)
        bias = float(delta.mean() / level)
        median, p95 = map(float, np.percentile(error, [50, 95]))
        result.update(bias=bias, median=median, p95=p95, ok=abs(bias) <= .01 and median <= .02 and p95 <= .08 and leak == 0)
    # Fixed scale across each pair. The third panel amplifies absolute linear error.
    strips = np.concatenate([engine, truth, 8 * abs(delta)], axis=1)
    output = oiio.ImageOutput.create("preview.png")
    output.open(str(folder / (name + ".png")), oiio.ImageSpec(strips.shape[1], strips.shape[0], 3, oiio.UINT8))
    output.write_image(np.clip(strips, 0, 1) ** (1 / 2.2))
    output.close()
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--samples", type=int, help="samples per seed (default 32768 for lit cabins, 1024 for controls, up to 8 for sealed rooms)")
    parser.add_argument("--device", choices=("CPU", "CUDA", "OPTIX"), default="CPU")
    parser.add_argument("--stride", type=int, choices=(1, 5), default=1)
    args = parser.parse_args(sys.argv[sys.argv.index("--") + 1:])
    folder = args.folder.resolve()
    names = (folder / "rooms.txt").read_text().split()
    if not names or (args.samples is not None and args.samples < 1):
        raise ValueError("Need rooms and a positive sample count")
    version = (Path(__file__).resolve().parents[1] / "ENGINE_VERSION").read_text().strip()
    print(f"\n  Monster Engine {version}\n  {'─' * 68}\n  {'target':12}{folder}\n")
    results, references = {}, {}
    for name in names:
        start = time.monotonic()
        row = results[name] = compare(folder, name, args, references)
        if row["noisy"]:
            print(f"  {name}: reference noise {row['relative_noise']:.2%}, increase --samples", flush=True)
        minutes, seconds = divmod(int(time.monotonic() - start), 60)
        print(f"  {name:14}{'ok' if row['ok'] else 'failed':8}{minutes}:{seconds:02}   "
              f"MAE {row['mean_error']:.6f}   peak {row['max_error']:.6f}   leak {row['leak']:.6f}", flush=True)
    report = folder / "cycles.json"
    report.write_text(json.dumps(dict(blender=bpy.app.version_string, stride=args.stride, rooms=results), indent=2))
    passed = sum(row["ok"] for row in results.values())
    print(f"\n  {passed}/{len(results)} passed. Full report in {report}\n")
    if not all(row["ok"] for row in results.values()):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
