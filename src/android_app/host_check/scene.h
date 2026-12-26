// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace orbit {
// Render a small, stationary binocular target at two metres. A moving moon
// distinguishes live frames from a frozen projection. No textures or assets.
constexpr char vertex[] = R"(#version 300 es
out vec2 uv;
void main() {
    uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}
)";

constexpr char fragment[] = R"(#version 300 es
precision highp float;
in vec2 uv;
out vec4 color;
uniform vec4 tangents;
uniform vec4 orientation;
uniform vec3 eye;
uniform float time;

float sphere(vec3 offset, vec3 ray, float radius) {
    float b = dot(offset, ray);
    float d = b*b - dot(offset, offset) + radius*radius;
    return d < 0.0 ? 100.0 : -b - sqrt(d);
}

void main() {
    vec3 v = normalize(vec3(mix(tangents.xy, tangents.zw, uv), -1.0));
    vec3 ray = v + 2.0 * cross(orientation.xyz, cross(orientation.xyz, v) + orientation.w * v);
    vec3 p = eye + vec3(0.0, 0.0, 2.0);
    vec3 axis = normalize(vec3(-0.39, 0.86, 0.33));
    vec3 light = normalize(vec3(-0.6, 0.7, 0.35));
    vec3 rgb = vec3(0.006, 0.011, 0.03) + vec3(0.02, 0.065, 0.09) * pow(max(-ray.z,0.0),20.0);
    float depth = sphere(p, ray, 0.365);
    if (depth < 100.0) {
        vec3 n = normalize(p + depth * ray);
        float bands = 0.85 + 0.08 * sin(dot(n,axis)*22.0) + 0.05 * sin(dot(n,axis)*49.0);
        float rim = pow(clamp(1.0 + dot(n,ray),0.0,1.0),3.0);
        rgb = vec3(.012,.078,.125) + vec3(.18,.78,.58)*bands*max(dot(n,light),0.0)
            + vec3(.22,.54,.48)*rim;
    }
    float plane = dot(ray,axis);
    if (abs(plane) > 0.001) {
        float d = -dot(axis,p) / plane;
        float r = length(p + d * ray);
        if (d > 0.0 && d < depth && ((r > 0.45 && r < 0.54) || (r > 0.556 && r < 0.58))) {
            rgb = vec3(1.0,.87,.62) * (.83 + .09*cos(r*340.0));
            depth = d;
        }
    }
    float angle = time * 0.78 + 0.2;
    vec3 moon = p - vec3(0.75*cos(angle), 0.28*sin(angle) + 0.23, 0.34*sin(angle));
    float d = sphere(moon, ray, 0.069);
    if (d < depth) {
        float fill = max(dot(normalize(moon + d*ray),light),0.0);
        rgb = vec3(1.0,.40,.12)*(.36 + .64*fill);
    }
    color = vec4(rgb,1.0);
}
)";
}  // namespace orbit
