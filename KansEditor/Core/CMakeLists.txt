set(KANSEDITORCORE_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src)

file(GLOB_RECURSE KANSEDITORCORE_HEADERS CONFIGURE_DEPENDS ${KANSEDITORCORE_SRC}/*.h)
file(GLOB_RECURSE KANSEDITORCORE_SOURCES CONFIGURE_DEPENDS ${KANSEDITORCORE_SRC}/*.cpp)

# Keep default arguments on definitions separate from the declarations used by other translation units.
set_source_files_properties(
    "${KANSEDITORCORE_SRC}/KansEditorCore/Scene/SceneOperationsComponents.cpp"
    "${KANSEDITORCORE_SRC}/KansEditorCore/Scene/SceneOperationsExecute.cpp"
    "${KANSEDITORCORE_SRC}/KansEditorCore/Scene/SceneOperationsPlay.cpp"
    "${KANSEDITORCORE_SRC}/KansEditorCore/Scene/SceneOperationsTransactions.cpp"
    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)

list(REMOVE_ITEM KANSEDITORCORE_SOURCES "${KANSEDITORCORE_SRC}/KansEditorCore/Launcher/LauncherModel.cpp")
add_library(KansEditorCoreObjects OBJECT
    ${KANSEDITORCORE_HEADERS}
    ${KANSEDITORCORE_SOURCES}
)

add_library(KansEditorHeaders INTERFACE)
target_include_directories(KansEditorHeaders INTERFACE ${KANSEDITORCORE_SRC} "${VENDOR_DIR}/json/include")
target_link_libraries(KansEditorHeaders INTERFACE "$<COMPILE_ONLY:Kans3D>")
target_link_libraries(KansEditorCoreObjects PRIVATE KansEditorHeaders)
target_compile_definitions(KansEditorCoreObjects PRIVATE KANS_BUILD_EDITOR)
target_precompile_headers(KansEditorCoreObjects PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:${KANS3D_DIR}/src/kspch.h>)

add_library(KansEditorCore SHARED)
set_target_properties(KansEditorCore PROPERTIES DEBUG_POSTFIX "")
target_link_libraries(KansEditorCore PRIVATE KansEditorCoreObjects KansEditorPlugins PUBLIC Kans3D KansEditorHeaders)
target_compile_definitions(KansEditorCore INTERFACE KANS_USE_EDITOR)
set_target_properties(KansEditorCoreObjects KansEditorCore KansEditorHeaders PROPERTIES FOLDER "Editor"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    INTERPROCEDURAL_OPTIMIZATION_RELEASE ${KANS_RELEASE_IPO} INTERPROCEDURAL_OPTIMIZATION_DIST YES)


kans_set_output_dirs(KansEditorCore)
set_target_properties(KansEditorCore PROPERTIES
    # Preserve the original default output location after moving this target into Core.
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/KansEditorCore"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/KansEditorCore"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/KansEditorCore"
    FOLDER "Editor"
    CXX_STANDARD 17
    MSVC_RUNTIME_LIBRARY "MultiThreadedDLL"
)

find_package(Git QUIET)
set(KANS_BENCHMARK_COMMIT "")
if(Git_FOUND)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        OUTPUT_VARIABLE KANS_BENCHMARK_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    execute_process(COMMAND "${GIT_EXECUTABLE}" symbolic-ref -q HEAD
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        OUTPUT_VARIABLE KANS_BENCHMARK_REF OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    foreach(entry HEAD "${KANS_BENCHMARK_REF}" packed-refs)
        if(NOT entry)
            continue()
        endif()
        execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --git-path "${entry}"
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            OUTPUT_VARIABLE KANS_BENCHMARK_REF_FILE OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(KANS_BENCHMARK_REF_FILE)
            get_filename_component(KANS_BENCHMARK_REF_FILE "${KANS_BENCHMARK_REF_FILE}" ABSOLUTE
                BASE_DIR "${PROJECT_SOURCE_DIR}")
            if(EXISTS "${KANS_BENCHMARK_REF_FILE}")
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${KANS_BENCHMARK_REF_FILE}")
            endif()
        endif()
    endforeach()
endif()
set_property(SOURCE "${KANSEDITORCORE_SRC}/KansEditorCore/Profiling/BenchmarkRun.cpp"
    APPEND PROPERTY COMPILE_DEFINITIONS
    KANS_BENCHMARK_COMMIT="${KANS_BENCHMARK_COMMIT}"
    KANS_BENCHMARK_BUILD="$<CONFIG>")
