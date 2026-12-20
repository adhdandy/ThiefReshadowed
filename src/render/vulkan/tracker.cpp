// The state tracker (see tracker.h).
#include "render/vulkan/tracker.h"

#include "render/vulkan/fixed.h"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace t3r::render::vk {
namespace {

// Direct3D 8 render states and texture stage states the tracker reads.
enum : uint32_t {
  kRsZEnable = 7,
  kRsFillMode = 8,
  kRsShadeMode = 9,
  kRsZWriteEnable = 14,
  kRsAlphaTestEnable = 15,
  kRsSrcBlend = 19,
  kRsDestBlend = 20,
  kRsCullMode = 22,
  kRsZFunc = 23,
  kRsAlphaRef = 24,
  kRsAlphaFunc = 25,
  kRsAlphaBlendEnable = 27,
  kRsFogEnable = 28,
  kRsFogColor = 34,
  kRsFogTableMode = 35,
  kRsStencilEnable = 52,
  kRsStencilFail = 53,
  kRsStencilZFail = 54,
  kRsStencilPass = 55,
  kRsStencilFunc = 56,
  kRsStencilRef = 57,
  kRsStencilMask = 58,
  kRsStencilWriteMask = 59,
  kRsTextureFactor = 60,
  kRsColorWriteEnable = 168,
  kRsBlendOp = 171,

  kTssColorOp = 1,
  kTssColorArg1 = 2,
  kTssColorArg2 = 3,
  kTssAlphaOp = 4,
  kTssAlphaArg1 = 5,
  kTssAlphaArg2 = 6,
  kTssTexCoordIndex = 11,
  kTssAddressU = 13,
  kTssAddressV = 14,
  kTssMagFilter = 16,
  kTssMinFilter = 17,
  kTssMipFilter = 18,
  kTssMipLodBias = 19,
  kTssMaxAnisotropy = 21,
  kTssAddressW = 25,
};

constexpr VkDeviceSize kRingBytes = 8u << 20;
constexpr uint32_t kSetsPerPool = 1024;
constexpr uint32_t kVsBlock = (sm1::kVertexConstants + 1) * 16;
constexpr uint32_t kPsBlock = (sm1::kPixelConstants + 1) * 16;

// D3D8's numbering is Vulkan's plus one for compare, stencil and blend ops.
VkCompareOp CompareOp(uint32_t d3d) { return static_cast<VkCompareOp>(std::clamp<uint32_t>(d3d, 1, 8) - 1); }
VkStencilOp StencilOp(uint32_t d3d) { return static_cast<VkStencilOp>(std::clamp<uint32_t>(d3d, 1, 8) - 1); }
VkBlendOp BlendOp(uint32_t d3d) { return static_cast<VkBlendOp>(std::clamp<uint32_t>(d3d, 1, 5) - 1); }

// D3DBLEND. The swap chain stands for an X8R8G8B8 back buffer, whose alpha
// reads as 1.
VkBlendFactor BlendFactor(uint32_t d3d, bool targetAlpha) {
  switch (d3d) {
    case 1: return VK_BLEND_FACTOR_ZERO;
    case 2: return VK_BLEND_FACTOR_ONE;
    case 3: return VK_BLEND_FACTOR_SRC_COLOR;
    case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return targetAlpha ? VK_BLEND_FACTOR_DST_ALPHA : VK_BLEND_FACTOR_ONE;
    case 8: return targetAlpha ? VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : VK_BLEND_FACTOR_ZERO;
    case 9: return VK_BLEND_FACTOR_DST_COLOR;
    case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    default: return VK_BLEND_FACTOR_ONE;
  }
}

VkPrimitiveTopology Topology(uint32_t d3d) {
  switch (d3d) {
    case 1: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case 2: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case 3: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case 5: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case 6: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  }
}
uint32_t VertexCount(uint32_t d3d, uint32_t prims) {
  switch (d3d) {
    case 1: return prims;
    case 2: return prims * 2;
    case 3: return prims + 1;
    case 4: return prims * 3;
    default: return prims + 2;  // strips and fans
  }
}

VkSamplerAddressMode AddressMode(uint32_t d3d) {
  switch (d3d) {
    case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 3: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case 4: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;  // MIRRORONCE: needs an extension
    default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
  }
}

size_t Fnv(const void* p, size_t n) {
  const uint8_t* b = static_cast<const uint8_t*>(p);
  uint64_t h = 1469598103934665603ull;
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
  return static_cast<size_t>(h);
}
}  // namespace

struct Tracker::VertexShader {
  std::vector<uint32_t> code;
  std::vector<VkVertexInputAttributeDescription> attributes;
  VkShaderModule modules[2] = {};  // smooth, flat colours
};
struct Tracker::PixelShader {
  std::vector<uint32_t> code;
  std::unordered_map<uint32_t, VkShaderModule> modules;  // by options
};

void Tracker::FogColor(float* rgb) const {
  const uint32_t c = rs_[kRsFogColor];
  rgb[0] = ((c >> 16) & 0xFF) / 255.0f;
  rgb[1] = ((c >> 8) & 0xFF) / 255.0f;
  rgb[2] = (c & 0xFF) / 255.0f;
}

bool Tracker::PipelineKey::operator==(const PipelineKey& o) const { return std::memcmp(this, &o, sizeof o) == 0; }
size_t Tracker::KeyHash::operator()(const PipelineKey& k) const {
  static_assert(sizeof(PipelineKey) == 36, "no padding: the key is hashed as bytes");
  return Fnv(&k, sizeof k);
}
bool Tracker::SamplerKey::operator==(const SamplerKey& o) const { return std::memcmp(this, &o, sizeof o) == 0; }
size_t Tracker::SamplerHash::operator()(const SamplerKey& k) const { return Fnv(&k, sizeof k); }

Tracker::Tracker(Context* context) : ctx_(context) {}
Tracker::~Tracker() { Shutdown(); }

bool Tracker::Fail(const std::string& what) {
  error_ = what;
  return false;
}

bool Tracker::Init(std::string* error, uint32_t width, uint32_t height, uint32_t format) {
  VkDevice dev = ctx_->device();
  VkDescriptorSetLayoutBinding b[2 + sm1::kStages]{};
  b[0] = {sm1::kBindingVertexConstants, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT,
          nullptr};
  b[1] = {sm1::kBindingPixelConstants, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
          nullptr};
  for (uint32_t i = 0; i < sm1::kStages; ++i)
    b[2 + i] = {sm1::kBindingTexture0 + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                nullptr};
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  li.bindingCount = 2 + sm1::kStages;
  li.pBindings = b;
  VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pi.setLayoutCount = 1;
  pi.pSetLayouts = &setLayout_;
  if (vkCreateDescriptorSetLayout(dev, &li, nullptr, &setLayout_) != VK_SUCCESS ||
      vkCreatePipelineLayout(dev, &pi, nullptr, &layout_) != VK_SUCCESS) {
    *error = "tracker layouts";
    return false;
  }

  // The images an empty stage reads: (0, 0, 0, 0), 2D and cube, under a
  // pixel shader; white (1, 1, 1, 1) under fixed function, as D3D does.
  Image* const empty[3] = {&zero2D_, &zeroCube_, &white2D_};
  for (int e = 0; e < 3; ++e) {
    const bool cube = e == 1;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_B8G8R8A8_UNORM;
    ii.extent = {1, 1, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = cube ? 6 : 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!ctx_->CreateImage(ii, VK_IMAGE_ASPECT_COLOR_BIT, cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D,
                           empty[e])) {
      *error = ctx_->lastError();
      return false;
    }
  }
  Buffer zeros;
  if (!ctx_->CreateBuffer(4 * 7, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, &zeros)) {
    *error = ctx_->lastError();
    return false;
  }
  std::memset(zeros.mapped, 0, 4 * 6);
  std::memset(static_cast<uint8_t*>(zeros.mapped) + 4 * 6, 0xFF, 4);  // white, after the zeros
  ctx_->Submit([&](VkCommandBuffer cmd) {
    for (int e = 0; e < 3; ++e) {
      const bool cube = e == 1;
      const Image& img = *empty[e];
      const uint32_t layers = cube ? 6 : 1;
      VkImageMemoryBarrier bar{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      bar.srcQueueFamilyIndex = bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      bar.image = img.image;
      bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
      bar.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      bar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                           nullptr, 1, &bar);
      VkBufferImageCopy copy{};
      copy.bufferOffset = e == 2 ? 4 * 6 : 0;
      copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, layers};
      copy.imageExtent = {1, 1, 1};
      vkCmdCopyBufferToImage(cmd, zeros.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
      bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr,
                           0, nullptr, 1, &bar);
    }
  });
  ctx_->Destroy(&zeros);

  // Render passes: colour (B8G8R8A8, kept in GENERAL) with or without the
  // depth/stencil buffer. Everything loads and stores: clears are
  // vkCmdClearAttachments, as D3D's Clear can come at any point. The
  // dependencies cover a target sampled after it was drawn, drawn after it
  // was sampled, and the copy to the swap chain.
  for (int withDepth = 0; withDepth < 2; ++withDepth) {
    VkAttachmentDescription att[2]{};
    att[0].format = VK_FORMAT_B8G8R8A8_UNORM;
    att[0].samples = VK_SAMPLE_COUNT_1_BIT;
    att[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[0].initialLayout = att[0].finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    att[1] = att[0];
    att[1].format = ctx_->depthFormat();
    att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[1].initialLayout = att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference color{0, VK_IMAGE_LAYOUT_GENERAL};
    VkAttachmentReference depth{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &color;
    sub.pDepthStencilAttachment = withDepth ? &depth : nullptr;
    const VkPipelineStageFlags attachments = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                             VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                             VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    const VkAccessFlags attachmentAccess =
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = attachments | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[0].srcAccessMask = attachmentAccess | VK_ACCESS_TRANSFER_WRITE_BIT;
    deps[0].dstStageMask = attachments | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[0].dstAccessMask = attachmentAccess | VK_ACCESS_SHADER_READ_BIT;
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = attachments;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].dstStageMask = attachments | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].dstAccessMask = attachmentAccess | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ri.attachmentCount = withDepth ? 2 : 1;
    ri.pAttachments = att;
    ri.subpassCount = 1;
    ri.pSubpasses = &sub;
    ri.dependencyCount = 2;
    ri.pDependencies = deps;
    if (vkCreateRenderPass(dev, &ri, nullptr, &passes_[withDepth]) != VK_SUCCESS) {
      *error = "tracker render pass";
      return false;
    }
  }

  // The back buffer and the depth/stencil buffer (cleared to 1 / 0).
  if (!backBuffer_.CreateRenderTarget(ctx_, format, width, height)) {
    *error = "back buffer: " + ctx_->lastError();
    return false;
  }
  if (!CreateDepth(width, height, error)) return false;
  target_ = &backBuffer_;
  if (!present_.Create(ctx_, error)) return false;
  std::string missing;  // not fatal: the game runs without
  taa_.Create(ctx_, &missing);

  for (Slot& s : slots_) {
    if (!ctx_->CreateBuffer(kRingBytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, &s.ring) ||
        !ctx_->CreateBuffer(kRingBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true, &s.vertices)) {
      *error = ctx_->lastError();
      return false;
    }
  }
  ResetState();
  resizeWidth_ = ctx_->extent().width;
  resizeHeight_ = ctx_->extent().height;
  worker_ = std::thread([this] { Work(); });
  return true;
}

// The depth/stencil buffer (D3D's auto depth surface), cleared to 1 / 0.
bool Tracker::CreateDepth(uint32_t width, uint32_t height, std::string* error) {
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = ctx_->depthFormat();
  ii.extent = {width, height, 1};
  ii.mipLevels = 1;
  ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (ctx_->depthSampled()) ii.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
  if (!ctx_->CreateImage(ii, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, VK_IMAGE_VIEW_TYPE_2D,
                         &depth_)) {
    *error = "depth buffer: " + ctx_->lastError();
    return false;
  }
  depthWidth_ = width;
  depthHeight_ = height;
  ctx_->Submit([&](VkCommandBuffer cmd) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = depth_.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
    const VkClearDepthStencilValue one{1.0f, 0};
    vkCmdClearDepthStencilImage(cmd, depth_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &one, 1,
                                &b.subresourceRange);
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &b);
  });
  return true;
}

// Reset to another back-buffer size: new back buffer and depth buffer, the
// back buffer bound again. Waits for the GPU.
bool Tracker::ResizeTargets(uint32_t width, uint32_t height, uint32_t format) {
  if (inFrame_) return Fail("ResizeTargets in a frame");
  Finish();  // the worker is idle and the GPU done: nothing reads the old targets
  backBuffer_.Destroy();
  shrunk_.clear();
  ctx_->Destroy(&depth_);
  present_.Forget();
  taa_.Reset();
  std::string error;
  if (!backBuffer_.CreateRenderTarget(ctx_, format, width, height)) return Fail("back buffer: " + ctx_->lastError());
  if (!CreateDepth(width, height, &error)) return Fail(error);
  SetRenderTarget(nullptr, true);
  return true;
}

void Tracker::Shutdown() {
  if (worker_.joinable()) {
    Job stop;
    stop.kind = Job::kStop;
    Post(stop);
    worker_.join();
  }
  VkDevice dev = ctx_->device();
  if (!dev) return;
  vkDeviceWaitIdle(dev);
  for (auto& [k, p] : pipelines_) vkDestroyPipeline(dev, p, nullptr);
  for (auto& [k, s] : samplers_) vkDestroySampler(dev, s, nullptr);
  pipelines_.clear();
  samplers_.clear();
  for (auto& vs : vertexShaders_)
    for (VkShaderModule m : vs->modules)
      if (m) vkDestroyShaderModule(dev, m, nullptr);
  for (auto& ps : pixelShaders_)
    for (auto& [k, m] : ps->modules) vkDestroyShaderModule(dev, m, nullptr);
  vertexShaders_.clear();
  pixelShaders_.clear();
  for (Slot& s : slots_) {
    for (VkDescriptorPool p : s.pools) vkDestroyDescriptorPool(dev, p, nullptr);
    s.pools.clear();
    ctx_->Destroy(&s.ring);
    ctx_->Destroy(&s.vertices);
  }
  ctx_->Destroy(&zero2D_);
  ctx_->Destroy(&zeroCube_);
  ctx_->Destroy(&white2D_);
  ctx_->Destroy(&depth_);
  present_.Destroy();
  taa_.Destroy();
  backBuffer_.Destroy();
  shrunk_.clear();
  for (VkRenderPass& p : passes_) {
    if (p) vkDestroyRenderPass(dev, p, nullptr);
    p = VK_NULL_HANDLE;
  }
  if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
  if (setLayout_) vkDestroyDescriptorSetLayout(dev, setLayout_, nullptr);
  layout_ = VK_NULL_HANDLE;
  setLayout_ = VK_NULL_HANDLE;
}

// Direct3D 8's defaults (the state after CreateDevice).
void Tracker::ResetState() {
  std::memset(rs_, 0, sizeof rs_);
  rs_[kRsZEnable] = 1;
  rs_[kRsFillMode] = 3;   // solid
  rs_[kRsShadeMode] = 2;  // Gouraud
  rs_[kRsZWriteEnable] = 1;
  rs_[kRsSrcBlend] = 2;   // one
  rs_[kRsDestBlend] = 1;  // zero
  rs_[kRsCullMode] = 3;   // CCW
  rs_[kRsZFunc] = 4;      // less-equal
  rs_[kRsAlphaFunc] = 8;  // always
  rs_[kRsStencilFail] = rs_[kRsStencilZFail] = rs_[kRsStencilPass] = 1;  // keep
  rs_[kRsStencilFunc] = 8;
  rs_[kRsStencilMask] = rs_[kRsStencilWriteMask] = 0xFFFFFFFFu;
  rs_[kRsColorWriteEnable] = 0xF;
  rs_[kRsBlendOp] = 1;  // add
  for (float* m : {world_, view_, projection_}) {
    std::memset(m, 0, 64);
    m[0] = m[5] = m[10] = m[15] = 1;
  }
  std::memset(tss_, 0, sizeof tss_);
  for (uint32_t s = 0; s < sm1::kStages; ++s) {
    tss_[s][kTssColorOp] = s == 0 ? 4 : 1;  // modulate / disable
    tss_[s][kTssColorArg1] = tss_[s][kTssAlphaArg1] = 2;  // texture
    tss_[s][kTssColorArg2] = tss_[s][kTssAlphaArg2] = 1;  // current
    tss_[s][kTssAlphaOp] = s == 0 ? 2 : 1;  // select arg 1 / disable
    tss_[s][kTssTexCoordIndex] = s;
    tss_[s][kTssAddressU] = tss_[s][kTssAddressV] = tss_[s][kTssAddressW] = 1;  // wrap
    tss_[s][kTssMagFilter] = tss_[s][kTssMinFilter] = 1;                         // point
    tss_[s][kTssMaxAnisotropy] = 1;
  }
}

uint32_t Tracker::CreateVertexShader(const uint32_t* decl, const uint32_t* code, size_t words) {
  auto vs = std::make_unique<VertexShader>();
  uint32_t offset = 0;
  for (size_t i = 0;; ++i) {
    const uint32_t t = decl[i];
    if (t == 0xFFFFFFFFu) break;
    switch (t >> 29) {
      case 0: break;  // nop
      case 1:         // stream
        if ((t & 0xF) != 0) return Fail("vertex declaration: only stream 0"), 0;
        break;
      case 2:  // stream data
        if (t & 0x10000000u) {
          offset += ((t >> 16) & 0xF) * 4;  // skip
        } else {
          static const VkFormat formats[] = {
              VK_FORMAT_R32_SFLOAT,          VK_FORMAT_R32G32_SFLOAT,    VK_FORMAT_R32G32B32_SFLOAT,
              VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_B8G8R8A8_UNORM,   VK_FORMAT_R8G8B8A8_USCALED,
              VK_FORMAT_R16G16_SSCALED,      VK_FORMAT_R16G16B16A16_SSCALED};
          static const uint32_t sizes[] = {4, 8, 12, 16, 4, 4, 4, 8};
          const uint32_t type = (t >> 16) & 0xF;
          if (type >= 8) return Fail("vertex declaration: data type"), 0;
          vs->attributes.push_back({t & 0x1F, 0, formats[type], offset});
          offset += sizes[type];
        }
        break;
      case 4:  // constants loaded with the shader: (count) 4-dword constants follow
        i += ((t >> 25) & 0xF) * 4;
        break;
      default:
        return Fail("vertex declaration: token"), 0;
    }
  }
  std::string error;
  std::vector<uint32_t> probe;
  if (!sm1::Translate(code, words, sm1::Options{}, &probe, &error)) return Fail("vertex shader: " + error), 0;
  vs->code.assign(code, code + words);
  vertexShaders_.push_back(std::move(vs));
  return static_cast<uint32_t>(vertexShaders_.size());
}

uint32_t Tracker::CreatePixelShader(const uint32_t* code, size_t words) {
  std::string error;
  std::vector<uint32_t> probe;
  if (!sm1::Translate(code, words, sm1::Options{}, &probe, &error)) return Fail("pixel shader: " + error), 0;
  auto ps = std::make_unique<PixelShader>();
  ps->code.assign(code, code + words);
  pixelShaders_.push_back(std::move(ps));
  return static_cast<uint32_t>(pixelShaders_.size());
}

VkShaderModule Tracker::VertexModule(VertexShader& vs, bool flat) {
  VkShaderModule& m = vs.modules[flat ? 1 : 0];
  if (m) return m;
  sm1::Options o;
  o.flatColors = flat;
  std::vector<uint32_t> spirv;
  std::string error;
  if (!sm1::Translate(vs.code.data(), vs.code.size(), o, &spirv, &error)) return Fail(error), VK_NULL_HANDLE;
  m = ctx_->CreateShader(spirv);
  return m;
}

VkShaderModule Tracker::PixelModule(PixelShader& ps, const sm1::Options& o) {
  uint32_t key = o.alphaFunc | (o.flatColors ? 0x100u : 0u) | (o.fog ? 0x200u : 0u);
  for (uint32_t i = 0; i < sm1::kStages; ++i)
    if (o.texture[i] == sm1::TextureKind::kCube) key |= 0x1000u << i;
  auto it = ps.modules.find(key);
  if (it != ps.modules.end()) return it->second;
  std::vector<uint32_t> spirv;
  std::string error;
  if (!sm1::Translate(ps.code.data(), ps.code.size(), o, &spirv, &error)) return Fail(error), VK_NULL_HANDLE;
  VkShaderModule m = ctx_->CreateShader(spirv);
  ps.modules.emplace(key, m);
  return m;
}

VkPipeline Tracker::Pipeline(const PipelineKey& k) {
  auto it = pipelines_.find(k);
  if (it != pipelines_.end()) return it->second;

  VertexShader& vs = *vertexShaders_[k.vs - 1];
  sm1::Options po;
  po.alphaFunc = k.alphaFunc;
  po.flatColors = k.flat != 0;
  po.fog = k.fog != 0;
  for (uint32_t i = 0; i < sm1::kStages; ++i)
    if (k.cubeStages & (1u << i)) po.texture[i] = sm1::TextureKind::kCube;
  VkShaderModule vm = VertexModule(vs, k.flat != 0);
  VkShaderModule pm = PixelModule(*pixelShaders_[k.ps - 1], po);
  if (!vm || !pm) return VK_NULL_HANDLE;

  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main",
               nullptr};
  stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, pm,
               "main", nullptr};
  VkVertexInputBindingDescription binding{0, k.stride, VK_VERTEX_INPUT_RATE_VERTEX};
  VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  vi.vertexBindingDescriptionCount = 1;
  vi.pVertexBindingDescriptions = &binding;
  vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(vs.attributes.size());
  vi.pVertexAttributeDescriptions = vs.attributes.data();
  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = static_cast<VkPrimitiveTopology>(k.topology);
  VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vp.viewportCount = 1;
  vp.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = k.fill == 3 || !ctx_->features().fillModeNonSolid ? VK_POLYGON_MODE_FILL
                   : k.fill == 2                                     ? VK_POLYGON_MODE_LINE
                                                                     : VK_POLYGON_MODE_POINT;
  // Direct3D's front faces are clockwise on screen. With the flipped
  // viewport Vulkan sees the same screen winding, so D3DCULL_CCW culls the
  // back faces of a clockwise front.
  rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
  rs.cullMode = k.cull == 3 ? VK_CULL_MODE_BACK_BIT : k.cull == 2 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE;
  rs.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  ds.depthTestEnable = k.depthTest;
  ds.depthWriteEnable = k.depthTest && k.depthWrite;
  ds.depthCompareOp = CompareOp(k.depthFunc);
  ds.stencilTestEnable = k.stencilEnable;
  ds.front.failOp = StencilOp(k.stencilFail);
  ds.front.passOp = StencilOp(k.stencilPass);
  ds.front.depthFailOp = StencilOp(k.stencilZFail);
  ds.front.compareOp = CompareOp(k.stencilFunc);
  ds.back = ds.front;
  ds.depthBoundsTestEnable = k.depthBounds;
  VkPipelineColorBlendAttachmentState blend{};
  blend.blendEnable = k.blendEnable;
  const bool targetAlpha = (k.target & 2) != 0;
  blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = BlendFactor(k.srcBlend, targetAlpha);
  blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = BlendFactor(k.dstBlend, targetAlpha);
  if (k.srcBlend == 12 || k.srcBlend == 13) {  // BOTHSRCALPHA / BOTHINVSRCALPHA
    const bool inv = k.srcBlend == 13;
    blend.srcColorBlendFactor = blend.srcAlphaBlendFactor =
        inv ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_SRC_ALPHA;
    blend.dstColorBlendFactor = blend.dstAlphaBlendFactor =
        inv ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  }
  blend.colorBlendOp = blend.alphaBlendOp = BlendOp(k.blendOp);
  blend.colorWriteMask = k.writeMask;
  VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  cb.attachmentCount = 1;
  cb.pAttachments = &blend;
  const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                    VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
                                    VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_DEPTH_BOUNDS};
  VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dy.dynamicStateCount = static_cast<uint32_t>(std::size(dynamic)) - (k.depthBounds ? 0 : 1);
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
  gp.renderPass = passes_[k.target & 1];
  VkPipeline p = VK_NULL_HANDLE;
  if (vkCreateGraphicsPipelines(ctx_->device(), VK_NULL_HANDLE, 1, &gp, nullptr, &p) != VK_SUCCESS)
    return Fail("vkCreateGraphicsPipelines"), VK_NULL_HANDLE;
  ++stats_.pipelines;
  pipelines_.emplace(k, p);
  return p;
}

size_t Tracker::SetHash::operator()(const SetKey& k) const {
  // FNV-1a over the bytes (SetKey has no padding).
  const auto* p = reinterpret_cast<const uint8_t*>(&k);
  size_t h = 2166136261u;
  for (size_t i = 0; i < sizeof k; ++i) h = (h ^ p[i]) * 16777619u;
  return h;
}

VkSampler Tracker::Sampler(uint32_t stage) {
  const uint32_t* t = tss_[stage];
  SamplerKey key{{t[kTssAddressU], t[kTssAddressV], t[kTssAddressW]},
                 t[kTssMagFilter], t[kTssMinFilter], t[kTssMipFilter], t[kTssMipLodBias], t[kTssMaxAnisotropy]};
  auto it = samplers_.find(key);
  if (it != samplers_.end()) return it->second;
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = key.mag >= 2 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;  // linear or anisotropic
  si.minFilter = key.min >= 2 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  si.mipmapMode = key.mip == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
  si.addressModeU = AddressMode(key.address[0]);
  si.addressModeV = AddressMode(key.address[1]);
  si.addressModeW = AddressMode(key.address[2]);
  std::memcpy(&si.mipLodBias, &key.bias, 4);
  si.minLod = 0;
  si.maxLod = key.mip == 0 ? 0.0f : VK_LOD_CLAMP_NONE;  // D3DTEXF_NONE: the top level only
  if ((key.min == 3 || key.mag == 3) && key.anisotropy > 1 && ctx_->features().samplerAnisotropy) {
    si.anisotropyEnable = VK_TRUE;
    si.maxAnisotropy = std::min(static_cast<float>(key.anisotropy), ctx_->properties().limits.maxSamplerAnisotropy);
  }
  si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  VkSampler s = VK_NULL_HANDLE;
  vkCreateSampler(ctx_->device(), &si, nullptr, &s);
  samplers_.emplace(key, s);
  return s;
}

// --- State ---
void Tracker::SetRenderState(uint32_t state, uint32_t value) {
  if (state >= kRenderStates) return;
  rs_[state] = value;
  if (state == kRsStencilRef || state == kRsStencilMask || state == kRsStencilWriteMask) stencilDirty_ = true;
  if (state == kRsAlphaRef || state == kRsFogColor) psConstDirty_ = fixedPsConstDirty_ = true;
  if (state == kRsTextureFactor) fixedPsConstDirty_ = true;
}
void Tracker::SetTextureStageState(uint32_t stage, uint32_t type, uint32_t value) {
  if (stage >= sm1::kStages || type >= kStageStates) return;
  if (tss_[stage][type] == value) return;
  tss_[stage][type] = value;
  // Samplers live in the set.
  if ((type >= kTssAddressU && type <= kTssMaxAnisotropy) || type == kTssAddressW) setDirty_ = true;
  if (type >= kTssColorOp && type <= kTssAlphaArg2) fixedPsKeyDirty_ = true;
  if (type == kTssTexCoordIndex) fixedVsKeyDirty_ = true;
}
void Tracker::SetVertexShader(uint32_t handle) {
  vs_ = handle;
  fvf_ = 0;
}
void Tracker::SetFVF(uint32_t fvf) {
  if (fvf != fvf_) fixedVsKeyDirty_ = true;
  fvf_ = fvf;
  vs_ = 0;
}
float* Tracker::Matrix(uint32_t type) {
  switch (type) {
    case 2: return view_;
    case 3: return projection_;
    case 256: return world_;
    default: return nullptr;  // texture transforms: not used
  }
}
void Tracker::SetTransform(uint32_t type, const float* matrix) {
  if (float* m = Matrix(type)) {
    std::memcpy(m, matrix, 64);
    fixedVsConstDirty_ = true;
  }
}
void Tracker::GetTransform(uint32_t type, float* matrix) const {
  if (const float* m = const_cast<Tracker*>(this)->Matrix(type)) std::memcpy(matrix, m, 64);
}

uint32_t Tracker::FixedVertex() {
  if (!fixedVsKeyDirty_) return fixedVs_;
  uint64_t key = fvf_;
  for (uint32_t s = 0; s < sm1::kStages; ++s) key |= uint64_t{tss_[s][kTssTexCoordIndex] & 0xF} << (32 + 4 * s);
  auto it = fixedVertex_.find(key);
  if (it == fixedVertex_.end()) {
    uint32_t index[sm1::kStages];
    for (uint32_t s = 0; s < sm1::kStages; ++s) index[s] = tss_[s][kTssTexCoordIndex];
    fixed::VertexProgram p;
    std::string error;
    uint32_t handle = 0;
    if (fixed::VertexShaderFor(fvf_, index, &p, &error)) {
      handle = CreateVertexShader(p.declaration.data(), p.code.data(), p.code.size());
    } else {
      Fail("fixed-function vertex shader: " + error);
    }
    ++stats_.fixedShaders;
    it = fixedVertex_.emplace(key, handle).first;
  }
  fixedVs_ = it->second;
  fixedVsKeyDirty_ = false;
  return fixedVs_;
}

uint32_t Tracker::FixedPixel() {
  if (!fixedPsKeyDirty_) return fixedPs_;
  std::string key;
  for (uint32_t s = 0; s < sm1::kStages; ++s)
    for (uint32_t t = kTssColorOp; t <= kTssAlphaArg2; ++t) key.push_back(static_cast<char>(tss_[s][t]));
  auto it = fixedPixel_.find(key);
  if (it == fixedPixel_.end()) {
    uint32_t unsupported = 0;
    const std::vector<uint32_t> code = fixed::PixelShaderFor(tss_, &unsupported);
    stats_.unsupportedOps += unsupported;
    ++stats_.fixedShaders;
    it = fixedPixel_.emplace(key, CreatePixelShader(code.data(), code.size())).first;
  }
  fixedPs_ = it->second;
  fixedPsKeyDirty_ = false;
  return fixedPs_;
}
void Tracker::SetPixelShader(uint32_t handle) { ps_ = handle; }
void Tracker::SetVertexShaderConstants(uint32_t reg, const void* data, uint32_t count) {
  if (reg >= sm1::kVertexConstants) return;
  count = std::min(count, sm1::kVertexConstants - reg);
  std::memcpy(vsConst_ + reg * 4, data, count * 16);
  vsConstDirty_ = true;
}
void Tracker::SetPixelShaderConstants(uint32_t reg, const void* data, uint32_t count) {
  if (reg >= sm1::kPixelConstants) return;
  count = std::min(count, sm1::kPixelConstants - reg);
  std::memcpy(psConst_ + reg * 4, data, count * 16);
  psConstDirty_ = true;
}
void Tracker::SetTexture(uint32_t stage, TextureResource* texture) {
  if (stage >= sm1::kStages || textures_[stage] == texture) return;
  textures_[stage] = texture;
  setDirty_ = true;
}
void Tracker::SetStreamSource(BufferResource* buffer, uint32_t stride) {
  stream_ = buffer;
  stride_ = stride;
}
void Tracker::SetIndices(BufferResource* buffer, uint32_t baseVertex) {
  indices_ = buffer;
  baseVertex_ = baseVertex;
}
void Tracker::SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height, float minZ, float maxZ) {
  // Direct3D's +y up through a negative height, and its pixel centres on
  // integers: the viewport moves half a pixel right and down.
  const float half = 0.5f;
  viewport_ = {static_cast<float>(x) + half, static_cast<float>(y + height) + half, static_cast<float>(width),
               -static_cast<float>(height), minZ, maxZ};
  scissor_ = {{static_cast<int32_t>(x), static_cast<int32_t>(y)}, {width, height}};
  viewportDirty_ = true;
  vpX_ = x;
  vpY_ = y;
  vpWidth_ = width;
  vpHeight_ = height;
  fixedVsConstDirty_ = true;
}

void Tracker::SetRenderTarget(TextureResource* color, bool depth) {
  EndPass();
  target_ = color ? color : &backBuffer_;
  useDepth_ = depth && target_->width(0) <= depthWidth_ && target_->height(0) <= depthHeight_;
  SetViewport(0, 0, target_->width(0), target_->height(0), 0, 1);
}

bool Tracker::EnsurePass() {
  if (passOpen_) return true;
  if (!inFrame_) return Fail("draw outside a frame");
  VkRenderPass pass = passes_[useDepth_ ? 1 : 0];
  VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  bi.renderPass = pass;
  bi.framebuffer = target_->Framebuffer(pass, useDepth_ ? depth_.view : VK_NULL_HANDLE);
  bi.renderArea = {{0, 0}, {target_->width(0), target_->height(0)}};
  cmds_->BeginRenderPass(bi.renderPass, bi.framebuffer, bi.renderArea.extent.width, bi.renderArea.extent.height);
  target_->Use(ctx_->recordingSerial());
  passOpen_ = true;
  return true;
}

void Tracker::EndPass() {
  if (!passOpen_) return;
  cmds_->EndRenderPass();
  passOpen_ = false;
}

// --- Transfers on render targets ---
void Tracker::TransferBarrier(VkCommandBuffer cmd, bool before) {
  constexpr VkPipelineStageFlags kDraw = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  constexpr VkAccessFlags kDrawAccess = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                        VK_ACCESS_SHADER_READ_BIT;
  VkMemoryBarrier m{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  if (before) {
    m.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    m.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, kDraw | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &m, 0,
                         nullptr, 0, nullptr);
  } else {
    m.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    m.dstAccessMask = kDrawAccess | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         kDraw | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, nullptr, 0,
                         nullptr);
  }
}

bool Tracker::RecordTransfer(const std::function<void(VkCommandBuffer)>& record, bool wait) {
  if (!inFrame_) {
    Drain();  // after what was sent before
    return ctx_->Submit(record) || Fail(ctx_->lastError());
  }
  EndPass();
  cmds_->Call(record);
  if (!wait) return true;
  ctx_->WaitSerial(Send(Job::kFlush));
  // A new command buffer: everything is bound again.
  vsConstDirty_ = psConstDirty_ = setDirty_ = viewportDirty_ = stencilDirty_ = depthBoundsDirty_ = true;
  boundStream_ = boundIndices_ = VK_NULL_HANDLE;
  bound_ = VK_NULL_HANDLE;
  return true;
}

bool Tracker::CopyTarget(TextureResource* src, const int32_t* rect, TextureResource* dst, int32_t x, int32_t y) {
  if (!src) src = &backBuffer_;
  if (!dst) dst = &backBuffer_;
  if (src == dst) return Fail("CopyTarget onto itself");
  const int32_t sw = static_cast<int32_t>(src->width(0)), sh = static_cast<int32_t>(src->height(0));
  int32_t x0 = 0, y0 = 0, x1 = sw, y1 = sh;
  if (rect) {
    x0 = std::clamp(rect[0], 0, sw);
    y0 = std::clamp(rect[1], 0, sh);
    x1 = std::clamp(rect[2], 0, sw);
    y1 = std::clamp(rect[3], 0, sh);
  }
  // Clipped to the destination.
  if (x < 0) x0 -= x, x = 0;
  if (y < 0) y0 -= y, y = 0;
  x1 = std::min(x1, x0 + static_cast<int32_t>(dst->width(0)) - x);
  y1 = std::min(y1, y0 + static_cast<int32_t>(dst->height(0)) - y);
  if (x1 <= x0 || y1 <= y0) return true;
  VkImageCopy region{};
  region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.srcOffset = {x0, y0, 0};
  region.dstOffset = {x, y, 0};
  region.extent = {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0), 1};
  const uint64_t serial = ctx_->recordingSerial();
  src->Use(serial);
  dst->Use(serial);
  // By value: it runs later, on the worker.
  return RecordTransfer(
      [this, from = src->image(), to = dst->image(), region](VkCommandBuffer cmd) {
        TransferBarrier(cmd, true);
        vkCmdCopyImage(cmd, from, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        TransferBarrier(cmd, false);
      },
      false);
}

TextureResource* Tracker::Shrink(TextureResource* source) {
  const uint32_t toW = target_->width(0), toH = target_->height(0);
  uint32_t w = source->width(0), h = source->height(0);
  std::vector<VkExtent2D> sizes;
  while (w > toW || h > toH) {
    w = std::max((w + 1) / 2, toW), h = std::max((h + 1) / 2, toH);
    sizes.push_back({w, h});
  }
  if (sizes.empty()) return nullptr;
  bool same = shrunk_.size() == sizes.size();
  for (size_t i = 0; same && i < sizes.size(); ++i)
    same = shrunk_[i]->width(0) == sizes[i].width && shrunk_[i]->height(0) == sizes[i].height &&
           shrunk_[i]->format() == source->format();
  if (!same) {
    shrunk_.clear();
    for (const VkExtent2D& size : sizes) {
      auto t = std::make_unique<TextureResource>();
      if (!t->CreateRenderTarget(ctx_, source->format(), size.width, size.height)) {
        shrunk_.clear();
        return nullptr;
      }
      shrunk_.push_back(std::move(t));
    }
  }
  struct Step {
    VkImage image;
    int32_t width, height;
  };
  const auto step = [](const TextureResource& t) {
    return Step{t.image(), static_cast<int32_t>(t.width(0)), static_cast<int32_t>(t.height(0))};
  };
  std::vector<Step> steps{step(*source)};
  const uint64_t serial = ctx_->recordingSerial();
  source->Use(serial);
  for (const auto& t : shrunk_) {
    t->Use(serial);
    steps.push_back(step(*t));
  }
  // By value: it runs later, on the worker.
  const bool ok = RecordTransfer(
      [this, steps](VkCommandBuffer cmd) {
        for (size_t i = 1; i < steps.size(); ++i) {
          const Step &from = steps[i - 1], &to = steps[i];
          VkImageBlit blit{};
          blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
          blit.srcOffsets[1] = {from.width, from.height, 1};
          blit.dstOffsets[1] = {to.width, to.height, 1};
          TransferBarrier(cmd, true);
          vkCmdBlitImage(cmd, from.image, VK_IMAGE_LAYOUT_GENERAL, to.image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit,
                         VK_FILTER_LINEAR);
        }
        TransferBarrier(cmd, false);
      },
      false);
  return ok ? shrunk_.back().get() : nullptr;
}

bool Tracker::ReadTarget(TextureResource* src, void* to, uint32_t pitch) {
  if (!src) src = &backBuffer_;
  const uint32_t w = src->width(0), h = src->height(0);
  Buffer staging;
  if (!ctx_->CreateBuffer(VkDeviceSize{w} * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, &staging))
    return Fail("readback buffer");
  VkBufferImageCopy copy{};
  copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  copy.imageExtent = {w, h, 1};
  const bool ok = RecordTransfer(
      [&](VkCommandBuffer cmd) {
        TransferBarrier(cmd, true);
        vkCmdCopyImageToBuffer(cmd, src->image(), VK_IMAGE_LAYOUT_GENERAL, staging.buffer, 1, &copy);
        TransferBarrier(cmd, false);
      },
      true);
  if (ok) {
    for (uint32_t row = 0; row < h; ++row)
      std::memcpy(static_cast<uint8_t*>(to) + size_t{row} * pitch,
                  static_cast<const uint8_t*>(staging.mapped) + size_t{row} * w * 4, size_t{w} * 4);
  }
  ctx_->Destroy(&staging);
  return ok;
}

// --- Frame ---
bool Tracker::BeginFrame() {
  {
    std::lock_guard<std::mutex> lock(jobMutex_);
    if (!workerError_.empty()) return Fail(workerError_);
  }
  // The slot's constant ring, vertex ring and descriptor pools are free once
  // its last submit is done.
  ctx_->WaitSerial(slotSerial_[slot_]);
  ctx_->Collect();
  Slot& s = slots_[slot_];
  s.used = 0;
  for (VkDescriptorPool p : s.pools) vkResetDescriptorPool(ctx_->device(), p, 0);
  s.pool = 0;
  s.sets.clear();
  s.vertexUsed = 0;
  cmds_ = NewList();
  fixedVsConstDirty_ = fixedPsConstDirty_ = true;
  inFrame_ = true;
  passOpen_ = false;
  if (taa_.ready()) taa_.BeginFrame();
  jitter_ = shadowLight_ = false;
  if (viewport_.width == 0) SetViewport(0, 0, target_->width(0), target_->height(0), 0, 1);
  vsConstDirty_ = psConstDirty_ = setDirty_ = viewportDirty_ = stencilDirty_ = depthBoundsDirty_ = true;
  boundStream_ = boundIndices_ = VK_NULL_HANDLE;
  bound_ = VK_NULL_HANDLE;
  set_ = VK_NULL_HANDLE;
  return true;
}

bool Tracker::EndFrame(const Buffer* readback) {
  if (!inFrame_) return Fail("EndFrame outside a frame");
  EndPass();
  inFrame_ = false;
  slotSerial_[slot_] = Send(Job::kPresent, readback);
  cmds_ = nullptr;
  slot_ = (slot_ + 1) % Context::kFramesInFlight;
  ++presentsSent_;
  std::unique_lock<std::mutex> lock(jobMutex_);
  // With vsync, the worker ends each frame at a refresh. The game goes on
  // from there too, one frame ahead, and so runs at the display's even pace;
  // waiting only for the GPU (BeginFrame) it would take on the uneven time
  // the GPU needs for each frame.
  if (ctx_->displayPaced()) jobDone_.wait(lock, [&] { return presentsDone_ + 1 >= presentsSent_; });
  return workerError_.empty() || Fail(workerError_);
}

void Tracker::Finish() {
  Drain();
  ctx_->WaitSerial(ctx_->recordingSerial() - 1);
}

void Tracker::Resize(uint32_t width, uint32_t height) {
  if (width == resizeWidth_ && height == resizeHeight_) return;
  resizeWidth_ = width;
  resizeHeight_ = height;
  Job job;
  job.kind = Job::kResize;
  job.width = width;
  job.height = height;
  Post(job);
}

void Tracker::SetSurface(bool present) {
  Job job;
  job.kind = Job::kSurface;
  job.width = present ? 1 : 0;
  Post(job);
}

// --- The worker ---
CmdList* Tracker::NewList() {
  std::lock_guard<std::mutex> lock(jobMutex_);
  if (freeLists_.empty()) {
    lists_.push_back(std::make_unique<CmdList>());
    return lists_.back().get();
  }
  CmdList* l = freeLists_.back();
  freeLists_.pop_back();
  return l;
}

void Tracker::Post(const Job& job) {
  {
    std::lock_guard<std::mutex> lock(jobMutex_);
    jobs_.push_back(job);
  }
  jobReady_.notify_one();
}

uint64_t Tracker::Send(Job::Kind kind, const Buffer* readback) {
  Job job;
  job.kind = kind;
  job.cmds = cmds_;
  job.serial = ctx_->EndSerial(&job.uploads);
  job.readback = readback;
  Post(job);
  if (kind == Job::kFlush) cmds_ = NewList();
  return job.serial;
}

void Tracker::Drain() {
  std::unique_lock<std::mutex> lock(jobMutex_);
  jobDone_.wait(lock, [&] { return jobs_.empty() && !working_; });
}

void Tracker::Work() {
  for (;;) {
    Job job;
    {
      std::unique_lock<std::mutex> lock(jobMutex_);
      jobReady_.wait(lock, [&] { return !jobs_.empty(); });
      job = jobs_.front();
      jobs_.pop_front();
      working_ = true;
    }
    if (job.kind == Job::kStop) break;
    std::string error;
    if (job.kind == Job::kResize) {
      if (!ctx_->Resize(job.width, job.height)) error = ctx_->lastError();
    } else if (job.kind == Job::kSurface) {
      if (!ctx_->SetSurface(job.width != 0)) error = ctx_->lastError();
    } else {
      bool ok = frameOpen_ || ctx_->BeginFrame(&frame_, true);
      if (ok) {
        frameOpen_ = true;
        job.cmds->Replay(frame_.cmd);
        if (job.kind == Job::kFlush) {
          ok = ctx_->FlushFrame(&frame_, job.serial, job.uploads);
        } else {
          if (frame_.image) {
            RecordPresent(frame_.cmd, frame_.image);
            if (job.readback) ctx_->RecordReadback(frame_, *job.readback);
          }
          ok = ctx_->EndFrame(frame_, job.serial, job.uploads);
          frameOpen_ = false;
        }
      }
      if (!ok) {
        error = ctx_->lastError();
        ctx_->SignalSerial(job.serial);  // nobody waits for it forever
        frameOpen_ = false;
      }
    }
    {
      std::lock_guard<std::mutex> lock(jobMutex_);
      if (job.cmds) {
        job.cmds->Reset();
        freeLists_.push_back(job.cmds);
      }
      if (!error.empty() && workerError_.empty()) workerError_ = error;
      working_ = false;
      if (job.kind == Job::kPresent) ++presentsDone_;
    }
    jobDone_.notify_all();
  }
  std::lock_guard<std::mutex> lock(jobMutex_);
  working_ = false;
  jobDone_.notify_all();
}

// The back buffer to the swap-chain image, scaled when the window differs.
void Tracker::RecordPresent(VkCommandBuffer cmd, VkImage image) {
  if (present_.needed()) {
    present_.Record(frame_, backBuffer_.image(), backBuffer_.view());
    return;
  }
  VkImageMemoryBarrier b[2]{};
  for (VkImageMemoryBarrier& x : b) {
    x.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    x.srcQueueFamilyIndex = x.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    x.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  }
  b[0].image = backBuffer_.image();
  b[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
  b[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  b[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  b[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  b[1].image = image;
  b[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  b[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  b[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
  const VkExtent2D to = ctx_->extent();
  VkImageBlit blit{};
  blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  blit.srcOffsets[1] = {static_cast<int32_t>(backBuffer_.width(0)), static_cast<int32_t>(backBuffer_.height(0)), 1};
  blit.dstOffsets[1] = {static_cast<int32_t>(to.width), static_cast<int32_t>(to.height), 1};
  const bool same = backBuffer_.width(0) == to.width && backBuffer_.height(0) == to.height;
  vkCmdBlitImage(cmd, backBuffer_.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, same ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
  b[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  b[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
  b[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  b[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  b[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  b[1].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  b[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  b[1].dstAccessMask = 0;
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                       nullptr, 0, nullptr, 2, b);
}

bool Tracker::Upload(const void* data, VkDeviceSize size, uint32_t* offset) {
  Slot& s = slots_[slot_];
  const VkDeviceSize align = std::max<VkDeviceSize>(ctx_->properties().limits.minUniformBufferOffsetAlignment, 16);
  const VkDeviceSize at = (s.used + align - 1) / align * align;
  if (at + size > s.ring.size) return Fail("constant ring full");
  std::memcpy(static_cast<uint8_t*>(s.ring.mapped) + at, data, size);
  s.used = at + size;
  *offset = static_cast<uint32_t>(at);
  return true;
}

VkDescriptorSet Tracker::AllocateSet() {
  Slot& s = slots_[slot_];
  for (;;) {
    if (s.pool == s.pools.size()) {
      const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2 * kSetsPerPool},
                                             {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sm1::kStages * kSetsPerPool}};
      VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
      pi.maxSets = kSetsPerPool;
      pi.poolSizeCount = 2;
      pi.pPoolSizes = sizes;
      VkDescriptorPool pool;
      if (vkCreateDescriptorPool(ctx_->device(), &pi, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
      s.pools.push_back(pool);
    }
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = s.pools[s.pool];
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &setLayout_;
    VkDescriptorSet set;
    if (vkAllocateDescriptorSets(ctx_->device(), &ai, &set) == VK_SUCCESS) return set;
    ++s.pool;  // full: the next pool
  }
}

bool Tracker::Flush(uint32_t topology, const Up* up) {
  if (!inFrame_) return Fail("draw outside a frame");
  const uint32_t vs = fvf_ ? FixedVertex() : vs_;
  const uint32_t ps = ps_ ? ps_ : FixedPixel();
  if ((ps_ == 0) != setFixedPs_) {  // empty stages read white or zero
    setFixedPs_ = ps_ == 0;
    setDirty_ = true;
  }
  if (vs == 0 || vs > vertexShaders_.size() || ps == 0 || ps > pixelShaders_.size() || (!up && !stream_)) {
    ++stats_.skipped;  // nothing bound, or a shader that failed
    return false;
  }
  PipelineKey k;
  k.vs = vs;
  k.ps = ps;
  k.stride = up ? up->stride : stride_;
  k.topology = static_cast<uint8_t>(topology);
  k.blendEnable = rs_[kRsAlphaBlendEnable] != 0;
  if (k.blendEnable) {
    k.srcBlend = static_cast<uint8_t>(rs_[kRsSrcBlend]);
    k.dstBlend = static_cast<uint8_t>(rs_[kRsDestBlend]);
    k.blendOp = static_cast<uint8_t>(rs_[kRsBlendOp]);
  }
  k.writeMask = static_cast<uint8_t>(rs_[kRsColorWriteEnable] & 0xF);
  k.depthTest = rs_[kRsZEnable] != 0;
  k.depthWrite = rs_[kRsZWriteEnable] != 0;
  k.depthFunc = static_cast<uint8_t>(rs_[kRsZFunc]);
  k.cull = static_cast<uint8_t>(rs_[kRsCullMode]);
  k.fill = static_cast<uint8_t>(rs_[kRsFillMode]);
  k.alphaFunc = static_cast<uint8_t>(rs_[kRsAlphaTestEnable] ? rs_[kRsAlphaFunc] : 8);
  k.flat = rs_[kRsShadeMode] == 1;
  // Vertex fog only: the game's table mode is NONE.
  k.fog = rs_[kRsFogEnable] != 0 && rs_[kRsFogTableMode] == 0;
  if (rs_[kRsFogEnable] && rs_[kRsFogTableMode]) ++stats_.tableFog;  // not supported: drawn without fog
  k.stencilEnable = rs_[kRsStencilEnable] != 0;
  if (k.stencilEnable) {
    k.stencilFunc = static_cast<uint8_t>(rs_[kRsStencilFunc]);
    k.stencilFail = static_cast<uint8_t>(rs_[kRsStencilFail]);
    k.stencilZFail = static_cast<uint8_t>(rs_[kRsStencilZFail]);
    k.stencilPass = static_cast<uint8_t>(rs_[kRsStencilPass]);
  }
  for (uint32_t i = 0; i < sm1::kStages; ++i)
    if (textures_[i] && textures_[i]->cube()) k.cubeStages |= static_cast<uint8_t>(1u << i);
  k.depthBounds = shadowLight_ && useDepth_ && ctx_->features().depthBounds;
  k.target = static_cast<uint8_t>((useDepth_ ? 1 : 0) | (target_->hasAlpha() ? 2 : 0));
  if (!EnsurePass()) return false;

  VkPipeline p = Pipeline(k);
  if (!p) return false;
  CmdList& cmd = *cmds_;
  if (p != bound_) {
    cmd.BindPipeline(p);
    bound_ = p;
  }
  if (viewportDirty_) {
    VkViewport v = viewport_;
    if (jitter_) v.x += taa_.jitterX(), v.y += taa_.jitterY();
    cmd.SetViewport(v, shadowLight_ ? lightRect_ : scissor_);
    viewportDirty_ = false;
  }
  if (stencilDirty_) {
    cmd.SetStencil(rs_[kRsStencilRef] & 0xFF, rs_[kRsStencilMask] & 0xFF, rs_[kRsStencilWriteMask] & 0xFF);
    stencilDirty_ = false;
  }
  if (k.depthBounds && depthBoundsDirty_) {
    cmd.SetDepthBounds(lightZ_[0], lightZ_[1]);
    depthBoundsDirty_ = false;
  }
  bool rebind = false;
  if (fvf_) {
    if (fixedVsConstDirty_ || !vsFixed_) {
      // c0-c3: the columns of WORLD * VIEW * PROJECTION (row vectors).
      float wv[16], m[16];
      auto mul = [](const float* a, const float* b, float* out) {
        for (int i = 0; i < 4; ++i)
          for (int j = 0; j < 4; ++j)
            out[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] +
                             a[i * 4 + 3] * b[12 + j];
      };
      mul(world_, view_, wv);
      mul(wv, projection_, m);
      float c[(sm1::kVertexConstants + 1) * 4] = {};
      for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i) c[(fixed::kVsTransform + j) * 4 + i] = m[i * 4 + j];
      const float w = static_cast<float>(std::max(vpWidth_, 1u)), h = static_cast<float>(std::max(vpHeight_, 1u));
      float* scale = c + fixed::kVsScreenScale * 4;
      float* offset = c + fixed::kVsScreenOffset * 4;
      scale[0] = 2 / w;
      scale[1] = -2 / h;
      scale[2] = 1;
      offset[0] = -1 - 2 * static_cast<float>(vpX_) / w;
      offset[1] = 1 + 2 * static_cast<float>(vpY_) / h;
      offset[3] = 1;
      for (int i = 0; i < 4; ++i) c[fixed::kVsWhite * 4 + i] = 1;
      if (!Upload(c, kVsBlock, &vsOffset_)) return false;
      fixedVsConstDirty_ = false;
      vsFixed_ = true;
      rebind = true;
    }
  } else if (vsConstDirty_ || vsFixed_) {
    if (!Upload(vsConst_, kVsBlock, &vsOffset_)) return false;
    vsConstDirty_ = false;
    vsFixed_ = false;
    rebind = true;
  }
  if (!ps_) {
    if (fixedPsConstDirty_ || !psFixed_) {
      float c[(sm1::kPixelConstants + 1) * 4] = {};
      const uint32_t f = rs_[kRsTextureFactor];
      float* tf = c + fixed::kPsTextureFactor * 4;
      tf[0] = ((f >> 16) & 0xFF) / 255.0f;
      tf[1] = ((f >> 8) & 0xFF) / 255.0f;
      tf[2] = (f & 0xFF) / 255.0f;
      tf[3] = (f >> 24) / 255.0f;
      c[sm1::kPixelConstants * 4] = static_cast<float>(rs_[kRsAlphaRef] & 0xFF);
      FogColor(c + sm1::kPixelConstants * 4 + 1);
      if (!Upload(c, kPsBlock, &psOffset_)) return false;
      fixedPsConstDirty_ = false;
      psFixed_ = true;
      rebind = true;
    }
  } else if (psConstDirty_ || psFixed_) {
    psConst_[sm1::kPixelConstants * 4] = static_cast<float>(rs_[kRsAlphaRef] & 0xFF);
    FogColor(psConst_ + sm1::kPixelConstants * 4 + 1);
    if (!Upload(psConst_, kPsBlock, &psOffset_)) return false;
    psConstDirty_ = false;
    psFixed_ = false;
    rebind = true;
  }
  SetKey key{};
  if (setDirty_) {
    for (uint32_t i = 0; i < sm1::kStages; ++i) {
      const TextureResource* t = textures_[i];
      key.view[i] = t                               ? t->view()
                    : (k.cubeStages & (1u << i)) ? zeroCube_.view
                    : setFixedPs_                ? white2D_.view
                                                 : zero2D_.view;
      key.sampler[i] = Sampler(i);
      key.layout[i] = t ? t->layout() : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    Slot& slot = slots_[slot_];
    if (auto it = slot.sets.find(key); it != slot.sets.end()) {
      if (set_ != it->second) rebind = true;
      set_ = it->second;
      setDirty_ = false;
    }
  }
  if (setDirty_) {
    set_ = AllocateSet();
    if (!set_) return Fail("descriptor set");
    ++stats_.descriptorSets;
    const Buffer& ring = slots_[slot_].ring;
    VkDescriptorBufferInfo vsInfo{ring.buffer, 0, kVsBlock}, psInfo{ring.buffer, 0, kPsBlock};
    VkDescriptorImageInfo images[sm1::kStages];
    VkWriteDescriptorSet w[2 + sm1::kStages]{};
    for (uint32_t i = 0; i < 2 + sm1::kStages; ++i) {
      w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      w[i].dstSet = set_;
      w[i].dstBinding = i;
      w[i].descriptorCount = 1;
    }
    w[0].descriptorType = w[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    w[0].pBufferInfo = &vsInfo;
    w[1].pBufferInfo = &psInfo;
    for (uint32_t i = 0; i < sm1::kStages; ++i) {
      images[i] = {key.sampler[i], key.view[i], static_cast<VkImageLayout>(key.layout[i])};
      w[2 + i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      w[2 + i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(ctx_->device(), 2 + sm1::kStages, w, 0, nullptr);
    slots_[slot_].sets.emplace(key, set_);
    setDirty_ = false;
    rebind = true;
  }
  if (rebind) {
    cmd.BindDescriptorSet(layout_, set_, vsOffset_, psOffset_);
  }
  const uint64_t serial = ctx_->recordingSerial();
  if (up) {
    cmd.BindVertexBuffer(up->buffer, up->offset);
    boundStream_ = VK_NULL_HANDLE;  // the next stream draw binds again
  } else {
    if (stream_->buffer().buffer != boundStream_ || boundStreamOffset_) {
      boundStream_ = stream_->buffer().buffer;
      boundStreamOffset_ = 0;
      cmd.BindVertexBuffer(boundStream_, 0);
    }
  }
  for (TextureResource* t : textures_)
    if (t) t->Use(serial);
  return true;
}

void Tracker::Draw(uint32_t type, uint32_t startVertex, uint32_t primCount) {
  if (!Flush(Topology(type))) return;
  const uint32_t count = VertexCount(type, primCount);
  stream_->Use(ctx_->recordingSerial(), startVertex * stride_, (startVertex + count) * stride_);
  cmds_->Draw(count, startVertex);
  ++stats_.draws;
}

void Tracker::DrawUP(uint32_t type, uint32_t primCount, const void* vertices, uint32_t stride) {
  if (!inFrame_) return;
  const uint32_t count = VertexCount(type, primCount);
  const VkDeviceSize bytes = VkDeviceSize{count} * stride;
  Slot& s = slots_[slot_];
  const VkDeviceSize at = (s.vertexUsed + 15) / 16 * 16;
  if (at + bytes > s.vertices.size) {
    Fail("DrawUP ring full");
    return;
  }
  std::memcpy(static_cast<uint8_t*>(s.vertices.mapped) + at, vertices, bytes);
  s.vertexUsed = at + bytes;
  const Up up{s.vertices.buffer, at, stride};
  stream_ = nullptr;
  stride_ = 0;
  // Bloom takes its source from the whole scene with four samples a pixel,
  // each a texel from the middle. That covered a pixel's part of the scene
  // at 640x480; at today's sizes most of it is missed, and the glow of fine
  // detail (wood grain) flickers while the camera moves. It gets the scene
  // averaged to its size instead.
  TextureResource* const source = textures_[0];
  TextureResource* small = nullptr;
  constexpr uint32_t kBloomStride = 48;  // XYZRHW and four texture coordinates
  if (type == 5 && primCount == 2 && stride == kBloomStride && source && source != target_ &&
      source->renderTarget() && !useDepth_ && vpWidth_ == target_->width(0) && vpHeight_ == target_->height(0) &&
      (source->width(0) > 2 * vpWidth_ || source->height(0) > 2 * vpHeight_))
    small = Shrink(source);
  const auto swap = [this](const TextureResource* from, TextureResource* to) {
    for (TextureResource*& t : textures_)
      if (t == from) t = to;
    setDirty_ = true;
  };
  if (small) swap(source, small);
  const bool ready = Flush(Topology(type), &up);
  if (small) swap(small, source);
  if (!ready) return;
  cmds_->Draw(count, 0);
  ++stats_.draws;
}

void Tracker::BeginScenePart(TaaPass::Camera camera, const float* view, const float* projection, float minZ,
                             float maxZ) {
  if (!taaOn_ || !inFrame_ || !taa_.ready()) return;
  if (view) taa_.SetCamera(camera, view, projection, minZ, maxZ);
  if (!taa_.HaveCamera()) return;
  jitter_ = viewportDirty_ = true;
}

void Tracker::BeginShadowLight(const float* min, const float* max, const float* m) {
  shadowLight_ = viewportDirty_ = depthBoundsDirty_ = true;
  // The box's corners in clip space, cut at the near plane (z = 0). The box
  // is made a little larger: the end of a light's falloff may reach past it.
  constexpr float kGrow = 0.03f;
  float corner[8][4];
  for (int i = 0; i < 8; ++i) {
    float p[3];
    for (int a = 0; a < 3; ++a) {
      const float grow = (max[a] - min[a]) * kGrow;
      p[a] = i & (1 << a) ? max[a] + grow : min[a] - grow;
    }
    for (int j = 0; j < 4; ++j) corner[i][j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + m[12 + j];
  }
  float x0 = 1, y0 = 1, z0 = 1, x1 = -1, y1 = -1, z1 = 0;  // -1..1, depth 0..1
  bool any = false, whole = false;
  const auto add = [&](const float* v) {
    if (!(v[3] > 1e-6f)) {
      whole = true;
      return;
    }
    const float x = v[0] / v[3], y = v[1] / v[3], z = v[2] / v[3];
    x0 = std::min(x0, x), y0 = std::min(y0, y), z0 = std::min(z0, z);
    x1 = std::max(x1, x), y1 = std::max(y1, y), z1 = std::max(z1, z);
    any = true;
  };
  for (int i = 0; i < 8; ++i) {
    if (corner[i][2] >= 0) add(corner[i]);
    for (int axis = 1; axis < 8; axis <<= 1) {
      if (i & axis) continue;
      const float *a = corner[i], *b = corner[i | axis];
      if ((a[2] >= 0) == (b[2] >= 0)) continue;
      const float t = a[2] / (a[2] - b[2]);
      const float cut[4] = {a[0] + t * (b[0] - a[0]), a[1] + t * (b[1] - a[1]), 0, a[3] + t * (b[3] - a[3])};
      add(cut);
    }
  }
  lightRect_ = scissor_;
  lightZ_[0] = 0;
  lightZ_[1] = 1;
  if (!any || whole) return;
  // To pixels, with room for the anti-aliasing's jitter and for rounding.
  const auto left = static_cast<float>(vpX_), top = static_cast<float>(vpY_);
  const auto w = static_cast<float>(vpWidth_), h = static_cast<float>(vpHeight_);
  const auto pixel = [](float v, float origin, float size) {
    return static_cast<int32_t>(origin + std::clamp(v, 0.0f, 1.0f) * size);
  };
  const int32_t right = scissor_.offset.x + static_cast<int32_t>(scissor_.extent.width);
  const int32_t bottom = scissor_.offset.y + static_cast<int32_t>(scissor_.extent.height);
  const int32_t l = std::max(pixel((x0 + 1) / 2, left, w) - 2, scissor_.offset.x);
  const int32_t t = std::max(pixel((1 - y1) / 2, top, h) - 2, scissor_.offset.y);
  const int32_t r = std::min(pixel((x1 + 1) / 2, left, w) + 3, right);
  const int32_t b = std::min(pixel((1 - y0) / 2, top, h) + 3, bottom);
  lightRect_ = {{l, t}, {static_cast<uint32_t>(std::max(r - l, 0)), static_cast<uint32_t>(std::max(b - t, 0))}};
  const float minZ = viewport_.minDepth, range = viewport_.maxDepth - viewport_.minDepth;
  lightZ_[0] = std::clamp(minZ + z0 * range - 1e-5f, 0.0f, 1.0f);
  lightZ_[1] = std::clamp(minZ + z1 * range + 1e-5f, lightZ_[0], 1.0f);
}

void Tracker::EndShadowLight() {
  if (!shadowLight_) return;
  shadowLight_ = false;
  viewportDirty_ = true;
}

void Tracker::EndScenePart(bool resolve) {
  if (!jitter_) return;
  jitter_ = false;
  viewportDirty_ = true;
  const uint32_t w = target_->width(0), h = target_->height(0);
  if (!resolve || w > depthWidth_ || h > depthHeight_) return;
  const VkRect2D area{{static_cast<int32_t>(vpX_), static_cast<int32_t>(vpY_)}, {vpWidth_, vpHeight_}};
  if (vpWidth_ < 8 || vpHeight_ < 8 || vpX_ + vpWidth_ > w || vpY_ + vpHeight_ > h) return;
  EndPass();
  target_->Use(ctx_->recordingSerial());
  const VkRenderPass pass = passes_[0];
  if (!taa_.Record(cmds_, slot_, target_->view(), depth_, w, h, area, pass,
                   target_->Framebuffer(pass, VK_NULL_HANDLE)))
    return;
  ++stats_.taaFrames;
  // Its pipelines and sets replaced the game's: everything is bound again.
  vsConstDirty_ = psConstDirty_ = fixedVsConstDirty_ = fixedPsConstDirty_ = setDirty_ = stencilDirty_ =
      depthBoundsDirty_ = true;
  boundStream_ = boundIndices_ = VK_NULL_HANDLE;
  bound_ = VK_NULL_HANDLE;
  set_ = VK_NULL_HANDLE;
}

void Tracker::DrawOverlay(const void* vertices, uint32_t triangles) {
  if (!inFrame_ || !triangles) return;
  // The game's state, put back below through the setters (which mark what
  // they change as dirty).
  uint32_t rs[kRenderStates], tss[sm1::kStages][kStageStates];
  std::memcpy(rs, rs_, sizeof rs);
  std::memcpy(tss, tss_, sizeof tss);
  TextureResource* target = target_;
  const bool depth = useDepth_;
  const uint32_t vs = vs_, ps = ps_, fvf = fvf_;
  TextureResource* texture0 = textures_[0];
  BufferResource* stream = stream_;
  const uint32_t stride = stride_;
  const uint32_t vp[4] = {vpX_, vpY_, vpWidth_, vpHeight_};
  const float minZ = viewport_.minDepth, maxZ = viewport_.maxDepth;

  if (target_ != &backBuffer_) SetRenderTarget(nullptr, depth);
  SetViewport(0, 0, backBuffer_.width(0), backBuffer_.height(0), 0, 1);
  SetRenderState(kRsZEnable, 0);
  SetRenderState(kRsZWriteEnable, 0);
  SetRenderState(kRsStencilEnable, 0);
  SetRenderState(kRsAlphaTestEnable, 0);
  SetRenderState(kRsFogEnable, 0);
  SetRenderState(kRsCullMode, 1);  // none
  SetRenderState(kRsFillMode, 3);
  SetRenderState(kRsAlphaBlendEnable, 1);
  SetRenderState(kRsSrcBlend, 5);   // source alpha
  SetRenderState(kRsDestBlend, 6);  // 1 - source alpha
  SetRenderState(kRsBlendOp, 1);
  SetRenderState(kRsColorWriteEnable, 0x7);
  SetTextureStageState(0, kTssColorOp, 2);  // select arg 1: the diffuse colour
  SetTextureStageState(0, kTssColorArg1, 0);
  SetTextureStageState(0, kTssAlphaOp, 2);
  SetTextureStageState(0, kTssAlphaArg1, 0);
  SetTextureStageState(1, kTssColorOp, 1);  // disable
  SetTextureStageState(1, kTssAlphaOp, 1);
  SetTexture(0, nullptr);
  SetPixelShader(0);
  SetFVF(0x44);  // XYZRHW | DIFFUSE
  DrawUP(4, triangles, vertices, 20);

  if (target != target_) SetRenderTarget(target == &backBuffer_ ? nullptr : target, depth);
  for (uint32_t i = 0; i < kRenderStates; ++i)
    if (rs_[i] != rs[i]) SetRenderState(i, rs[i]);
  for (uint32_t s = 0; s < sm1::kStages; ++s)
    for (uint32_t t = 0; t < kStageStates; ++t) SetTextureStageState(s, t, tss[s][t]);
  SetViewport(vp[0], vp[1], vp[2], vp[3], minZ, maxZ);
  SetTexture(0, texture0);
  SetPixelShader(ps);
  if (vs) SetVertexShader(vs);
  else SetFVF(fvf);
  SetStreamSource(stream, stride);
}

void Tracker::DrawIndexed(uint32_t type, uint32_t minIndex, uint32_t numVertices, uint32_t startIndex,
                          uint32_t primCount) {
  if (!indices_ || !Flush(Topology(type))) return;
  const uint64_t serial = ctx_->recordingSerial();
  const uint32_t count = VertexCount(type, primCount), first = baseVertex_ + minIndex;
  stream_->Use(serial, first * stride_, (first + numVertices) * stride_);
  const uint32_t indexSize = indices_->indexType() == VK_INDEX_TYPE_UINT32 ? 4 : 2;
  indices_->Use(serial, startIndex * indexSize, (startIndex + count) * indexSize);
  if (indices_->buffer().buffer != boundIndices_) {
    boundIndices_ = indices_->buffer().buffer;
    cmds_->BindIndexBuffer(boundIndices_, indices_->indexType());
  }
#ifdef T3R_IOS
  // Not every Apple GPU draws from a base vertex (the simulator's does not,
  // and MoltenVK fails the frame): the stream starts there instead.
  if (baseVertex_) {
    boundStreamOffset_ = VkDeviceSize{baseVertex_} * stride_;
    cmds_->BindVertexBuffer(boundStream_, boundStreamOffset_);
    cmds_->DrawIndexed(count, startIndex, 0);
    ++stats_.draws;
    return;
  }
#endif
  cmds_->DrawIndexed(count, startIndex, static_cast<int32_t>(baseVertex_));
  ++stats_.draws;
}

void Tracker::Clear(uint32_t flags, uint32_t color, float z, uint32_t stencil, const int32_t* area) {
  if (!useDepth_) flags &= 1;
  const bool light = shadowLight_ && flags == 4;
  if (!flags || !EnsurePass()) return;
  VkClearAttachment att[2]{};
  uint32_t n = 0;
  if (flags & 1) {
    att[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    att[n].colorAttachment = 0;
    att[n].clearValue.color = {{((color >> 16) & 0xFF) / 255.0f, ((color >> 8) & 0xFF) / 255.0f,
                                (color & 0xFF) / 255.0f, (color >> 24) / 255.0f}};
    ++n;
  }
  if (flags & 6) {
    att[n].aspectMask = (flags & 2 ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (flags & 4 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    att[n].clearValue.depthStencil = {z, stencil & 0xFF};
    ++n;
  }
  if (!n) return;
  VkClearRect rect{light ? lightRect_ : scissor_, 0, 1};  // the viewport, inside the target
  const int32_t w = static_cast<int32_t>(target_->width(0)), h = static_cast<int32_t>(target_->height(0));
  int32_t x0 = std::clamp(rect.rect.offset.x, 0, w), y0 = std::clamp(rect.rect.offset.y, 0, h);
  int32_t x1 = std::clamp(rect.rect.offset.x + static_cast<int32_t>(rect.rect.extent.width), 0, w);
  int32_t y1 = std::clamp(rect.rect.offset.y + static_cast<int32_t>(rect.rect.extent.height), 0, h);
  if (area) {
    x0 = std::max(x0, area[0]);
    y0 = std::max(y0, area[1]);
    x1 = std::min(x1, area[2]);
    y1 = std::min(y1, area[3]);
  }
  if (x1 <= x0 || y1 <= y0) return;
  rect.rect = {{x0, y0}, {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)}};
  cmds_->ClearAttachments(n, att, rect);
}

}  // namespace t3r::render::vk
