#version 330 core

in vec3 v_WorldPos;
out vec4 FragColor;

uniform float uGridSize;      // Size of one grid cell
uniform float uGridFade;      // Distance at which grid starts to fade
uniform vec3 uGridColor;      // Color of grid lines
uniform vec3 uAxisXColor;     // Color of X axis (red by default)
uniform vec3 uAxisZColor;     // Color of Z axis (blue by default)
uniform sampler2D uSceneDepth;  // What hides the grid, when it is drawn over a finished picture
uniform float uHasSceneDepth;
uniform vec2 uViewSize;

float getGrid(vec2 coord, float size) {
    vec2 grid = abs(fract(coord / size - 0.5) - 0.5) / fwidth(coord / size);
    return 1.0 - min(min(grid.x, grid.y), 1.0);
}

void main() {
    if (uHasSceneDepth > 0.5) {
        // (A floor at the grid's own height does not hide it.)
        float nearest = texture(uSceneDepth, gl_FragCoord.xy / uViewSize).r;
        if (gl_FragCoord.z > nearest + 2.0 * fwidth(gl_FragCoord.z) + 1e-6) discard;
    }

    // Calculate distance from camera for fading
    float distFromCenter = length(v_WorldPos.xz);
    float fade = 1.0 - smoothstep(uGridFade * 0.5, uGridFade, distFromCenter);
    
    // Main grid
    float grid = getGrid(v_WorldPos.xz, uGridSize);
    
    // Thicker lines every 10 cells
    float grid10 = getGrid(v_WorldPos.xz, uGridSize * 10.0);
    grid = max(grid * 0.3, grid10 * 0.6);
    
    // Calculate axis lines (thicker)
    vec2 axisLineWidth = fwidth(v_WorldPos.xz);  // (as wide on the screen near and far)
    bool onXAxis = abs(v_WorldPos.z) < axisLineWidth.y;
    bool onZAxis = abs(v_WorldPos.x) < axisLineWidth.x;
    
    vec3 color = uGridColor;
    float alpha = grid * 0.5;
    
    // Color the axes
    if (onXAxis && !onZAxis) {
        color = uAxisXColor;
        alpha = 0.8;
    } else if (onZAxis && !onXAxis) {
        color = uAxisZColor;
        alpha = 0.8;
    } else if (onXAxis && onZAxis) {
        // Origin - blend colors
        color = mix(uAxisXColor, uAxisZColor, 0.5);
        alpha = 0.9;
    }
    
    // Apply fade
    alpha *= fade;
    
    // Discard nearly transparent fragments for performance
    if (alpha < 0.01) discard;
    
    FragColor = vec4(color, alpha);
}
