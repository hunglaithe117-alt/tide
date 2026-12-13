# Builds a target that must NOT compile and asserts the specific diagnostic (T1.1).
#
# A bare non-zero exit is not enough: a broken toolchain also fails, which would make the gate
# silently pass. The expected message is the compiler saying it cannot find the Gui header.
#
# Usage: cmake -DBUILD_DIR=... -DTARGET=... -DEXPECTED=... -P purity_negative.cmake

if(NOT DEFINED BUILD_DIR OR NOT DEFINED TARGET OR NOT DEFINED EXPECTED)
  message(FATAL_ERROR "usage: -DBUILD_DIR= -DTARGET= -DEXPECTED= -P purity_negative.cmake")
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" --build "${BUILD_DIR}" --target "${TARGET}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE stdout
  ERROR_VARIABLE stderr
)
set(combined "${stdout}\n${stderr}")

if(result EQUAL 0)
  message(FATAL_ERROR
    "purity gate broken: '${TARGET}' compiled. A Gui header reached a Gui-free target.")
endif()

if(NOT combined MATCHES "${EXPECTED}")
  message(FATAL_ERROR
    "'${TARGET}' failed, but not because of the forbidden include "
    "(expected '${EXPECTED}'):\n${combined}")
endif()

message(STATUS "rejected as expected: ${TARGET}")
