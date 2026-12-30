# The images some events (RD_EVENTS) wrote, as they stood right after each, as PNG into RD_INTO, with the range of their values: what is not a
# number or is far too bright shows there before it shows in a picture.
import os
import re
import sys

sys.path.insert(0, os.environ["RD_HERE"])
from capture_lib import rd, read


def written(state):
    """(name, resource) of the colour targets, the depth and the images a compute shader writes."""
    found = [(f"colour{i}", t.resource) for i, t in enumerate(state.GetOutputTargets())]
    found.append(("depth", state.GetDepthTarget().resource))
    shader = state.GetShaderReflection(rd.ShaderStage.Compute)
    if shader:
        found += [(shader.readWriteResources[u.access.index].name, u.descriptor.resource)
                  for u in state.GetReadWriteResources(rd.ShaderStage.Compute)]
    return found


def numbers(value, format):
    """A pixel's channels, whole numbers for a format that holds them."""
    kept = {rd.CompType.UInt: value.uintValue, rd.CompType.SInt: value.intValue}.get(format.compType, value.floatValue)
    return " ".join(f"{kept[c]:.6g}" for c in range(format.compCount))


def images(controller, say):
    textures = {t.resourceId: t for t in controller.GetTextures()}
    for event in map(int, os.environ["RD_EVENTS"].split(",")):
        controller.SetFrameEvent(event, True)
        for name, resource in written(controller.GetPipelineState()):
            texture = textures.get(resource)
            if texture is None:
                continue
            low, high = controller.GetMinMax(resource, rd.Subresource(0, 0, 0), rd.CompType.Typeless)
            save = rd.TextureSave()
            save.resourceId, save.mip, save.slice.sliceIndex = resource, 0, 0
            save.destType, save.alpha = rd.FileType.PNG, rd.AlphaMapping.Discard
            file = os.path.join(os.environ["RD_INTO"], f"{event}_{re.sub(r'[^A-Za-z0-9_]+', '_', name)}.png")
            controller.SaveTexture(save, file)
            say(f"{event}  {name}  {texture.width}x{texture.height}  {texture.format.Name()}"
                f"  min {numbers(low, texture.format)}  max {numbers(high, texture.format)}")


read(images)
