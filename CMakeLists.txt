cmake_minimum_required(VERSION 3.30)
project(nintendogs_recompilation LANGUAGES C CXX)

# Toolchain policy (DESIGN.txt section 2): the latest stable Clang/LLVM, C++23.
set(NDOGS_MIN_CLANG 23)
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS ${NDOGS_MIN_CLANG})
    message(FATAL_ERROR "Clang/LLVM ${NDOGS_MIN_CLANG} or newer is required; found ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # clang-cl
    add_compile_options(/utf-8 /clang:-march=x86-64-v3)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    set(NDOGS_WARNINGS /W4)
else()
    add_compile_options(-march=x86-64-v3)
    set(NDOGS_WARNINGS -Wall -Wextra)
endif()

# Shared core: everything both executables use. (The game executable, nintendogs,
# arrives with the runtime; DESIGN.txt implementation order.)
add_library(ndogs_core STATIC
    src/common/bytes.cpp
    src/common/cpu.cpp
    src/common/crc.cpp
    src/common/file.cpp
    src/common/json.cpp
    src/common/sha256.cpp
    src/cpu/arena.cpp
    src/cpu/cpu_cases.cpp
    src/cpu/cpu_command.cpp
    src/cpu/cpu_exceptions.cpp
    src/cpu/cpu_function_checks.cpp
    src/cpu/cpu_guard.cpp
    src/cpu/cpu_insn_checks.cpp
    src/cpu/cpu_smoke.cpp
    src/cpu/cpu_state.cpp
    src/cpu/dispatch.cpp
    src/cpu/runtime.cpp
    src/cpu/selftest.cpp
    src/cpu/stop.cpp
    src/cpu/unicorn_oracle.cpp
    src/install/assets.cpp
    src/install/decompress.cpp
    src/install/install.cpp
    src/install/rom.cpp
    src/recompiler/analysis.cpp
    src/recompiler/arm_decode.cpp
    src/recompiler/arm_ops.cpp
    src/recompiler/census.cpp
    src/recompiler/disasm.cpp
    src/recompiler/emit_function.cpp
    src/recompiler/emit_insn.cpp
    src/recompiler/emit_program.cpp
    src/recompiler/emit_tests.cpp
    src/recompiler/explore.cpp
    src/recompiler/gaps.cpp
    src/recompiler/images.cpp
    src/recompiler/ops_selftest.cpp
    src/recompiler/program.cpp
    src/recompiler/recompile.cpp
    src/system/arm7.cpp
    src/system/bios.cpp
    src/system/boot.cpp
    src/system/boot_plan.cpp
    src/system/card.cpp
    src/system/device_selftest.cpp
    src/system/dma.cpp
    src/system/fiber.cpp
    src/system/firmware.cpp
    src/system/geometry.cpp
    src/system/hardware_names.cpp
    src/system/hints.cpp
    src/system/host.cpp
    src/system/hostmem.cpp
    src/system/io.cpp
    src/system/ipc.cpp
    src/system/observe.cpp
    src/system/machine.cpp
    src/system/math.cpp
    src/system/memory_map.cpp
    src/system/run.cpp
    src/system/sound.cpp
    src/system/system_selftest.cpp
    src/system/threads.cpp
    src/system/wifi.cpp
    src/system/timers.cpp
    src/system/video.cpp
)
target_include_directories(ndogs_core PUBLIC src)
target_compile_options(ndogs_core PRIVATE ${NDOGS_WARNINGS})
if(NOT WIN32)
    target_link_libraries(ndogs_core PUBLIC ${CMAKE_DL_LIBS})
endif()

add_executable(nintendogs-tool src/tool.cpp)
target_link_libraries(nintendogs-tool PRIVATE ndogs_core)
target_compile_options(nintendogs-tool PRIVATE ${NDOGS_WARNINGS})
if(WIN32 AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # wmain: arguments arrive as UTF-16 and are converted to UTF-8 once.
    target_link_options(nintendogs-tool PRIVATE /ENTRY:wmainCRTStartup)
    # Identical generated functions (the SDK's empty hooks) stay separate: the address map behind guest backtraces needs one host address per guest function.
    target_link_options(nintendogs-tool PRIVATE /OPT:NOICF)
    # A link map beside the tool: `run --profile` names the host functions it samples from it.
    target_link_options(nintendogs-tool PRIVATE "/MAP:$<TARGET_FILE_DIR:nintendogs-tool>/nintendogs-tool.map")
endif()
if(WIN32)
    # The guest address spaces sit at fixed addresses (src/cpu/layout.h). High-entropy ASLR scatters heaps and
    # stacks across the 47-bit address space and now and then lands inside them; without it they stay low.
    target_link_options(nintendogs-tool PRIVATE /HIGHENTROPYVA:NO)
endif()

# The generated guest code (DESIGN.txt section 2): nintendogs-tool recompile writes the shards, the dispatch
# tables and the I/O stubs to data/local/generated/ and lists them in sources.cmake. Without that file
# nintendogs-tool still builds (without guest code), so generation can bootstrap.
set(NDOGS_GUEST_SOURCES_FILE "${CMAKE_SOURCE_DIR}/data/local/generated/sources.cmake")

# Generated code is built with plain host memory accesses and exact arithmetic: wrapping signed overflow, no
# type-based aliasing, no exceptions or RTTI. The warnings switched off are the ones generated straight-line
# code triggers by design: locals loaded for a register that a path never reads, and set but not read.
function(ndogs_generated_code_options target)
    target_include_directories(${target} PRIVATE src)
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        target_compile_options(${target} PRIVATE /EHs- /EHc- /GR- /clang:-fwrapv /clang:-fno-strict-aliasing /clang:-fno-math-errno
            /clang:-ffp-contract=off ${NDOGS_WARNINGS})
    else()
        target_compile_options(${target} PRIVATE -fno-exceptions -fno-rtti -fwrapv -fno-strict-aliasing -fno-math-errno
            -ffp-contract=off ${NDOGS_WARNINGS})
    endif()
    target_compile_options(${target} PRIVATE -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-label)
endfunction()

if(EXISTS "${NDOGS_GUEST_SOURCES_FILE}")
    include("${NDOGS_GUEST_SOURCES_FILE}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NDOGS_GUEST_SOURCES_FILE}")
    add_library(ndogs_guest STATIC ${NDOGS_GUEST_SOURCES})
    target_precompile_headers(ndogs_guest PRIVATE src/cpu/guest.h)
    ndogs_generated_code_options(ndogs_guest)
    target_link_libraries(ndogs_guest PUBLIC ndogs_core)
    target_link_libraries(nintendogs-tool PRIVATE ndogs_guest)
    target_compile_definitions(nintendogs-tool PRIVATE NDOGS_HAVE_GUEST=1)
endif()

# The CPU test functions (nintendogs-tool recompile --stage tests writes them to data/local/generated_tests/): one function per
# chosen reached instruction, built like the guest code and linked into nintendogs-tool only. Without the sources.cmake
# nintendogs-tool still builds (without them), so generation can bootstrap.
set(NDOGS_TESTS_SOURCES_FILE "${CMAKE_SOURCE_DIR}/data/local/generated_tests/sources.cmake")
if(EXISTS "${NDOGS_TESTS_SOURCES_FILE}")
    include("${NDOGS_TESTS_SOURCES_FILE}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NDOGS_TESTS_SOURCES_FILE}")
    add_library(ndogs_guest_tests STATIC ${NDOGS_TEST_SOURCES})
    target_precompile_headers(ndogs_guest_tests PRIVATE src/cpu/guest.h)
    ndogs_generated_code_options(ndogs_guest_tests)
    target_link_libraries(ndogs_guest_tests PUBLIC ndogs_core)
    target_link_libraries(nintendogs-tool PRIVATE ndogs_guest_tests)
    target_compile_definitions(nintendogs-tool PRIVATE NDOGS_HAVE_GUEST_TESTS=1)
endif()
