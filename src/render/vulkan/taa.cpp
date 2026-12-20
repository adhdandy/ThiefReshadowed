#include "render/vulkan/taa.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include "render/vulkan/shaders/shaders.h"

namespace t3r::render::vk {
namespace {
// 16 bits a channel: the small steps of the blend would be lost in 8.
constexpr VkFormat kHistoryFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr uint32_t kJitterFrames = 8;

struct Params {
  float reproject[TaaPass::kCameras][16];
  float area[4], oldArea[4], texel[4];
  float jitter[4];
};

// The i-th point of the Halton sequence, 0 to 1.
float Halton(uint32_t i, uint32_t base) {
  float f = 1, r = 0;
  for (; i; i /= base) {
    f /= static_cast<float>(base);
    r += f * static_cast<float>(i % base);
  }
  return r;
}

void Multiply(const double* a, const double* b, double* out) {
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) {
      double s = 0;
      for (int k = 0; k < 4; ++k) s += a[i * 4 + k] * b[k * 4 + j];
      out[i * 4 + j] = s;
    }
}

// Gauss-Jordan with pivoting; false if there is no inverse.
bool Invert(const double* in, double* out) {
  double a[4][8];
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) a[i][j] = in[i * 4 + j], a[i][j + 4] = i == j;
  for (int c = 0; c < 4; ++c) {
    int p = c;
    for (int r = c + 1; r < 4; ++r)
      if (std::fabs(a[r][c]) > std::fabs(a[p][c])) p = r;
    if (std::fabs(a[p][c]) < 1e-12) return false;
    if (p != c) std::swap(a[p], a[c]);
    const double d = a[c][c];
    for (double& v : a[c]) v /= d;
    for (int r = 0; r < 4; ++r) {
      if (r == c) continue;
      const double f = a[r][c];
      for (int j = 0; j < 8; ++j) a[r][j] -= f * a[c][j];
    }
  }
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) out[i * 4 + j] = a[i][j + 4];
  return true;
}
}  // namespace

bool TaaPass::Create(Context* context, std::string* error) {
  const auto fail = [&](const char* what) {
    *error = std::string("temporal anti-aliasing: ") + what;
    Destroy();
    return false;
  };
  ctx_ = context;
  VkDevice dev = ctx_->device();
  if (!ctx_->depthSampled()) return fail("the depth buffer's format cannot be sampled");
  VkDescriptorSetLayoutBinding b[4]{};
  for (uint32_t i = 0; i < 4; ++i)
    b[i] = {i, i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
            VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  li.bindingCount = 4;
  li.pBindings = b;
  if (vkCreateDescriptorSetLayout(dev, &li, nullptr, &setLayout_) != VK_SUCCESS) return fail("set layout");
  VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pli.setLayoutCount = 1;
  pli.pSetLayouts = &setLayout_;
  if (vkCreatePipelineLayout(dev, &pli, nullptr, &layout_) != VK_SUCCESS) return fail("pipeline layout");

  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  if (vkCreateSampler(dev, &si, nullptr, &point_) != VK_SUCCESS) return fail("sampler");
  si.magFilter = si.minFilter = VK_FILTER_LINEAR;
  if (vkCreateSampler(dev, &si, nullptr, &linear_) != VK_SUCCESS) return fail("sampler");

  constexpr uint32_t kSets = 2 * Context::kFramesInFlight;
  const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * kSets},
                                         {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSets}};
  VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pi.maxSets = kSets;
  pi.poolSizeCount = 2;
  pi.pPoolSizes = sizes;
  if (vkCreateDescriptorPool(dev, &pi, nullptr, &pool_) != VK_SUCCESS) return fail("descriptor pool");
  for (auto& slot : sets_)
    for (VkDescriptorSet& s : slot) {
      VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
      ai.descriptorPool = pool_;
      ai.descriptorSetCount = 1;
      ai.pSetLayouts = &setLayout_;
      if (vkAllocateDescriptorSets(dev, &ai, &s) != VK_SUCCESS) return fail("descriptor sets");
    }
  const VkDeviceSize align = std::max<VkDeviceSize>(ctx_->properties().limits.minUniformBufferOffsetAlignment, 16);
  paramStride_ = (sizeof(Params) + align - 1) / align * align;
  if (!ctx_->CreateBuffer(paramStride_ * Context::kFramesInFlight, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, &params_))
    return fail("buffer");

  // Into the history: what was there goes; afterwards it is sampled.
  VkAttachmentDescription att{};
  att.format = kHistoryFormat;
  att.samples = VK_SAMPLE_COUNT_1_BIT;
  att.loadOp = att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  att.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkSubpassDescription sub{};
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1;
  sub.pColorAttachments = &color;
  VkSubpassDependency deps[2]{};
  deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
  deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  deps[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  deps[0].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  deps[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
  deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  VkRenderPassCreateInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  ri.attachmentCount = 1;
  ri.pAttachments = &att;
  ri.subpassCount = 1;
  ri.pSubpasses = &sub;
  ri.dependencyCount = 2;
  ri.pDependencies = deps;
  if (vkCreateRenderPass(dev, &ri, nullptr, &historyPass_) != VK_SUCCESS) return fail("render pass");
  if (!CreatePipeline(historyPass_, shaders::kTaaResolveFrag, 0xF, &resolve_)) return fail("pipeline");
  return true;
}

void TaaPass::Destroy() {
  if (!ctx_ || !ctx_->device()) return;
  VkDevice dev = ctx_->device();
  for (int i = 0; i < 2; ++i) {
    if (framebuffers_[i]) vkDestroyFramebuffer(dev, framebuffers_[i], nullptr);
    framebuffers_[i] = VK_NULL_HANDLE;
    ctx_->Destroy(&history_[i]);
  }
  if (depthView_) vkDestroyImageView(dev, depthView_, nullptr);
  if (resolve_) vkDestroyPipeline(dev, resolve_, nullptr);
  if (output_) vkDestroyPipeline(dev, output_, nullptr);
  if (historyPass_) vkDestroyRenderPass(dev, historyPass_, nullptr);
  if (pool_) vkDestroyDescriptorPool(dev, pool_, nullptr);
  if (point_) vkDestroySampler(dev, point_, nullptr);
  if (linear_) vkDestroySampler(dev, linear_, nullptr);
  if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
  if (setLayout_) vkDestroyDescriptorSetLayout(dev, setLayout_, nullptr);
  ctx_->Destroy(&params_);
  *this = TaaPass{};
}

bool TaaPass::CreatePipeline(VkRenderPass pass, const std::vector<uint32_t>& fragment, VkColorComponentFlags mask,
                             VkPipeline* out) {
  VkDevice dev = ctx_->device();
  const VkShaderModule vs = ctx_->CreateShader(shaders::kTaaVert), fs = ctx_->CreateShader(fragment);
  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main",
               nullptr};
  stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs,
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
  blend.colorWriteMask = mask;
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
  gp.renderPass = pass;
  const bool ok = vs && fs && vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, out) == VK_SUCCESS;
  if (vs) vkDestroyShaderModule(dev, vs, nullptr);
  if (fs) vkDestroyShaderModule(dev, fs, nullptr);
  return ok;
}

void TaaPass::RetireHistory() {
  for (int i = 0; i < 2; ++i) {
    if (const VkFramebuffer fb = framebuffers_[i])
      ctx_->Retire([fb](VkDevice dev) { vkDestroyFramebuffer(dev, fb, nullptr); });
    framebuffers_[i] = VK_NULL_HANDLE;
    ctx_->Retire(&history_[i]);
    cleared_[i] = false;
  }
  width_ = height_ = 0;
  valid_ = false;
}

bool TaaPass::CreateHistory(uint32_t width, uint32_t height) {
  RetireHistory();
  for (int i = 0; i < 2; ++i) {
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = kHistoryFormat;
    ii.extent = {width, height, 1};
    ii.mipLevels = ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (!ctx_->CreateImage(ii, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, &history_[i])) return false;
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = historyPass_;
    fi.attachmentCount = 1;
    fi.pAttachments = &history_[i].view;
    fi.width = width;
    fi.height = height;
    fi.layers = 1;
    if (vkCreateFramebuffer(ctx_->device(), &fi, nullptr, &framebuffers_[i]) != VK_SUCCESS) return false;
  }
  width_ = width;
  height_ = height;
  return true;
}

void TaaPass::BeginFrame() {
  if (!recorded_) valid_ = false;
  recorded_ = false;
  for (CameraState& c : cameras_) c.set = false;
  const uint32_t i = frame_++ % kJitterFrames + 1;  // the sequence's first point is a corner
  jitter_[0] = Halton(i, 2) - 0.5f;
  jitter_[1] = Halton(i, 3) - 0.5f;
}

void TaaPass::SetCamera(Camera camera, const float* view, const float* projection, float minZ, float maxZ) {
  CameraState& c = cameras_[camera];
  double v[16], p[16];
  for (int i = 0; i < 16; ++i) v[i] = view[i], p[i] = projection[i];
  Multiply(v, p, c.viewProjection.m);
  c.minZ = minZ;
  c.maxZ = maxZ;
  c.set = true;
}

bool TaaPass::Record(CmdList* cmds, uint32_t slot, VkImageView scene, const Image& depth, uint32_t width,
                     uint32_t height, const VkRect2D& area, VkRenderPass targetPass, VkFramebuffer framebuffer) {
  if (recorded_ || !cameras_[kWorld].set) return false;
  VkDevice dev = ctx_->device();
  if (width != width_ || height != height_) {
    if (!CreateHistory(width, height)) {
      RetireHistory();
      return false;
    }
  }
  if (depth.image != depthImage_) {
    if (const VkImageView old = depthView_)
      ctx_->Retire([old](VkDevice d) { vkDestroyImageView(d, old, nullptr); });
    depthView_ = VK_NULL_HANDLE;
    depthImage_ = VK_NULL_HANDLE;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = depth.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ctx_->depthFormat();
    vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(dev, &vi, nullptr, &depthView_) != VK_SUCCESS) return false;
    depthImage_ = depth.image;
  }
  if (targetPass != outputPass_) {
    if (const VkPipeline old = output_)
      ctx_->Retire([old](VkDevice d) { vkDestroyPipeline(d, old, nullptr); });
    output_ = VK_NULL_HANDLE;
    outputPass_ = VK_NULL_HANDLE;
    // Colour only: the game keeps its own data in the target's alpha.
    if (!CreatePipeline(targetPass, shaders::kTaaOutputFrag, 0x7, &output_)) return false;
    outputPass_ = targetPass;
  }

  Params p{};
  bool valid = valid_;
  for (int i = 0; i < kCameras; ++i) {
    const CameraState& now = cameras_[i].set ? cameras_[i] : cameras_[kWorld];
    const CameraState& before = previous_[i].set ? previous_[i] : now;
    double inverse[16], m[16];
    if (!Invert(now.viewProjection.m, inverse)) {
      valid = false;
      continue;
    }
    Multiply(inverse, before.viewProjection.m, m);
    for (int k = 0; k < 16; ++k) p.reproject[i][k] = static_cast<float>(m[k]);
  }
  const auto rect = [](const VkRect2D& r, float* out) {
    out[0] = static_cast<float>(r.offset.x), out[1] = static_cast<float>(r.offset.y);
    out[2] = static_cast<float>(r.extent.width), out[3] = static_cast<float>(r.extent.height);
  };
  rect(area, p.area);
  rect(valid ? area_ : area, p.oldArea);
  p.texel[0] = 1.0f / static_cast<float>(width);
  p.texel[1] = 1.0f / static_cast<float>(height);
  p.jitter[0] = jitter_[0];
  p.jitter[1] = jitter_[1];
  p.jitter[2] = cameras_[kWorld].maxZ < 1.0f ? cameras_[kWorld].maxZ : 1.0f;
  const uint32_t from = current_, to = current_ ^ 1u;
  p.jitter[3] = valid && cleared_[from] ? 1.0f : 0.0f;
  const VkDeviceSize at = paramStride_ * slot;
  std::memcpy(static_cast<uint8_t*>(params_.mapped) + at, &p, sizeof p);

  // The first frame has no history to sample: its binding is the scene.
  const VkDescriptorImageInfo sceneInfo{point_, scene, VK_IMAGE_LAYOUT_GENERAL};
  const VkDescriptorImageInfo depthInfo{point_, depthView_, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
  const VkDescriptorImageInfo oldInfo =
      cleared_[from] ? VkDescriptorImageInfo{linear_, history_[from].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
                     : sceneInfo;
  const VkDescriptorImageInfo newInfo{point_, history_[to].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  const VkDescriptorBufferInfo buffer{params_.buffer, at, sizeof(Params)};
  const VkDescriptorSet resolveSet = sets_[slot][0], outputSet = sets_[slot][1];
  VkWriteDescriptorSet w[5]{};
  const VkDescriptorImageInfo* images[4] = {&sceneInfo, &depthInfo, &oldInfo, &newInfo};
  for (uint32_t i = 0; i < 5; ++i) {
    w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[i].dstSet = i == 3 ? outputSet : resolveSet;
    w[i].dstBinding = i == 3 ? 2 : i == 4 ? 3 : i;
    w[i].descriptorCount = 1;
    w[i].descriptorType = i == 4 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    if (i < 4) w[i].pImageInfo = images[i];
    else w[i].pBufferInfo = &buffer;
  }
  vkUpdateDescriptorSets(dev, 5, w, 0, nullptr);

  // By value: it runs later, on the worker.
  cmds->Call([=, depthImage = depth.image, layout = layout_, historyPass = historyPass_,
              historyTarget = framebuffers_[to], resolve = resolve_, output = output_](VkCommandBuffer cmd) {
    const auto depthBarrier = [&](bool read) {
      VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = depthImage;
      b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
      constexpr VkPipelineStageFlags kTests =
          VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
      constexpr VkAccessFlags kAccess =
          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      b.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
      b.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
      b.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
      if (!read) {
        std::swap(b.oldLayout, b.newLayout);
        b.srcAccessMask = 0;
        b.dstAccessMask = kAccess;
      }
      vkCmdPipelineBarrier(cmd, read ? kTests : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                           read ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : kTests, 0, 0, nullptr, 0, nullptr, 1, &b);
    };
    const VkViewport viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const auto draw = [&](VkRenderPass pass, VkFramebuffer fb, VkPipeline pipeline, VkDescriptorSet set) {
      VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
      bi.renderPass = pass;
      bi.framebuffer = fb;
      bi.renderArea = area;
      vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
      vkCmdSetViewport(cmd, 0, 1, &viewport);
      vkCmdSetScissor(cmd, 0, 1, &area);
      vkCmdDraw(cmd, 3, 1, 0, 0);
      vkCmdEndRenderPass(cmd);
    };
    depthBarrier(true);
    draw(historyPass, historyTarget, resolve, resolveSet);
    draw(targetPass, framebuffer, output, outputSet);
    depthBarrier(false);
  });

  current_ = to;
  cleared_[to] = true;
  valid_ = recorded_ = true;
  area_ = area;
  for (int i = 0; i < kCameras; ++i) previous_[i] = cameras_[i];
  return true;
}

}  // namespace t3r::render::vk
