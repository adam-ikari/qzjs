#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/*
 * qzc — qzjs bytecode and TypeScript compiler.
 *
 * JS input keeps the historical qz_compile -> bytecode path. TS input runs the
 * embedded JS compiler driver in an embedded qzvm realm, merges the emitted wasm
 * with the no-WASI qzjs guest, appends qzc.meta, and writes only JS + wasm.
 */
#include <qzjs/qzjs.h>
#include <cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern const uint8_t qzc_driver_js[];
extern const size_t qzc_driver_js_len;
extern const uint8_t qzc_guest_wasm[];
extern const size_t qzc_guest_wasm_len;
#ifdef QZ_QZC_KERNEL
extern const uint8_t qzc_driver_bc[];
extern const size_t qzc_driver_bc_len;
extern const uint8_t qzc_encoder_kernel_wasm[];
extern const size_t qzc_encoder_kernel_wasm_len;
extern const uint8_t qzc_encoder_kernel_aot[];
extern const size_t qzc_encoder_kernel_aot_len;
#endif

#ifndef QZC_WASM_MERGE
#define QZC_WASM_MERGE "wasm-merge"
#endif

static long long qzc_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void usage(FILE *out) {
    fprintf(out,
        "Usage: qzc <input> [-o <output>] [--wasm | --bytecode] [--module-name <name>] [--module-version <version>]\n"
        "\n"
        "Without a mode flag, .ts input produces JS+wasm and other input produces bytecode.\n"
        "  --wasm      compile to <out-prefix>.js + <out-prefix>.wasm (any input; JS must be valid TS)\n"
        "  --bytecode  compile to qzjs bytecode for 'qzjs --bytecode <out.bc>' (TS is type-stripped first)\n"
        "  -h, --help  show this help\n"
        "\n"
        "JS input produces qzjs bytecode for 'qzjs --bytecode <out.bc>'.\n"
        "TS input produces exactly <out-prefix>.js and <out-prefix>.wasm.\n"
        "The wasm embeds the application, qzjs VM and qzc.meta. Run the JS\n"
        "loader with qzjs from the output directory. Bytecode is bound to this\n"
        "exact qzjs build; distribute source and compile at deploy time.\n");
}

static int has_suffix(const char *value, const char *suffix) {
    size_t n = strlen(value), m = strlen(suffix);
    return n >= m && !strcmp(value + n - m, suffix);
}

static char *output_prefix(const char *input, const char *output) {
    const char *base = output ? output : input;
    size_t len = strlen(base);
    if (has_suffix(base, ".wasm")) len -= 5;
    else if (has_suffix(base, ".js")) len -= 3;
    else if (!output && has_suffix(base, ".ts")) len -= 3;
    char *prefix = malloc(len + 1);
    if (!prefix) return NULL;
    memcpy(prefix, base, len);
    prefix[len] = 0;
    return prefix;
}

static char *json_string(const char *value) {
    cJSON *json = cJSON_CreateString(value);
    if (!json) return NULL;
    char *out = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    return out;
}

static int write_all(int fd, const void *data, size_t len) {
    const uint8_t *p = data;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int write_file(const char *path, const void *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return -1;
    int rc = write_all(fd, data, len);
    int saved = errno;
    if (close(fd) != 0 && rc == 0) { rc = -1; saved = errno; }
    errno = saved;
    return rc;
}

static int read_file(const char *path, uint8_t **out, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long size = ftell(f);
    if (size < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return -1; }
    uint8_t *data = malloc(size ? (size_t)size : 1);
    if (!data) { fclose(f); errno = ENOMEM; return -1; }
    if (fread(data, 1, (size_t)size, f) != (size_t)size) {
        free(data); fclose(f); return -1;
    }
    fclose(f);
    *out = data;
    *out_len = (size_t)size;
    return 0;
}

static int temp_file(char path[PATH_MAX]) {
    strcpy(path, "/tmp/qzc-XXXXXX");
    int fd = mkstemp(path);
    if (fd < 0) return -1;
    close(fd);
    return 0;
}

static int mkdir_parents(const char *path) {
    char dir[PATH_MAX];
    size_t len = strlen(path);
    if (len >= sizeof dir) { errno = ENAMETOOLONG; return -1; }
    memcpy(dir, path, len + 1);
    for (char *p = dir + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(dir, 0777) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    return 0;
}

static int temp_output(const char *path, const void *data, size_t len, char tmp[PATH_MAX]) {
    snprintf(tmp, PATH_MAX, "%s.tmp.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) return -1;
    /* mkstemp creates 0600; generated source/artifacts should honor umask
     * like a normal compiler output. */
    mode_t mask = umask(0);
    umask(mask);
    int rc = 0;
    if (fchmod(fd, 0666 & ~mask) != 0) rc = -1;
    int saved = errno;
    if (rc == 0) {
        rc = write_all(fd, data, len);
        saved = errno;
    }
    if (close(fd) != 0 && rc == 0) { rc = -1; saved = errno; }
    if (rc != 0) unlink(tmp);
    errno = saved;
    return rc;
}

/* Reserve a same-directory backup for an existing regular output file.
 * Returns 1 when a backup was created, 0 when there is nothing to back up,
 * and -1 on failure. */
static int backup_output(const char *path, char backup[PATH_MAX]) {
    struct stat st;
    backup[0] = 0;
    if (lstat(path, &st) != 0) return errno == ENOENT ? 0 : -1;
    if (S_ISDIR(st.st_mode)) return 0;
    snprintf(backup, PATH_MAX, "%s.bak.XXXXXX", path);
    int fd = mkstemp(backup);
    if (fd < 0) return -1;
    close(fd);
    if (unlink(backup) != 0) return -1;
    if (rename(path, backup) != 0) { backup[0] = 0; return -1; }
    return 1;
}

static void restore_output(const char *path, char backup[PATH_MAX]) {
    if (!backup[0]) return;
    unlink(path);
    if (rename(backup, path) != 0) {
        fprintf(stderr, "qzc: cannot restore '%s': %s\n", path, strerror(errno));
    }
    backup[0] = 0;
}

static int base64_value(char c) {
    const char *alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const char *found = strchr(alphabet, c);
    return found ? (int)(found - alphabet) : -1;
}

static int base64_decode(const char *text, uint8_t **out, size_t *out_len) {
    size_t len = strlen(text);
    if (!len || len % 4) return -1;
    uint8_t *data = malloc(len / 4 * 3 + 1);
    if (!data) return -1;
    size_t at = 0;
    for (size_t i = 0; i < len; i += 4) {
        int a = text[i] == '=' ? 0 : base64_value(text[i]);
        int b = text[i + 1] == '=' ? 0 : base64_value(text[i + 1]);
        int c = text[i + 2] == '=' ? 0 : base64_value(text[i + 2]);
        int d = text[i + 3] == '=' ? 0 : base64_value(text[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0) { free(data); return -1; }
        uint32_t n = ((uint32_t)a << 18) | ((uint32_t)b << 12) | ((uint32_t)c << 6) | (uint32_t)d;
        data[at++] = (uint8_t)(n >> 16);
        if (text[i + 2] != '=') data[at++] = (uint8_t)(n >> 8);
        if (text[i + 3] != '=') data[at++] = (uint8_t)n;
    }
    *out = data;
    *out_len = at;
    return 0;
}

static char *base64_encode(const uint8_t *data, size_t len) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t cap = (len + 2) / 3 * 4;
    char *out = malloc(cap + 1);
    if (!out) return NULL;
    size_t at = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t a = data[i];
        uint32_t b = i + 1 < len ? data[i + 1] : 0;
        uint32_t c = i + 2 < len ? data[i + 2] : 0;
        uint32_t n = (a << 16) | (b << 8) | c;
        out[at++] = alphabet[(n >> 18) & 63];
        out[at++] = alphabet[(n >> 12) & 63];
        out[at++] = i + 1 < len ? alphabet[(n >> 6) & 63] : '=';
        out[at++] = i + 2 < len ? alphabet[n & 63] : '=';
    }
    out[at] = 0;
    return out;
}

static uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    static const uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2,
    };
    uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    uint64_t bits = (uint64_t)len * 8;
    size_t full = len / 64;
    for (size_t block = 0; block < full; block++) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++) {
            const uint8_t *p = data + block * 64 + i * 4;
            w[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
        }
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr32(w[i-15],7) ^ rotr32(w[i-15],18) ^ (w[i-15] >> 3);
            uint32_t s1 = rotr32(w[i-2],17) ^ rotr32(w[i-2],19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t s1=rotr32(e,6)^rotr32(e,11)^rotr32(e,25), ch=(e&f)^(~e&g);
            uint32_t t1=hh+s1+ch+k[i]+w[i];
            uint32_t s0=rotr32(a,2)^rotr32(a,13)^rotr32(a,22), maj=(a&b)^(a&c)^(b&c);
            uint32_t t2=s0+maj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }
    uint8_t tail[128] = {0};
    size_t rem = len % 64;
    memcpy(tail, data + full * 64, rem);
    tail[rem] = 0x80;
    size_t padded = rem < 56 ? 64 : 128;
    for (int i = 0; i < 8; i++) tail[padded - 1 - i] = (uint8_t)(bits >> (i * 8));
    for (size_t off = 0; off < padded; off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++) {
            const uint8_t *p = tail + off + i * 4;
            w[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
        }
        for (int i = 16; i < 64; i++) {
            uint32_t s0=rotr32(w[i-15],7)^rotr32(w[i-15],18)^(w[i-15]>>3);
            uint32_t s1=rotr32(w[i-2],17)^rotr32(w[i-2],19)^(w[i-2]>>10);
            w[i]=w[i-16]+s0+w[i-7]+s1;
        }
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i=0;i<64;i++) {
            uint32_t s1=rotr32(e,6)^rotr32(e,11)^rotr32(e,25), ch=(e&f)^(~e&g);
            uint32_t t1=hh+s1+ch+k[i]+w[i];
            uint32_t s0=rotr32(a,2)^rotr32(a,13)^rotr32(a,22), maj=(a&b)^(a&c)^(b&c);
            uint32_t t2=s0+maj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }
    for (int i = 0; i < 8; i++) {
        out[i*4]=(uint8_t)(h[i]>>24); out[i*4+1]=(uint8_t)(h[i]>>16);
        out[i*4+2]=(uint8_t)(h[i]>>8); out[i*4+3]=(uint8_t)h[i];
    }
}

static size_t put_uleb(uint8_t *out, size_t value) {
    size_t n = 0;
    do {
        uint8_t byte = value & 0x7f;
        value >>= 7;
        if (value) byte |= 0x80;
        out[n++] = byte;
    } while (value);
    return n;
}

static uint8_t *append_meta(const uint8_t *wasm, size_t wasm_len, const char *meta, size_t *out_len) {
    static const char name[] = "qzc.meta";
    size_t meta_len = strlen(meta);
    size_t payload_len = 1 + sizeof(name) - 1 + meta_len;
    size_t section_len = 1 + 10 + payload_len;
    uint8_t *out = malloc(wasm_len + section_len);
    if (!out) return NULL;
    memcpy(out, wasm, wasm_len);
    uint8_t *p = out + wasm_len;
    *p++ = 0;
    p += put_uleb(p, payload_len);
    *p++ = sizeof(name) - 1;
    memcpy(p, name, sizeof(name) - 1);
    p += sizeof(name) - 1;
    memcpy(p, meta, meta_len);
    p += meta_len;
    *out_len = (size_t)(p - out);
    return out;
}

static int is_executable(const char *path) {
    struct stat st;
    return path && access(path, X_OK) == 0 && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static char *find_wasm_merge(void) {
    const char *configured = getenv("WASM_MERGE");
    if (configured && !*configured) configured = NULL;
    if (!configured) configured = QZC_WASM_MERGE;
    if (configured && !*configured) configured = NULL;
    if (!configured) return NULL;
    const char *name = configured;
    if (strchr(configured, '/')) {
        if (is_executable(configured)) return strdup(configured);
        /* A build-time absolute path may not exist after copying qzc to
         * another machine.  Fall back to the basename on PATH. */
        name = strrchr(configured, '/') + 1;
        if (!*name) return NULL;
    } else if (is_executable(configured)) {
        return strdup(configured);
    }
    const char *path = getenv("PATH");
    if (!path) return NULL;
    char *copy = strdup(path);
    if (!copy) return NULL;
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        char candidate[PATH_MAX];
        snprintf(candidate, sizeof candidate, "%s/%s", dir, name);
        if (is_executable(candidate)) { free(copy); return strdup(candidate); }
    }
    free(copy);
    return NULL;
}

static int run_wasm_merge(const char *tool, const char *guest, const char *emitter, const char *output) {
    char errpath[] = "/tmp/qzc-wasm-merge-XXXXXX";
    int errfd = mkstemp(errpath);
    if (errfd < 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(errfd); unlink(errpath); return -1; }
    if (pid == 0) {
        if (dup2(errfd, STDERR_FILENO) < 0) _exit(127);
        if (dup2(errfd, STDOUT_FILENO) < 0) _exit(127);
        close(errfd);
        char *const args[] = {"wasm-merge", (char *)guest, "qz", (char *)emitter, "prod",
                              "--rename-export-conflicts",
                              "--enable-reference-types", "--enable-bulk-memory",
                              "--enable-multivalue", "--enable-sign-ext",
                              "--enable-nontrapping-float-to-int",
                              "-o", (char *)output, NULL};
        execv(tool, args);
        fprintf(stderr, "qzc: execv %s: %s\n", tool, strerror(errno));
        _exit(127);
    }
    close(errfd);
    int status;
    long long timeout_ms = 300000;
    const char *timeout_env = getenv("QZC_MERGE_TIMEOUT_MS");
    if (timeout_env && *timeout_env) {
        char *end = NULL;
        long long parsed = strtoll(timeout_env, &end, 10);
        if (end && *end == '\0' && parsed > 0) timeout_ms = parsed;
    }
    long long deadline = qzc_now_ms() + timeout_ms;
    for (;;) {
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) break;
        if (done < 0 && errno != EINTR) { unlink(errpath); return -1; }
        if (qzc_now_ms() >= deadline) {
            fprintf(stderr, "qzc: wasm-merge timed out after %lldms\n", timeout_ms);
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            unlink(errpath);
            return -1;
        }
        struct timespec pause = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };
        nanosleep(&pause, NULL);
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) { unlink(errpath); return 0; }
    FILE *ef = fopen(errpath, "rb");
    if (ef) {
        char buf[4096];
        size_t n = fread(buf, 1, sizeof buf - 1, ef);
        fclose(ef);
        if (n > 0) {
            buf[n] = '\0';
            fprintf(stderr, "qzc: wasm-merge stderr:\n%s\n", buf);
        }
    }
    if (WIFEXITED(status))
        fprintf(stderr, "qzc: wasm-merge exit=%d tool=%s\n", WEXITSTATUS(status), tool);
    else if (WIFSIGNALED(status))
        fprintf(stderr, "qzc: wasm-merge signal=%d tool=%s\n", WTERMSIG(status), tool);
    unlink(errpath);
    return -1;
}

typedef struct {
    uint8_t *wasm;
    size_t wasm_len;
    char *meta;
    char *loader;
    char *js;          /* --bytecode: type-stripped JS from the transpile driver mode */
} driver_result;

static int read_uleb32(const uint8_t **cursor, const uint8_t *end, uint32_t *value) {
    uint32_t out = 0;
    unsigned shift = 0;
    while (*cursor < end && shift < 35) {
        uint8_t byte = *(*cursor)++;
        out |= (uint32_t)(byte & 0x7f) << shift;
        if (!(byte & 0x80)) { *value = out; return 0; }
        shift += 7;
    }
    return -1;
}

static int guest_table_capacity(const uint8_t *wasm, size_t len, uint32_t *capacity) {
    const uint8_t *p = wasm, *end = wasm + len;
    if (len < 8 || memcmp(p, "\0asm", 4) || p[4] != 1 || p[5] || p[6] || p[7]) return -1;
    p += 8;
    while (p < end) {
        uint8_t id = *p++;
        uint32_t size;
        if (read_uleb32(&p, end, &size) || size > (uint32_t)(end - p)) return -1;
        const uint8_t *section_end = p + size;
        if (id == 4) {
            uint32_t count;
            if (read_uleb32(&p, section_end, &count) || count == 0 || p == section_end || *p++ != 0x70)
                return -1;
            if (p == section_end) return -1;
            uint8_t flags = *p++;
            if (flags & ~1u) return -1;
            if (read_uleb32(&p, section_end, capacity)) return -1;
            if (flags & 1u) {
                uint32_t maximum;
                if (read_uleb32(&p, section_end, &maximum) || maximum < *capacity) return -1;
            }
            return 0;
        }
        p = section_end;
    }
    return -1;
}

#ifdef QZ_QZC_KERNEL
static char *write_temp(const uint8_t *bytes, size_t size) {
    char path[] = "/tmp/qzc-kernel-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return NULL;
    size_t at = 0;
    while (at < size) {
        ssize_t n = write(fd, bytes + at, size - at);
        if (n <= 0) { close(fd); unlink(path); return NULL; }
        at += (size_t)n;
    }
    close(fd);
    return strdup(path);
}
#endif

static int run_driver(const char *input, const char *wasm_name,
                      const char *module_name, const char *module_version,
                      int transpile_only, driver_result *result) {
    uint32_t table_cap = 0;
    if (qzc_guest_wasm_len == 0) {
        fprintf(stderr, "qzc: TypeScript support was not built\n");
        return -1;
    }
    if (guest_table_capacity(qzc_guest_wasm, qzc_guest_wasm_len, &table_cap) != 0) {
        fprintf(stderr, "qzc: cannot read embedded guest table capacity\n");
        return -1;
    }
    char cwd[PATH_MAX], resolved[PATH_MAX];
    if (!getcwd(cwd, sizeof cwd)) return -1;
    if (!realpath(input, resolved)) snprintf(resolved, sizeof resolved, "%s", input);
#ifdef QZ_QZC_KERNEL
    struct stat input_stat;
    long long input_bytes = stat(input, &input_stat) == 0 ? (long long)input_stat.st_size : 0;
#endif
    char *input_json = json_string(resolved);
    char *cwd_json = json_string(cwd);
    char *wasm_json = json_string(wasm_name);
    char *module_json = module_name ? json_string(module_name) : strdup("null");
    char *version_json = module_version ? json_string(module_version) : strdup("null");
#ifdef QZ_QZC_KERNEL
    char *kernel_wasm_path = write_temp(qzc_encoder_kernel_wasm, qzc_encoder_kernel_wasm_len);
    char *kernel_aot_path = write_temp(qzc_encoder_kernel_aot, qzc_encoder_kernel_aot_len);
    char *kernel_wasm_json = kernel_wasm_path ? json_string(kernel_wasm_path) : NULL;
    char *kernel_aot_json = kernel_aot_path ? json_string(kernel_aot_path) : NULL;
    if (!kernel_wasm_json || !kernel_aot_json) {
        free(input_json); free(cwd_json); free(wasm_json);
        free(module_json); free(version_json);
        free(kernel_wasm_json); free(kernel_aot_json);
        if (kernel_wasm_path) { unlink(kernel_wasm_path); free(kernel_wasm_path); }
        if (kernel_aot_path) { unlink(kernel_aot_path); free(kernel_aot_path); }
        return -1;
    }
#endif
    if (!input_json || !cwd_json || !wasm_json || !module_json || !version_json) {
        free(input_json); free(cwd_json); free(wasm_json); free(module_json); free(version_json); return -1;
    }
    size_t args_len = strlen(input_json) + strlen(cwd_json) + strlen(wasm_json) +
                      strlen(module_json) + strlen(version_json) + 640;
#ifdef QZ_QZC_KERNEL
    args_len += strlen(kernel_wasm_json) + strlen(kernel_aot_json) + 160;
#endif
    char *args = malloc(args_len);
    if (!args) {
        free(input_json); free(cwd_json); free(wasm_json); free(module_json); free(version_json);
#ifdef QZ_QZC_KERNEL
        free(kernel_wasm_json); free(kernel_aot_json);
        unlink(kernel_wasm_path); free(kernel_wasm_path);
        unlink(kernel_aot_path); free(kernel_aot_path);
#endif
        return -1;
    }
    snprintf(args, args_len, "globalThis.__qzcCwd=%s;globalThis.__qzcArgv=[%s,%s,%s,%s];globalThis.__qzcTableCap=%u;\n",
             cwd_json, input_json, wasm_json, module_json, version_json, table_cap);
    if (transpile_only)
        snprintf(args + strlen(args), args_len - strlen(args), "globalThis.__qzcTranspileOnly=1;\n");
    if (getenv("QZC_TRACE_TIMING"))
        snprintf(args + strlen(args), args_len - strlen(args), "globalThis.__qzcTraceTiming=1;\n");
#ifdef QZ_QZC_KERNEL
    snprintf(args + strlen(args), args_len - strlen(args),
             "globalThis.__qzcKernelPaths=[%s,%s];globalThis.__qzcKernelInputBytes=%lld;\n",
             kernel_wasm_json, kernel_aot_json, input_bytes);
    if (getenv("QZC_TRACE_KERNEL"))
        snprintf(args + strlen(args), args_len - strlen(args),
                 "globalThis.__qzcTraceKernel=1;\n");
#endif
    free(input_json); free(cwd_json); free(wasm_json); free(module_json); free(version_json);
#ifdef QZ_QZC_KERNEL
    free(kernel_wasm_json); free(kernel_aot_json);
#endif
#ifdef QZ_QZC_KERNEL
    /* driver 已在构建期编成 QuickJS bytecode；运行时只需注入参数脚本，
     * 避免每次启动解析 11MB JS bundle（实测占自举耗时大头）。 */
    size_t script_len = strlen(args) + 1;
#else
    static const char driver_prefix[] = "try {\n";
    static const char driver_suffix[] = "\n} catch (__qzc_init_error) { postMessage({type:'qzc-error',error:String(__qzc_init_error && __qzc_init_error.name || 'Error') + ': ' + String(__qzc_init_error && __qzc_init_error.message || __qzc_init_error) + '\\n' + String(__qzc_init_error && __qzc_init_error.stack || '')}); }\n";
    size_t script_len = strlen(args) + qzc_driver_js_len + sizeof(driver_prefix) - 1 + sizeof(driver_suffix) - 1;
#endif
    char *script = malloc(script_len + 1);
    if (!script) { free(args);
#ifdef QZ_QZC_KERNEL
        unlink(kernel_wasm_path); free(kernel_wasm_path);
        unlink(kernel_aot_path); free(kernel_aot_path);
#endif
        return -1; }
    size_t at = 0;
#ifndef QZ_QZC_KERNEL
    memcpy(script + at, driver_prefix, sizeof(driver_prefix) - 1); at += sizeof(driver_prefix) - 1;
#endif
    memcpy(script + at, args, strlen(args)); at += strlen(args);
#ifndef QZ_QZC_KERNEL
    memcpy(script + at, qzc_driver_js, qzc_driver_js_len); at += qzc_driver_js_len;
    memcpy(script + at, driver_suffix, sizeof(driver_suffix) - 1); at += sizeof(driver_suffix) - 1;
#endif
    script[at] = 0;
    free(args);

    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = script;
#ifdef QZ_QZC_KERNEL
    cfg.initial_bytecode = qzc_driver_bc;
    cfg.initial_bytecode_len = qzc_driver_bc_len;
#endif
#ifdef QZ_WITH_RT_MAIN
    char self[PATH_MAX];
    ssize_t self_len = readlink("/proc/self/exe", self, sizeof self - 1);
    if (self_len > 0) {
        self[self_len] = 0;
        setenv("QZ_RT_SERVER", self, 1);
    }
#endif
    qz_t *rt = qz_create(&cfg);
    free(script);
    if (!rt) { fprintf(stderr, "qzc: cannot create compiler realm\n");
#ifdef QZ_QZC_KERNEL
        unlink(kernel_wasm_path); free(kernel_wasm_path);
        unlink(kernel_aot_path); free(kernel_aot_path);
#endif
        return -1; }

    uint8_t *fields[4] = {0};
    size_t totals[4] = {0}, received[4] = {0};
    int complete = 0;
    int timeout_ms = 300000;
    { const char *te = getenv("QZC_TIMEOUT_MS");
      if (te && *te) {
          char *end = NULL;
          long v = strtol(te, &end, 10);
          if (end != te && *end == '\0' && v > 0 && v <= 3600000) timeout_ms = (int)v;
      } }
    while (!complete) {
        char *message = NULL;
        size_t message_len = 0;
        int rc = qz_recv_message(rt, &message, &message_len, timeout_ms);
        if (rc != 0) {
            fprintf(stderr, "qzc: compiler driver timed out or failed\n");
            goto fail;
        }
        char *json = malloc(message_len + 1);
        if (!json) { qz_free_message(message); goto fail; }
        memcpy(json, message, message_len);
        json[message_len] = 0;
        qz_free_message(message);
        cJSON *root = cJSON_Parse(json);
        free(json);
        if (!root) { fprintf(stderr, "qzc: invalid compiler response\n"); goto fail; }
        cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
        if (cJSON_IsString(type) && !strcmp(type->valuestring, "qzc-error")) {
            cJSON *error = cJSON_GetObjectItemCaseSensitive(root, "error");
            fprintf(stderr, "qzc: compile failed: %s\n", cJSON_IsString(error) ? error->valuestring : "unknown driver error");
            cJSON_Delete(root);
            goto fail;
        }
        if (cJSON_IsString(type) && !strcmp(type->valuestring, "qzc-chunk")) {
            cJSON *field = cJSON_GetObjectItemCaseSensitive(root, "field");
            cJSON *offset = cJSON_GetObjectItemCaseSensitive(root, "offset");
            cJSON *total = cJSON_GetObjectItemCaseSensitive(root, "total");
            cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
            int index = -1;
            if (cJSON_IsString(field)) {
                if (!strcmp(field->valuestring, "wasm")) index = 0;
                else if (!strcmp(field->valuestring, "meta")) index = 1;
                else if (!strcmp(field->valuestring, "loader")) index = 2;
                else if (transpile_only && !strcmp(field->valuestring, "js")) index = 3;
            }
            double offset_value = cJSON_GetNumberValue(offset);
            double total_value = cJSON_GetNumberValue(total);
            if (index < 0 || !cJSON_IsNumber(offset) || !cJSON_IsNumber(total) ||
                !cJSON_IsString(data) || offset_value < 0 || total_value <= 0 ||
                offset_value > (double)SIZE_MAX || total_value > (double)SIZE_MAX ||
                offset_value != (double)(size_t)offset_value ||
                total_value != (double)(size_t)total_value) {
                fprintf(stderr, "qzc: malformed compiler chunk\n");
                cJSON_Delete(root);
                goto fail;
            }
            size_t off = (size_t)offset_value, len = (size_t)total_value;
            if (!fields[index]) {
                fields[index] = malloc(len);
                if (!fields[index]) { cJSON_Delete(root); goto fail; }
                totals[index] = len;
            }
            uint8_t *chunk = NULL;
            size_t chunk_len = 0;
            if (totals[index] != len || off > len ||
                base64_decode(data->valuestring, &chunk, &chunk_len) != 0 ||
                chunk_len > len - off || received[index] != off) {
                free(chunk);
                fprintf(stderr, "qzc: malformed compiler chunk\n");
                cJSON_Delete(root);
                goto fail;
            }
            memcpy(fields[index] + off, chunk, chunk_len);
            free(chunk);
            received[index] += chunk_len;
            cJSON_Delete(root);
            continue;
        }
        if (cJSON_IsString(type) && !strcmp(type->valuestring, "qzc-complete")) {
            if (transpile_only) {
                /* 纯类型声明文件转译后是空串：没有任何 chunk 也算完整。 */
                if (fields[3] && received[3] != totals[3]) {
                    fprintf(stderr, "qzc: incomplete compiler response\n");
                    cJSON_Delete(root);
                    goto fail;
                }
                size_t js_len = fields[3] ? totals[3] : 0;
                result->js = malloc(js_len + 1);
                if (!result->js) { cJSON_Delete(root); goto fail; }
                if (js_len) memcpy(result->js, fields[3], js_len);
                result->js[js_len] = 0;
            } else {
                for (int i = 0; i < 3; i++) {
                    if (!fields[i] || received[i] != totals[i]) {
                        fprintf(stderr, "qzc: incomplete compiler response\n");
                        cJSON_Delete(root);
                        goto fail;
                    }
                }
                result->wasm = fields[0];
                result->wasm_len = totals[0];
                fields[0] = NULL;
                result->meta = malloc(totals[1] + 1);
                result->loader = malloc(totals[2] + 1);
                if (!result->meta || !result->loader) {
                    cJSON_Delete(root);
                    goto fail;
                }
                memcpy(result->meta, fields[1], totals[1]); result->meta[totals[1]] = 0;
                memcpy(result->loader, fields[2], totals[2]); result->loader[totals[2]] = 0;
            }
            cJSON_Delete(root);
            complete = 1;
            continue;
        }
        fprintf(stderr, "qzc: malformed compiler response\n");
        cJSON_Delete(root);
        goto fail;
    }
    qz_destroy(rt);
#ifdef QZ_QZC_KERNEL
    unlink(kernel_wasm_path); free(kernel_wasm_path);
    unlink(kernel_aot_path); free(kernel_aot_path);
#endif
    return 0;

fail:
    qz_destroy(rt);
#ifdef QZ_QZC_KERNEL
    unlink(kernel_wasm_path); free(kernel_wasm_path);
    unlink(kernel_aot_path); free(kernel_aot_path);
#endif
    for (int i = 0; i < 4; i++) free(fields[i]);
    free(result->wasm); free(result->meta); free(result->loader); free(result->js);
    memset(result, 0, sizeof *result);
    return -1;
}

/* Compile one JS boot script from qzc.meta into QuickJS bytecode and replace
 * the source field with a base64 bytecode field. The generated wasm must not
 * carry JS source that the loader would eval at run time. */
static int compile_meta_script(cJSON *meta, const char *src_field,
                               const char *out_field, const char *label) {
    cJSON *src = cJSON_GetObjectItemCaseSensitive(meta, src_field);
    if (!src) return 0;
    if (!cJSON_IsString(src) || !src->valuestring || !src->valuestring[0]) {
        cJSON_DeleteItemFromObjectCaseSensitive(meta, src_field);
        return 0;
    }
    uint8_t *bc = NULL;
    size_t bc_len = 0;
    char *err = NULL;
    int rc = qz_compile(src->valuestring, strlen(src->valuestring), label,
                        &bc, &bc_len, &err);
    if (rc != 0) {
        fprintf(stderr, "qzc: cannot compile %s: %s\n",
                src_field, err ? err : "unknown error");
        free(bc);
        free(err);
        return -1;
    }
    char *encoded = base64_encode(bc, bc_len);
    free(bc);
    free(err);
    if (!encoded) {
        fprintf(stderr, "qzc: out of memory\n");
        return -1;
    }
    cJSON *added = cJSON_CreateString(encoded);
    free(encoded);
    if (!added) {
        fprintf(stderr, "qzc: out of memory\n");
        return -1;
    }
    cJSON_AddItemToObject(meta, out_field, added);
    cJSON_DeleteItemFromObjectCaseSensitive(meta, src_field);
    return 0;
}

/* 两个路径是否指向同一文件：输入已存在，用 realpath；输出可能尚未创建，
 * 对其目录取 realpath 再拼回文件名。解析失败时按不同处理（不阻止编译）。 */
static int same_file_path(const char *existing, const char *candidate) {
    char a[PATH_MAX], b[PATH_MAX], dir[PATH_MAX];
    if (!realpath(existing, a)) return 0;
    const char *slash = strrchr(candidate, '/');
    if (slash) {
        size_t n = (size_t)(slash - candidate);
        if (n >= sizeof dir) return 0;
        if (n == 0) { dir[0] = '/'; dir[1] = 0; }
        else { memcpy(dir, candidate, n); dir[n] = 0; }
        char resolved[PATH_MAX];
        if (!realpath(dir, resolved)) return 0;
        const char *base = slash + 1;
        size_t rl = strlen(resolved), bl = strlen(base);
        if (rl + 1 + bl + 1 > sizeof b) return 0;
        memcpy(b, resolved, rl);
        if (rl && b[rl - 1] != '/') b[rl++] = '/';
        memcpy(b + rl, base, bl + 1);
    } else {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd)) return 0;
        size_t cl = strlen(cwd), nl = strlen(candidate);
        if (cl + nl + 2 > sizeof b) return 0;
        memcpy(b, cwd, cl);
        b[cl] = '/';
        memcpy(b + cl + 1, candidate, nl + 1);
    }
    return !strcmp(a, b);
}

static int compile_ts(const char *input, const char *output,
                      const char *module_name, const char *module_version) {
    char *prefix = output_prefix(input, output);
    if (!prefix) { fprintf(stderr, "qzc: out of memory\n"); return 1; }
    const char *base = strrchr(prefix, '/');
    base = base ? base + 1 : prefix;
    size_t name_len = strlen(base) + 6;
    char *wasm_name = malloc(name_len);
    char *js_path = malloc(strlen(prefix) + 4);
    char *wasm_path = malloc(strlen(prefix) + 6);
    if (!wasm_name || !js_path || !wasm_path) {
        fprintf(stderr, "qzc: out of memory\n");
        free(prefix); free(wasm_name); free(js_path); free(wasm_path);
        return 1;
    }
    snprintf(wasm_name, name_len, "%s.wasm", base);
    sprintf(js_path, "%s.js", prefix);
    sprintf(wasm_path, "%s.wasm", prefix);
    if (same_file_path(input, js_path)) {
        fprintf(stderr, "qzc: output '%s' would overwrite the input; use a different -o prefix\n", js_path);
        free(prefix); free(wasm_name); free(js_path); free(wasm_path);
        return 1;
    }

    driver_result result = {0};
    char emitter_path[PATH_MAX] = {0}, guest_path[PATH_MAX] = {0}, merged_path[PATH_MAX] = {0};
    char js_tmp[PATH_MAX] = {0}, wasm_tmp[PATH_MAX] = {0};
    char js_backup[PATH_MAX] = {0}, wasm_backup[PATH_MAX] = {0};
    char *merge = NULL, *meta_json = NULL, *meta_placeholder = NULL;
    uint8_t *merged = NULL, *hash_wasm = NULL, *final_wasm = NULL;
    size_t merged_len = 0, hash_len = 0, final_len = 0;
    int rc = 1, wasm_committed = 0;
    const int trace_timing = getenv("QZC_TRACE_TIMING") != NULL;
    const long long t_start = qzc_now_ms();

    if (mkdir_parents(js_path) != 0) {
        fprintf(stderr, "qzc: cannot create output directory: %s\n", strerror(errno));
        goto cleanup;
    }
    if (run_driver(input, wasm_name, module_name, module_version, 0, &result) != 0) goto cleanup;
    const long long t_driver = qzc_now_ms();
    if (trace_timing) fprintf(stderr, "qzc timing: realm+driver=%lldms\n", t_driver - t_start);
    if (temp_file(emitter_path) != 0 || temp_file(guest_path) != 0 || temp_file(merged_path) != 0) {
        fprintf(stderr, "qzc: cannot create temporary files: %s\n", strerror(errno));
        goto cleanup;
    }
    if (write_file(emitter_path, result.wasm, result.wasm_len) != 0 ||
        write_file(guest_path, qzc_guest_wasm, qzc_guest_wasm_len) != 0) {
        fprintf(stderr, "qzc: cannot write temporary wasm: %s\n", strerror(errno));
        goto cleanup;
    }
    merge = find_wasm_merge();
    if (!merge) {
        fprintf(stderr, "qzc: wasm-merge not found; set WASM_MERGE or install Binaryen\n");
        goto cleanup;
    }
    if (run_wasm_merge(merge, guest_path, emitter_path, merged_path) != 0) {
        fprintf(stderr, "qzc: wasm-merge failed\n");
        goto cleanup;
    }
    const long long t_merge = qzc_now_ms();
    if (trace_timing) fprintf(stderr, "qzc timing: merge=%lldms\n", t_merge - t_driver);
    if (read_file(merged_path, &merged, &merged_len) != 0) {
        fprintf(stderr, "qzc: cannot read merged wasm: %s\n", strerror(errno));
        goto cleanup;
    }
    cJSON *meta = cJSON_Parse(result.meta);
    if (!meta) { fprintf(stderr, "qzc: invalid qzc.meta\n"); goto cleanup; }
    if (compile_meta_script(meta, "interpBoot", "interpBc", "<qzc-interp>") != 0 ||
        compile_meta_script(meta, "entryBoot", "entryBc", "<qzc-entry>") != 0) {
        cJSON_Delete(meta);
        goto cleanup;
    }
    cJSON *hash = cJSON_GetObjectItemCaseSensitive(meta, "contentHash");
    if (hash && !cJSON_IsString(hash)) {
        cJSON_DeleteItemFromObjectCaseSensitive(meta, "contentHash");
        hash = NULL;
    }
    char zero_hash[65];
    memset(zero_hash, '0', 64);
    zero_hash[64] = 0;
    if (hash) cJSON_SetValuestring(hash, zero_hash);
    else cJSON_AddStringToObject(meta, "contentHash", zero_hash);
    meta_placeholder = cJSON_PrintUnformatted(meta);
    if (!meta_placeholder) {
        cJSON_Delete(meta);
        fprintf(stderr, "qzc: cannot serialize qzc.meta\n");
        goto cleanup;
    }
    hash_wasm = append_meta(merged, merged_len, meta_placeholder, &hash_len);
    free(meta_placeholder);
    meta_placeholder = NULL;
    if (!hash_wasm) {
        cJSON_Delete(meta);
        fprintf(stderr, "qzc: out of memory\n");
        goto cleanup;
    }
    uint8_t digest[32];
    sha256(hash_wasm, hash_len, digest);
    char hex[65];
    for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", digest[i]);
    if (hash) cJSON_SetValuestring(hash, hex);
    else cJSON_AddStringToObject(meta, "contentHash", hex);
    meta_json = cJSON_PrintUnformatted(meta);
    cJSON_Delete(meta);
    if (!meta_json) { fprintf(stderr, "qzc: cannot serialize qzc.meta\n"); goto cleanup; }
    final_wasm = append_meta(merged, merged_len, meta_json, &final_len);
    if (!final_wasm) { fprintf(stderr, "qzc: out of memory\n"); goto cleanup; }
    free(hash_wasm);
    hash_wasm = NULL;

    if (temp_output(js_path, result.loader, strlen(result.loader), js_tmp) != 0) {
        fprintf(stderr, "qzc: cannot write output: %s\n", strerror(errno));
        goto cleanup;
    }
    if (temp_output(wasm_path, final_wasm, final_len, wasm_tmp) != 0) {
        fprintf(stderr, "qzc: cannot write output: %s\n", strerror(errno));
        goto cleanup;
    }
    if (backup_output(js_path, js_backup) < 0 ||
        backup_output(wasm_path, wasm_backup) < 0) {
        fprintf(stderr, "qzc: cannot back up output: %s\n", strerror(errno));
        goto cleanup;
    }
    if (rename(wasm_tmp, wasm_path) != 0) {
        fprintf(stderr, "qzc: cannot commit output: %s\n", strerror(errno));
        goto cleanup;
    }
    wasm_committed = 1;
    if (rename(js_tmp, js_path) != 0) {
        fprintf(stderr, "qzc: cannot commit output: %s\n", strerror(errno));
        goto cleanup;
    }
    /* Both renames succeeded.  The pair is still not atomic across a crash,
     * but a failure in this function no longer destroys the previous pair. */
    unlink(js_backup); js_backup[0] = 0;
    unlink(wasm_backup); wasm_backup[0] = 0;
    printf("%s\n%s\n", js_path, wasm_path);
    if (trace_timing) fprintf(stderr, "qzc timing: package=%lldms total=%lldms\n",
                              qzc_now_ms() - t_merge, qzc_now_ms() - t_start);
    rc = 0;

cleanup:
    if (rc != 0) {
        if (wasm_committed) { unlink(wasm_path); wasm_committed = 0; }
        restore_output(js_path, js_backup);
        restore_output(wasm_path, wasm_backup);
    } else {
        unlink(js_backup);
        unlink(wasm_backup);
    }
    if (emitter_path[0]) unlink(emitter_path);
    if (guest_path[0]) unlink(guest_path);
    if (merged_path[0]) unlink(merged_path);
    if (js_tmp[0]) unlink(js_tmp);
    if (wasm_tmp[0]) unlink(wasm_tmp);
    free(merge); free(meta_json); free(meta_placeholder); free(merged);
    free(hash_wasm); free(final_wasm);
    free(result.wasm); free(result.meta); free(result.loader); free(result.js);
    free(prefix); free(wasm_name); free(js_path); free(wasm_path);
    return rc;
}

static int compile_js(const char *in_path, const char *out_path) {
    FILE *f = fopen(in_path, "rb");
    if (!f) { fprintf(stderr, "qzc: cannot open '%s'\n", in_path); return 1; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 1; }
    long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return 1; }
    char *src = malloc(sz ? (size_t)sz : 1);
    if (!src) { fprintf(stderr, "qzc: out of memory\n"); fclose(f); return 1; }
    if (fread(src, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "qzc: read error '%s'\n", in_path);
        fclose(f); free(src); return 1;
    }
    fclose(f);
    char *err = NULL;
    uint8_t *bc = NULL;
    size_t bc_len = 0;
    int rc = qz_compile(src, (size_t)sz, in_path, &bc, &bc_len, &err);
    free(src);
    if (rc != 0) {
        fprintf(stderr, "qzc: compile failed: %s\n", err ? err : "?");
        free(err);
        return 1;
    }
    char defout[strlen(in_path) + 8];
    if (!out_path) {
        snprintf(defout, sizeof defout, "%s.bc", in_path);
        out_path = defout;
    }
    FILE *o = fopen(out_path, "wb");
    if (!o) { fprintf(stderr, "qzc: cannot write '%s'\n", out_path); free(bc); return 1; }
    if (fwrite(bc, 1, bc_len, o) != bc_len) {
        fprintf(stderr, "qzc: write error '%s'\n", out_path);
        fclose(o); free(bc); return 1;
    }
    fclose(o);
    free(bc);
    printf("%s\n", out_path);
    return 0;
}

/* --bytecode 的 TS 输入：先用内嵌 driver 擦除类型，再走 qz_compile。 */
static int compile_ts_bytecode(const char *in_path, const char *out_path) {
    driver_result result = {0};
    if (run_driver(in_path, in_path, NULL, NULL, 1, &result) != 0) {
        free(result.js);
        return 1;
    }
    char *err = NULL;
    uint8_t *bc = NULL;
    size_t bc_len = 0;
    int rc = qz_compile(result.js, strlen(result.js), in_path, &bc, &bc_len, &err);
    free(result.js);
    if (rc != 0) {
        fprintf(stderr, "qzc: compile failed: %s\n", err ? err : "?");
        free(err);
        return 1;
    }
    char defout[PATH_MAX];
    if (!out_path) {
        size_t n = strlen(in_path);
        size_t keep = n > 3 && !strcmp(in_path + n - 3, ".ts") ? n - 3 : n;
        snprintf(defout, sizeof defout, "%.*s.bc", (int)keep, in_path);
        out_path = defout;
    }
    FILE *o = fopen(out_path, "wb");
    if (!o) { fprintf(stderr, "qzc: cannot write '%s'\n", out_path); free(bc); return 1; }
    if (fwrite(bc, 1, bc_len, o) != bc_len) {
        fprintf(stderr, "qzc: write error '%s'\n", out_path);
        fclose(o); free(bc); return 1;
    }
    fclose(o);
    free(bc);
    printf("%s\n", out_path);
    return 0;
}

int main(int argc, char **argv) {
#ifdef QZ_WITH_RT_MAIN
    int rt_main_entry(int argc, char **argv);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--qzjs-worker") || !strcmp(argv[i], "--qzjs-rt-server"))
            return rt_main_entry(argc, argv);
    }
#endif
    const char *in_path = NULL;
    const char *out_path = NULL;
    const char *module_name = NULL;
    const char *module_version = NULL;
    int want_wasm = 0, want_bytecode = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(stdout); return 0; }
        if (!strcmp(argv[i], "-o")) {
            if (i + 1 >= argc) { usage(stderr); return 2; }
            out_path = argv[++i];
            continue;
        }
        if (!strcmp(argv[i], "--wasm")) { want_wasm = 1; continue; }
        if (!strcmp(argv[i], "--bytecode")) { want_bytecode = 1; continue; }
        if (!strcmp(argv[i], "--module-name") || !strcmp(argv[i], "--module-version")) {
            if (i + 1 >= argc) { usage(stderr); return 2; }
            if (!strcmp(argv[i], "--module-name")) module_name = argv[i + 1];
            else module_version = argv[i + 1];
            i++;
            continue;
        }
        if (argv[i][0] == '-') { usage(stderr); return 2; }
        if (in_path) { usage(stderr); return 2; }
        in_path = argv[i];
    }
    if (!in_path || (want_wasm && want_bytecode)) { usage(stderr); return 2; }
    if (want_wasm)
        return compile_ts(in_path, out_path, module_name, module_version);
    if (want_bytecode) {
        if (module_name || module_version) { usage(stderr); return 2; }
        if (has_suffix(in_path, ".ts")) return compile_ts_bytecode(in_path, out_path);
        return compile_js(in_path, out_path);
    }
    if (has_suffix(in_path, ".ts"))
        return compile_ts(in_path, out_path, module_name, module_version);
    if (module_name || module_version) { usage(stderr); return 2; }
    return compile_js(in_path, out_path);
}
