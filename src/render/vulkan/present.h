#pragma once
// The present pass: the back buffer drawn onto the swap-chain image through
// the gamma ramp (IDirect3DDevice8::SetGammaRamp, the game's brightness),
// as DXVK does it. Used instead of the plain blit while the ramp is not the
// identity. The ramp is 256 entries per channel, read between entries as
// DXVK's linear-filtered gamma texture does, so the result matches DXVK.
//
// With an HDR10 swap chain (Context::output()) it is always used, and
// encodes the game's SDR picture for it: the ramp (when on), the black
// level, gamma 2.2 to linear light, full white at the chosen paper white,
// BT.709 to BT.2020 primaries, and the PQ curve.
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include "render/vulkan/context.h"

namespace t3r::render::vk {

class PresentPass {
 public:
  bool Create(Context* context, std::string* error);
  void Destroy();
  ~PresentPass() { Destroy(); }

  // Any thread: D3DGAMMARAMP, red, green and blue, 256 16-bit entries each.
  void SetRamp(const uint16_t* ramp);
  // Whether the ramp changes anything (else the caller blits).
  bool active() const { return active_.load(std::memory_order_relaxed); }
  // Whether Record has to run: the ramp, or an HDR swap chain.
  bool needed() const { return active() || hdr(); }
  // Tests: the HDR encoding on any swap chain (its code values, read back
  // from an 8-bit one, are checkable without an HDR display).
  void ForceHdrEncoding(bool on) { forceHdr_ = on; }

  // HDR encoding (any thread): full white's luminance in nits, and the black
  // level in steps of 1/255 of the signal (positive lifts the blacks,
  // negative crushes them).
  void SetHdr(float whiteNits, int blackLevel);

  // The worker: draws `source` (in GENERAL layout, last written as a colour
  // attachment) onto the frame's swap-chain image, which ends in
  // PRESENT_SRC_KHR. Leaves `source` ready to be drawn to again.
  void Record(const Context::Frame& frame, VkImage source, VkImageView sourceView);
  // The source was replaced (the GPU is idle): rewrite the sets next time,
  // even if a new view gets the old handle.
  void Forget() {
    for (VkImageView& v : setViews_) v = VK_NULL_HANDLE;
  }

  // The HDR encoding of one channel of the game's signal (0..1, after the
  // ramp) as the shader does it: the PQ code value (0..1). For tests.
  static float EncodeHdr(float signal, float whiteNits, int blackLevel);

 private:
  // 257 vec4 ramp entries, then two vec4 of HDR parameters, rounded up to
  // 256 bytes.
  static constexpr VkDeviceSize kRampBytes = 4352;
  bool CreatePipelines();
  void DestroyPipelines();
  Context* ctx_ = nullptr;
  VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkPipeline pipeline_ = VK_NULL_HANDLE;     // SDR: through the ramp
  VkPipeline hdrPipeline_ = VK_NULL_HANDLE;  // HDR10 encoding
  uint32_t pipelineRenderPass_ = 0;          // Context::renderPassSerial() they were made for
  VkSampler sampler_ = VK_NULL_HANDLE;
  VkDescriptorPool pool_ = VK_NULL_HANDLE;
  VkDescriptorSet sets_[Context::kFramesInFlight] = {};
  VkImageView setViews_[Context::kFramesInFlight] = {};
  Buffer ramps_;  // a copy of the ramp per frame in flight
  std::mutex rampMutex_;
  std::array<uint16_t, 768> ramp_{};
  std::atomic<bool> active_{false};
  std::atomic<float> whiteNits_{200.0f};
  std::atomic<int> blackLevel_{0};
  bool forceHdr_ = false;
  bool hdr() const { return forceHdr_ || (ctx_ && ctx_->output() == Output::kHdr10); }
};

}  // namespace t3r::render::vk
