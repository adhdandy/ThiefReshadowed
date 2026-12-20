# Third-party runtime backends, downloaded with FetchContent at configure time
# and copied into the dist folder next to ThiefReshadowed.exe:
#
#   dist/openal/  dsound.dll,            DSOAL (kcat/dsoal, LGPL-2.1) with the
#                 dsoal-aldrv.dll        bundled OpenAL Soft (LGPL-2.0+):
#                                        DirectSound + EAX -> OpenAL Soft
#
# Direct3D 8 is the native Vulkan backend (target t3r_d3d8, dist/vulkan/),
# not DXVK. Without DSOAL ThiefReshadowed falls back to the system DirectSound (no
# EAX).
# Turn off with -DT3R_FETCH_BACKENDS=OFF (e.g. offline builds).

option(T3R_FETCH_BACKENDS "Download DSOAL/OpenAL Soft into dist/" ON)

# DSOAL has no regular releases; its "archive" prerelease keeps numbered
# snapshots of the CI build. A snapshot is re-uploaded whenever the OpenAL Soft
# it bundles (built from OpenAL Soft's master) changes, so the same rNNN file
# changes too and its SHA-256 cannot be pinned: unchecked by default (the
# layout is checked below). Set T3R_DSOAL_SHA256 to pin a copy you have.
set(T3R_DSOAL_REVISION "699" CACHE STRING "DSOAL snapshot revision (DSOAL_rNNN.zip)")
set(T3R_DSOAL_URL
    "https://github.com/kcat/dsoal/releases/download/archive/DSOAL_r${T3R_DSOAL_REVISION}.zip"
    CACHE STRING "DSOAL snapshot archive")
set(T3R_DSOAL_SHA256 "" CACHE STRING "SHA-256 of the DSOAL archive (empty = not checked)")

if(NOT T3R_FETCH_BACKENDS)
  return()
endif()

include(FetchContent)

function(t3r_fetch name url sha256)
  set(hash_args)
  if(sha256)
    set(hash_args URL_HASH "SHA256=${sha256}")
  endif()
  FetchContent_Declare(${name} URL "${url}" ${hash_args} DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_GetProperties(${name})
  if(NOT ${name}_POPULATED)
    message(STATUS "Fetching ${url}")
    FetchContent_Populate(${name})  # archives only: nothing to add_subdirectory
  endif()
  set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

# Picks the copy of a DLL for the target's pointer size out of an extracted
# archive.
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(_t3r_arch_dir "([Ww]in64|x64|64)/[^/]*$")
  set(_t3r_dsoal_arch Win64)
else()
  set(_t3r_arch_dir "([Ww]in32|x86|x32|32)/[^/]*$")
  set(_t3r_dsoal_arch Win32)
endif()
function(t3r_find_x86 out dir file)
  file(GLOB_RECURSE hits "${dir}/*/${file}" "${dir}/${file}")
  set(best "")
  foreach(h IN LISTS hits)
    if(h MATCHES "${_t3r_arch_dir}")
      set(best "${h}")
      break()
    endif()
  endforeach()
  if(NOT best AND hits)
    list(GET hits 0 best)
  endif()
  if(NOT best)
    message(FATAL_ERROR "${file} not found in ${dir}")
  endif()
  set(${out} "${best}" PARENT_SCOPE)
endfunction()

# --- DSOAL + OpenAL Soft ------------------------------------------------------
t3r_fetch(t3r_dsoal "${T3R_DSOAL_URL}" "${T3R_DSOAL_SHA256}")
# The snapshot download is a zip holding DSOAL_rNNN.zip, which holds
# DSOAL/{Win32,Win64,Documentation} (plain) and DSOAL+HRTF/... (HRTF preset).
set(dsoal_root "${t3r_dsoal_SOURCE_DIR}")
file(GLOB dsoal_inner "${t3r_dsoal_SOURCE_DIR}/*.zip")
if(dsoal_inner)
  set(dsoal_root "${CMAKE_BINARY_DIR}/_deps/t3r_dsoal-unpacked")
  if(NOT EXISTS "${dsoal_root}/DSOAL")
    list(GET dsoal_inner 0 dsoal_zip)
    file(ARCHIVE_EXTRACT INPUT "${dsoal_zip}" DESTINATION "${dsoal_root}")
  endif()
endif()
set(dsoal_dir "${dsoal_root}/DSOAL/${_t3r_dsoal_arch}")
foreach(f dsound.dll dsoal-aldrv.dll)
  if(NOT EXISTS "${dsoal_dir}/${f}")
    message(FATAL_ERROR "${f} not found in ${dsoal_dir} (unexpected DSOAL archive layout)")
  endif()
endforeach()
file(COPY "${dsoal_dir}/dsound.dll" "${dsoal_dir}/dsoal-aldrv.dll" "${dsoal_dir}/alsoft.ini"
     DESTINATION "${T3R_DIST_DIR}/openal")
# LGPL: ship the licences and version notes with the binaries.
file(COPY "${dsoal_root}/DSOAL/Documentation/" DESTINATION "${T3R_DIST_DIR}/openal/licenses")

message(STATUS "Backends: DSOAL r${T3R_DSOAL_REVISION} (${dsoal_dir})")
