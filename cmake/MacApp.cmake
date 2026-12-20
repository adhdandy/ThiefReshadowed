# The macOS app around the ThiefReshadowed program (cmake/DesktopApp.cmake):
# <build>/dist/ThiefReshadowed.app with MoltenVK (Vulkan over Metal), an icon,
# and an ad-hoc signature, which is all a program needs on the Mac it was
# built on. Built with Apple's compiler: the Command Line Tools or Xcode.

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/toolchains/FetchToolchain.cmake")

# The Khronos Group's release (Apache-2.0), pinned; universal, macOS 12+.
set(T3R_MOLTENVK_VERSION 1.4.2)
t3r_fetch_toolchain(moltenvk-macos-${T3R_MOLTENVK_VERSION}
  SHA256 f95765a6229cb7b915990a2890ce12ebe36a730b021545d3d52ae69ce4c4024e _mvk
  URLS "https://github.com/KhronosGroup/MoltenVK/releases/download/v${T3R_MOLTENVK_VERSION}/MoltenVK-macos.tar"
  PATTERNS "MoltenVK/LICENSE" "MoltenVK/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib")

set(T3R_MACOS_MINIMUM "${CMAKE_OSX_DEPLOYMENT_TARGET}")
configure_file("${CMAKE_SOURCE_DIR}/config/Info.plist.in" "${CMAKE_BINARY_DIR}/Info.plist" @ONLY)
set_target_properties(ThiefReshadowed PROPERTIES
  MACOSX_BUNDLE ON
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_BINARY_DIR}/Info.plist"
  RUNTIME_OUTPUT_DIRECTORY "${T3R_DIST_DIR}")
set(_app "$<TARGET_BUNDLE_DIR:ThiefReshadowed>")
add_custom_command(TARGET ThiefReshadowed POST_BUILD
  COMMAND strip -u -r "$<TARGET_FILE:ThiefReshadowed>"  # the recompiled code's symbols
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${_app}/Contents/Frameworks" "${_app}/Contents/Resources"
  COMMAND lipo -thin ${CMAKE_SYSTEM_PROCESSOR} "${_mvk}/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib"
          -output "${_app}/Contents/Frameworks/libMoltenVK.dylib"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_mvk}/LICENSE" "${_app}/Contents/Resources/MoltenVK-LICENSE.txt"
  COMMAND sips -s format icns "${CMAKE_SOURCE_DIR}/launcher/icons/icon.png"
          --out "${_app}/Contents/Resources/ThiefReshadowed.icns" > /dev/null
  COMMAND codesign --force --sign - "${_app}/Contents/Frameworks/libMoltenVK.dylib"
  COMMAND codesign --force --sign - "${_app}"
  COMMENT "Packaging ThiefReshadowed.app"
  VERBATIM)
