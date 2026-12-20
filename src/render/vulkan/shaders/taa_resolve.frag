#version 450
// Temporal anti-aliasing (src/render/vulkan/taa.h): this frame's jittered
// scene blended into the history, which is first moved to where the camera
// now sees it and then limited to the colours around the pixel.
layout(set = 0, binding = 0) uniform sampler2D scene;
layout(set = 0, binding = 1) uniform sampler2D depthBuffer;
layout(set = 0, binding = 2) uniform sampler2D history;  // linear, clamped
layout(set = 0, binding = 3) uniform Params {
  mat4 reproject[2];  // this frame's clip space to the last one's: world, sky
  vec4 area;          // the scene's viewport in the target: x, y, width, height
  vec4 oldArea;       // and the last frame's, in the history
  vec4 texel;         // 1 / width, 1 / height of the history
  vec4 jitter;        // x, y in pixels; the depth where the sky's range starts; history valid
} p;
layout(location = 0) out vec4 result;

const float kBlend = 0.1, kMovingBlend = 0.2;  // the new frame's share, still and moving
const float kGamma = 1.25;  // how far from the neighbourhood's mean history may be

vec3 ToYCoCg(vec3 c) {
  return vec3(dot(c, vec3(0.25, 0.5, 0.25)), dot(c, vec3(0.5, 0.0, -0.5)), dot(c, vec3(-0.25, 0.5, -0.25)));
}
vec3 FromYCoCg(vec3 c) {
  return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// Catmull-Rom in five linear fetches (the corners left out): a plain linear
// fetch would blur the history a little more every frame.
vec3 History(vec2 at) {
  at = clamp(at, p.oldArea.xy + 1.5, p.oldArea.xy + p.oldArea.zw - 1.5);
  vec2 c = floor(at - 0.5) + 0.5, f = at - c;
  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  vec2 w3 = f * f * (-0.5 + 0.5 * f);
  vec2 w12 = w1 + w2;
  vec2 t0 = (c - 1.0) * p.texel.xy, t12 = (c + w2 / w12) * p.texel.xy, t3 = (c + 2.0) * p.texel.xy;
  vec4 s = vec4(textureLod(history, vec2(t12.x, t12.y), 0.0).rgb, 1.0) * (w12.x * w12.y);
  s += vec4(textureLod(history, vec2(t12.x, t0.y), 0.0).rgb, 1.0) * (w12.x * w0.y);
  s += vec4(textureLod(history, vec2(t0.x, t12.y), 0.0).rgb, 1.0) * (w0.x * w12.y);
  s += vec4(textureLod(history, vec2(t3.x, t12.y), 0.0).rgb, 1.0) * (w3.x * w12.y);
  s += vec4(textureLod(history, vec2(t12.x, t3.y), 0.0).rgb, 1.0) * (w12.x * w3.y);
  return max(s.rgb / s.a, vec3(0.0));
}

void main() {
  ivec2 pixel = ivec2(gl_FragCoord.xy), first = ivec2(p.area.xy) + 1, last = ivec2(p.area.xy + p.area.zw) - 1;

  // The 3x3 neighbourhood: its colour statistics, the pixel's own colour
  // rebuilt from the samples around its centre, and the nearest surface
  // (an edge then moves with what is in front). The jitter can leave the
  // first row and column undrawn: they read the next ones.
  vec3 sum = vec3(0.0), squares = vec3(0.0), lowest = vec3(1e9), highest = vec3(-1e9), current = vec3(0.0);
  float weights = 0.0, nearest = 2.0;
  ivec2 front = ivec2(0);
  for (int y = -1; y <= 1; ++y)
    for (int x = -1; x <= 1; ++x) {
      ivec2 at = clamp(pixel + ivec2(x, y), first, last);
      vec3 c = ToYCoCg(texelFetch(scene, at, 0).rgb);
      sum += c;
      squares += c * c;
      lowest = min(lowest, c);
      highest = max(highest, c);
      vec2 d = vec2(x, y) - p.jitter.xy;  // the sample's distance from the pixel's centre
      float w = exp(-3.5 * dot(d, d));
      current += c * w;
      weights += w;
      float z = texelFetch(depthBuffer, at, 0).r;
      if (z < nearest) nearest = z, front = ivec2(x, y);
    }
  current /= weights;

  // Where that surface was on the last frame's screen. Direct3D's pixel
  // centres are half a pixel off (Tracker::SetViewport); the jitter is taken
  // out of both.
  vec2 at = gl_FragCoord.xy + vec2(front) - p.jitter.xy;
  bool sky = p.jitter.z < 1.0 && nearest >= p.jitter.z;
  float z = sky ? (nearest - p.jitter.z) / (1.0 - p.jitter.z) : nearest / p.jitter.z;
  vec2 ndc = (at - 0.5 - p.area.xy) / p.area.zw * vec2(2.0, -2.0) + vec2(-1.0, 1.0);
  vec4 clip = p.reproject[sky ? 1 : 0] * vec4(ndc, z, 1.0);
  vec2 before = (clip.xy / clip.w - vec2(-1.0, 1.0)) * vec2(0.5, -0.5) * p.oldArea.zw + 0.5 + p.oldArea.xy;
  vec2 from = before + (gl_FragCoord.xy - at) * p.oldArea.zw / p.area.zw;

  if (p.jitter.w == 0.0 || clip.w <= 0.0 || any(lessThan(from, p.oldArea.xy)) ||
      any(greaterThan(from, p.oldArea.xy + p.oldArea.zw))) {
    result = vec4(FromYCoCg(current), 1.0);
    return;
  }

  // History clipped towards the neighbourhood's mean: what was hidden, has
  // moved by itself or was lit differently goes.
  vec3 mean = sum / 9.0, deviation = sqrt(max(squares / 9.0 - mean * mean, vec3(0.0)));
  vec3 low = max(mean - kGamma * deviation, lowest), high = min(mean + kGamma * deviation, highest);
  vec3 centre = 0.5 * (low + high), extent = 0.5 * (high - low) + 1.0 / 1024.0;
  vec3 old = ToYCoCg(History(from));
  vec3 outside = abs((old - centre) / extent);
  float most = max(outside.x, max(outside.y, outside.z));
  if (most > 1.0) old = centre + (old - centre) / most;

  // Bright pixels count for less, so that a sparkle does not flicker.
  // Moving, the history is filtered anew each frame and loses detail with it:
  // less of it then.
  float share = mix(kBlend, kMovingBlend, clamp(length(before - at) * 0.5, 0.0, 1.0));
  float a = share / (1.0 + max(current.x, 0.0)), b = (1.0 - share) / (1.0 + max(old.x, 0.0));
  result = vec4(max(FromYCoCg((current * a + old * b) / (a + b)), vec3(0.0)), 1.0);
}
