cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(LIBJXR_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_jxr.c
        ${CMAKE_CURRENT_SOURCE_DIR}/jxr_decode.c
        ${CMAKE_CURRENT_SOURCE_DIR}/jxr_stubs.c
)

# libjxrglue holds the container parser, the pixel-format tables and the format
# converter; libjpegxr is the codec itself. The glue calls into the codec, so it
# has to come first on the link line.
#
# jxrlib asserts on some damaged files, and jxr_decode.c turns that into a
# refused picture with setjmp/longjmp. With SUPPORT_LONGJMP=wasm, when
# compiling as when linking, and the two objects of libruntime.a that implement
# it, all of it stays in the module: the solvers export nothing for it.
# -Bsymbolic keeps the module on its own symbols when the solver has some of
# the same name.
SET(LIBJXR_LIBS
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libjxrglue.a
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libjpegxr.a
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libruntime.a
)

SET(LIBJXR_INC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/jxr_decode.c PROPERTIES COMPILE_FLAGS "-sSUPPORT_LONGJMP=wasm")

add_filter(libjxr
        "${LIBJXR_SRC}"
        "${LIBJXR_LIBS}"
        []
        ""
        "${LIBJXR_INC}"
        "-s SUPPORT_LONGJMP=wasm -Wl,-Bsymbolic"
        "1")
