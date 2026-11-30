# Apply the logical-canvas adapter in the build tree. Git must handle these files
# independently of any worktree containing the build directory.
get_filename_component(backend "${SOURCE}" NAME)
get_filename_component(build_dir "${OUTPUT_DIR}" DIRECTORY)
set(relative_path "backends/${backend}")
set(output "${OUTPUT_DIR}/${relative_path}")
file(READ "${SOURCE}" source_text)
file(CONFIGURE OUTPUT "${output}" CONTENT "@source_text@" @ONLY NEWLINE_STYLE UNIX)

set(apply_patch "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${build_dir}"
    "${GIT_EXECUTABLE}" -c core.autocrlf=false apply --no-index "--include=${relative_path}")

# Existing developer checkouts may already contain this exact patch.
execute_process(
    COMMAND ${apply_patch} --reverse --check "${PATCH}"
    WORKING_DIRECTORY "${OUTPUT_DIR}"
    RESULT_VARIABLE already_applied
    OUTPUT_QUIET ERROR_QUIET)
if(already_applied STREQUAL "0")
    return()
endif()

execute_process(
    COMMAND ${apply_patch} "${PATCH}"
    WORKING_DIRECTORY "${OUTPUT_DIR}"
    RESULT_VARIABLE patch_result
    ERROR_VARIABLE patch_error)
if(NOT patch_result STREQUAL "0")
    file(REMOVE "${output}")
    message(FATAL_ERROR "Cannot apply the landwar patch to ${SOURCE}. Use Dear ImGui v1.91.6.\n${patch_error}")
endif()
