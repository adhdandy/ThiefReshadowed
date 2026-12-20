#pragma once
// DXT1 / DXT3 / DXT5 block compression (portable).
#include <cstdint>

namespace t3r::dxt {

// Formats are the D3D FourCC codes.
constexpr uint32_t FourCC(char a, char b, char c, char d) {
  return static_cast<uint32_t>(a) | (static_cast<uint32_t>(b) << 8) | (static_cast<uint32_t>(c) << 16) |
         (static_cast<uint32_t>(d) << 24);
}
constexpr uint32_t kDXT1 = FourCC('D', 'X', 'T', '1');
constexpr uint32_t kDXT3 = FourCC('D', 'X', 'T', '3');
constexpr uint32_t kDXT5 = FourCC('D', 'X', 'T', '5');

// Texels are B, G, R, A bytes (D3D's A8R8G8B8 / X8R8G8B8). Without alpha,
// every texel counts as opaque.
void Compress(const uint8_t* src, int srcPitch, bool hasAlpha, unsigned w, unsigned h, uint32_t format,
              uint8_t* dst, int dstPitch);
// keepAlpha false writes alpha 255 (X8R8G8B8).
void Decompress(const uint8_t* src, int srcPitch, uint32_t format, unsigned w, unsigned h, bool keepAlpha,
                uint8_t* dst, int dstPitch);

}  // namespace t3r::dxt
