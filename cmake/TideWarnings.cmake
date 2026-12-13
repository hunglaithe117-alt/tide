# First-party warning baseline (T0.2, extended per target in T1.1).
#
# -Wconversion is deliberate: size/count narrowing across sqlite3 (int) and Qt (qsizetype) is
# the most common silent-truncation source in this codebase. Third-party headers are SYSTEM
# includes, so their warnings stay out of the build.

function(tide_enable_warnings target)
  target_compile_options(${target} PRIVATE
    -Wall -Wextra -Wpedantic -Wconversion -Wno-unused-parameter)
endfunction()
