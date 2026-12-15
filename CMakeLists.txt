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
    src/install/assets.cpp
    src/install/decompress.cpp
    src/install/install.cpp
    src/install/rom.cpp
    src/recompiler/arm_decode.cpp
    src/recompiler/census.cpp
    src/recompiler/disasm.cpp
    src/recompiler/explore.cpp
    src/recompiler/images.cpp
    src/system/hardware_names.cpp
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
endif()
