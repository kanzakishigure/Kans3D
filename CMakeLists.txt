cmake_minimum_required(VERSION 4.2)
project(Kans3D LANGUAGES C CXX)

# Keep large Debug links serial while compilation can use the requested parallelism.
set_property(GLOBAL APPEND PROPERTY JOB_POOLS kans_link_pool=1)
set(CMAKE_JOB_POOL_LINK kans_link_pool)

# MSBuild runs projects in parallel but compiles one source file at a time inside a project
# unless cl gets /MP; Kans3D alone has ~700 sources. Set before the vendor and engine targets
# so PhysX, assimp and the rest compile in parallel too. Ninja already schedules per file.
#
# The cap is solution-wide: MSBuild's MultiToolTask with EnforceProcessCountAcrossBuilds shares
# one pool of cl.exe processes across all projects building in parallel, so the machine keeps
# free cores. /MP:N is the per-project fallback when MultiToolTask is not in effect.
set(KANS_MSVC_COMPILE_JOBS 0 CACHE STRING
    "Visual Studio: max parallel C/C++ compiles for the whole build (0 = half of the logical cores)")
if(MSVC AND CMAKE_GENERATOR MATCHES "Visual Studio")
    set(KANS_COMPILE_JOBS ${KANS_MSVC_COMPILE_JOBS})
    if(NOT KANS_COMPILE_JOBS GREATER 0)
        cmake_host_system_information(RESULT KANS_LOGICAL_CORES QUERY NUMBER_OF_LOGICAL_CORES)
        math(EXPR KANS_COMPILE_JOBS "${KANS_LOGICAL_CORES} / 2")
        if(KANS_COMPILE_JOBS LESS 1)
            set(KANS_COMPILE_JOBS 1)
        endif()
    endif()
    message(STATUS "Kans3D: Visual Studio compiles use at most ${KANS_COMPILE_JOBS} parallel jobs")
    set(CMAKE_VS_GLOBALS
        "UseMultiToolTask=true"
        "EnforceProcessCountAcrossBuilds=true"
        "MultiProcMaxCount=${KANS_COMPILE_JOBS}"
        "CL_MPCount=${KANS_COMPILE_JOBS}")
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/MP${KANS_COMPILE_JOBS}>)
endif()

if(POLICY CMP0112)
    cmake_policy(SET CMP0112 NEW)
endif()

# Group targets in IDE solutions (Visual Studio); CMake's own ALL_BUILD/ZERO_CHECK/RUN_TESTS
# go into one predefined folder.
set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set_property(GLOBAL PROPERTY PREDEFINED_TARGETS_FOLDER "CMakePredefinedTargets")

option(KANS_REQUIRE_RELEASE_COMPONENTS "Require all installed engine features during release packaging" OFF)
option(KANS_ENABLE_SCRIPTING "Build C# scripting when the .NET SDK is available" ON)
if(KANS_ENABLE_SCRIPTING)
    find_program(DOTNET dotnet)
    if(DOTNET)
        execute_process(COMMAND "${DOTNET}" --list-sdks OUTPUT_VARIABLE KANS_SDK_LIST RESULT_VARIABLE KANS_SDK_RESULT)
        if(NOT KANS_SDK_RESULT EQUAL 0 OR NOT KANS_SDK_LIST MATCHES "(^|\n)[1-9][0-9]+[.]")
            if(NOT KANS_REQUIRE_RELEASE_COMPONENTS)
                message(WARNING ".NET SDK 10 or newer is missing. Continuing without C# scripting.")
            endif()
            set(DOTNET "")
        endif()
    endif()
else()
    set(DOTNET "")
endif()
option(KANS_SCRIPTS_AOT "Publish a NativeAOT shared script library" OFF)
set(KANS_SCRIPT_PROJECT "" CACHE FILEPATH "User script csproj for NativeAOT packaging")
if(DOTNET)
    # .NET tools localise their output; English keeps it ASCII so no console or IDE code page garbles it.
    set(KANS_DOTNET_ENV DOTNET_CLI_UI_LANGUAGE=en VSLANG=1033)
    get_filename_component(KANS_DOTNET_REAL "${DOTNET}" REALPATH)
    get_filename_component(KANS_DOTNET_ROOT "${KANS_DOTNET_REAL}" DIRECTORY)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env ${KANS_DOTNET_ENV} "${DOTNET}" --info OUTPUT_VARIABLE KANS_DOTNET_INFO)
    string(REGEX MATCH "RID:[ \t]+([^ \r\n]+)" _ "${KANS_DOTNET_INFO}")
    set(KANS_HOST_RID "${CMAKE_MATCH_1}")
    file(GLOB KANS_HOST_PACKS "${KANS_DOTNET_ROOT}/packs/Microsoft.NETCore.App.Host.${KANS_HOST_RID}/*/runtimes/${KANS_HOST_RID}/native")
    list(SORT KANS_HOST_PACKS COMPARE NATURAL ORDER DESCENDING)
    foreach(KANS_HOST_PACK IN LISTS KANS_HOST_PACKS)
        if(EXISTS "${KANS_HOST_PACK}/nethost.h")
            set(KANS_NETHOST_DIR "${KANS_HOST_PACK}")
            break()
        endif()
    endforeach()
    if(NOT KANS_NETHOST_DIR)
        message(FATAL_ERROR "The ${KANS_HOST_RID} nethost SDK pack is missing. Install the .NET 10 SDK with Setup.")
    endif()
    if(WIN32)
        # The SDK's static libnethost.lib uses /MT; use the DLL import library with /MD.
        add_library(kans_nethost SHARED IMPORTED)
        set_target_properties(kans_nethost PROPERTIES
            IMPORTED_IMPLIB "${KANS_NETHOST_DIR}/nethost.lib"
            IMPORTED_LOCATION "${KANS_NETHOST_DIR}/nethost.dll")
    else()
        add_library(kans_nethost STATIC IMPORTED)
        set_target_properties(kans_nethost PROPERTIES
            IMPORTED_LOCATION "${KANS_NETHOST_DIR}/libnethost.a"
            INTERFACE_LINK_LIBRARIES "${CMAKE_DL_LIBS}")
    endif()
    set_target_properties(kans_nethost PROPERTIES
        IMPORTED_NO_SYSTEM TRUE
        INTERFACE_INCLUDE_DIRECTORIES "${KANS_NETHOST_DIR}")
    message(STATUS "Kans scripting: ${DOTNET}, host pack ${KANS_NETHOST_DIR}")
elseif(KANS_REQUIRE_RELEASE_COMPONENTS)
    message(FATAL_ERROR "Release requires C# scripting. Install the .NET 10 SDK with Setup.")
else()
    message(STATUS "C# scripting is disabled")
endif()


# ============================================================
# Enable CMP0091 so CMAKE_MSVC_RUNTIME_LIBRARY takes effect
# ============================================================
if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

# ============================================================
# MSVC runtime library: /MD for all configs (Vulkan SDK 1.4+ shaderc libs
# no longer ship Debug CRT variants; use Release CRT globally to match)
# ============================================================

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")

# ============================================================
# MSVC: program databases in every configuration, so crash reports and dumps from Release and Dist builds
# name their functions. /OPT:REF and /OPT:ICF keep the optimized link that /DEBUG would otherwise turn off.
# ============================================================
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "ProgramDatabase")
if(MSVC)
    add_link_options("$<$<CONFIG:Release,Dist>:/DEBUG;/OPT:REF;/OPT:ICF>")
endif()
# ============================================================
# Custom configuration types: Debug, Release, Dist
# ============================================================
set(CMAKE_CONFIGURATION_TYPES "Debug;Release;Dist" CACHE STRING "" FORCE)

# ============================================================
# Global C++ standard
# ============================================================
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Allow member names identical to type names (MSVC-compatible pattern)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wno-changes-meaning)
endif()

# ============================================================
# Detect architecture & system (for output=dir naming)
# ============================================================
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(ARCH "x64")
else()
    set(ARCH "x86")
endif()

if(WIN32)
    set(SYSTEM_NAME "Windows")
elseif(UNIX AND NOT APPLE)
    set(SYSTEM_NAME "Linux")
else()
    set(SYSTEM_NAME "macOS")
endif()

# ============================================================
# Output & intermediate directories
# ============================================================
foreach(CONFIG ${CMAKE_CONFIGURATION_TYPES})
    set(OUTDIR_BASE_${CONFIG} "${CMAKE_BINARY_DIR}/bin/${CONFIG}-${SYSTEM_NAME}-${ARCH}" CACHE INTERNAL "")
    set(INTDIR_BASE_${CONFIG} "${CMAKE_BINARY_DIR}/bin-int/${CONFIG}-${SYSTEM_NAME}-${ARCH}" CACHE INTERNAL "")
endforeach()

# ============================================================
# Helper function: set per-target output dirs (calls from any subdir)
# ============================================================
function(kans_set_output_dirs TARGET_NAME)
    foreach(CONFIG ${CMAKE_CONFIGURATION_TYPES})
        set_target_properties(${TARGET_NAME} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY_${CONFIG}   "${OUTDIR_BASE_${CONFIG}}/${TARGET_NAME}"
            ARCHIVE_OUTPUT_DIRECTORY_${CONFIG}   "${OUTDIR_BASE_${CONFIG}}/${TARGET_NAME}"
            LIBRARY_OUTPUT_DIRECTORY_${CONFIG}   "${OUTDIR_BASE_${CONFIG}}/${TARGET_NAME}"
        )
    endforeach()
endfunction()

# ============================================================
# Vulkan SDK
#   Windows: single SDK directory from VULKAN_SDK environment variable
#   Linux:   system-installed packages (vulkan, shaderc, spirv-cross, SPIRV-Tools)
# ============================================================
if(WIN32)
    message(STATUS "Kans3D supports Vulkan SDK 1.3.290 or newer, including 1.4.370")
    if(NOT DEFINED ENV{VULKAN_SDK})
        message(WARNING "VULKAN_SDK environment variable is not set. Vulkan features may not build.")
        set(VULKAN_SDK_DIR "" CACHE INTERNAL "")
    else()
        set(VULKAN_SDK_DIR "$ENV{VULKAN_SDK}" CACHE INTERNAL "")
    endif()
else()
    # Linux: use system packages, no monolithic SDK directory
    set(VULKAN_SDK_DIR "SYSTEM" CACHE INTERNAL "")
endif()

# ============================================================
# Path shortcuts (workspace-root-relative, visible to all subdirs)
# ============================================================
set(KANS3D_DIR     "${CMAKE_CURRENT_SOURCE_DIR}/Kans3D"      CACHE INTERNAL "")
set(KANSEDITOR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/KansEditor"  CACHE INTERNAL "")
set(VENDOR_DIR     "${KANS3D_DIR}/vendor"                   CACHE INTERNAL "")
include("${KANS3D_DIR}/cmake/SteamAudio.cmake")


# ============================================================
# Config-specific compile definitions (all targets inherit)
# ============================================================
add_compile_definitions(
    $<$<CONFIG:Debug>:KS_DEBUG>
    $<$<CONFIG:Release>:KS_RELEASE>
    $<$<CONFIG:Dist>:KS_DIST>
)

# ============================================================
# "Dist" configuration: same flags as Release (multi-config generators
# pick these up for the Dist config type)
# ============================================================
set(CMAKE_CXX_FLAGS_DIST        "${CMAKE_CXX_FLAGS_RELEASE}"        CACHE STRING "" FORCE)
set(CMAKE_C_FLAGS_DIST          "${CMAKE_C_FLAGS_RELEASE}"          CACHE STRING "" FORCE)
set(CMAKE_EXE_LINKER_FLAGS_DIST "${CMAKE_EXE_LINKER_FLAGS_RELEASE}" CACHE STRING "" FORCE)
set(CMAKE_SHARED_LINKER_FLAGS_DIST "${CMAKE_SHARED_LINKER_FLAGS_RELEASE}" CACHE STRING "" FORCE)

# ============================================================
# Dependencies - vendor static libraries (centralized in vendor/CMakeLists.txt)
# ============================================================
option(KANS_RELEASE_IPO "Use link-time optimization for Release DLLs" OFF)
option(KANS_BUILD_TESTS "Build the Kans3D-tests submodule when it is present" ON)
option(KANS_BUILD_CLI "Build KansCLI, the headless command-line tool and MCP server" ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_subdirectory(${VENDOR_DIR})
set(MESHOPT_BUILD_SHARED_LIBS OFF)
set(MESHOPT_INSTALL OFF)
add_subdirectory(${VENDOR_DIR}/meshoptimizer EXCLUDE_FROM_ALL)
set_target_properties(meshoptimizer PROPERTIES POSITION_INDEPENDENT_CODE ON FOLDER "Dependencies")
if(LINUX)
    set_target_properties(meshoptimizer PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
endif()

# ============================================================
# Core - Kans3D engine shared library
# ============================================================
include("${KANS3D_DIR}/cmake/VideoFFmpeg.cmake")
option(KANS_BUILD_HUB "Build KansHub, its CLI and signing tool" ON)
add_subdirectory(KansHub)
add_subdirectory(${KANS3D_DIR})

# ============================================================
# Core - KansScriptCore C# shared library
# ============================================================
if(DOTNET)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/KansScriptCore)
endif()
# ============================================================
# Editor - KansEditor console application
# ============================================================
# Refresh even when the DLL changes without a change to its import library.
function(kans_stage_libraries consumer folder)
    if(WIN32)
        set(files "")
        foreach(library IN LISTS ARGN)
            list(APPEND files "$<TARGET_FILE:${library}>")
        endforeach()
        add_custom_target(${consumer}Libraries
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${consumer}>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${files} "$<TARGET_FILE_DIR:${consumer}>"
            DEPENDS ${ARGN} VERBATIM)
        set_target_properties(${consumer}Libraries PROPERTIES FOLDER "${folder}")
        add_dependencies(${consumer} ${consumer}Libraries)
    endif()
endfunction()


add_subdirectory(KansPlayer)
add_subdirectory(${KANSEDITOR_DIR})
if(KANS_BUILD_HUB)
    add_dependencies(KansEditor KansHubApp)
endif()
if(WIN32)
    add_dependencies(KansEditor KansPlayer)
endif()
if(KANS_BUILD_CLI)
    add_subdirectory(KansCLI)
endif()

# Tests live in the Kans3D-tests submodule; the engine builds without it
# (submodule not pulled, KANS_BUILD_TESTS=OFF, or GoogleTest not installed).
if(KANS_BUILD_TESTS)
    # enable_testing() only: include(CTest) would add unused dashboard targets
    # (Continuous, Experimental, Nightly, NightlyMemoryCheck) and a BUILD_TESTING option.
    enable_testing()
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test/CMakeLists.txt")
        message(STATUS "Kans3D: test/ submodule not checked out, skipping tests")
    else()
        # A system GoogleTest (Linux packages) wins; otherwise the copy that Setup pulls into
        # test/vendor/googletest (a submodule of the tests repository; Windows has no package).
        find_package(GTest QUIET)
        set(KANS_VENDORED_GTEST "${CMAKE_CURRENT_SOURCE_DIR}/test/vendor/googletest")
        if(NOT GTest_FOUND AND EXISTS "${KANS_VENDORED_GTEST}/CMakeLists.txt")
            set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
            set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
            set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
            add_subdirectory("${KANS_VENDORED_GTEST}" "${CMAKE_CURRENT_BINARY_DIR}/vendor/googletest" EXCLUDE_FROM_ALL)
            foreach(gtest_target gtest gtest_main)
                set_target_properties(${gtest_target} PROPERTIES FOLDER "Dependencies")
            endforeach()
            set(GTest_FOUND TRUE)
            message(STATUS "Kans3D: using GoogleTest from test/vendor/googletest")
        endif()
        if(GTest_FOUND)
            add_subdirectory(test)
            get_property(KANS_TEST_TARGETS DIRECTORY test PROPERTY BUILDSYSTEM_TARGETS)
            foreach(test_target IN LISTS KANS_TEST_TARGETS)
                set_target_properties(${test_target} PROPERTIES FOLDER "Tests")
            endforeach()
        else()
            message(WARNING "Kans3D: GoogleTest not found, skipping tests")
        endif()
    endif()
endif()

# Stage the full managed output even when only a consumer target is requested.
# A separate copy target avoids relying on a native relink when C# alone changed.
if(DOTNET)
    # The test executables share one output directory, so the copies run one after another
    # instead of writing the same files in parallel.
    set(KANS_PREVIOUS_SCRIPTS "")
    foreach(consumer KansPlayer KansEditor KansCLI SceneRender Kans3DTests RenderFeatureTests GpuTests
            RHIConformanceTests WindowPresentationTests AnimationPerformanceTests ScriptingTests)
        if(TARGET ${consumer})
            add_custom_target(${consumer}Scripts
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${consumer}>/Resources/Scripts"
                COMMAND ${CMAKE_COMMAND} -E copy_directory "${KANS_MANAGED_OUTPUT}" "$<TARGET_FILE_DIR:${consumer}>/Resources/Scripts"
                DEPENDS KansScriptCore VERBATIM)
            add_dependencies(${consumer} ${consumer}Scripts)
            # Script staging sits next to its consumer in the IDE.
            get_target_property(KANS_CONSUMER_FOLDER ${consumer} FOLDER)
            if(KANS_CONSUMER_FOLDER)
                set_target_properties(${consumer}Scripts PROPERTIES FOLDER "${KANS_CONSUMER_FOLDER}")
            endif()
            if(KANS_PREVIOUS_SCRIPTS)
                add_dependencies(${consumer}Scripts ${KANS_PREVIOUS_SCRIPTS})
            endif()
            set(KANS_PREVIOUS_SCRIPTS ${consumer}Scripts)
            if(WIN32)
                add_custom_command(TARGET ${consumer}Scripts POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${KANS_NETHOST_DIR}/nethost.dll" "$<TARGET_FILE_DIR:${consumer}>"
                    VERBATIM)
            endif()
        endif()
    endforeach()
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|ARM64|arm64)$")
        set(KANS_AOT_ARCH arm64)
    else()
        set(KANS_AOT_ARCH x64)
    endif()
    if(WIN32)
        set(KANS_AOT_RID "win-${KANS_AOT_ARCH}")
    else()
        set(KANS_AOT_RID "linux-${KANS_AOT_ARCH}")
    endif()
    if(KANS_SCRIPTS_AOT)
        if(NOT EXISTS "${KANS_SCRIPT_PROJECT}")
            message(FATAL_ERROR "KANS_SCRIPTS_AOT needs KANS_SCRIPT_PROJECT=<user.csproj>")
        endif()
        add_custom_target(KansScriptsAot
            COMMAND "${CMAKE_COMMAND}" -E env ${KANS_DOTNET_ENV} "${DOTNET}" publish "${PROJECT_SOURCE_DIR}/KansScriptCore/Aot/KansScriptAot.csproj"
                -c Release -r "${KANS_AOT_RID}"
                "-p:KansScriptProject=${KANS_SCRIPT_PROJECT}" -m:1 -nr:false
                -p:UseSharedCompilation=false --output "${CMAKE_BINARY_DIR}/scripts-aot"
            DEPENDS KansScriptCore VERBATIM)
        set_target_properties(KansScriptsAot PROPERTIES FOLDER "Core")
    endif()
endif()

include("${PROJECT_SOURCE_DIR}/script/Plugins.cmake")

# Let another Hub identify this source build without running its editor.
set(kans_engine_header "${KANS3D_DIR}/src/Kans3D/Core/Engine.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${kans_engine_header}")
file(STRINGS "${kans_engine_header}" kans_engine_line REGEX "constexpr .*EngineVersion *=")
if(NOT kans_engine_line MATCHES [[EngineVersion *= *"([^"]+)"]])
    message(FATAL_ERROR "Cannot read EngineVersion from ${kans_engine_header}")
endif()
set(kans_source_version "${CMAKE_MATCH_1}")
include(script/PluginSDK.cmake)

# Keep build-host paths out of redistributable binaries.
foreach(consumer KansPlayer KansEditor KansCLI Kans3DTests KansHubTests)
    if(TARGET ${consumer})
        file(GENERATE OUTPUT "$<TARGET_FILE_DIR:${consumer}>/KansSource.paths"
             CONTENT "${VENDOR_DIR}\n${KANS_FFMPEG_ROOT}\n${CMAKE_GENERATOR_INSTANCE}\n${KANS_DOTNET_ROOT}\nEngineVersion=${kans_source_version}\n")
    endif()
endforeach()
