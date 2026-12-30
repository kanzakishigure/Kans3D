add_executable(KansCLI src/Main.cpp src/Tools.cpp src/Mcp.cpp src/Scenes.cpp)
if(WIN32)
    add_dependencies(KansCLI KansPlayer)
endif()
target_include_directories(KansCLI PRIVATE "${VENDOR_DIR}/json/include")
if(UNIX AND NOT APPLE)
    target_link_libraries(KansCLI PRIVATE -Wl,--start-group KansEditorPlugins KansEditorCore Kans3D -Wl,--end-group)
else()
    target_link_libraries(KansCLI PRIVATE KansEditorPlugins KansEditorCore Kans3D)
endif()
kans_copy_ffmpeg_runtime(KansCLI)
kans_copy_steam_audio_runtime(KansCLI)
add_custom_target(KansCLIData
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${KANSEDITOR_DIR}/Templates" "$<TARGET_FILE_DIR:KansCLI>/Templates"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${KANSEDITOR_DIR}/Resources" "$<TARGET_FILE_DIR:KansCLI>/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${KANSEDITOR_DIR}/KansEditor.ini" "$<TARGET_FILE_DIR:KansCLI>"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/Plugins" "$<TARGET_FILE_DIR:KansCLI>/Plugins"
    VERBATIM)
add_dependencies(KansCLI KansCLIData)
set_target_properties(KansCLI KansCLIData PROPERTIES FOLDER "Tools")
