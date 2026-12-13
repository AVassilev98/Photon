cmake_minimum_required(VERSION 3.20)
project(Photon VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Options
option(PHOTON_BUILD_EXAMPLES  "Build example applications" ON)
option(PHOTON_BUILD_TESTS     "Build tests"                ON)
option(PHOTON_ENABLE_VALIDATION_DEFAULT "Enable Vulkan validation layers in debug builds" ON)

# Dependencies
if(APPLE AND NOT DEFINED ENV{VULKAN_SDK})
    execute_process(
        COMMAND brew --prefix vulkan-loader
        OUTPUT_VARIABLE VULKAN_LOADER_PREFIX
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    execute_process(
        COMMAND brew --prefix molten-vk
        OUTPUT_VARIABLE MOLTENVK_PREFIX
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    execute_process(
        COMMAND brew --prefix vulkan-headers
        OUTPUT_VARIABLE VULKAN_HEADERS_PREFIX
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(VULKAN_LOADER_PREFIX)
        set(Vulkan_LIBRARY     "${VULKAN_LOADER_PREFIX}/lib/libvulkan.dylib"  CACHE PATH "Vulkan loader library" FORCE)
        set(Vulkan_INCLUDE_DIR "${VULKAN_HEADERS_PREFIX}/include"             CACHE PATH "Vulkan include dir"    FORCE)
        list(APPEND CMAKE_BUILD_RPATH "${VULKAN_LOADER_PREFIX}/lib")
    elseif(MOLTENVK_PREFIX)
        set(Vulkan_LIBRARY     "${MOLTENVK_PREFIX}/lib/libMoltenVK.dylib" CACHE PATH "MoltenVK library"   FORCE)
        set(Vulkan_INCLUDE_DIR "${MOLTENVK_PREFIX}/libexec/include"       CACHE PATH "MoltenVK include dir" FORCE)
        list(APPEND CMAKE_BUILD_RPATH "${MOLTENVK_PREFIX}/lib")
    endif()
endif()
find_package(Vulkan REQUIRED)

include(FetchContent)
FetchContent_Declare(
    glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG        3.4
    GIT_SHALLOW    TRUE
)
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    cglm
    GIT_REPOSITORY https://github.com/recp/cglm.git
    GIT_TAG        v0.9.6
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(glfw cglm)

set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ALL_EXPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    assimp
    GIT_REPOSITORY https://github.com/assimp/assimp.git
    GIT_TAG        v5.4.3
    GIT_SHALLOW    TRUE
)

FetchContent_Declare(
    spirv_reflect
    GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Reflect.git
    GIT_TAG        main
    GIT_SHALLOW    TRUE
)
set(SPIRV_REFLECT_EXECUTABLE     OFF CACHE BOOL "" FORCE)
set(SPIRV_REFLECT_EXAMPLES       OFF CACHE BOOL "" FORCE)
set(SPIRV_REFLECT_STATIC_LIB     ON  CACHE BOOL "" FORCE)
FetchContent_Declare(
    vma
    GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
    GIT_TAG        v3.2.1
    GIT_SHALLOW    TRUE
)
# Mesh simplification (LODs) and spatial sorting, used when baking meshes.
FetchContent_Declare(
    meshoptimizer
    GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
    GIT_TAG        v0.22
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(spirv_reflect assimp vma meshoptimizer)
# Optimised even in debug builds: the mesh bake runs it over millions of triangles.
target_compile_options(meshoptimizer PRIVATE -O2)

if(NOT SLANGC)
    set(SLANG_VERSION "2026.5.1")
    if(APPLE)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64")
            set(SLANG_PLATFORM "macos-aarch64")
        else()
            set(SLANG_PLATFORM "macos-x86_64")
        endif()
    elseif(UNIX)
        set(SLANG_PLATFORM "linux-x86_64")
    elseif(WIN32)
        set(SLANG_PLATFORM "windows-x86_64")
    endif()
    FetchContent_Declare(slang
        URL "https://github.com/shader-slang/slang/releases/download/v${SLANG_VERSION}/slang-${SLANG_VERSION}-${SLANG_PLATFORM}.tar.gz"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(slang)
    set(SLANGC "${slang_SOURCE_DIR}/bin/slangc" CACHE FILEPATH "Path to slangc" FORCE)
endif()

# foundation (standalone container/utility library, consumed as a git submodule)
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/extern/foundation/CMakeLists.txt")
    message(FATAL_ERROR
        "foundation submodule not found.\n"
        "Run: git submodule update --init --recursive")
endif()
add_subdirectory(extern/foundation)

# Core photon library
add_library(photon
    src/photon_log.c
    src/photon_status.c
    src/photon_core.c
    src/photon_instance.c
    src/photon_window.c
    src/photon_device.c
    src/photon_shader.c
    src/photon_pipeline.c
    src/photon_mesh.c
    src/photon_ktx2.c
    src/photon_mesh_file.c
    src/photon_image.c
    src/photon_ubo.c
    src/vma.cpp
)

target_include_directories(photon
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${assimp_SOURCE_DIR}/contrib/stb
)

target_link_libraries(photon
    PUBLIC
        Vulkan::Vulkan
        foundation
        glfw
        assimp::assimp
        cglm
        spirv-reflect-static
        GPUOpen::VulkanMemoryAllocator
        meshoptimizer
        $<$<CXX_COMPILER_ID:AppleClang,Clang>:c++>
        $<$<CXX_COMPILER_ID:GNU>:stdc++>
)

if(PHOTON_ENABLE_VALIDATION_DEFAULT)
    target_compile_definitions(photon PUBLIC
        $<$<CONFIG:Debug>:PHOTON_ENABLE_VALIDATION>
    )
endif()

target_compile_options(photon PRIVATE
    $<$<C_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
    $<$<C_COMPILER_ID:MSVC>:/W4>
)

# Build-time tool: bakes a scene file into Photon's mesh format (.phmesh),
# so applications can skip the assimp import at runtime.
add_executable(photon_bake_mesh tools/bake_mesh.c)
target_link_libraries(photon_bake_mesh PRIVATE photon)

if(PHOTON_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if(PHOTON_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
