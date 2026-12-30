# These translation units implement project files and their value types. Both
# clients link the same archive, without an engine, renderer or window system.
set(project_sources
    Project/ProjectFile.cpp Project/ProjectThumbnail.cpp Project/RecentProjects.cpp
    Core/FileSystem/EditorRoot.cpp Core/FileSystem/PathResolution.cpp Core/FileSystem/UserCache.cpp
    Core/Engine.cpp Core/Hash.cpp Core/UUID.cpp Core/Utilities/StringUtils.cpp
    Asset/Asset.cpp Asset/Storage/ProductFiles.cpp Asset/Product/ContentDigest.cpp
    Plugin/PluginManifest.cpp Physics/PhysicsSerialization.cpp
    Audio/AudioEvent.cpp Audio/AudioBusLayout.cpp Physics/PhysicsMaterial.cpp Physics/PhysicsSettings.cpp)
list(TRANSFORM project_sources PREPEND "${KANS3D_DIR}/src/Kans3D/")
set(KANS_PROJECT_SOURCES ${project_sources} PARENT_SCOPE)
add_library(KansHubProjects STATIC ${project_sources} SpawnEditor.cpp
    "${KANSEDITOR_DIR}/Core/src/KansEditorCore/Launcher/LauncherModel.cpp")
target_include_directories(KansHubProjects PUBLIC "${KANS3D_DIR}/src" "${VENDOR_DIR}/harfbuzz/src" PRIVATE . "${KANSEDITOR_DIR}/Core/src")
target_link_libraries(KansHubProjects PUBLIC yaml-cpp glm spdlog EnTT)
if(WIN32)
    target_compile_definitions(KansHubProjects PUBLIC NOMINMAX PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(KansHubProjects PRIVATE bcrypt shell32)
    if(MSVC)
        target_compile_options(KansHubProjects PUBLIC /Zc:preprocessor /utf-8 /bigobj)
    endif()
endif()
kans_set_output_dirs(KansHubProjects)
set_target_properties(KansHubProjects PROPERTIES FOLDER "Hub")

if(NOT KANS_BUILD_HUB)
    return()
endif()

add_library(KansHub STATIC Projects.cpp Distribution.cpp Storage.cpp Catalog.cpp Signing.cpp Transfer.cpp Archive.cpp Install.cpp)
target_include_directories(KansHub PUBLIC . "${VENDOR_DIR}/json/include" PRIVATE "${KANSEDITOR_DIR}/Core/src")
target_link_libraries(KansHub PUBLIC KansHubProjects)
kans_set_output_dirs(KansHub)
if(WIN32)
    target_link_libraries(KansHub PRIVATE winhttp)
else()
    find_package(OpenSSL REQUIRED)
    find_package(CURL REQUIRED)
    target_link_libraries(KansHub PRIVATE OpenSSL::Crypto CURL::libcurl)
endif()
target_include_directories(KansHub PRIVATE "${VENDOR_DIR}/assimp/contrib/zip/src")
add_executable(KansHubCLI Main.cpp)
target_link_libraries(KansHubCLI PRIVATE KansHub)
kans_set_output_dirs(KansHubCLI)
add_executable(KansHubKey EXCLUDE_FROM_ALL Key.cpp)
target_link_libraries(KansHubKey PRIVATE KansHub)
kans_set_output_dirs(KansHubKey)
set_target_properties(KansHub KansHubCLI KansHubKey PROPERTIES FOLDER "Hub")
