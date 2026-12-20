// The Vulkan executor's base (see context.h).
#include "render/vulkan/context.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace t3r::render::vk {
namespace {
constexpr const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";

bool HasLayer(const char* name) {
  uint32_t n = 0;
  vkEnumerateInstanceLayerProperties(&n, nullptr);
  std::vector<VkLayerProperties> layers(n);
  vkEnumerateInstanceLayerProperties(&n, layers.data());
  for (const auto& l : layers)
    if (std::strcmp(l.layerName, name) == 0) return true;
  return false;
}
bool HasInstanceExtension(const char* name) {
  uint32_t n = 0;
  vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
  std::vector<VkExtensionProperties> ext(n);
  vkEnumerateInstanceExtensionProperties(nullptr, &n, ext.data());
  for (const auto& e : ext)
    if (std::strcmp(e.extensionName, name) == 0) return true;
  return false;
}
bool HasDeviceExtension(VkPhysicalDevice pd, const char* name) {
  uint32_t n = 0;
  vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr);
  std::vector<VkExtensionProperties> ext(n);
  vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, ext.data());
  for (const auto& e : ext)
    if (std::strcmp(e.extensionName, name) == 0) return true;
  return false;
}
}  // namespace

bool Context::Fail(const char* what, VkResult r) {
  char buf[200];
  if (r != VK_SUCCESS) {
    std::snprintf(buf, sizeof buf, "%s (VkResult %d)", what, static_cast<int>(r));
  } else {
    std::snprintf(buf, sizeof buf, "%s", what);
  }
  error_ = buf;
  return false;
}

#define T3R_VK_CHECK(call, what)        \
  do {                                  \
    const VkResult r_ = (call);         \
    if (r_ != VK_SUCCESS) return Fail(what, r_); \
  } while (0)

VKAPI_ATTR VkBool32 VKAPI_CALL Context::OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                 VkDebugUtilsMessageTypeFlagsEXT,
                                                 const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
  auto* self = static_cast<Context*>(user);
  const bool error = severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
  if (error) ++self->validationErrors_;
  std::fprintf(stderr, "[vulkan %s] %s\n", error ? "error" : "warning", data->pMessage);
  return VK_FALSE;
}

bool Context::Init(const Config& config, std::string* error) {
  config_ = config;
  vsyncWanted_.store(config.vsync, std::memory_order_relaxed);
  const char* loadError = nullptr;
  bool ok = Load(&loadError) || Fail(loadError);
  ok = ok && CreateInstance() && PickDevice() && CreateDevice() && CreateSwapchain();
  if (!ok) {
    *error = error_;
    Shutdown();
  }
  return ok;
}

bool Context::CreateInstance() {
  std::vector<const char*> extensions{VK_KHR_SURFACE_EXTENSION_NAME};
  extensions.insert(extensions.end(), config_.surfaceExtensions.begin(), config_.surfaceExtensions.end());
  std::vector<const char*> layers;
  const bool validation = config_.validation && HasLayer(kValidationLayer) &&
                          HasInstanceExtension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
  if (config_.validation && !validation) std::fprintf(stderr, "[vulkan] validation layer not installed\n");
  // HDR colour spaces are listed only with this extension.
  colorSpaceExtension_ = HasInstanceExtension(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
  if (colorSpaceExtension_) extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
  if (validation) {
    layers.push_back(kValidationLayer);
    extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
  }
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "ThiefReshadowed";
  app.pEngineName = "ThiefReshadowed";
  app.apiVersion = VK_API_VERSION_1_2;
  VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ci.pApplicationInfo = &app;
  ci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
  ci.ppEnabledExtensionNames = extensions.data();
  ci.enabledLayerCount = static_cast<uint32_t>(layers.size());
  ci.ppEnabledLayerNames = layers.data();
  T3R_VK_CHECK(vkCreateInstance(&ci, nullptr, &instance_), "vkCreateInstance");
  const char* missing = nullptr;
  if (!LoadInstance(instance_, &missing)) return Fail(missing);
  if (validation && vkCreateDebugUtilsMessengerEXT) {
    VkDebugUtilsMessengerCreateInfoEXT mi{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    mi.messageSeverity =
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                     VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    mi.pfnUserCallback = &Context::OnMessage;
    mi.pUserData = this;
    T3R_VK_CHECK(vkCreateDebugUtilsMessengerEXT(instance_, &mi, nullptr, &messenger_), "debug messenger");
  }
  T3R_VK_CHECK(config_.createSurface(instance_, &surface_), "surface");
  return true;
}

bool Context::PickDevice() {
  uint32_t n = 0;
  vkEnumeratePhysicalDevices(instance_, &n, nullptr);
  std::vector<VkPhysicalDevice> devices(n);
  vkEnumeratePhysicalDevices(instance_, &n, devices.data());
  int best = -1;
  for (VkPhysicalDevice pd : devices) {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);
    if (props.apiVersion < VK_API_VERSION_1_2 || !HasDeviceExtension(pd, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;
    VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.pNext = &v12;
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    if (!v12.timelineSemaphore) continue;
    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> families(qn);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, families.data());
    for (uint32_t q = 0; q < qn; ++q) {
      VkBool32 present = VK_FALSE;
      vkGetPhysicalDeviceSurfaceSupportKHR(pd, q, surface_, &present);
      if (!(families[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !present) continue;
      const int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 3
                        : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                                                                                     : 1;
      if (score > best) {
        best = score;
        physical_ = pd;
        properties_ = props;
        queueFamily_ = q;
      }
      break;
    }
  }
  if (!physical_) return Fail("no Vulkan 1.2 GPU that can present to the window");
  vkGetPhysicalDeviceMemoryProperties(physical_, &memory_);
  return true;
}

bool Context::CreateDevice() {
  const float priority = 1.0f;
  VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qi.queueFamilyIndex = queueFamily_;
  qi.queueCount = 1;
  qi.pQueuePriorities = &priority;
  VkPhysicalDeviceFeatures supported{}, features{};
  vkGetPhysicalDeviceFeatures(physical_, &supported);
  // For a light's shadows (Tracker::BeginShadowLight). Not on a software
  // device: Mesa's llvmpipe 26.0 drops blocks of pixels along the shadow
  // volumes' edges with it.
  VkPhysicalDeviceProperties device{};
  vkGetPhysicalDeviceProperties(physical_, &device);
  features.depthBounds = device.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? VK_FALSE : supported.depthBounds;
  features.samplerAnisotropy = supported.samplerAnisotropy;
  features.fillModeNonSolid = supported.fillModeNonSolid;
  features.textureCompressionBC = supported.textureCompressionBC;
  features_ = features;
  std::vector<const char*> extensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
  // A device that is not all of Vulkan (MoltenVK) has to be asked for as such.
  if (HasDeviceExtension(physical_, "VK_KHR_portability_subset")) extensions.push_back("VK_KHR_portability_subset");
  VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  v12.timelineSemaphore = VK_TRUE;
  // Present pacing where the driver has it: a vsynced frame waits for the
  // one before to be shown, so the game runs once per refresh instead of
  // filling the swap chain's queue and then stalling a whole refresh.
  VkPhysicalDevicePresentIdFeaturesKHR presentId{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
  VkPhysicalDevicePresentWaitFeaturesKHR presentWait{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
  bool pacing = false;
  if (HasDeviceExtension(physical_, VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
      HasDeviceExtension(physical_, VK_KHR_PRESENT_WAIT_EXTENSION_NAME)) {
    presentId.pNext = &presentWait;
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.pNext = &presentId;
    vkGetPhysicalDeviceFeatures2(physical_, &f2);
    pacing = presentId.presentId && presentWait.presentWait;
  }
  if (pacing) {
    extensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
    extensions.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
    presentId.pNext = &presentWait;
    presentWait.pNext = nullptr;
    v12.pNext = &presentId;
  }
  VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  ci.pNext = &v12;
  ci.queueCreateInfoCount = 1;
  ci.pQueueCreateInfos = &qi;
  ci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
  ci.ppEnabledExtensionNames = extensions.data();
  ci.pEnabledFeatures = &features;
  T3R_VK_CHECK(vkCreateDevice(physical_, &ci, nullptr, &device_), "vkCreateDevice");
  const char* missing = nullptr;
  if (!LoadDevice(device_, &missing)) return Fail(missing);
  vkGetDeviceQueue(device_, queueFamily_, 0, &queue_);
  if (pacing)
    waitForPresent_ = reinterpret_cast<PFN_vkWaitForPresentKHR>(vkGetDeviceProcAddr(device_, "vkWaitForPresentKHR"));

  // Formats: the swap chain's colour, D24S8 or else D32S8 (AMD, Apple).
  uint32_t fn = 0;
  vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &fn, nullptr);
  std::vector<VkSurfaceFormatKHR> formats(fn);
  vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &fn, formats.data());
  if (formats.empty()) return Fail("surface without formats");
  colorFormat_ = formats[0].format;
  for (const auto& f : formats) {
    if (f.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;
    if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) {
      colorFormat_ = f.format;
      break;
    }
  }
  for (VkFormat f : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(physical_, f, &fp);
    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
      depthFormat_ = f;
      depthSampled_ = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
      break;
    }
  }
  if (depthFormat_ == VK_FORMAT_UNDEFINED) return Fail("no depth/stencil format");

  sdrFormat_ = colorFormat_;
  if (!CreateRenderPass()) return false;

  for (Slot& s : slots_) {
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pi.queueFamilyIndex = queueFamily_;
    T3R_VK_CHECK(vkCreateCommandPool(device_, &pi, nullptr, &s.pool), "command pool");
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = s.pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    T3R_VK_CHECK(vkAllocateCommandBuffers(device_, &ai, &s.cmd), "command buffer");
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    T3R_VK_CHECK(vkCreateSemaphore(device_, &si, nullptr, &s.acquired), "semaphore");
  }
  VkSemaphoreTypeCreateInfo ti{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
  ti.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  ti.initialValue = 0;
  VkSemaphoreCreateInfo tsi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  tsi.pNext = &ti;
  T3R_VK_CHECK(vkCreateSemaphore(device_, &tsi, nullptr, &timeline_), "timeline semaphore");
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
  pi.queueFamilyIndex = queueFamily_;
  T3R_VK_CHECK(vkCreateCommandPool(device_, &pi, nullptr, &uploadPool_), "upload pool");
  return true;
}

// The one render pass of the swap chain's framebuffers (colour and the
// depth/stencil buffer, both cleared), for the current colour format.
bool Context::CreateRenderPass() {
  VkAttachmentDescription att[2]{};
  att[0].format = colorFormat_;
  att[0].samples = VK_SAMPLE_COUNT_1_BIT;
  att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  att[0].finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  att[1].format = depthFormat_;
  att[1].samples = VK_SAMPLE_COUNT_1_BIT;
  att[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
  VkSubpassDescription sub{};
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1;
  sub.pColorAttachments = &colorRef;
  sub.pDepthStencilAttachment = &depthRef;
  VkSubpassDependency dep{};
  dep.srcSubpass = VK_SUBPASS_EXTERNAL;
  dep.dstSubpass = 0;
  dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
  dep.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  rp.attachmentCount = 2;
  rp.pAttachments = att;
  rp.subpassCount = 1;
  rp.pSubpasses = &sub;
  rp.dependencyCount = 1;
  rp.pDependencies = &dep;
  T3R_VK_CHECK(vkCreateRenderPass(device_, &rp, nullptr, &renderPass_), "render pass");
  ++renderPassSerial_;
  return true;
}

bool Context::CreateSwapchain() {
  if (!surface_) return true;  // no window for now (SetSurface)
  VkSurfaceCapabilitiesKHR caps;
  T3R_VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps), "surface capabilities");
  VkExtent2D extent = caps.currentExtent;
  if (extent.width == UINT32_MAX) {
    extent.width = std::clamp(config_.width, caps.minImageExtent.width, caps.maxImageExtent.width);
    extent.height = std::clamp(config_.height, caps.minImageExtent.height, caps.maxImageExtent.height);
  }
  if (extent.width == 0 || extent.height == 0) return true;  // minimised: no swap chain for now
  VkSurfaceTransformFlagBitsKHR transform = caps.currentTransform;
#ifdef __ANDROID__
  // A phone held other than its natural way: the compositor turns the image
  // (no pre-rotation here). Drivers differ on whether the current extent is
  // in the natural orientation or the window's: it takes the game's.
  if ((caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) &&
      transform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
    if ((extent.width > extent.height) != (config_.width > config_.height)) std::swap(extent.width, extent.height);
    transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  }
#endif

  uint32_t pn = 0;
  vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &pn, nullptr);
  std::vector<VkPresentModeKHR> modes(pn);
  vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &pn, modes.data());
  VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
  const bool vsync = vsyncWanted_.load(std::memory_order_relaxed);
  if (!vsync) {
    for (VkPresentModeKHR want : {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR}) {
      if (std::find(modes.begin(), modes.end(), want) != modes.end()) {
        mode = want;
        break;
      }
    }
  }
  uint32_t count = std::max(caps.minImageCount + 1, 3u);
  if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
  VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  if (!(caps.supportedCompositeAlpha & alpha))
    alpha = static_cast<VkCompositeAlphaFlagBitsKHR>(caps.supportedCompositeAlpha & ~(caps.supportedCompositeAlpha - 1));

  // HDR10 when asked for and the surface has it (10-bit, PQ, BT.2020);
  // otherwise the SDR format chosen at start.
  VkFormat hdrFormat = VK_FORMAT_UNDEFINED;
  if (colorSpaceExtension_) {
    uint32_t fn = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &fn, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fn);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &fn, formats.data());
    for (const auto& f : formats)
      if (f.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT &&
          (f.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || f.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32)) {
        hdrFormat = f.format;
        break;
      }
  }
  hdrAvailable_.store(hdrFormat != VK_FORMAT_UNDEFINED, std::memory_order_relaxed);
  const bool hdr = hdrWanted_.load(std::memory_order_relaxed) && hdrFormat != VK_FORMAT_UNDEFINED;
  const VkFormat format = hdr ? hdrFormat : sdrFormat_;

  VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  ci.surface = surface_;
  ci.minImageCount = count;
  ci.imageFormat = format;
  ci.imageColorSpace = hdr ? VK_COLOR_SPACE_HDR10_ST2084_EXT : VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  ci.imageExtent = extent;
  ci.imageArrayLayers = 1;
  ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (config_.readable) ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  ci.preTransform = transform;
  ci.compositeAlpha = alpha;
  ci.presentMode = mode;
  ci.clipped = VK_TRUE;
  ci.oldSwapchain = swapchain_;
  VkSwapchainKHR created = VK_NULL_HANDLE;
  T3R_VK_CHECK(vkCreateSwapchainKHR(device_, &ci, nullptr, &created), "swap chain");
  DestroySwapchain();  // waits for the GPU
  swapchain_ = created;
  extent_ = extent;
  presentIdFirst_ = presentId_ + 1;  // nothing of this swap chain shown yet
  if (format != colorFormat_) {  // switched between SDR and HDR
    vkDestroyRenderPass(device_, renderPass_, nullptr);
    renderPass_ = VK_NULL_HANDLE;
    colorFormat_ = format;
    if (!CreateRenderPass()) return false;
  }
  output_ = hdr ? Output::kHdr10 : Output::kSdr;
  vsync_ = vsync;

  uint32_t n = 0;
  vkGetSwapchainImagesKHR(device_, swapchain_, &n, nullptr);
  images_.resize(n);
  vkGetSwapchainImagesKHR(device_, swapchain_, &n, images_.data());

  VkImageCreateInfo di{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  di.imageType = VK_IMAGE_TYPE_2D;
  di.format = depthFormat_;
  di.extent = {extent.width, extent.height, 1};
  di.mipLevels = 1;
  di.arrayLayers = 1;
  di.samples = VK_SAMPLE_COUNT_1_BIT;
  di.tiling = VK_IMAGE_TILING_OPTIMAL;
  di.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  if (!CreateImage(di, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, VK_IMAGE_VIEW_TYPE_2D, &depth_))
    return false;

  for (VkImage image : images_) {
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = colorFormat_;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view;
    T3R_VK_CHECK(vkCreateImageView(device_, &vi, nullptr, &view), "swap-chain view");
    views_.push_back(view);
    VkImageView attachments[2] = {view, depth_.view};
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = renderPass_;
    fi.attachmentCount = 2;
    fi.pAttachments = attachments;
    fi.width = extent.width;
    fi.height = extent.height;
    fi.layers = 1;
    VkFramebuffer fb;
    T3R_VK_CHECK(vkCreateFramebuffer(device_, &fi, nullptr, &fb), "framebuffer");
    framebuffers_.push_back(fb);
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore done;
    T3R_VK_CHECK(vkCreateSemaphore(device_, &si, nullptr, &done), "semaphore");
    renderDone_.push_back(done);
  }
  return true;
}

// Everything that belongs to the swap chain except the swap chain itself,
// which CreateSwapchain replaces (oldSwapchain) before calling this.
void Context::DestroySwapchain() {
  if (!device_) return;
  {
    std::lock_guard<std::mutex> lock(queueMutex_);
    vkDeviceWaitIdle(device_);
  }
  for (VkFramebuffer fb : framebuffers_) vkDestroyFramebuffer(device_, fb, nullptr);
  for (VkImageView v : views_) vkDestroyImageView(device_, v, nullptr);
  for (VkSemaphore s : renderDone_) vkDestroySemaphore(device_, s, nullptr);
  framebuffers_.clear();
  views_.clear();
  renderDone_.clear();
  images_.clear();
  Destroy(&depth_);
  if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
  swapchain_ = VK_NULL_HANDLE;
}

bool Context::SetSurface(bool present) {
  if (!present) {
    DestroySwapchain();  // waits for the GPU
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    surface_ = VK_NULL_HANDLE;
    return true;
  }
  if (surface_) return true;
  T3R_VK_CHECK(config_.createSurface(instance_, &surface_), "surface");
  return CreateSwapchain();
}

bool Context::Resize(uint32_t width, uint32_t height) {
  config_.width = width;
  config_.height = height;
  return CreateSwapchain();
}

bool Context::BeginFrame(Frame* frame, bool withoutImage) {
  if (!swapchain_ && surface_ && !CreateSwapchain()) return false;
  // HDR switched on or off: a swap chain of the other kind (when the
  // surface has HDR10 at all).
  const bool hdr = hdrWanted_.load(std::memory_order_relaxed) && hdrAvailable_.load(std::memory_order_relaxed);
  // Vsync switched: a swap chain with the other present mode.
  const bool vsync = vsyncWanted_.load(std::memory_order_relaxed);
  if (swapchain_ && (hdr != (output_ == Output::kHdr10) || vsync != vsync_) && !CreateSwapchain()) return false;
  Slot& s = slots_[slot_];
  WaitSerial(s.serial);  // its command buffer is free
  uint32_t index = 0;
  VkResult r = VK_ERROR_OUT_OF_DATE_KHR;
  if (swapchain_) r = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, s.acquired, VK_NULL_HANDLE, &index);
  const bool image = r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
  if (!image) {
    if (r == VK_ERROR_OUT_OF_DATE_KHR && swapchain_) CreateSwapchain();
    else if (r != VK_ERROR_OUT_OF_DATE_KHR) return Fail("vkAcquireNextImageKHR", r);
    if (!withoutImage) return false;
  }
  vkResetCommandPool(device_, s.pool, 0);
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(s.cmd, &bi);
  frame->cmd = s.cmd;
  frame->framebuffer = image ? framebuffers_[index] : VK_NULL_HANDLE;
  frame->image = image ? images_[index] : VK_NULL_HANDLE;
  frame->index = index;
  frame->slot = slot_;
  frame->acquireWaited = !image;  // nothing to wait for
  return true;
}

void Context::BeginRenderPass(const Frame& frame, const float clearColor[4]) {
  VkClearValue clear[2]{};
  std::memcpy(clear[0].color.float32, clearColor, 16);
  clear[1].depthStencil = {1.0f, 0};
  VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  bi.renderPass = renderPass_;
  bi.framebuffer = frame.framebuffer;
  bi.renderArea = {{0, 0}, extent_};
  bi.clearValueCount = 2;
  bi.pClearValues = clear;
  vkCmdBeginRenderPass(frame.cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
}

bool Context::EndFrame(const Frame& frame) {
  VkCommandBuffer uploads = VK_NULL_HANDLE;
  const uint64_t serial = EndSerial(&uploads);
  return EndFrame(frame, serial, uploads);
}

bool Context::EndFrame(const Frame& frame, uint64_t serial, VkCommandBuffer uploads) {
  vkEndCommandBuffer(frame.cmd);
  const bool ok = SubmitFrame(frame, serial, uploads, frame.image != VK_NULL_HANDLE);
  slot_ = (slot_ + 1) % kFramesInFlight;
  return ok;
}

bool Context::FlushFrame(Frame* frame) {
  VkCommandBuffer uploads = VK_NULL_HANDLE;
  const uint64_t serial = EndSerial(&uploads);
  return FlushFrame(frame, serial, uploads);
}

bool Context::FlushFrame(Frame* frame, uint64_t serial, VkCommandBuffer uploads) {
  vkEndCommandBuffer(frame->cmd);
  if (!SubmitFrame(*frame, serial, uploads, false)) return false;
  frame->acquireWaited = true;
  WaitSerial(serial);
  vkResetCommandPool(device_, slots_[frame->slot].pool, 0);
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(frame->cmd, &bi);
  return true;
}

// One submit: the uploads, then the frame's commands; it waits for the
// acquired image (the first submit of a frame that has one), signals the
// timeline with `serial`, and with `present` the image's render-done
// semaphore, then presents.
bool Context::SubmitFrame(const Frame& frame, uint64_t serial, VkCommandBuffer uploads, bool present) {
  Slot& s = slots_[frame.slot];
  VkCommandBuffer cmds[2];
  uint32_t n = 0;
  if (uploads) cmds[n++] = uploads;
  cmds[n++] = frame.cmd;
  const VkPipelineStageFlags wait = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
  VkSemaphore signal[2] = {timeline_, present ? renderDone_[frame.index] : VK_NULL_HANDLE};
  const uint64_t values[2] = {serial, 0};
  VkTimelineSemaphoreSubmitInfo ti{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
  ti.signalSemaphoreValueCount = present ? 2 : 1;
  ti.pSignalSemaphoreValues = values;
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.pNext = &ti;
  si.waitSemaphoreCount = frame.acquireWaited ? 0 : 1;
  si.pWaitSemaphores = &s.acquired;
  si.pWaitDstStageMask = &wait;
  si.commandBufferCount = n;
  si.pCommandBuffers = cmds;
  si.signalSemaphoreCount = present ? 2 : 1;
  si.pSignalSemaphores = signal;
  s.serial = serial;
  VkResult r;
  {
    std::lock_guard<std::mutex> lock(queueMutex_);
    r = vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
    if (r == VK_SUCCESS && present) {
      VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
      pi.waitSemaphoreCount = 1;
      pi.pWaitSemaphores = &renderDone_[frame.index];
      pi.swapchainCount = 1;
      pi.pSwapchains = &swapchain_;
      pi.pImageIndices = &frame.index;
      VkPresentIdKHR id{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
      if (waitForPresent_) {
        id.swapchainCount = 1;
        id.pPresentIds = &(++presentId_);
        pi.pNext = &id;
      }
      const VkResult p = vkQueuePresentKHR(queue_, &pi);
#ifdef __ANDROID__
      // Suboptimal there means only "not pre-rotated", which is on purpose.
      if (p == VK_ERROR_OUT_OF_DATE_KHR) r = VK_ERROR_OUT_OF_DATE_KHR;
      else if (p != VK_SUCCESS && p != VK_SUBOPTIMAL_KHR) r = p;
#else
      if (p == VK_ERROR_OUT_OF_DATE_KHR || p == VK_SUBOPTIMAL_KHR) r = VK_ERROR_OUT_OF_DATE_KHR;
      else if (p != VK_SUCCESS) r = p;
#endif
    }
  }
  if (r == VK_ERROR_OUT_OF_DATE_KHR) return CreateSwapchain();
  // With vsync, the frame before this one shown (a tenth of a second at
  // most: a hidden window shows nothing).
  if (r == VK_SUCCESS && present && waitForPresent_ && vsync_ && presentId_ > presentIdFirst_)
    waitForPresent_(device_, swapchain_, presentId_ - 1, 100'000'000ull);
  return r == VK_SUCCESS || Fail(present ? "vkQueueSubmit / vkQueuePresentKHR" : "vkQueueSubmit", r);
}

void Context::RecordReadback(const Frame& frame, const Buffer& to) {
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = frame.image;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  b.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  vkCmdPipelineBarrier(frame.cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                       nullptr, 0, nullptr, 1, &b);
  VkBufferImageCopy copy{};
  copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  copy.imageExtent = {extent_.width, extent_.height, 1};
  vkCmdCopyImageToBuffer(frame.cmd, frame.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.buffer, 1, &copy);
  b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  b.dstAccessMask = 0;
  vkCmdPipelineBarrier(frame.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr,
                       0, nullptr, 1, &b);
}

uint32_t Context::MemoryType(uint32_t bits, VkMemoryPropertyFlags flags) const {
  for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i)
    if ((bits & (1u << i)) && (memory_.memoryTypes[i].propertyFlags & flags) == flags) return i;
  return UINT32_MAX;
}

bool Context::CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, Buffer* out) {
  const bool small = hostVisible && size <= kSmallBuffer;
  if (small) {
    for (size_t i = spare_.size(); i-- > 0;)
      if (spare_[i].usage == usage) {
        *out = spare_[i];
        out->size = size;
        spare_.erase(spare_.begin() + static_cast<std::ptrdiff_t>(i));
        return true;
      }
  }
  const VkDeviceSize asked = size;
  if (small) size = kSmallBuffer;
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = size;
  bi.usage = usage;
  bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  T3R_VK_CHECK(vkCreateBuffer(device_, &bi, nullptr, &out->buffer), "buffer");
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(device_, out->buffer, &req);
  const VkMemoryPropertyFlags flags = hostVisible
                                          ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                          : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = MemoryType(req.memoryTypeBits, flags);
  if (ai.memoryTypeIndex == UINT32_MAX) return Fail("no memory type for a buffer");
  T3R_VK_CHECK(vkAllocateMemory(device_, &ai, nullptr, &out->memory), "buffer memory");
  T3R_VK_CHECK(vkBindBufferMemory(device_, out->buffer, out->memory, 0), "bind buffer");
  if (hostVisible) T3R_VK_CHECK(vkMapMemory(device_, out->memory, 0, size, 0, &out->mapped), "map buffer");
  out->size = asked;
  out->usage = usage;
  return true;
}

void Context::Destroy(Buffer* b) {
  if (b->buffer) vkDestroyBuffer(device_, b->buffer, nullptr);
  if (b->memory) vkFreeMemory(device_, b->memory, nullptr);
  *b = Buffer{};
}

bool Context::CreateImage(const VkImageCreateInfo& info, VkImageAspectFlags aspect, VkImageViewType viewType,
                          Image* out, const VkComponentMapping& swizzle) {
  T3R_VK_CHECK(vkCreateImage(device_, &info, nullptr, &out->image), "image");
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(device_, out->image, &req);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = MemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (ai.memoryTypeIndex == UINT32_MAX) return Fail("no memory type for an image");
  T3R_VK_CHECK(vkAllocateMemory(device_, &ai, nullptr, &out->memory), "image memory");
  T3R_VK_CHECK(vkBindImageMemory(device_, out->image, out->memory, 0), "bind image");
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = out->image;
  vi.viewType = viewType;
  vi.format = info.format;
  vi.components = swizzle;
  vi.subresourceRange = {aspect, 0, info.mipLevels, 0, info.arrayLayers};
  T3R_VK_CHECK(vkCreateImageView(device_, &vi, nullptr, &out->view), "image view");
  return true;
}

void Context::Destroy(Image* i) {
  if (i->view) vkDestroyImageView(device_, i->view, nullptr);
  if (i->image) vkDestroyImage(device_, i->image, nullptr);
  if (i->memory) vkFreeMemory(device_, i->memory, nullptr);
  *i = Image{};
}

void Context::Retire(Buffer* b) {
  if (b->buffer) retiredBuffers_.emplace_back(recordingSerial(), *b);
  *b = Buffer{};
}
void Context::Retire(Image* i) {
  if (i->image) retiredImages_.emplace_back(recordingSerial(), *i);
  *i = Image{};
}

void Context::Retire(std::function<void(VkDevice)> destroy) {
  retiredOther_.emplace_back(recordingSerial(), std::move(destroy));
}

uint64_t Context::completedSerial() {
  uint64_t value = 0;
  if (timeline_ && vkGetSemaphoreCounterValue(device_, timeline_, &value) == VK_SUCCESS) {
    uint64_t seen = completed_;
    while (value > seen && !completed_.compare_exchange_weak(seen, value)) {
    }
  }
  return completed_;
}

void Context::WaitSerial(uint64_t serial) {
  if (serial <= completed_) return;
  VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
  wi.semaphoreCount = 1;
  wi.pSemaphores = &timeline_;
  wi.pValues = &serial;
  vkWaitSemaphores(device_, &wi, UINT64_MAX);
  completedSerial();
}

void Context::SignalSerial(uint64_t serial) {
  if (serial <= completedSerial()) return;
  VkSemaphoreSignalInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
  si.semaphore = timeline_;
  si.value = serial;
  vkSignalSemaphore(device_, &si);
  completedSerial();
}

uint64_t Context::EndSerial(VkCommandBuffer* uploads) {
  const uint64_t serial = recording_;
  *uploads = VK_NULL_HANDLE;
  if (open_ >= 0) {
    vkEndCommandBuffer(batches_[open_].cmd);
    *uploads = batches_[open_].cmd;
    batches_[open_].serial = serial;
    open_ = -1;
  }
  recording_ = serial + 1;
  return serial;
}

void Context::Collect() {
  auto done = [&](const auto& e) { return e.first <= completed_; };
  for (auto& e : retiredBuffers_)
    if (done(e)) {
      if (e.second.mapped && e.second.size <= kSmallBuffer && spare_.size() < kSpareMax)
        spare_.push_back(e.second);
      else
        Destroy(&e.second);
    }
  for (auto& e : retiredImages_)
    if (done(e)) Destroy(&e.second);
  for (auto& e : retiredOther_)
    if (done(e)) e.second(device_);
  retiredOther_.erase(std::remove_if(retiredOther_.begin(), retiredOther_.end(), done), retiredOther_.end());
  retiredBuffers_.erase(std::remove_if(retiredBuffers_.begin(), retiredBuffers_.end(), done), retiredBuffers_.end());
  retiredImages_.erase(std::remove_if(retiredImages_.begin(), retiredImages_.end(), done), retiredImages_.end());
}

bool Context::OpenBatch() {
  if (open_ >= 0) return true;
  completedSerial();
  Collect();
  int pick = -1;
  for (size_t i = 0; i < batches_.size(); ++i)
    if (batches_[i].serial <= completed_) {
      pick = static_cast<int>(i);
      break;
    }
  if (pick < 0) {
    Batch b;
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pi.queueFamilyIndex = queueFamily_;
    T3R_VK_CHECK(vkCreateCommandPool(device_, &pi, nullptr, &b.pool), "upload pool");
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = b.pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    T3R_VK_CHECK(vkAllocateCommandBuffers(device_, &ai, &b.cmd), "upload command buffer");
    batches_.push_back(std::move(b));
    pick = static_cast<int>(batches_.size() - 1);
  } else {
    vkResetCommandPool(device_, batches_[pick].pool, 0);
  }
  Batch& b = batches_[pick];
  for (Chunk& c : b.chunks) c.used = 0;
  b.serial = UINT64_MAX;  // not reusable while open
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(b.cmd, &bi);
  open_ = pick;
  return true;
}

VkCommandBuffer Context::UploadCommands() { return OpenBatch() ? batches_[open_].cmd : VK_NULL_HANDLE; }

bool Context::Stage(VkDeviceSize size, Staging* out) {
  if (!OpenBatch()) return false;
  Batch& b = batches_[open_];
  constexpr VkDeviceSize kChunk = 4u << 20, kAlign = 16;
  for (Chunk& c : b.chunks) {
    const VkDeviceSize at = (c.used + kAlign - 1) / kAlign * kAlign;
    if (at + size <= c.buffer.size) {
      c.used = at + size;
      *out = {static_cast<uint8_t*>(c.buffer.mapped) + at, c.buffer.buffer, at};
      return true;
    }
  }
  Chunk c;
  if (!CreateBuffer(std::max(kChunk, size), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, &c.buffer)) return false;
  c.used = size;
  *out = {c.buffer.mapped, c.buffer.buffer, 0};
  b.chunks.push_back(c);
  return true;
}

bool Context::Submit(const std::function<void(VkCommandBuffer)>& record) {
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = uploadPool_;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  VkCommandBuffer cmd;
  T3R_VK_CHECK(vkAllocateCommandBuffers(device_, &ai, &cmd), "upload command buffer");
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cmd, &bi);
  record(cmd);
  vkEndCommandBuffer(cmd);
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence;
  T3R_VK_CHECK(vkCreateFence(device_, &fi, nullptr, &fence), "upload fence");
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  VkResult r;
  {
    std::lock_guard<std::mutex> lock(queueMutex_);
    r = vkQueueSubmit(queue_, 1, &si, fence);
  }
  if (r == VK_SUCCESS) vkWaitForFences(device_, 1, &fence, VK_TRUE, UINT64_MAX);
  vkDestroyFence(device_, fence, nullptr);
  vkResetCommandPool(device_, uploadPool_, 0);
  return r == VK_SUCCESS || Fail("upload submit", r);
}

VkShaderModule Context::CreateShader(const std::vector<uint32_t>& spirv) {
  VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  ci.codeSize = spirv.size() * 4;
  ci.pCode = spirv.data();
  VkShaderModule m = VK_NULL_HANDLE;
  if (vkCreateShaderModule(device_, &ci, nullptr, &m) != VK_SUCCESS) Fail("shader module");
  return m;
}

void Context::Shutdown() {
  if (device_) {
    vkDeviceWaitIdle(device_);
    DestroySwapchain();
    for (Batch& b : batches_) {
      for (Chunk& c : b.chunks) Destroy(&c.buffer);
      vkDestroyCommandPool(device_, b.pool, nullptr);
    }
    batches_.clear();
    open_ = -1;
    completed_ = UINT64_MAX;  // idle: everything retired goes
    Collect();
    for (Buffer& b : spare_) Destroy(&b);
    spare_.clear();
    completed_ = 0;
    recording_ = 1;
    if (timeline_) vkDestroySemaphore(device_, timeline_, nullptr);
    timeline_ = VK_NULL_HANDLE;
    for (Slot& s : slots_) {
      if (s.acquired) vkDestroySemaphore(device_, s.acquired, nullptr);
      if (s.pool) vkDestroyCommandPool(device_, s.pool, nullptr);
      s = Slot{};
    }
    if (uploadPool_) vkDestroyCommandPool(device_, uploadPool_, nullptr);
    if (renderPass_) vkDestroyRenderPass(device_, renderPass_, nullptr);
    vkDestroyDevice(device_, nullptr);
  }
  device_ = VK_NULL_HANDLE;
  uploadPool_ = VK_NULL_HANDLE;
  renderPass_ = VK_NULL_HANDLE;
  if (instance_) {
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    if (messenger_ && vkDestroyDebugUtilsMessengerEXT) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
    vkDestroyInstance(instance_, nullptr);
  }
  instance_ = VK_NULL_HANDLE;
  surface_ = VK_NULL_HANDLE;
  messenger_ = VK_NULL_HANDLE;
  physical_ = VK_NULL_HANDLE;
}

}  // namespace t3r::render::vk
