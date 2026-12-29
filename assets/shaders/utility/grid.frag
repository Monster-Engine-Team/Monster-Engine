#version 330 core

in vec3 v_Way;
out vec4 FragColor;

uniform mat4 uFromView;
uniform vec2 uDepth;            // the projection's [2][2] and [3][2]
uniform float uGridSize;        // Size of the smallest cell, m
uniform vec3 uGridColor;        // Color of grid lines
uniform vec3 uAxisXColor;       // Color of X axis (red by default)
uniform vec3 uAxisZColor;       // Color of Z axis (blue by default)
uniform sampler2D uSceneDepth;  // What hides the grid, when it is drawn over a finished picture
uniform float uHasSceneDepth;
uniform vec2 uViewSize;

const float kCellPixels = 6.0;  // cells smaller than this on the screen give way to the next size

// How much of the pixel the lines of cells this wide cover. `across`: the metres in one pixel.
float lines(vec2 at, vec2 across, float cell) {
    vec2 away = abs(fract(at / cell - 0.5) - 0.5) * cell / across;
    return 1.0 - min(min(away.x, away.y), 1.0);
}

void main() {
    vec3 eye = uFromView[3].xyz;
    // How far the ground is, m along the view. Negative: this pixel looks away from it.
    float far = -eye.y / v_Way.y;
    vec2 at   = eye.xz + v_Way.xz * far;
    vec2 across = max(fwidth(at), vec2(1e-6));
    float slack = fwidth(far);
    if (!(far > 0.0) || far > 1e7) discard;

    // The depth a mesh would have there. (Past the last plane drawn: just before the background.)
    float depth = min((uDepth.y / far - uDepth.x) * 0.5 + 0.5, 0.9999999);
    if (depth < 0.0) discard;
    if (uHasSceneDepth > 0.5) {
        // (A floor at the grid's own height does not hide it.)
        float there = texture(uSceneDepth, gl_FragCoord.xy / uViewSize).r;
        if (there < 1.0) {
            float nearest = uDepth.y / (there * 2.0 - 1.0 + uDepth.x);
            if (far > nearest * 1.002 + slack * 2.0) discard;
        }
    }
    gl_FragDepth = depth;

    // Cells grow by ten with the distance and the camera's height. The size on its way out fades.
    float level = max(0.0, log(max(across.x, across.y) * kCellPixels / uGridSize) / log(10.0));
    float cell  = uGridSize * pow(10.0, floor(level));
    float going = fract(level);
    float alpha = lines(at, across, cell) * 0.2 * (1.0 - going);
    alpha = max(alpha, lines(at, across, cell * 10.0) * mix(0.4, 0.2, going));
    alpha = max(alpha, lines(at, across, cell * 100.0) * 0.4);

    vec3 color = uGridColor;
    bool onXAxis = abs(at.y) < across.y;  // (as wide on the screen near and far)
    bool onZAxis = abs(at.x) < across.x;
    if (onXAxis || onZAxis) {
        color = onXAxis && onZAxis ? mix(uAxisXColor, uAxisZColor, 0.5) : onXAxis ? uAxisXColor : uAxisZColor;
        alpha = 0.8;
    }

    // At the horizon a pixel holds more than any line can show.
    alpha *= smoothstep(0.0, 0.03, abs(normalize(v_Way).y));
    if (alpha < 0.01) discard;
    FragColor = vec4(color, alpha);
}
