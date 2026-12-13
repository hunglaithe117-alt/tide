# Qt prefix selection and the Homebrew guard (D-002, 01 §3.2).
#
# Two Qt 6.12.1 installs exist on this machine: the Official Qt Installer tree and Homebrew's
# `qt`. CMake on Homebrew-enabled macOS puts /opt/homebrew on the default search path, so a
# missing TIDE_QT_PREFIX would silently link the Homebrew build — different patch set, and
# `otool -L` would then leak /opt/homebrew into the bundle (01 §4.2). Both are caught here.

if(NOT DEFINED TIDE_QT_PREFIX OR TIDE_QT_PREFIX STREQUAL "")
  set(TIDE_QT_PREFIX "$ENV{HOME}/Qt/6.12.1/macos" CACHE PATH
      "Prefix of the Official Qt 6 install (contains lib/cmake/Qt6)")
endif()

if(NOT EXISTS "${TIDE_QT_PREFIX}/lib/cmake/Qt6/Qt6Config.cmake")
  message(FATAL_ERROR
    "TIDE_QT_PREFIX='${TIDE_QT_PREFIX}' does not contain lib/cmake/Qt6/Qt6Config.cmake.\n"
    "Install Official Qt 6.12.1 (aqt install-qt mac desktop 6.12.1 clang_64 -O ~/Qt) "
    "or pass -DTIDE_QT_PREFIX=<prefix>.")
endif()

list(PREPEND CMAKE_PREFIX_PATH "${TIDE_QT_PREFIX}")

function(tide_assert_official_qt)
  foreach(var Qt6_DIR Qt6Core_DIR Qt6Gui_DIR Qt6Widgets_DIR)
    if(DEFINED ${var} AND "${${var}}" MATCHES "^/opt/homebrew/")
      message(FATAL_ERROR
        "Qt6 resolved under Homebrew: ${var}='${${var}}'.\n"
        "The Homebrew qt build must not be linked (D-002). Re-run with "
        "-DTIDE_QT_PREFIX=<official prefix>, or uninstall/ignore Homebrew qt.")
    endif()
  endforeach()
endfunction()
