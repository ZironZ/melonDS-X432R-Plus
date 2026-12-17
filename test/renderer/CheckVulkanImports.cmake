# A missing driver must not prevent Windows from starting the process.
execute_process(COMMAND "${OBJDUMP}" -p "${APP}"
    RESULT_VARIABLE status OUTPUT_VARIABLE imports)
string(TOLOWER "${imports}" imports)
if (NOT status EQUAL 0 OR NOT imports MATCHES "dll name:")
    message(FATAL_ERROR "Failed to inspect the Windows import table")
endif()
if (imports MATCHES "dll name:[ \t]*(vulkan-1|(lib)?shaderc[^ \r\n]*)\\.dll")
    message(FATAL_ERROR "The frontend imports a Vulkan runtime dependency: ${CMAKE_MATCH_0}")
endif()
