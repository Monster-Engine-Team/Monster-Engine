// What PictureMeter's shaders share: a value of the picture placed along the meter's scale, 0 to 1.
uniform int       uIsLight;  // 1: linear light, in stops about middle grey; 0: the picture as shown, 0 to 1
uniform vec2      uStops;    // the scale's first and last
uniform float     uExposure; // what that light is multiplied by before the tone curve, but for the auto exposure:
uniform sampler2D uAdapted;  // the luminance that one is adapted to
uniform vec4      uAuto;     // its key, least and most; w 1: it is on

const vec3 kLuminance = vec3(0.2126, 0.7152, 0.0722);

float Exposure() {
    float seen = max(texelFetch(uAdapted, ivec2(0), 0).r, 1e-3);
    return uExposure * (uAuto.w > 0.5 ? clamp(uAuto.x / seen, uAuto.y, uAuto.z) : 1.0);
}

vec3 AlongScale(vec3 value, float exposure) {
    if (uIsLight == 0) return clamp(value, 0.0, 1.0);
    return clamp((log2(max(value * exposure, 1e-9) / 0.18) - uStops.x) / (uStops.y - uStops.x), 0.0, 1.0);
}
