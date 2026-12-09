#version 450
// Frame generation (2x, blend): the midpoint between the previous and the current game frame.
// Sampled from the guest output format (A2B10G10R10), written to a frame of the same format.
layout(set = 0, binding = 0) uniform texture2D previous_image;
layout(set = 0, binding = 1) uniform texture2D current_image;
layout(set = 0, binding = 2) uniform sampler linear_clamp;

layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

void main() {
  vec4 previous = texture(sampler2D(previous_image, linear_clamp), in_uv);
  vec4 current = texture(sampler2D(current_image, linear_clamp), in_uv);
  out_color = mix(previous, current, 0.5);
}
