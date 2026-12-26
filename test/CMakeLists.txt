# NOTE: tests run via ctest (see add_test below), NOT as a POST_BUILD step.
# A POST_BUILD test run aborts the entire build on a single test failure,
# blocking unrelated targets (incl. the upper-layer tests) from building.

# ============================================================================
# Google Test targets
# ============================================================================
# googletest is a git submodule (deps/googletest) like the other deps — no
# FetchContent/network download (keeps offline builds reproducible).
set(GOOGLETEST_DIR "${CMAKE_SOURCE_DIR}/deps/googletest" CACHE PATH "Path to the googletest source tree (git submodule)")
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
add_subdirectory(${GOOGLETEST_DIR} ${CMAKE_CURRENT_BINARY_DIR}/googletest)

# mock libuv: fake uv_* API for deterministic offline tests
add_library(mock_libuv STATIC mock_libuv.c)
target_include_directories(mock_libuv PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(mock_libuv pthread)

add_executable(test_mock_uv_gtest test_mock_uv_gtest.cpp)
target_include_directories(test_mock_uv_gtest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(test_mock_uv_gtest mock_libuv GTest::gtest_main pthread)
add_test(NAME test_mock_uv_gtest COMMAND test_mock_uv_gtest)
set_tests_properties(test_mock_uv_gtest PROPERTIES LABELS "offline")

function(add_qz_gtest name)
    add_executable(${name} ${name}.cpp)
    target_include_directories(${name} PRIVATE
        ${PROJECT_SOURCE_DIR}/include
        ${PROJECT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_compile_definitions(${name} PRIVATE QZ_USE_MOCK_LIBUV)
    target_link_libraries(${name} qzjs mock_libuv GTest::gtest_main pthread)
    add_test(NAME ${name} COMMAND ${name})
    if(QZ_POLYFILL_MODE STREQUAL "external")
        set_tests_properties(${name} PROPERTIES
            LABELS "offline"
            ENVIRONMENT "QZ_POLYFILL_FILE=${CMAKE_BINARY_DIR}/generated/polyfill/polyfill_default.polyfill")
    else()
        set_tests_properties(${name} PROPERTIES LABELS "offline")
    endif()
endfunction()

# Core gtest suites
add_qz_gtest(test_context_gtest)
add_qz_gtest(test_suspend_gtest)
target_compile_definitions(test_suspend_gtest PRIVATE TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_qz_gtest(test_qzjs_gtest)
add_qz_gtest(test_control_gtest)          # CTL-0 控制面（进程内基线）
add_qz_gtest(test_ctl_route_gtest)        # CTL-1 信封 CONTROL 树路由
add_qz_gtest(test_multi_instance_gtest)   # M-R1 §13.4 双实例回归
add_qz_gtest(test_worker_gtest)
target_compile_definitions(test_worker_gtest PRIVATE TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_qz_gtest(test_bridge_http_gtest)
# 非流式 HTTP 在途请求销毁回归(c1425f9 只覆盖了流式一半)。
add_qz_gtest(test_http_inflight_teardown_gtest)
# 运行时 CA 信任库（qz_add_ca_pem）。依赖 mbedtls 头 + QZ_WITH_TLS 的
# uv_io_tls_load_host_ca，故只在 TLS 构建下注册。
if(QZ_WITH_TLS)
    add_qz_gtest(test_tls_ca_gtest)
    target_compile_definitions(test_tls_ca_gtest PRIVATE TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
endif()
add_qz_gtest(test_bridge_stream_gtest)
add_qz_gtest(test_fetch_stream_gtest)
add_qz_gtest(test_polyfill_gtest)
add_qz_gtest(test_cache_storage_gtest)
add_qz_gtest(test_crypto_random_gtest)
add_qz_gtest(test_blob_formdata_gtest)
add_qz_gtest(test_console_gtest)
add_qz_gtest(test_polyfill_lazy_gtest)
add_qz_gtest(test_host_messaging_gtest)   # host-messaging 边界直接测试（P2-10）
add_qz_gtest(test_ipc_envelope_gtest)
# 出站邮箱 OOM 可见性（per-rt 钩子 qz_test_mailbox_fault，见 src/msg/msgq.c）：
# 分配失败必须在流上留标记帧，不能静默留洞。
add_qz_gtest(test_mailbox_oom_gtest)
# CONTROL payload 分类（"qzjs" 数字键 = 通道层保留命名空间）：rt_main 分流与
# qz_control 入口拒收共用同一判据，判据本身需直接覆盖。
add_qz_gtest(test_ipc_ctl_gtest)

# 出站邮箱队列的**单元**层：FIFO / 空队列 / has_pending 迁移 / teardown 幂等 /
# 多生产者计数完整性。此前 M-P7 的核心数据结构只被整运行时间接测。
add_qz_gtest(test_queue_gtest)

# 严格模式（safe-run untrusted script）回归：fs 限根（sandbox_root）、相对路径
# 拒绝、默认模式不误伤。判定在 bridge_validate_path（纯 realpath，不依赖 uv），
# 故 mock_libuv 构建下可测——越界路径在建 Promise 前就拒，走不到 uv stub。
add_qz_gtest(test_strict_mode_gtest)
target_compile_definitions(test_strict_mode_gtest PRIVATE TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_qz_gtest(test_context_worker_composition_gtest)   # M-R2 §14.3 组合语义（contexts × workers）
target_compile_definitions(test_context_worker_composition_gtest PRIVATE TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

# CLI end-to-end (test_cli_gtest.cpp): forks the real qzjs executable and
# asserts stdout/stderr/exit code for -e / script / timers / --help /
# --version / unknown-flag / globalThis.arguments. Gated on QZ_BUILD_CLI
# (option declared in the root options block, above add_subdirectory(test)).
# QZ_CLI_BIN is a generate-time genex because qz_cli is defined further down
# the root CMakeLists than this subdirectory is added.
if(QZ_BUILD_CLI)
    add_qz_gtest(test_cli_gtest)
    target_compile_definitions(test_cli_gtest PRIVATE
        QZ_CLI_BIN="$<TARGET_FILE:qz_cli>"
        CLI_SCRIPTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/cli_scripts"
    )
endif()

if(QZ_BUILD_CLI AND QZ_QZC_TS)
    add_test(NAME test_qzc_guest_contract
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_qzc_guest_contract.sh
                $<TARGET_FILE_DIR:qz_qzc>)
    add_test(NAME test_qzc_ts_e2e
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_qzc_ts_e2e.sh
                $<TARGET_FILE_DIR:qz_qzc>)
    add_test(NAME test_qzc_instruction_split
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_qzc_instruction_split.sh
                $<TARGET_FILE_DIR:qz_qzc>)
    add_test(NAME test_qzc_guest_serve_errors
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_qzc_guest_serve_errors.sh
                $<TARGET_FILE_DIR:qz_qzc>)
    add_test(NAME test_aot_stdout_flush
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_aot_stdout_flush.sh
                $<TARGET_FILE_DIR:qz_qzc>)
    add_test(NAME test_encoder_kernel_equivalence
        COMMAND ${CMAKE_COMMAND} -E env NODE_PATH=${CMAKE_SOURCE_DIR}/node_modules
                node ${CMAKE_CURRENT_SOURCE_DIR}/test_encoder_kernel_equivalence.cjs)
    add_test(NAME test_encoder_kernel_aot
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_encoder_kernel_aot.sh
                $<TARGET_FILE_DIR:qz_qzc>)
    add_test(NAME test_encoder_kernel_module
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_encoder_kernel_module.sh
                $<TARGET_FILE_DIR:qz_qzc>)
    set(_qzc_test_env "WAMRC=${WAMRC}")
    if(WASM_MERGE)
        list(APPEND _qzc_test_env "WASM_MERGE=${WASM_MERGE}")
    endif()
    if(QZ_POLYFILL_MODE STREQUAL "external")
        list(APPEND _qzc_test_env
            "QZ_POLYFILL_FILE=${CMAKE_BINARY_DIR}/generated/polyfill/polyfill_default.polyfill")
    endif()
    set_tests_properties(test_qzc_guest_contract test_qzc_ts_e2e test_qzc_instruction_split
        test_qzc_guest_serve_errors test_aot_stdout_flush
        test_encoder_kernel_equivalence test_encoder_kernel_aot test_encoder_kernel_module
        PROPERTIES LABELS "offline" TIMEOUT 600
        ENVIRONMENT "${_qzc_test_env}")
    # qzc 产出可执行 AOT 模块时必须合并 guest 与 emitter wasm（wasm-merge）。
    # 没有 Binaryen 的机器上这些用例本就无法验证，标 SKIP 并给原因，而不是
    # 让 `ctest -L offline` 失败（同 ipc_envelope_fbcheck 的缺依赖惯例）。
    if(NOT WASM_MERGE)
        set_tests_properties(test_qzc_guest_contract test_qzc_ts_e2e
            test_qzc_instruction_split test_qzc_guest_serve_errors
            test_aot_stdout_flush
            test_encoder_kernel_aot test_encoder_kernel_module
            PROPERTIES SKIP_REGULAR_EXPRESSION
            "wasm-merge not found|wasm-merge is required")
        message(STATUS "wasm-merge (Binaryen) missing — qzc AOT tests will be skipped")
    endif()
    # serve_errors 还要真实监听端口：QZ_BUILD_TESTS=ON 的 CLI 是 mock-libuv（网络
    # 被 stub），脚本自检后打印 SKIP 并退出 0。这里把它标成 Skipped 而不是 Passed，
    # 并且覆盖上面缺 wasm-merge 时的单条模式（两种跳过原因都要保留）。
    set_tests_properties(test_qzc_guest_serve_errors PROPERTIES
        SKIP_REGULAR_EXPRESSION
        "mock-libuv build|wasm-merge not found|wasm-merge is required")
endif()

# IPC Envelope wire-format cross-verification (M-P0): the CLI helper is pure
# C99 + ipc_envelope.c (no libuv); the python driver needs the official
# flatbuffers package. Registered only when both are available so stock
# `ctest -L offline` never fails on machines without `pip install flatbuffers`.
# 不能 EXCLUDE_FROM_ALL：CI 干净全量构建（cmake --build --parallel）按
# EXCLUDE 不产出 CLI → fbcheck 测试找不到二进制必挂（本地增量构建残留的
# 旧产物会掩盖此问题，见 test262 runner 同款教训）。纯 C99 极小，全量无害。
add_executable(ipc_envelope_cli ipc_envelope_cli.c
               ../src/ipc/ipc_envelope.c)
target_include_directories(ipc_envelope_cli PRIVATE ${PROJECT_SOURCE_DIR}/src)
find_package(Python3 COMPONENTS Interpreter QUIET)
if(NOT Python3_Interpreter_FOUND)
    find_program(Python3_EXECUTABLE python3)
    if(Python3_EXECUTABLE)
        set(Python3_Interpreter_FOUND TRUE)
    endif()
endif()
if(Python3_Interpreter_FOUND)
    execute_process(COMMAND ${Python3_EXECUTABLE} -c "import flatbuffers"
                    RESULT_VARIABLE _fb_import_rc OUTPUT_QUIET ERROR_QUIET)
    if(NOT _fb_import_rc EQUAL 0)
        # CMake may resolve a venv/alternate python without user site-packages;
        # retry with the PATH python3 before giving up.
        find_program(_fb_py3 python3)
        if(_fb_py3)
            execute_process(COMMAND ${_fb_py3} -c "import flatbuffers"
                            RESULT_VARIABLE _fb_import_rc OUTPUT_QUIET ERROR_QUIET)
            if(_fb_import_rc EQUAL 0)
                set(Python3_EXECUTABLE ${_fb_py3})
            endif()
        endif()
    endif()
    if(_fb_import_rc EQUAL 0)
        add_test(NAME ipc_envelope_fbcheck
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/ipc_envelope_fbcheck.py
                         --cli $<TARGET_FILE:ipc_envelope_cli>)
        set_tests_properties(ipc_envelope_fbcheck PROPERTIES LABELS "offline")
    else()
        message(STATUS "python flatbuffers missing — ipc_envelope_fbcheck skipped")
    endif()
endif()

if(QZ_WITH_CRYPTO_EXT)
    add_qz_gtest(test_crypto_subtle_gtest)
endif()

if(QZ_WITH_WAMR OR QZ_WITH_WASM3)
    add_qz_gtest(test_wasm_streaming_gtest)
    add_qz_gtest(test_wasm_imports_gtest)
endif()

if(QZ_WITH_WAMR)
    add_qz_gtest(test_wasm_aot_gtest)
endif()

if(QZ_WITH_COMPRESS)
    add_qz_gtest(test_compress_gtest)
    add_qz_gtest(test_compress_consistency_gtest)
endif()

if(QZ_WITH_SQLITE)
    add_qz_gtest(test_sqlite_gtest)
endif()

if(QZ_BUILD_DEBUGGER)
    # DAP end-to-end (test_dap_gtest.cpp): forks a child embedding host and
    # drives the DAP client over pipes (initialize/setBreakpoints/stopped/
    # stackTrace/scopes/variables/evaluate/continue). Kept out of "offline" —
    # runs only via `ctest -L dap` (the debugger CI job). 30s timeout so a
    # hung child fails via ctest instead of hanging the job.
    add_qz_gtest(test_dap_gtest)
    set_tests_properties(test_dap_gtest PROPERTIES LABELS "dap" TIMEOUT 30)
endif()

# ============================================================================
# ctest registration — non-gtest targets only (gtest targets register via
# add_test inside add_qz_gtest above)
#
# Tests are labelled so CI can select a subset:
#   LABELS "offline"   — pure local, no network, deterministic (run always)
#   LABELS "network"   — needs outbound HTTP/HTTPS
#   LABELS "benchmark" — perf measurement, not pass/fail
# Run subsets:  ctest -L offline     # CI default
#               ctest -L network     # only when network is available
# ============================================================================

# test262 — uses QuickJS-ng's own run-test262 runner and test262.conf
# to run ECMAScript conformance tests directly against the engine.
#
# Paths are relative to WORKING_DIRECTORY (deps/quickjs-ng), matching the
# runner's convention: test262.conf carries errorfile=test262_errors.txt and
# testdir=test262/test, and both are composed against the config file's
# directory. Absolute paths here would break find_error()'s relative-path
# matching against the error file.
# CI 全量 build 默认不产出 runner——顶层以 QZ_BUILD_TESTS 条件的 ALL 目标
# 显式依赖 run-test262（见 CMakeLists.txt quickjs 段）。
if(EXISTS "${CMAKE_SOURCE_DIR}/deps/quickjs-ng/test262/test")
add_test(NAME test262_quickjs
  COMMAND ${CMAKE_BINARY_DIR}/deps/quickjs-ng/run-test262
    -c test262.conf
    test262/test
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/deps/quickjs-ng)
set_tests_properties(test262_quickjs PROPERTIES LABELS "test262")
else()
message(STATUS "test262 suite not found, skipping test262_quickjs")
endif()

# Node compatibility layer differential tests: each script runs the same cases on
# Node (the oracle) and on qzjs through the layer, then diffs them. They need Node
# and esbuild; without esbuild the script exits 77, which ctest reports as skipped.
find_program(QZ_NODE_EXECUTABLE node)
if(QZ_NODE_EXECUTABLE)
    add_test(NAME test_polyfill_native_precedence
      COMMAND ${QZ_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_polyfill_native_precedence.mjs)
    set_tests_properties(test_polyfill_native_precedence PROPERTIES LABELS "offline")
endif()
# add_subdirectory(test) runs before the CLI target is defined, so guard on the
# option; $<TARGET_FILE:qz_cli> is resolved at generate time, when it exists.
if(QZ_NODE_EXECUTABLE AND QZ_BUILD_CLI)
    set(_node_compat_env "QZJS=$<TARGET_FILE:qz_cli>")
    if(NOT QZ_WITH_CRYPTO_EXT OR NOT QZ_WITH_COMPRESS OR NOT QZ_WITH_TEXTCODEC)
        list(APPEND _node_compat_env "QZ_LEAN=1")
    endif()
    # external polyfill mode: qzjs loads the polyfill from this file at runtime.
    if(QZ_POLYFILL_MODE STREQUAL "external")
        list(APPEND _node_compat_env
            "QZ_POLYFILL_FILE=${CMAKE_BINARY_DIR}/generated/polyfill/polyfill_default.polyfill")
    endif()
    foreach(node_compat_script builtin-parity selftest exit-check)
        add_test(NAME node_compat_${node_compat_script}
          COMMAND ${QZ_NODE_EXECUTABLE} ${PROJECT_SOURCE_DIR}/examples/node-compat/${node_compat_script}.mjs)
        set_tests_properties(node_compat_${node_compat_script} PROPERTIES
            LABELS "offline;node-compat"
            SKIP_RETURN_CODE 77
            ENVIRONMENT "${_node_compat_env}")
    endforeach()
endif()

# AOT differential harness: compiles the TS corpus with the in-tree emitter and
# runs the wasm on Node's WebAssembly (no wamrc needed). Needs Node and the
# typescript package installed in src/qzvm/aot/node_modules.
if(QZ_NODE_EXECUTABLE AND EXISTS "${PROJECT_SOURCE_DIR}/src/qzvm/aot/node_modules/typescript")
    add_test(NAME test_aot
      COMMAND ${QZ_NODE_EXECUTABLE} ${PROJECT_SOURCE_DIR}/src/qzvm/aot/test_aot.js)
    set_tests_properties(test_aot PROPERTIES LABELS "offline;aot")
endif()
