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
add_custom_command(OUTPUT "${module_index}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>"
    COMMAND KansModuleIndex "${module_root}" "${module_index}"
    DEPENDS KansModuleIndex ${module_files} VERBATIM)
add_executable(KansPlayer Main.cpp "${module_index}")
target_include_directories(KansPlayer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>")
target_link_libraries(KansPlayer PRIVATE Kans3D)
set_target_properties(KansPlayer KansModuleIndex PROPERTIES KANS_MANUAL_PROFILER ON)
set_target_properties(KansPlayer PROPERTIES WIN32_EXECUTABLE "$<CONFIG:Dist>")
foreach(component KansPlayer Kans3D)
    get_target_property(deps ${component} LINK_LIBRARIES)
    if(deps MATCHES "KansEditor")
        message(FATAL_ERROR "${component} must remain independent of editor libraries")
    endif()
endforeach()
kans_copy_ffmpeg_runtime(KansPlayer)
kans_copy_steam_audio_runtime(KansPlayer)
foreach(resource Shaders Environment Fonts/Roboto Fonts/NotoSansCJK)
    add_custom_command(TARGET KansPlayer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${KANSEDITOR_DIR}/Resources/${resource}"
            "$<TARGET_FILE_DIR:KansPlayer>/Resources/${resource}" VERBATIM)
endforeach()
