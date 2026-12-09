#version 450
// Frame generation (2x): the history for the next blend is the current game frame, drawn as it
// is (same bindings as the blend, so one descriptor set serves both passes).
layout(set = 0, binding = 0) uniform texture2D previous_image;
layout(set = 0, binding = 1) uniform texture2D current_image;
layout(set = 0, binding = 2) uniform sampler linear_clamp;

layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

void main() {
  out_color = texture(sampler2D(current_image, linear_clamp), in_uv);
}
