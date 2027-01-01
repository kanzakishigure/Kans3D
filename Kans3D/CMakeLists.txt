# ============================================================
# Kans3D — Shared library (C++17, PCH: kspch.h)
# ============================================================
set(KANS3D_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src)

# ---- Sources ----
file(GLOB_RECURSE KANS3D_HEADERS CONFIGURE_DEPENDS ${KANS3D_SRC}/*.h)
file(GLOB_RECURSE KANS3D_SOURCES CONFIGURE_DEPENDS ${KANS3D_SRC}/*.cpp)

# Keep default arguments on definitions separate from the declarations used by other translation units.
set_source_files_properties(
    "${KANS3D_SRC}/Kans3D/Scene/Serialization/SceneSerializerLighting.cpp"
    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)

# Native caption handling is isolated from the cross-platform GLFW implementation.
if(NOT WIN32)
    list(FILTER KANS3D_SOURCES EXCLUDE REGEX "/Win32WindowFrame\\.cpp$")
endif()

list(REMOVE_ITEM KANS3D_SOURCES ${KANS_PROJECT_SOURCES})
option(KANS_PLAYER_PROJECT "Enable shader compilation for project-folder development" ON)
if(NOT KANS_PLAYER_PROJECT)
    # Build the index generator and editor with the original authoring code.
    # Only units that read a generated index or compile shaders have two forms.
    set(families "${KANS3D_SRC}/Kans3D/Renderer/Shading/ShaderFamilies.inc")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${families}")
    file(STRINGS "${families}" entries REGEX "^KANS_SHADER_FAMILY")
    set(player_units Asset/Importer/ImporterRegistry.cpp Asset/Runtime/StandardShader.cpp
        Asset/Runtime/EngineShaderEnvironment.cpp Project/GamePackage.cpp RHI/Vulkan/VulkanDevice.cpp
        Renderer/Shading/Library/ShaderVariant.cpp Renderer/Shading/Deformation/Skinning.cpp
        Renderer/Shading/Library/InternalShader.cpp Renderer/Shading/RenderTextureShader.cpp
        Renderer/Shading/Material/DepthNormals.cpp Renderer/Particles/ParticleSprite.cpp
        VFX/VfxCompiler.cpp Renderer/Shading/Library/ShaderLibrary.cpp)
    foreach(entry IN LISTS entries)
        string(REGEX MATCH "[A-Za-z0-9_/]+[.]cpp" unit "${entry}")
        list(APPEND player_units "${unit}")
    endforeach()
    list(REMOVE_DUPLICATES player_units)
    list(TRANSFORM player_units PREPEND "${KANS3D_SRC}/Kans3D/")
    # Some files named *Importer.cpp also contain the runtime product loaders.
    # Exclude only source-side units and editor previews, not the loaders.
    set(authoring_units
        Asset/Importer/Material/ShaderImporter.cpp Asset/Importer/Texture/TextureImporter.cpp
        Asset/Importer/Model/ModelImporter.cpp Asset/Importer/Model/ImportedModelData.cpp
        Asset/Importer/Model/FbxSkinWeights.cpp Asset/Importer/Sprite/SpriteAtlas.cpp
        Asset/Runtime/RuntimeShaderCache.cpp VFX/Import/VfxImporter.cpp
        Project/Project.cpp Project/ModelMaterialOperations.cpp Project/SourceTransaction.cpp
        Project/ExportPlan.cpp Project/ScriptPublish.cpp Project/RuntimeFiles.cpp
        Renderer/Shading/Library/ShaderCook.cpp Renderer/Resource/SelectionTools.cpp
        Renderer/Preview/MaterialPreviewRenderer.cpp Renderer/Preview/UIPreviewRenderer.cpp)
    list(TRANSFORM authoring_units PREPEND "${KANS3D_SRC}/Kans3D/")
    list(APPEND authoring_units ${player_units})
    list(REMOVE_ITEM KANS3D_SOURCES ${authoring_units})
endif()
add_library(Kans3DObjects OBJECT
    ${KANS3D_HEADERS}
    ${KANS3D_SOURCES}
)

# Static modules and internal tests need the same headers and build options.
# Only the DLL and internal tests link the implementation and vendor archives.
add_library(KansRuntimeHeaders INTERFACE)
set_target_properties(KansRuntimeHeaders PROPERTIES FOLDER "Core")
target_compile_definitions(KansRuntimeHeaders INTERFACE KANS_RUNTIME IMGUI_USER_CONFIG="Kans3D/ImGui/ImGuiConfig.h")
target_link_libraries(Kans3DObjects PUBLIC KansRuntimeHeaders)
target_compile_definitions(Kans3DObjects PRIVATE KANS_BUILD_ENGINE)
set_property(SOURCE src/Kans3D/Plugin/PluginBinary.cpp APPEND PROPERTY COMPILE_DEFINITIONS KANS_PLUGIN_CONFIG="$<CONFIG>")
add_library(Kans3D SHARED)
set_target_properties(Kans3D PROPERTIES DEBUG_POSTFIX "")
target_link_libraries(Kans3D PRIVATE Kans3DObjects KansHubProjects
    INTERFACE "$<COMPILE_ONLY:KansRuntimeHeaders>")
set_property(TARGET Kans3D PROPERTY LINK_LIBRARY_OVERRIDE_ImGui WHOLE_ARCHIVE)
target_compile_definitions(Kans3D INTERFACE KANS_USE_ENGINE GLFW_DLL TRACY_IMPORTS)
set_target_properties(Kans3D Kans3DObjects PROPERTIES FOLDER "Core"
    INTERPROCEDURAL_OPTIMIZATION_RELEASE ${KANS_RELEASE_IPO} INTERPROCEDURAL_OPTIMIZATION_DIST YES
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)


# DLL destructors run after executable destructors. Release profiled locks and
# join workers in the host before stopping Tracy or entering DLL teardown.
# The player owns its lifetime explicitly because profiling is opt-in.
target_sources(KansRuntimeHeaders INTERFACE
    "$<$<AND:$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>,$<NOT:$<BOOL:$<TARGET_PROPERTY:KANS_MANUAL_PROFILER>>>>:${CMAKE_CURRENT_SOURCE_DIR}/profiling/AutoStart.cpp>")

option(KANS_TRACY "Enable on-demand Tracy profiling in Debug and Release" ON)
option(KANS_TRACY_MEMORY "Track global C++ allocations in Tracy" OFF)
option(KANS_TRACY_REMOTE "Allow Tracy connections and discovery from other computers" OFF)
if(KANS_TRACY AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vendor/tracy/public/TracyClient.cpp")
    message(WARNING "Tracy profiling disabled: Kans3D/vendor/tracy is not checked out "
                    "(run: git submodule update --init Kans3D/vendor/tracy)")
    set(KANS_TRACY OFF)
    set(KANS_TRACY OFF PARENT_SCOPE)
endif()
if(KANS_TRACY)
    set(kans_tracy_config "$<CONFIG:Debug,Release>")
    set(kans_tracy_public "${CMAKE_CURRENT_SOURCE_DIR}/vendor/tracy/public")
    set(kans_tracy_client "${kans_tracy_public}/TracyClient.cpp")
    target_sources(Kans3DObjects PRIVATE "$<${kans_tracy_config}:${kans_tracy_client}>")
    set_source_files_properties("${kans_tracy_client}" PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    target_include_directories(KansRuntimeHeaders SYSTEM INTERFACE "$<${kans_tracy_config}:${kans_tracy_public}>")
    if(NOT KANS_TRACY_REMOTE)
        target_compile_definitions(Kans3DObjects PRIVATE "$<${kans_tracy_config}:TRACY_ONLY_LOCALHOST;TRACY_NO_BROADCAST>")
    endif()
    target_compile_definitions(KansRuntimeHeaders INTERFACE "$<${kans_tracy_config}:TRACY_ENABLE;TRACY_ON_DEMAND;TRACY_MANUAL_LIFETIME;TRACY_TIMER_FALLBACK>")
    target_compile_definitions(Kans3DObjects PRIVATE "$<${kans_tracy_config}:TRACY_EXPORTS>"
        PRIVATE "$<${kans_tracy_config}:TRACY_NO_CRASH_HANDLER;TRACY_NO_SYSTEM_TRACING>")
    find_package(Threads REQUIRED)
    target_link_libraries(Kans3DObjects PRIVATE "$<${kans_tracy_config}:Threads::Threads;${CMAKE_DL_LIBS}>")
    if(KANS_TRACY_MEMORY)
        # Each image resolves its own operators. Keep the two archive members outside
        # the engine objects so tests can replace ordinary new/delete independently.
        add_library(KansAllocationHooks STATIC profiling/GlobalNew.cpp profiling/GlobalNewAligned.cpp)
        target_include_directories(KansAllocationHooks PRIVATE "${KANS3D_SRC}")
        set_target_properties(KansAllocationHooks PROPERTIES FOLDER "Core"
            CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
        target_sources(Kans3DObjects PRIVATE "$<${kans_tracy_config}:${CMAKE_CURRENT_SOURCE_DIR}/profiling/GlobalAllocation.cpp>")
        target_compile_definitions(Kans3DObjects PRIVATE "$<${kans_tracy_config}:KANS_TRACY_MEMORY>")
        target_link_libraries(Kans3DObjects INTERFACE "$<${kans_tracy_config}:KansAllocationHooks>")
        target_link_libraries(Kans3D INTERFACE "$<${kans_tracy_config}:KansAllocationHooks>")
    endif()
    if(WIN32)
        # FatalError owns the DbgHelp session. Avoid Tracy's startup symbol
        # preload and shared DbgHelp state; source locations still label zones.
        target_compile_definitions(KansRuntimeHeaders INTERFACE "$<${kans_tracy_config}:TRACY_NO_CALLSTACK>")
        target_link_libraries(Kans3DObjects PRIVATE "$<${kans_tracy_config}:ws2_32;dbghelp;secur32>")
    endif()
endif()

# Embed only the source closure used by the seven FSR compute passes. Byte arrays
# avoid MSVC's string-literal size limits, including for the large FFX core headers.
set(KANS_FSR_EMBED_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedFsrSources.cmake")
include("${KANS_FSR_EMBED_SCRIPT}")
set(KANS_FSR_DEPENDS "${KANS_FSR_EMBED_SCRIPT}")
foreach(relative IN LISTS KANS_FSR_FILES)
    list(APPEND KANS_FSR_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/vendor/FidelityFX-FSR3/${relative}")
endforeach()
set(KANS_FSR_GENERATED "${CMAKE_CURRENT_BINARY_DIR}/FsrShaderSources.cpp")
add_custom_command(OUTPUT "${KANS_FSR_GENERATED}"
    COMMAND "${CMAKE_COMMAND}"
        "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}/vendor/FidelityFX-FSR3"
        "-DOUTPUT=${KANS_FSR_GENERATED}" -P "${KANS_FSR_EMBED_SCRIPT}"
    DEPENDS ${KANS_FSR_DEPENDS}
    VERBATIM)
set(engine_libraries Kans3D)
if(NOT KANS_PLAYER_PROJECT)
    add_library(KansAuthoringObjects OBJECT ${authoring_units} "${KANS_FSR_GENERATED}")
    target_link_libraries(KansAuthoringObjects PRIVATE KansRuntimeHeaders KansHubProjects
        "$<COMPILE_ONLY:meshoptimizer;miniaudio;msdfgen-core;kans_texture_codec>")
    target_compile_definitions(KansAuthoringObjects PRIVATE KANS_BUILD_ENGINE)
    target_include_directories(KansAuthoringObjects PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(Kans3D PRIVATE KansAuthoringObjects)

    # A cooked game loads just this variant of Kans3D. Keep it separate from
    # the full DLL used by the module index tool, the editor and the CLI.
    add_library(KansCooked SHARED ${player_units})
    if(WIN32)
        # The SDK import library binds to Kans3D.dll in either player.
        set_target_properties(KansCooked PROPERTIES OUTPUT_NAME Kans3D)
    endif()
    set_target_properties(KansCooked PROPERTIES DEBUG_POSTFIX ""
        KANS_COOKED_PLAYER ON LINK_LIBRARY_OVERRIDE_ImGui WHOLE_ARCHIVE
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/cooked"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/cooked"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/cooked")
    target_link_libraries(KansCooked PRIVATE Kans3DObjects KansHubProjects INTERFACE "$<COMPILE_ONLY:Kans3D>")
    if(TARGET KansAllocationHooks)
        target_link_libraries(KansCooked INTERFACE "$<${kans_tracy_config}:KansAllocationHooks>")
    endif()
    target_compile_definitions(KansCooked PRIVATE KANS_BUILD_ENGINE KANS_COOKED_PLAYER)
    target_include_directories(KansCooked PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    set_target_properties(KansCooked KansAuthoringObjects PROPERTIES FOLDER "Core"
        INTERPROCEDURAL_OPTIMIZATION_RELEASE ${KANS_RELEASE_IPO} INTERPROCEDURAL_OPTIMIZATION_DIST YES
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    list(APPEND engine_libraries KansCooked)
else()
    target_sources(Kans3DObjects PRIVATE "${KANS_FSR_GENERATED}")
endif()


# ---- Precompiled header ----
foreach(target Kans3DObjects KansAuthoringObjects KansCooked)
    if(TARGET ${target})
        target_precompile_headers(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${KANS3D_DIR}/src/kspch.h>")
    endif()
endforeach()

# ---- Compile definitions ----
if(WIN32)
    # Embed the startup shader so a packaged player needs no shader compiler or loose assets.
    find_program(KANS_FXC fxc HINTS
        "[HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows Kits\\Installed Roots;KitsRoot10]/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64"
        "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64" REQUIRED)
    set(logo_shader "${KANS3D_SRC}/Kans3D/Project/EngineLogo.hlsl")
    set(logo_code "${CMAKE_CURRENT_BINARY_DIR}/EngineLogo.inc")
    add_custom_command(OUTPUT "${logo_code}"
        COMMAND "${KANS_FXC}" /nologo /T cs_5_0 /E main /Vn EngineLogoCode /Fh "${logo_code}" "${logo_shader}"
        DEPENDS "${logo_shader}" VERBATIM)
    target_sources(Kans3DObjects PRIVATE "${logo_code}")
    target_link_libraries(Kans3DObjects PRIVATE d3d11 dxgi dwmapi dbghelp user32 imm32 comctl32 bcrypt crypt32 cabinet)
    target_compile_definitions(spdlog INTERFACE SPDLOG_WCHAR_FILENAMES)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        # /bigobj: large template-heavy units (serializers, VFX compiler, big test files) exceed
        # the default COFF section limit (C1128). PUBLIC so the editor and tests inherit it.
        target_compile_options(KansRuntimeHeaders INTERFACE /Zc:preprocessor /utf-8 /bigobj)
    endif()
    target_compile_definitions(KansRuntimeHeaders INTERFACE
        PLATFORM_WINDOWS
        NOMINMAX # Keep <Windows.h> min/max macros away from std::min/std::max.
        _CRT_SECURE_NO_WARNINGS)
elseif(LINUX)
    foreach(target ${engine_libraries} Kans3DObjects)
        target_link_options(${target} INTERFACE "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:-rdynamic>")
    endforeach()
    # Assimp explicitly exports its API even for static builds. The SDK
    # archives are prebuilt outside our visibility settings.
    foreach(target IN LISTS engine_libraries)
        target_link_options(${target} PRIVATE
            "LINKER:--exclude-libs,$<TARGET_FILE_NAME:assimp>"
            "LINKER:--exclude-libs,libshaderc_combined.a:libglslang.a:libspirv-cross-glsl.a:libspirv-cross-core.a:libSPIRV-Tools.a:libSPIRV-Tools-opt.a:libSPIRV-Tools-link.a:libSPIRV.a")
    endforeach()
    target_compile_definitions(KansRuntimeHeaders INTERFACE
        PLATFORM_LINUX)
endif()

# ---- Include directories (engine only; vendor headers come via targets) ----
target_include_directories(KansRuntimeHeaders INTERFACE
    ${KANS3D_SRC}
)

# ---- Link vendor dependencies (all defined in vendor/CMakeLists.txt) ----
target_link_libraries(Kans3DObjects PUBLIC KansHubProjects)
target_link_libraries(KansRuntimeHeaders INTERFACE
    glfw
    ImGuiBackends
    spdlog
    yaml-cpp
    stb_image
    glm
    EnTT
    assimp
    VulkanMemoryAllocator
    harfbuzz
)

target_link_libraries(Kans3DObjects PRIVATE miniaudio msdfgen-core meshoptimizer ${CMAKE_DL_LIBS})
add_library(kans_texture_codec STATIC
    vendor/bc7enc_rdo/bc7enc.cpp
    vendor/bc7enc_rdo/bc7decomp.cpp
    vendor/bc7enc_rdo/rgbcx.cpp)
set_target_properties(kans_texture_codec PROPERTIES POSITION_INDEPENDENT_CODE ON FOLDER "Dependencies"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
target_include_directories(kans_texture_codec PUBLIC vendor/bc7enc_rdo)
target_link_libraries(Kans3DObjects PRIVATE kans_texture_codec)
kans_configure_ffmpeg(Kans3DObjects "${KANS3D_SRC}/Kans3D/Video/VideoDecoder.cpp")
kans_configure_steam_audio(Kans3DObjects "${KANS3D_SRC}/Kans3D/Audio/Spatial/SteamAudio.cpp")

# Vulkan SDK (shaderc, spirv-cross, vulkan loader)
if(VULKAN_SDK_DIR)
    target_link_libraries(KansRuntimeHeaders INTERFACE vulkan_sdk)
endif()

# ---- Output & properties ----
kans_set_output_dirs(Kans3D)
set_target_properties(Kans3DObjects PROPERTIES
    FOLDER "Core"
    CXX_STANDARD 17
    MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
)

if(DOTNET)
    target_compile_definitions(Kans3DObjects PRIVATE KANS_HAS_DOTNET=1)
    if(WIN32)
        # Resolve nethost only when requested. Native and script-free games have no .NET imports.
        target_include_directories(Kans3DObjects PRIVATE "${KANS_NETHOST_DIR}")

    else()
        target_link_libraries(Kans3DObjects PRIVATE kans_nethost)
    endif()
else()
    target_compile_definitions(Kans3DObjects PRIVATE KANS_HAS_DOTNET=0)
endif()

if(WIN32)
    get_target_property(video_libraries Kans3DObjects KANS_FFMPEG_DLLS)
    set_property(TARGET Kans3D PROPERTY KANS_FFMPEG_DLLS "${video_libraries}")
    set(video_names "")
    if(video_libraries)
        foreach(library IN LISTS video_libraries)
            get_filename_component(name "${library}" NAME)
            list(APPEND video_names "${name}")
        endforeach()
    endif()
    list(JOIN video_names "|" video_names)
    set_property(SOURCE "${KANS3D_SRC}/Kans3D/Project/RuntimeFiles.cpp" APPEND PROPERTY COMPILE_DEFINITIONS
        KANS_VIDEO_FILES="${video_names}" KANS_HAS_STEAM_AUDIO=$<BOOL:${KANS_STEAM_AUDIO}>)
endif()

# Embed the same renderer-agnostic include used by resource shaders into the
# asset shader compiler; packaged games need no source-tree shader paths.
set(KANS_MSDF_INCLUDE "${PROJECT_SOURCE_DIR}/KansEditor/Resources/Shaders/Include/MSDF.glsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${KANS_MSDF_INCLUDE}")
file(READ "${KANS_MSDF_INCLUDE}" KANS_MSDF_GLSL)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/KansMSDFInclude.h" "R\"KANSMSDF(${KANS_MSDF_GLSL})KANSMSDF\"")
target_include_directories(Kans3DObjects PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# PhysX stays private: only Physics/PhysX implementation files include its SDK.
target_link_libraries(Kans3DObjects PRIVATE box2d PhysX PhysXCooking PhysXExtensions
    PhysXCharacterKinematic PhysXVehicle)
file(GLOB_RECURSE KANS_PHYSX_IMPLEMENTATION CONFIGURE_DEPENDS
    "${KANS3D_SRC}/Kans3D/Physics/PhysX/*.cpp")
kans_use_physx_sdk(${KANS_PHYSX_IMPLEMENTATION})

add_custom_target(KansBuildId
    COMMAND "${CMAKE_COMMAND}" -P "${PROJECT_SOURCE_DIR}/script/BuildId.cmake"
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/KansBuild.h"
    VERBATIM)
set_target_properties(KansBuildId PROPERTIES FOLDER "Core")
add_dependencies(KansHubProjects KansBuildId)
target_include_directories(KansHubProjects PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# A game without video should start without the video libraries.
if(MSVC)
    get_target_property(video_libraries Kans3D KANS_FFMPEG_DLLS)
    if(video_libraries)
        set(delay_libraries delayimp)
        set(delay_options)
        foreach(library IN LISTS video_libraries)
            get_filename_component(name "${library}" NAME)
            if(name MATCHES "^av")
                # GNU import archives bypass the MSVC delay-load helper. Use the
                # matching export definition shipped with the FFmpeg binaries.
                get_filename_component(stem "${library}" NAME_WE)
                set(definition "${KANS_FFMPEG_ROOT}/lib/${stem}.def")
                if(EXISTS "${definition}")
                    set(archive "${CMAKE_CURRENT_BINARY_DIR}/${stem}.lib")
                    add_custom_command(OUTPUT "${archive}"
                        COMMAND "${CMAKE_AR}" /nologo /machine:x64 "/def:${definition}"
                            "/name:${name}" "/out:${archive}"
                        DEPENDS "${definition}" VERBATIM)
                    target_sources(Kans3D PRIVATE "${archive}")
                    list(APPEND delay_libraries "${archive}")
                endif()
                list(APPEND delay_options "/DELAYLOAD:${name}")
            endif()
        endforeach()
        foreach(target IN LISTS engine_libraries)
            target_link_libraries(${target} PRIVATE ${delay_libraries})
            target_link_options(${target} PRIVATE ${delay_options})
        endforeach()
    endif()
endif()
