#version 450
// The anti-aliased scene back into the game's render target.
layout(set = 0, binding = 2) uniform sampler2D resolved;
layout(location = 0) out vec4 result;
void main() { result = texelFetch(resolved, ivec2(gl_FragCoord.xy), 0); }
