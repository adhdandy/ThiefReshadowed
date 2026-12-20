#pragma once
// The state tracker (milestone 3 of docs/RENDERER_REWRITE.md): Direct3D 8
// state in, Vulkan out. It keeps the device state the game sets (render
// states, texture stage states, shaders, constants, streams, textures,
// viewport), and at each draw turns it into a pipeline (cached by key),
// constant blocks (a per-frame ring with dynamic offsets) and a descriptor
// set. Portable.
//
// Values are Direct3D 8's: state numbers, D3DBLEND / D3DCMP / D3DSTENCILOP
// / D3DCULL / D3DPT and the D3DVSD vertex declaration tokens. Resources are
// resources.h's; each draw marks the ones it reads as used by the frame, so
// their locks know when to rename.
//
// Threads: the tracker records commands into a CmdList; a worker thread
// replays each list into the frame's command buffer, submits and presents
// (Context's frame functions run there). Everything else, including the
// pipelines and descriptor sets, stays on the calling thread. Draws wait
// for nothing; reading a target back waits for the work before it.
//
// Targets: the tracker draws into its own back buffer (with the depth/
// stencil buffer, D3D's auto depth surface) or into render-target textures,
// one render pass per target switch. EndFrame copies the back buffer to the
// swap chain (scaled when the window differs) and presents.
//
// Fixed function: SetFVF instead of a vertex shader, or pixel shader 0,
// draws with shaders generated from the FVF and the stage states (fixed.h),
// cached by key. DrawUP copies its vertices into a per-frame ring.
//
// Fog: vertex fog (the factor from oFog, or the specular alpha under fixed
// function). Not covered yet: table fog, fixed-function FOGVERTEXMODE, the
// WRAPn states.
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <unordered_map>
#include <vector>

#include "render/vulkan/present.h"
#include "render/vulkan/cmdlist.h"
#include "render/vulkan/context.h"
#include "render/vulkan/resources.h"
#include "render/vulkan/sm1.h"
#include "render/vulkan/taa.h"

namespace t3r::render::vk {

class Tracker {
 public:
  explicit Tracker(Context* context);
  ~Tracker();
  // The back buffer's size and D3D format (A8R8G8B8 / X8R8G8B8).
  bool Init(std::string* error, uint32_t width, uint32_t height, uint32_t format = kFormatX8R8G8B8);
  void Shutdown();

  // Shaders. `declaration` is D3D8's vertex declaration (D3DVSD tokens up to
  // D3DVSD_END), stream 0 only. Returns a handle (never 0), or 0 with
  // lastError() on failure.
  uint32_t CreateVertexShader(const uint32_t* declaration, const uint32_t* code, size_t words);
  uint32_t CreatePixelShader(const uint32_t* code, size_t words);

  // State.
  void SetRenderState(uint32_t state, uint32_t value);
  uint32_t GetRenderState(uint32_t state) const { return state < kRenderStates ? rs_[state] : 0; }
  void SetTextureStageState(uint32_t stage, uint32_t type, uint32_t value);
  void SetVertexShader(uint32_t handle);
  // Fixed-function vertex processing for this FVF (instead of a shader).
  void SetFVF(uint32_t fvf);
  // D3DTS_VIEW (2), D3DTS_PROJECTION (3), D3DTS_WORLD (256): row-major 4x4.
  void SetTransform(uint32_t type, const float* matrix);
  void GetTransform(uint32_t type, float* matrix) const;
  void SetPixelShader(uint32_t handle);
  void SetVertexShaderConstants(uint32_t reg, const void* data, uint32_t count);
  void SetPixelShaderConstants(uint32_t reg, const void* data, uint32_t count);
  void SetTexture(uint32_t stage, TextureResource* texture);  // null = none
  void SetStreamSource(BufferResource* buffer, uint32_t stride);
  void SetIndices(BufferResource* buffer, uint32_t baseVertex);
  // A render-target texture, or null for the back buffer; with or without
  // the depth/stencil buffer (dropped when the target is larger). Resets the
  // viewport to the whole target, as D3D8 does.
  void SetRenderTarget(TextureResource* color, bool depth);
  TextureResource* backBuffer() { return &backBuffer_; }
  // D3DGAMMARAMP (768 16-bit entries), applied when the frame is presented.
  void SetGammaRamp(const uint16_t* ramp) { present_.SetRamp(ramp); }
  bool GammaActive() const { return present_.active(); }
  // HDR output's encoding (PresentPass::SetHdr); the swap chain's kind is
  // the context's (RequestHdr).
  void SetHdr(float whiteNits, int blackLevel) { present_.SetHdr(whiteNits, blackLevel); }
  void ForceHdrEncoding(bool on) { present_.ForceHdrEncoding(on); }  // tests
  // Temporal anti-aliasing (taa.h), used where the device has what it needs.
  void SetTaa(bool on) { taaOn_ = on; }
  // The game's 3D scene, between BeginFrame and EndFrame: the draws from
  // here to EndScenePart are jittered. The cameras as TaaPass::SetCamera;
  // a part with the world's camera again gives none (view null).
  void BeginScenePart(TaaPass::Camera camera, const float* view, const float* projection, float minZ, float maxZ);
  // `resolve`: the scene is complete in the current render target.
  void EndScenePart(bool resolve);
  // One light's shadow volumes and the geometry it lights, until
  // EndShadowLight. `min` / `max`: the world box the light reaches,
  // `viewProjection` a row-major 4x4 for row vectors. Drawing and the stencil
  // clear are limited to the box on screen (and in depth, where the device
  // can).
  void BeginShadowLight(const float* min, const float* max, const float* viewProjection);
  void EndShadowLight();
  // Reset to another size: a new back buffer and depth buffer (out of a
  // frame; waits for the GPU). The back buffer is bound again, with depth.
  bool ResizeTargets(uint32_t width, uint32_t height, uint32_t format);
  // D3DVIEWPORT8: pixels, and the depth range.
  void SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height, float minZ, float maxZ);

  // Frame and drawing (between BeginFrame and EndFrame).
  bool BeginFrame();
  // Readback: as Context::RecordReadback, recorded at the end of the frame
  // (readable after Finish).
  bool EndFrame(const Buffer* readback = nullptr);
  // Waits until everything recorded so far has run on the GPU.
  void Finish();
  // The window's new size: the swap chain is rebuilt (on the worker).
  void Resize(uint32_t width, uint32_t height);
  // The window went away or came back (Context::SetSurface, on the worker).
  void SetSurface(bool present);
  // Copies a rectangle (x0, y0, x1, y1; null = all) of a render target to
  // (x, y) in another; null = the back buffer. In or out of a frame.
  bool CopyTarget(TextureResource* src, const int32_t* rect, TextureResource* dst, int32_t x, int32_t y);
  // Reads a render target (null = the back buffer) into memory, rows of
  // 4-byte texels as D3D lays them out. Waits for the work recorded so far
  // (a mid-frame submit when in a frame).
  bool ReadTarget(TextureResource* src, void* to, uint32_t pitch);
  // The viewport, or a rectangle inside it (x0, y0, x1, y1), as D3D clips.
  void Clear(uint32_t flags, uint32_t color, float z, uint32_t stencil, const int32_t* rect = nullptr);
  uint32_t TargetWidth() const { return target_->width(0); }
  uint32_t TargetHeight() const { return target_->height(0); }
  void Draw(uint32_t type, uint32_t startVertex, uint32_t primCount);
  void DrawIndexed(uint32_t type, uint32_t minIndex, uint32_t numVertices, uint32_t startIndex, uint32_t primCount);
  // Vertices from memory (stream 0 is unset afterwards, as in D3D).
  void DrawUP(uint32_t type, uint32_t primCount, const void* vertices, uint32_t stride);
  // Untextured triangles over the back buffer, blended by their alpha:
  // `vertices` are x, y (pixels), z, rhw and an ARGB colour (FVF XYZRHW |
  // DIFFUSE, 20 bytes). The game's state is left as it was.
  void DrawOverlay(const void* vertices, uint32_t triangles);

  struct Stats {
    uint32_t draws = 0, pipelines = 0, descriptorSets = 0, skipped = 0;
    uint32_t fixedShaders = 0, unsupportedOps = 0;
    uint32_t taaFrames = 0;  // resolved
    uint32_t tableFog = 0;  // draws with table fog, which is not supported (drawn without)
  };
  const Stats& stats() const { return stats_; }
  const std::string& lastError() const { return error_; }

  static constexpr uint32_t kRenderStates = 256;
  static constexpr uint32_t kStageStates = 32;

 private:
  struct VertexShader;
  struct PixelShader;
  struct PipelineKey {
    uint32_t vs = 0, ps = 0, stride = 0;
    uint8_t topology = 0, blendEnable = 0, srcBlend = 0, dstBlend = 0, blendOp = 0, writeMask = 0;
    uint8_t depthTest = 0, depthWrite = 0, depthFunc = 0, cull = 0, fill = 0, alphaFunc = 0, flat = 0;
    uint8_t stencilEnable = 0, stencilFunc = 0, stencilFail = 0, stencilZFail = 0, stencilPass = 0;
    uint8_t cubeStages = 0, target = 0;  // target: bit 0 depth attached, bit 1 has alpha
    uint8_t fog = 0, depthBounds = 0, pad[2] = {};
    bool operator==(const PipelineKey& o) const;
  };
  struct KeyHash {
    size_t operator()(const PipelineKey& k) const;
  };
  struct SamplerKey {
    uint32_t address[3], mag, min, mip, bias, anisotropy;
    bool operator==(const SamplerKey& o) const;
  };
  struct SamplerHash {
    size_t operator()(const SamplerKey& k) const;
  };
  // A descriptor set's contents besides the constant ring (the slot's).
  struct SetKey {
    VkImageView view[sm1::kStages];
    VkSampler sampler[sm1::kStages];
    uint32_t layout[sm1::kStages];
    bool operator==(const SetKey& o) const { return std::memcmp(this, &o, sizeof o) == 0; }
  };
  struct SetHash {
    size_t operator()(const SetKey& k) const;
  };
  struct Slot {
    Buffer ring;
    VkDeviceSize used = 0;
    Buffer vertices;  // DrawUP
    VkDeviceSize vertexUsed = 0;
    std::vector<VkDescriptorPool> pools;
    size_t pool = 0;
    // The frame's sets by contents: draws switch between a few texture sets.
    std::unordered_map<SetKey, VkDescriptorSet, SetHash> sets;
  };

  bool Fail(const std::string& what);
  struct Up {
    VkBuffer buffer;
    VkDeviceSize offset;
    uint32_t stride;
  };
  bool Flush(uint32_t topology, const Up* up = nullptr);
  uint32_t FixedVertex();
  uint32_t FixedPixel();
  float* Matrix(uint32_t type);
  bool EnsurePass();
  // `source` at the size of `target_`, every texel averaged in (in halves).
  // Null if it cannot be made.
  TextureResource* Shrink(TextureResource* source);
  void EndPass();
  // The worker thread and what it runs.
  struct Job {
    enum Kind { kFlush, kPresent, kResize, kSurface, kStop } kind = kFlush;
    CmdList* cmds = nullptr;
    uint64_t serial = 0;
    VkCommandBuffer uploads = VK_NULL_HANDLE;
    const Buffer* readback = nullptr;
    uint32_t width = 0, height = 0;  // kResize; kSurface: width 1 = present
  };
  // Hands the list recorded so far to the worker (kFlush or kPresent) as a
  // submit; returns its serial.
  uint64_t Send(Job::Kind kind, const Buffer* readback = nullptr);
  void Post(const Job& job);
  // Waits until the worker has submitted everything sent.
  void Drain();
  void Work();
  void RecordPresent(VkCommandBuffer cmd, VkImage image);
  CmdList* NewList();
  // Around transfers on render targets (kept in GENERAL layout): after
  // drawing and sampling, and back.
  void TransferBarrier(VkCommandBuffer cmd, bool before);
  // Records with `record` into the frame, or a one-off submit out of one;
  // `wait` flushes the frame so the result is on the host.
  bool RecordTransfer(const std::function<void(VkCommandBuffer)>& record, bool wait);
  VkPipeline Pipeline(const PipelineKey& key);
  VkShaderModule VertexModule(VertexShader& vs, bool flat);
  VkShaderModule PixelModule(PixelShader& ps, const sm1::Options& options);
  VkSampler Sampler(uint32_t stage);
  VkDescriptorSet AllocateSet();
  bool Upload(const void* data, VkDeviceSize size, uint32_t* offset);
  void ResetState();
  bool CreateDepth(uint32_t width, uint32_t height, std::string* error);
  // D3DRS_FOGCOLOR as three floats.
  void FogColor(float* rgb) const;

  Context* ctx_;
  std::string error_;
  Stats stats_;
  VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  Image zero2D_, zeroCube_;  // empty stages read (0, 0, 0, 0) under a pixel shader
  Image white2D_;            // and (1, 1, 1, 1) under fixed function
  bool setFixedPs_ = false;  // the descriptor set was written for fixed function
  TextureResource backBuffer_;
  std::vector<std::unique_ptr<TextureResource>> shrunk_;  // Shrink's steps, largest first
  PresentPass present_;  // through the gamma ramp, when it isn't the identity
  TaaPass taa_;
  bool taaOn_ = false, jitter_ = false;
  Image depth_;
  uint32_t depthWidth_ = 0, depthHeight_ = 0;
  VkRenderPass passes_[2] = {};  // without, with depth
  TextureResource* target_ = &backBuffer_;
  bool useDepth_ = true, passOpen_ = false;
  Slot slots_[Context::kFramesInFlight];
  uint32_t slot_ = 0;
  uint64_t slotSerial_[Context::kFramesInFlight] = {};  // the last submit using each slot
  bool inFrame_ = false;
  CmdList* cmds_ = nullptr;  // being recorded

  std::thread worker_;
  std::mutex jobMutex_;
  std::condition_variable jobReady_, jobDone_;
  std::deque<Job> jobs_;
  bool working_ = false;  // a job is running
  uint64_t presentsSent_ = 0, presentsDone_ = 0;  // kPresent jobs; done guarded by jobMutex_
  std::vector<std::unique_ptr<CmdList>> lists_;
  std::vector<CmdList*> freeLists_;  // guarded by jobMutex_
  std::string workerError_;          // guarded by jobMutex_
  uint32_t resizeWidth_ = 0, resizeHeight_ = 0;
  // Worker side.
  Context::Frame frame_{};
  bool frameOpen_ = false;

  std::vector<std::unique_ptr<VertexShader>> vertexShaders_;
  std::vector<std::unique_ptr<PixelShader>> pixelShaders_;
  std::unordered_map<PipelineKey, VkPipeline, KeyHash> pipelines_;
  std::unordered_map<SamplerKey, VkSampler, SamplerHash> samplers_;

  // Direct3D state.
  uint32_t rs_[kRenderStates] = {};
  uint32_t tss_[sm1::kStages][kStageStates] = {};
  uint32_t vs_ = 0, ps_ = 0, fvf_ = 0;
  float world_[16], view_[16], projection_[16];
  uint32_t vpX_ = 0, vpY_ = 0, vpWidth_ = 0, vpHeight_ = 0;
  // Fixed function: the generated shaders by key, the current ones, and
  // their constant blocks (which block was uploaded last: vs/psFixed_).
  std::unordered_map<uint64_t, uint32_t> fixedVertex_;
  std::unordered_map<std::string, uint32_t> fixedPixel_;
  uint32_t fixedVs_ = 0, fixedPs_ = 0;
  bool fixedVsKeyDirty_ = true, fixedPsKeyDirty_ = true;
  bool fixedVsConstDirty_ = true, fixedPsConstDirty_ = true, vsFixed_ = false, psFixed_ = false;
  float vsConst_[(sm1::kVertexConstants + 1) * 4] = {};  // + the fixup
  float psConst_[(sm1::kPixelConstants + 1) * 4] = {};   // + misc
  TextureResource* textures_[sm1::kStages] = {};
  BufferResource* stream_ = nullptr;
  uint32_t stride_ = 0;
  BufferResource* indices_ = nullptr;
  uint32_t baseVertex_ = 0;
  VkViewport viewport_{};
  VkRect2D scissor_{};
  bool shadowLight_ = false;  // BeginShadowLight: the light's part of the viewport
  VkRect2D lightRect_{};
  float lightZ_[2] = {0, 1};

  // What changed since the last draw.
  bool vsConstDirty_ = true, psConstDirty_ = true, setDirty_ = true, viewportDirty_ = true;
  bool stencilDirty_ = true, depthBoundsDirty_ = true;
  VkBuffer boundStream_ = VK_NULL_HANDLE, boundIndices_ = VK_NULL_HANDLE;  // renames change them
  VkDeviceSize boundStreamOffset_ = 0;
  uint32_t vsOffset_ = 0, psOffset_ = 0;
  VkDescriptorSet set_ = VK_NULL_HANDLE;
  VkPipeline bound_ = VK_NULL_HANDLE;
};

}  // namespace t3r::render::vk
