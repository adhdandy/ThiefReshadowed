#pragma once
// The Vulkan API for the native backend, loaded at run time (no link to the
// loader library): Load() opens it, then LoadInstance() / LoadDevice() fill
// in the rest. Portable; the functions are plain globals named as in the API.
#include <vulkan/vulkan.h>

#define T3R_VK_GLOBAL(X)                  \
  X(vkCreateInstance)                     \
  X(vkEnumerateInstanceExtensionProperties) \
  X(vkEnumerateInstanceLayerProperties)

#define T3R_VK_INSTANCE(X)                     \
  X(vkDestroyInstance)                         \
  X(vkEnumeratePhysicalDevices)                \
  X(vkGetPhysicalDeviceProperties)             \
  X(vkGetPhysicalDeviceFeatures)               \
  X(vkGetPhysicalDeviceFeatures2)              \
  X(vkGetPhysicalDeviceQueueFamilyProperties)  \
  X(vkGetPhysicalDeviceMemoryProperties)       \
  X(vkGetPhysicalDeviceFormatProperties)       \
  X(vkEnumerateDeviceExtensionProperties)      \
  X(vkCreateDevice)                            \
  X(vkGetDeviceProcAddr)                       \
  X(vkDestroySurfaceKHR)                       \
  X(vkGetPhysicalDeviceSurfaceSupportKHR)      \
  X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
  X(vkGetPhysicalDeviceSurfaceFormatsKHR)      \
  X(vkGetPhysicalDeviceSurfacePresentModesKHR)

// Instance functions that may be missing (their extension is optional).
#define T3R_VK_INSTANCE_OPTIONAL(X)    \
  X(vkCreateDebugUtilsMessengerEXT)    \
  X(vkDestroyDebugUtilsMessengerEXT)

#define T3R_VK_DEVICE(X)              \
  X(vkDestroyDevice)                  \
  X(vkGetDeviceQueue)                 \
  X(vkDeviceWaitIdle)                 \
  X(vkCreateSwapchainKHR)             \
  X(vkDestroySwapchainKHR)            \
  X(vkGetSwapchainImagesKHR)          \
  X(vkAcquireNextImageKHR)            \
  X(vkQueuePresentKHR)                \
  X(vkQueueSubmit)                    \
  X(vkQueueWaitIdle)                  \
  X(vkCreateCommandPool)              \
  X(vkDestroyCommandPool)             \
  X(vkResetCommandPool)               \
  X(vkAllocateCommandBuffers)         \
  X(vkBeginCommandBuffer)             \
  X(vkEndCommandBuffer)               \
  X(vkCreateFence)                    \
  X(vkDestroyFence)                   \
  X(vkWaitForFences)                  \
  X(vkGetFenceStatus)                 \
  X(vkResetFences)                    \
  X(vkCreateSemaphore)                \
  X(vkGetSemaphoreCounterValue)       \
  X(vkWaitSemaphores)                 \
  X(vkSignalSemaphore)                \
  X(vkDestroySemaphore)               \
  X(vkAllocateMemory)                 \
  X(vkFreeMemory)                     \
  X(vkMapMemory)                      \
  X(vkUnmapMemory)                    \
  X(vkCreateBuffer)                   \
  X(vkDestroyBuffer)                  \
  X(vkGetBufferMemoryRequirements)    \
  X(vkBindBufferMemory)               \
  X(vkCreateImage)                    \
  X(vkDestroyImage)                   \
  X(vkGetImageMemoryRequirements)     \
  X(vkBindImageMemory)                \
  X(vkCreateImageView)                \
  X(vkDestroyImageView)               \
  X(vkCreateSampler)                  \
  X(vkDestroySampler)                 \
  X(vkCreateRenderPass)               \
  X(vkDestroyRenderPass)              \
  X(vkCreateFramebuffer)              \
  X(vkDestroyFramebuffer)             \
  X(vkCreateShaderModule)             \
  X(vkDestroyShaderModule)            \
  X(vkCreateDescriptorSetLayout)      \
  X(vkDestroyDescriptorSetLayout)     \
  X(vkCreateDescriptorPool)           \
  X(vkDestroyDescriptorPool)          \
  X(vkResetDescriptorPool)            \
  X(vkAllocateDescriptorSets)         \
  X(vkUpdateDescriptorSets)           \
  X(vkCreatePipelineLayout)           \
  X(vkDestroyPipelineLayout)          \
  X(vkCreateGraphicsPipelines)        \
  X(vkDestroyPipeline)                \
  X(vkCmdBeginRenderPass)             \
  X(vkCmdEndRenderPass)               \
  X(vkCmdBindPipeline)                \
  X(vkCmdBindDescriptorSets)          \
  X(vkCmdBindVertexBuffers)           \
  X(vkCmdBindIndexBuffer)             \
  X(vkCmdSetViewport)                 \
  X(vkCmdSetScissor)                  \
  X(vkCmdDraw)                        \
  X(vkCmdDrawIndexed)                 \
  X(vkCmdPipelineBarrier)             \
  X(vkCmdCopyBuffer)                  \
  X(vkCmdBlitImage)                   \
  X(vkCmdClearColorImage)             \
  X(vkCmdClearDepthStencilImage)      \
  X(vkCmdCopyBufferToImage)           \
  X(vkCmdCopyImageToBuffer)          \
  X(vkCmdCopyImage)                   \
  X(vkCmdClearAttachments)            \
  X(vkCmdSetStencilReference)         \
  X(vkCmdSetStencilCompareMask)       \
  X(vkCmdSetDepthBounds)              \
  X(vkCmdSetStencilWriteMask)

#define T3R_VK_DECLARE(name) extern PFN_##name name;
T3R_VK_GLOBAL(T3R_VK_DECLARE)
T3R_VK_INSTANCE(T3R_VK_DECLARE)
T3R_VK_INSTANCE_OPTIONAL(T3R_VK_DECLARE)
T3R_VK_DEVICE(T3R_VK_DECLARE)
#undef T3R_VK_DECLARE
extern PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;

namespace t3r::render::vk {

// Opens the Vulkan loader (vulkan-1.dll / libvulkan.so.1 / the platform's).
// False (with a message) when there is none.
bool Load(const char** error);
// The instance-level functions (null for a missing optional one); false
// when a required one is missing, *missing naming it.
bool LoadInstance(VkInstance instance, const char** missing);
bool LoadDevice(VkDevice device, const char** missing);
// Any other instance function (surface creation, platform extensions).
PFN_vkVoidFunction InstanceProc(VkInstance instance, const char* name);

}  // namespace t3r::render::vk
