cmake_minimum_required(VERSION 3.18.1)
project(farx-android C)

set(FARX_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../..)

set(FARX_SOURCES
    ${FARX_ROOT}/lexer/lexer.c
    ${FARX_ROOT}/ast/ast.c
    ${FARX_ROOT}/parser/parser.c
    ${FARX_ROOT}/parser/parser_expr.c
    ${FARX_ROOT}/semantic/semantic.c
    ${FARX_ROOT}/semantic/semantic_rest.c
    ${FARX_ROOT}/semantic/types.c
    ${FARX_ROOT}/ir/ir.c
    ${FARX_ROOT}/ir/ir_opt.c
    ${FARX_ROOT}/codegen/codegen.c
    ${FARX_ROOT}/compiler/bytecode.c
    ${FARX_ROOT}/compiler/stdlib_embed.c
    ${FARX_ROOT}/compiler/pipeline.c
    ${FARX_ROOT}/runtime/value.c
    ${FARX_ROOT}/runtime/vm.c
    ${FARX_ROOT}/runtime/natives.c
    ${FARX_ROOT}/runtime/net.c
)

# regenerate the embedded stdlib if python3 is available
find_package(Python3 COMPONENTS Interpreter QUIET)
if (Python3_FOUND)
    add_custom_command(
        OUTPUT ${FARX_ROOT}/compiler/stdlib_embed.c
        COMMAND ${Python3_EXECUTABLE} ${FARX_ROOT}/scripts/embed_stdlib.py
        DEPENDS ${FARX_ROOT}/standard_library/*.fx
        WORKING_DIRECTORY ${FARX_ROOT}
        COMMENT "Embedding the Farx standard library")
endif()

add_library(farx_jni SHARED
    farx_jni.c
    ${FARX_SOURCES})

target_include_directories(farx_jni PRIVATE
    ${FARX_ROOT}
    ${FARX_ROOT}/include)

find_library(log-lib log)
target_link_libraries(farx_jni ${log-lib} m)
