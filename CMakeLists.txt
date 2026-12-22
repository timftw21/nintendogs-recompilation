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

# KennelSetup.exe (DESIGN.txt section 9; the windows-setup preset turns this on): nintendogs.exe without translated code, exporting the runtime the game module
# imports (NDOGS_API, src/cpu/context.h), with the installer inside, packed with the compiler into one setup file (src/setup/package.cmake). Off for developers.
option(NDOGS_PACKAGE "Build KennelSetup.exe: the player without translated code, and its setup" OFF)
if(NDOGS_PACKAGE)
    # Players have no Visual C++ runtime: it is linked in, and the Universal C runtime that Windows 10 and 11 include is used as a DLL (the nintendogs target).
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
endif()

if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # clang-cl
    add_compile_options(/utf-8 /clang:-march=x86-64-v3)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    set(NDOGS_WARNINGS /W4)
    set(NDOGS_THIRD_PARTY_WARNINGS /w)
else()
    add_compile_options(-march=x86-64-v3)
    set(NDOGS_WARNINGS -Wall -Wextra)
    set(NDOGS_THIRD_PARTY_WARNINGS -w)
endif()

# Dear ImGui's core (third_party/imgui): the settings overlay's pages (src/ui/overlay.cpp) are in the shared core so that `selftest` draws every page headless. It has no SDL and
# no Vulkan; the platform and renderer backends are the game executable's alone (the imgui target below).
add_library(imgui_core STATIC
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp)
target_include_directories(imgui_core SYSTEM PUBLIC third_party/imgui)
target_compile_options(imgui_core PRIVATE ${NDOGS_THIRD_PARTY_WARNINGS})

# Shared core: everything both executables use. (The game executable, nintendogs,
# arrives with the runtime; DESIGN.txt implementation order.)
add_library(ndogs_core STATIC
    src/common/bytes.cpp
    src/common/cpu.cpp
    src/common/crc.cpp
    src/common/file.cpp
    src/common/json.cpp
    src/common/json_read.cpp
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
    src/recompiler/spins.cpp
    src/system/arm7.cpp
    src/system/audio_command.cpp
    src/system/audio_wav.cpp
    src/graphics/png.cpp
    src/graphics/ppu_gpu.cpp
    src/graphics/present_ring.cpp
    src/graphics/presenter.cpp
    src/graphics/scale_tests.cpp
    src/graphics/vk_device.cpp
    src/graphics/vk_vma.cpp
    src/video/compare.cpp
    src/video/frontend.cpp
    src/video/geometry.cpp
    src/video/rasterizer_reference.cpp
    src/video/snapshot.cpp
    src/video/ppu_reference.cpp
    src/video/problems.cpp
    src/video/raster_tests.cpp
    src/video/video_tests.cpp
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
    src/system/compare_command.cpp
    src/system/frame_command.cpp
    src/system/input_script.cpp
    src/system/live_input.cpp
    src/system/pacer.cpp
    src/system/save_file.cpp
    src/setup/install_steps.cpp
    src/setup/setup_selftest.cpp
    src/ui/layout.cpp
    src/ui/mic_capture.cpp
    src/ui/pen_track.cpp
    src/ui/pointer.cpp
    src/ui/settings.cpp
    src/ui/ui_selftest.cpp
    src/ui/overlay.cpp
    src/ui/style.cpp
    src/system/io.cpp
    src/system/ipc.cpp
    src/system/observe.cpp
    src/system/machine.cpp
    src/system/mic.cpp
    src/system/math.cpp
    src/system/memory_map.cpp
    src/system/run.cpp
    src/system/sound.cpp
    src/system/sound_command.cpp
    src/system/sound_log.cpp
    src/audio/spu.cpp
    src/audio/spu_selftest.cpp
    src/system/system_selftest.cpp
    src/system/threads.cpp
    src/system/video_commands.cpp
    src/system/video_system.cpp
    src/system/wifi.cpp
    src/system/timers.cpp
    src/system/touch_command.cpp
    src/system/video.cpp
)
target_include_directories(ndogs_core PUBLIC src)
# Vulkan (DESIGN.txt section 4). volk loads the Vulkan loader at run time (VK_NO_PROTOTYPES everywhere, so nothing links vulkan-1); VMA is header only (its implementation is
# src/graphics/vk_vma.cpp); stb_image and stb_image_write (src/graphics/png.cpp) write and read the screenshots. The runtime's compute shaders (src/graphics/shaders/*.comp) are
# GLSL compiled to SPIR-V at build time by the Vulkan SDK's glslc and embedded as C arrays.
add_library(volk STATIC third_party/volk/volk.c)
target_include_directories(volk SYSTEM PUBLIC third_party/volk third_party/vulkan/include)
target_compile_definitions(volk PUBLIC VK_NO_PROTOTYPES)
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(volk PRIVATE /W0)
endif()
if(DEFINED ENV{VULKAN_SDK})
    find_program(NDOGS_GLSLC glslc HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin" NO_DEFAULT_PATH)
endif()
if(NOT NDOGS_GLSLC)
    message(FATAL_ERROR "glslc was not found. Install the Vulkan SDK (1.4 or newer) and set VULKAN_SDK (its Bin folder holds glslc): the 2D composer's shaders are compiled with it at build time.")
endif()
set(NDOGS_SHADER_DIR "${CMAKE_BINARY_DIR}/generated/shaders")
file(GLOB NDOGS_COMPUTE_SHADERS CONFIGURE_DEPENDS src/graphics/shaders/*.comp src/graphics/shaders/*.vert src/graphics/shaders/*.frag)
file(GLOB NDOGS_SHADER_INCLUDES CONFIGURE_DEPENDS src/graphics/shaders/*.glsl)
set(NDOGS_SHADER_HEADERS "")
foreach(shader ${NDOGS_COMPUTE_SHADERS})
    get_filename_component(shader_name "${shader}" NAME)
    set(shader_out "${NDOGS_SHADER_DIR}/${shader_name}.spv.inc")
    add_custom_command(OUTPUT "${shader_out}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NDOGS_SHADER_DIR}"
        COMMAND "${NDOGS_GLSLC}" --target-env=vulkan1.3 -O -I "${CMAKE_SOURCE_DIR}/src/graphics/shaders" -mfmt=c -o "${shader_out}" "${shader}"
        DEPENDS "${shader}" ${NDOGS_SHADER_INCLUDES}
        COMMENT "glslc ${shader_name}"
        VERBATIM)
    list(APPEND NDOGS_SHADER_HEADERS "${shader_out}")
endforeach()
add_custom_target(ndogs_shaders DEPENDS ${NDOGS_SHADER_HEADERS})
add_dependencies(ndogs_core ndogs_shaders)
target_include_directories(ndogs_core PRIVATE "${NDOGS_SHADER_DIR}")
target_include_directories(ndogs_core SYSTEM PRIVATE third_party/stb)
target_include_directories(ndogs_core SYSTEM PUBLIC third_party/vma)   # vk_device.h (the buffers' type) includes it
target_link_libraries(ndogs_core PUBLIC volk imgui_core)
target_compile_options(ndogs_core PRIVATE ${NDOGS_WARNINGS})
# The library code of other people's headers (VMA's implementation, stb) is built without the project's warnings.
set_source_files_properties(src/graphics/vk_vma.cpp src/graphics/png.cpp PROPERTIES COMPILE_OPTIONS "${NDOGS_THIRD_PARTY_WARNINGS}")
# Vulkan structures are written `VkXxx x{VK_STRUCTURE_TYPE_XXX};`: the rest is zero on purpose.
set_source_files_properties(src/graphics/ppu_gpu.cpp src/graphics/vk_device.cpp src/graphics/present_ring.cpp src/graphics/presenter.cpp PROPERTIES COMPILE_OPTIONS "-Wno-missing-field-initializers")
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

if(EXISTS "${NDOGS_GUEST_SOURCES_FILE}" AND NOT NDOGS_PACKAGE)   # the setup's player never holds a developer's translated code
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
if(EXISTS "${NDOGS_TESTS_SOURCES_FILE}" AND NOT NDOGS_PACKAGE)
    include("${NDOGS_TESTS_SOURCES_FILE}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NDOGS_TESTS_SOURCES_FILE}")
    add_library(ndogs_guest_tests STATIC ${NDOGS_TEST_SOURCES})
    target_precompile_headers(ndogs_guest_tests PRIVATE src/cpu/guest.h)
    ndogs_generated_code_options(ndogs_guest_tests)
    target_link_libraries(ndogs_guest_tests PUBLIC ndogs_core)
    target_link_libraries(nintendogs-tool PRIVATE ndogs_guest_tests)
    target_compile_definitions(nintendogs-tool PRIVATE NDOGS_HAVE_GUEST_TESTS=1)
endif()

# nintendogs: the game with its window, input and settings (DESIGN.txt sections 8, 9 and 10). SDL3 (third_party/sdl3: headers, import library, DLL) and Dear ImGui (third_party/imgui: core, SDL3
# and Vulkan backends, the Vulkan one through volk) are linked here and nowhere else, so that nintendogs-tool stays headless and free of SDL. Windows only for now: Linux takes SDL3 from the system later.
if(WIN32)
    add_library(imgui STATIC
        third_party/imgui/backends/imgui_impl_sdl3.cpp
        third_party/imgui/backends/imgui_impl_vulkan.cpp)
    target_include_directories(imgui SYSTEM PUBLIC third_party/imgui third_party/imgui/backends third_party/sdl3/include)
    target_link_libraries(imgui PUBLIC volk imgui_core)
    target_compile_definitions(imgui PUBLIC IMGUI_IMPL_VULKAN_USE_VOLK)
    target_compile_options(imgui PRIVATE ${NDOGS_THIRD_PARTY_WARNINGS})

    add_executable(nintendogs src/play.cpp src/ui/play_app.cpp src/ui/input_devices.cpp src/ui/audio_output.cpp src/ui/mic_sdl.cpp src/graphics/overlay_layer.cpp)
    target_link_libraries(nintendogs PRIVATE ndogs_core imgui "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sdl3/lib/SDL3.lib")
    target_include_directories(nintendogs SYSTEM PRIVATE third_party/sdl3/include)
    target_compile_options(nintendogs PRIVATE ${NDOGS_WARNINGS})
    if(TARGET ndogs_guest)
        target_link_libraries(nintendogs PRIVATE ndogs_guest)
        target_compile_definitions(nintendogs PRIVATE NDOGS_HAVE_GUEST=1)
    endif()
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        target_link_options(nintendogs PRIVATE /ENTRY:wmainCRTStartup /OPT:NOICF "/MAP:$<TARGET_FILE_DIR:nintendogs>/nintendogs.map")
    endif()
    # The guest address spaces sit at fixed addresses (src/cpu/layout.h), as in nintendogs-tool.
    target_link_options(nintendogs PRIVATE /HIGHENTROPYVA:NO)
    # The project icon (resources/nintendogs.svg is its source): the executable's first icon, which SDL also gives the window and the taskbar. The manifest: no console window
    # unless a terminal started it (resources/nintendogs.manifest).
    enable_language(RC)
    target_sources(nintendogs PRIVATE resources/nintendogs.rc resources/nintendogs.manifest)
    set_property(SOURCE resources/nintendogs.rc APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/nintendogs.ico")  # the resource compiler's scan misses it
    # SDL3.dll beside the executable.
    add_custom_command(TARGET nintendogs POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sdl3/bin/SDL3.dll" "$<TARGET_FILE_DIR:nintendogs>")
    if(NDOGS_PACKAGE)
        # The player: it exports the runtime (NDOGS_PLAYER makes NDOGS_API dllexport; ENABLE_EXPORTS writes nintendogs.lib, which the game module links against),
        # links the whole core so that every exported helper is there whatever the game itself calls, loads the module (src/setup/module_load.cpp) and installs
        # the game (nintendogs.exe --install, src/setup/install.cpp). nintendogs-tool is a developer's and stays out.
        target_compile_definitions(ndogs_core PUBLIC NDOGS_PLAYER=1)
        set_target_properties(nintendogs PROPERTIES ENABLE_EXPORTS ON)
        target_link_libraries(nintendogs PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,ndogs_core>")
        target_sources(nintendogs PRIVATE src/setup/module_load.cpp src/setup/install.cpp src/setup/installer_window.cpp)
        target_link_libraries(nintendogs PRIVATE shell32 ucrt)
        target_link_options(nintendogs PRIVATE /NODEFAULTLIB:libucrt.lib)
        set_target_properties(nintendogs-tool PROPERTIES EXCLUDE_FROM_ALL ON)
        include(src/setup/package.cmake)
    endif()
endif()
