# Writes the commit that is being built to OUT, a header, when it is not there yet:
#
#   cmake -D SOURCE=<repository> -D OUT=<header> -P BuildStamp.cmake
execute_process(COMMAND git describe --always --abbrev=8 --dirty=+ --exclude=* WORKING_DIRECTORY ${SOURCE}
        OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git log -1 --format=%cs WORKING_DIRECTORY ${SOURCE}
        OUTPUT_VARIABLE day OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if (commit AND day)
    set(stamp "${commit}, ${day}")
else ()
    set(stamp "unknown build")
endif ()
set(text "#define SE_BUILD_STAMP \"${stamp}\"\n")
set(was "")
if (EXISTS ${OUT})
    file(READ ${OUT} was)
endif ()
if (NOT text STREQUAL was)
    file(WRITE ${OUT} "${text}")
endif ()
