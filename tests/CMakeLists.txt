# Instruction tests for the nfsc-recomp XenonRecomp patch.
#   cmake -S tests -B build/tests -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
#   ninja -C build/tests run_insn_tests
# Needs private/default.xex, the patch applied (scripts/apply_patches.sh) and one recompile run,
# because it uses the ppc/ppc_config.h that the recompile writes.
cmake_minimum_required(VERSION 3.20)
project(nfsc_insn_tests CXX C)
set(CMAKE_CXX_STANDARD 20)

set(XR ${CMAKE_CURRENT_SOURCE_DIR}/../tools/XenonRecomp)
add_subdirectory(${XR} xenonrecomp)

# The generator reuses the recompiler's own code generation, minus its main().
add_executable(gen_insn_tests
    gen_insn_tests.cpp
    ${XR}/XenonRecomp/recompiler.cpp
    ${XR}/XenonRecomp/recompiler_config.cpp)
target_include_directories(gen_insn_tests PRIVATE ${XR}/XenonRecomp)
target_precompile_headers(gen_insn_tests PRIVATE ${XR}/XenonRecomp/pch.h)
target_link_libraries(gen_insn_tests PRIVATE LibXenonAnalyse XenonUtils fmt::fmt tomlplusplus::tomlplusplus xxHash::xxhash)
target_compile_options(gen_insn_tests PRIVATE -Wno-switch -Wno-unused-variable -Wno-null-arithmetic)

set(XEX ${CMAKE_CURRENT_SOURCE_DIR}/../private/default.xex)
set(GEN ${CMAKE_CURRENT_BINARY_DIR}/insn_tests_generated.inc)
add_custom_command(OUTPUT ${GEN}
    COMMAND gen_insn_tests ${XEX} ${GEN}
    DEPENDS gen_insn_tests ${XEX}
    COMMENT "Generating instruction tests from default.xex")

add_executable(insn_tests insn_tests_main.cpp ${GEN})
target_include_directories(insn_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../ppc ${XR}/XenonUtils ${XR}/thirdparty/simde)
target_compile_options(insn_tests PRIVATE -w)

add_custom_target(run_insn_tests COMMAND insn_tests DEPENDS insn_tests)
