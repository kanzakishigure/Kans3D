# Keep installation independent of the build tree's targets and vendor archives.
include(CMakePackageConfigHelpers)
# GNU unique inline statics can keep a plugin loaded after dlclose. Evaluate
# this for the consuming module and its compiler, including in the installed SDK.
set(kans_plugin_compile_options
    "$<$<AND:$<PLATFORM_ID:Linux>,$<COMPILE_LANG_AND_ID:CXX,GNU>,$<STREQUAL:$<TARGET_PROPERTY:TYPE>,MODULE_LIBRARY>>:-fno-gnu-unique>")
target_compile_options(Kans3D INTERFACE "${kans_plugin_compile_options}")
set_property(TARGET Kans3D PROPERTY KANS_ENGINE_VERSION "${kans_source_version}")
configure_file(script/Kans3DConfig.cmake.in "${CMAKE_BINARY_DIR}/Kans3DConfig.cmake" @ONLY)
write_basic_package_version_file("${CMAKE_BINARY_DIR}/Kans3DConfigVersion.cmake"
    VERSION "${kans_source_version}" COMPATIBILITY ExactVersion)
install(FILES "${CMAKE_BINARY_DIR}/Kans3DConfig.cmake" "${CMAKE_BINARY_DIR}/Kans3DConfigVersion.cmake"
    DESTINATION SDK/lib/cmake/Kans3D COMPONENT SDK EXCLUDE_FROM_ALL)
install(FILES "$<TARGET_LINKER_FILE:Kans3D>" "$<TARGET_LINKER_FILE:KansEditorCore>"
    DESTINATION SDK/lib COMPONENT SDK EXCLUDE_FROM_ALL)
install(FILES "${CMAKE_BINARY_DIR}/Kans3D/KansBuild.h" DESTINATION SDK/include COMPONENT SDK EXCLUDE_FROM_ALL)
configure_file(script/PluginHeaders.cmake.in "${CMAKE_BINARY_DIR}/PluginHeaders.cmake" @ONLY)
install(FILES script/PluginExamples/Rangefinder/CMakeLists.txt script/PluginExamples/Rangefinder/kansplugin.yaml
    script/PluginExamples/Rangefinder/Rangefinder.cpp DESTINATION SDK/examples/Rangefinder COMPONENT SDK EXCLUDE_FROM_ALL)
install(SCRIPT "${CMAKE_BINARY_DIR}/PluginHeaders.cmake" COMPONENT SDK EXCLUDE_FROM_ALL)
