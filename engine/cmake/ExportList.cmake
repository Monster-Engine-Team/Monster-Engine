# The names a DLL exports: every function in its objects, as WINDOWS_EXPORT_ALL_SYMBOLS has it, but without the inner templates of
# the standard library. Programs make those for themselves, and with them the list passes the 65535 names that a DLL can hold.
#   cmake -DOBJECTS=<list of object files> -DOUT=<file.def> -P ExportList.cmake
execute_process(COMMAND ${CMAKE_COMMAND} -E __create_def ${OUT}.all ${OBJECTS} COMMAND_ERROR_IS_FATAL ANY)
file(STRINGS ${OUT}.all names)
# A member of _Hash, _Tree and the like, or a function such as _Construct_in_place: names with _ and a capital are the library's.
list(FILTER names EXCLUDE REGEX "^[ \t]*[?]([?]_?[0-9A-Z]|[A-Za-z0-9_]+@)[?][$]_[A-Z]")
list(FILTER names EXCLUDE REGEX "^[ \t]*[?][?][$]_[A-Z]")
list(JOIN names "\n" names)
file(WRITE ${OUT} "${names}\n")
