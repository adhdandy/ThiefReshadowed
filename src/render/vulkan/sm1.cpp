// Shader model 1 bytecode to SPIR-V (see sm1.h).
#include "render/vulkan/sm1.h"

#include <array>
#include <cstdio>
#include <map>

#include "render/vulkan/spirv.h"

namespace t3r::render::sm1 {
namespace {

using namespace spirv;

// Register types (D3DSPR_*).
enum : uint8_t {
  kTemp = 0,
  kInput = 1,
  kConst = 2,
  kTexture = 3,  // ps: t#; vs: a0
  kRastOut = 4,  // oPos, oFog, oPts
  kAttrOut = 5,  // oD#
  kTexCrdOut = 6,  // oT#
};

// Opcodes (D3DSIO_*) this translator knows, with their operand counts.
enum : uint16_t {
  kNop = 0, kMov = 1, kAdd = 2, kSub = 3, kMad = 4, kMul = 5, kRcp = 6, kRsq = 7, kDp3 = 8, kDp4 = 9,
  kMin = 10, kMax = 11, kSlt = 12, kSge = 13, kLrp = 18, kFrc = 19, kM4x4 = 20, kM4x3 = 21, kM3x4 = 22,
  kM3x3 = 23, kM3x2 = 24, kTexCoord = 0x40, kTexKill = 0x41, kTex = 0x42, kTexM3x2Pad = 0x47,
  kTexM3x2Tex = 0x48, kTexM3x3Pad = 0x49, kTexM3x3Tex = 0x4A, kTexM3x3VSpec = 0x4D, kCnd = 0x50,
  kDef = 0x51, kComment = 0xFFFE, kEnd = 0xFFFF,
};
int Operands(uint16_t op) {
  switch (op) {
    case kNop: return 0;
    case kTexCoord: case kTexKill: case kTex: return 1;
    case kMov: case kRcp: case kRsq: case kFrc: case kTexM3x2Pad: case kTexM3x2Tex: case kTexM3x3Pad:
    case kTexM3x3Tex: case kTexM3x3VSpec: return 2;
    case kAdd: case kSub: case kMul: case kDp3: case kDp4: case kMin: case kMax: case kSlt: case kSge:
    case kM4x4: case kM4x3: case kM3x4: case kM3x3: case kM3x2: return 3;
    case kMad: case kLrp: case kCnd: return 4;
    case kDef: return 5;
    default: return -1;
  }
}

struct Reg {
  uint8_t type = 0;
  uint16_t index = 0;
  uint32_t Key() const { return static_cast<uint32_t>(type) << 16 | index; }
};
struct Src {
  Reg reg;
  uint8_t swizzle = 0xE4;
  uint8_t modifier = 0;
};
struct Dst {
  Reg reg;
  uint8_t mask = 0xF;
  uint8_t modifier = 0;  // bit 0: saturate
  int8_t shift = 0;      // result scaled by 2^shift
};
struct Ins {
  uint16_t op = 0;
  bool coissue = false;
  Dst dst;
  Src src[3];
  uint32_t def[4] = {};
};

Reg DecodeReg(uint32_t t) {
  Reg r;
  r.type = static_cast<uint8_t>(((t >> 28) & 7) | ((t >> 8) & 0x18));
  r.index = static_cast<uint16_t>(t & 0x7FF);
  return r;
}

class Translator {
 public:
  Translator(const Options& options, std::string* error) : opt_(options), error_(error) {}

  bool Run(const uint32_t* code, size_t words, std::vector<uint32_t>* spirv) {
    if (!Parse(code, words)) return false;
    f_ = b_.TypeFloat();
    v4_ = b_.TypeVector(f_, 4);
    v3_ = b_.TypeVector(f_, 3);
    v2_ = b_.TypeVector(f_, 2);
    zero_ = b_.ConstVec4(0, 0, 0, 0);
    for (size_t i = 0; i < ins_.size(); ++i) {
      // A co-issued pair reads the registers as they were before it.
      const bool pairStart = i + 1 < ins_.size() && ins_[i + 1].coissue;
      if (pairStart) before_ = regs_;
      reading_ = ins_[i].coissue ? &before_ : &regs_;
      if (!Emit(ins_[i])) return false;
    }
    reading_ = &regs_;
    if (pixel_) {
      FinishPixel();
    } else {
      FinishVertex();
    }
    *spirv = b_.Finish(pixel_ ? kModelFragment : kModelVertex, interface_, pixel_);
    return true;
  }

 private:
  bool Fail(const char* what, uint32_t value = 0) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "%s (%#x)", what, value);
    *error_ = buf;
    return false;
  }

  // --- Parsing ---
  bool Parse(const uint32_t* code, size_t words) {
    if (words < 2) return Fail("too short");
    const uint32_t version = code[0];
    pixel_ = (version >> 16) == 0xFFFF;
    if (!pixel_ && (version >> 16) != 0xFFFE) return Fail("not a shader", version);
    const uint32_t major = (version >> 8) & 0xFF, minor = version & 0xFF;
    if (major != 1 || (pixel_ ? minor < 1 || minor > 3 : minor > 1)) return Fail("unsupported version", version);
    size_t i = 1;
    while (i < words) {
      const uint32_t token = code[i++];
      const uint16_t op = static_cast<uint16_t>(token & 0xFFFF);
      if (op == kEnd) return true;
      if (op == kComment) {
        i += (token >> 16) & 0x7FFF;
        continue;
      }
      const int n = Operands(op);
      if (n < 0) return Fail("unsupported instruction", op);
      if (i + static_cast<size_t>(n) > words) return Fail("truncated instruction", op);
      Ins in;
      in.op = op;
      in.coissue = (token & 0x40000000u) != 0;
      if (n > 0) {
        const uint32_t d = code[i];
        in.dst.reg = DecodeReg(d);
        in.dst.mask = static_cast<uint8_t>((d >> 16) & 0xF);
        in.dst.modifier = static_cast<uint8_t>((d >> 20) & 0xF);
        const int shift = static_cast<int>((d >> 24) & 0xF);
        in.dst.shift = static_cast<int8_t>(shift >= 8 ? shift - 16 : shift);
      }
      if (op == kDef) {
        for (int k = 0; k < 4; ++k) in.def[k] = code[i + 1 + k];
      } else {
        for (int k = 1; k < n; ++k) {
          const uint32_t s = code[i + k];
          if (s & 0x2000u) return Fail("relative addressing", op);
          in.src[k - 1].reg = DecodeReg(s);
          in.src[k - 1].swizzle = static_cast<uint8_t>((s >> 16) & 0xFF);
          in.src[k - 1].modifier = static_cast<uint8_t>((s >> 24) & 0xF);
        }
      }
      i += static_cast<size_t>(n);
      ins_.push_back(in);
    }
    return Fail("no end token");
  }

  // --- Values ---
  uint32_t F(float v) { return b_.ConstFloat(v); }
  uint32_t Splat(uint32_t scalar) { return b_.Op(OpCompositeConstruct, v4_, {scalar, scalar, scalar, scalar}); }
  uint32_t Comp(uint32_t v, uint32_t i) { return b_.Op(OpCompositeExtract, f_, {v, i}); }
  uint32_t Shuffle(uint32_t a, uint32_t b, uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
    return b_.Op(OpVectorShuffle, v4_, {a, b, x, y, z, w});
  }
  uint32_t Xyz(uint32_t v) { return b_.Op(OpVectorShuffle, v3_, {v, v, 0, 1, 2}); }
  uint32_t Clamp(uint32_t v, float lo, float hi) {
    return b_.Ext(v4_, GlslFClamp, {v, b_.ConstVec4(lo, lo, lo, lo), b_.ConstVec4(hi, hi, hi, hi)});
  }
  uint32_t Dot3(uint32_t a, uint32_t b) { return b_.Op(OpDot, f_, {Xyz(a), Xyz(b)}); }

  uint32_t InputVar(uint32_t location, uint32_t type, bool color) {
    const uint32_t var = b_.Variable(type, kInput);
    b_.Decorate(var, kDecoLocation, {location});
    if (color && opt_.flatColors) b_.Decorate(var, kDecoFlat);
    interface_.push_back(var);
    return var;
  }
  // A vertex input, a pixel colour input or a texture coordinate (cached).
  uint32_t Input(uint32_t location, bool color) {
    auto it = inputs_.find(location);
    if (it != inputs_.end()) return it->second;
    const uint32_t value = b_.Op(OpLoad, v4_, {InputVar(location, v4_, color)});
    inputs_.emplace(location, value);
    return value;
  }

  uint32_t ConstantBlock() {
    if (constants_) return constants_;
    const uint32_t count = pixel_ ? kPixelConstants : kVertexConstants;
    const uint32_t array = b_.TypeArray(v4_, count, 16);
    const uint32_t block = b_.TypeStruct({array, v4_});
    b_.Decorate(block, kDecoBlock);
    b_.MemberDecorate(block, 0, kDecoOffset, 0);
    b_.MemberDecorate(block, 1, kDecoOffset, count * 16);
    constants_ = b_.Variable(block, kUniform);
    b_.Decorate(constants_, kDecoDescriptorSet, {0});
    b_.Decorate(constants_, kDecoBinding, {pixel_ ? kBindingPixelConstants : kBindingVertexConstants});
    return constants_;
  }
  uint32_t Constant(uint32_t index) {
    auto it = consts_.find(index);
    if (it != consts_.end()) return it->second;
    uint32_t value;
    auto def = defs_.find(index);
    if (def != defs_.end()) {
      value = def->second;
    } else {
      const uint32_t ptr = b_.Op(OpAccessChain, b_.TypePointer(kUniform, v4_),
                                 {ConstantBlock(), b_.ConstInt(0), b_.ConstInt(static_cast<int32_t>(index))});
      value = b_.Op(OpLoad, v4_, {ptr});
      // ps.1.x constants are in [-1, 1].
      if (pixel_) value = Clamp(value, -1, 1);
    }
    consts_.emplace(index, value);
    return value;
  }
  // The block's second member (fixup or misc).
  uint32_t BlockExtra() {
    const uint32_t ptr = b_.Op(OpAccessChain, b_.TypePointer(kUniform, v4_), {ConstantBlock(), b_.ConstInt(1)});
    return b_.Op(OpLoad, v4_, {ptr});
  }

  bool Read(const Reg& r, uint32_t* out) {
    switch (r.type) {
      case kTemp:
      case kTexture: {
        if (!pixel_ && r.type == kTexture) return Fail("address register");
        auto it = reading_->find(r.Key());
        *out = it != reading_->end() ? it->second : zero_;
        return true;
      }
      case kInput:
        *out = pixel_ ? Input(kLocationColor0 + r.index, true) : Input(r.index, false);
        if (pixel_ && r.index > 1) return Fail("colour input", r.index);
        return true;
      case kConst:
        if (r.index >= (pixel_ ? kPixelConstants : kVertexConstants)) return Fail("constant index", r.index);
        *out = Constant(r.index);
        return true;
      default:
        return Fail("source register type", r.type);
    }
  }
  bool Source(const Src& s, uint32_t* out, uint16_t indexOffset = 0) {
    Reg r = s.reg;
    r.index = static_cast<uint16_t>(r.index + indexOffset);
    uint32_t v;
    if (!Read(r, &v)) return false;
    if (s.swizzle != 0xE4) {
      const uint32_t sw = s.swizzle;
      v = Shuffle(v, v, sw & 3, (sw >> 2) & 3, (sw >> 4) & 3, (sw >> 6) & 3);
    }
    const uint32_t half = b_.ConstVec4(0.5f, 0.5f, 0.5f, 0.5f), one = b_.ConstVec4(1, 1, 1, 1);
    switch (s.modifier) {
      case 0: break;
      case 1: v = b_.Op(OpFNegate, v4_, {v}); break;  // -x
      case 2: v = b_.Op(OpFSub, v4_, {v, half}); break;  // _bias
      case 3: v = b_.Op(OpFNegate, v4_, {b_.Op(OpFSub, v4_, {v, half})}); break;
      case 4: v = b_.Op(OpFSub, v4_, {b_.Op(OpVectorTimesScalar, v4_, {v, F(2)}), one}); break;  // _bx2
      case 5: v = b_.Op(OpFNegate, v4_, {b_.Op(OpFSub, v4_, {b_.Op(OpVectorTimesScalar, v4_, {v, F(2)}), one})}); break;
      case 6: v = b_.Op(OpFSub, v4_, {one, v}); break;  // 1 - x
      case 7: v = b_.Op(OpVectorTimesScalar, v4_, {v, F(2)}); break;  // _x2
      case 8: v = b_.Op(OpFNegate, v4_, {b_.Op(OpVectorTimesScalar, v4_, {v, F(2)})}); break;
      default: return Fail("source modifier", s.modifier);
    }
    *out = v;
    return true;
  }

  bool Write(const Dst& d, uint32_t v, bool arithmetic = true) {
    if (d.shift != 0) {
      const float scale = d.shift > 0 ? static_cast<float>(1 << d.shift) : 1.0f / static_cast<float>(1 << -d.shift);
      v = b_.Op(OpVectorTimesScalar, v4_, {v, F(scale)});
    }
    if (d.modifier & 1) v = Clamp(v, 0, 1);
    if (d.modifier & ~1u) return Fail("result modifier", d.modifier);
    // ps.1.x registers hold [-1, 1].
    if (pixel_ && arithmetic && !(d.modifier & 1)) v = Clamp(v, -1, 1);
    switch (d.reg.type) {
      case kTemp:
      case kTexture:
        if (!pixel_ && d.reg.type == kTexture) return Fail("address register");
        break;
      case kRastOut:
        if (d.reg.index > 1) return Fail("oPts");
        break;
      case kAttrOut:
        if (d.reg.index > 1) return Fail("oD index", d.reg.index);
        break;
      case kTexCrdOut:
        if (d.reg.index > 7) return Fail("oT index", d.reg.index);
        break;
      default:
        return Fail("destination register type", d.reg.type);
    }
    if (d.mask != 0xF) {
      auto it = regs_.find(d.reg.Key());
      const uint32_t old = it != regs_.end() ? it->second : zero_;
      const uint32_t m = d.mask;
      v = Shuffle(old, v, m & 1 ? 4 : 0, m & 2 ? 5 : 1, m & 4 ? 6 : 2, m & 8 ? 7 : 3);
    }
    regs_[d.reg.Key()] = v;
    return true;
  }

  // --- Textures ---
  uint32_t Sample(uint32_t stage, uint32_t coord) {
    const bool cube = opt_.texture[stage] == TextureKind::kCube;
    const uint32_t type = b_.TypeSampledImage(cube ? kDimCube : kDim2D);
    uint32_t& var = samplers_[stage];
    if (!var) {
      var = b_.Variable(type, kUniformConstant);
      b_.Decorate(var, kDecoDescriptorSet, {0});
      b_.Decorate(var, kDecoBinding, {kBindingTexture0 + stage});
    }
    const uint32_t image = b_.Op(OpLoad, type, {var});
    const uint32_t c = cube ? Xyz(coord) : b_.Op(OpVectorShuffle, v2_, {coord, coord, 0, 1});
    return b_.Op(OpImageSampleImplicitLod, v4_, {image, c});
  }
  uint32_t TexCoord(uint32_t stage) { return Input(kLocationTexCoord0 + stage, false); }

  // --- Instructions ---
  bool Emit(const Ins& in) {
    uint32_t a = 0, b = 0, c = 0, r = 0;
    const int n = Operands(in.op) - 1;
    const bool texOp = in.op >= kTexCoord && in.op <= kTexM3x3VSpec;
    if (!texOp && in.op != kDef && !IsMatrix(in.op)) {
      if (n > 0 && !Source(in.src[0], &a)) return false;
      if (n > 1 && !Source(in.src[1], &b)) return false;
      if (n > 2 && !Source(in.src[2], &c)) return false;
    }
    switch (in.op) {
      case kNop: return true;
      case kDef: {
        float v[4];
        std::memcpy(v, in.def, sizeof v);
        defs_[in.dst.reg.index] = b_.ConstVec4(v[0], v[1], v[2], v[3]);
        return true;
      }
      case kMov: r = a; break;
      case kAdd: r = b_.Op(OpFAdd, v4_, {a, b}); break;
      case kSub: r = b_.Op(OpFSub, v4_, {a, b}); break;
      case kMul: r = b_.Op(OpFMul, v4_, {a, b}); break;
      case kMad: r = b_.Op(OpFAdd, v4_, {b_.Op(OpFMul, v4_, {a, b}), c}); break;
      case kMin: r = b_.Ext(v4_, GlslFMin, {a, b}); break;
      case kMax: r = b_.Ext(v4_, GlslFMax, {a, b}); break;
      case kSlt:
      case kSge: {
        const uint32_t bv4 = b_.TypeVector(b_.TypeBool(), 4);
        const uint32_t cmp = b_.Op(in.op == kSlt ? OpFOrdLessThan : OpFOrdGreaterThanEqual, bv4, {a, b});
        r = b_.Op(OpSelect, v4_, {cmp, b_.ConstVec4(1, 1, 1, 1), zero_});
        break;
      }
      // Scalar ops take the replicated component (.w when not replicated).
      case kRcp: r = Splat(b_.Op(OpFDiv, f_, {F(1), Comp(a, 3)})); break;
      case kRsq: r = Splat(b_.Ext(f_, GlslInverseSqrt, {b_.Ext(f_, GlslFAbs, {Comp(a, 3)})})); break;
      case kFrc: r = b_.Op(OpFSub, v4_, {a, b_.Ext(v4_, GlslFloor, {a})}); break;
      case kDp3: r = Splat(Dot3(a, b)); break;
      case kDp4: r = Splat(b_.Op(OpDot, f_, {a, b})); break;
      case kLrp: r = b_.Ext(v4_, GlslFMix, {c, b, a}); break;
      case kCnd: {
        const uint32_t bv4 = b_.TypeVector(b_.TypeBool(), 4);
        const uint32_t cmp = b_.Op(OpFOrdGreaterThan, bv4, {a, b_.ConstVec4(0.5f, 0.5f, 0.5f, 0.5f)});
        r = b_.Op(OpSelect, v4_, {cmp, b, c});
        break;
      }
      case kM4x4: case kM4x3: case kM3x4: case kM3x3: case kM3x2: return Matrix(in);
      case kTexCoord:
      case kTex:
      case kTexM3x2Pad:
      case kTexM3x2Tex:
      case kTexM3x3Pad:
      case kTexM3x3Tex:
      case kTexM3x3VSpec:
        return Texture(in);
      default:
        return Fail("unsupported instruction", in.op);
    }
    return Write(in.dst, r);
  }

  static bool IsMatrix(uint16_t op) { return op >= kM4x4 && op <= kM3x2; }
  // mKxN dst, src, c[i]: row j of the result is dot(src, c[i + j]), K wide.
  bool Matrix(const Ins& in) {
    const bool four = in.op == kM4x4 || in.op == kM4x3;
    const uint32_t rows = in.op == kM4x4 || in.op == kM3x4 ? 4 : in.op == kM3x2 ? 2 : 3;
    uint32_t v;
    if (!Source(in.src[0], &v)) return false;
    uint32_t comp[4] = {F(0), F(0), F(0), F(0)};
    for (uint32_t j = 0; j < rows; ++j) {
      uint32_t row;
      if (!Source(in.src[1], &row, static_cast<uint16_t>(j))) return false;
      comp[j] = four ? b_.Op(OpDot, f_, {v, row}) : Dot3(v, row);
    }
    Dst d = in.dst;
    d.mask = static_cast<uint8_t>(d.mask & ((1u << rows) - 1));
    return Write(d, b_.Op(OpCompositeConstruct, v4_, {comp[0], comp[1], comp[2], comp[3]}));
  }

  bool Texture(const Ins& in) {
    if (!pixel_ || in.dst.reg.type != kTexture || in.dst.reg.index >= kStages) return Fail("texture instruction", in.op);
    const uint32_t stage = in.dst.reg.index;
    Dst d = in.dst;
    d.mask = 0xF;
    switch (in.op) {
      case kTexCoord: {
        // (u, v, w, 1) clamped to [0, 1].
        const uint32_t tc = Clamp(TexCoord(stage), 0, 1);
        return Write(d, Shuffle(tc, b_.ConstVec4(1, 1, 1, 1), 0, 1, 2, 7), false);
      }
      case kTex:
        return Write(d, Sample(stage, TexCoord(stage)), false);
      case kTexM3x2Pad:
      case kTexM3x3Pad: {
        uint32_t s;
        if (!Source(in.src[0], &s)) return false;
        pad_[stage] = Dot3(TexCoord(stage), s);
        return true;
      }
      case kTexM3x2Tex: {
        uint32_t s;
        if (!Source(in.src[0], &s)) return false;
        if (stage < 1 || !pad_[stage - 1]) return Fail("texm3x2tex without pad");
        const uint32_t v = Dot3(TexCoord(stage), s);
        const uint32_t uv = b_.Op(OpCompositeConstruct, v4_, {pad_[stage - 1], v, F(0), F(0)});
        return Write(d, Sample(stage, uv), false);
      }
      case kTexM3x3Tex:
      case kTexM3x3VSpec: {
        uint32_t s;
        if (!Source(in.src[0], &s)) return false;
        if (stage < 2 || !pad_[stage - 2] || !pad_[stage - 1]) return Fail("texm3x3 without pads");
        const uint32_t nz = Dot3(TexCoord(stage), s);
        const uint32_t normal = b_.Op(OpCompositeConstruct, v4_, {pad_[stage - 2], pad_[stage - 1], nz, F(0)});
        if (in.op == kTexM3x3Tex) return Write(d, Sample(stage, normal), false);
        // Reflect the eye vector, carried in the three coordinates' w:
        // R = 2 * N * dot(N, E) / dot(N, N) - E.
        const uint32_t eye = b_.Op(OpCompositeConstruct, v4_,
                                   {Comp(TexCoord(stage - 2), 3), Comp(TexCoord(stage - 1), 3),
                                    Comp(TexCoord(stage), 3), F(0)});
        const uint32_t k = b_.Op(OpFDiv, f_, {b_.Op(OpFMul, f_, {F(2), Dot3(normal, eye)}), Dot3(normal, normal)});
        const uint32_t refl = b_.Op(OpFSub, v4_, {b_.Op(OpVectorTimesScalar, v4_, {normal, k}), eye});
        return Write(d, Sample(stage, refl), false);
      }
      default:
        return Fail("texture instruction", in.op);
    }
  }

  // --- Outputs ---
  uint32_t OutputVar(uint32_t type, uint32_t location, bool color) {
    const uint32_t var = b_.Variable(type, kOutput);
    b_.Decorate(var, kDecoLocation, {location});
    if (color && opt_.flatColors) b_.Decorate(var, kDecoFlat);
    interface_.push_back(var);
    return var;
  }
  uint32_t Written(uint8_t type, uint16_t index) {
    auto it = regs_.find(Reg{type, index}.Key());
    return it != regs_.end() ? it->second : zero_;
  }

  void FinishVertex() {
    // oPos, moved by the backend's fixup (half-pixel offset).
    uint32_t pos = Written(kRastOut, 0);
    pos = b_.Op(OpFAdd, v4_, {pos, b_.Op(OpVectorTimesScalar, v4_, {BlockExtra(), Comp(pos, 3)})});
    const uint32_t posVar = b_.Variable(v4_, kOutput);
    b_.Decorate(posVar, kDecoBuiltIn, {kBuiltInPosition});
    // The same position in every pipeline: the lighting passes draw again
    // over the first with depth EQUAL, and a position computed a little
    // differently (another shader, fused differently) speckles them.
    b_.Decorate(posVar, kDecoInvariant, {});
    interface_.push_back(posVar);
    b_.Code(OpStore, {posVar, pos});
    // Colours are clamped to [0, 1] before interpolation, as in Direct3D.
    for (uint16_t i = 0; i < 2; ++i)
      b_.Code(OpStore, {OutputVar(v4_, kLocationColor0 + i, true), Clamp(Written(kAttrOut, i), 0, 1)});
    for (uint16_t i = 0; i < 8; ++i) {
      if (i >= kStages && !regs_.count(Reg{kTexCrdOut, i}.Key())) continue;
      b_.Code(OpStore, {OutputVar(v4_, kLocationTexCoord0 + i, false), Written(kTexCrdOut, i)});
    }
    const bool fog = regs_.count(Reg{kRastOut, 1}.Key()) != 0;
    b_.Code(OpStore, {OutputVar(f_, kLocationFog, false), fog ? Comp(Written(kRastOut, 1), 0) : F(1)});
  }

  void FinishPixel() {
    uint32_t color = Clamp(Written(kTemp, 0), 0, 1);
    if (opt_.alphaFunc != 8) AlphaTest(color);
    if (opt_.fog) {
      // color.rgb = mix(fog colour, color.rgb, clamp(fog, 0, 1)).
      const uint32_t var = b_.Variable(f_, kInput);
      b_.Decorate(var, kDecoLocation, {kLocationFog});
      interface_.push_back(var);
      const uint32_t f = b_.Ext(f_, GlslFClamp, {b_.Op(OpLoad, f_, {var}), F(0), F(1)});
      const uint32_t misc = BlockExtra();
      const uint32_t fogColor =
          b_.Op(OpCompositeConstruct, v4_, {Comp(misc, 1), Comp(misc, 2), Comp(misc, 3), Comp(color, 3)});
      color = b_.Ext(v4_, GlslFMix, {fogColor, color, b_.Op(OpCompositeConstruct, v4_, {f, f, f, f})});
    }
    b_.Code(OpStore, {OutputVar(v4_, 0, false), color});
  }
  // Direct3D compares the alpha at 8 bits against ALPHAREF (misc.x).
  void AlphaTest(uint32_t color) {
    const uint32_t boolType = b_.TypeBool();
    const uint32_t a8 = b_.Ext(f_, GlslFloor, {b_.Op(OpFAdd, f_, {b_.Op(OpFMul, f_, {Comp(color, 3), F(255)}), F(0.5f)})});
    const uint32_t ref = Comp(BlockExtra(), 0);
    uint32_t pass;
    switch (opt_.alphaFunc) {
      case 1: pass = b_.ConstBool(false); break;
      case 2: pass = b_.Op(OpFOrdLessThan, boolType, {a8, ref}); break;
      case 3: pass = b_.Op(OpFOrdEqual, boolType, {a8, ref}); break;
      case 4: pass = b_.Op(OpFOrdLessThanEqual, boolType, {a8, ref}); break;
      case 5: pass = b_.Op(OpFOrdGreaterThan, boolType, {a8, ref}); break;
      case 6: pass = b_.Op(OpFOrdNotEqual, boolType, {a8, ref}); break;
      default: pass = b_.Op(OpFOrdGreaterThanEqual, boolType, {a8, ref}); break;
    }
    const uint32_t fail = b_.Op(OpLogicalNot, boolType, {pass});
    const uint32_t kill = b_.NewId(), merge = b_.NewId();
    b_.Code(OpSelectionMerge, {merge, 0});
    b_.Code(OpBranchConditional, {fail, kill, merge});
    b_.Label(kill);
    b_.Code(OpKill, {});
    b_.Label(merge);
  }

  const Options& opt_;
  std::string* error_;
  Builder b_;
  bool pixel_ = false;
  std::vector<Ins> ins_;
  uint32_t f_ = 0, v2_ = 0, v3_ = 0, v4_ = 0, zero_ = 0;
  uint32_t constants_ = 0;
  std::map<uint32_t, uint32_t> regs_, before_;
  const std::map<uint32_t, uint32_t>* reading_ = &regs_;
  std::map<uint32_t, uint32_t> inputs_, consts_, defs_;
  std::array<uint32_t, kStages> samplers_{}, pad_{};
  std::vector<uint32_t> interface_;
};

}  // namespace

bool Translate(const uint32_t* code, size_t words, const Options& options, std::vector<uint32_t>* spirv,
               std::string* error) {
  Translator t(options, error);
  return t.Run(code, words, spirv);
}

}  // namespace t3r::render::sm1
