# KennelSetup.exe (DESIGN.txt section 9, src/setup/install.h): the one file players download. Only what this list names goes in, never a developer's build
# tree, data/ or translated code: the player (nintendogs.exe without translated code, its import library and SDL3.dll), clang-cl and lld-link from the
# Clang/LLVM the build uses with Clang's freestanding headers, the headers the translated code includes, knowledge/ (the facts translation and play run on;
# not the research notes) and the licenses. The installer compiles the game module from the player's own ROM with these (setup/module.h).
# Build it with .\Build.cmd windows-setup: build\setup\KennelSetup.exe.
if(TARGET ndogs_guest OR TARGET ndogs_guest_tests)
    message(FATAL_ERROR "KennelSetup.exe is built without a developer's translated code")
endif()
find_program(NDOGS_MAKECAB makecab REQUIRED)
get_filename_component(NDOGS_LLVM_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /clang:-print-resource-dir OUTPUT_VARIABLE NDOGS_CLANG_RESOURCE_DIR OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
file(TO_CMAKE_PATH "${NDOGS_CLANG_RESOURCE_DIR}" NDOGS_CLANG_RESOURCE_DIR)

set(ndogs_payload_inputs "")
set(ndogs_payload_ddf ".Set CabinetNameTemplate=payload.cab\n.Set DiskDirectoryTemplate=.\n.Set MaxDiskSize=0\n.Set CabinetFileCountThreshold=0\n.Set FolderFileCountThreshold=0\n.Set FolderSizeThreshold=0\n.Set MaxCabinetSize=0\n.Set Cabinet=ON\n.Set Compress=ON\n.Set CompressionType=MSZIP\n.Set InfFileName=NUL\n.Set RptFileName=NUL\n")
macro(ndogs_package file member)
    file(TO_NATIVE_PATH "${file}" ndogs_source)
    string(REPLACE "/" "\\" ndogs_member "${member}")
    string(APPEND ndogs_payload_ddf "\"${ndogs_source}\" \"${ndogs_member}\"\n")
    list(APPEND ndogs_payload_inputs "${file}")
endmacro()

# The player.
ndogs_package("${CMAKE_BINARY_DIR}/nintendogs.exe" "nintendogs.exe")
ndogs_package("${CMAKE_BINARY_DIR}/nintendogs.lib" "nintendogs.lib")
ndogs_package("${CMAKE_SOURCE_DIR}/third_party/sdl3/bin/SDL3.dll" "SDL3.dll")
# The compiler and its freestanding headers (the top level of Clang's resource folder is all the translated code can reach: stdint.h, stddef.h, immintrin.h).
foreach(tool clang-cl.exe lld-link.exe)
    if(NOT EXISTS "${NDOGS_LLVM_BIN}/${tool}")
        message(FATAL_ERROR "KennelSetup.exe bundles ${tool}, which is not beside ${CMAKE_CXX_COMPILER}")
    endif()
    ndogs_package("${NDOGS_LLVM_BIN}/${tool}" "${tool}")
endforeach()
file(GLOB ndogs_clang_headers "${NDOGS_CLANG_RESOURCE_DIR}/include/*.h")
foreach(header IN LISTS ndogs_clang_headers)
    get_filename_component(name "${header}" NAME)
    ndogs_package("${header}" "include/${name}")
endforeach()
# What the translated code includes, and the module's entry (setup/module.h).
foreach(file cpu/context.h cpu/layout.h cpu/runtime.h cpu/stop.h cpu/dispatch.h cpu/guest.h setup/module.h setup/module_entry.cpp)
    ndogs_package("${CMAKE_SOURCE_DIR}/src/${file}" "src/${file}")
endforeach()
# knowledge/, without its research notes.
file(GLOB_RECURSE ndogs_knowledge RELATIVE "${CMAKE_SOURCE_DIR}/knowledge" CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/knowledge/*")
foreach(file IN LISTS ndogs_knowledge)
    if(NOT file STREQUAL "README.md")
        ndogs_package("${CMAKE_SOURCE_DIR}/knowledge/${file}" "knowledge/${file}")
    endif()
endforeach()
# The licenses of what is in the setup and in the installed game: the project's own, and the text of every component THIRD_PARTY_NOTICES.txt says is compiled in or shipped. Their terms ask for
# the text in every copy, so a missing one stops the build.
foreach(license "LICENSE|LICENSE" "THIRD_PARTY_NOTICES.txt|THIRD_PARTY_NOTICES.txt" "third_party/sdl3/LICENSE.txt|SDL3.txt" "third_party/imgui/LICENSE.txt|imgui.txt"
        "third_party/volk/LICENSE.txt|volk.txt" "third_party/vma/LICENSE.txt|vma.txt" "third_party/vulkan/LICENSE.txt|vulkan-headers.txt" "third_party/stb/LICENSE.txt|stb.txt"
        "third_party/llvm/clang-LICENSE.txt|clang.txt" "third_party/llvm/lld-LICENSE.txt|lld.txt" "third_party/llvm/llvm-LICENSE.txt|llvm.txt")
    string(REPLACE "|" ";" license "${license}")
    list(GET license 0 file)
    list(GET license 1 member)
    if(NOT EXISTS "${CMAKE_SOURCE_DIR}/${file}")
        message(FATAL_ERROR "KennelSetup.exe must carry ${file}, which is missing")
    endif()
    ndogs_package("${CMAKE_SOURCE_DIR}/${file}" "licenses/${member}")
endforeach()

file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/payload.ddf" CONTENT "${ndogs_payload_ddf}" @ONLY NEWLINE_STYLE CRLF)
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/payload.cab"
    COMMAND "${NDOGS_MAKECAB}" /V0 /F payload.ddf
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    DEPENDS nintendogs "${CMAKE_BINARY_DIR}/payload.ddf" ${ndogs_payload_inputs}
    COMMENT "makecab payload.cab (KennelSetup.exe's files)"
    VERBATIM)
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/payload.rc" CONTENT "101 RCDATA \"${CMAKE_BINARY_DIR}/payload.cab\"\n" @ONLY)
set_source_files_properties("${CMAKE_BINARY_DIR}/payload.rc" PROPERTIES OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/payload.cab")

# The launcher: no project code but src/setup/work_folder.h, the static C and C++ runtimes, and any x64 processor (it says so when one cannot run the game).
add_executable(KennelSetup WIN32 src/setup/launcher.cpp resources/kennel_setup.rc resources/kennel_setup.manifest "${CMAKE_BINARY_DIR}/payload.rc")
target_compile_definitions(KennelSetup PRIVATE UNICODE _UNICODE)
target_compile_options(KennelSetup PRIVATE ${NDOGS_WARNINGS} /clang:-march=x86-64)
target_link_libraries(KennelSetup PRIVATE setupapi)
target_link_options(KennelSetup PRIVATE /MANIFESTUAC:NO)   # resources/kennel_setup.manifest holds its asInvoker level
set_property(SOURCE resources/kennel_setup.rc APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/resources/nintendogs.ico")
target_include_directories(KennelSetup PRIVATE resources src)
