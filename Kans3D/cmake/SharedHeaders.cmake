# Stage the two header-only libraries without modifying vendor checkouts.
# Keep their ordinary header-only behaviour for the standalone Hub and setup.
function(kans_runtime_header source destination)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" contents)
    while(ARGN)
        list(POP_FRONT ARGN original replacement)
        string(FIND "${contents}" "${original}" offset)
        if(offset EQUAL -1)
            message(FATAL_ERROR "Review the shared state hook in ${source}")
        endif()
        string(REPLACE "${original}" "${replacement}" contents "${contents}")
    endwhile()
    string(PREPEND contents "#ifdef KANS_RUNTIME\n#include \"Kans3D/Core/Base/TypeIndex.h\"\n#endif\n")
    file(CONFIGURE OUTPUT "${destination}" CONTENT "${contents}" @ONLY)
endfunction()

set(entt_include "${CMAKE_CURRENT_BINARY_DIR}/entt/include")
target_include_directories(EnTT INTERFACE "${entt_include}")
kans_runtime_header("${CMAKE_CURRENT_SOURCE_DIR}/entt/include/entt.hpp" "${entt_include}/entt.hpp"
    "static const id_type value = internal::type_index::next()"
    [=[#ifdef KANS_RUNTIME
        static const id_type value = ::Kans::ComponentTypeIndex(internal::stripped_type_name<Type>())
#else
        static const id_type value = internal::type_index::next()
#endif
        ]=])
set(spdlog_source "${CMAKE_CURRENT_SOURCE_DIR}/spdlog/details")
set(spdlog_output "${KANS_SPDLOG_INCLUDE_DIR}/spdlog/details")
kans_runtime_header("${spdlog_source}/registry.h" "${spdlog_output}/registry.h"
    "static registry &instance()" [=[#ifdef KANS_RUNTIME
    static KANS_API registry &instance()
#else
    static registry &instance()
#endif
    ]=])
kans_runtime_header("${spdlog_source}/registry-inl.h" "${spdlog_output}/registry-inl.h"
    "SPDLOG_INLINE registry &registry::instance()" "#ifndef KANS_RUNTIME\nSPDLOG_INLINE registry &registry::instance()"
    "SPDLOG_INLINE void registry::throw_if_exists_" "#endif\nSPDLOG_INLINE void registry::throw_if_exists_")

