# Use the importer's module discovery and content digests at build time.
add_executable(KansModuleIndex ModuleIndex.cpp)
target_link_libraries(KansModuleIndex PRIVATE Kans3D)
set_target_properties(KansModuleIndex PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tools")
kans_copy_ffmpeg_runtime(KansModuleIndex)
if(WIN32 AND DOTNET)
    add_custom_command(TARGET KansModuleIndex POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${KANS_NETHOST_DIR}/nethost.dll"
            "$<TARGET_FILE_DIR:KansModuleIndex>" VERBATIM)
endif()
set(module_root "${KANSEDITOR_DIR}/Resources/VFX/Modules")
file(GLOB module_files CONFIGURE_DEPENDS "${module_root}/*.vfxmodule")
set(module_index "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/ModuleIndex.inc")
set(importer_index "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/ImporterIndex.inc")
set(ray_index "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/RayIndex.inc")
set(shader_index "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/ShaderIndex.inc")
add_custom_command(OUTPUT "${module_index}" "${importer_index}" "${ray_index}" "${shader_index}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>"
    COMMAND KansModuleIndex "${module_root}" "${module_index}" "${importer_index}" "${ray_index}" "${shader_index}"
    DEPENDS KansModuleIndex ${module_files} VERBATIM)
option(KANS_PLAYER_PROJECT "Enable shader compilation for project-folder development" ON)
add_executable(KansPlayer Main.cpp Template.cpp "${module_index}" "${importer_index}" "${ray_index}" "${shader_index}")
target_compile_definitions(KansPlayer PRIVATE KANS_PLAYER_CORECLR=$<BOOL:${DOTNET}>)
if(NOT KANS_PLAYER_PROJECT)
    set_property(TARGET KansPlayer PROPERTY KANS_COOKED_PLAYER ON)
    target_compile_definitions(KansPlayer PRIVATE KANS_COOKED_PLAYER)
    set(families "${KANS3D_DIR}/src/Kans3D/Renderer/Shading/ShaderFamilies.inc")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${families}")
    file(STRINGS "${families}" entries REGEX "^KANS_SHADER_FAMILY")
    foreach(entry IN LISTS entries)
        string(REGEX MATCH "[A-Za-z0-9_/]+[.]cpp" unit "${entry}")
        list(APPEND family_units "${KANS3D_DIR}/src/Kans3D/${unit}")
    endforeach()
    list(REMOVE_DUPLICATES family_units)
    target_sources(KansPlayer PRIVATE ${family_units})
    # Only the translation units containing authoring calls differ from the engine archive.
    foreach(unit Asset/Importer/ImporterRegistry Asset/Runtime/StandardShader Asset/Runtime/EngineShaderEnvironment
                 Project/GamePackage RHI/Vulkan/VulkanDevice
                 Renderer/Shading/Library/ShaderVariant Renderer/Shading/Deformation/Skinning Renderer/Shading/Library/InternalShader
                 Renderer/Shading/RenderTextureShader Renderer/Shading/Material/DepthNormals
                 Renderer/Particles/ParticleSprite VFX/VfxCompiler Renderer/Shading/Library/ShaderLibrary)
        target_sources(KansPlayer PRIVATE "${KANS3D_DIR}/src/Kans3D/${unit}.cpp")
    endforeach()
    if(MSVC)
        target_link_options(KansPlayer PRIVATE "/MAP:$<TARGET_FILE_DIR:KansPlayer>/KansPlayer.map")
    else()
        target_link_options(KansPlayer PRIVATE "-Wl,-Map,$<TARGET_FILE_DIR:KansPlayer>/KansPlayer.map")
    endif()
endif()
target_include_directories(KansPlayer PRIVATE "${VENDOR_DIR}/json/include" "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>")
target_link_libraries(KansPlayer PRIVATE Kans3D)
if(WIN32)
    target_link_libraries(KansPlayer PRIVATE psapi)
endif()
set_target_properties(KansPlayer KansModuleIndex PROPERTIES KANS_MANUAL_PROFILER ON FOLDER "Player")
set_target_properties(KansPlayer PROPERTIES WIN32_EXECUTABLE TRUE)
foreach(component KansPlayer Kans3D)
    get_target_property(deps ${component} LINK_LIBRARIES)
    if(deps MATCHES "KansEditor")
        message(FATAL_ERROR "${component} must remain independent of editor libraries")
    endif()
endforeach()
# A game without video should start without the video libraries.
if(MSVC)
    get_target_property(video_libraries Kans3D KANS_FFMPEG_DLLS)
    if(video_libraries)
        target_link_libraries(KansPlayer PRIVATE delayimp)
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
                    target_sources(KansPlayer PRIVATE "${archive}")
                    target_link_libraries(KansPlayer PRIVATE "${archive}")
                endif()
                target_link_options(KansPlayer PRIVATE "/DELAYLOAD:${name}")
            endif()
        endforeach()
    endif()
endif()
kans_copy_ffmpeg_runtime(KansPlayer)
kans_copy_steam_audio_runtime(KansPlayer)
foreach(resource Shaders Environment Fonts/Roboto Fonts/NotoSansCJK)
    add_custom_command(TARGET KansPlayer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${KANSEDITOR_DIR}/Resources/${resource}"
            "$<TARGET_FILE_DIR:KansPlayer>/Resources/${resource}" VERBATIM)
endforeach()
