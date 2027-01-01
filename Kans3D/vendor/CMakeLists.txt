# ============================================================
# Vendor CMakeLists.txt — Centralized vendor build definitions
#
# All vendor targets (static libs, header-only, imported, pre-built)
# are defined here instead of inside submodule directories, so that
# git submodule state is never dirtied by build-system files.
# ============================================================

# ============================================================
# GLFW — uses its own CMakeLists.txt (part of the GLFW submodule)
# ============================================================
# Hide implementation archives too. GLFW, ImGui and yaml-cpp provide export
# annotations for their public APIs when built as part of the engine.
if(LINUX)
    set(CMAKE_C_VISIBILITY_PRESET hidden)
    set(CMAKE_CXX_VISIBILITY_PRESET hidden)
    set(CMAKE_VISIBILITY_INLINES_HIDDEN YES)
endif()

set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE) # no install rules, no "uninstall" target
if(UNIX AND NOT APPLE)
    # Preserve the previous checkout's default X11-only Linux build.
    set(GLFW_BUILD_X11     ON CACHE BOOL "" FORCE)
    set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory(GLFW)
target_compile_definitions(glfw PRIVATE _GLFW_BUILD_DLL INTERFACE GLFW_INCLUDE_NONE)
set_target_properties(glfw PROPERTIES
    FOLDER "Dependencies"
    MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
)
# GLFW's own maintainer target (regenerates its gamepad mappings); keep it with the dependencies.
set_target_properties(update_mappings PROPERTIES FOLDER "Dependencies")
# ============================================================
# ImGui 1.92 — core, demo and C++ string helpers (C++17)
# ============================================================
add_library(ImGui STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imconfig.h
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui.h
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui_draw.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui_internal.h
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui_tables.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui_widgets.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imstb_rectpack.h
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imstb_textedit.h
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imstb_truetype.h
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui_demo.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/misc/cpp/imgui_stdlib.cpp
)
target_include_directories(ImGui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/imgui)
kans_set_output_dirs(ImGui)
set_target_properties(ImGui PROPERTIES
    FOLDER "Dependencies"
    CXX_STANDARD 17
)
if(UNIX)
    set_target_properties(ImGui PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

# The Vulkan backend stays in VulkanPresentation.cpp: the engine's custom WSI
# callbacks use its private viewport render buffers in the same translation unit.
add_library(ImGuiBackends STATIC imgui/backends/imgui_impl_glfw.cpp)
foreach(target ImGui ImGuiBackends)
    target_compile_definitions(${target} PRIVATE KANS_BUILD_ENGINE IMGUI_USER_CONFIG="Kans3D/ImGui/ImGuiConfig.h")
    target_include_directories(${target} PRIVATE "${KANS3D_DIR}/src")
endforeach()
target_link_libraries(ImGuiBackends PUBLIC ImGui glfw)
target_include_directories(ImGuiBackends PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/imgui/backends)
kans_set_output_dirs(ImGuiBackends)
set_target_properties(ImGuiBackends PROPERTIES
    FOLDER "Dependencies"
    CXX_STANDARD 17
    MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
)

# ============================================================
# yaml-cpp — StaticLib (C++17)
# ============================================================
file(GLOB_RECURSE YAML_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/yaml-cpp/src/*.h
    ${CMAKE_CURRENT_SOURCE_DIR}/yaml-cpp/src/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/yaml-cpp/include/*.h
)
# Upstream 0.8.0 still omits <cstdint> in emitterutils.cpp (modern GCC rejects it).
# Supply that file's missing include explicitly, without forced compiler includes
# or changes to the pinned checkout.
list(REMOVE_ITEM YAML_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/yaml-cpp/src/emitterutils.cpp")
set(KANS_YAML_EMITTER_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/yaml-emitterutils.cpp")
file(WRITE "${KANS_YAML_EMITTER_SOURCE}"
    "#include <cstdint>\n#include \"${CMAKE_CURRENT_SOURCE_DIR}/yaml-cpp/src/emitterutils.cpp\"\n")
add_library(yaml-cpp STATIC ${YAML_SOURCES} "${KANS_YAML_EMITTER_SOURCE}")
target_include_directories(yaml-cpp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/yaml-cpp/include)
target_compile_definitions(yaml-cpp PRIVATE yaml_cpp_EXPORTS)
kans_set_output_dirs(yaml-cpp)
set_target_properties(yaml-cpp PROPERTIES
    FOLDER "Dependencies"
    CXX_STANDARD 17
    MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
)
if(UNIX)
    set_target_properties(yaml-cpp PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

# ============================================================
# glm — Header-only INTERFACE library
# ============================================================
add_library(glm INTERFACE)
target_include_directories(glm INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/glm)


# ============================================================
# Vulkan Memory Allocator — Header-only INTERFACE library
# ============================================================
add_library(VulkanMemoryAllocator INTERFACE)
target_include_directories(VulkanMemoryAllocator SYSTEM INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/VulkanMemoryAllocator/include)

# ============================================================
# EnTT — Header-only INTERFACE library
# ============================================================
add_library(EnTT INTERFACE)
target_compile_definitions(EnTT INTERFACE ENTT_USE_ATOMIC)


# ============================================================
# stb_image — StaticLib (compiled separately, no PCH dependency)
# ============================================================
add_library(stb_image STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/stb_image/stb_image.h
    ${CMAKE_CURRENT_SOURCE_DIR}/stb_image/stb_image.cpp
)
target_include_directories(stb_image PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/stb_image)
kans_set_output_dirs(stb_image)
set_target_properties(stb_image PROPERTIES
    FOLDER "Dependencies"
    CXX_STANDARD 17
)

# ============================================================
# miniaudio — one C implementation including the Vorbis backend
# ============================================================
add_library(miniaudio STATIC ${CMAKE_CURRENT_SOURCE_DIR}/miniaudio/miniaudio_impl.c)
target_include_directories(miniaudio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/miniaudio)
kans_set_output_dirs(miniaudio)
set_target_properties(miniaudio PROPERTIES FOLDER "Dependencies")
if(UNIX)
    set_target_properties(miniaudio PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(miniaudio PUBLIC ${CMAKE_DL_LIBS} pthread m)
endif()

# ============================================================
# assimp — pinned source build
# ============================================================
function(kans_add_assimp)
    set(BUILD_SHARED_LIBS OFF)
    set(ASSIMP_BUILD_FRAMEWORK OFF)
    set(ASSIMP_BUILD_ZLIB ON)
    set(ZLIB_FOUND FALSE)
    set(UNZIP_FOUND FALSE)
    set(ASSIMP_HUNTER_ENABLED OFF)
    set(ASSIMP_BUILD_DRACO OFF)
    set(ASSIMP_BUILD_DRACO_STATIC OFF)
    set(ASSIMP_BUILD_USE_CCACHE OFF)
    set(ASSIMP_BUILD_ASSIMP_TOOLS OFF)
    set(ASSIMP_BUILD_TESTS OFF)
    set(ASSIMP_BUILD_SAMPLES OFF)
    set(ASSIMP_BUILD_DOCS OFF)
    set(ASSIMP_WARNINGS_AS_ERRORS OFF)
    set(ASSIMP_INSTALL OFF)
    set(ASSIMP_INSTALL_PDB OFF)
    set(ASSIMP_DOUBLE_PRECISION OFF)

    # The asset registry uses OBJ, FBX, glTF/GLB, Collada and 3DS. The browser also lists PMX and Blend.
    set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF)
    foreach(importer IN ITEMS OBJ FBX GLTF COLLADA 3DS MMD BLEND)
        set(ASSIMP_BUILD_${importer}_IMPORTER ON)
    endforeach()

    # The import tests generate binary and ASCII FBX fixtures with aiExportScene.
    set(ASSIMP_NO_EXPORT ON)
    if(KANS_BUILD_TESTS AND EXISTS "${PROJECT_SOURCE_DIR}/test/CMakeLists.txt")
        set(ASSIMP_NO_EXPORT OFF)
        set(ASSIMP_BUILD_ALL_EXPORTERS_BY_DEFAULT OFF)
        set(ASSIMP_BUILD_FBX_EXPORTER ON)
    endif()

    set(USE_STATIC_CRT OFF)
    add_subdirectory(assimp EXCLUDE_FROM_ALL)
    set_target_properties(assimp zlibstatic PROPERTIES
        FOLDER "Dependencies"
        # Keep bundled zlib and minizip symbols private when FFmpeg also loads system zlib.
        C_VISIBILITY_PRESET hidden
        POSITION_INDEPENDENT_CODE ON
        MSVC_RUNTIME_LIBRARY "${CMAKE_MSVC_RUNTIME_LIBRARY}"
    )

    if(MSVC)
        # Upstream defines _DEBUG even with /MD, which would select the debug STL ABI.
        target_compile_options(assimp PRIVATE $<$<CONFIG:Debug>:/U_DEBUG>)
        # Visual Studio inherits the root's capped /MP<N>. Ninja schedules each file itself.
        foreach(target IN ITEMS assimp zlibstatic)
            get_target_property(compile_options ${target} COMPILE_OPTIONS)
            list(REMOVE_ITEM compile_options /MP)
            set_property(TARGET ${target} PROPERTY COMPILE_OPTIONS "${compile_options}")
        endforeach()
    endif()
endfunction()
kans_add_assimp()

# ============================================================
# Vulkan SDK — INTERFACE library bundling shaderc, spirv-cross, vulkan
# ============================================================
if(VULKAN_SDK_DIR)
    add_library(kans_shader_compiler INTERFACE)
    set(kans_with_shader_compiler "$<NOT:$<BOOL:$<TARGET_PROPERTY:KANS_COOKED_PLAYER>>>")
    if(WIN32)
        # Windows: use monolithic Vulkan SDK directory
        add_library(vulkan_sdk INTERFACE)
        target_link_libraries(kans_shader_compiler INTERFACE
            ${VULKAN_SDK_DIR}/Lib/shaderc_combined.lib
            ${VULKAN_SDK_DIR}/Lib/spirv-cross-glsl.lib)
        target_link_libraries(vulkan_sdk INTERFACE
            "$<${kans_with_shader_compiler}:kans_shader_compiler>"
            ${VULKAN_SDK_DIR}/Lib/spirv-cross-core.lib
            "$<$<NOT:${kans_with_shader_compiler}>:${VULKAN_SDK_DIR}/Lib/SPIRV-Tools-opt$<$<CONFIG:Debug>:d>.lib>"
            ${VULKAN_SDK_DIR}/Lib/SPIRV-Tools$<$<CONFIG:Debug>:d>.lib
            ${VULKAN_SDK_DIR}/Lib/vulkan-1.lib
        )
        target_include_directories(vulkan_sdk INTERFACE ${VULKAN_SDK_DIR}/Include
                                                        ${CMAKE_CURRENT_SOURCE_DIR}/shaderc/libshaderc_util/include)
    else()
        # Linux: use system-installed packages (headers/libs are in separate locations)
        find_package(Vulkan REQUIRED)

        # shaderc (use combined static lib which includes shaderc_util symbols)
        find_library(SHADERC_LIBRARY shaderc_combined REQUIRED)
        find_path(SHADERC_INCLUDE_DIR shaderc/shaderc.h REQUIRED)

        # glslang (required by shaderc_combined)
        find_library(GLSLANG_LIBRARY glslang REQUIRED)

        # spirv-cross (install: sudo apt install libspirv-cross-dev or equivalent)
        find_library(SPIRV_CROSS_CORE_LIB spirv-cross-core)
        find_library(SPIRV_CROSS_GLSL_LIB spirv-cross-glsl REQUIRED)
        find_path(SPIRV_CROSS_INCLUDE_DIR spirv_cross/spirv_cross.hpp)
        if(NOT SPIRV_CROSS_CORE_LIB OR NOT SPIRV_CROSS_INCLUDE_DIR)
            message(WARNING "spirv-cross not found. Shader reflection will not build. "
                            "Install it: sudo apt install libspirv-cross-dev")
        endif()

        # SPIRV-Tools (multiple libs: shaderc_combined needs opt + link)
        find_library(SPIRV_TOOLS_LIB SPIRV-Tools)
        find_library(SPIRV_TOOLS_OPT_LIB SPIRV-Tools-opt)
        find_library(SPIRV_TOOLS_LINK_LIB SPIRV-Tools-link)
        find_library(SPIRV_LIB SPIRV)
        find_path(SPIRV_TOOLS_INCLUDE_DIR spirv-tools/libspirv.h)

        add_library(vulkan_sdk INTERFACE)
        target_link_libraries(kans_shader_compiler INTERFACE
            ${SHADERC_LIBRARY}
            ${GLSLANG_LIBRARY}
            ${SPIRV_CROSS_GLSL_LIB})
        target_link_libraries(vulkan_sdk INTERFACE
            Vulkan::Vulkan
            "$<${kans_with_shader_compiler}:kans_shader_compiler>"
            ${SPIRV_CROSS_CORE_LIB}
            ${SPIRV_TOOLS_OPT_LIB}
            ${SPIRV_TOOLS_LINK_LIB}
            ${SPIRV_TOOLS_LIB}
            ${SPIRV_LIB}
        )
        target_include_directories(vulkan_sdk INTERFACE
            ${SHADERC_INCLUDE_DIR}
            ${SPIRV_CROSS_INCLUDE_DIR}
            ${SPIRV_TOOLS_INCLUDE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/shaderc/libshaderc_util/include
        )
    endif()
endif()

# ============================================================
# spdlog — header-only INTERFACE library 
# ============================================================
add_library(spdlog INTERFACE)
# This checkout stores headers directly in spdlog/, rather than include/spdlog/.
# Stage the normal include layout in the build tree without exposing all vendors.
file(GLOB_RECURSE KANS_SPDLOG_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/spdlog/*.h")
set(KANS_SPDLOG_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/spdlog/include")
foreach(header IN LISTS KANS_SPDLOG_HEADERS)
    file(RELATIVE_PATH relative_header "${CMAKE_CURRENT_SOURCE_DIR}" "${header}")
    if(relative_header MATCHES "spdlog/details/registry(-inl)?[.]h$")
        continue()
    endif()
    configure_file("${header}" "${KANS_SPDLOG_INCLUDE_DIR}/${relative_header}" COPYONLY)
endforeach()
target_include_directories(spdlog INTERFACE "${KANS_SPDLOG_INCLUDE_DIR}")
include("${KANS3D_DIR}/cmake/SharedHeaders.cmake")

# CPU text dependencies. No platform font APIs or optional external backends.
add_library(harfbuzz STATIC harfbuzz/src/harfbuzz.cc)
target_include_directories(harfbuzz PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/harfbuzz/src)
target_compile_definitions(harfbuzz PRIVATE HB_NO_CORETEXT HB_NO_DIRECTWRITE HB_NO_GDI)
if(WIN32)
    target_compile_definitions(harfbuzz PRIVATE HB_DLL_EXPORT)
    target_compile_definitions(stb_image PRIVATE "STBIDEF=extern __declspec(dllexport)")
elseif(LINUX)
    target_compile_definitions(harfbuzz PRIVATE "HB_EXTERN=extern __attribute__((visibility(\"default\")))")
    target_compile_definitions(stb_image PRIVATE "STBIDEF=extern __attribute__((visibility(\"default\")))")
endif()
file(GLOB MSDFGEN_CORE CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/msdfgen/core/*.cpp)
add_library(msdfgen-core STATIC ${MSDFGEN_CORE})
target_include_directories(msdfgen-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/msdfgen)
target_compile_definitions(msdfgen-core PUBLIC MSDFGEN_PUBLIC= MSDFGEN_USE_CPP11)
foreach(text_dependency harfbuzz msdfgen-core)
    kans_set_output_dirs(${text_dependency})
    set_target_properties(${text_dependency} PROPERTIES FOLDER "Dependencies" CXX_STANDARD 17
        POSITION_INDEPENDENT_CODE ON MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    if(MSVC)
        target_compile_options(${text_dependency} PRIVATE /utf-8 /bigobj)
    endif()
endforeach()

# PhysX 5.9 CPU SDK. Reuse the pinned SDK's module source lists, without its
# top-level configure (which writes PxConfig.h into the checkout and replaces
# the parent's configurations/CRT flags). No packman or GPU/PVD runtime.
function(kans_add_physx)
    set(PHYSX_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/PhysX/physx")
    set(PROJECT_CMAKE_FILES_DIR source/compiler/cmake)
    set(PX_GENERATE_STATIC_LIBRARIES ON)
    set(PX_GENERATE_GPU_PROJECTS OFF)
    set(PX_GENERATE_GPU_PROJECTS_ONLY OFF)
    set(PX_ENABLE_INSTALL OFF)
    set(PUBLIC_RELEASE 1)
    if(WIN32)
        set(TARGET_BUILD_PLATFORM windows)
    else()
        set(TARGET_BUILD_PLATFORM linux)
    endif()
    set(base_defs PX_PHYSX_STATIC_LIB PX_PUBLIC_RELEASE=1 DISABLE_CUDA_PHYSX
        PX_SUPPORT_PVD=0 PX_SUPPORT_OMNI_PVD=0 PX_NVTX=0)
    set(PHYSX_LINUX_COMPILE_DEFS ${base_defs})
    set(PHYSX_WINDOWS_COMPILE_DEFS ${base_defs} NOMINMAX _CRT_SECURE_NO_WARNINGS)
    foreach(platform LINUX WINDOWS)
        set(PHYSX_${platform}_DEBUG_COMPILE_DEFS PX_DEBUG=1 PX_CHECKED=1)
        set(PHYSX_${platform}_RELEASE_COMPILE_DEFS NDEBUG)
    endforeach()
    # The disabled PVD dependency appears in upstream link lists only.
    add_library(PhysXPvdSDK INTERFACE)
    set(modules PhysXFoundation LowLevel LowLevelAABB LowLevelDynamics PhysXTask
        SceneQuery SimulationController PhysXCommon PhysXCooking PhysX
        PhysXExtensions PhysXCharacterKinematic PhysXVehicle)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/physx/include")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/physx/include/PxConfig.h"
        "#pragma once\n#define PX_PHYSX_STATIC_LIB\n")
    foreach(module IN LISTS modules)
        include("${PHYSX_ROOT_DIR}/${PROJECT_CMAKE_FILES_DIR}/${module}.cmake")
        get_target_property(module_sources ${module} SOURCES)
        # GPU module loaders are guarded stubs in a CPU SDK; omit them entirely.
        list(FILTER module_sources EXCLUDE REGEX "/(gpu|gpucommon|cudamanager)/.*\\.(cpp|cu)$")
        set_property(TARGET ${module} PROPERTY SOURCES "${module_sources}")
        set_target_properties(${module} PROPERTIES CXX_STANDARD 17
            POSITION_INDEPENDENT_CODE ON FOLDER "Dependencies/PhysX"
            MSVC_RUNTIME_LIBRARY "${CMAKE_MSVC_RUNTIME_LIBRARY}")
        # MSVC builds use the release CRT (/MD) in every configuration, so _DEBUG is never
        # defined there; PxPreprocessor.h requires exactly one of NDEBUG and _DEBUG on Windows.
        target_compile_definitions(${module} PRIVATE ${base_defs}
            "$<$<OR:$<NOT:$<CONFIG:Debug>>,$<CXX_COMPILER_ID:MSVC>>:NDEBUG>")
        target_include_directories(${module} SYSTEM PUBLIC
            "${CMAKE_CURRENT_BINARY_DIR}/physx/include" "${PHYSX_ROOT_DIR}/include")
        # Prevent upstream PUBLIC include paths from exposing vendor warnings.
        set_property(TARGET ${module} PROPERTY INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
            "${CMAKE_CURRENT_BINARY_DIR}/physx/include;${PHYSX_ROOT_DIR}/include")
        if(MSVC)
            target_compile_options(${module} PRIVATE /w /bigobj /utf-8)
        else()
            # Line-level SDK debugging keeps static consumers small enough to link
            # on memory-limited builders. Engine debug information is unchanged.
            target_compile_options(${module} PRIVATE -w -fno-strict-aliasing
                "$<$<CONFIG:Debug>:-g1>")
        endif()
        kans_set_output_dirs(${module})
    endforeach()
    if(UNIX)
        target_link_libraries(PhysXFoundation PRIVATE pthread ${CMAKE_DL_LIBS})
    endif()
endfunction()
# Box2D 3.2. Only the C library belongs in the engine build.
file(GLOB BOX2D_SOURCES CONFIGURE_DEPENDS box2d/src/*.c)
add_library(box2d STATIC ${BOX2D_SOURCES})
set_target_properties(box2d PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED YES
    POSITION_INDEPENDENT_CODE ON FOLDER "Dependencies")
target_include_directories(box2d SYSTEM PUBLIC box2d/include)
# Upstream dispatches this single translation unit at run time.
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC" AND CMAKE_C_COMPILER_ARCHITECTURE_ID MATCHES "^(x64|X86)$")
    set_source_files_properties(box2d/src/contact_solver_w8.c PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
endif()
if(UNIX)
    target_link_libraries(box2d PRIVATE m)
endif()
kans_set_output_dirs(box2d)

kans_add_physx()

# Match SDK header ABI and Windows static import decoration only in private SDK users.
# MSVC Debug uses /MD, so PhysX needs NDEBUG here without disabling engine asserts.
function(kans_use_physx_sdk)
    set_source_files_properties(${ARGN} PROPERTIES
        SKIP_PRECOMPILE_HEADERS ON
        COMPILE_DEFINITIONS "PX_PHYSX_STATIC_LIB;DISABLE_CUDA_PHYSX;PX_SUPPORT_PVD=0;PX_SUPPORT_OMNI_PVD=0;$<$<CONFIG:Debug>:PX_DEBUG=1>;$<$<CONFIG:Debug>:PX_CHECKED=1>;$<$<AND:$<CONFIG:Debug>,$<CXX_COMPILER_ID:MSVC>>:NDEBUG>")
endfunction()
