# ============================================================
# KansEditor — Editor (C++17)
# ============================================================

file(GLOB_RECURSE EDITOR_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp
)

# UI Designer and Timeline both use a local Color overload.
set_source_files_properties(src/Panels/UIDesigner/UIDesignerPanel.cpp
    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)

add_executable(KansEditor ${EDITOR_SOURCES})
kans_copy_ffmpeg_runtime(KansEditor)

# ---- Windows: application icon (Explorer, taskbar and window class) ----
if(WIN32)
    set_property(TARGET KansEditor PROPERTY WIN32_EXECUTABLE "$<CONFIG:Release,Dist>")
    target_compile_definitions(KansEditor PRIVATE "$<$<CONFIG:Release,Dist>:KANS_WINDOW_ENTRY>")
    target_sources(KansEditor PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/res/KansEditor.rc)
endif()

# ---- Include directories (vendor headers propagate via Kans3D PUBLIC links) ----
target_include_directories(KansEditor PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(KansEditor PRIVATE KansEditorCore)
kans_stage_libraries(KansEditor Editor Kans3D KansEditorCore)

# ---- Windows: common dialogs (OpenFileDialog) ----
if(WIN32)
    target_link_libraries(KansEditor PRIVATE comdlg32 imm32)
endif()

# ---- Output & properties ----
kans_set_output_dirs(KansEditor)
set_target_properties(KansEditor PROPERTIES
    # Preserve the original default output location after moving this target into App.
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/KansEditor"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/KansEditor"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/KansEditor"
    FOLDER "Editor"
    CXX_STANDARD 17
    MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
    VS_DEBUGGER_WORKING_DIRECTORY "${OUTDIR_BASE_Debug}/KansEditor"
)

# Templates and resources are editor data and must refresh on every build.
add_custom_target(KansEditorData ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${KANSEDITOR_DIR}/Resources" "$<TARGET_FILE_DIR:KansEditor>/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${KANSEDITOR_DIR}/Templates" "$<TARGET_FILE_DIR:KansEditor>/Templates"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${KANSEDITOR_DIR}/KansEditor.ini" "$<TARGET_FILE_DIR:KansEditor>/KansEditor.ini"
    VERBATIM)

add_custom_target(KansEditorPluginData ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/Plugins" "$<TARGET_FILE_DIR:KansEditor>/Plugins"
    VERBATIM)
set_target_properties(KansEditorPluginData PROPERTIES FOLDER "Plugins")
add_dependencies(KansEditor KansEditorData KansEditorPluginData)
set_target_properties(KansEditorData PROPERTIES FOLDER "Editor")
# ScriptCore is staged into Resources/Scripts by the root CMakeLists (KansEditorScripts).
