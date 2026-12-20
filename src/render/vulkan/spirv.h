#pragma once
// A small SPIR-V module builder: just what the shader translators need
// (straight-line code, a few types, uniform blocks, samplers). Portable, no
// dependencies; opcode numbers are from the SPIR-V 1.0 specification.
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

namespace t3r::render::spirv {

enum Op : uint32_t {
  OpName = 5,
  OpExtInstImport = 11,
  OpExtInst = 12,
  OpMemoryModel = 14,
  OpEntryPoint = 15,
  OpExecutionMode = 16,
  OpCapability = 17,
  OpTypeVoid = 19,
  OpTypeBool = 20,
  OpTypeInt = 21,
  OpTypeFloat = 22,
  OpTypeVector = 23,
  OpTypeImage = 25,
  OpTypeSampledImage = 27,
  OpTypeArray = 28,
  OpTypeStruct = 30,
  OpTypePointer = 32,
  OpTypeFunction = 33,
  OpConstantTrue = 41,
  OpConstantFalse = 42,
  OpConstant = 43,
  OpConstantComposite = 44,
  OpFunction = 54,
  OpFunctionEnd = 56,
  OpVariable = 59,
  OpLoad = 61,
  OpStore = 62,
  OpAccessChain = 65,
  OpDecorate = 71,
  OpMemberDecorate = 72,
  OpVectorShuffle = 79,
  OpCompositeConstruct = 80,
  OpCompositeExtract = 81,
  OpImageSampleImplicitLod = 87,
  OpFNegate = 127,
  OpFAdd = 129,
  OpFSub = 131,
  OpFMul = 133,
  OpFDiv = 136,
  OpVectorTimesScalar = 142,
  OpDot = 148,
  OpLogicalNot = 168,
  OpSelect = 169,
  OpFOrdEqual = 180,
  OpFOrdNotEqual = 182,
  OpFOrdLessThan = 184,
  OpFOrdGreaterThan = 186,
  OpFOrdLessThanEqual = 188,
  OpFOrdGreaterThanEqual = 190,
  OpSelectionMerge = 247,
  OpLabel = 248,
  OpBranchConditional = 250,
  OpKill = 252,
  OpReturn = 253,
};

// GLSL.std.450 extended instructions.
enum Glsl : uint32_t {
  GlslFloor = 8,
  GlslFAbs = 4,
  GlslSqrt = 31,
  GlslInverseSqrt = 32,
  GlslFMin = 37,
  GlslFMax = 40,
  GlslFClamp = 43,
  GlslFMix = 46,
};

enum : uint32_t {
  // Storage classes.
  kUniformConstant = 0,
  kInput = 1,
  kUniform = 2,
  kOutput = 3,
  // Decorations.
  kDecoBlock = 2,
  kDecoArrayStride = 6,
  kDecoBuiltIn = 11,
  kDecoFlat = 14,
  kDecoInvariant = 18,
  kDecoLocation = 30,
  kDecoBinding = 33,
  kDecoDescriptorSet = 34,
  kDecoOffset = 35,
  kBuiltInPosition = 0,
  // Image dimensions.
  kDim2D = 1,
  kDimCube = 3,
  // Execution models and modes.
  kModelVertex = 0,
  kModelFragment = 4,
  kModeOriginUpperLeft = 7,
};

class Builder {
 public:
  uint32_t NewId() { return bound_++; }

  // A type or constant, declared once: the same operands give the same id.
  uint32_t Declare(uint32_t op, std::vector<uint32_t> operands) {
    std::vector<uint32_t> key = operands;
    key.insert(key.begin(), op);
    auto it = declared_.find(key);
    if (it != declared_.end()) return it->second;
    const uint32_t id = NewId();
    // Types put the result id first; constants have a result type before it.
    const bool constant = op == OpConstant || op == OpConstantComposite || op == OpConstantTrue ||
                          op == OpConstantFalse;
    std::vector<uint32_t> words = operands;
    words.insert(words.begin() + (constant ? 1 : 0), id);
    Inst(globals_, op, words);
    declared_.emplace(std::move(key), id);
    return id;
  }

  uint32_t TypeVoid() { return Declare(OpTypeVoid, {}); }
  uint32_t TypeBool() { return Declare(OpTypeBool, {}); }
  uint32_t TypeInt() { return Declare(OpTypeInt, {32, 1}); }
  uint32_t TypeFloat() { return Declare(OpTypeFloat, {32}); }
  uint32_t TypeVector(uint32_t component, uint32_t count) { return Declare(OpTypeVector, {component, count}); }
  uint32_t TypePointer(uint32_t storage, uint32_t type) { return Declare(OpTypePointer, {storage, type}); }
  uint32_t TypeSampledImage(uint32_t dim) {
    const uint32_t image = Declare(OpTypeImage, {TypeFloat(), dim, 0, 0, 0, 1, 0});
    return Declare(OpTypeSampledImage, {image});
  }
  // Arrays and structs are not shared: each gets its own decorations.
  uint32_t TypeArray(uint32_t element, uint32_t length, uint32_t stride) {
    const uint32_t id = NewId();
    Inst(globals_, OpTypeArray, {id, element, ConstInt(static_cast<int32_t>(length))});
    Inst(annotations_, OpDecorate, {id, kDecoArrayStride, stride});
    return id;
  }
  uint32_t TypeStruct(std::initializer_list<uint32_t> members) {
    const uint32_t id = NewId();
    std::vector<uint32_t> words{id};
    words.insert(words.end(), members);
    Inst(globals_, OpTypeStruct, words);
    return id;
  }

  uint32_t ConstInt(int32_t v) { return Declare(OpConstant, {TypeInt(), static_cast<uint32_t>(v)}); }
  uint32_t ConstFloat(float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    return Declare(OpConstant, {TypeFloat(), bits});
  }
  uint32_t ConstBool(bool v) { return Declare(v ? OpConstantTrue : OpConstantFalse, {TypeBool()}); }
  uint32_t ConstVec4(float x, float y, float z, float w) {
    return Declare(OpConstantComposite,
                   {TypeVector(TypeFloat(), 4), ConstFloat(x), ConstFloat(y), ConstFloat(z), ConstFloat(w)});
  }

  uint32_t Variable(uint32_t type, uint32_t storage) {
    const uint32_t id = NewId();
    Inst(globals_, OpVariable, {TypePointer(storage, type), id, storage});
    return id;
  }
  void Decorate(uint32_t id, uint32_t decoration, std::initializer_list<uint32_t> args = {}) {
    std::vector<uint32_t> words{id, decoration};
    words.insert(words.end(), args);
    Inst(annotations_, OpDecorate, words);
  }
  void MemberDecorate(uint32_t type, uint32_t member, uint32_t decoration, uint32_t arg) {
    Inst(annotations_, OpMemberDecorate, {type, member, decoration, arg});
  }
  void Name(uint32_t id, const char* name) {
    std::vector<uint32_t> words{id};
    String(words, name);
    Inst(names_, OpName, words);
  }

  // An instruction in the function body with a result: returns its id.
  uint32_t Op(uint32_t op, uint32_t type, std::initializer_list<uint32_t> args) {
    const uint32_t id = NewId();
    std::vector<uint32_t> words{type, id};
    words.insert(words.end(), args);
    Inst(code_, op, words);
    return id;
  }
  uint32_t Op(uint32_t op, uint32_t type, const std::vector<uint32_t>& args) {
    const uint32_t id = NewId();
    std::vector<uint32_t> words{type, id};
    words.insert(words.end(), args.begin(), args.end());
    Inst(code_, op, words);
    return id;
  }
  // One without a result.
  void Code(uint32_t op, std::initializer_list<uint32_t> args) { Inst(code_, op, std::vector<uint32_t>(args)); }

  uint32_t GlslImport() {
    if (!glsl_) {
      glsl_ = NewId();
      std::vector<uint32_t> words{glsl_};
      String(words, "GLSL.std.450");
      Inst(imports_, OpExtInstImport, words);
    }
    return glsl_;
  }
  uint32_t Ext(uint32_t type, uint32_t inst, std::initializer_list<uint32_t> args) {
    std::vector<uint32_t> words{GlslImport(), inst};
    words.insert(words.end(), args);
    return Op(OpExtInst, type, words);
  }

  // The whole module: one entry point "main" whose body is the code so far.
  std::vector<uint32_t> Finish(uint32_t model, const std::vector<uint32_t>& interface, bool originUpperLeft) {
    const uint32_t voidType = TypeVoid();
    const uint32_t fnType = Declare(OpTypeFunction, {voidType});
    const uint32_t fn = NewId();
    const uint32_t label = NewId();

    std::vector<uint32_t> out{0x07230203u, 0x00010000u, 0u, 0u, 0u};
    Inst(out, OpCapability, {1u /* Shader */});
    out.insert(out.end(), imports_.begin(), imports_.end());
    Inst(out, OpMemoryModel, {0u /* Logical */, 1u /* GLSL450 */});
    std::vector<uint32_t> entry{model, fn};
    String(entry, "main");
    entry.insert(entry.end(), interface.begin(), interface.end());
    Inst(out, OpEntryPoint, entry);
    if (originUpperLeft) Inst(out, OpExecutionMode, {fn, kModeOriginUpperLeft});
    out.insert(out.end(), names_.begin(), names_.end());
    out.insert(out.end(), annotations_.begin(), annotations_.end());
    out.insert(out.end(), globals_.begin(), globals_.end());
    Inst(out, OpFunction, {voidType, fn, 0u, fnType});
    Inst(out, OpLabel, {label});
    out.insert(out.end(), code_.begin(), code_.end());
    Inst(out, OpReturn, {});
    Inst(out, OpFunctionEnd, {});
    out[3] = bound_;
    return out;
  }

  // A new block in the function (after a branch).
  void Label(uint32_t id) { Inst(code_, OpLabel, {id}); }

 private:
  static void Inst(std::vector<uint32_t>& to, uint32_t op, const std::vector<uint32_t>& words) {
    to.push_back(static_cast<uint32_t>(words.size() + 1) << 16 | op);
    to.insert(to.end(), words.begin(), words.end());
  }
  static void String(std::vector<uint32_t>& to, const char* s) {
    const size_t n = std::strlen(s) + 1;
    for (size_t i = 0; i < n; i += 4) {
      uint32_t w = 0;
      for (size_t j = 0; j < 4 && i + j < n; ++j) w |= static_cast<uint32_t>(static_cast<uint8_t>(s[i + j])) << (8 * j);
      to.push_back(w);
    }
  }

  uint32_t bound_ = 1;
  uint32_t glsl_ = 0;
  std::map<std::vector<uint32_t>, uint32_t> declared_;
  std::vector<uint32_t> imports_, names_, annotations_, globals_, code_;
};

}  // namespace t3r::render::spirv
