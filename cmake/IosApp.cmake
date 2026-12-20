# The iPhone and iPad app around the ThiefReshadowed program
# (cmake/DesktopApp.cmake): <build>/dist/ThiefReshadowed.app with MoltenVK
# (Vulkan over Metal), and from it
#   for a device     <build>/ThiefReshadowed.ipa, with the game's files
#                    (Content and System from T3R_GAME_DIR, your install) and
#                    the mods in mods/ (applied at build time, as on Android);
#   for a simulator  the same files put into the .app itself
# by tools/ios/package_ipa.py. The .ipa holds your copy of the game: it is
# for your own devices, not to be shared.
#
# It is not signed for any device (only ad hoc): iOS runs only what is signed for the device, which the
# program that installs it does with your Apple ID (Sideloadly, AltStore, ...).
# Built with Xcode, whose iOS SDK the Command Line Tools have not.

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/toolchains/FetchToolchain.cmake")

# The Khronos Group's release (Apache-2.0), pinned. Its iOS archive has no
# simulator library; the one of everything has.
set(T3R_MOLTENVK_VERSION 1.4.2)
set(_mvk_url "https://github.com/KhronosGroup/MoltenVK/releases/download/v${T3R_MOLTENVK_VERSION}")
set(_xcframework "MoltenVK/MoltenVK/dynamic/MoltenVK.xcframework")
if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
  set(T3R_IOS_PLATFORM iPhoneSimulator)
  set(_slice ios-arm64_x86_64-simulator)
  t3r_fetch_toolchain(moltenvk-ios-simulator-${T3R_MOLTENVK_VERSION}
    SHA256 562a15a29bc358446a56a4091c5f7e08f604184187c1d34f712148b61ef17276 _mvk
    URLS "${_mvk_url}/MoltenVK-all.tar"
    PATTERNS "MoltenVK/LICENSE" "${_xcframework}/${_slice}/*")
else()
  set(T3R_IOS_PLATFORM iPhoneOS)
  set(_slice ios-arm64)
  t3r_fetch_toolchain(moltenvk-ios-${T3R_MOLTENVK_VERSION}
    SHA256 b5d947b1660e6e9fed40b9cd2387e160aaab9e80b775c0cef7e14059405178c1 _mvk
    URLS "${_mvk_url}/MoltenVK-ios.tar"
    PATTERNS "MoltenVK/LICENSE" "${_xcframework}/${_slice}/*")
endif()
set(_framework "${_mvk}/MoltenVK/dynamic/MoltenVK.xcframework/${_slice}/MoltenVK.framework")

configure_file("${CMAKE_SOURCE_DIR}/config/Info-iOS.plist.in" "${CMAKE_BINARY_DIR}/Info.plist" @ONLY)
set_target_properties(ThiefReshadowed PROPERTIES
  MACOSX_BUNDLE ON
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_BINARY_DIR}/Info.plist"
  RUNTIME_OUTPUT_DIRECTORY "${T3R_DIST_DIR}")
set(_app "$<TARGET_BUNDLE_DIR:ThiefReshadowed>")
set(_icon "${CMAKE_SOURCE_DIR}/launcher/icons/icon.png")
set(_icons)
foreach(_i IN ITEMS "120;AppIcon60x60@2x" "180;AppIcon60x60@3x" "152;AppIcon76x76@2x~ipad" "167;AppIcon83.5x83.5@2x~ipad")
  list(GET _i 0 _size)
  list(GET _i 1 _name)
  list(APPEND _icons COMMAND sips -z ${_size} ${_size} "${_icon}" --out "${_app}/${_name}.png" > /dev/null)
endforeach()
add_custom_command(TARGET ThiefReshadowed POST_BUILD
  COMMAND strip -u -r "$<TARGET_FILE:ThiefReshadowed>"  # the recompiled code's symbols
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${_app}/Frameworks"
  COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_framework}" "${_app}/Frameworks/MoltenVK.framework"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_mvk}/LICENSE" "${_app}/MoltenVK-LICENSE.txt"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${T3R_DIST_DIR}/t3r.ini.default" "${_app}/t3r.ini.default"
  ${_icons}
  # Simulators load only signed code, if ad hoc.
  COMMAND codesign --force --sign - "${_app}/Frameworks/MoltenVK.framework"
  COMMAND codesign --force --sign - "$<TARGET_FILE:ThiefReshadowed>"
  COMMENT "Making ThiefReshadowed.app"
  VERBATIM)

# Always run: it looks at the files and does nothing when none has changed.
set(T3R_MODS_DIR "${CMAKE_SOURCE_DIR}/mods" CACHE PATH "Folder of mod folders to package")
if(T3R_IOS_PLATFORM STREQUAL "iPhoneSimulator")
  set(_to --into-app)
else()
  set(_to --out "${CMAKE_BINARY_DIR}/ThiefReshadowed.ipa")
endif()
add_custom_target(t3r_ipa ALL
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/ios/package_ipa.py"
          --app "${_app}" --game-dir "${T3R_GAME_DIR}" --mods-dir "${T3R_MODS_DIR}" ${_to}
  COMMENT "Packaging the game's files and the mods"
  USES_TERMINAL
  VERBATIM)
add_dependencies(t3r_ipa ThiefReshadowed)
