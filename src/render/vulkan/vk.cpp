// Run-time loading of the Vulkan API (see vk.h).
#include "render/vulkan/vk.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define T3R_VK_DEFINE(name) PFN_##name name = nullptr;
T3R_VK_GLOBAL(T3R_VK_DEFINE)
T3R_VK_INSTANCE(T3R_VK_DEFINE)
T3R_VK_INSTANCE_OPTIONAL(T3R_VK_DEFINE)
T3R_VK_DEVICE(T3R_VK_DEFINE)
#undef T3R_VK_DEFINE
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;

namespace t3r::render::vk {

bool Load(const char** error) {
  if (vkGetInstanceProcAddr) return true;
#if defined(_WIN32)
  HMODULE lib = LoadLibraryW(L"vulkan-1.dll");
  if (lib) vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                 reinterpret_cast<void*>(GetProcAddress(lib, "vkGetInstanceProcAddr")));
#else
#if defined(__APPLE__)
  // MoltenVK (Vulkan over Metal), in the app; one set up by the Vulkan SDK
  // otherwise.
  const char* names[] = {"@executable_path/../Frameworks/libMoltenVK.dylib",         // macOS
                         "@executable_path/Frameworks/MoltenVK.framework/MoltenVK",  // iOS
                         "libMoltenVK.dylib", "libvulkan.1.dylib"};
#else
  const char* names[] = {"libvulkan.so.1", "libvulkan.so"};
#endif
  for (const char* n : names) {
    if (void* lib = dlopen(n, RTLD_NOW | RTLD_LOCAL)) {
      vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
      if (vkGetInstanceProcAddr) break;
    }
  }
#endif
  if (!vkGetInstanceProcAddr) {
    *error = "no Vulkan loader";
    return false;
  }
#define T3R_VK_LOAD(name)                                                                         \
  name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(nullptr, #name));                     \
  if (!name) {                                                                                    \
    *error = "Vulkan loader without " #name;                                                     \
    return false;                                                                                 \
  }
  T3R_VK_GLOBAL(T3R_VK_LOAD)
#undef T3R_VK_LOAD
  return true;
}

bool LoadInstance(VkInstance instance, const char** missing) {
#define T3R_VK_LOAD(name)                                                            \
  name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name));       \
  if (!name) {                                                                       \
    *missing = #name;                                                                \
    return false;                                                                    \
  }
  T3R_VK_INSTANCE(T3R_VK_LOAD)
#undef T3R_VK_LOAD
#define T3R_VK_LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name));
  T3R_VK_INSTANCE_OPTIONAL(T3R_VK_LOAD)
#undef T3R_VK_LOAD
  return true;
}

bool LoadDevice(VkDevice device, const char** missing) {
#define T3R_VK_LOAD(name)                                                       \
  name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));      \
  if (!name) {                                                                  \
    *missing = #name;                                                           \
    return false;                                                               \
  }
  T3R_VK_DEVICE(T3R_VK_LOAD)
#undef T3R_VK_LOAD
  return true;
}

PFN_vkVoidFunction InstanceProc(VkInstance instance, const char* name) {
  return vkGetInstanceProcAddr(instance, name);
}

}  // namespace t3r::render::vk
