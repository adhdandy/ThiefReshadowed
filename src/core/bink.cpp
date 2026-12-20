// Bink 1 video and Bink audio decoding (bink.h). Ported from FFmpeg n7.1
// (LGPL 2.1 or later): libavformat/bink.c, libavcodec/bink.c, binkdsp.c,
// binkaudio.c and the DCT-III/RDFT/FFT of libavutil/tx_template.c. The data
// tables are in bink_tables.h.
#include "core/bink.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstring>

#include "core/bink_tables.h"

namespace t3r::bink {
namespace {

using namespace tables;

uint32_t Le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

// --- bits, least significant first ---------------------------------------------
class Bits {
 public:
  Bits(const uint8_t* data, size_t size) : bytes_(size + 16, 0), size_(static_cast<int64_t>(size) * 8) {
    if (size) std::memcpy(bytes_.data(), data, size);
  }
  uint32_t Get(int n) {
    if (n <= 0) return 0;
    const uint32_t v = Peek(n);
    pos_ += n;
    return v;
  }
  uint32_t Peek(int n) const {
    if (pos_ >= size_) return 0;
    uint64_t w;
    std::memcpy(&w, bytes_.data() + (pos_ >> 3), 8);
    w >>= pos_ & 7;
    return static_cast<uint32_t>(n >= 32 ? w : w & ((uint64_t{1} << n) - 1));
  }
  bool Bit() { return Get(1) != 0; }
  void Skip(int64_t n) { pos_ += n; }
  int64_t count() const { return pos_; }
  int64_t left() const { return size_ - pos_; }
  void Align32() {
    if (pos_ & 31) pos_ += 32 - (pos_ & 31);
  }

 private:
  std::vector<uint8_t> bytes_;  // padded, so reads near the end stay inside
  int64_t size_;
  int64_t pos_ = 0;
};

// --- the 16 Huffman trees -------------------------------------------------------------
struct VlcTables {
  struct Entry {
    uint8_t sym, len;
  };
  std::array<std::vector<Entry>, 16> table;
  std::array<int, 16> bits{};
  VlcTables() {
    for (int t = 0; t < 16; ++t) {
      const int max = bink_tree_lens[t][15];
      bits[t] = max;
      table[t].assign(size_t{1} << max, {0, 1});
      for (int s = 0; s < 16; ++s) {
        const int len = bink_tree_lens[t][s];
        for (uint32_t ext = 0; ext < (1u << (max - len)); ++ext)
          table[t][bink_tree_bits[t][s] | ext << len] = {static_cast<uint8_t>(s), static_cast<uint8_t>(len)};
      }
    }
  }
};
const VlcTables& Vlc() {
  static const VlcTables v;
  return v;
}

struct Tree {
  int vlc = 0;
  uint8_t syms[16] = {};
};
int Huff(Bits& gb, const Tree& tree) {
  const VlcTables& v = Vlc();
  const VlcTables::Entry e = v.table[tree.vlc][gb.Peek(v.bits[tree.vlc])];
  gb.Skip(e.len);
  return tree.syms[e.sym];
}

// --- the video decoder ------------------------------------------------------------------
enum Sources { kBlockTypes, kSubBlockTypes, kColors, kPattern, kXOff, kYOff, kIntraDc, kInterDc, kRun, kSources };
enum BlockTypes { kSkip, kScaled, kMotion, kRunBlock, kResidue, kIntra, kFill, kInter, kPatternBlock, kRaw };

struct Bundle {
  int len = 0;
  Tree tree;
  uint8_t* data = nullptr;
  uint8_t* end = nullptr;
  uint8_t* dec = nullptr;  // null: no more values this plane
  uint8_t* ptr = nullptr;
};

int Log2(uint32_t v) {
  int n = 0;
  while (v >>= 1) ++n;
  return n;
}

constexpr int kA1 = 2896, kA2 = 2217, kA3 = 3784, kA4 = -5352;
inline int Mul(int x, int y) { return static_cast<int>(static_cast<unsigned>(x) * static_cast<unsigned>(y)) >> 11; }
inline void Idct8(const int s[8], int o[8]) {
  const int a0 = s[0] + s[4], a1 = s[0] - s[4], a2 = s[2] + s[6], a3 = Mul(kA1, s[2] - s[6]);
  const int a4 = s[5] + s[3], a5 = s[5] - s[3], a6 = s[1] + s[7], a7 = s[1] - s[7];
  const int b0 = a4 + a6, b1 = Mul(kA3, a5 + a7), b2 = Mul(kA4, a5) - b0 + b1, b3 = Mul(kA1, a6 - a4) - b2,
            b4 = Mul(kA2, a7) + b3 - b1;
  o[0] = a0 + a2 + b0;
  o[1] = a1 + a3 - a2 + b2;
  o[2] = a1 - a3 + a2 + b3;
  o[3] = a0 - a2 - b4;
  o[4] = a0 - a2 + b4;
  o[5] = a1 - a3 + a2 - b3;
  o[6] = a1 + a3 - a2 - b2;
  o[7] = a0 + a2 - b0;
}
// Columns, then rows with rounding: out[row * 8 + col].
void Idct(const int32_t* block, int out[64]) {
  int temp[64];
  for (int i = 0; i < 8; ++i) {
    int s[8], o[8];
    for (int k = 0; k < 8; ++k) s[k] = block[i + 8 * k];
    if (!(s[1] | s[2] | s[3] | s[4] | s[5] | s[6] | s[7])) {
      for (int k = 0; k < 8; ++k) temp[i + 8 * k] = s[0];
    } else {
      Idct8(s, o);
      for (int k = 0; k < 8; ++k) temp[i + 8 * k] = o[k];
    }
  }
  for (int i = 0; i < 8; ++i) {
    int o[8];
    Idct8(&temp[8 * i], o);
    for (int k = 0; k < 8; ++k) out[8 * i + k] = (o[k] + 0x7F) >> 8;
  }
}
void IdctPut(uint8_t* dst, int stride, const int32_t* block) {
  int out[64];
  Idct(block, out);
  for (int i = 0; i < 8; ++i)
    for (int j = 0; j < 8; ++j) dst[i * stride + j] = static_cast<uint8_t>(out[8 * i + j]);
}
void IdctAdd(uint8_t* dst, int stride, const int32_t* block) {
  int out[64];
  Idct(block, out);
  for (int i = 0; i < 8; ++i)
    for (int j = 0; j < 8; ++j) dst[i * stride + j] = static_cast<uint8_t>(dst[i * stride + j] + out[8 * i + j]);
}
void ScaleBlock(const uint8_t src[64], uint8_t* dst, int stride) {
  for (int j = 0; j < 8; ++j)
    for (int i = 0; i < 8; ++i) {
      const uint8_t v = src[8 * j + i];
      uint8_t* p = dst + 2 * j * stride + 2 * i;
      p[0] = p[1] = p[stride] = p[stride + 1] = v;
    }
}
void AddPixels8(uint8_t* dst, const int16_t* block, int stride) {
  for (int i = 0; i < 8; ++i)
    for (int j = 0; j < 8; ++j) dst[i * stride + j] = static_cast<uint8_t>(dst[i * stride + j] + block[8 * i + j]);
}
void Fill(uint8_t* dst, int v, int stride, int size) {
  for (int i = 0; i < size; ++i) std::memset(dst + i * stride, v, size);
}
void Copy8(uint8_t* dst, const uint8_t* src, int stride) {
  uint8_t tmp[64];
  for (int i = 0; i < 8; ++i) std::memcpy(tmp + 8 * i, src + i * stride, 8);
  for (int i = 0; i < 8; ++i) std::memcpy(dst + i * stride, tmp + 8 * i, 8);
}

}  // namespace

struct Video::Impl {
  Info info;
  int version;
  bool alpha, swapPlanes;
  // Planes 0 Y, 1 U, 2 V, 3 A; two frames (current and previous).
  struct Plane {
    std::vector<uint8_t> pixels;
    int stride = 0;
  };
  Plane frames[2][4];
  int cur = 0;
  bool hasLast = false;
  std::vector<uint8_t> bundleMemory;
  Bundle bundle[kSources];
  Tree colHigh[16];
  int colLast = 0;

  explicit Impl(const Info& i) : info(i) {
    version = info.revision;
    alpha = info.videoFlags & 0x00100000;
    swapPlanes = version >= 'h';
    const int bw = (info.width + 7) >> 3, bh = (info.height + 7) >> 3;
    // Whole 16x16 blocks may be written at the right and bottom edges.
    for (auto& f : frames)
      for (int p = 0; p < 4; ++p) {
        const bool chroma = p == 1 || p == 2;
        const int w = chroma ? ((info.width + 15) >> 4) * 8 : bw * 8;
        const int h = chroma ? ((info.height + 15) >> 4) * 8 : bh * 8;
        f[p].stride = ((w + 15) & ~15) + 16;
        f[p].pixels.assign(static_cast<size_t>(f[p].stride) * (((h + 15) & ~15) + 16), p == 3 ? 255 : (chroma ? 128 : 0));
      }
    const size_t blocks = static_cast<size_t>(bw) * bh;
    bundleMemory.assign(blocks * 64 * kSources, 0);
    for (int i = 0; i < kSources; ++i) {
      bundle[i].data = bundleMemory.data() + blocks * 64 * i;
      bundle[i].end = bundle[i].data + blocks * 64;
    }
  }

  void InitLengths(int width, int bw) {
    width = (width + 7) & ~7;
    bundle[kBlockTypes].len = Log2((width >> 3) + 511) + 1;
    bundle[kSubBlockTypes].len = Log2((width >> 4) + 511) + 1;
    bundle[kColors].len = Log2(bw * 64 + 511) + 1;
    bundle[kIntraDc].len = bundle[kInterDc].len = bundle[kXOff].len = bundle[kYOff].len = Log2((width >> 3) + 511) + 1;
    bundle[kPattern].len = Log2((bw << 3) + 511) + 1;
    bundle[kRun].len = Log2(bw * 48 + 511) + 1;
  }

  static void Merge(Bits& gb, uint8_t* dst, const uint8_t* src, int size) {
    const uint8_t* src2 = src + size;
    int size2 = size;
    do {
      if (!gb.Bit()) {
        *dst++ = *src++;
        --size;
      } else {
        *dst++ = *src2++;
        --size2;
      }
    } while (size && size2);
    while (size--) *dst++ = *src++;
    while (size2--) *dst++ = *src2++;
  }
  static bool ReadTree(Bits& gb, Tree* tree) {
    if (gb.left() < 4) return false;
    tree->vlc = static_cast<int>(gb.Get(4));
    if (!tree->vlc) {
      for (int i = 0; i < 16; ++i) tree->syms[i] = static_cast<uint8_t>(i);
      return true;
    }
    if (gb.Bit()) {
      uint8_t seen[16] = {};
      int len = static_cast<int>(gb.Get(3));
      for (int i = 0; i <= len; ++i) {
        tree->syms[i] = static_cast<uint8_t>(gb.Get(4));
        seen[tree->syms[i]] = 1;
      }
      for (int i = 0; i < 16 && len < 15; ++i)
        if (!seen[i]) tree->syms[++len] = static_cast<uint8_t>(i);
    } else {
      uint8_t a[16], b[16], *in = a, *out = b;
      const int len = static_cast<int>(gb.Get(2));
      for (int i = 0; i < 16; ++i) in[i] = static_cast<uint8_t>(i);
      for (int i = 0; i <= len; ++i) {
        const int size = 1 << i;
        for (int t = 0; t < 16; t += size << 1) Merge(gb, out + t, in + t, size);
        std::swap(in, out);
      }
      std::memcpy(tree->syms, in, 16);
    }
    return true;
  }
  bool ReadBundle(Bits& gb, int n) {
    if (n == kColors) {
      for (Tree& t : colHigh)
        if (!ReadTree(gb, &t)) return false;
      colLast = 0;
    }
    if (n != kIntraDc && n != kInterDc && !ReadTree(gb, &bundle[n].tree)) return false;
    bundle[n].dec = bundle[n].ptr = bundle[n].data;
    return true;
  }

  // Number of values to decode next, 0 when the bundle needs none now.
  static int Count(Bits& gb, Bundle& b) {
    if (!b.dec || b.dec > b.ptr) return 0;
    const int t = static_cast<int>(gb.Get(b.len));
    if (!t) b.dec = nullptr;
    return t;
  }
  bool ReadRuns(Bits& gb, Bundle& b) {
    const int t = Count(gb, b);
    if (!t) return true;
    if (b.dec + t > b.end || gb.left() < 1) return false;
    if (gb.Bit()) {
      std::memset(b.dec, static_cast<int>(gb.Get(4)), t);
      b.dec += t;
    } else {
      for (uint8_t* end = b.dec + t; b.dec < end;) *b.dec++ = static_cast<uint8_t>(Huff(gb, b.tree));
    }
    return true;
  }
  bool ReadMotion(Bits& gb, Bundle& b) {
    const int t = Count(gb, b);
    if (!t) return true;
    if (b.dec + t > b.end || gb.left() < 1) return false;
    auto sign = [&](int v) { return v && gb.Bit() ? -v : v; };
    if (gb.Bit()) {
      std::memset(b.dec, sign(static_cast<int>(gb.Get(4))), t);
      b.dec += t;
    } else {
      for (uint8_t* end = b.dec + t; b.dec < end;) *b.dec++ = static_cast<uint8_t>(sign(Huff(gb, b.tree)));
    }
    return true;
  }
  bool ReadBlockTypes(Bits& gb, Bundle& b) {
    static constexpr uint8_t kRleLens[4] = {4, 8, 12, 32};
    if (!b.dec || b.dec > b.ptr) return true;
    int t = static_cast<int>(gb.Get(b.len));
    if (t && version == 'k') t ^= 0xBB;
    if (!t) {
      b.dec = nullptr;
      return true;
    }
    uint8_t* end = b.dec + t;
    if (end > b.end || gb.left() < 1) return false;
    if (gb.Bit()) {
      std::memset(b.dec, static_cast<int>(gb.Get(4)), t);
      b.dec += t;
    } else {
      int last = 0;
      while (b.dec < end) {
        const int v = Huff(gb, b.tree);
        if (v < 12) {
          last = v;
          *b.dec++ = static_cast<uint8_t>(v);
        } else {
          const int run = kRleLens[v - 12];
          if (end - b.dec < run) return false;
          std::memset(b.dec, last, run);
          b.dec += run;
        }
      }
    }
    return true;
  }
  bool ReadPatterns(Bits& gb, Bundle& b) {
    const int t = Count(gb, b);
    if (!t) return true;
    if (b.dec + t > b.end) return false;
    for (uint8_t* end = b.dec + t; b.dec < end;) {
      if (gb.left() < 2) return false;
      int v = Huff(gb, b.tree);
      v |= Huff(gb, b.tree) << 4;
      *b.dec++ = static_cast<uint8_t>(v);
    }
    return true;
  }
  int Color(Bits& gb, Bundle& b) {
    colLast = Huff(gb, colHigh[colLast]);
    int v = colLast << 4 | Huff(gb, b.tree);
    if (version < 'i') {
      const int sign = static_cast<int8_t>(v) >> 7;
      v = ((v & 0x7F) ^ sign) - sign;
      v += 0x80;
    }
    return v;
  }
  bool ReadColors(Bits& gb, Bundle& b) {
    const int t = Count(gb, b);
    if (!t) return true;
    if (b.dec + t > b.end || gb.left() < 1) return false;
    if (gb.Bit()) {
      std::memset(b.dec, Color(gb, b), t);
      b.dec += t;
    } else {
      for (uint8_t* end = b.dec + t; b.dec < end;) {
        if (gb.left() < 2) return false;
        *b.dec++ = static_cast<uint8_t>(Color(gb, b));
      }
    }
    return true;
  }
  static void Put16(uint8_t*& p, int v) {
    const int16_t s = static_cast<int16_t>(v);
    std::memcpy(p, &s, 2);
    p += 2;
  }
  bool ReadDcs(Bits& gb, Bundle& b, bool hasSign) {
    constexpr int kStartBits = 11;
    int len = Count(gb, b);
    if (!len) return true;
    if (gb.left() < kStartBits - hasSign) return false;
    int v = static_cast<int>(gb.Get(kStartBits - hasSign));
    if (v && hasSign && gb.Bit()) v = -v;
    if (b.end - b.dec < 2) return false;
    Put16(b.dec, v);
    --len;
    for (int i = 0; i < len; i += 8) {
      const int len2 = std::min(len - i, 8);
      if (b.end - b.dec < 2 * len2) return false;
      const int bsize = static_cast<int>(gb.Get(4));
      for (int j = 0; j < len2; ++j) {
        if (bsize) {
          int v2 = static_cast<int>(gb.Get(bsize));
          if (v2 && gb.Bit()) v2 = -v2;
          v += v2;
          if (v < -32768 || v > 32767) return false;
        }
        Put16(b.dec, v);
      }
    }
    return true;
  }
  int Value(int n) {
    Bundle& b = bundle[n];
    if (n == kIntraDc || n == kInterDc) {
      if (b.ptr + 2 > b.end) return 0;
      int16_t v;
      std::memcpy(&v, b.ptr, 2);
      b.ptr += 2;
      return v;
    }
    if (b.ptr >= b.end) return 0;
    const uint8_t v = *b.ptr++;
    return n == kXOff || n == kYOff ? static_cast<int8_t>(v) : v;
  }

  // Returns the quantiser index, or -1.
  static int ReadDctCoeffs(Bits& gb, int32_t block[64], int* coefCount, int coefIdx[64]) {
    int coefList[128], modeList[128];
    int listStart = 64, listEnd = 64, count = 0;
    if (gb.left() < 4) return -1;
    auto add = [&](int coef, int mode) { coefList[listEnd] = coef, modeList[listEnd++] = mode; };
    add(4, 0), add(24, 0), add(44, 0), add(1, 3), add(2, 3), add(3, 3);
    auto value = [&](int bits) {
      if (!bits) return 1 - (static_cast<int>(gb.Get(1)) << 1);
      int t = static_cast<int>(gb.Get(bits)) | 1 << bits;
      return gb.Bit() ? -t : t;
    };
    for (int bits = static_cast<int>(gb.Get(4)) - 1; bits >= 0; --bits) {
      int pos = listStart;
      while (pos < listEnd) {
        if (!(modeList[pos] | coefList[pos]) || !gb.Bit()) {
          ++pos;
          continue;
        }
        int ccoef = coefList[pos];
        const int mode = modeList[pos];
        switch (mode) {
          case 0:
          case 2:
            if (mode == 0) {
              coefList[pos] = ccoef + 4;
              modeList[pos] = 1;
            } else {
              coefList[pos] = 0;
              modeList[pos++] = 0;
            }
            for (int i = 0; i < 4; ++i, ++ccoef) {
              if (gb.Bit()) {
                coefList[--listStart] = ccoef;
                modeList[listStart] = 3;
              } else {
                block[bink_scan[ccoef]] = value(bits);
                coefIdx[count++] = ccoef;
              }
            }
            break;
          case 1:
            modeList[pos] = 2;
            for (int i = 0; i < 3; ++i) {
              ccoef += 4;
              add(ccoef, 2);
            }
            break;
          case 3:
            block[bink_scan[ccoef]] = value(bits);
            coefIdx[count++] = ccoef;
            coefList[pos] = 0;
            modeList[pos++] = 0;
            break;
        }
      }
    }
    *coefCount = count;
    return static_cast<int>(gb.Get(4));
  }
  static void Unquantize(int32_t block[64], const int32_t quant[64], int count, const int idx[64]) {
    auto q = [](int32_t v, int32_t m) {
      return static_cast<int32_t>(static_cast<uint32_t>(v) * static_cast<uint32_t>(m)) >> 11;
    };
    block[0] = q(block[0], quant[0]);
    for (int i = 0; i < count; ++i) block[bink_scan[idx[i]]] = q(block[bink_scan[idx[i]]], quant[idx[i]]);
  }
  static void ReadResidue(Bits& gb, int16_t block[64], int masks) {
    int coefList[128], modeList[128], nz[64];
    int listStart = 64, listEnd = 64, nzCount = 0;
    auto add = [&](int coef, int mode) { coefList[listEnd] = coef, modeList[listEnd++] = mode; };
    add(4, 0), add(24, 0), add(44, 0), add(0, 2);
    for (int mask = 1 << gb.Get(3); mask; mask >>= 1) {
      for (int i = 0; i < nzCount; ++i) {
        if (!gb.Bit()) continue;
        block[nz[i]] = static_cast<int16_t>(block[nz[i]] < 0 ? block[nz[i]] - mask : block[nz[i]] + mask);
        if (--masks < 0) return;
      }
      int pos = listStart;
      while (pos < listEnd) {
        if (!(coefList[pos] | modeList[pos]) || !gb.Bit()) {
          ++pos;
          continue;
        }
        int ccoef = coefList[pos];
        const int mode = modeList[pos];
        switch (mode) {
          case 0:
          case 2:
            if (mode == 0) {
              coefList[pos] = ccoef + 4;
              modeList[pos] = 1;
            } else {
              coefList[pos] = 0;
              modeList[pos++] = 0;
            }
            for (int i = 0; i < 4; ++i, ++ccoef) {
              if (gb.Bit()) {
                coefList[--listStart] = ccoef;
                modeList[listStart] = 3;
              } else {
                nz[nzCount++] = bink_scan[ccoef];
                block[bink_scan[ccoef]] = static_cast<int16_t>(gb.Bit() ? -mask : mask);
                if (--masks < 0) return;
              }
            }
            break;
          case 1:
            modeList[pos] = 2;
            for (int i = 0; i < 3; ++i) {
              ccoef += 4;
              add(ccoef, 2);
            }
            break;
          case 3:
            nz[nzCount++] = bink_scan[ccoef];
            block[bink_scan[ccoef]] = static_cast<int16_t>(gb.Bit() ? -mask : mask);
            coefList[pos] = 0;
            modeList[pos++] = 0;
            if (--masks < 0) return;
            break;
        }
      }
    }
  }

  bool DecodePlane(Bits& gb, int p, bool chroma) {
    Plane& plane = frames[cur][p];
    const Plane& last = frames[cur ^ 1][p];
    const int stride = plane.stride;
    const int bw = chroma ? (info.width + 15) >> 4 : (info.width + 7) >> 3;
    const int bh = chroma ? (info.height + 15) >> 4 : (info.height + 7) >> 3;
    const int shift = chroma ? 1 : 0;
    const int width = static_cast<int>(info.width >> shift), height = static_cast<int>(info.height >> shift);

    if (version == 'k' && gb.Bit()) {
      const int fill = static_cast<int>(gb.Get(8));
      for (int i = 0; i < height; ++i) std::memset(plane.pixels.data() + i * stride, fill, width);
    } else {
      InitLengths(std::max(width, 8), bw);
      for (int i = 0; i < kSources; ++i)
        if (!ReadBundle(gb, i)) return false;
      uint8_t* const cur0 = plane.pixels.data();
      const uint8_t* const prev0 = hasLast ? last.pixels.data() : cur0;
      const uint8_t* const refEnd = prev0 + (bw - 1 + stride * (bh - 1)) * 8;
      int coordmap[64];
      for (int i = 0; i < 64; ++i) coordmap[i] = (i & 7) + (i >> 3) * stride;
      alignas(16) int16_t block[64];
      alignas(16) uint8_t ublock[64];
      alignas(16) int32_t dct[64];
      int coefIdx[64], coefCount = 0;

      auto motion = [&](uint8_t* dst, const uint8_t* prev) {
        const int x = Value(kXOff), y = Value(kYOff);
        const uint8_t* ref = prev + x + y * stride;
        if (ref < prev0 || ref > refEnd) return false;
        Copy8(dst, ref, stride);
        return true;
      };
      auto runFill = [&](auto put) {
        if (gb.left() < 4) return false;
        const uint8_t* scan = bink_patterns[gb.Get(4)];
        int i = 0;
        do {
          const int run = Value(kRun) + 1;
          i += run;
          if (i > 64) return false;
          if (gb.Bit()) {
            const int v = Value(kColors);
            for (int j = 0; j < run; ++j) put(*scan++, v);
          } else {
            for (int j = 0; j < run; ++j) put(*scan++, Value(kColors));
          }
        } while (i < 63);
        if (i == 63) put(*scan++, Value(kColors));
        return true;
      };
      auto intra = [&](bool inter) {
        std::memset(dct, 0, sizeof dct);
        dct[0] = Value(inter ? kInterDc : kIntraDc);
        const int q = ReadDctCoeffs(gb, dct, &coefCount, coefIdx);
        if (q < 0 || q > 15) return false;
        Unquantize(dct, inter ? bink_inter_quant[q] : bink_intra_quant[q], coefCount, coefIdx);
        return true;
      };

      for (int by = 0; by < bh; ++by) {
        if (!ReadBlockTypes(gb, bundle[kBlockTypes]) || !ReadBlockTypes(gb, bundle[kSubBlockTypes]) ||
            !ReadColors(gb, bundle[kColors]) || !ReadPatterns(gb, bundle[kPattern]) ||
            !ReadMotion(gb, bundle[kXOff]) || !ReadMotion(gb, bundle[kYOff]) ||
            !ReadDcs(gb, bundle[kIntraDc], false) || !ReadDcs(gb, bundle[kInterDc], true) ||
            !ReadRuns(gb, bundle[kRun]))
          return false;
        uint8_t* dst = cur0 + 8 * by * stride;
        const uint8_t* prev = prev0 + 8 * by * stride;
        for (int bx = 0; bx < bw; ++bx, dst += 8, prev += 8) {
          int blk = Value(kBlockTypes);
          // A 16x16 block on an odd row or column belongs to one already decoded.
          if (((by & 1) || (bx & 1)) && blk == kScaled) {
            ++bx, dst += 8, prev += 8;
            continue;
          }
          switch (blk) {
            case kSkip:
              Copy8(dst, prev, stride);
              break;
            case kScaled:
              blk = Value(kSubBlockTypes);
              switch (blk) {
                case kRunBlock:
                  if (!runFill([&](int at, int v) { ublock[at] = static_cast<uint8_t>(v); })) return false;
                  break;
                case kIntra: {
                  if (!intra(false)) return false;
                  IdctPut(ublock, 8, dct);
                  break;
                }
                case kFill:
                  Fill(dst, Value(kColors), stride, 16);
                  break;
                case kPatternBlock: {
                  const int col[2] = {Value(kColors), Value(kColors)};
                  for (int j = 0; j < 8; ++j) {
                    int v = Value(kPattern);
                    for (int i = 0; i < 8; ++i, v >>= 1) ublock[i + j * 8] = static_cast<uint8_t>(col[v & 1]);
                  }
                  break;
                }
                case kRaw:
                  for (int j = 0; j < 64; ++j) ublock[j] = static_cast<uint8_t>(Value(kColors));
                  break;
                default:
                  return false;
              }
              if (blk != kFill) ScaleBlock(ublock, dst, stride);
              ++bx, dst += 8, prev += 8;
              break;
            case kMotion:
              if (!motion(dst, prev)) return false;
              break;
            case kRunBlock:
              if (!runFill([&](int at, int v) { dst[coordmap[at]] = static_cast<uint8_t>(v); })) return false;
              break;
            case kResidue:
              if (!motion(dst, prev)) return false;
              std::memset(block, 0, sizeof block);
              ReadResidue(gb, block, static_cast<int>(gb.Get(7)));
              AddPixels8(dst, block, stride);
              break;
            case kIntra:
              if (!intra(false)) return false;
              IdctPut(dst, stride, dct);
              break;
            case kFill:
              Fill(dst, Value(kColors), stride, 8);
              break;
            case kInter:
              if (!motion(dst, prev) || !intra(true)) return false;
              IdctAdd(dst, stride, dct);
              break;
            case kPatternBlock: {
              const int col[2] = {Value(kColors), Value(kColors)};
              for (int i = 0; i < 8; ++i) {
                int v = Value(kPattern);
                for (int j = 0; j < 8; ++j, v >>= 1) dst[i * stride + j] = static_cast<uint8_t>(col[v & 1]);
              }
              break;
            }
            case kRaw: {
              Bundle& c = bundle[kColors];
              if (c.end - c.ptr < 64) return false;
              for (int i = 0; i < 8; ++i) std::memcpy(dst + i * stride, c.ptr + i * 8, 8);
              c.ptr += 64;
              break;
            }
            default:
              return false;
          }
        }
      }
    }
    gb.Align32();  // the next plane starts on a 32-bit boundary
    return true;
  }

  bool Decode(const uint8_t* data, size_t size) {
    Bits gb(data, size);
    const int64_t bits = static_cast<int64_t>(size) * 8;
    cur ^= 1;
    if (alpha) {
      if (version >= 'i') gb.Skip(32);
      if (!DecodePlane(gb, 3, false)) return false;
    }
    if (version >= 'i') gb.Skip(32);
    for (int plane = 0; plane < 3; ++plane) {
      const int idx = !plane || !swapPlanes ? plane : plane ^ 3;
      if (!DecodePlane(gb, idx, plane != 0)) return false;
      if (gb.count() >= bits) break;
    }
    hasLast = true;
    return true;
  }

  void Convert(uint8_t* dst, ptrdiff_t pitch, uint32_t rows, uint32_t columns, bool rgba) const {
    const auto& f = frames[cur];
    rows = std::min(rows, info.height);
    columns = std::min(columns, info.width);
    // BT.601, video range ('k' files are full range), 16.16 fixed point.
    const bool full = version == 'k';
    const int ys = full ? 65536 : 76309, rv = full ? 91881 : 104597, gu = full ? -22554 : -25675,
              gv = full ? -46802 : -53279, bu = full ? 116130 : 132201;
    auto clamp = [](int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); };
    for (uint32_t y = 0; y < rows; ++y) {
      const uint8_t* yr = f[0].pixels.data() + y * f[0].stride;
      const uint8_t* ur = f[1].pixels.data() + (y >> 1) * f[1].stride;
      const uint8_t* vr = f[2].pixels.data() + (y >> 1) * f[2].stride;
      const uint8_t* ar = f[3].pixels.data() + y * f[3].stride;
      uint8_t* out = dst + y * pitch;
      for (uint32_t x = 0; x < columns; ++x, out += 4) {
        const int l = (yr[x] - (full ? 0 : 16)) * ys + 32768, u = ur[x >> 1] - 128, v = vr[x >> 1] - 128;
        const uint8_t r = clamp((l + rv * v) >> 16), g = clamp((l + gu * u + gv * v) >> 16), b = clamp((l + bu * u) >> 16);
        out[0] = rgba ? r : b;
        out[1] = g;
        out[2] = rgba ? b : r;
        out[3] = alpha ? ar[x] : 255;
      }
    }
  }
};

Video::Video(const Info& info) : impl_(std::make_unique<Impl>(info)) {}
Video::~Video() = default;
bool Video::Decode(const uint8_t* data, size_t size) { return impl_->Decode(data, size); }
void Video::Convert(uint8_t* dst, ptrdiff_t pitch, uint32_t rows, uint32_t columns, bool rgba) const {
  impl_->Convert(dst, pitch, rows, columns, rgba);
}

// --- audio --------------------------------------------------------------------------------
namespace {

using Complex = std::complex<float>;

// Inverse complex FFT (exponent +2*pi*i/n), unscaled, n a power of two.
void InverseFft(Complex* x, int n) {
  for (int i = 1, j = 0; i < n; ++i) {
    int bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(x[i], x[j]);
  }
  for (int len = 2; len <= n; len <<= 1) {
    const double a = 2 * 3.14159265358979323846 / len;
    for (int k = 0; k < len / 2; ++k) {
      const Complex w(static_cast<float>(std::cos(a * k)), static_cast<float>(std::sin(a * k)));
      for (int i = k; i < n; i += len) {
        const Complex u = x[i], v = x[i + len / 2] * w;
        x[i] = u + v;
        x[i + len / 2] = u - v;
      }
    }
  }
}

// Inverse real FFT of `len` samples (libavutil's RDFT, complex-to-real):
// src holds len/2 + 1 complex values (len + 2 floats) and is overwritten.
struct Rdft {
  int len = 0;
  float fact[8] = {};
  std::vector<float> tcos, tsin;
  std::vector<Complex> work;
  void Init(int n, double scale) {
    len = n;
    const int len4 = n / 4;
    const double f = 2 * 3.14159265358979323846 / n, m = 2 * scale;
    const double fac[8] = {0.5 * m, 0.5 * m, m, -m, 0.5 * m, -0.5 * m, -0.5 * m, 0.5 * m};
    for (int i = 0; i < 8; ++i) fact[i] = static_cast<float>(fac[i]);
    tcos.resize(len4);
    tsin.resize(len4);
    for (int i = 0; i < len4; ++i) {
      tcos[i] = static_cast<float>(std::cos(i * f));
      tsin[i] = static_cast<float>(std::cos((n - i * 4) / 4.0 * f));
    }
    work.resize(n / 2);
  }
  void Run(float* dst, float* src) {
    const int len2 = len >> 1, len4 = len >> 2;
    auto re = [&](int i) -> float& { return src[2 * i]; };
    auto im = [&](int i) -> float& { return src[2 * i + 1]; };
    im(0) = re(len2);
    const float t0 = re(0);
    re(0) = t0 + im(0);
    im(0) = t0 - im(0);
    re(0) *= fact[0];
    im(0) *= fact[1];
    re(len4) *= fact[2];
    im(len4) *= fact[3];
    for (int i = 1; i < len4; ++i) {
      const float t0re = fact[4] * (re(i) + re(len2 - i));
      const float t0im = fact[5] * (im(i) - im(len2 - i));
      const float t1re = fact[6] * (im(i) + im(len2 - i));
      const float t1im = fact[7] * (re(i) - re(len2 - i));
      const float t2re = t1re * tcos[i] - t1im * tsin[i];
      const float t2im = t1re * tsin[i] + t1im * tcos[i];
      re(i) = t0re + t2re;
      im(i) = t2im - t0im;
      re(len2 - i) = t0re - t2re;
      im(len2 - i) = t2im + t0im;
    }
    for (int i = 0; i < len2; ++i) work[i] = Complex(re(i), im(i));
    InverseFft(work.data(), len2);
    for (int i = 0; i < len2; ++i) dst[2 * i] = work[i].real(), dst[2 * i + 1] = work[i].imag();
  }
};

// Inverse DCT (DCT-III) of `len` samples (libavutil's): src holds len + 2
// floats and is overwritten.
struct Dct3 {
  int len = 0;
  std::vector<float> exp;
  Rdft rdft;
  void Init(int n, double scale) {
    len = n;
    const double freq = 3.14159265358979323846 / (n * 2);
    exp.resize(n + n / 2);
    for (int i = 0; i < n; ++i) exp[i] = static_cast<float>(std::cos(i * freq));
    for (int i = 0; i < n / 2; ++i) exp[n + i] = static_cast<float>(0.5 / std::sin((2 * i + 1) * freq));
    rdft.Init(n, scale * 0.5);
  }
  void Run(float* dst, float* src) {
    src[len] = 2 * src[len - 1];
    for (int i = len - 2; i >= 2; i -= 2) {
      const float v1 = src[i], v2 = src[i - 1] - src[i + 1];
      src[i + 1] = exp[len - i] * v1 - exp[i] * v2;
      src[i] = exp[len - i] * v2 + exp[i] * v1;
    }
    rdft.Run(dst, src);
    for (int i = 0; i < len / 2; ++i) {
      const float a = dst[i], b = dst[len - i - 1];
      const float s = a + b, d = (a - b) * exp[len + i];
      dst[i] = s + d;
      dst[len - i - 1] = s - d;
    }
  }
};

}  // namespace

struct Audio::Impl {
  bool dct = false, versionB = false, first = true;
  int channels = 1, outChannels = 1;  // channels per transform; in the stream
  int frameLen = 0, overlapLen = 0, blockSize = 0, numBands = 0;
  float root = 0;
  unsigned bands[26] = {};
  float quantTable[96] = {};
  float previous[2][4096 / 16] = {};
  Dct3 dct3;
  Rdft rdft;
  std::vector<float> coeffs, out[2];

  explicit Impl(const Info& info) {
    dct = info.audioDct;
    versionB = info.revision == 'b';
    outChannels = static_cast<int>(std::clamp<uint32_t>(info.channels, 1, 2));
    int sampleRate = static_cast<int>(info.sampleRate);
    int bits = sampleRate < 22050 ? 9 : sampleRate < 44100 ? 10 : 11;
    if (!dct) {
      sampleRate *= outChannels;  // already interleaved
      channels = 1;
      if (!versionB) bits += outChannels == 2 ? 1 : 0;
    } else {
      channels = outChannels;
    }
    frameLen = 1 << bits;
    overlapLen = frameLen / 16;
    blockSize = (frameLen - overlapLen) * std::min(2, channels);
    const int half = (sampleRate + 1) / 2;
    root = static_cast<float>(dct ? frameLen / (std::sqrt(frameLen) * 32768.0) : 2.0 / (std::sqrt(frameLen) * 32768.0));
    for (int i = 0; i < 96; ++i) quantTable[i] = std::exp(i * 0.15289164787221953823f) * root;
    for (numBands = 1; numBands < 25; ++numBands)
      if (half <= critical_freqs[numBands - 1]) break;
    bands[0] = 2;
    for (int i = 1; i < numBands; ++i) bands[i] = (critical_freqs[i - 1] * frameLen / half) & ~1u;
    bands[numBands] = static_cast<unsigned>(frameLen);
    if (dct)
      dct3.Init(frameLen, 1.0 / frameLen);
    else
      rdft.Init(frameLen, 0.5);
    coeffs.assign(frameLen + 2, 0.0f);
    out[0].assign(frameLen, 0.0f);
    out[1].assign(frameLen, 0.0f);
  }

  static float Float(Bits& gb) {
    const int power = static_cast<int>(gb.Get(5));
    float f = std::ldexp(static_cast<float>(gb.Get(23)), power - 23);
    return gb.Bit() ? -f : f;
  }

  bool Block(Bits& gb) {
    static constexpr uint8_t kRle[16] = {2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15, 16, 32, 64};
    if (dct) gb.Skip(2);
    for (int ch = 0; ch < channels; ++ch) {
      float quant[25];
      if (versionB) {
        if (gb.left() < 64) return false;
        for (int i = 0; i < 2; ++i) {
          const uint32_t u = gb.Get(32);
          float f;
          std::memcpy(&f, &u, 4);
          coeffs[i] = f * root;
        }
      } else {
        if (gb.left() < 58) return false;
        coeffs[0] = Float(gb) * root;
        coeffs[1] = Float(gb) * root;
      }
      if (gb.left() < numBands * 8) return false;
      for (int i = 0; i < numBands; ++i) quant[i] = quantTable[std::min<uint32_t>(gb.Get(8), 95)];
      int k = 0;
      float q = quant[0];
      for (int i = 2; i < frameLen;) {
        int j;
        if (versionB)
          j = i + 16;
        else
          j = gb.Bit() ? i + kRle[gb.Get(4)] * 8 : i + 8;
        j = std::min(j, frameLen);
        const int width = static_cast<int>(gb.Get(4));
        if (!width) {
          std::fill(coeffs.begin() + i, coeffs.begin() + j, 0.0f);
          i = j;
          while (bands[k] < static_cast<unsigned>(i)) q = quant[k++];
        } else {
          for (; i < j; ++i) {
            if (bands[k] == static_cast<unsigned>(i)) q = quant[k++];
            const int c = static_cast<int>(gb.Get(width));
            coeffs[i] = c ? (gb.Bit() ? -q * c : q * c) : 0.0f;
          }
        }
      }
      if (dct) {
        coeffs[0] /= 0.5f;
        dct3.Run(out[ch].data(), coeffs.data());
      } else {
        for (int i = 2; i < frameLen; i += 2) coeffs[i + 1] *= -1;
        coeffs[frameLen] = coeffs[1];
        coeffs[frameLen + 1] = coeffs[1] = 0;
        rdft.Run(out[ch].data(), coeffs.data());
      }
    }
    for (int ch = 0; ch < channels; ++ch) {
      const int count = overlapLen * channels;
      if (!first)
        for (int i = 0, j = ch; i < overlapLen; ++i, j += channels)
          out[ch][i] = (previous[ch][i] * (count - j) + out[ch][i] * j) / count;
      std::memcpy(previous[ch], &out[ch][frameLen - overlapLen], overlapLen * sizeof(float));
    }
    first = false;
    return true;
  }

  bool Decode(const uint8_t* data, size_t size, std::vector<int16_t>* pcm) {
    if (size < 4) return false;
    Bits gb(data, size);
    gb.Skip(32);  // the decoded size
    auto sample = [](float f) {
      const float v = std::clamp(f, -1.0f, 1.0f) * 32767.0f;
      return static_cast<int16_t>(std::lrint(v));
    };
    while (gb.left() > 0) {
      if (!Block(gb)) return false;
      gb.Align32();
      if (dct) {
        const int n = blockSize / channels;
        for (int i = 0; i < n; ++i)
          for (int ch = 0; ch < channels; ++ch) pcm->push_back(sample(out[ch][i]));
      } else {
        for (int i = 0; i < blockSize; ++i) pcm->push_back(sample(out[0][i]));
      }
    }
    return true;
  }
};

Audio::Audio(const Info& info) : impl_(std::make_unique<Impl>(info)) {}
Audio::~Audio() = default;
bool Audio::Decode(const uint8_t* data, size_t size, std::vector<int16_t>* out) {
  return impl_->Decode(data, size, out);
}

// --- the container ------------------------------------------------------------------------
File::~File() {
  if (file_) std::fclose(file_);
}

bool File::ReadAt(uint32_t offset, void* dst, size_t size) {
  if (reader_) return reader_(offset, dst, size);
  if (!memory_.empty()) {
    if (offset > memory_.size() || size > memory_.size() - offset) return false;
    std::memcpy(dst, memory_.data() + offset, size);
    return true;
  }
  return file_ && !std::fseek(file_, static_cast<long>(offset), SEEK_SET) && std::fread(dst, 1, size, file_) == size;
}

bool File::Open(const char* path, std::string* error) {
  file_ = std::fopen(path, "rb");
  if (!file_) {
    if (error) *error = "cannot open the file";
    return false;
  }
  return Parse(error);
}

bool File::OpenReader(std::function<bool(uint32_t, void*, size_t)> read, std::string* error) {
  reader_ = std::move(read);
  return Parse(error);
}

bool File::OpenMemory(const uint8_t* data, size_t size, std::string* error) {
  if (size >= 8 && data[0] == 'B' && data[1] == 'I' && data[2] == 'K') size = std::min<size_t>(size, Le32(data + 4) + 8);
  memory_.assign(data, data + size);
  return Parse(error);
}

bool File::Parse(std::string* error) {
  auto fail = [&](const char* why) {
    if (error) *error = why;
    return false;
  };
  uint8_t h[44];
  if (!ReadAt(0, h, sizeof h)) return fail("short header");
  if (h[0] != 'B' || h[1] != 'I' || h[2] != 'K') return fail("not a Bink 1 file");
  info_.revision = static_cast<char>(h[3]);
  if (info_.revision < 'c' || info_.revision > 'k') return fail("unsupported Bink revision");
  const uint32_t fileSize = Le32(h + 4) + 8;
  info_.frames = Le32(h + 8);
  info_.width = Le32(h + 20);
  info_.height = Le32(h + 24);
  info_.fpsNum = Le32(h + 28);
  info_.fpsDen = Le32(h + 32);
  info_.videoFlags = Le32(h + 36);
  info_.audioTracks = Le32(h + 40);
  if (!info_.frames || info_.frames > 1000000 || !info_.width || info_.width > 7680 || !info_.height ||
      info_.height > 4800 || !info_.fpsNum || !info_.fpsDen || info_.audioTracks > 256)
    return fail("invalid header");
  uint32_t pos = sizeof h + (info_.revision == 'k' ? 4 : 0);
  if (info_.audioTracks) {
    std::vector<uint8_t> t(info_.audioTracks * 12);
    if (!ReadAt(pos, t.data(), t.size())) return fail("short audio header");
    pos += static_cast<uint32_t>(t.size());
    const uint8_t* first = t.data() + 4 * info_.audioTracks;  // after the max decoded sizes
    info_.sampleRate = first[0] | first[1] << 8;
    const uint16_t flags = static_cast<uint16_t>(first[2] | first[3] << 8);
    info_.channels = flags & 0x2000 ? 2 : 1;
    info_.audioDct = flags & 0x1000;
  }
  std::vector<uint8_t> index(static_cast<size_t>(info_.frames) * 4);
  if (!ReadAt(pos, index.data(), index.size())) return fail("short frame index");
  offsets_.resize(info_.frames + 1);
  keyframes_.resize(info_.frames);
  for (uint32_t i = 0; i < info_.frames; ++i) {
    const uint32_t v = Le32(index.data() + 4 * i);
    offsets_[i] = v & ~1u;
    keyframes_[i] = i == 0 || (v & 1);
  }
  offsets_[info_.frames] = fileSize;
  for (uint32_t i = 0; i < info_.frames; ++i)
    if (offsets_[i + 1] <= offsets_[i]) return fail("invalid frame index");
  return true;
}

bool File::Read(uint32_t index, std::vector<uint8_t>* audio, std::vector<uint8_t>* video) {
  if (index >= info_.frames) return false;
  const uint32_t size = offsets_[index + 1] - offsets_[index];
  packet_.resize(size);
  if (!ReadAt(offsets_[index], packet_.data(), size)) return false;
  size_t pos = 0;
  if (audio) audio->clear();
  for (uint32_t t = 0; t < info_.audioTracks; ++t) {
    if (size - pos < 4) return false;
    const uint32_t n = Le32(packet_.data() + pos);
    pos += 4;
    if (n > size - pos) return false;
    if (t == 0 && audio && n >= 4) audio->assign(packet_.begin() + pos, packet_.begin() + pos + n);
    pos += n;
  }
  if (video) video->assign(packet_.begin() + pos, packet_.end());
  return true;
}

}  // namespace t3r::bink
