cmake_minimum_required(VERSION 3.14)
project(qz_examples C)

# ISOLATED process model: the C example binaries live in a different directory
# from qzjs-rt, so inject the RT path for setenv
add_compile_definitions(QZ_RT_SERVER_PATH="${CMAKE_BINARY_DIR}/qzjs-rt")

# Add example subdirectories
add_subdirectory(hello)
add_subdirectory(worker)
add_subdirectory(messages)

# ============================================================================
# JS examples — pure-JS samples run via the qzjs CLI, compile-verified at
# build time with qjsc (same bytecode pipeline the polyfill uses). An example
# that fails to compile fails the build; run instructions live in each file's
# header comment.
# ============================================================================
foreach(_ex_js IN ITEMS
        httpserver/server.js
        stream-pipeline/pipeline.js
        fetch-proxy/main.js
        grpc-hello/grpc-hello.js
        worker-orchestrate/orchestrate.js
        wasm/wasm.js
        crypto/crypto.js
        timers/timers.js
        fs/fs.js
        broadcast/broadcast.js
        websocket/websocket.js)
    get_filename_component(_ex_name "${_ex_js}" NAME_WE)
    set(_ex_bc "${CMAKE_CURRENT_BINARY_DIR}/${_ex_name}.qjsc.c")
    add_custom_command(
        OUTPUT "${_ex_bc}"
        COMMAND qjsc -e -o "${_ex_bc}"
                "${CMAKE_CURRENT_SOURCE_DIR}/${_ex_js}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${_ex_js}"
        COMMENT "qjsc compile-check: examples/${_ex_js}"
        VERBATIM
    )
    add_custom_target(example_${_ex_name} DEPENDS "${_ex_bc}")
    list(APPEND _ex_targets example_${_ex_name})
endforeach()
# The qjsc compile check is attached to ALL (the top-level qz_cli is defined
# after add_subdirectory(examples), so add_dependencies on it is impossible
# here); this dependency brings the qjsc compiler up first.
add_custom_target(examples_js_compile_check ALL DEPENDS ${_ex_targets})
add_dependencies(examples_js_compile_check qjsc)
