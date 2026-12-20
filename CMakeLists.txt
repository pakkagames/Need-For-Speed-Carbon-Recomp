# NFS Carbon recomp: builds the recompiled game code and the runtime into one executable.
#
# Before configuring: apply the patches, build the tools, and run the recompile, so ppc/ has its C++
# (see README.md). Then, with clang 18 or newer:
#   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
#   ninja -C build nfsc
# On Windows, use clang-cl (-DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl) from a
# Visual Studio developer prompt. MSVC itself can't build the recompiled code.
cmake_minimum_required(VERSION 3.20)
project(nfsc_recomp C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Use the static C/C++ runtime everywhere, matching XenonRecomp's own setting (mixing them fails to
# link on Windows). It also means nfsc.exe doesn't need the Visual C++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if (NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "The recompiled code needs clang (or clang-cl on Windows).")
endif()

set(XR ${CMAKE_CURRENT_SOURCE_DIR}/tools/XenonRecomp)
set(PPC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/ppc)

if (NOT EXISTS ${PPC_DIR}/ppc_recomp_shared.h)
    message(FATAL_ERROR "ppc/ is empty. Run the recompile first (README.md, step 5).")
endif()

# XenonUtils provides the XEX loader the runtime uses to load default.xex.
# Pulling in the whole XenonRecomp tree also makes the XenonRecomp and XenonAnalyse targets available.
add_subdirectory(${XR} xenonrecomp EXCLUDE_FROM_ALL)

# The recompiled game code. Generated files can be huge, so they get their own library.
file(GLOB PPC_SOURCES CONFIGURE_DEPENDS ${PPC_DIR}/ppc_recomp.*.cpp ${PPC_DIR}/ppc_func_mapping.cpp)
add_library(nfsc_ppc STATIC ${PPC_SOURCES})
target_include_directories(nfsc_ppc PUBLIC ${PPC_DIR} ${XR}/XenonUtils ${XR}/thirdparty/simde)
target_compile_options(nfsc_ppc PRIVATE -w)
# Every recompiled function reports its first call (runtime/trace_prologue.h).
set(NFSC_TRACE_HEADER "${CMAKE_CURRENT_SOURCE_DIR}/runtime/trace_prologue.h")
if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(nfsc_ppc PRIVATE "/FI${NFSC_TRACE_HEADER}")
else()
    target_compile_options(nfsc_ppc PRIVATE "SHELL:-include \"${NFSC_TRACE_HEADER}\"")
endif()
# Optimising this much generated code is slow; -O1 is a reasonable trade-off while things are in progress.
target_compile_options(nfsc_ppc PRIVATE $<$<CONFIG:Release>:-O1>)

# Stubs for every system import the game calls, generated from the recompile output.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(STUBS ${CMAKE_CURRENT_BINARY_DIR}/import_stubs.cpp)
add_custom_command(OUTPUT ${STUBS}
    COMMAND Python3::Interpreter -I ${CMAKE_CURRENT_SOURCE_DIR}/runtime/gen_import_stubs.py ${PPC_DIR}/ppc_recomp_shared.h ${STUBS}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/runtime/gen_import_stubs.py ${PPC_DIR}/ppc_recomp_shared.h
    COMMENT "Generating import stubs")

file(GLOB KERNEL_SOURCES CONFIGURE_DEPENDS runtime/kernel/*.cpp)
file(GLOB RENDER_SOURCES CONFIGURE_DEPENDS runtime/render/*.cpp)

# Xenia's GPU definitions and shader microcode front end (BSD license, see third_party/xenia).
add_library(xenia_gpu STATIC
    third_party/xenia/xenia/gpu/ucode.cc
    third_party/xenia/xenia/gpu/shader.cc
    third_party/xenia/xenia/gpu/shader_translator.cc
    third_party/xenia/xenia/gpu/shader_translator_disasm.cc
    third_party/xenia/xenia/base/string_buffer.cc)
target_include_directories(xenia_gpu PUBLIC third_party/xenia ${XR}/thirdparty/fmt/include)
target_compile_definitions(xenia_gpu PUBLIC FMT_HEADER_ONLY NDEBUG)
add_custom_command(OUTPUT ${STUBS} APPEND DEPENDS ${KERNEL_SOURCES})
add_executable(nfsc
    runtime/main.cpp
    runtime/memory.cpp
    runtime/imports.cpp
    runtime/compat.cpp
    runtime/crash.cpp
    runtime/import_stats.cpp
    ${KERNEL_SOURCES}
    ${RENDER_SOURCES}
    ${STUBS})
target_include_directories(nfsc PRIVATE runtime)
# ExTerminateThread ends a guest thread with a C++ exception; clang-cl needs /EHsc for that.
target_compile_options(nfsc PRIVATE $<$<STREQUAL:${CMAKE_CXX_COMPILER_FRONTEND_VARIANT},MSVC>:/EHsc>)
target_link_libraries(nfsc PRIVATE nfsc_ppc XenonUtils xenia_gpu)
# FFmpeg (include, lib, bin), for real XMA audio decoding; without it audio is silence.
set(FFMPEG_DIR "" CACHE PATH "FFmpeg development folder")
if (FFMPEG_DIR)
    target_include_directories(nfsc PRIVATE ${FFMPEG_DIR}/include)
    target_link_directories(nfsc PRIVATE ${FFMPEG_DIR}/lib)
    target_link_libraries(nfsc PRIVATE avcodec avutil)
    target_compile_definitions(nfsc PRIVATE NFSC_HAVE_FFMPEG)
endif()
if (WIN32)
    target_link_libraries(nfsc PRIVATE dbghelp winmm)
    # Write function names into nfsc.pdb (no full debug info needed), so crash reports name the
    # recompiled function that crashed.
    target_link_options(nfsc PRIVATE $<$<STREQUAL:${CMAKE_CXX_COMPILER_FRONTEND_VARIANT},MSVC>:/DEBUG>)
endif()

# Xenia's Direct3D 12 GPU backend (work in progress, docs/gpu-renderer-plan.md): not part of nfsc.exe
# yet; built on its own with `ninja xenia_d3d12`.
if(WIN32)
    add_subdirectory(third_party/xenia-gpu EXCLUDE_FROM_ALL)
endif()

