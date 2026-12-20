#pragma once
// Recorded commands for one submit (see Tracker): the recording thread
// appends, the submitting thread replays them into a command buffer. The
// frequent commands are stored as plain data; the rare ones (transfers,
// barriers) as functions. Portable.
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

#include "render/vulkan/vk.h"

namespace t3r::render::vk {

class CmdList {
 public:
  void BeginRenderPass(VkRenderPass pass, VkFramebuffer framebuffer, uint32_t width, uint32_t height) {
    Put(kBeginPass, BeginPass{pass, framebuffer, width, height});
  }
  void EndRenderPass() { Put(kEndPass, Empty{}); }
  void BindPipeline(VkPipeline pipeline) { Put(kPipeline, pipeline); }
  void BindDescriptorSet(VkPipelineLayout layout, VkDescriptorSet set, uint32_t vsOffset, uint32_t psOffset) {
    Put(kSet, Set{layout, set, vsOffset, psOffset});
  }
  void BindVertexBuffer(VkBuffer buffer, VkDeviceSize offset) { Put(kVertices, Vertices{buffer, offset}); }
  void BindIndexBuffer(VkBuffer buffer, VkIndexType type) { Put(kIndices, Indices{buffer, type}); }
  void SetViewport(const VkViewport& viewport, const VkRect2D& scissor) { Put(kViewport, Viewport{viewport, scissor}); }
  void SetStencil(uint32_t reference, uint32_t compareMask, uint32_t writeMask) {
    Put(kStencil, Stencil{reference, compareMask, writeMask});
  }
  void SetDepthBounds(float min, float max) { Put(kDepthBounds, DepthBounds{min, max}); }
  void Draw(uint32_t count, uint32_t first) { Put(kDraw, DrawArgs{count, first}); }
  void DrawIndexed(uint32_t count, uint32_t firstIndex, int32_t vertexOffset) {
    Put(kDrawIndexed, DrawIndexedArgs{count, firstIndex, vertexOffset});
  }
  void ClearAttachments(uint32_t count, const VkClearAttachment* attachments, const VkClearRect& rect) {
    Clear c{};
    c.count = count;
    std::memcpy(c.attachments, attachments, count * sizeof *attachments);
    c.rect = rect;
    Put(kClear, c);
  }
  // Anything else; `record` runs on the submitting thread.
  void Call(std::function<void(VkCommandBuffer)> record) {
    Put(kCall, static_cast<uint32_t>(calls_.size()));
    calls_.push_back(std::move(record));
  }

  bool empty() const { return bytes_.empty(); }
  void Reset() {
    bytes_.clear();
    calls_.clear();
  }
  void Replay(VkCommandBuffer cmd) const {
    const uint8_t* p = bytes_.data();
    const uint8_t* end = p + bytes_.size();
    while (p < end) {
      const uint8_t op = *p++;
      switch (op) {
        case kBeginPass: {
          const auto a = Get<BeginPass>(&p);
          VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
          bi.renderPass = a.pass;
          bi.framebuffer = a.framebuffer;
          bi.renderArea = {{0, 0}, {a.width, a.height}};
          vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
          break;
        }
        case kEndPass:
          Get<Empty>(&p);
          vkCmdEndRenderPass(cmd);
          break;
        case kPipeline:
          vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, Get<VkPipeline>(&p));
          break;
        case kSet: {
          const auto a = Get<Set>(&p);
          const uint32_t offsets[2] = {a.vsOffset, a.psOffset};
          vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, a.layout, 0, 1, &a.set, 2, offsets);
          break;
        }
        case kVertices: {
          const auto a = Get<Vertices>(&p);
          vkCmdBindVertexBuffers(cmd, 0, 1, &a.buffer, &a.offset);
          break;
        }
        case kIndices: {
          const auto a = Get<Indices>(&p);
          vkCmdBindIndexBuffer(cmd, a.buffer, 0, a.type);
          break;
        }
        case kViewport: {
          const auto a = Get<Viewport>(&p);
          vkCmdSetViewport(cmd, 0, 1, &a.viewport);
          vkCmdSetScissor(cmd, 0, 1, &a.scissor);
          break;
        }
        case kStencil: {
          const auto a = Get<Stencil>(&p);
          vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, a.reference);
          vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, a.compareMask);
          vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, a.writeMask);
          break;
        }
        case kDepthBounds: {
          const auto a = Get<DepthBounds>(&p);
          vkCmdSetDepthBounds(cmd, a.min, a.max);
          break;
        }
        case kDraw: {
          const auto a = Get<DrawArgs>(&p);
          vkCmdDraw(cmd, a.count, 1, a.first, 0);
          break;
        }
        case kDrawIndexed: {
          const auto a = Get<DrawIndexedArgs>(&p);
          vkCmdDrawIndexed(cmd, a.count, 1, a.firstIndex, a.vertexOffset, 0);
          break;
        }
        case kClear: {
          const auto a = Get<Clear>(&p);
          vkCmdClearAttachments(cmd, a.count, a.attachments, 1, &a.rect);
          break;
        }
        case kCall:
          calls_[Get<uint32_t>(&p)](cmd);
          break;
        default:
          return;
      }
    }
  }

 private:
  enum : uint8_t {
    kBeginPass,
    kEndPass,
    kPipeline,
    kSet,
    kVertices,
    kIndices,
    kViewport,
    kStencil,
    kDepthBounds,
    kDraw,
    kDrawIndexed,
    kClear,
    kCall,
  };
  struct Empty {};
  struct BeginPass {
    VkRenderPass pass;
    VkFramebuffer framebuffer;
    uint32_t width, height;
  };
  struct Set {
    VkPipelineLayout layout;
    VkDescriptorSet set;
    uint32_t vsOffset, psOffset;
  };
  struct Vertices {
    VkBuffer buffer;
    VkDeviceSize offset;
  };
  struct Indices {
    VkBuffer buffer;
    VkIndexType type;
  };
  struct Viewport {
    VkViewport viewport;
    VkRect2D scissor;
  };
  struct Stencil {
    uint32_t reference, compareMask, writeMask;
  };
  struct DepthBounds {
    float min, max;
  };
  struct DrawArgs {
    uint32_t count, first;
  };
  struct DrawIndexedArgs {
    uint32_t count, firstIndex;
    int32_t vertexOffset;
  };
  struct Clear {
    uint32_t count;
    VkClearAttachment attachments[2];
    VkClearRect rect;
  };

  template <typename T>
  void Put(uint8_t op, const T& v) {
    const size_t at = bytes_.size();
    bytes_.resize(at + 1 + sizeof(T));
    bytes_[at] = op;
    std::memcpy(bytes_.data() + at + 1, &v, sizeof(T));
  }
  template <typename T>
  static T Get(const uint8_t** p) {
    T v;
    std::memcpy(&v, *p, sizeof(T));
    *p += sizeof(T);
    return v;
  }

  std::vector<uint8_t> bytes_;
  std::vector<std::function<void(VkCommandBuffer)>> calls_;
};

}  // namespace t3r::render::vk
