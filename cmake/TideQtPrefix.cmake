# Qt prefix selection.
#
# On macOS, Tide builds against Homebrew's Qt 6 (`brew install qt`) and checks that the resolved
# Qt really comes from TIDE_QT_PREFIX so a stale cache or a second Qt install cannot be linked
# silently. On Linux, system Qt 6 is discovered automatically unless TIDE_QT_PREFIX is passed.

if(APPLE)
  if(NOT DEFINED TIDE_QT_PREFIX OR TIDE_QT_PREFIX STREQUAL "")
    set(TIDE_QT_PREFIX "/opt/homebrew/opt/qt" CACHE PATH
        "Prefix of the Homebrew Qt 6 install (contains lib/cmake/Qt6)")
  endif()

  if(NOT EXISTS "${TIDE_QT_PREFIX}/lib/cmake/Qt6/Qt6Config.cmake")
    message(FATAL_ERROR
      "TIDE_QT_PREFIX='${TIDE_QT_PREFIX}' does not contain lib/cmake/Qt6/Qt6Config.cmake.\n"
      "Install Homebrew Qt 6 (`brew install qt`) or pass -DTIDE_QT_PREFIX=<prefix>.")
  endif()

  list(PREPEND CMAKE_PREFIX_PATH "${TIDE_QT_PREFIX}")
elseif(DEFINED TIDE_QT_PREFIX AND NOT TIDE_QT_PREFIX STREQUAL "")
  list(PREPEND CMAKE_PREFIX_PATH "${TIDE_QT_PREFIX}")
endif()

function(tide_assert_qt_prefix)
  if(NOT APPLE AND (NOT DEFINED TIDE_QT_PREFIX OR TIDE_QT_PREFIX STREQUAL ""))
    return()
  endif()
  foreach(spec IN ITEMS "Qt6_DIR=Qt6" "Qt6Core_DIR=Qt6Core" "Qt6Gui_DIR=Qt6Gui"
                        "Qt6Widgets_DIR=Qt6Widgets")
    string(REPLACE "=" ";" spec_parts "${spec}")
    list(GET spec_parts 0 var)
    list(GET spec_parts 1 component)
    if(DEFINED ${var})
      get_filename_component(_tide_expected "${TIDE_QT_PREFIX}/lib/cmake/${component}" REALPATH)
      get_filename_component(_tide_actual "${${var}}" REALPATH)
      if(NOT _tide_actual STREQUAL _tide_expected)
        message(FATAL_ERROR
          "Qt6 resolved outside TIDE_QT_PREFIX: ${var}='${${var}}' resolves to "
          "'${_tide_actual}', expected '${_tide_expected}'.\n"
          "Clear the build cache or re-run with -DTIDE_QT_PREFIX=<prefix>.")
      endif()
    endif()
  endforeach()
endfunction()
