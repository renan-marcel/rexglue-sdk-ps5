#version 450
// Full-screen triangle strip for the frame blend pass (4 vertices, no push constants). The
// texture coordinates map one to one onto the guest output images, so the blended frame keeps
// the orientation of its inputs.
layout(location = 0) out vec2 out_uv;

void main() {
  vec2 corner = vec2(float(gl_VertexIndex & 1), float((gl_VertexIndex >> 1) & 1));
  gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
  out_uv = corner;
}
