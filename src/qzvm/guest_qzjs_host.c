#include <stdint.h>

/* qzc 的 qzjs guest 只通过 qz_host.* 暴露平台能力。wasm32-wasi libc 仍会
 * 引用这些 __wasi_* 符号；linker --wrap 把它们转到下面的 qz_host imports。 */

#define QZ_HOST_IMPORT(name) \
    __attribute__((import_module("qz_host"), import_name(#name)))

QZ_HOST_IMPORT(clock_time_get)
int32_t qz_host_clock_time_get(uint32_t clock_id, uint64_t precision, uint32_t out);
QZ_HOST_IMPORT(fd_close)
int32_t qz_host_fd_close(uint32_t fd);
QZ_HOST_IMPORT(fd_write)
int32_t qz_host_fd_write(uint32_t fd, uint32_t iovs, uint32_t iovs_len, uint32_t nwritten);
QZ_HOST_IMPORT(fd_seek)
int32_t qz_host_fd_seek(uint32_t fd, int64_t offset, uint32_t whence, uint32_t out);
QZ_HOST_IMPORT(fd_fdstat_get)
int32_t qz_host_fd_fdstat_get(uint32_t fd, uint32_t out);

int32_t __wrap___wasi_clock_time_get(uint32_t clock_id, uint64_t precision, uint32_t out)
{
    return qz_host_clock_time_get(clock_id, precision, out);
}

int32_t __wrap___wasi_fd_close(uint32_t fd)
{
    return qz_host_fd_close(fd);
}

int32_t __wrap___wasi_fd_write(uint32_t fd, uint32_t iovs, uint32_t iovs_len, uint32_t nwritten)
{
    return qz_host_fd_write(fd, iovs, iovs_len, nwritten);
}

int32_t __wrap___wasi_fd_seek(uint32_t fd, int64_t offset, uint32_t whence, uint32_t out)
{
    return qz_host_fd_seek(fd, offset, whence, out);
}

int32_t __wrap___wasi_fd_fdstat_get(uint32_t fd, uint32_t out)
{
    return qz_host_fd_fdstat_get(fd, out);
}
