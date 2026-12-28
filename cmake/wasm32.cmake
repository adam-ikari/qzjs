# wasm32-wasi toolchain (in-module guest build, IN_MODULE_DESIGN.md §8)
#
# Usage:
#   cmake -S . -B build-inmod -DQZ_PROFILE=in-module \
#     -DCMAKE_TOOLCHAIN_FILE=cmake/wasm32.cmake
#   cmake --build build-inmod --target qzvm-guest
#
# Choice (§9): wasi-sdk style -- clang -target wasm32-wasi + wasi-libc (freestanding,
# a good fit for guest self-containment), rather than emscripten. The local layout is the
# Debian/Ubuntu wasi-libc package (sysroot=/usr, headers in /usr/include/wasm32-wasi,
# libraries in /usr/lib/wasm32-wasi). If the official wasi-sdk is installed, override with
# -DWASI_SYSROOT=/path/to/wasi-sysroot.

set(CMAKE_SYSTEM_NAME      WASI)
set(CMAKE_SYSTEM_PROCESSOR wasm32)

# Toolchain prefix (wasi-sdk provides wasm32-wasi-clang; Debian wasi-libc uses system clang + -target)
find_program(QZ_WASM32_CLANG NAMES clang)
find_program(QZ_WASM32_AR    NAMES llvm-ar llvm-ar-14 ar)
find_program(QZ_WASM32_RANLIB NAMES llvm-ranlib llvm-ranlib-14 ranlib)

if(NOT QZ_WASM32_CLANG)
    message(FATAL_ERROR "wasm32 toolchain: clang not found. Install wasi-sdk or clang + wasi-libc.")
endif()

# sysroot detection: explicit -DWASI_SYSROOT > wasi-sdk default layout > Debian wasi-libc (/usr)
set(WASI_SYSROOT "" CACHE PATH "WASI sysroot (auto-detected by default)")
if(NOT WASI_SYSROOT)
    foreach(_cand /usr "$ENV{WASI_SDK_PATH}/share/wasi-sysroot")
        if(_cand AND EXISTS "${_cand}/include/wasm32-wasi" AND EXISTS "${_cand}/lib/wasm32-wasi")
            set(WASI_SYSROOT "${_cand}")
            break()
        endif()
    endforeach()
endif()
if(NOT WASI_SYSROOT)
    message(FATAL_ERROR
        "wasm32 toolchain: WASI sysroot not found (must contain include|lib/wasm32-wasi).\n"
        "Install wasi-libc (Debian: apt-get install wasi-libc) or wasi-sdk, "
        "or specify -DWASI_SYSROOT=<path>.")
endif()

set(_qz_wasm32_flags "-target wasm32-wasi --sysroot=${WASI_SYSROOT}")

set(CMAKE_C_COMPILER   "${QZ_WASM32_CLANG}")
set(CMAKE_CXX_COMPILER "${QZ_WASM32_CLANG}")
set(CMAKE_AR           "${QZ_WASM32_AR}")
set(CMAKE_RANLIB       "${QZ_WASM32_RANLIB}")

# freestanding style: do not implicitly link default startup/libraries (the guest is a reactor, driven by the host's exports).
# At link time the target explicitly provides libc + exported symbols (see qzvm-guest link flags).
set(CMAKE_C_FLAGS_INIT   "${_qz_wasm32_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_qz_wasm32_flags}")

# Wasm target executables keep the .wasm suffix (the linked artifact name is set by the target's OUTPUT_NAME).
set(CMAKE_EXECUTABLE_SUFFIX ".wasm")

set(CMAKE_FIND_ROOT_PATH "${WASI_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# freestanding style: do not implicitly link default libraries. Debian's wasi-libc ships no libgcc, and
# the clang driver passes -lgcc to wasm-ld by default → link failure (this code needs no software builtins:
# i64 division etc. are emitted directly as native wasm instructions). So bypass default libraries at link
# time (-nodefaultlibs) and link libc/libm explicitly; startup/entry is up to the target (the guest is a
# reactor: --no-entry + explicit exports).
set(CMAKE_EXE_LINKER_FLAGS_INIT "-nodefaultlibs")
set(CMAKE_C_STANDARD_LIBRARIES   "-lc -lm")
set(CMAKE_CXX_STANDARD_LIBRARIES "-lc -lm")
