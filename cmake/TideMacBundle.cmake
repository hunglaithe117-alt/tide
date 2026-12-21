# Tide — macOS bundle definition (01 §4).
#
# The bundle is `Tide.app` and its executable `Contents/MacOS/Tide`: CMake names the in-bundle
# executable after OUTPUT_NAME, and this CMake has no MACOSX_BUNDLE_EXECUTABLE_NAME property,
# so the two names cannot differ. The CMake target is still `tide_app` (T1.1, T4.1).

# Captured at include time: inside a function CMAKE_CURRENT_LIST_DIR refers to the caller.
set(_TIDE_BUNDLE_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(_TIDE_SCRIPTS_DIR "${CMAKE_CURRENT_LIST_DIR}/../scripts")

function(tide_configure_macos_bundle target)
  # CMake derives CFBundleExecutable from the target name, which is `tide_app` while the
  # bundle is Tide.app. Configuring the plist here keeps one source of truth and avoids the
  # mismatch macdeployqt reports as "Could not find bundle binary".
  set(TIDE_BUNDLE_EXECUTABLE_NAME "Tide")
  configure_file("${_TIDE_BUNDLE_DIR}/Info.plist.in"
                 "${CMAKE_CURRENT_BINARY_DIR}/Tide-Info.plist" @ONLY)
  if(DEFINED QT6_INSTALL_PREFIX AND EXISTS "${QT6_INSTALL_PREFIX}/bin/macdeployqt")
    set(_qt_bin_dir "${QT6_INSTALL_PREFIX}/bin")
  elseif(EXISTS "${TIDE_QT_PREFIX}/bin/macdeployqt")
    set(_qt_bin_dir "${TIDE_QT_PREFIX}/bin")
  else()
    message(FATAL_ERROR "macdeployqt not found in the Qt prefix (TIDE_QT_PREFIX='${TIDE_QT_PREFIX}')")
  endif()

  set_target_properties(${target} PROPERTIES
    MACOSX_BUNDLE TRUE
    OUTPUT_NAME "${TIDE_BUNDLE_EXECUTABLE_NAME}"
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Tide-Info.plist"
    # The install rpath is what the shipped bundle resolves Qt through. It must NOT be baked
    # in at link time: macdeployqt needs the build-time rpath to the Qt prefix to locate the
    # frameworks it copies into Contents/Frameworks.
    INSTALL_RPATH "@executable_path/../Frameworks"
  )

  # Deployment step, not part of the normal build: it rewrites install names, copies the Qt
  # frameworks and every plugin, and must run before verify_bundle.sh inspects the result.
  add_custom_target(tide_bundle
    COMMAND "${_qt_bin_dir}/macdeployqt" "$<TARGET_BUNDLE_DIR:${target}>" -always-overwrite
    COMMAND "${_TIDE_SCRIPTS_DIR}/normalize_bundle_qt.sh" "$<TARGET_BUNDLE_DIR:${target}>"
    COMMAND "${_TIDE_SCRIPTS_DIR}/strip_build_rpaths.sh" "$<TARGET_BUNDLE_DIR:${target}>"
    # Rewriting install names/rpaths invalidates the ad-hoc signature the linker applied, and
    # arm64 refuses to run an unsigned Mach-O. Re-sign ad-hoc; M5 replaces this with Developer ID.
    COMMAND codesign --force --deep --sign - "$<TARGET_BUNDLE_DIR:${target}>"
    DEPENDS ${target}
    USES_TERMINAL
    COMMENT "Deploying Qt frameworks and plugins into Tide.app"
  )
endfunction()
