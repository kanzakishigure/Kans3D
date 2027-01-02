# These translation units implement project files and their value types. Both
# clients link the same archive, without an engine, renderer or window system.
set(project_sources
    Project/ProjectFile.cpp Project/ProjectThumbnail.cpp Project/RecentProjects.cpp
    Core/FileSystem/EditorRoot.cpp Core/FileSystem/Picker.cpp Core/FileSystem/PathResolution.cpp Core/FileSystem/UserCache.cpp
    Core/Engine.cpp Core/Hash.cpp Core/UUID.cpp Core/Utilities/StringUtils.cpp
    Asset/Asset.cpp Asset/Storage/ProductFiles.cpp Asset/Product/ContentDigest.cpp
    Plugin/PluginManifest.cpp Physics/PhysicsSerialization.cpp
    Audio/AudioEvent.cpp Audio/AudioBusLayout.cpp Physics/PhysicsMaterial.cpp Physics/PhysicsSettings.cpp)
list(TRANSFORM project_sources PREPEND "${KANS3D_DIR}/src/Kans3D/")
set(KANS_PROJECT_SOURCES ${project_sources} PARENT_SCOPE)
add_library(KansHubProjects OBJECT ${project_sources} Projects/SpawnEditor.cpp
    "${KANSEDITOR_DIR}/Core/src/KansEditorCore/Launcher/LauncherModel.cpp")
target_include_directories(KansHubProjects PUBLIC "${KANS3D_DIR}/src" "${VENDOR_DIR}/harfbuzz/src" PRIVATE Engines "${KANSEDITOR_DIR}/Core/src")
target_compile_definitions(KansHubProjects PRIVATE KANS_BUILD_ENGINE PUBLIC YAML_CPP_STATIC_DEFINE)
target_link_libraries(KansHubProjects PUBLIC yaml-cpp glm spdlog EnTT)
if(WIN32)
    target_compile_definitions(KansHubProjects PUBLIC NOMINMAX PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(KansHubProjects PRIVATE bcrypt shell32 ole32 uuid)
    if(MSVC)
        target_compile_options(KansHubProjects PUBLIC /Zc:preprocessor /utf-8 /bigobj)
    endif()
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
    target_link_libraries(KansHubProjects PRIVATE PkgConfig::GIO)
endif()
set_target_properties(KansHubProjects PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
set_target_properties(KansHubProjects PROPERTIES FOLDER "Hub")

if(NOT KANS_BUILD_HUB)
    return()
endif()

add_library(KansHub STATIC Projects/Projects.cpp Engines/Distribution.cpp Engines/Storage.cpp Engines/Catalog.cpp
    Engines/Signing.cpp Engines/Transfer.cpp Engines/Archive.cpp Engines/Install.cpp)
target_include_directories(KansHub PUBLIC . "${VENDOR_DIR}/json/include" PRIVATE "${KANSEDITOR_DIR}/Core/src")
target_link_libraries(KansHub PUBLIC KansHubProjects)
kans_set_output_dirs(KansHub)
if(WIN32)
    target_sources(KansHub PRIVATE Setup/Registration.cpp)
    target_link_libraries(KansHub PRIVATE winhttp advapi32)
    add_executable(KansSetup WIN32 Setup/Bootstrap.cpp "${KANSEDITOR_DIR}/App/res/KansEditor.rc")
    target_include_directories(KansSetup PRIVATE "${VENDOR_DIR}/assimp/contrib/zip/src")
    target_compile_definitions(KansSetup PRIVATE NOMINMAX)
    target_link_libraries(KansSetup PRIVATE bcrypt shell32 ole32)
    set_target_properties(KansSetup PROPERTIES FOLDER "Hub" MSVC_RUNTIME_LIBRARY "MultiThreaded")
else()
    find_package(OpenSSL REQUIRED)
    find_package(CURL REQUIRED)
    target_link_libraries(KansHub PRIVATE OpenSSL::Crypto CURL::libcurl)
endif()
target_include_directories(KansHub PRIVATE "${VENDOR_DIR}/assimp/contrib/zip/src")
add_executable(KansHubCLI CLI/Main.cpp)
target_link_libraries(KansHubCLI PRIVATE KansHub)
kans_set_output_dirs(KansHubCLI)
find_package(OpenGL REQUIRED)
add_library(KansHubUI STATIC App/Window.cpp App/Graphics.cpp App/UI/Fonts.cpp App/Pages.cpp
    App/ProjectPage.cpp App/Engines.cpp App/Setup.cpp
    App/PageModel.cpp "${VENDOR_DIR}/imgui/backends/imgui_impl_opengl2.cpp")
target_include_directories(KansHubUI PRIVATE "${KANSEDITOR_DIR}/Core/src")
target_link_libraries(KansHubUI PUBLIC KansHub ImGuiBackends OpenGL::GL PRIVATE stb_image)
kans_set_output_dirs(KansHubUI)
add_executable(KansHubApp WIN32 App/Desktop.cpp)
set_target_properties(KansHubApp PROPERTIES OUTPUT_NAME KansHub ARCHIVE_OUTPUT_NAME KansHubApp
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/KansEditor")
target_link_libraries(KansHubApp PRIVATE KansHubUI)
if(WIN32)
    target_sources(KansHubUI PRIVATE Setup/Maintenance.cpp Setup/InstallerPage.cpp App/Tray.cpp App/Instance.cpp)
    target_sources(KansHubApp PRIVATE "${KANSEDITOR_DIR}/App/res/KansEditor.rc")
    target_sources(KansHubUI PRIVATE "${KANS3D_DIR}/src/Kans3D/Platform/Windows/Win32WindowFrame.cpp"
        "${KANS3D_DIR}/src/Kans3D/Core/WindowGeometry.cpp")
    target_include_directories(KansHubUI PRIVATE "${VULKAN_SDK_DIR}/Include")
    target_link_libraries(KansHubUI PRIVATE dwmapi dwrite imm32 comctl32)
else()
    find_package(Vulkan REQUIRED)
    target_include_directories(KansHubUI PRIVATE "${Vulkan_INCLUDE_DIRS}")
endif()
set(hub_resources "${KANSEDITOR_DIR}/Resources")
add_custom_command(TARGET KansHubApp POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E rm -rf "$<TARGET_FILE_DIR:KansHubApp>/HubResources/Fonts/FontAwesome"
    COMMAND ${CMAKE_COMMAND} -E rm -f "$<TARGET_FILE_DIR:KansHubApp>/HubResources/KanslogoW.png"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:KansHubApp>/HubResources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${hub_resources}/Icon/KansTitlebar.png" "$<TARGET_FILE_DIR:KansHubApp>/HubResources" VERBATIM)
add_custom_command(TARGET KansHubApp POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/App/UI/Fluent"
        "$<TARGET_FILE_DIR:KansHubApp>/HubResources/Fonts/Fluent" VERBATIM)
foreach(font Roboto/Roboto-Regular.ttf Roboto/Roboto-Bold.ttf
             NotoSansCJK/NotoSansCJK-Regular.ttc)
    get_filename_component(group "${font}" DIRECTORY)
    add_custom_command(TARGET KansHubApp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:KansHubApp>/HubResources/Fonts/${group}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${hub_resources}/Fonts/${font}"
            "$<TARGET_FILE_DIR:KansHubApp>/HubResources/Fonts/${font}" VERBATIM)
endforeach()
add_executable(KansHubKey EXCLUDE_FROM_ALL CLI/Key.cpp)
target_link_libraries(KansHubKey PRIVATE KansHub)
kans_set_output_dirs(KansHubKey)
set_target_properties(KansHub KansHubApp KansHubUI KansHubCLI KansHubKey PROPERTIES FOLDER "Hub")
