# clang-cl from Visual Studio ("C++ Clang tools for Windows"), in a Visual
# Studio developer environment (vcvars32, vcvars64 or vcvarsamd64_arm64): it
# builds for the environment's target with MSVC's headers, libraries and
# linker. build.py uses it for x86, x64 and arm64. On the recompiled game it is
# markedly faster than cl (it keeps the lifted registers in CPU registers better).
#
# The generated code relies on x86 integer semantics and on the x87 results the
# game was built around: signed arithmetic wraps, memory may be reinterpreted
# across types, and multiplies and adds are never fused.

set(_t3r_llvm "$ENV{VCINSTALLDIR}Tools/Llvm/x64/bin")
find_program(T3R_CLANG_CL clang-cl HINTS "${_t3r_llvm}" NO_CACHE)
if(NOT T3R_CLANG_CL)
  message(FATAL_ERROR "clang-cl not found: install Visual Studio's \"C++ Clang tools for Windows\" "
                      "component (expected in ${_t3r_llvm}).")
endif()
set(CMAKE_C_COMPILER "${T3R_CLANG_CL}")
set(CMAKE_CXX_COMPILER "${T3R_CLANG_CL}")

if("$ENV{VSCMD_ARG_TGT_ARCH}" STREQUAL "x86")
  set(_t3r_target "--target=i686-pc-windows-msvc")
elseif("$ENV{VSCMD_ARG_TGT_ARCH}" STREQUAL "x64")
  set(_t3r_target "--target=x86_64-pc-windows-msvc")
elseif("$ENV{VSCMD_ARG_TGT_ARCH}" STREQUAL "arm64")
  set(_t3r_target "--target=aarch64-pc-windows-msvc")
else()
  message(FATAL_ERROR "clang-cl.cmake: run in a vcvars32, vcvars64 or vcvarsamd64_arm64 environment "
                      "(VSCMD_ARG_TGT_ARCH is \"$ENV{VSCMD_ARG_TGT_ARCH}\").")
endif()
set(_t3r_flags "${_t3r_target} /clang:-fwrapv /clang:-fno-strict-aliasing /clang:-ffp-contract=off")
set(CMAKE_C_FLAGS_INIT "${_t3r_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_t3r_flags}")
