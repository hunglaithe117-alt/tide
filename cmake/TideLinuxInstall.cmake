# Linux desktop integration and install rules for the `tide` executable.

# Captured at include time: inside a function CMAKE_CURRENT_LIST_DIR refers to the caller.
set(_TIDE_LINUX_DESKTOP_IN "${CMAKE_CURRENT_LIST_DIR}/../resources/linux/app.tide.reader.desktop.in")
set(_TIDE_LICENSES_DIR "${CMAKE_CURRENT_LIST_DIR}/../resources/licenses")
set(_TIDE_CHROME_EXT_DIR "${CMAKE_CURRENT_LIST_DIR}/../extensions/tide-chrome")
set(_TIDE_CHROME_ICONS_DIR "${CMAKE_CURRENT_LIST_DIR}/../extensions/tide-chrome/icons")

function(tide_configure_linux_install target)
  include(GNUInstallDirs)

  set_target_properties(${target} PROPERTIES
    OUTPUT_NAME "tide"
  )

  # Default to bare `tide` so staged installs (`cmake --install --prefix /usr`)
  # never bake a configure-time prefix (such as /usr/local/bin/tide) into the desktop file.
  # Callers may pass -DTIDE_DESKTOP_EXEC=/abs/path/to/tide to override.
  if(DEFINED TIDE_DESKTOP_EXEC AND NOT TIDE_DESKTOP_EXEC STREQUAL "")
    set(TIDE_EXEC_PATH "${TIDE_DESKTOP_EXEC}")
  else()
    set(TIDE_EXEC_PATH "tide")
  endif()

  set(_desktop_out "${CMAKE_CURRENT_BINARY_DIR}/app.tide.reader.desktop")
  configure_file("${_TIDE_LINUX_DESKTOP_IN}" "${_desktop_out}" @ONLY)

  # Copy Chrome extension and third-party license texts beside the built binary so running
  # directly from the build tree (e.g. build/LinuxRelease/tide) works without installing.
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>/licenses"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${_TIDE_LICENSES_DIR}"
      "$<TARGET_FILE_DIR:${target}>/licenses"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>/chrome-extension"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${_TIDE_CHROME_EXT_DIR}"
      "$<TARGET_FILE_DIR:${target}>/chrome-extension"
    COMMENT "Copying licenses and Chrome extension beside tide binary"
  )

  install(TARGETS ${target}
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
  )

  install(FILES "${_desktop_out}"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/applications"
    RENAME "app.tide.reader.desktop"
  )

  foreach(_size IN ITEMS 16 32 48 128)
    install(FILES "${_TIDE_CHROME_ICONS_DIR}/icon-${_size}.png"
      DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${_size}x${_size}/apps"
      RENAME "app.tide.reader.png"
    )
  endforeach()

  install(DIRECTORY "${_TIDE_CHROME_EXT_DIR}/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/tide/chrome-extension"
  )

  install(DIRECTORY "${_TIDE_LICENSES_DIR}/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/tide/licenses"
  )
endfunction()
