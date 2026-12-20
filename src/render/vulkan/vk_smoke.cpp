// Smoke test of the Vulkan executor's base and the SM1 translator together
// (Windows): opens a window, draws a textured full-screen quad with two
// shader-model-1 shaders that go through the translator, and reads the
// swap chain back on the last frame.
//
//   t3r_vk_smoke [frames] [--no-validation]
//
// The quad's texture is 2x2 (red, green / blue, white), its vertex colour
// the D3DCOLOR 0xFFFFFF80 and the pixel constant c0 (1, 0.5, 1, 1), so each
// quadrant has a known colour. That checks, end to end: the translator's
// interface (bindings, locations, the position fixup), D3DCOLOR vertex
// input, the Direct3D Y direction (negative viewport height), texture
// upload and sampling, and both constant blocks. Exit code 0 = all four
// quadrants right and no validation errors.
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "render/vulkan/context.h"
#include "render/vulkan/sm1.h"

#include <vulkan/vulkan_win32.h>  // after vulkan.h (context.h)

using namespace t3r::render;

namespace {
constexpr uint32_t kWidth = 640, kHeight = 480;

// vs.1.1: add oPos, v0, c0 / mov oD0, v1 / mov oT0, v2
const uint32_t kVertexShader[] = {0xFFFE0101, 0x00000002, 0xC00F0000, 0x90E40000, 0xA0E40000,
                                  0x00000001, 0xD00F0000, 0x90E40001, 0x00000001, 0xE00F0000,
                                  0x90E40002, 0x0000FFFF};
// ps.1.1: tex t0 / mul r0, t0, v0 / mul r0, r0, c0
const uint32_t kPixelShader[] = {0xFFFF0101, 0x00000042, 0xB00F0000, 0x00000005, 0x800F0000, 0xB0E40000,
                                 0x90E40000, 0x00000005, 0x800F0000, 0x80E40000, 0xA0E40000, 0x0000FFFF};

struct Vertex {
  float x, y, z;
  uint32_t color;  // D3DCOLOR (A8R8G8B8)
  float u, v;
};

bool g_quit = false;
LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_CLOSE) {
    g_quit = true;
    return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

int Check(bool ok, const char* what, const std::string& detail = {}) {
  if (!ok) std::fprintf(stderr, "FAILED: %s %s\n", what, detail.c_str());
  return ok ? 0 : 1;
}
}  // namespace

int main(int argc, char** argv) {
  int frames = 120;
  bool validation = true;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--no-validation") == 0) {
      validation = false;
    } else {
      frames = std::max(1, std::atoi(argv[i]));
    }
  }

  // --- Window ---
  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSW wc{};
  wc.lpfnWndProc = WndProc;
  wc.hInstance = inst;
  wc.lpszClassName = L"t3r_vk_smoke";
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  RegisterClassW(&wc);
  RECT rc{0, 0, static_cast<LONG>(kWidth), static_cast<LONG>(kHeight)};
  AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
  HWND hwnd = CreateWindowW(wc.lpszClassName, L"ThiefReshadowed Vulkan smoke test", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                            CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, inst, nullptr);
  ShowWindow(hwnd, SW_SHOW);

  // --- Context ---
  vk::Config config;
  config.surfaceExtensions = {VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
  config.createSurface = [&](VkInstance instance, VkSurfaceKHR* surface) {
    auto create = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(vk::InstanceProc(instance, "vkCreateWin32SurfaceKHR"));
    if (!create) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkWin32SurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    ci.hinstance = inst;
    ci.hwnd = hwnd;
    return create(instance, &ci, nullptr, surface);
  };
  config.width = kWidth;
  config.height = kHeight;
  config.vsync = false;
  config.validation = validation;
  config.readable = true;
  vk::Context ctx;
  std::string error;
  if (!ctx.Init(config, &error)) return Check(false, "init", error);
  VkDevice dev = ctx.device();
  std::printf("device: %s, colour %d, depth %d, %ux%u\n", ctx.properties().deviceName, ctx.colorFormat(),
              ctx.depthFormat(), ctx.extent().width, ctx.extent().height);

  // --- Shaders, through the translator ---
  std::vector<uint32_t> vsCode, psCode;
  sm1::Options options;
  if (!sm1::Translate(kVertexShader, std::size(kVertexShader), options, &vsCode, &error) ||
      !sm1::Translate(kPixelShader, std::size(kPixelShader), options, &psCode, &error))
    return Check(false, "translate", error);
  VkShaderModule vs = ctx.CreateShader(vsCode), ps = ctx.CreateShader(psCode);
  if (!vs || !ps) return Check(false, "shader modules");

  // --- Layout: the translator's interface ---
  VkDescriptorSetLayoutBinding bindings[2 + sm1::kStages]{};
  bindings[0] = {sm1::kBindingVertexConstants, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT,
                 nullptr};
  bindings[1] = {sm1::kBindingPixelConstants, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                 nullptr};
  for (uint32_t i = 0; i < sm1::kStages; ++i)
    bindings[2 + i] = {sm1::kBindingTexture0 + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                       VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo dli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  dli.bindingCount = static_cast<uint32_t>(std::size(bindings));
  dli.pBindings = bindings;
  VkDescriptorSetLayout setLayout;
  vkCreateDescriptorSetLayout(dev, &dli, nullptr, &setLayout);
  VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pli.setLayoutCount = 1;
  pli.pSetLayouts = &setLayout;
  VkPipelineLayout layout;
  vkCreatePipelineLayout(dev, &pli, nullptr, &layout);

  // --- Pipeline ---
  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main",
               nullptr};
  stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ps,
               "main", nullptr};
  VkVertexInputBindingDescription vb{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
  VkVertexInputAttributeDescription attrs[3] = {
      {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, x)},
      {1, 0, VK_FORMAT_B8G8R8A8_UNORM, offsetof(Vertex, color)},  // D3DCOLOR
      {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, u)},
  };
  VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  vi.vertexBindingDescriptionCount = 1;
  vi.pVertexBindingDescriptions = &vb;
  vi.vertexAttributeDescriptionCount = 3;
  vi.pVertexAttributeDescriptions = attrs;
  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vp.viewportCount = 1;
  vp.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.cullMode = VK_CULL_MODE_NONE;
  rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
  rs.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  ds.depthTestEnable = VK_TRUE;
  ds.depthWriteEnable = VK_TRUE;
  ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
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
  gp.layout = layout;
  gp.renderPass = ctx.renderPass();
  VkPipeline pipeline;
  if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &pipeline) != VK_SUCCESS)
    return Check(false, "pipeline");

  // --- Geometry: a full-screen quad, Direct3D's +y up ---
  const uint32_t color = 0xFFFFFF80u;
  const Vertex quad[6] = {
      {-1, 1, 0.5f, color, 0, 0}, {1, 1, 0.5f, color, 1, 0},  {-1, -1, 0.5f, color, 0, 1},
      {1, 1, 0.5f, color, 1, 0},  {1, -1, 0.5f, color, 1, 1}, {-1, -1, 0.5f, color, 0, 1},
  };
  vk::Buffer vertices;
  if (!ctx.CreateBuffer(sizeof quad, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true, &vertices))
    return Check(false, "vertex buffer", ctx.lastError());
  std::memcpy(vertices.mapped, quad, sizeof quad);

  // --- Texture: 2x2 A8R8G8B8 (B, G, R, A bytes) ---
  const uint8_t texels[16] = {0, 0, 255, 255, 0, 255, 0, 255, 255, 0, 0, 255, 255, 255, 255, 255};
  VkImageCreateInfo ti{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ti.imageType = VK_IMAGE_TYPE_2D;
  ti.format = VK_FORMAT_B8G8R8A8_UNORM;
  ti.extent = {2, 2, 1};
  ti.mipLevels = 1;
  ti.arrayLayers = 1;
  ti.samples = VK_SAMPLE_COUNT_1_BIT;
  ti.tiling = VK_IMAGE_TILING_OPTIMAL;
  ti.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  vk::Image texture;
  vk::Buffer staging;
  if (!ctx.CreateImage(ti, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, &texture) ||
      !ctx.CreateBuffer(sizeof texels, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, &staging))
    return Check(false, "texture", ctx.lastError());
  std::memcpy(staging.mapped, texels, sizeof texels);
  ctx.Submit([&](VkCommandBuffer cmd) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = texture.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {2, 2, 1};
    vkCmdCopyBufferToImage(cmd, staging.buffer, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
  });
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = si.minFilter = VK_FILTER_NEAREST;
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  si.maxLod = VK_LOD_CLAMP_NONE;
  VkSampler sampler;
  vkCreateSampler(dev, &si, nullptr, &sampler);

  // --- Constants ---
  vk::Buffer vsConst, psConst;
  if (!ctx.CreateBuffer((sm1::kVertexConstants + 1) * 16, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, &vsConst) ||
      !ctx.CreateBuffer((sm1::kPixelConstants + 1) * 16, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, &psConst))
    return Check(false, "constant buffers", ctx.lastError());
  std::memset(vsConst.mapped, 0, vsConst.size);
  std::memset(psConst.mapped, 0, psConst.size);
  {
    // The fixup stays zero (the tracker moves the viewport by half a pixel
    // instead; this test reads quadrant centres).
    const float c0[4] = {1, 0.5f, 1, 1};
    std::memcpy(psConst.mapped, c0, sizeof c0);
  }

  // --- Descriptor set ---
  VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2},
                                   {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sm1::kStages}};
  VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpi.maxSets = 1;
  dpi.poolSizeCount = 2;
  dpi.pPoolSizes = sizes;
  VkDescriptorPool pool;
  vkCreateDescriptorPool(dev, &dpi, nullptr, &pool);
  VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  dai.descriptorPool = pool;
  dai.descriptorSetCount = 1;
  dai.pSetLayouts = &setLayout;
  VkDescriptorSet set;
  vkAllocateDescriptorSets(dev, &dai, &set);
  VkDescriptorBufferInfo vsInfo{vsConst.buffer, 0, VK_WHOLE_SIZE}, psInfo{psConst.buffer, 0, VK_WHOLE_SIZE};
  VkDescriptorImageInfo texInfo{sampler, texture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet writes[2 + sm1::kStages]{};
  for (auto& w : writes) {
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = set;
    w.descriptorCount = 1;
  }
  writes[0].dstBinding = sm1::kBindingVertexConstants;
  writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  writes[0].pBufferInfo = &vsInfo;
  writes[1].dstBinding = sm1::kBindingPixelConstants;
  writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
  writes[1].pBufferInfo = &psInfo;
  for (uint32_t i = 0; i < sm1::kStages; ++i) {
    writes[2 + i].dstBinding = sm1::kBindingTexture0 + i;
    writes[2 + i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[2 + i].pImageInfo = &texInfo;
  }
  vkUpdateDescriptorSets(dev, static_cast<uint32_t>(std::size(writes)), writes, 0, nullptr);

  // --- Frames ---
  vk::Buffer readback;
  const VkExtent2D extent = ctx.extent();
  if (!ctx.CreateBuffer(VkDeviceSize{extent.width} * extent.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true,
                        &readback))
    return Check(false, "readback buffer", ctx.lastError());
  const float clear[4] = {1, 0, 1, 1};
  const auto start = std::chrono::steady_clock::now();
  int drawn = 0;
  bool readDone = false;
  while (drawn < frames && !g_quit) {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    vk::Context::Frame f;
    if (!ctx.BeginFrame(&f)) {
      if (!ctx.lastError().empty()) return Check(false, "frame", ctx.lastError());
      continue;
    }
    ctx.BeginRenderPass(f, clear);
    // Direct3D's +y up: a viewport of negative height (Vulkan 1.1).
    const VkViewport viewport{0, static_cast<float>(extent.height), static_cast<float>(extent.width),
                              -static_cast<float>(extent.height), 0, 1};
    const VkRect2D scissor{{0, 0}, extent};
    vkCmdSetViewport(f.cmd, 0, 1, &viewport);
    vkCmdSetScissor(f.cmd, 0, 1, &scissor);
    vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(f.cmd, 0, 1, &vertices.buffer, &offset);
    vkCmdDraw(f.cmd, 6, 1, 0, 0);
    vkCmdEndRenderPass(f.cmd);
    const bool last = drawn + 1 == frames;
    if (last && ctx.extent().width == extent.width && ctx.extent().height == extent.height) {
      VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = f.image;
      b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      b.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
      b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      vkCmdPipelineBarrier(f.cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                           nullptr, 0, nullptr, 1, &b);
      VkBufferImageCopy copy{};
      copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      copy.imageExtent = {extent.width, extent.height, 1};
      vkCmdCopyImageToBuffer(f.cmd, f.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &copy);
      b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
      b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      b.dstAccessMask = 0;
      vkCmdPipelineBarrier(f.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr,
                           0, nullptr, 1, &b);
      readDone = true;
    }
    if (!ctx.EndFrame(f)) return Check(false, "present", ctx.lastError());
    ++drawn;
  }
  vkDeviceWaitIdle(dev);
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::printf("%d frames in %.2f s (%.0f fps)\n", drawn, seconds, drawn / seconds);

  // --- Check the quadrants (r, g, b) ---
  int failures = Check(readDone, "readback", "(window resized or closed)");
  if (readDone) {
    const bool bgra = ctx.colorFormat() == VK_FORMAT_B8G8R8A8_UNORM;
    struct Expect {
      const char* name;
      float x, y;
      int r, g, b;
    } expect[] = {
        {"top-left (red)", 0.25f, 0.25f, 255, 0, 0},
        {"top-right (green)", 0.75f, 0.25f, 0, 128, 0},
        {"bottom-left (blue)", 0.25f, 0.75f, 0, 0, 128},
        {"bottom-right (white)", 0.75f, 0.75f, 255, 128, 128},
    };
    const uint8_t* px = static_cast<const uint8_t*>(readback.mapped);
    for (const Expect& e : expect) {
      const uint32_t x = static_cast<uint32_t>(e.x * extent.width), y = static_cast<uint32_t>(e.y * extent.height);
      const uint8_t* p = px + (static_cast<size_t>(y) * extent.width + x) * 4;
      const int r = bgra ? p[2] : p[0], g = p[1], b = bgra ? p[0] : p[2];
      const bool ok = std::abs(r - e.r) <= 3 && std::abs(g - e.g) <= 3 && std::abs(b - e.b) <= 3;
      std::printf("%-22s %3d %3d %3d  %s\n", e.name, r, g, b, ok ? "ok" : "WRONG");
      failures += ok ? 0 : 1;
    }
  }
  vkDestroyDescriptorPool(dev, pool, nullptr);
  vkDestroySampler(dev, sampler, nullptr);
  vkDestroyPipeline(dev, pipeline, nullptr);
  vkDestroyPipelineLayout(dev, layout, nullptr);
  vkDestroyDescriptorSetLayout(dev, setLayout, nullptr);
  vkDestroyShaderModule(dev, vs, nullptr);
  vkDestroyShaderModule(dev, ps, nullptr);
  for (vk::Buffer* b : {&vertices, &staging, &vsConst, &psConst, &readback}) ctx.Destroy(b);
  ctx.Destroy(&texture);
  ctx.Shutdown();  // first: the layer checks for leaks at vkDestroyDevice
  std::printf("validation errors: %u\n", ctx.validationErrors());
  failures += ctx.validationErrors() ? 1 : 0;
  DestroyWindow(hwnd);
  std::printf(failures ? "FAILED\n" : "PASSED\n");
  return failures ? 1 : 0;
}
