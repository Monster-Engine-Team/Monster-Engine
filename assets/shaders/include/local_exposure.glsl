// The exposure of a pixel's own surroundings (LocalExposure.h): the light of the region round it, its edges kept, brought
// closer to middle grey; what stands out of the region keeps its contrast.

uniform sampler2D uRegionLight;   // the region's light in stops as a line in the pixel's own: slope, offset
uniform float     uRegionLightOn;

float StopsOf(vec3 colour) { return log2(max(dot(colour, vec3(0.2126, 0.7152, 0.0722)), 1e-5)); }

// What to multiply the exposed colour by. amounts: how much of the distance from middle grey stays, over it and under it.
float RegionExposure(vec3 exposedColour, float exposure, vec2 amounts, vec2 uv) {
    if (uRegionLightOn < 0.5) return 1.0;
    float toExposed = log2(max(exposure, 1e-6));
    vec2  line      = texture(uRegionLight, uv).rg;
    float region    = line.x * (StopsOf(exposedColour) - toExposed) + line.y + toExposed - log2(0.18);
    // (Both amounts meet over the stop either side of grey: no crease where a slope of light crosses it.)
    float kept = mix(amounts.y, amounts.x, smoothstep(-1.0, 1.0, region));
    return exp2((kept - 1.0) * region);
}
