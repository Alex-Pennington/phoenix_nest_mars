file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

function(check_tables expected)
  execute_process(COMMAND "${CORE}" --check-services "${WORK}" --services-unlocked
                  RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 10)
  if(NOT result EQUAL expected)
    message(FATAL_ERROR "Expected exit ${expected}, got ${result}\n${out}${err}")
  endif()
endfunction()

file(GLOB tables "${FIXTURES}/*.json")
file(COPY ${tables} DESTINATION "${WORK}"
     FILE_PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ)
check_tables(0)
file(WRITE "${WORK}/broken.json" "{ invalid JSON")
check_tables(1)
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
check_tables(1)
file(REMOVE_RECURSE "${WORK}")
