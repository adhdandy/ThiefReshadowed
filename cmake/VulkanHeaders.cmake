# Vulkan-Headers (KhronosGroup, Apache-2.0 / MIT), for the native Vulkan
# backend (src/render/vulkan). Header-only and pinned (version + SHA-256).
# Nothing links against the Vulkan loader: src/render/vulkan/vk.cpp loads it
# at run time, so the game still starts where there is no Vulkan.

set(T3R_VULKAN_HEADERS_VERSION "1.4.363.0" CACHE STRING "Vulkan-Headers SDK tag (vulkan-sdk-<version>)")
set(T3R_VULKAN_HEADERS_URL
    "https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-${T3R_VULKAN_HEADERS_VERSION}.tar.gz"
    CACHE STRING "Vulkan-Headers archive")
set(T3R_VULKAN_HEADERS_SHA256 "4a078be12bef21cfebc09d878b77a63cff9d68f899254a0b00d0e37ef73e7f7e"
    CACHE STRING "SHA-256 of the Vulkan-Headers archive (empty = not checked)")

include(FetchContent)
set(_t3r_vkh_hash)
if(T3R_VULKAN_HEADERS_SHA256)
  set(_t3r_vkh_hash URL_HASH "SHA256=${T3R_VULKAN_HEADERS_SHA256}")
endif()
FetchContent_Declare(vulkan_headers URL "${T3R_VULKAN_HEADERS_URL}" ${_t3r_vkh_hash} DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_GetProperties(vulkan_headers)
if(NOT vulkan_headers_POPULATED)
  message(STATUS "Fetching ${T3R_VULKAN_HEADERS_URL}")
  FetchContent_Populate(vulkan_headers)  # headers only: nothing to add_subdirectory
endif()

add_library(t3r_vulkan_headers INTERFACE)
target_include_directories(t3r_vulkan_headers INTERFACE "${vulkan_headers_SOURCE_DIR}/include")
target_compile_definitions(t3r_vulkan_headers INTERFACE VK_NO_PROTOTYPES)
