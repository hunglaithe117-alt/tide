# Link-graph purity gate (01 §2; phase-1 exit criterion).
#
# The layered architecture is only real if a build fails when it is violated. Each Gui-free
# target declares the modules it must never reach, and a forbidden edge stops the configure
# with both ends named.
#
# The walk follows LINK_LIBRARIES from the target itself and INTERFACE_LINK_LIBRARIES from
# there on, so a private dependency of a dependency is not counted against the consumer:
# tide_services reaches tide_storage, whose SQLite3 link stays private to it. Generator
# expressions, aliases and imported targets are followed rather than skipped, and the
# Objective-C++ frameworks that carry a windowing system are forbidden alongside the Qt
# modules.

# Frameworks that drag a GUI/windowing runtime into a target; checked for Gui-free audits.
set(_TIDE_GUI_FRAMEWORKS
  AppKit Cocoa WebKit UserNotifications AVFoundation Security ServiceManagement CoreGraphics)

function(tide_assert_link_purity target)
  cmake_parse_arguments(PARSE_ARGV 1 TLP "" "" "FORBIDDEN")
  if(NOT TLP_FORBIDDEN)
    message(FATAL_ERROR "tide_assert_link_purity(${target}) needs FORBIDDEN <targets...>")
  endif()

  # A framework flag is only forbidden where a GUI module would be: the audit that names
  # Qt6::Gui covers a Gui-free target; tide_ui's SQLite-only audit does not.
  set(_forbid_gui_frameworks FALSE)
  if("Qt6::Gui" IN_LIST TLP_FORBIDDEN)
    set(_forbid_gui_frameworks TRUE)
  endif()

  set(_pending "${target}")
  set(_pending_kinds own)  # own = the audited target's LINK_LIBRARIES; iface = a dependency's
  set(_visited "")
  while(_pending)
    list(POP_FRONT _pending _current)
    list(POP_FRONT _pending_kinds _kind)

    # $<LINK_ONLY:...> only hides a link from the usage requirements; it still links. A
    # LINK_ONLY entry in a dependency's interface is that dependency's private implementation
    # (CMake encodes every static PRIVATE dep this way), so it is not the consumer's reach; an
    # explicit one on the audited target's own link line is still audited.
    set(_link_only FALSE)
    while(_current MATCHES "^\\$<LINK_ONLY:(.*)>$")
      set(_link_only TRUE)
      set(_current "${CMAKE_MATCH_1}")
    endwhile()
    if(_link_only AND _kind STREQUAL "iface")
      continue()
    endif()
    if(_current MATCHES "^\\$<")
      # Any other generator expression is opaque to the graph walk, but a forbidden target
      # named inside it would still be linked, so reject it here.
      foreach(_forbidden IN LISTS TLP_FORBIDDEN)
        string(FIND "${_current}" "${_forbidden}" _position)
        if(NOT _position EQUAL -1)
          message(FATAL_ERROR
            "Link purity violated (01 §2): '${target}' has a generator expression "
            "'${_current}' naming forbidden module '${_forbidden}'.")
        endif()
      endforeach()
      continue()
    endif()

    # String flags ("-framework AppKit") are checked where they are declared, by the target
    # that links them, not when reached through an imported target's usage requirements.
    # Those are scanned when the edge list is expanded below.

    # An alias is a real edge to its target both for the forbidden check and for its links
    # (Qt::Gui aliases Qt6::Gui). Resolve the chain and audit the resolved name too.
    set(_resolved "${_current}")
    if(TARGET "${_resolved}")
      set(_depth 0)
      while(_depth LESS 16)
        get_target_property(_aliased "${_resolved}" ALIASED_TARGET)
        if(NOT _aliased)
          break()
        endif()
        set(_resolved "${_aliased}")
        math(EXPR _depth "${_depth} + 1")
      endwhile()
    endif()

    foreach(_name IN ITEMS "${_current}" "${_resolved}")
      if(_name IN_LIST TLP_FORBIDDEN)
        message(FATAL_ERROR
          "Link purity violated (01 §2): '${target}' reaches forbidden module '${_name}'.\n"
          "Keep tide_core/tide_storage/tide_net/tide_services free of Qt6::Gui, "
          "Qt6::Widgets, Qt6::Network and SQLite3 unless the spec's row allows it.")
      endif()
    endforeach()

    if(_current IN_LIST _visited)
      continue()
    endif()
    list(APPEND _visited "${_current}")

    if(NOT _resolved STREQUAL _current)
      # Only the real target carries INTERFACE_LINK_LIBRARIES; the alias redirects the walk.
      if(NOT _resolved IN_LIST _visited)
        list(APPEND _pending "${_resolved}")
        list(APPEND _pending_kinds iface)
      endif()
      continue()
    endif()

    if(TARGET "${_current}")
      get_target_property(_imported "${_current}" IMPORTED)
      if(_imported)
        # Imported targets have their own usage requirements; a forbidden module can hide
        # one hop away (Foo -> Qt6::Gui) even when Foo's name looks harmless.
        get_target_property(_edges "${_current}" INTERFACE_LINK_LIBRARIES)
      elseif("${_current}" STREQUAL "${target}")
        get_target_property(_edges "${_current}" LINK_LIBRARIES)
      else()
        get_target_property(_edges "${_current}" INTERFACE_LINK_LIBRARIES)
      endif()
      if(_edges)
        # A first-party target that names a GUI framework is a violation regardless of what
        # its consumer looks like; an imported target's usage requirements are the vendor's.
        if(NOT _imported AND _forbid_gui_frameworks)
          list(LENGTH _edges _edge_count)
          set(_edge_index 0)
          while(_edge_index LESS _edge_count)
            list(GET _edges ${_edge_index} _edge)
            # A private framework link on a static library arrives as
            # $<LINK_ONLY:-framework AppKit>; unwrap it before matching, or it slips past.
            while(_edge MATCHES "^\\$<LINK_ONLY:(.*)>$")
              set(_edge "${CMAKE_MATCH_1}")
            endwhile()
            set(_framework_name "")
            if(_edge STREQUAL "-framework")
              math(EXPR _next "${_edge_index} + 1")
              if(_next LESS _edge_count)
                list(GET _edges ${_next} _framework_name)
                math(EXPR _edge_index "${_edge_index} + 1")
              endif()
            elseif(_edge MATCHES "^-framework[ \t]+(.+)$")
              set(_framework_name "${CMAKE_MATCH_1}")
            endif()
            if(_framework_name IN_LIST _TIDE_GUI_FRAMEWORKS)
              message(FATAL_ERROR
                "Link purity violated (01 §2): '${_current}' links the '${_framework_name}' "
                "framework, which is forbidden in the graph of '${target}'.")
            endif()
            math(EXPR _edge_index "${_edge_index} + 1")
          endwhile()
        endif()

        set(_child_kind iface)
        if("${_current}" STREQUAL "${target}" AND NOT _imported)
          set(_child_kind own)
        endif()
        foreach(_edge IN LISTS _edges)
          list(APPEND _pending "${_edge}")
          list(APPEND _pending_kinds "${_child_kind}")
        endforeach()
      endif()
    endif()
  endwhile()
endfunction()
