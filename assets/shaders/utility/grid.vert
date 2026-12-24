#version 330 core

// The whole screen: which way each pixel looks. The fragment shader finds the ground on it.
layout(location = 0) in vec2 a_Position;

uniform vec2 uLens;      // the projection's [0][0] and [1][1]
uniform mat4 uFromView;  // the camera in the world

out vec3 v_Way;  // one metre forward in the view's own space, turned to the world's

void main() {
    v_Way       = mat3(uFromView) * vec3(a_Position / uLens, -1.0);
    gl_Position = vec4(a_Position, 0.0, 1.0);
}
