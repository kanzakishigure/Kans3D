# Keep installation independent of the build tree's targets and vendor archives.
include(CMakePackageConfigHelpers)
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
install(SCRIPT "${CMAKE_BINARY_DIR}/PluginHeaders.cmake" COMPONENT SDK EXCLUDE_FROM_ALL)
