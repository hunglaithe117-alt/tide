# macOS bundle definition: Tide.app with the executable Contents/MacOS/Tide.

# Captured at include time: inside a function CMAKE_CURRENT_LIST_DIR refers to the caller.
set(_TIDE_BUNDLE_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(_TIDE_SCRIPTS_DIR "${CMAKE_CURRENT_LIST_DIR}/../scripts")
set(_TIDE_LICENSES_DIR "${CMAKE_CURRENT_LIST_DIR}/../resources/licenses")
set(_TIDE_ICON_FILE "${CMAKE_CURRENT_LIST_DIR}/../resources/icons/Tide.icns")
set(_TIDE_CHROME_EXT_DIR "${CMAKE_CURRENT_LIST_DIR}/../extensions/tide-chrome")

function(tide_configure_macos_bundle target)
  set_target_properties(${target} PROPERTIES
    OUTPUT_NAME "Tide"
    MACOSX_BUNDLE_INFO_PLIST "${_TIDE_BUNDLE_DIR}/Info.plist.in"
  )

  # Copy third-party license texts, app icon, and Chrome extension into Tide.app/Contents/Resources/.
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:${target}>/Contents/Resources/licenses"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${_TIDE_LICENSES_DIR}"
      "$<TARGET_BUNDLE_DIR:${target}>/Contents/Resources/licenses"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_TIDE_ICON_FILE}"
      "$<TARGET_BUNDLE_DIR:${target}>/Contents/Resources/Tide.icns"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:${target}>/Contents/Resources/chrome-extension"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${_TIDE_CHROME_EXT_DIR}"
      "$<TARGET_BUNDLE_DIR:${target}>/Contents/Resources/chrome-extension"
    COMMENT "Copying licenses, app icon, and Chrome extension into Tide.app"
  )

  # Deployment step, not part of the normal build: it rewrites install names, copies the Qt
  # frameworks and every plugin, and must run before verify_bundle.sh inspects the result.
  add_custom_target(tide_bundle
    COMMAND Qt6::macdeployqt "$<TARGET_BUNDLE_DIR:${target}>" -always-overwrite
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:${target}>/Contents/Resources/licenses"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${_TIDE_LICENSES_DIR}"
      "$<TARGET_BUNDLE_DIR:${target}>/Contents/Resources/licenses"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_TIDE_ICON_FILE}"
      "$<TARGET_BUNDLE_DIR:${target}>/Contents/Resources/Tide.icns"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:${target}>/Contents/Resources/chrome-extension"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${_TIDE_CHROME_EXT_DIR}"
      "$<TARGET_BUNDLE_DIR:${target}>/Contents/Resources/chrome-extension"
    COMMAND "${_TIDE_SCRIPTS_DIR}/normalize_bundle_qt.sh" "$<TARGET_BUNDLE_DIR:${target}>"
    COMMAND "${_TIDE_SCRIPTS_DIR}/strip_build_rpaths.sh" "$<TARGET_BUNDLE_DIR:${target}>"
    # Rewriting install names/rpaths invalidates the ad-hoc signature the linker applied, and
    # arm64 refuses to run an unsigned Mach-O. Re-sign ad-hoc (not a distributable signature).
    COMMAND codesign --force --deep --sign - "$<TARGET_BUNDLE_DIR:${target}>"
    DEPENDS ${target}
    USES_TERMINAL
    COMMENT "Deploying Qt frameworks and plugins into Tide.app"
  )
endfunction()
