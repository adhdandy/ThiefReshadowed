#pragma once
// Temporal anti-aliasing over the game's 3D scene.
//
// While the scene is drawn the tracker shifts its viewport by a fraction of
// a pixel, different each frame. Then, before bloom and the HUD, Record()
// blends the frame into a history image: the history is first moved by the
// camera's motion (from the depth buffer and the two frames' matrices), and
// limited to the colours around each pixel, so that what the camera's motion
// does not explain (characters, changing light) does not leave trails. The
// result goes back into the game's render target. Portable.
//
// The shaders are GLSL (shaders/), compiled by tools/compile_shaders.py.
#include <cstdint>
#include <string>

#include "render/vulkan/cmdlist.h"
#include "render/vulkan/context.h"

namespace t3r::render::vk {

class TaaPass {
 public:
  // The cameras of a frame: the world, and the sky, which has its own
  // position and the far part of the depth range.
  enum Camera { kWorld, kSky, kCameras };

  // False (with *error) if something is missing; the pass is then unused.
  bool Create(Context* context, std::string* error);
  void Destroy();
  bool ready() const { return ctx_ != nullptr; }

  // Every frame: picks the frame's jitter. Without a Record since the last
  // one the history is dropped.
  void BeginFrame();
  // D3D matrices (row vectors, row-major) and the depth range drawn to.
  void SetCamera(Camera camera, const float* view, const float* projection, float minZ, float maxZ);
  // Both cameras' part of the frame is there, so it can be resolved.
  bool HaveCamera() const { return cameras_[kWorld].set; }
  float jitterX() const { return jitter_[0]; }  // pixels, -0.5 to 0.5
  float jitterY() const { return jitter_[1]; }

  // Outside a render pass: resolves `area` of `scene` (width x height, in
  // GENERAL layout) with `depth`, and draws the result back over its colour
  // with `targetPass` / `framebuffer`. The area is the scene's viewport: the
  // game draws a smaller picture while the camera turns fast, and scales it
  // up, so it changes from frame to frame. `slot` is the frame in flight, whose last
  // use the GPU has finished.
  bool Record(CmdList* cmds, uint32_t slot, VkImageView scene, const Image& depth, uint32_t width, uint32_t height,
              const VkRect2D& area, VkRenderPass targetPass, VkFramebuffer framebuffer);
  // The targets were replaced or the picture is another one: start again.
  void Reset() { valid_ = false; }

 private:
  struct Matrix {
    double m[16];
  };
  struct CameraState {
    Matrix viewProjection;
    float minZ = 0, maxZ = 1;
    bool set = false;
  };
  bool CreateHistory(uint32_t width, uint32_t height);
  void RetireHistory();
  bool CreatePipeline(VkRenderPass pass, const std::vector<uint32_t>& fragment, VkColorComponentFlags mask,
                      VkPipeline* out);

  Context* ctx_ = nullptr;
  VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkRenderPass historyPass_ = VK_NULL_HANDLE;
  VkPipeline resolve_ = VK_NULL_HANDLE, output_ = VK_NULL_HANDLE;
  VkRenderPass outputPass_ = VK_NULL_HANDLE;  // what output_ was made for
  VkSampler point_ = VK_NULL_HANDLE, linear_ = VK_NULL_HANDLE;
  VkDescriptorPool pool_ = VK_NULL_HANDLE;
  VkDescriptorSet sets_[Context::kFramesInFlight][2] = {};  // resolve, output
  Buffer params_;
  VkDeviceSize paramStride_ = 0;
  Image history_[2];
  VkFramebuffer framebuffers_[2] = {};
  bool cleared_[2] = {};  // has been drawn to (its layout is defined)
  uint32_t width_ = 0, height_ = 0, current_ = 0, frame_ = 0;
  VkImage depthImage_ = VK_NULL_HANDLE;
  VkImageView depthView_ = VK_NULL_HANDLE;  // the depth aspect only
  bool valid_ = false;     // the history is the last frame's
  bool recorded_ = false;  // this frame was resolved
  float jitter_[2] = {};
  VkRect2D area_{};  // the last frame's
  CameraState cameras_[kCameras], previous_[kCameras];
};

}  // namespace t3r::render::vk
