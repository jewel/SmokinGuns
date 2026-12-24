include_guard(GLOBAL)

# Links a game module into the browser client, as WebAssembly code can't load
# more code as it goes without a cost to all of it. The module is kept to itself
# by scripts/wasm-isolate-module.py, and web_sys.c stands in for loading it.

find_package(Python3 REQUIRED COMPONENTS Interpreter)

function(add_web_module NAME DEFINITION)
    set(SCRIPT ${CMAKE_SOURCE_DIR}/scripts/wasm-isolate-module.py)
    set(MODULE_OBJECT ${CMAKE_BINARY_DIR}/web_modules/${NAME}.o)
    file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/web_modules)

    add_library(web_${NAME} OBJECT ${ARGN})
    target_compile_definitions(web_${NAME} PRIVATE ${DEFINITION}
        vmMain=${NAME}_vmMain dllEntry=${NAME}_dllEntry)

    add_custom_command(
        OUTPUT ${MODULE_OBJECT}
        COMMAND ${CMAKE_C_COMPILER} -r -o ${MODULE_OBJECT}.tmp $<TARGET_OBJECTS:web_${NAME}>
        COMMAND ${Python3_EXECUTABLE} ${SCRIPT} ${MODULE_OBJECT}.tmp ${MODULE_OBJECT}
            ${NAME} ${NAME}_vmMain ${NAME}_dllEntry
        DEPENDS $<TARGET_OBJECTS:web_${NAME}> ${SCRIPT}
        COMMENT "Isolating game module ${NAME}"
        COMMAND_EXPAND_LISTS
        VERBATIM)

    set_source_files_properties(${MODULE_OBJECT} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    target_sources(${CLIENT_BINARY} PRIVATE ${MODULE_OBJECT})
endfunction()
