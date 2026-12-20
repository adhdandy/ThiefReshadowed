#pragma once
// The Vulkan executor's base (milestone 3 of docs/RENDERER_REWRITE.md):
// instance, device, swap chain with a depth/stencil buffer, one render pass,
// and frames in flight. Portable: the host creates the surface.
//
// Threads: the frame functions (BeginFrame to EndFrame) may run on another
// thread than the rest (resources, uploads, serials), which is the
// recording side; Tracker does this. Each submit is one serial, signalled
// on a timeline semaphore, so either side can poll or wait for it. Needs
// Vulkan 1.2 (timeline semaphores).
#include <atomic>
#include <cstdint>
#include <mutex>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "render/vulkan/vk.h"

namespace t3r::render::vk {

struct Config {
  // Instance extensions the surface needs (VK_KHR_win32_surface, ...).
  std::vector<const char*> surfaceExtensions;
  // Creates the window surface once the instance exists.
  std::function<VkResult(VkInstance, VkSurfaceKHR*)> createSurface;
  uint32_t width = 0, height = 0;
  bool vsync = true;
  // VK_LAYER_KHRONOS_validation when installed; errors are counted.
  bool validation = false;
  // Swap-chain images can be copied from (screenshots, tests).
  bool readable = false;
};

// The swap chain's colour encoding.
enum class Output { kSdr, kHdr10 };

struct Buffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  void* mapped = nullptr;  // host-visible buffers stay mapped
  VkDeviceSize size = 0;
  VkBufferUsageFlags usage = 0;
};
struct Image {
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
};

class Context {
 public:
  static constexpr uint32_t kFramesInFlight = 2;

  bool Init(const Config& config, std::string* error);
  void Shutdown();
  ~Context() { Shutdown(); }

  // A frame: the command buffer is begun, nothing is recorded yet. The
  // caller begins the render pass on `framebuffer` (BeginRenderPass), or
  // writes `image` by transfer (it starts UNDEFINED and must end in
  // PRESENT_SRC_KHR).
  struct Frame {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    uint32_t index = 0;  // swap-chain image
    uint32_t slot = 0;   // frame in flight
    bool acquireWaited = false;  // a FlushFrame submit waited for the image
  };
  // False when no image could be had (minimised window: skip the frame),
  // unless `withoutImage`: then the frame has no image or framebuffer, its
  // commands still run, and nothing is presented.
  bool BeginFrame(Frame* frame, bool withoutImage = false);
  void BeginRenderPass(const Frame& frame, const float clearColor[4]);
  // Submits the frame as `serial` with `uploads` first (from EndSerial), and
  // presents. Without arguments: EndSerial on this thread.
  bool EndFrame(const Frame& frame);
  bool EndFrame(const Frame& frame, uint64_t serial, VkCommandBuffer uploads);
  // Mid-frame: submits what the frame has recorded as `serial` (with
  // `uploads` first), waits for it, and reopens the frame's command buffer,
  // whose state is then reset. EndFrame still submits the rest and presents.
  bool FlushFrame(Frame* frame);
  bool FlushFrame(Frame* frame, uint64_t serial, VkCommandBuffer uploads);
  // After the render pass: copies the frame's image into `to` (host
  // visible, width * height * 4 bytes), readable once the frame is done.
  // Needs Config::readable.
  void RecordReadback(const Frame& frame, const Buffer& to);
  // New window size; the swap chain is rebuilt.
  bool Resize(uint32_t width, uint32_t height);
  // The window went away (false): the swap chain and the surface are
  // destroyed, and frames have no image until it is back (true: a new
  // surface from Config::createSurface). Android's app in the background.
  bool SetSurface(bool present);
  // HDR output (any thread): with `on`, the next BeginFrame rebuilds the
  // swap chain as 10-bit HDR10 (PQ, BT.2020) when the surface offers it;
  // without, as 8-bit sRGB. The colour format and render pass change with
  // it: renderPassSerial() counts the render passes made, so pipelines made
  // for an older one can be rebuilt.
  void RequestHdr(bool on) { hdrWanted_.store(on, std::memory_order_relaxed); }
  // The surface offers HDR10 (known once a swap chain was made; the
  // display's or Windows' HDR switch can change it).
  bool hdrAvailable() const { return hdrAvailable_.load(std::memory_order_relaxed); }
  // Vsync (any thread): a change rebuilds the swap chain at the next
  // BeginFrame with FIFO, or MAILBOX/IMMEDIATE without. Init takes
  // Config::vsync.
  void RequestVsync(bool on) { vsyncWanted_.store(on, std::memory_order_relaxed); }
  Output output() const { return output_; }
  uint32_t renderPassSerial() const { return renderPassSerial_; }

  // Resources.
  bool CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, Buffer* out);
  void Destroy(Buffer* b);
  bool CreateImage(const VkImageCreateInfo& info, VkImageAspectFlags aspect, VkImageViewType viewType, Image* out,
                   const VkComponentMapping& swizzle = {});
  void Destroy(Image* i);
  // Destroyed once the GPU is done with everything submitted so far (and
  // with the frame being recorded).
  void Retire(Buffer* b);
  void Retire(Image* i);
  void Retire(std::function<void(VkDevice)> destroy);

  // Serials: the submit being recorded is recordingSerial(); a resource
  // used by serial n is free to change once completedSerial() >= n.
  uint64_t recordingSerial() const { return recording_; }
  bool presentPacing() const { return waitForPresent_ != nullptr; }
  // Frames wait for the display (vsync with present pacing; any thread).
  bool displayPaced() const { return presentPacing() && vsyncWanted_.load(std::memory_order_relaxed); }
  uint64_t completedSerial();
  void WaitSerial(uint64_t serial);
  // Marks `serial` done from the host (a submit that failed), so nothing
  // waits for it forever.
  void SignalSerial(uint64_t serial);
  // Recording side: ends the serial being recorded and returns it, with the
  // upload commands recorded since (or null), which run first in its submit.
  uint64_t EndSerial(VkCommandBuffer* uploads);
  // Recording side: reuses upload batches and destroys retired objects whose
  // serial is done.
  void Collect();

  // Uploads. Commands go into a buffer that runs before the next frame's
  // (same submit), outside any render pass. Stage() gives host memory for
  // the source, valid until that frame is done.
  struct Staging {
    void* data = nullptr;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
  };
  bool Stage(VkDeviceSize size, Staging* out);
  VkCommandBuffer UploadCommands();
  // Records into a one-time command buffer and waits for it.
  bool Submit(const std::function<void(VkCommandBuffer)>& record);
  VkShaderModule CreateShader(const std::vector<uint32_t>& spirv);

  VkDevice device() const { return device_; }
  VkPhysicalDevice physicalDevice() const { return physical_; }
  VkRenderPass renderPass() const { return renderPass_; }
  VkExtent2D extent() const { return extent_; }
  VkFormat colorFormat() const { return colorFormat_; }
  VkFormat depthFormat() const { return depthFormat_; }
  bool depthSampled() const { return depthSampled_; }  // a shader can read it
  const VkPhysicalDeviceProperties& properties() const { return properties_; }
  const VkPhysicalDeviceFeatures& features() const { return features_; }
  uint32_t validationErrors() const { return validationErrors_; }
  const std::string& lastError() const { return error_; }

 private:
  bool Fail(const char* what, VkResult r = VK_SUCCESS);
  bool CreateInstance();
  bool PickDevice();
  bool CreateDevice();
  bool CreateSwapchain();
  void DestroySwapchain();
  bool CreateRenderPass();
  uint32_t MemoryType(uint32_t bits, VkMemoryPropertyFlags flags) const;
  static VKAPI_ATTR VkBool32 VKAPI_CALL OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                  VkDebugUtilsMessageTypeFlagsEXT type,
                                                  const VkDebugUtilsMessengerCallbackDataEXT* data, void* user);

  Config config_;
  std::string error_;
  VkInstance instance_ = VK_NULL_HANDLE;
  VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
  VkSurfaceKHR surface_ = VK_NULL_HANDLE;
  VkPhysicalDevice physical_ = VK_NULL_HANDLE;
  VkPhysicalDeviceProperties properties_{};
  VkPhysicalDeviceFeatures features_{};
  VkPhysicalDeviceMemoryProperties memory_{};
  uint32_t queueFamily_ = 0;
  VkDevice device_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  VkCommandPool uploadPool_ = VK_NULL_HANDLE;

  VkFormat colorFormat_ = VK_FORMAT_UNDEFINED;
  VkFormat sdrFormat_ = VK_FORMAT_UNDEFINED;
  Output output_ = Output::kSdr;
  std::atomic<bool> hdrWanted_{false}, hdrAvailable_{false}, vsyncWanted_{true};
  bool vsync_ = true;  // the swap chain's
  bool colorSpaceExtension_ = false;  // VK_EXT_swapchain_colorspace
  // Present pacing (VK_KHR_present_id + VK_KHR_present_wait): with vsync,
  // the frame after a present waits until the one before is on screen.
  PFN_vkWaitForPresentKHR waitForPresent_ = nullptr;
  uint64_t presentId_ = 0;       // the last present's
  uint64_t presentIdFirst_ = 0;  // the swap chain's first
  uint32_t renderPassSerial_ = 0;
  VkFormat depthFormat_ = VK_FORMAT_UNDEFINED;
  bool depthSampled_ = false;
  VkRenderPass renderPass_ = VK_NULL_HANDLE;
  VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
  VkExtent2D extent_{};
  std::vector<VkImage> images_;
  std::vector<VkImageView> views_;
  std::vector<VkFramebuffer> framebuffers_;
  std::vector<VkSemaphore> renderDone_;  // per swap-chain image
  Image depth_;

  struct Slot {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE;
    uint64_t serial = 0;  // the last submit from its command buffer
  };
  Slot slots_[kFramesInFlight];
  uint32_t slot_ = 0;
  VkSemaphore timeline_ = VK_NULL_HANDLE;  // signalled with each submit's serial
  std::atomic<uint64_t> recording_{1}, completed_{0};
  std::mutex queueMutex_;  // vkQueueSubmit / vkQueuePresentKHR / waits for idle

  // Upload batches: a command buffer and staging chunks, reused once the
  // frame they went with is done.
  struct Chunk {
    Buffer buffer;
    VkDeviceSize used = 0;
  };
  struct Batch {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    std::vector<Chunk> chunks;
    uint64_t serial = 0;
  };
  bool OpenBatch();
  bool SubmitFrame(const Frame& frame, uint64_t serial, VkCommandBuffer uploads, bool present);
  std::vector<Batch> batches_;
  int open_ = -1;  // the batch being recorded
  std::vector<std::pair<uint64_t, Buffer>> retiredBuffers_;
  // Small host-visible buffers are kSmallBuffer bytes and reused once
  // retired: the game creates and releases a few tiny vertex and index
  // buffers every frame, and each allocation is a call into the kernel.
  static constexpr VkDeviceSize kSmallBuffer = 4096;
  static constexpr size_t kSpareMax = 256;
  std::vector<Buffer> spare_;
  std::vector<std::pair<uint64_t, Image>> retiredImages_;
  std::vector<std::pair<uint64_t, std::function<void(VkDevice)>>> retiredOther_;
  uint32_t validationErrors_ = 0;
};

}  // namespace t3r::render::vk
