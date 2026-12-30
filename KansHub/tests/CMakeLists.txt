add_executable(KansHubTests HubTests.cpp "${PROJECT_SOURCE_DIR}/test/LauncherTests.cpp"
    "${KANSEDITOR_DIR}/Core/src/KansEditorCore/Launcher/EditorProcess.cpp")
set_target_properties(KansHubTests PROPERTIES FOLDER "Tests")
target_include_directories(KansHubTests PRIVATE "${KANSEDITOR_DIR}/Core/src" "${PROJECT_SOURCE_DIR}/test")
target_compile_definitions(KansHubTests PRIVATE
    KANS_TEST_TEMPLATE_DIR="${KANSEDITOR_DIR}/Templates"
    KANS_TEST_EDITOR_RESOURCE_DIR="${KANSEDITOR_DIR}/Resources"
    HUB_CLI="$<TARGET_FILE:KansHubCLI>")
target_link_libraries(KansHubTests PRIVATE KansHub GTest::gtest)
if(WIN32)
    target_link_libraries(KansHubTests PRIVATE ws2_32)
endif()
add_dependencies(KansHubTests KansHubCLI)
kans_set_output_dirs(KansHubTests)
add_test(NAME Hub COMMAND KansHubTests --gtest_filter=Hub*.*)
