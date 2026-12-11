# Runs `${AR} -M` on the MRI script SCRIPT (cmake/le_sdk.cmake merges the
# SDK's static libraries with it).
execute_process(COMMAND ${AR} -M INPUT_FILE ${SCRIPT} RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "${AR} -M < ${SCRIPT} failed")
endif()
