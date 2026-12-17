cmake_minimum_required(VERSION 3.14)
project(qz_worker C)

add_executable(qz_worker main.c)
target_link_libraries(qz_worker PRIVATE qz_full)
target_include_directories(qz_worker PRIVATE ${CMAKE_SOURCE_DIR}/include)
# The ISOLATED example #includes <uv.h> (the host injects the loop), so the
# POSIX macro is needed to expose pthread_rwlock_t
target_compile_definitions(qz_worker PRIVATE _POSIX_C_SOURCE=200809L)

# Absolute path to worker.js (used for the file:// URL), injected at compile time
add_compile_definitions(
    QZ_WORKER_SCRIPT="file://${CMAKE_CURRENT_SOURCE_DIR}/worker.js"
)
