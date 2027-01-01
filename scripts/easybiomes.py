"""Convert EasyBiomes trees with Blender 5.3 and Python 3.11+ (Pillow, numpy).

python scripts/easybiomes.py --source PATH --content PROJECT/Content --out NEW_DIR
Add --batch for all complete trees in assembled/ and --bakes PATH for UE material exports.
Use --bushes alone for shrubs or with --batch for both trees and shrubs.
Use --vegetation for all vegetation, or --plants for grass, herbs and forest litter only.
"""

import argparse
import base64
from collections import Counter
from functools import lru_cache
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import traceback

import numpy as np

TREES = Path("EasyBiomes/Foliage/Trees")
PILOT = "SM_TreeBG_06"
LEAF = "SM_Poplar_01_Field_Leaves_01"
# Audited roles. A reference alone is insufficient: Poplar bark also references leaf maps.
ROLES = {
    "MI_TreesBG_01": ("TreesBG_01_BC", "TreesBG_01_N", "TreesBG_01_SSS"),
    "MI_TreesBG_Pine_01": ("TreesBG_01a_BC", "TreesBG_01_N", "TreesBG_01_SSS"),
    "MI_Poplar": ("PoplarBark_02_BC", "PoplarBark_02_N", None),
    "MI_Poplar_Static": ("PoplarBark_02_BC", "PoplarBark_02_N", None),
    "MI_Poplar_Leaves": ("PoplarLeaves_01_BC", "PoplarLeaves_01_N", "PoplarLeaves_01_SSS"),
}
for family in ("Bushes", "TreesMedium"):
    ROLES["MI_BoxElder_" + family] = ("BoxElderBark_02_BC", "BoxElderBark_02_Ntga", None)
    ROLES["MI_BoxElder_" + family + "_Leaves"] = (
        "BoxElderLeaves_02_BC",
        "BoxElderLeaves_02_N",
        "BoxElderLeaves_02_SSS",
    )


PLANT_FOLDERS = ("Grass/GrassCurly", "Plants/Burdock", "Plants/DryPlants", "Plants/Nettle", "Debris/ForestPiles")
PLANT_PARENTS = {
    "MI_LeavesPiles_02": "M_WaterPlants",
    "MI_Nettle_01": "M_Plants",
    "MI_Burdock_01": "M_PlantsComplex",
    "MI_Burdock_02_Large": "M_PlantsComplex",
    "MI_Burdock_02_Small": "MI_Burdock_02_Large",
    "MI_Burdock_02_Flowers": "MI_Burdock_02_Large",
    "MI_DryPlants_01": "M_PlantsComplex",
    "MI_DryPlants_02_Flowers": "MI_DryPlants_01",
}
ROLES.update(
    {
        "MI_LeavesPiles_02": ("BranchPiles_01a_BC", "BranchPiles_01_N", "BranchPiles_01_SSS"),
        "MI_Nettle_01": ("Nettle_01_BaseColor", "Nettle_01_Normal", "Nettle_01_SSS"),
        "MI_Burdock_01": ("Burdock_01_BC", "Burdock_01_N", "Burdock_01_SSS"),
        "MI_Burdock_02_Large": ("Burdock_02_BC", "Burdock_02_N", "Burdock_02_SSS"),
        "MI_Burdock_02_Flowers": ("Burdock_02_Flowers_BC", "Burdock_02_Flowers_N", "Burdock_02_Flowers_SSS"),
        "MI_DryPlants_01": ("Burdock_01_Dry_BC", "Burdock_01_N", "Burdock_01_SSS"),
        "MI_DryPlants_02_Flowers": ("Burdock_02_FlowersDry_BC", "Burdock_02_Flowers_N", "Burdock_01_SSS"),
    }
)
ROLES["MI_Burdock_02_Small"] = ROLES["MI_Burdock_02_Large"]
for grass in ("MI_GrassCurly_03", "MI_GrassField_01", "MI_GrassField_02", "MI_GrassForest_01"):
    PLANT_PARENTS[grass] = "M_Plants"
    ROLES[grass] = ("GrassCurly_01_BC", "GrassCurly_01_N", "GrassCurly_01_SSS")


def has_mask(slot):
    return slot.endswith("_Leaves") or slot.startswith("MI_Grass")


def check(condition, message):
    if not condition:
        raise ValueError(message)


def geometry(src, tmp):
    import bpy

    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.wm.fbx_import(filepath=str(src), use_anim=False, use_custom_normals=True)
    objects = [o for o in bpy.context.scene.objects if o.type == "MESH"]
    check(len(objects) == 1 and objects[0].name == src.stem, "Ambiguous FBX mesh or LOD")
    obj = objects[0]
    mesh = obj.data
    check(len(mesh.uv_layers) and len(mesh.loops) == len(mesh.polygons) * 3, "Expected UVs and triangles")
    ids = np.empty(len(mesh.polygons), np.int32)
    mesh.polygons.foreach_get("material_index", ids)
    counts = np.bincount(ids, minlength=len(mesh.materials))
    check(len(counts) == len(mesh.materials) and counts.all(), "Invalid or unused slot")
    slots = dict(zip(mesh.materials.keys(), counts.tolist()))
    check(sum(slots.values()) == len(ids), "Ambiguous slots")
    # Unreal vertex colors drive wind and masks, not the glTF base color multiplier.
    info = dict(
        slots=slots,
        uv=len(mesh.uv_layers),
        colors=len(mesh.color_attributes),
        triangles=len(ids),
        dimensions=list(obj.dimensions),
    )
    (tmp / "mesh.json").write_text(json.dumps(info))
    bpy.ops.export_scene.gltf(
        filepath=str(tmp / "mesh.glb"),
        export_format="GLB",
        export_materials="EXPORT",
        export_vertex_color="ACTIVE",
        export_all_vertex_colors=True,
        export_texcoords=True,
        export_normals=True,
        export_tangents=True,
        export_animations=False,
        export_yup=True,
    )


def read_glb(path):
    with path.open("rb") as stream:
        magic, version, size, length, tag = struct.unpack("<4sIII4s", stream.read(20))
        check((magic, version, size, tag) == (b"glTF", 2, path.stat().st_size, b"JSON"), "Invalid GLB")
        doc = json.loads(stream.read(length))
        n, tag = struct.unpack("<I4s", stream.read(8))
        check(tag == b"BIN\0" and n + length + 28 == size and len(doc["buffers"]) == 1, "Invalid BIN")
        return doc, stream.tell()


def package(content, name):
    check(name.startswith("/Game/EasyBiomes/") and re.fullmatch(r"[/\w]+", name), "Unexpected package")
    return (content / name[6:]).with_suffix(".uasset")


def names(data):
    # UE 5.9 editor package summary, followed by length-prefixed ANSI names and hashes.
    check(
        data[:4] == bytes.fromhex("c1832a9e") and struct.unpack_from("<i", data, 16)[0] == 1017,
        "Unsupported UE package version",
    )
    p = 52 + 20 * struct.unpack_from("<I", data, 48)[0]
    p += 8 + struct.unpack_from("<I", data, p)[0]
    count, p = struct.unpack_from("<II", data, p)
    result = []
    for _ in range(count):
        (n,) = struct.unpack_from("<i", data, p)
        check(0 < n < 4096, "Unsupported UE name")
        result.append(data[p + 4 : p + 3 + n].decode("ascii"))
        p += 8 + n
    return result


def tagged(data, key, kind, length):
    table = names(data)
    if key not in table:
        return None
    tag = struct.pack("<6I", table.index(key), 0, table.index(kind), 0, 0, length)
    check(data.count(tag) == 1, "Ambiguous tag " + key)
    return data.split(tag, 1)[1][: length + 1]


@lru_cache(None)
def deps(path):
    with path.open("rb") as stream:
        return set(names(stream.read(512 * 1024)))


def resolve(args, rel, slot):
    mesh = args.content / rel.with_suffix(".uasset")
    check(slot in ROLES, "Unverified material " + slot)
    chain = []
    current = mesh
    expected = slot
    while expected:
        matches = [s for s in deps(current) if s.startswith("/Game/") and s.endswith("/" + expected)]
        check(len(matches) == 1, f"{current.name} does not uniquely reference {expected}")
        current = package(args.content, matches[0])
        chain.append(matches[0])
        if len(chain) == 1:
            instance = current
        if expected in PLANT_PARENTS:
            expected = PLANT_PARENTS[expected]
        elif expected.endswith("_Leaves"):
            expected = expected.removesuffix("_Leaves")
        elif expected.startswith("MI_"):
            expected = "M_TreesBG" if expected.startswith("MI_TreesBG") else "M_Trees"
        else:
            expected = None
    masked = has_mask(slot)
    check((b"BLEND_Masked" if current.stem == "M_Trees" else b"BLEND_Opaque") in current.read_bytes(), "Master changed")
    maps = {}
    for role, stem in zip(("color", "normal", "sss"), ROLES[slot]):
        if not stem:
            continue
        paths = []
        for owner in chain[:-1]:
            paths = [
                s for s in deps(package(args.content, owner)) if s.startswith("/Game/") and s.endswith("/T_" + stem)
            ]
            if paths:
                break
        check(len(paths) == 1, f"Unresolved {role} for {slot}")
        tex = package(args.content, paths[0])
        check(tex.is_file(), "Missing " + str(tex))
        maps[role] = Path(paths[0][6:] + ".PNG")
    with (args.content / maps["normal"].with_suffix(".uasset")).open("rb") as f:
        flip = tagged(f.read(65536), "bFlipGreenChannel", "BoolProperty", 0)
    cutoff = None
    if masked:
        tag = tagged(instance.read_bytes(), "OpacityMaskClipValue", "FloatProperty", 4)
        cutoff = struct.unpack("<f", tag[1:])[0]
        check(0 < cutoff < 1, "Invalid cutoff")
    return chain, maps, cutoff, flip != b"\x10"


@lru_cache(None)
def texture(src, dst, invert, strip, cutoff):
    from PIL import Image

    dst.parent.mkdir(parents=True, exist_ok=True)
    with Image.open(src) as im:
        check(im.mode == "RGBA", "Unexpected format " + str(src))
        alpha = im.getchannel("A")
        bounds = alpha.getextrema()
        if cutoff:
            hist = alpha.histogram()
            share = sum(hist[: int(np.ceil(255 * cutoff))]) / sum(hist)
            check(bounds == (0, 255) and 0.01 < share < 0.99, "Unverified opacity " + src.name)
        if invert or strip:
            rgb = im.convert("RGB")
            if invert:
                rgb = rgb.point(list(range(256)) + list(reversed(range(256))) + list(range(256)))
            rgb.save(dst, compress_level=2)
        else:
            shutil.copyfile(src, dst)
        return dict(source=str(src), dimensions=im.size, alpha=bounds, invertGreen=invert)


def roughness(args, rel, slot, folder):
    # Only a full UV0 bake can be reused. Never read the old mesh or its UV atlas.
    if not args.bakes:
        return None
    path = args.bakes / rel.with_suffix(".glb")
    doc, offset = read_glb(path)
    check(doc["asset"]["generator"].startswith("Unreal Engine"), "Unexpected bake")
    match = [m for m in doc["materials"] if m["name"] == slot]
    if len(match) != 1:
        return None
    pbr = match[0]["pbrMetallicRoughness"]
    if "metallicRoughnessTexture" not in pbr:
        factor = float(pbr.get("roughnessFactor", 1.0))
        check(0 <= factor <= 1, "Invalid roughness factor")
        return factor
    binding = pbr["metallicRoughnessTexture"]
    if binding.get("texCoord", 0) or binding.get("extensions"):
        return None
    im = doc["images"][doc["textures"][binding["index"]]["source"]]
    check(im["mimeType"] == "image/png" and im["name"] == slot + "_MetallicRoughness", "Unexpected bake name")
    v = doc["bufferViews"][im["bufferView"]]
    dest = folder / (slot + "_MetallicRoughness.png")
    with path.open("rb") as f:
        f.seek(offset + v.get("byteOffset", 0))
        data = f.read(v["byteLength"])
    if dest.exists():
        check(dest.read_bytes() == data, "Conflicting roughness bakes")
    else:
        dest.write_bytes(data)
    return dest


@lru_cache(None)
def scalars(instance):
    data = instance.read_bytes()
    table = names(data)

    def tag(key, kind, size):
        return struct.pack("<6IB", table.index(key), 0, table.index(kind), 0, 0, size, 0)

    name = tag("Name", "NameProperty", 8)
    value = tag("ParameterValue", "FloatProperty", 4)
    params = {}
    for match in re.finditer(re.escape(value), data):
        pos = data.rfind(name, 0, match.start())
        check(pos >= 0, "Missing parameter name")
        key = table[struct.unpack_from("<I", data, pos + len(name))[0]]
        x = struct.unpack_from("<f", data, match.end())[0]
        check(np.isfinite(x) and key not in params, "Ambiguous scalar " + key)
        params[key] = x
    return params


@lru_cache(None)
def transmission(source, strength):
    from PIL import Image

    # Approximate thin-leaf transmission in linear space. The peak channel gives
    # the scalar weight, leaving normalized sRGB tint and the original SSS intact.
    dst = source.with_name(source.stem + "_transmission_" + format(strength, "g") + ".png")
    srgb = np.arange(256, dtype=np.float32) / 255
    linear = np.where(srgb <= 0.04045, srgb / 12.92, ((srgb + 0.055) / 1.055) ** 2.4)
    with Image.open(source) as img:
        result = Image.new("RGBA", img.size)
        for y in range(0, img.height, 128):
            tile = img.crop((0, y, img.width, min(y + 128, img.height)))
            color = np.minimum(linear[np.asarray(tile)[:, :, :3]] * strength, 1)
            weight = color.max(axis=2, keepdims=True)
            tint = color / np.maximum(weight, 1e-8)
            tint = np.where(tint <= 0.0031308, 12.92 * tint, 1.055 * tint ** (1 / 2.4) - 0.055)
            rgba = np.concatenate((tint, weight), axis=2)
            result.paste(Image.fromarray(np.rint(rgba * 255).astype("uint8")), (0, y))
        check(result.getchannel("A").getextrema()[1] > 0, "Empty transmission")
        result.save(dst, compress_level=1)
    return dst


@lru_cache(None)
def copy_aux(src, dst):
    check(not dst.exists(), "Conflicting auxiliary map " + dst.name)
    shutil.copyfile(src, dst)
    return dst


@lru_cache(None)
def packed_alpha(src, folder):
    from PIL import Image

    # Bark alpha is packed surface data. Keep it separate from opacity even for
    # importers that automatically enable cutouts on RGBA base colors.
    dst = folder / (src.stem + "_A.png")
    with Image.open(src) as image:
        image.getchannel("A").save(dst, compress_level=2)
    return dst


def auxiliary(args, chain, folder, bind, extras, report):
    refs = set().union(*(deps(package(args.content, p)) for p in chain))
    for ref in sorted(refs):
        if not ref.startswith("/Game/EasyBiomes/") or "/Default/" in ref:
            continue
        name = Path(ref).name
        if not (name.startswith("T_PoplarPatches_") or name == "T_ErosionNoise_01" or name.endswith("_UV2")):
            continue
        src = (args.source / "Game" / ref[6:]).with_suffix(".EXR" if "PivotPos" in name else ".PNG")
        if not src.is_file():
            report["unresolved"].append("Missing " + str(src))
            continue
        if src.suffix == ".EXR":
            extras["pivotEXR"] = dict(name=src.name, data=base64.b64encode(src.read_bytes()).decode("ascii"))
        else:
            extras.setdefault("auxiliaryTextures", {})[name] = bind(copy_aux(src, folder / src.name))["index"]
        report.setdefault("preservedForCustomShader", []).append(str(src))


@lru_cache(None)
def bake_diffuse(src, gain):
    from PIL import Image

    # glTF baseColorFactor is bounded by one. Apply excess gain before sRGB encoding.
    dst = src.with_name(src.stem + "_gain_" + format(gain, ".8g") + ".png")
    values = np.arange(256, dtype=float) / 255
    linear = np.where(values <= 0.04045, values / 12.92, ((values + 0.055) / 1.055) ** 2.4)
    boosted = np.minimum(1, linear * gain)
    encoded = np.where(boosted <= 0.0031308, 12.92 * boosted, 1.055 * boosted ** (1 / 2.4) - 0.055)
    lut = np.rint(255 * encoded).astype(int).tolist() * 3
    with Image.open(src) as image:
        check(image.mode in ("RGB", "RGBA"), "Unsupported color texture")
        if image.mode == "RGBA":
            lut.extend(range(256))
        image.point(lut).save(dst, compress_level=2)
    return dst


def apply_diffuse_gain(doc, images, info, external):
    for mat in doc["materials"]:
        params = mat["extras"]["unrealScalars"]
        gain = params.get("Diffuse", 1)
        if gain <= 1 or mat["name"] not in PLANT_PARENTS:
            continue
        binding = mat["pbrMetallicRoughness"]["baseColorTexture"]
        source = doc["textures"][binding["index"]]["source"]
        path = bake_diffuse(images[source], gain)
        if path not in images:
            doc["textures"].append(dict(source=len(images)))
            images.append(path)
            doc["images"].append(dict(name=path.stem, uri=Path(os.path.relpath(path, external.parent)).as_posix()))
        mat["extras"].setdefault("auxiliaryTextures", {})[images[source].stem] = binding["index"]
        binding["index"] = images.index(path)
        info["materials"][mat["name"]]["bakedDiffuseGain"] = gain


def materials(args, rel, doc, info, external):
    folder = args.out / "engine" / "textures"
    images = []
    info["materials"] = {}
    doc["textures"] = []
    doc["images"] = []

    def bind(path):
        if path not in images:
            idx = len(images)
            images.append(path)
            doc["images"].append(dict(name=path.stem, uri=Path(os.path.relpath(path, external.parent)).as_posix()))
            doc["textures"].append(dict(source=idx))
        return dict(index=images.index(path))

    for mat in doc["materials"]:
        slot = mat["name"]
        chain, maps, cutoff, invert = resolve(args, rel, slot)
        report = dict(packages=chain, maps={}, mask="color.A" if cutoff else None, cutoff=cutoff, unresolved=[])
        info["materials"][slot] = report
        bindings = {}
        for role, path in maps.items():
            target = folder / path.name
            stats = texture(
                args.source / "Game" / path,
                target,
                role == "normal" and invert,
                role == "normal" or (role == "color" and not cutoff),
                cutoff if role == "color" else None,
            )
            if slot.startswith("MI_TreesBG"):
                check(stats["alpha"] == (255, 255), "Background alpha changed")
            report["maps"][role] = stats
            bindings[role] = bind(target)
        params = {}
        for owner in reversed(chain[:-1]):
            params.update(scalars(package(args.content, owner)))
        report["unrealScalars"] = params
        pbr = dict(baseColorTexture=bindings["color"], metallicFactor=0)
        extras = dict(unrealScalars=params)
        auxiliary(args, chain, folder, bind, extras, report)
        if "sss" not in bindings:
            for role, path in maps.items():
                if report["maps"][role]["alpha"] != (255, 255):
                    channel = packed_alpha(args.source / "Game" / path, folder)
                    extras.setdefault("auxiliaryTextures", {})[channel.stem] = bind(channel)["index"]
                    report.setdefault("preservedForCustomShader", []).append(path.name + ".A")
        extensions = {}
        if "Specular" in params:
            extensions["KHR_materials_specular"] = dict(specularFactor=params["Specular"])
        mat.clear()
        mat.update(
            name=slot,
            doubleSided=True,
            alphaMode="MASK" if cutoff else "OPAQUE",
            normalTexture=bindings["normal"],
            pbrMetallicRoughness=pbr,
            extras=extras,
        )
        if cutoff:
            mat["alphaCutoff"] = cutoff
        if "sss" in bindings:
            extras["unrealSubsurfaceTexture"] = bindings["sss"]["index"]
            strength = params["Subsurface" if slot.endswith("_Leaves") else "SSS"]
            trans = bind(transmission(folder / maps["sss"].name, strength))
            extensions["KHR_materials_diffuse_transmission"] = dict(
                diffuseTransmissionFactor=1,
                diffuseTransmissionTexture=trans,
                diffuseTransmissionColorTexture=trans.copy(),
            )
            report["transmission"] = "Approximate linear SSS RGB times instance strength, separate from coverage"
            bindings["normal"]["scale"] = params["Normal"]
            diffuse = params.get("BaseColor", params.get("Diffuse", 1))
            pbr["baseColorFactor"] = [min(1, max(0, diffuse))] * 3 + [1]
        if extensions:
            mat["extensions"] = extensions
        if slot.startswith("MI_Poplar") and not cutoff:
            report["unresolved"].append("Procedural patch blend not baked, using bark layer")
        try:
            mr = roughness(args, rel, slot, folder)
            if isinstance(mr, float):
                pbr["roughnessFactor"] = mr
                report["roughnessFactor"] = mr
            elif mr:
                pbr["metallicRoughnessTexture"] = bind(mr)
                report["roughness"] = str(args.bakes / rel.with_suffix(".glb"))
            else:
                report["unresolved"].append("No matching untransformed roughness bake, glTF default")
        except Exception as exc:
            report["unresolved"].append(str(exc))
    apply_diffuse_gain(doc, images, info, external)
    declare_extensions(doc)
    return images


def declare_extensions(doc):
    used = {key for m in doc["materials"] for key in m.get("extensions", {})}
    if used:
        doc["extensionsUsed"] = sorted(used)


def pack(tmp, dest, external, doc, start, images):
    external.parent.mkdir(parents=True, exist_ok=True)
    dest.parent.mkdir(parents=True, exist_ok=True)
    binary = external.with_suffix(".bin")
    with (tmp / "mesh.glb").open("rb") as src, binary.open("xb") as out:
        src.seek(start)
        shutil.copyfileobj(src, out)
    doc["buffers"][0]["uri"] = binary.name
    external.write_text(json.dumps(doc, indent=2), encoding="utf8")
    write_glb(dest, doc, [binary], images)


def write_glb(dest, doc, binaries, images):
    length = sum(p.stat().st_size for p in binaries)
    for im, path in zip(doc["images"], images):
        im.pop("uri")
        im.update(mimeType="image/png", bufferView=len(doc["bufferViews"]))
        n = path.stat().st_size
        doc["bufferViews"].append(dict(buffer=0, byteOffset=length, byteLength=n))
        length += n + (-n % 4)
    doc["buffers"] = [dict(byteLength=length)]
    data = json.dumps(doc, separators=(",", ":")).encode()
    data += b" " * (-len(data) % 4)
    with dest.open("xb") as out:
        out.write(struct.pack("<4sIII4s", b"glTF", 2, 28 + len(data) + length, len(data), b"JSON"))
        out.write(data)
        out.write(struct.pack("<I4s", length, b"BIN\0"))
        for path in [*binaries, *images]:
            with path.open("rb") as src:
                shutil.copyfileobj(src, out)
            out.write(bytes(-out.tell() % 4))


def accessor(doc, data, index):
    a = doc["accessors"][index]
    view = doc["bufferViews"][a["bufferView"]]
    dtype = {5121: "u1", 5123: "<u2", 5125: "<u4", 5126: "<f4"}[a["componentType"]]
    width = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[a["type"]]
    check(
        "byteStride" not in view and a["count"] * width * np.dtype(dtype).itemsize <= view["byteLength"], "Bad accessor"
    )
    return np.ndarray((a["count"], width), dtype, data, view.get("byteOffset", 0) + a.get("byteOffset", 0))


def validate(dest, info, images):
    from PIL import Image

    doc, start = read_glb(dest)
    data = np.memmap(dest, dtype="u1", mode="r", offset=start)
    check(len(data) == doc["buffers"][0]["byteLength"], "Bad GLB size")
    for im, path in zip(doc["images"], images, strict=True):
        v = doc["bufferViews"][im["bufferView"]]
        pos = v["byteOffset"]
        check(v["byteLength"] == path.stat().st_size and "uri" not in im, "External or missing image")
        with path.open("rb") as f:
            while block := f.read(1024 * 1024):
                check(data[pos : pos + len(block)].tobytes() == block, "Image mismatch")
                pos += len(block)
    counts = Counter()
    for prim in doc["meshes"][0]["primitives"]:
        mat = doc["materials"][prim["material"]]
        ids = accessor(doc, data, prim["indices"]).ravel()
        attrs = prim["attributes"]
        check(len(ids) % 3 == 0 and prim.get("mode", 4) == 4, "Invalid triangles")
        counts[mat["name"]] += len(ids) // 3
        n = int(ids.max())
        for key in ["POSITION", "NORMAL", "TANGENT", *["TEXCOORD_" + str(i) for i in range(info["uv"])]]:
            values = accessor(doc, data, attrs[key])
            check(n < len(values) and np.isfinite(values).all(), "Invalid " + key)
        check(sum(k.startswith("_UE_COLOR") for k in attrs) == info["colors"], "Missing vertex color")
        if mat["alphaMode"] == "MASK":
            uv = accessor(doc, data, attrs["TEXCOORD_0"])
            corners = ids.reshape(-1, 3)[:: max(1, len(ids) // 300000)]
            tri = uv[corners]
            samples = np.concatenate((tri.mean(axis=1), tri[:, :2].mean(axis=1), tri[:, 0])) % 1
            idx = mat["pbrMetallicRoughness"]["baseColorTexture"]["index"]
            with Image.open(images[doc["textures"][idx]["source"]]) as im:
                x, y = (samples * im.size).astype(int).T
                share = float((np.asarray(im.getchannel("A"))[y, x] < mat["alphaCutoff"] * 255).mean())
                info["materials"][mat["name"]]["discardedSampleShare"] = share
                check(0 < share < 1, "No cutout contrast on sampled UVs")
    check(counts == info["slots"], "Triangle or material loss")


def convert(args, src, log, info):
    rel = src.relative_to(args.source / "Game")
    dest = args.out / rel.with_suffix(".glb")
    external = args.out / "engine" / rel.with_suffix(".gltf")
    with tempfile.TemporaryDirectory(dir=args.out) as work:
        tmp = Path(work)
        subprocess.run(
            [
                args.blender,
                "-b",
                "--factory-startup",
                "-t",
                "6",
                "--python-exit-code",
                "1",
                "--python",
                str(Path(__file__).resolve()),
                "--",
                str(src),
                work,
            ],
            stdout=log,
            stderr=subprocess.STDOUT,
            check=True,
        )
        info.update(json.loads((tmp / "mesh.json").read_text()))
        if src.stem == PILOT:
            check(info["slots"] == {"MI_TreesBG_01": 4280}, "Wrong pilot geometry")
        doc, offset = read_glb(tmp / "mesh.glb")
        check(len(doc["meshes"]) == 1 and not doc.get("images"), "Unexpected FBX contents")
        for prim in doc["meshes"][0]["primitives"]:
            attrs = prim["attributes"]
            for k in list(attrs):
                if k.startswith("COLOR_"):
                    attrs["_UE_" + k] = attrs.pop(k)
        images = materials(args, rel, doc, info, external)
        pack(tmp, tmp / "final.glb", external, doc, offset, images)
        validate(tmp / "final.glb", info, images)
        dest.parent.mkdir(parents=True, exist_ok=True)
        (tmp / "final.glb").rename(dest)
        info["output"] = str(dest)


def assemble(out, results):
    """Group explicitly numbered parts at their shared FBX origin, without welding."""
    groups = {}
    summary = []
    (out / "assembled").mkdir(exist_ok=True)
    for item in results:
        rel = Path(item["output"]).relative_to(out)
        match = re.fullmatch(r"(SM_.+)_(Branch|Trunk|Leaves_\d+)", rel.stem)
        if match:
            groups.setdefault((rel.parent, match[1]), []).append(rel)
        else:
            single = rel.parent == TREES / "Background" and rel.stem.startswith("SM_TreeBG_")
            check(
                single or rel.parent.relative_to(TREES.parent).as_posix() in PLANT_FOLDERS, "Unknown part " + rel.name
            )
            target = out / "assembled" / rel.name
            check(not target.exists(), "Duplicate tree " + rel.name)
            shutil.copyfile(out / rel, target)
            summary.append(dict(output=str(target), parts=[rel.stem], triangles=item["triangles"]))
    for (folder, name), parts in groups.items():
        roles = {p.stem[len(name) + 1 :] for p in parts}
        check({"Branch", "Trunk", "Leaves_01"} <= roles, "Incomplete group " + name)
        doc = dict(
            asset=dict(version="2.0"),
            scene=0,
            scenes=[dict(nodes=[])],
            nodes=[],
            meshes=[],
            materials=[],
            textures=[],
            images=[],
            buffers=[],
            bufferViews=[],
            accessors=[],
        )
        external = out / "engine" / folder / (name + ".gltf")
        dest = out / "assembled" / (name + ".glb")
        dest.parent.mkdir(exist_ok=True)
        images, binaries = [], []
        triangles = 0
        for rel in parts:
            path = out / "engine" / rel.with_suffix(".gltf")
            part = json.loads(path.read_text())
            check(len(part["nodes"]) == len(part["meshes"]) == len(part["buffers"]) == 1, "Unexpected hierarchy")
            check(not part.get("extensionsRequired"), "Unsupported extension")
            node = part["nodes"][0]
            node["mesh"] = len(doc["meshes"])
            doc["scenes"][0]["nodes"].append(len(doc["nodes"]))
            doc["nodes"].append(node)
            mesh = part["meshes"][0]
            for prim in mesh["primitives"]:
                triangles += part["accessors"][prim["indices"]]["count"] // 3
                prim["indices"] += len(doc["accessors"])
                prim["attributes"] = {k: v + len(doc["accessors"]) for k, v in prim["attributes"].items()}
                prim["material"] += len(doc["materials"])
            doc["meshes"].append(mesh)
            for a in part["accessors"]:
                a["bufferView"] += len(doc["bufferViews"])
                doc["accessors"].append(a)
            for v in part["bufferViews"]:
                v["buffer"] = len(binaries)
                doc["bufferViews"].append(v)
            doc["buffers"].extend(part["buffers"])
            binaries.append(path.with_suffix(".bin"))
            for mat in part["materials"]:

                def remap(index):
                    im = part["images"][part["textures"][index]["source"]]
                    png = (path.parent / im["uri"]).resolve()
                    if png not in images:
                        doc["textures"].append(dict(source=len(images)))
                        images.append(png)
                        doc["images"].append(im)
                    return images.index(png)

                for binding in [mat["normalTexture"], *mat["pbrMetallicRoughness"].values()]:
                    if isinstance(binding, dict):
                        binding["index"] = remap(binding["index"])
                for extension in mat.get("extensions", {}).values():
                    for binding in extension.values():
                        if isinstance(binding, dict) and "index" in binding:
                            binding["index"] = remap(binding["index"])
                extras = mat.get("extras", {})
                if "unrealSubsurfaceTexture" in extras:
                    extras["unrealSubsurfaceTexture"] = remap(extras["unrealSubsurfaceTexture"])
                aux = extras.get("auxiliaryTextures", {})
                for key in aux:
                    aux[key] = remap(aux[key])
                doc["materials"].append(mat)
        declare_extensions(doc)
        with external.open("x", encoding="utf8") as f:
            json.dump(doc, f, indent=2)
        offsets = np.cumsum([0] + [p.stat().st_size for p in binaries]).tolist()
        for v in doc["bufferViews"]:
            v["byteOffset"] = v.get("byteOffset", 0) + offsets[v["buffer"]]
            v["buffer"] = 0
        write_glb(dest, doc, binaries, images)
        saved, start = read_glb(dest)
        check(saved == doc and start + doc["buffers"][0]["byteLength"] == dest.stat().st_size, "Invalid assembly")
        summary.append(dict(output=str(dest), parts=[p.stem for p in parts], triangles=triangles))
    verify_trees(summary, results)
    (out / "assemblies.json").write_text(json.dumps(summary, indent=2), encoding="utf8")
    (out / "vegetation.json").write_text(json.dumps(dict(models=summary, meshes=results), indent=2), encoding="utf8")


def verify_trees(summary, results):
    expected = {Path(item["source"]).stem: item["slots"] for item in results}
    seen = set()
    for item in summary:
        doc, offset = read_glb(Path(item["output"]))
        check(offset + doc["buffers"][0]["byteLength"] == Path(item["output"]).stat().st_size, "Bad tree binary")
        check(all("bufferView" in im and "uri" not in im for im in doc["images"]), "Missing embedded texture")
        nodes = [doc["nodes"][i] for i in doc["scenes"][doc["scene"]]["nodes"]]
        check([n["name"] for n in nodes] == item["parts"], "Missing tree part")
        for node in nodes:
            name = node["name"]
            check(name not in seen, "Duplicate part " + name)
            seen.add(name)
            slots = Counter()
            for prim in doc["meshes"][node["mesh"]]["primitives"]:
                material = doc["materials"][prim["material"]]
                slot = material["name"]
                slots[slot] += doc["accessors"][prim["indices"]]["count"] // 3

                def texture_name(index):
                    return doc["images"][doc["textures"][index]["source"]]["name"]

                color, normal, sss = ROLES[slot]
                expected_color = "T_" + color
                gain = material["extras"]["unrealScalars"].get("Diffuse", 1)
                if slot in PLANT_PARENTS and gain > 1:
                    expected_color += "_gain_" + format(gain, ".8g")
                check(
                    texture_name(material["pbrMetallicRoughness"]["baseColorTexture"]["index"]) == expected_color,
                    "Color mismatch",
                )
                check(texture_name(material["normalTexture"]["index"]) == "T_" + normal, "Normal mismatch")
                check(material["alphaMode"] == ("MASK" if has_mask(slot) else "OPAQUE"), "Opacity mismatch")
                if sss:
                    check(texture_name(material["extras"]["unrealSubsurfaceTexture"]) == "T_" + sss, "SSS mismatch")
                    ext = material["extensions"]["KHR_materials_diffuse_transmission"]
                    for key in ("diffuseTransmissionTexture", "diffuseTransmissionColorTexture"):
                        check(
                            texture_name(ext[key]["index"]).startswith("T_" + sss + "_transmission_"),
                            "Transmission mismatch",
                        )
                for key, index in material["extras"].get("auxiliaryTextures", {}).items():
                    check(texture_name(index) == key, "Auxiliary texture mismatch")
            check(slots == expected[name], "Lost triangles or slots in " + name)
    check(seen == set(expected), "Some inputs were not assembled")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("source", "content", "out"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--blender", default="blender")
    parser.add_argument("--bakes", type=Path)
    parser.add_argument("--batch", action="store_true")
    parser.add_argument("--plants", action="store_true", help="Include grass, herbs and forest litter")
    parser.add_argument(
        "--vegetation", action="store_true", help="All complete trees, bushes, grass, herbs and forest litter"
    )
    parser.add_argument("--bushes", action="store_true", help="Assemble BoxElder shrubs, optionally alongside --batch")
    parser.add_argument("--assemble", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--leaf", action="store_true")
    args = parser.parse_args()
    if args.vegetation:
        args.batch = args.bushes = args.plants = True
    for key in ("source", "content", "out", "bakes"):
        if getattr(args, key):
            setattr(args, key, getattr(args, key).resolve())
    if not shutil.which(args.blender):
        parser.error("Install Blender 5.3 and set --blender")
    if args.out.exists() or any(args.out.is_relative_to(p) for p in (args.source, args.content, args.bakes) if p):
        parser.error("Choose a new output folder outside the inputs")
    if (args.bushes or args.plants) and args.leaf and not args.batch:
        parser.error("--leaf is a tree pilot. Use --batch --bushes for both groups.")
    root = args.source / "Game" / TREES
    files = sorted(p for p in root.rglob("SM_*.FBX") if "HLOD" not in p.relative_to(root).as_posix().upper())
    bushes = [p for p in files if p.stem.startswith("SM_BoxElderBush_")]
    if args.bushes:
        if not bushes:
            parser.error("No BoxElder bush FBXs found")
        for group in {p.parent for p in bushes}:
            expected = {"SM_" + group.name + "_" + part for part in ("Branch", "Trunk", "Leaves_01", "Leaves_02")}
            if {p.stem for p in bushes if p.parent == group} != expected:
                parser.error("Incomplete or unexpected bush parts in " + str(group))
    else:
        files = [p for p in files if p not in bushes]
    queue = []
    pilots = (
        [] if (args.bushes or args.plants) and not args.batch else [PILOT] + ([LEAF] if args.leaf or args.batch else [])
    )
    for stem in pilots:
        matches = [p for p in files if p.stem == stem]
        if len(matches) != 1:
            parser.error("Missing or ambiguous " + stem)
        queue.extend(matches)
    if args.batch:
        queue.extend(p for p in files if p not in queue)
    elif args.bushes:
        queue.extend(bushes)
    if args.plants:
        plants = [
            p
            for folder in PLANT_FOLDERS
            for p in sorted((root.parent / folder).glob("SM_*.FBX"))
            if "HLOD" not in p.name.upper()
        ]
        if not plants:
            parser.error("No plant meshes found")
        queue.extend(plants)
    args.out.mkdir(parents=True)
    report = args.out / "report.json"
    version = (Path(__file__).resolve().parents[1] / "ENGINE_VERSION").read_text().strip()
    print(f"\n  Monster Engine {version}\n  {'-' * 68}\n  target      {len(queue)} foliage meshes\n")
    results = []
    errors = 0
    start = time.monotonic()
    with (args.out / "convert.log").open("w", encoding="utf8") as log:
        for i, src in enumerate(queue):
            if sys.stdout.isatty():
                filled = 28 * i // len(queue)
                print(
                    f"\r  convert     {'━' * filled}{'─' * (28 - filled)} {100 * i // len(queue):3}%  {src.stem}"[
                        : shutil.get_terminal_size().columns - 1
                    ],
                    end="",
                    flush=True,
                )
            info = dict(source=str(src))
            results.append(info)
            print(src, file=log, flush=True)
            try:
                convert(args, src, log, info)
            except Exception as exc:
                traceback.print_exc(file=log)
                errors += 1
                info["error"] = str(exc)
                if errors <= 20:
                    print(f"\n  {src.name}  {exc}")
            report.write_text(json.dumps(results, indent=2), encoding="utf8")
            if errors and i < len(pilots):
                break
        if (args.batch or args.bushes or args.plants) and not errors:
            try:
                assemble(args.out, results)
            except Exception as exc:
                traceback.print_exc(file=log)
                print(f"\n  Assembly failed: {exc}")
                return 1
    elapsed = int(time.monotonic() - start)
    if sys.stdout.isatty():
        print("\r\033[K", end="")
    print(
        f"  convert     {'failed' if errors else 'ok'}  {elapsed // 60}:{elapsed % 60:02}  {len(results) - errors}/{len(queue)}\n\n  {report}"
    )
    return int(bool(errors))


if __name__ == "__main__":
    if "bpy" in sys.modules:
        geometry(*map(Path, sys.argv[sys.argv.index("--") + 1 :]))
    else:
        sys.exit(main())
