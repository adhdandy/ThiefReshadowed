# Stands in for CMake's FindPkgConfig while SDL3 is configured for Linux
# (cmake/DesktopApp.cmake): SDL asks pkg-config for PulseAudio only, which
# comes from the pinned headers here. The host's pkg-config, if there is one,
# knows the build machine's libraries and not the target's.
set(PKG_CONFIG_FOUND TRUE)
set(PkgConfig_FOUND TRUE)
macro(pkg_check_modules _prefix)
  set(${_prefix}_FOUND FALSE)
  if("${_prefix}" STREQUAL "PC_PULSEAUDIO")
    set(${_prefix}_FOUND TRUE)
    set(${_prefix}_LIBRARY_DIRS "${T3R_LINUX_LIBS}")
    if(NOT TARGET PkgConfig::${_prefix})
      add_library(PkgConfig::${_prefix} INTERFACE IMPORTED GLOBAL)
      target_include_directories(PkgConfig::${_prefix} INTERFACE "${T3R_LINUX_INCLUDE}")
    endif()
  endif()
endmacro()
macro(pkg_search_module _prefix)
  set(${_prefix}_FOUND FALSE)
endmacro()
macro(pkg_get_variable _out)
  set(${_out} "")
endmacro()
