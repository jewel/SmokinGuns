# Emscripten specific settings: the browser client, see code/web/README.md

if(NOT EMSCRIPTEN)
    return()
endif()

set(CMAKE_EXECUTABLE_SUFFIX ".js")

# Disable options that don't make sense for emscripten
set(BUILD_SERVER OFF CACHE INTERNAL "")
set(BUILD_RENDERER_GL1 OFF CACHE INTERNAL "")
set(USE_RENDERER_DLOPEN OFF CACHE INTERNAL "")
set(USE_OPENAL OFF CACHE INTERNAL "")
set(USE_OPENAL_DLOPEN OFF CACHE INTERNAL "")
set(USE_MUMBLE OFF CACHE INTERNAL "")
set(BUILD_GAME_LIBRARIES OFF CACHE INTERNAL "")
set(BUILD_GAME_QVMS OFF CACHE INTERNAL "")
set(USE_HTTP OFF CACHE INTERNAL "")

# Disable LTO since the libraries Emscripten provides aren't LTO enabled
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION FALSE)

# Errors longjmp out of anything; the default way of doing that goes through
# JavaScript, and the engine can't be suspended with JavaScript on its stack
add_compile_options(-sSUPPORT_LONGJMP=wasm)

list(APPEND CLIENT_PLATFORM_SOURCES
    ${SOURCE_DIR}/web/web_input.c
    ${SOURCE_DIR}/web/web_net.c
    ${SOURCE_DIR}/web/web_sys.c)

list(APPEND CLIENT_LINK_OPTIONS
    -sSUPPORT_LONGJMP=wasm
    -sJSPI
    -sINITIAL_MEMORY=512MB
    -sSTACK_SIZE=5MB
    -sMIN_WEBGL_VERSION=2
    -sMAX_WEBGL_VERSION=2
    -sENVIRONMENT=web
    -sEXPORTED_RUNTIME_METHODS=FS,ccall
    -sEXIT_RUNTIME=1
    -sEXPORT_ES6
    -sMODULARIZE
)
