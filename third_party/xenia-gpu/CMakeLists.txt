# Xenia's Direct3D 12 GPU backend (BSD licence, see LICENSE), vendored for the recompiled game, with
# nfsc shims (shim/, nfsc/) in place of the parts of Xenia that belong to its emulator.
# Windows only (Direct3D 12). See docs/gpu-renderer-plan.md.

set(XENIA_GPU_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(XENIA_GPU_SHADER_OUT ${CMAKE_CURRENT_BINARY_DIR}/shaders)

# ---- Xenia's own shaders (.xesl / .hlsl) -> DXBC headers with FXC from the Windows SDK ----
file(GLOB XENIA_FXC_CANDIDATES "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/*/x64/fxc.exe"
                               "C:/Program Files (x86)/Windows Kits/10/bin/*/x64/fxc.exe")
set(XENIA_FXC_DEFAULT "")
if(XENIA_FXC_CANDIDATES)
  list(SORT XENIA_FXC_CANDIDATES)
  list(REVERSE XENIA_FXC_CANDIDATES)
  list(GET XENIA_FXC_CANDIDATES 0 XENIA_FXC_DEFAULT)
endif()
set(XENIA_FXC "${XENIA_FXC_DEFAULT}" CACHE FILEPATH "fxc.exe from the Windows SDK")
# Without fxc (a PC with no Windows SDK tools, e.g. the portable build), use the shaders compiled earlier from
# the same sources (prebuilt-shaders.zip: Xenia's own shaders, BSD licence). XENIA_USE_PREBUILT_SHADERS=ON
# forces that, to test it.
option(XENIA_USE_PREBUILT_SHADERS "Use prebuilt-shaders.zip instead of compiling the shaders with fxc" OFF)
set(XENIA_PREBUILT_SHADERS_ZIP ${CMAKE_CURRENT_SOURCE_DIR}/prebuilt-shaders.zip)
set(XENIA_SHADERS_PREBUILT OFF)
if(XENIA_USE_PREBUILT_SHADERS OR NOT EXISTS "${XENIA_FXC}")
  if(NOT EXISTS ${XENIA_PREBUILT_SHADERS_ZIP})
    message(FATAL_ERROR "fxc.exe (Windows SDK) not found and no prebuilt-shaders.zip; set XENIA_FXC")
  endif()
  message(STATUS "Xenia shaders: prebuilt (${XENIA_PREBUILT_SHADERS_ZIP})")
  file(ARCHIVE_EXTRACT INPUT ${XENIA_PREBUILT_SHADERS_ZIP} DESTINATION ${XENIA_GPU_SHADER_OUT})
  set(XENIA_SHADERS_PREBUILT ON)
endif()

set(XENIA_SHADER_HEADERS)
foreach(shader_dir gpu ui)
  file(GLOB shader_sources ${XENIA_GPU_DIR}/src/xenia/${shader_dir}/shaders/*.xesl
                           ${XENIA_GPU_DIR}/src/xenia/${shader_dir}/shaders/*.hlsl)
  file(GLOB shader_includes ${XENIA_GPU_DIR}/src/xenia/${shader_dir}/shaders/*.xesli
                            ${XENIA_GPU_DIR}/src/xenia/${shader_dir}/shaders/*.hlsli
                            ${XENIA_GPU_DIR}/src/xenia/ui/shaders/*.xesli)
  foreach(source ${shader_sources})
    get_filename_component(name ${source} NAME)
    # name.stage.xesl -> name_stage, built for Shader Model 5.1 like `xb buildshaders`.
    string(REGEX MATCH "^(.+)\\.(vs|hs|ds|gs|ps|cs)\\.(xesl|hlsl)$" matched ${name})
    if(NOT matched)
      continue()
    endif()
    set(stage ${CMAKE_MATCH_2})
    string(REPLACE "." "_" identifier "${CMAKE_MATCH_1}.${stage}")
    set(header ${XENIA_GPU_SHADER_OUT}/xenia/${shader_dir}/shaders/bytecode/d3d12_5_1/${identifier}.h)
    get_filename_component(source_dir ${source} DIRECTORY)
    if(XENIA_SHADERS_PREBUILT)
      if(NOT EXISTS ${header})
        message(FATAL_ERROR "prebuilt-shaders.zip has no ${identifier}.h (the shaders changed: rebuild the zip on a PC with fxc)")
      endif()
      continue()
    endif()
    add_custom_command(
      OUTPUT ${header}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${XENIA_GPU_SHADER_OUT}/xenia/${shader_dir}/shaders/bytecode/d3d12_5_1
      COMMAND "${XENIA_FXC}" /nologo /D SHADING_LANGUAGE_HLSL_XE=1 /I "${source_dir}" /Fh "${header}"
              /T ${stage}_5_1 /Vn ${identifier} /O3 /Qstrip_reflect /Qstrip_debug /Qstrip_priv /Gfp "${source}"
      DEPENDS ${source} ${shader_includes}
      COMMENT "fxc ${name}"
      VERBATIM)
    list(APPEND XENIA_SHADER_HEADERS ${header})
  endforeach()
endforeach()
add_custom_target(xenia_d3d12_shaders DEPENDS ${XENIA_SHADER_HEADERS})

# ---- The library ----
file(GLOB_RECURSE XENIA_GPU_SOURCES CONFIGURE_DEPENDS
     ${XENIA_GPU_DIR}/src/xenia/*.cc
     ${XENIA_GPU_DIR}/nfsc/*.cc)
list(APPEND XENIA_GPU_SOURCES
     ${XENIA_GPU_DIR}/third_party/fmt/src/format.cc
     ${XENIA_GPU_DIR}/third_party/fmt/src/os.cc
     ${XENIA_GPU_DIR}/third_party/dxbc/DXBCChecksum.cpp)

add_library(xenia_d3d12 STATIC ${XENIA_GPU_SOURCES})
add_dependencies(xenia_d3d12 xenia_d3d12_shaders)
target_include_directories(xenia_d3d12
  PUBLIC
    ${XENIA_GPU_DIR}/shim        # nfsc's replacements come first
    ${XENIA_GPU_DIR}/src
    ${XENIA_GPU_DIR}
    ${XENIA_GPU_SHADER_OUT}
    ${XENIA_GPU_DIR}/third_party/fmt/include
    ${XENIA_GPU_DIR}/third_party/DirectX-Headers/include
    ${XENIA_GPU_DIR}/third_party/DirectXShaderCompiler/include
  PRIVATE
    ${XENIA_GPU_DIR}/third_party/disruptorplus/include)
target_compile_definitions(xenia_d3d12
  PUBLIC
    XE_ENABLE_TRACE_WRITER_INSTRUMENTATION=0
    XE_OPTION_PROFILING=0
    XE_OPTION_PROFILING_UI=0
    FMT_NO_CONSTEVAL
  PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
# Xenia is written for MSVC; with clang-cl, quiet the warnings it was never built against.
# Xenia needs AVX (as Xenia itself does).
target_compile_options(xenia_d3d12 PRIVATE -w /EHsc /arch:AVX)
target_link_libraries(xenia_d3d12 PUBLIC d3d12 dxgi dxguid shcore dwmapi winmm shlwapi version)
