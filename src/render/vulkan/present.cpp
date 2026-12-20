#include "render/vulkan/present.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "render/vulkan/spirv.h"

namespace t3r::render::vk {
namespace {
using namespace spirv;

enum : uint32_t {
  OpConvertFToS = 110,
  OpConvertSToF = 111,
  OpIAdd = 128,
  OpShiftLeftLogical = 196,
  OpBitwiseAnd = 199,
  kBuiltInVertexIndex = 42,
  GlslPow = 26,
};

// The HDR encoding's constants: BT.709 to BT.2020 primaries (rows), and
// SMPTE ST 2084 (PQ), whose input is luminance / 10000 nits.
constexpr float kToBt2020[3][3] = {{0.627404f, 0.329283f, 0.043313f},
                                   {0.069097f, 0.919540f, 0.011362f},
                                   {0.016391f, 0.088013f, 0.895595f}};
constexpr float kPqM1 = 0.1593017578125f, kPqM2 = 78.84375f;
constexpr float kPqC1 = 0.8359375f, kPqC2 = 18.8515625f, kPqC3 = 18.6875f;
constexpr float kGamma = 2.2f;  // the CRT-era display the game was made on
// Offset in a frame's uniform block of the HDR parameters, after the ramp:
// (white / 10000, black offset, ramp on, 0).
constexpr uint32_t kHdrParams = 257 * 16;

// A triangle over the whole target from gl_VertexIndex 0..2, with texture
// coordinates (0, 0) at the top left.
std::vector<uint32_t> VertexShader() {
  Builder b;
  const uint32_t f = b.TypeFloat(), i = b.TypeInt();
  const uint32_t v2 = b.TypeVector(f, 2), v4 = b.TypeVector(f, 4);
  const uint32_t index = b.Variable(i, kInput);
  b.Decorate(index, kDecoBuiltIn, {kBuiltInVertexIndex});
  const uint32_t position = b.Variable(v4, kOutput);
  b.Decorate(position, kDecoBuiltIn, {kBuiltInPosition});
  const uint32_t uv = b.Variable(v2, kOutput);
  b.Decorate(uv, kDecoLocation, {0});

  const uint32_t n = b.Op(OpLoad, i, {index});
  const uint32_t xi = b.Op(OpBitwiseAnd, i, {b.Op(OpShiftLeftLogical, i, {n, b.ConstInt(1)}), b.ConstInt(2)});
  const uint32_t yi = b.Op(OpBitwiseAnd, i, {n, b.ConstInt(2)});
  const uint32_t x = b.Op(OpConvertSToF, f, {xi}), y = b.Op(OpConvertSToF, f, {yi});
  b.Code(OpStore, {uv, b.Op(OpCompositeConstruct, v2, {x, y})});
  const uint32_t two = b.ConstFloat(2.0f), one = b.ConstFloat(1.0f);
  const uint32_t px = b.Op(OpFSub, f, {b.Op(OpFMul, f, {x, two}), one});
  const uint32_t py = b.Op(OpFSub, f, {b.Op(OpFMul, f, {y, two}), one});
  b.Code(OpStore, {position, b.Op(OpCompositeConstruct, v4, {px, py, b.ConstFloat(0.0f), one})});
  return b.Finish(kModelVertex, {index, position, uv}, false);
}

// The back buffer's colour, each channel through the ramp, as DXVK reads
// it (a 256-texel 1D texture, linear filter, clamped): with
// p = clamp(c * 256 - 0.5, 0, 255), out.c = mix(ramp[floor(p)].c,
// ramp[floor(p) + 1].c, fract(p)) (set 0: binding 0 the back buffer,
// binding 1 the ramp, vec4 ramp[257], the last entry repeating the 256th,
// then the HDR parameters).
//
// `hdr`: then the HDR10 encoding of PresentPass::EncodeHdr, with the ramp
// only when it is on.
std::vector<uint32_t> FragmentShader(bool hdr) {
  Builder b;
  const uint32_t f = b.TypeFloat(), i = b.TypeInt();
  const uint32_t v2 = b.TypeVector(f, 2), v4 = b.TypeVector(f, 4);
  const uint32_t uv = b.Variable(v2, kInput);
  b.Decorate(uv, kDecoLocation, {0});
  const uint32_t color = b.Variable(v4, kOutput);
  b.Decorate(color, kDecoLocation, {0});
  const uint32_t imageType = b.TypeSampledImage(kDim2D);
  const uint32_t source = b.Variable(imageType, kUniformConstant);
  b.Decorate(source, kDecoDescriptorSet, {0});
  b.Decorate(source, kDecoBinding, {0});
  const uint32_t array = b.TypeArray(v4, 257, 16);
  const uint32_t block = b.TypeStruct({array, v4});
  b.Decorate(block, kDecoBlock);
  b.MemberDecorate(block, 0, kDecoOffset, 0);
  b.MemberDecorate(block, 1, kDecoOffset, kHdrParams);
  const uint32_t ramp = b.Variable(block, kUniform);
  b.Decorate(ramp, kDecoDescriptorSet, {0});
  b.Decorate(ramp, kDecoBinding, {1});

  const uint32_t coord = b.Op(OpLoad, v2, {uv});
  const uint32_t texel = b.Op(OpImageSampleImplicitLod, v4, {b.Op(OpLoad, imageType, {source}), coord});
  const uint32_t entryPtr = b.TypePointer(kUniform, v4);
  uint32_t out[3];
  for (uint32_t c = 0; c < 3; ++c) {
    const uint32_t v = b.Op(OpCompositeExtract, f, {texel, c});
    const uint32_t scaled = b.Op(OpFSub, f, {b.Op(OpFMul, f, {v, b.ConstFloat(256.0f)}), b.ConstFloat(0.5f)});
    const uint32_t p = b.Ext(f, GlslFClamp, {scaled, b.ConstFloat(0.0f), b.ConstFloat(255.0f)});
    const uint32_t lo = b.Ext(f, GlslFloor, {p});
    const uint32_t frac = b.Op(OpFSub, f, {p, lo});
    const uint32_t n = b.Op(OpConvertFToS, i, {lo});
    const uint32_t n1 = b.Op(OpIAdd, i, {n, b.ConstInt(1)});
    const uint32_t e0 = b.Op(OpLoad, v4, {b.Op(OpAccessChain, entryPtr, {ramp, b.ConstInt(0), n})});
    const uint32_t e1 = b.Op(OpLoad, v4, {b.Op(OpAccessChain, entryPtr, {ramp, b.ConstInt(0), n1})});
    out[c] = b.Ext(f, GlslFMix, {b.Op(OpCompositeExtract, f, {e0, c}), b.Op(OpCompositeExtract, f, {e1, c}), frac});
  }
  const uint32_t one = b.ConstFloat(1.0f), zero = b.ConstFloat(0.0f);
  const uint32_t ramped = b.Op(OpCompositeConstruct, v4, {out[0], out[1], out[2], one});
  if (!hdr) {
    b.Code(OpStore, {color, ramped});
    return b.Finish(kModelFragment, {uv, color}, true);
  }

  const auto splat = [&](uint32_t x) { return b.Op(OpCompositeConstruct, v4, {x, x, x, x}); };
  const uint32_t params = b.Op(OpLoad, v4, {b.Op(OpAccessChain, entryPtr, {ramp, b.ConstInt(1)})});
  const uint32_t white = b.Op(OpCompositeExtract, f, {params, 0});
  const uint32_t black = b.Op(OpCompositeExtract, f, {params, 1});
  const uint32_t rampOn = b.Op(OpCompositeExtract, f, {params, 2});
  uint32_t signal = b.Ext(v4, GlslFMix, {texel, ramped, splat(rampOn)});

  // Black level: (s - k) / (1 - k), clamped.
  const uint32_t lifted = b.Op(OpVectorTimesScalar, v4,
                               {b.Op(OpFSub, v4, {signal, splat(black)}), b.Op(OpFDiv, f, {one, b.Op(OpFSub, f, {one, black})})});
  signal = b.Ext(v4, GlslFClamp, {lifted, splat(zero), splat(one)});
  // Linear light, BT.2020, luminance / 10000.
  const uint32_t linear = b.Ext(v4, GlslPow, {signal, b.ConstVec4(kGamma, kGamma, kGamma, kGamma)});
  uint32_t wide[3];
  for (uint32_t c = 0; c < 3; ++c) {
    const uint32_t row = b.ConstVec4(kToBt2020[c][0], kToBt2020[c][1], kToBt2020[c][2], 0.0f);
    wide[c] = b.Ext(f, GlslFMax, {b.Op(OpFMul, f, {b.Op(OpDot, f, {row, linear}), white}), zero});
  }
  const uint32_t y = b.Op(OpCompositeConstruct, v4, {wide[0], wide[1], wide[2], zero});
  // PQ: ((c1 + c2 y^m1) / (1 + c3 y^m1))^m2.
  const uint32_t ym1 = b.Ext(v4, GlslPow, {y, b.ConstVec4(kPqM1, kPqM1, kPqM1, kPqM1)});
  const uint32_t num = b.Op(OpFAdd, v4, {b.ConstVec4(kPqC1, kPqC1, kPqC1, kPqC1), b.Op(OpVectorTimesScalar, v4, {ym1, b.ConstFloat(kPqC2)})});
  const uint32_t den = b.Op(OpFAdd, v4, {splat(one), b.Op(OpVectorTimesScalar, v4, {ym1, b.ConstFloat(kPqC3)})});
  const uint32_t pq = b.Ext(v4, GlslPow, {b.Op(OpFDiv, v4, {num, den}), b.ConstVec4(kPqM2, kPqM2, kPqM2, kPqM2)});
  const uint32_t result = b.Op(OpCompositeConstruct, v4,
                               {b.Op(OpCompositeExtract, f, {pq, 0}), b.Op(OpCompositeExtract, f, {pq, 1}),
                                b.Op(OpCompositeExtract, f, {pq, 2}), one});
  b.Code(OpStore, {color, result});
  return b.Finish(kModelFragment, {uv, color}, true);
}
}  // namespace

bool PresentPass::Create(Context* context, std::string* error) {
  ctx_ = context;
  VkDevice dev = ctx_->device();
  VkDescriptorSetLayoutBinding bindings[2]{};
  bindings[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  bindings[1] = {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  li.bindingCount = 2;
  li.pBindings = bindings;
  VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pli.setLayoutCount = 1;
  pli.pSetLayouts = &setLayout_;
  if (vkCreateDescriptorSetLayout(dev, &li, nullptr, &setLayout_) != VK_SUCCESS ||
      vkCreatePipelineLayout(dev, &pli, nullptr, &layout_) != VK_SUCCESS) {
    *error = "present pass layouts";
    return false;
  }

  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = si.minFilter = VK_FILTER_LINEAR;  // exact at texel centres when not scaled
  si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  si.maxLod = 0.0f;
  VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, Context::kFramesInFlight},
                                   {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, Context::kFramesInFlight}};
  VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pi.maxSets = Context::kFramesInFlight;
  pi.poolSizeCount = 2;
  pi.pPoolSizes = sizes;
  if (vkCreateSampler(dev, &si, nullptr, &sampler_) != VK_SUCCESS ||
      vkCreateDescriptorPool(dev, &pi, nullptr, &pool_) != VK_SUCCESS) {
    *error = "present pass samplers or pool";
    return false;
  }
  VkDescriptorSetLayout layouts[Context::kFramesInFlight];
  for (VkDescriptorSetLayout& l : layouts) l = setLayout_;
  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = pool_;
  ai.descriptorSetCount = Context::kFramesInFlight;
  ai.pSetLayouts = layouts;
  if (vkAllocateDescriptorSets(dev, &ai, sets_) != VK_SUCCESS) {
    *error = "present pass sets";
    return false;
  }
  static_assert(kRampBytes % 256 == 0);  // a multiple of any allowed offset alignment
  static_assert(kHdrParams + 16 <= kRampBytes);
  if (!ctx_->CreateBuffer(kRampBytes * Context::kFramesInFlight, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, &ramps_)) {
    *error = "present pass ramp buffer: " + ctx_->lastError();
    return false;
  }
  if (!CreatePipelines()) {
    *error = "present pass pipelines";
    return false;
  }
  return true;
}

// Both pipelines, for the context's current render pass (its colour format
// changes between SDR and HDR).
bool PresentPass::CreatePipelines() {
  VkDevice dev = ctx_->device();
  VkShaderModule vs = ctx_->CreateShader(VertexShader());
  VkShaderModule fs[2] = {ctx_->CreateShader(FragmentShader(false)), ctx_->CreateShader(FragmentShader(true))};
  bool ok = vs && fs[0] && fs[1];
  VkPipeline* out[2] = {&pipeline_, &hdrPipeline_};
  for (int k = 0; k < 2 && ok; ++k) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs,
                 "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs[k],
                 "main", nullptr};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &blend;
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dynamic;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount = 2;
    gp.pStages = stages;
    gp.pVertexInputState = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms;
    gp.pDepthStencilState = &ds;
    gp.pColorBlendState = &cb;
    gp.pDynamicState = &dy;
    gp.layout = layout_;
    gp.renderPass = ctx_->renderPass();
    ok = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, out[k]) == VK_SUCCESS;
  }
  if (vs) vkDestroyShaderModule(dev, vs, nullptr);
  for (VkShaderModule m : fs)
    if (m) vkDestroyShaderModule(dev, m, nullptr);
  pipelineRenderPass_ = ctx_->renderPassSerial();
  return ok;
}

void PresentPass::DestroyPipelines() {
  VkDevice dev = ctx_->device();
  if (pipeline_) vkDestroyPipeline(dev, pipeline_, nullptr);
  if (hdrPipeline_) vkDestroyPipeline(dev, hdrPipeline_, nullptr);
  pipeline_ = hdrPipeline_ = VK_NULL_HANDLE;
}

void PresentPass::Destroy() {
  if (!ctx_ || !ctx_->device()) return;
  VkDevice dev = ctx_->device();
  DestroyPipelines();
  if (pool_) vkDestroyDescriptorPool(dev, pool_, nullptr);
  if (sampler_) vkDestroySampler(dev, sampler_, nullptr);
  if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
  if (setLayout_) vkDestroyDescriptorSetLayout(dev, setLayout_, nullptr);
  ctx_->Destroy(&ramps_);
  pool_ = VK_NULL_HANDLE;
  sampler_ = VK_NULL_HANDLE;
  layout_ = VK_NULL_HANDLE;
  setLayout_ = VK_NULL_HANDLE;
  for (VkImageView& v : setViews_) v = VK_NULL_HANDLE;
  ctx_ = nullptr;
}

void PresentPass::SetRamp(const uint16_t* ramp) {
  // The identity (i * 257, as DXVK compares) changes nothing.
  bool identity = true;
  for (uint32_t c = 0; c < 3 && identity; ++c)
    for (uint32_t i = 0; i < 256 && identity; ++i) identity = ramp[c * 256 + i] == i * 257;
  std::lock_guard<std::mutex> lock(rampMutex_);
  std::memcpy(ramp_.data(), ramp, sizeof ramp_);
  active_.store(!identity, std::memory_order_relaxed);
}

void PresentPass::SetHdr(float whiteNits, int blackLevel) {
  whiteNits_.store(std::clamp(whiteNits, 10.0f, 10000.0f), std::memory_order_relaxed);
  blackLevel_.store(std::clamp(blackLevel, -64, 64), std::memory_order_relaxed);
}

float PresentPass::EncodeHdr(float signal, float whiteNits, int blackLevel) {
  const float k = -static_cast<float>(blackLevel) / 255.0f;
  const float s = std::clamp((signal - k) / (1.0f - k), 0.0f, 1.0f);
  const float y = std::max(std::pow(s, kGamma) * whiteNits / 10000.0f, 0.0f);  // grey: the matrix rows sum to 1
  const float ym1 = std::pow(y, kPqM1);
  return std::pow((kPqC1 + kPqC2 * ym1) / (1.0f + kPqC3 * ym1), kPqM2);
}

void PresentPass::Record(const Context::Frame& frame, VkImage source, VkImageView sourceView) {
  VkCommandBuffer cmd = frame.cmd;
  const uint32_t slot = frame.slot;
  const bool hdr = this->hdr();
  // The swap chain switched between SDR and HDR (the GPU is idle): the
  // pipelines are for the old render pass.
  if (pipelineRenderPass_ != ctx_->renderPassSerial()) {
    DestroyPipelines();
    CreatePipelines();
  }
  const VkExtent2D e = ctx_->extent();
  // This slot's last frame is done (BeginFrame waited for it): its copy of
  // the ramp and its set are free to change.
  {
    auto* to = reinterpret_cast<float*>(static_cast<uint8_t*>(ramps_.mapped) + kRampBytes * slot);
    std::lock_guard<std::mutex> lock(rampMutex_);
    for (uint32_t i = 0; i < 257; ++i)
      for (uint32_t c = 0; c < 4; ++c) to[i * 4 + c] = c < 3 ? ramp_[c * 256 + std::min(i, 255u)] / 65535.0f : 1.0f;
  }
  if (hdr) {
    float* p = reinterpret_cast<float*>(static_cast<uint8_t*>(ramps_.mapped) + kRampBytes * slot + kHdrParams);
    p[0] = whiteNits_.load(std::memory_order_relaxed) / 10000.0f;
    p[1] = -static_cast<float>(blackLevel_.load(std::memory_order_relaxed)) / 255.0f;
    p[2] = active() ? 1.0f : 0.0f;
    p[3] = 0.0f;
  }
  if (setViews_[slot] != sourceView) {
    VkDescriptorImageInfo ii{sampler_, sourceView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo bi{ramps_.buffer, 0, kRampBytes};
    VkWriteDescriptorSet w[2]{};
    for (VkWriteDescriptorSet& x : w) {
      x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      x.dstSet = sets_[slot];
      x.descriptorCount = 1;
    }
    w[0].dstBinding = 0;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[0].pImageInfo = &ii;
    w[1].dstBinding = 1;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    w[1].pBufferInfo = &bi;
    vkUpdateDescriptorSets(ctx_->device(), 2, w, 0, nullptr);
    setViews_[slot] = sourceView;
  }

  // The back buffer's drawing before this read.
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  b.image = source;
  b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);

  const float clear[4] = {0, 0, 0, 1};
  ctx_->BeginRenderPass(frame, clear);
  const VkViewport viewport{0, 0, static_cast<float>(e.width), static_cast<float>(e.height), 0, 1};
  const VkRect2D scissor{{0, 0}, e};
  vkCmdSetViewport(cmd, 0, 1, &viewport);
  vkCmdSetScissor(cmd, 0, 1, &scissor);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, hdr ? hdrPipeline_ : pipeline_);
  const uint32_t offset = static_cast<uint32_t>(kRampBytes * slot);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &sets_[slot], 1, &offset);
  vkCmdDraw(cmd, 3, 1, 0, 0);
  vkCmdEndRenderPass(cmd);

  // The next frame draws to the back buffer after this read.
  b.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
  b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                       0, nullptr, 0, nullptr, 1, &b);
}

}  // namespace t3r::render::vk
