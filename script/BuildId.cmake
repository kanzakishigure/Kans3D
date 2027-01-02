execute_process(COMMAND git rev-parse --verify HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/.."
    OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE status)
if(NOT status EQUAL 0 OR NOT revision MATCHES "^[0-9a-f]+$")
    set(revision "unknown")
endif()
file(CONFIGURE OUTPUT KansBuild.h CONTENT "#define KANS_BUILD_ID \"@revision@\"\n" @ONLY)
