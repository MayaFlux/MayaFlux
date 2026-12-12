include_guard(GLOBAL)

# Writes a module definition file exporting, from a library linked against the
# static MSVC runtime, the parts of the runtime that no DLL exports.
#
# Code built with /MD takes those from the static members of msvcprt.lib and
# msvcrt.lib. The JIT only searches loaded modules, so without these exports
# evaluated code fails to link on anything that needs them. The set is computed
# from the installed toolset: public symbols of those two libraries that are not
# imports, that the static runtime also defines, excluding program start-up
# objects, entry points and literal constants. Each is PRIVATE, so it stays out
# of the import library and nothing that links the DLL takes its runtime from it.
# operator new and delete are left out: this DLL's allocate from a private heap,
# so the interpreter binds its own to the process heap.
function(mayaflux_write_jit_crt_exports output builtins)
    get_filename_component(_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    get_filename_component(_root "${_bin}/../../.." ABSOLUTE)
    set(_lib "${_root}/lib/x64")
    find_program(MAYAFLUX_DUMPBIN dumpbin HINTS "${_bin}" REQUIRED)

    function(_public_symbols library result)
        execute_process(
            COMMAND "${MAYAFLUX_DUMPBIN}" /nologo /archivemembers /linkermember:1 "${library}"
            OUTPUT_VARIABLE _dump
            COMMAND_ERROR_IS_FATAL ANY
        )
        string(REGEX MATCHALL "Archive member name at [0-9A-F]+: [^\r\n;]*[\\/](exe_|dll_|_set_invalid_parameter|invalid_parameter|_wopen|_wsopen|_sopen|_open|_freea_s)[^\r\n;]*"
            _startup "${_dump}")
        list(TRANSFORM _startup REPLACE "^Archive member name at ([0-9A-F]+):.*$" "\\1")
        list(JOIN _startup "|" _startup)

        string(FIND "${_dump}" "public symbols" _from)
        string(SUBSTRING "${_dump}" ${_from} -1 _dump)
        string(FIND "${_dump}" "Archive member name at" _to)
        string(SUBSTRING "${_dump}" 0 ${_to} _dump)
        string(REGEX MATCHALL "\n +[0-9A-F]+ [^ \r\n;]+" _lines "${_dump}")
        if(_startup)
            list(FILTER _lines EXCLUDE REGEX "^\n +(${_startup}) ")
        endif()
        list(TRANSFORM _lines REPLACE "^\n +[0-9A-F]+ " "")
        set(${result} "${_lines}" PARENT_SCOPE)
    endfunction()

    _public_symbols("${_lib}/msvcprt.lib" _library)
    _public_symbols("${_lib}/msvcrt.lib" _runtime)

    set(_imports ${_library} ${_runtime})
    list(FILTER _imports INCLUDE REGEX "^__imp_")
    list(TRANSFORM _imports REPLACE "^__imp_" "")

    list(FILTER _runtime INCLUDE REGEX "^(\\?|_Init_thread|__security_|__GSHandlerCheck|__std_)")

    set(_exports ${_library} ${_runtime})
    list(REMOVE_DUPLICATES _exports)
    list(FILTER _exports EXCLUDE REGEX "^(__imp_|__IMPORT|__NULL|\\.|\\?\\?_C@|__real@|__xmm@|__ymm@)|NULL_THUNK|Startup|DllMain|DefaultRawDllMain|^w?main|WinMain")
    list(FILTER _exports EXCLUDE REGEX "^(\\?\\?_[GE]|_RDATA$)")
    list(FILTER _exports EXCLUDE REGEX "^(\\?\\?2|\\?\\?3|\\?\\?_U|\\?\\?_V)@")
    if(_imports)
        list(REMOVE_ITEM _exports ${_imports})
    endif()

    set(_static "")
    foreach(_name IN ITEMS libcpmt libcmt libvcruntime)
        _public_symbols("${_lib}/${_name}.lib" _symbols)
        list(APPEND _static ${_symbols})
    endforeach()

    _public_symbols("${builtins}" _compiler)
    list(FILTER _compiler INCLUDE REGEX "^__(emutls_get_address|u?divti3|u?modti3|multi3|muloti4|float[a-z]*ti[a-z]*|fix[a-z]*ti)$")
    list(APPEND _exports ${_compiler})
    list(APPEND _static ${_compiler})

    set(_body "EXPORTS\n")
    foreach(_symbol IN LISTS _exports)
        if("${_symbol}" IN_LIST _static)
            string(APPEND _body "    ${_symbol} PRIVATE\n")
        endif()
    endforeach()

    set(_current "")
    if(EXISTS "${output}")
        file(READ "${output}" _current)
    endif()
    if(NOT _current STREQUAL _body)
        file(WRITE "${output}" "${_body}")
    endif()
endfunction()
