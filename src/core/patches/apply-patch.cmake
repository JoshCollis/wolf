# FetchContent may reuse an already patched checkout across CMake runs.
execute_process(COMMAND git apply --check "${PATCH_FILE}" RESULT_VARIABLE can_apply ERROR_QUIET)
if (can_apply EQUAL 0)
    execute_process(COMMAND git apply "${PATCH_FILE}" RESULT_VARIABLE applied)
    if (NOT applied EQUAL 0)
        message(FATAL_ERROR "Failed to apply Inputtino patch: ${PATCH_FILE}")
    endif ()
else ()
    execute_process(COMMAND git apply --reverse --check "${PATCH_FILE}"
                    RESULT_VARIABLE already_applied)
    if (NOT already_applied EQUAL 0)
        message(FATAL_ERROR "Inputtino patch does not apply to the pinned source: ${PATCH_FILE}")
    endif ()
endif ()
