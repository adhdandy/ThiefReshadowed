// DXT1 / DXT3 / DXT5 block compression and decompression (portable).
//
// The colour encoder fits the endpoints along the block's principal axis and
// refines them by least squares, in the manner of the common open DXT
// encoders; the alpha encoders are the exhaustive-index kind. Large mips are
// encoded on all cores.

#include "core/dxt.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "core/parallel.h"

namespace t3r::dxt {
namespace {

// --- colour ------------------------------------------------------------------

struct Rgb {
  float r, g, b;
};

uint16_t To565(const Rgb& c) {
  auto q = [](float v, int bits) {
    const int max = (1 << bits) - 1;
    return std::clamp(static_cast<int>(std::lround(v * max / 255.0f)), 0, max);
  };
  return static_cast<uint16_t>((q(c.r, 5) << 11) | (q(c.g, 6) << 5) | q(c.b, 5));
}

Rgb From565(uint16_t v) {
  const int r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
  return {static_cast<float>((r << 3) | (r >> 2)), static_cast<float>((g << 2) | (g >> 4)),
          static_cast<float>((b << 3) | (b >> 2))};
}

float Dist(const Rgb& a, const Rgb& b) {
  const float dr = a.r - b.r, dg = a.g - b.g, db = a.b - b.b;
  return dr * dr + dg * dg + db * db;
}

Rgb Mix(const Rgb& a, const Rgb& b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

// Palette of two 565 endpoints: four colours, or three and transparent.
void Palette(uint16_t c0, uint16_t c1, bool three, Rgb out[4]) {
  out[0] = From565(c0);
  out[1] = From565(c1);
  if (three) {
    out[2] = Mix(out[0], out[1], 0.5f);
    out[3] = {0, 0, 0};
  } else {
    out[2] = Mix(out[0], out[1], 1.0f / 3.0f);
    out[3] = Mix(out[0], out[1], 2.0f / 3.0f);
  }
}

// Indices for the used pixels; returns the total squared error.
float Assign(const Rgb px[16], const bool used[16], const Rgb pal[4], int choices, uint8_t idx[16]) {
  float err = 0;
  for (int i = 0; i < 16; ++i) {
    if (!used[i]) continue;
    int best = 0;
    float bestD = Dist(px[i], pal[0]);
    for (int k = 1; k < choices; ++k) {
      const float d = Dist(px[i], pal[k]);
      if (d < bestD) bestD = d, best = k;
    }
    idx[i] = static_cast<uint8_t>(best);
    err += bestD;
  }
  return err;
}

// Least-squares endpoints for the given indices (weights of endpoint 0).
bool Refit(const Rgb px[16], const bool used[16], const uint8_t idx[16], bool three, Rgb* e0, Rgb* e1) {
  static const float kW4[4] = {1.0f, 0.0f, 2.0f / 3.0f, 1.0f / 3.0f};
  static const float kW3[4] = {1.0f, 0.0f, 0.5f, 0.0f};
  const float* w = three ? kW3 : kW4;
  float aa = 0, bb = 0, ab = 0;
  Rgb ax{0, 0, 0}, bx{0, 0, 0};
  for (int i = 0; i < 16; ++i) {
    if (!used[i] || (three && idx[i] == 3)) continue;
    const float a = w[idx[i]], b = 1.0f - a;
    aa += a * a, bb += b * b, ab += a * b;
    ax.r += a * px[i].r, ax.g += a * px[i].g, ax.b += a * px[i].b;
    bx.r += b * px[i].r, bx.g += b * px[i].g, bx.b += b * px[i].b;
  }
  const float det = aa * bb - ab * ab;
  if (std::fabs(det) < 1e-6f) return false;
  const float inv = 1.0f / det;
  auto clamp = [](float v) { return std::clamp(v, 0.0f, 255.0f); };
  *e0 = {clamp((ax.r * bb - bx.r * ab) * inv), clamp((ax.g * bb - bx.g * ab) * inv),
         clamp((ax.b * bb - bx.b * ab) * inv)};
  *e1 = {clamp((bx.r * aa - ax.r * ab) * inv), clamp((bx.g * aa - ax.g * ab) * inv),
         clamp((bx.b * aa - ax.b * ab) * inv)};
  return true;
}

// One 8-byte colour block. `three`: DXT1 with transparent pixels (unused[]).
void EncodeColor(const Rgb px[16], const bool used[16], bool three, uint8_t out[8]) {
  int n = 0;
  Rgb mean{0, 0, 0};
  for (int i = 0; i < 16; ++i)
    if (used[i]) mean.r += px[i].r, mean.g += px[i].g, mean.b += px[i].b, ++n;
  uint16_t c0 = 0, c1 = 0;
  uint8_t idx[16] = {};
  if (n == 0) {
    // All transparent (three-colour mode): index 3 everywhere.
    c0 = 0, c1 = 0xFFFF;
    std::fill(idx, idx + 16, uint8_t{3});
  } else {
    mean.r /= n, mean.g /= n, mean.b /= n;
    // Principal axis of the colours: power iteration on the covariance.
    float cov[6] = {};
    for (int i = 0; i < 16; ++i) {
      if (!used[i]) continue;
      const float r = px[i].r - mean.r, g = px[i].g - mean.g, b = px[i].b - mean.b;
      cov[0] += r * r, cov[1] += r * g, cov[2] += r * b, cov[3] += g * g, cov[4] += g * b, cov[5] += b * b;
    }
    float v[3] = {1, 1, 1};
    for (int it = 0; it < 8; ++it) {
      const float x = cov[0] * v[0] + cov[1] * v[1] + cov[2] * v[2];
      const float y = cov[1] * v[0] + cov[3] * v[1] + cov[4] * v[2];
      const float z = cov[2] * v[0] + cov[4] * v[1] + cov[5] * v[2];
      const float m = std::max({std::fabs(x), std::fabs(y), std::fabs(z)});
      if (m < 1e-6f) break;
      v[0] = x / m, v[1] = y / m, v[2] = z / m;
    }
    // Endpoints: the pixels furthest along the axis either way.
    float lo = 1e30f, hi = -1e30f;
    Rgb e0 = mean, e1 = mean;
    for (int i = 0; i < 16; ++i) {
      if (!used[i]) continue;
      const float d = px[i].r * v[0] + px[i].g * v[1] + px[i].b * v[2];
      if (d < lo) lo = d, e1 = px[i];
      if (d > hi) hi = d, e0 = px[i];
    }
    const int choices = three ? 3 : 4;
    Rgb pal[4];
    float bestErr = 1e30f;
    for (int pass = 0; pass < 3; ++pass) {
      uint16_t a = To565(e0), b = To565(e1);
      if (three ? a > b : a < b) std::swap(a, b);
      Palette(a, b, three, pal);
      uint8_t cand[16] = {};
      const float err = (a == b && !three) ? (Palette(a, a, false, pal), Assign(px, used, pal, 1, cand))
                                           : Assign(px, used, pal, choices, cand);
      if (err < bestErr) {
        bestErr = err, c0 = a, c1 = b;
        std::memcpy(idx, cand, 16);
      }
      if (err == 0 || !Refit(px, used, cand, three, &e0, &e1)) break;
    }
    if (three)
      for (int i = 0; i < 16; ++i)
        if (!used[i]) idx[i] = 3;
  }
  uint32_t bits = 0;
  for (int i = 0; i < 16; ++i) bits |= static_cast<uint32_t>(idx[i] & 3) << (2 * i);
  std::memcpy(out, &c0, 2);
  std::memcpy(out + 2, &c1, 2);
  std::memcpy(out + 4, &bits, 4);
}

// --- alpha -------------------------------------------------------------------

void EncodeAlpha3(const uint8_t a[16], uint8_t out[8]) {
  uint64_t bits = 0;
  for (int i = 0; i < 16; ++i) bits |= static_cast<uint64_t>((a[i] * 15 + 127) / 255) << (4 * i);
  std::memcpy(out, &bits, 8);
}

void EncodeAlpha5(const uint8_t a[16], uint8_t out[8]) {
  const uint8_t hi = *std::max_element(a, a + 16), lo = *std::min_element(a, a + 16);
  out[0] = hi;
  out[1] = lo;
  uint64_t bits = 0;
  if (hi != lo) {
    int val[8] = {hi, lo};
    for (int k = 2; k < 8; ++k) val[k] = ((8 - k) * hi + (k - 1) * lo + 3) / 7;
    for (int i = 0; i < 16; ++i) {
      int best = 0, bestD = 1 << 30;
      for (int k = 0; k < 8; ++k) {
        const int d = std::abs(a[i] - val[k]);
        if (d < bestD) bestD = d, best = k;
      }
      bits |= static_cast<uint64_t>(best) << (3 * i);
    }
  }
  for (int i = 0; i < 6; ++i) out[2 + i] = static_cast<uint8_t>(bits >> (8 * i));
}

// --- surfaces ----------------------------------------------------------------

}  // namespace

// Block rows are independent: a large mip's rows are shared out over the
// cores. Small mips, most of them, are not worth handing out.
void Compress(const uint8_t* src, int srcPitch, bool hasAlpha, unsigned w, unsigned h, uint32_t format,
              uint8_t* dst, int dstPitch) {
  const int blockBytes = format == kDXT1 ? 8 : 16;
  const unsigned blockRows = (h + 3) / 4, blocksPerRow = (w + 3) / 4;
  auto encodeRow = [&](size_t blockRow) {
    const unsigned by = static_cast<unsigned>(blockRow) * 4;
    uint8_t* row = dst + (by / 4) * dstPitch;
    for (unsigned bx = 0; bx < w; bx += 4) {
      Rgb px[16];
      uint8_t alpha[16];
      bool used[16];
      bool transparent = false;
      for (int i = 0; i < 16; ++i) {
        // Blocks past the edge of a small mip repeat its last row / column.
        const unsigned x = std::min(bx + (i & 3), w - 1), y = std::min(by + (i >> 2), h - 1);
        const uint8_t* p = src + y * srcPitch + x * 4;  // B, G, R, A
        px[i] = {static_cast<float>(p[2]), static_cast<float>(p[1]), static_cast<float>(p[0])};
        alpha[i] = hasAlpha ? p[3] : 255;
        used[i] = !(format == kDXT1 && alpha[i] < 128);
        transparent |= !used[i];
      }
      uint8_t* out = row + (bx / 4) * blockBytes;
      if (format == kDXT1) {
        EncodeColor(px, used, transparent, out);
      } else {
        if (format == kDXT3) EncodeAlpha3(alpha, out);
        else EncodeAlpha5(alpha, out);
        for (bool& u : used) u = true;
        EncodeColor(px, used, false, out + 8);
      }
    }
  };
  if (blockRows * blocksPerRow >= 1024)
    ParallelFor(blockRows, encodeRow);
  else
    for (size_t r = 0; r < blockRows; ++r) encodeRow(r);
}

namespace {

// --- decoding -------------------------------------------------------------

// One block to 16 B, G, R, A texels.
void DecodeBlock(const uint8_t* in, uint32_t format, uint8_t out[16][4]) {
  const uint8_t* colour = format == kDXT1 ? in : in + 8;
  uint16_t c0, c1;
  uint32_t bits;
  std::memcpy(&c0, colour, 2);
  std::memcpy(&c1, colour + 2, 2);
  std::memcpy(&bits, colour + 4, 4);
  Rgb pal[4];
  const bool three = format == kDXT1 && c0 <= c1;
  Palette(c0, c1, three, pal);
  for (int i = 0; i < 16; ++i) {
    const int k = (bits >> (2 * i)) & 3;
    out[i][0] = static_cast<uint8_t>(pal[k].b + 0.5f);
    out[i][1] = static_cast<uint8_t>(pal[k].g + 0.5f);
    out[i][2] = static_cast<uint8_t>(pal[k].r + 0.5f);
    out[i][3] = three && k == 3 ? 0 : 255;
  }
  if (format == kDXT3) {
    uint64_t a;
    std::memcpy(&a, in, 8);
    for (int i = 0; i < 16; ++i) out[i][3] = static_cast<uint8_t>(((a >> (4 * i)) & 15) * 17);
  } else if (format == kDXT5) {
    const int a0 = in[0], a1 = in[1];
    int val[8] = {a0, a1};
    if (a0 > a1) {
      for (int k = 2; k < 8; ++k) val[k] = ((8 - k) * a0 + (k - 1) * a1 + 3) / 7;
    } else {
      for (int k = 2; k < 6; ++k) val[k] = ((6 - k) * a0 + (k - 1) * a1 + 2) / 5;
      val[6] = 0, val[7] = 255;
    }
    uint64_t a = 0;
    for (int i = 0; i < 6; ++i) a |= static_cast<uint64_t>(in[2 + i]) << (8 * i);
    for (int i = 0; i < 16; ++i) out[i][3] = static_cast<uint8_t>(val[(a >> (3 * i)) & 7]);
  }
}

}  // namespace

void Decompress(const uint8_t* src, int srcPitch, uint32_t format, unsigned w, unsigned h, bool keepAlpha,
                uint8_t* dst, int dstPitch) {
  const int blockBytes = format == kDXT1 ? 8 : 16;
  for (unsigned by = 0; by < h; by += 4) {
    const uint8_t* row = src + (by / 4) * srcPitch;
    for (unsigned bx = 0; bx < w; bx += 4) {
      uint8_t texels[16][4];
      DecodeBlock(row + (bx / 4) * blockBytes, format, texels);
      for (int i = 0; i < 16; ++i) {
        const unsigned x = bx + (i & 3), y = by + (i >> 2);
        if (x >= w || y >= h) continue;
        uint8_t* p = dst + y * dstPitch + x * 4;
        std::memcpy(p, texels[i], 4);
        if (!keepAlpha) p[3] = 255;
      }
    }
  }
}

}  // namespace t3r::dxt
