# Downloads and unpacks a pinned toolchain archive once, into
# build/toolchains/ (shared by every build folder). Used by the toolchain
# files here, which CMake runs before project(), so this is plain
# file(DOWNLOAD) rather than FetchContent. Toolchain files are also re-run
# for every try_compile; a finished unpack is found and nothing is fetched
# again.
#
#   t3r_fetch_toolchain(<dir name> <SHA1|SHA256> <hash> <out var> URLS <url>...
#                       [PATTERNS <pattern>...])
#
# The URLs are tried in order until one gives an archive with the pinned
# hash, so untrusted mirrors can come first. <dir name> is the folder it is
# kept in under build/toolchains: the archive's top-level folder, renamed
# if it has another name. With PATTERNS only those of the archive's files
# are unpacked. T3R_TOOLCHAINS_DIR (cache or
# environment variable) moves build/toolchains.

function(t3r_toolchains_dir outVar)
  if(DEFINED CACHE{T3R_TOOLCHAINS_DIR})
    set(root "${T3R_TOOLCHAINS_DIR}")
  elseif(DEFINED ENV{T3R_TOOLCHAINS_DIR})
    set(root "$ENV{T3R_TOOLCHAINS_DIR}")
  else()
    get_filename_component(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../build/toolchains" ABSOLUTE)
  endif()
  set(${outVar} "${root}" PARENT_SCOPE)
endfunction()

function(t3r_fetch_toolchain name algo hash outVar)
  cmake_parse_arguments(PARSE_ARGV 4 arg "" "" "URLS;PATTERNS")
  t3r_toolchains_dir(root)
  set(dir "${root}/${name}")
  set(${outVar} "${dir}" PARENT_SCOPE)
  if(EXISTS "${dir}/.t3r-complete")
    return()
  endif()

  list(GET arg_URLS 0 first)
  string(REGEX REPLACE "[?].*$" "" first "${first}")
  get_filename_component(file "${first}" NAME)
  set(archive "${root}/_downloads/${file}")
  if(NOT EXISTS "${archive}")
    message(STATUS "Downloading ${file} (once, into ${root}) ...")
    set(errors "")
    foreach(url IN LISTS arg_URLS)
      # A mirror that stops sending for 20 s is given up on.
      # The hash is checked here: with EXPECTED_HASH a failed download is an
      # error that fails the configure even when the next mirror works.
      file(DOWNLOAD "${url}" "${archive}.part" TLS_VERIFY ON INACTIVITY_TIMEOUT 20 STATUS st)
      list(GET st 0 code)
      if(code EQUAL 0)
        file(${algo} "${archive}.part" got)
        if(NOT got STREQUAL "${hash}")
          set(st "-1;its ${algo} is ${got}, not ${hash}")
          set(code -1)
        endif()
      endif()
      if(code EQUAL 0)
        string(REGEX REPLACE "/[^/]*$" "" from "${url}")
        message(STATUS "  from ${from}")
        break()
      endif()
      list(GET st 1 why)
      if(code EQUAL 60 OR code EQUAL 77)
        file(REMOVE "${archive}.part")
        message(FATAL_ERROR "Downloading ${url} failed: ${why}. This CMake has no CA certificates to "
                            "check servers with (MSYS2 / Strawberry Perl builds); use CMake from cmake.org "
                            "or Visual Studio, or point CMAKE_TLS_CAINFO at a CA bundle.")
      endif()
      message(STATUS "  ${url}: ${why}")
      string(APPEND errors "\n  ${url}: ${why}")
    endforeach()
    if(NOT code EQUAL 0)
      file(REMOVE "${archive}.part")
      message(FATAL_ERROR "Could not download ${file}:${errors}")
    endif()
    file(RENAME "${archive}.part" "${archive}")
  endif()

  message(STATUS "Unpacking ${file} ...")
  set(tmp "${root}/_unpack-${name}")
  file(REMOVE_RECURSE "${tmp}" "${dir}")
  set(only "")
  if(arg_PATTERNS)
    set(only PATTERNS ${arg_PATTERNS})
  endif()
  file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${tmp}" ${only})
  set(top "${tmp}/${name}")
  if(NOT EXISTS "${top}")
    # Some archives (the Android SDK's) unpack to one folder of another name.
    file(GLOB entries LIST_DIRECTORIES true "${tmp}/*")
    list(LENGTH entries n)
    if(NOT n EQUAL 1 OR NOT IS_DIRECTORY "${entries}")
      message(FATAL_ERROR "${file} did not unpack to a single folder")
    endif()
    set(top "${entries}")
  endif()
  file(RENAME "${top}" "${dir}")
  file(REMOVE_RECURSE "${tmp}")
  file(REMOVE "${archive}")  # the unpacked folder is what is kept
  file(TOUCH "${dir}/.t3r-complete")
endfunction()
