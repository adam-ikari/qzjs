/*
 * qzjs Core Runtime (execution model A)
 *
 * Host-side lifecycle: qz_create (blocks until the internal thread / host-side
 * thread is ready) / qz_destroy (ask the main execution body to exit → join) /
 * qz_post_message (thread-safe inbound) / qz_recv_message + qz_message_fd
 * (outbound mailbox consumption) / qz_free.
 * Sovereignty principle (M-P7): the library calls no host code -- outbound
 * messages go into a per-rt FIFO mailbox, and the host picks the thread and timing
 * to consume them.
 *
 * qzjs-thread-side internal functions (called by thread.c): qz_runtime_init builds
 * the JSRuntime + main context (polyfill injection / extension init / DAP attach);
 * qz_eval_internal evals on the active context; qz_thread_teardown reclaims
 * (drain jobs → destroy contexts → JS_FreeRuntime → close the loop).
 */

#include "base/qz_rt.h"
#include "ipc/ipc_process.h"   /* QZ_IPC_CTL_GC_MSG: the cross-process form of qz_gc under ISOLATED */
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <poll.h>
#include <unistd.h>
#include <errno.h>
#ifdef __linux__
#include <sys/eventfd.h>
#endif

/* Mailbox wakeup fd = eventfd(0, EFD_NONBLOCK|EFD_CLOEXEC) (Linux-only, and
 * CI's platform is Linux). Creation failure / non-Linux → return -1, and the host
 * degrades to pure polling semantics (recv's `out_efd < 0` branch already exists,
 * and the CLI/examples all handle fd<0). Never fall back to a pipe here: pipe
 * read and write ends have different numbers, so msgq.c's write to out_efd writes
 * to the read end and does nothing at all, leaving the host with a "wakeup fd"
 * that is never readable -- polling per the three-step protocol would hang
 * forever with no diagnostic. Returning -1 degrades but stays correct; a fake fd
 * hangs (§5.3 no silent degradation). */
#ifdef __linux__
#define QZ_HAS_EVENTFD 1
#endif

static int qz_efd_create(void)
{
#ifdef QZ_HAS_EVENTFD
    return eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
#else
    return -1;
#endif
}

#ifdef QZ_DEBUG_SUPPORT
#include "qzjs/qz_debug_dap.h"
#endif

#ifndef QZ_USE_MOCK_LIBUV
#include "ipc/ipc_process.h"
#endif

/* ================================================================
 * Host-side API
 * ================================================================ */

/* Read a whole file into a malloc'd buffer (NUL-terminated). Returns NULL on failure. */
static char *qz_read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    if (out_len) *out_len = rd;
    return buf;
}

/* Mailbox reclamation: drain unconsumed nodes + close the wakeup fd (idempotent,
 * shared by both role paths). */
void qz_mailbox_teardown(qz_t *rt)
{
    qz_msg_t *m;
    while ((m = qz_out_pop(rt)) != NULL) {}
    if (rt->mq_out.head != &rt->mq_out.stub) qz_msg_free(rt->mq_out.head);
    /* Return to the post-init state (head=tail=stub and stub.q.next=NULL) -- the
     * drain loop only advanced head to the tail node while stub.q.next still points
     * at the chain's first node, which was freed on the second pop already. Without
     * this reset it is a dangling pointer, and a second teardown or any recheck
     * would touch freed memory. Idempotence comes from resetting state, not from
     * counting calls. */
    qz_out_mq_init(rt);
    if (rt->out_efd >= 0) { close(rt->out_efd); rt->out_efd = -1; }
}

uint32_t qz_abi_version(void)
{
    return QZ_ABI_VERSION;
}
void qz_config_init(qz_config_t *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof *cfg);
    cfg->struct_size = (uint32_t)sizeof *cfg;
    cfg->abi_version = QZ_ABI_VERSION;
}

void qz_config_set_strict(qz_config_t *cfg, int strict_mode)
{
    if (cfg) cfg->strict_mode = strict_mode ? 1 : 0;
}

void qz_config_set_sandbox_root(qz_config_t *cfg, const char *root)
{
    if (cfg) cfg->sandbox_root = root;
}

void qz_config_set_fs_allowlist(qz_config_t *cfg, const char *const *paths)
{
    if (cfg) cfg->fs_allowlist = paths;
}

void qz_config_set_env_allowlist(qz_config_t *cfg, const char *const *names)
{
    if (cfg) cfg->env_allowlist = names;
}

void qz_config_set_hardware_concurrency(qz_config_t *cfg, unsigned value)
{
    if (cfg) cfg->hardware_concurrency = value;
}

void qz_config_set_net_allowlist(qz_config_t *cfg, const char *const *entries)
{
    if (cfg) cfg->net_allowlist = entries;
}

static void qz_free_cstr_array(char **a)
{
    if (!a) return;
    for (char **p = a; *p; p++) free(*p);
    free(a);
}

/* Deep-copy a NULL-terminated string list. Returns NULL for NULL src; an empty
 * list yields a non-NULL array whose first slot is NULL. */
static char **qz_dup_cstr_array(const char *const *src)
{
    if (!src) return NULL;
    int n = 0;
    while (src[n]) n++;
    char **a = (char **)calloc((size_t)n + 1, sizeof(char *));
    if (!a) return NULL;
    for (int i = 0; i < n; i++) {
        a[i] = strdup(src[i]);
        if (!a[i]) {
            for (int j = 0; j < i; j++) free(a[j]);
            free(a);
            return NULL;
        }
    }
    return a;
}


qz_t *qz_create(const qz_config_t *config)
{
    /* Disable libuv's io_uring: some kernels (e.g. PVE 6.17) break futex/
     * pthread_cond wakeups after io_uring_setup, so a host thread's cond_wait
     * never returns. Does not override a UV_USE_IO_URING the host set explicitly. */
    setenv("UV_USE_IO_URING", "0", 0);
    if (!config) { fprintf(stderr, "qzjs: qz_create: config is NULL\n"); return NULL; }
    /* ABI gate: qz_config_t is passed by value and copied wholesale into
     * rt->config. If the host was compiled against a different header version (this
     * struct lacking those leading fields, or carrying newer trailing fields), the
     * library reading with its own sizeof may see out-of-bounds garbage -- exactly
     * the risk when strict_mode and friends were appended. Header and library must
     * match; otherwise fail explicitly rather than be silently memory-unsafe.
     * The diagnostic goes to stderr: the host cannot see the library's error code,
     * so this is the only diagnostic outlet. */
    if (config->abi_version != QZ_ABI_VERSION ||
        config->struct_size != sizeof(qz_config_t)) {
        fprintf(stderr,
                "qzjs: ABI mismatch — qz_config_t struct_size=%u abi_version=%u, "
                "library expects struct_size=%zu abi_version=%u. "
                "Recompile the host against this qzjs header (qz_abi_version()).\n",
                (unsigned)config->struct_size, (unsigned)config->abi_version,
                sizeof(qz_config_t), (unsigned)QZ_ABI_VERSION);
        return NULL;
    }
    qz_t *rt = (qz_t *)calloc(1, sizeof *rt);
    if (!rt) { fprintf(stderr, "qzjs: qz_create: out of memory allocating runtime\n"); return NULL; }
    rt->magic = QZ_MAGIC;
    rt->config = *config;
    /* Init: initial_script / initial_script_path are either-or (path wins);
     * initial_bytecode stacks on top independently -- the order is script first
     * (host bootstrap etc.), then bytecode. All are copied into malloc'd buffers
     * (freed by destroy), so the host may free its buffers early. */
    if (config->initial_script_path) {
        rt->config.initial_script = qz_read_file(config->initial_script_path, NULL);
        if (!rt->config.initial_script) {
            fprintf(stderr, "qzjs: qz_create: cannot read initial_script_path: %s\n",
                    config->initial_script_path ? config->initial_script_path : "(null)");
            free(rt);
            return NULL;
        }
    } else if (config->initial_script) {
        rt->config.initial_script = strdup(config->initial_script);
    }
    if (config->initial_bytecode) {
        /* Once set, the pointer belongs to rt (copied), even when len==0 --
         * otherwise rt->config.initial_bytecode dangles on the host buffer and
         * destroy's free double-frees (observed with an empty file → glibc
         * abort). */
        size_t n = config->initial_bytecode_len;
        uint8_t *bc = (uint8_t *)malloc(n ? n : 1);
        if (!bc) {
            fprintf(stderr, "qzjs: qz_create: out of memory copying initial_bytecode (%zu bytes)\n", n);
            free((void *)rt->config.initial_script);
            free(rt);
            return NULL;
        }
        if (n) memcpy(bc, config->initial_bytecode, n);
        rt->config.initial_bytecode = bc;
        rt->config.initial_bytecode_len = n;
    }
    /* strict mode deep copy: sandbox_root is strdup'd, env_allowlist is an array
     * plus a strdup per element. Failure goes through OOM cleanup (same pattern as
     * initial_*: free what was allocated, return NULL). */
    if (config->strict_mode) {
        if (config->sandbox_root && config->sandbox_root[0]) {
            rt->strict_root = strdup(config->sandbox_root);
            if (!rt->strict_root) {
                fprintf(stderr, "qzjs: qz_create: out of memory copying sandbox_root\n");
                free((void *)rt->config.initial_script);
                free((void *)rt->config.initial_bytecode);
                free(rt);
                return NULL;
            }
        }
        if (config->env_allowlist) {
            int n = 0;
            while (config->env_allowlist[n]) n++;
            rt->strict_env_allow = (char **)calloc((size_t)n + 1, sizeof(char *));
            if (!rt->strict_env_allow) {
                free(rt->strict_root);
                free((void *)rt->config.initial_script);
                free((void *)rt->config.initial_bytecode);
                free(rt);
                return NULL;
            }
            for (int i = 0; i < n; i++) {
                rt->strict_env_allow[i] = strdup(config->env_allowlist[i]);
                if (!rt->strict_env_allow[i]) {
                    qz_free_cstr_array(rt->strict_env_allow);
                    free(rt->strict_root);
                    free((void *)rt->config.initial_script);
                    free((void *)rt->config.initial_bytecode);
                    free(rt);
                    return NULL;
                }
            }
        }
        if (config->fs_allowlist) {
            int n = 0;
            while (config->fs_allowlist[n]) n++;
            rt->strict_fs_allow = (char **)calloc((size_t)n + 1, sizeof(char *));
            if (!rt->strict_fs_allow) {
                qz_free_cstr_array(rt->strict_env_allow);
                free(rt->strict_root);
                free((void *)rt->config.initial_script);
                free((void *)rt->config.initial_bytecode);
                free(rt);
                return NULL;
            }
            for (int i = 0; i < n; i++) {
                rt->strict_fs_allow[i] = strdup(config->fs_allowlist[i]);
                if (!rt->strict_fs_allow[i]) {
                    qz_free_cstr_array(rt->strict_fs_allow);
                    qz_free_cstr_array(rt->strict_env_allow);
                    free(rt->strict_root);
                    free((void *)rt->config.initial_script);
                    free((void *)rt->config.initial_bytecode);
                    free(rt);
                    return NULL;
                }
            }
        }
        if (config->net_allowlist) {
            rt->strict_net_allow = qz_dup_cstr_array(config->net_allowlist);
            if (!rt->strict_net_allow) {
                qz_free_cstr_array(rt->strict_fs_allow);
                qz_free_cstr_array(rt->strict_env_allow);
                free(rt->strict_root);
                free((void *)rt->config.initial_script);
                free((void *)rt->config.initial_bytecode);
                free(rt);
                return NULL;
            }
        }
    }
    /* navigator.hardwareConcurrency snapshot: strict mode hides host topology. */
    if (config->strict_mode) {
        rt->hardware_concurrency = 1;
    } else if (config->hardware_concurrency > 0) {
        rt->hardware_concurrency = config->hardware_concurrency;
    } else {
        long n = sysconf(_SC_NPROCESSORS_ONLN);
        rt->hardware_concurrency = n > 0 ? (unsigned)n : 1;
    }
    /* lock-free MPSC queue: head == tail == sentinel (calloc zeroed stub's q.next) */
    rt->msg_head = &rt->msg_stub;
    rt->msg_tail = &rt->msg_stub;
    /* M-P7 mailbox: outbound FIFO + eventfd wakeup counter. Set up before
     * qz_host_start (pre-ready frame replay enqueues before create returns).
     * Creation failure is non-fatal: out_efd = -1 → the host gets polling
     * semantics only (fd waiting unavailable). */
    qz_out_mq_init(rt);
    rt->out_efd = qz_efd_create();
    /* CTL-0: control-plane receipt table lock (producers register, the qzjs thread consumes). */
    uv_mutex_init(&rt->ctl_lock);

#ifdef QZ_HOST_SPLIT
    /* ── ISOLATED (M-P2/M-P7): host↔main RT process split + library-managed
     * host-side thread ──
     * spawn the main RT process + handshake + blocking raw-fd wait for
     * CONTROL{ready} + pre-ready frames into the mailbox + start the host-side
     * thread; on failure return NULL explicitly, no fallback to the thread backend
     * (§5.3). The C API signature is unchanged: the host still sees one qz_t. */
    if (qz_host_start(rt) != 0) {
        qz_mailbox_teardown(rt);
        free((void *)rt->config.initial_script);
        free((void *)rt->config.initial_bytecode);
        free(rt);
        return NULL;
    }
    return rt;
#else
    if (uv_thread_create(&rt->thread, qz_thread_main, rt) != 0) {
        qz_mailbox_teardown(rt);
        free((void *)rt->config.initial_script);
        free((void *)rt->config.initial_bytecode);
        free(rt);
        return NULL;
    }

    /* Block until the internal thread is ready (atomically set at the end of
     * thread_main; spin + yield here, no futex/pthread_cond wakeup — on some
     * kernels (PVE 6.17) cond wakeups break after an fd is created). */
    while (!__atomic_load_n(&rt->thread_ready, __ATOMIC_ACQUIRE))
        sched_yield();
    if (rt->ready_err) {
        qz_destroy(rt);
        return NULL;
    }
    return rt;
#endif
}

int qz_post_message(qz_t *rt, const char *json, size_t len)
{
#ifdef QZ_HOST_SPLIT
    /* Return once enqueued (same semantics as the thread backend); the host-side
     * thread wraps it in an envelope and writes the channel. */
    return qz_host_post(rt, json, len);
#else
    if (!rt || rt->magic != QZ_MAGIC || !json) return -1;
    /* Wakeup decoupled from the container (M-P7): push no longer sends the async itself,
     * inbound call sites do it explicitly. */
    int rc = qz_msg_push(rt, json, len, QZ_MSG_SRC_HOST, 0);
    if (rc == 0) uv_async_send(&rt->wake);
    return rc;
#endif
}

/* Runtime CA trust store -- see the contract comment in qzjs.h.
 *
 * The definition is deliberately kept outside QZ_WITH_TLS conditional
 * compilation: the public header declares it unconditionally, and
 * test/api_surface_check.py requires the symbol to really exist in the static
 * libraries of both compile models (isolated / thread). Defined only in the TLS
 * branch, a QZ_WITH_TLS=OFF build would compile and then blow up at link time --
 * exactly the defect class that gate catches.
 * In non-TLS builds this function still stores the PEM, there is just no consumer. */
int qz_add_ca_pem(qz_t *rt, const char *pem)
{
    if (!rt || rt->magic != QZ_MAGIC || !pem || !*pem) return -1;

    size_t n = strlen(pem);
    /* After appending we need: existing content + pem + '\n' separator + NUL
     * (mbedtls wants NUL termination) */
    size_t need = rt->ca_pem_len + n + 2;
    if (need > rt->ca_pem_cap) {
        size_t cap = rt->ca_pem_cap ? rt->ca_pem_cap : 1024;
        while (cap < need) cap *= 2;
        char *nb = (char *)realloc(rt->ca_pem, cap);
        if (!nb) return -1;          /* OOM: the original buffer is intact, untouched */
        rt->ca_pem = nb;
        rt->ca_pem_cap = cap;
    }
    memcpy(rt->ca_pem + rt->ca_pem_len, pem, n);
    rt->ca_pem_len += n;
    rt->ca_pem[rt->ca_pem_len++] = '\n';   /* separates adjacent certificates */
    rt->ca_pem[rt->ca_pem_len] = '\0';      /* mbedtls_x509_crt_parse wants NUL */
    return 0;
}

void qz_wait_idle(qz_t *rt)
{
#ifdef QZ_HOST_SPLIT
    qz_host_wait_idle(rt);
    return;
#else
    if (!rt || rt->magic != QZ_MAGIC) return;
    __atomic_store_n(&rt->wait_idle, 1, __ATOMIC_RELEASE);
    uv_async_send(&rt->wake);          /* wake a blocked uv_run for idle detection */
    /* Block until the thread auto-exits on idle (loop empty of work).
     * qz_destroy must not be called before this returns — it would force
     * shutdown and cancel pending async work (e.g. a live timer). */
    uv_thread_join(&rt->thread);
    /* M-R1: record the join so a following qz_destroy skips it — bare
     * pthread_join on an already-joined handle is UB. */
    __atomic_store_n(&rt->thread_joined, 1, __ATOMIC_RELEASE);
#endif
}

void qz_destroy(qz_t *rt)
{
#ifdef QZ_HOST_SPLIT
    qz_host_destroy(rt);   /* wake the host-side thread to reap the main RT itself → join → release (incl. mailbox reclamation) */
    return;
#else
    if (!rt) return;
    if (rt->magic != QZ_MAGIC) return;
    __atomic_store_n(&rt->shutting_down, 1, __ATOMIC_RELEASE);
    uv_async_send(&rt->wake);          /* wake a blocked uv_run */
    /* wait_idle already joined the (exited) thread — re-joining is UB. The
     * thread is gone at that point, so nothing to wait for. */
    if (!__atomic_load_n(&rt->thread_joined, __ATOMIC_ACQUIRE))
        uv_thread_join(&rt->thread);   /* wait for the thread's teardown to finish */
    __atomic_store_n(&rt->thread_joined, 1, __ATOMIC_RELEASE);
    qz_mailbox_teardown(rt);           /* after join there are no concurrent producers, draining is safe */
    free((void *)rt->config.initial_script);
    free((void *)rt->config.initial_bytecode);
    free(rt->strict_root);
    qz_free_cstr_array(rt->strict_env_allow);
    qz_free_cstr_array(rt->strict_fs_allow);
    qz_free_cstr_array(rt->strict_net_allow);
    free(rt);
#endif
}

/* ================================================================
 * Mailbox consumption API (M-P7) -- see the consumption protocol comment in qzjs.h
 * ================================================================ */

static int qz_recv_message_inner(qz_t *rt, char **json, size_t *len,
                                 qz_message_meta_t *meta, int timeout_ms)
{
    int64_t deadline = timeout_ms > 0 ? qz_now_ms() + timeout_ms : 0;
    for (;;) {
        qz_msg_t *m = qz_out_pop(rt);
        if (m) {
            if (meta) {
                meta->source = m->origin;
                meta->context = m->context;
                meta->worker_id = m->worker_id;
            }
            /* MPSC semantics: the node pop returns has become the new head (a
             * producer may already have linked the chain tail behind it), so it
             * must never be freed here -- the next pop frees the old head.
             * Detach an independent malloc block and hand it to the host (freed
             * by qz_free_message). */
            char *copy = (char *)malloc(m->len + 1);
            if (copy) {
                memcpy(copy, m->data, m->len + 1);
                *json = copy;
                if (len) *len = m->len;
            }
            return copy ? 0 : -1;
        }
        if (timeout_ms == 0) return 1;   /* pure polling */
        if (rt->out_efd < 0) return 1;   /* no fd (non-Linux / creation failed): never block */
        struct pollfd pfd = { .fd = rt->out_efd, .events = POLLIN };
        int wait = timeout_ms > 0
                       ? (int)(deadline - qz_now_ms())
                       : -1;              /* -1 = wait forever */
        /* Only an exhausted positive budget needs a final short poll.  A
         * negative value here means the deadline has passed; passing it to
         * poll() would wait forever (poll treats -1 as unlimited). */
        if (timeout_ms > 0 && wait <= 0) wait = 1;
        int rc = poll(&pfd, 1, wait);
        if (rc > 0) {
            /* Clear the eventfd counter (non-blocking read until EAGAIN; one
             * 8-byte read empties an eventfd). */
            uint64_t drain;
            while (read(rt->out_efd, &drain, sizeof drain) == (ssize_t)sizeof drain) {}
            if (pfd.revents & (POLLERR | POLLNVAL)) return -1;
            continue;                      /* recheck the mailbox: it may have been popped empty again */
        }
        if (rc == 0) return 1;             /* timeout */
        if (errno == EINTR) {
            if (timeout_ms > 0 && qz_now_ms() >= deadline) return 1;
            continue;                      /* recompute the deadline and keep waiting */
        }
        return -1;
    }
}

/* Single-consumer guard. The outbound queue is lock-free MPSC, but qz_out_pop
 * reads and writes head **non-atomically** -- it is valid only under the premise
 * "exactly one consumer owns head". With two threads popping concurrently, both
 * read the same head, each frees that same node (double free), and each returns
 * the same next pointer (one message delivered twice, another silently lost).
 *
 * This contract used to live only in a header comment, and violating it turned
 * nothing red -- silent memory corruption. §5.3 demands diagnosable failure, so
 * this per-rt atomic flag turns it into a diagnosable -1.
 *
 * It is per-call (claimed on entry, released on exit) rather than permanent
 * ownership, because the contract says "only one thread **at a time**":
 * permanent ownership would also flag a legal hand-off like "A drains, then
 * hands over to B". One CAS is not a lock and does not violate lock-freedom.
 *
 * The flag is held while blocking and waiting -- which is what "single consumer"
 * should look like: another thread calling then gets -1 instead of popping the
 * queue concurrently. */
int qz_recv_message_ex(qz_t *rt, char **json, size_t *len,
                       qz_message_meta_t *meta, int timeout_ms)
{
    if (!rt || rt->magic != QZ_MAGIC || !json) return -1;
    int expected = 0;
    if (!__atomic_compare_exchange_n(&rt->out_claim, &expected, 1, 0,
                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        fprintf(stderr,
                "qz_recv_message: another thread is already consuming this "
                "runtime's mailbox — returning -1 instead of corrupting it "
                "(the outbound queue is lock-free MPSC with a single consumer; "
                "two concurrent pops double-free the same node). Serialize "
                "consumption in the host, or hand the mailbox over between "
                "threads rather than sharing it.\n");
        return -1;
    }
    int rc = qz_recv_message_inner(rt, json, len, meta, timeout_ms);
    __atomic_store_n(&rt->out_claim, 0, __ATOMIC_RELEASE);
    return rc;
}

int qz_recv_message(qz_t *rt, char **json, size_t *len, int timeout_ms)
{
    return qz_recv_message_ex(rt, json, len, NULL, timeout_ms);
}

void qz_free_message(void *json)
{
    free(json);
}

int qz_message_fd(qz_t *rt)
{
    if (!rt || rt->magic != QZ_MAGIC) return -1;
    return rt->out_efd;
}

/* Cross-model liveness entry (declared in qzjs.h, present in both models). The
 * THREAD branch always reports "not measurable" rather than lying with 0 -- see
 * the QZ_PING_UNAVAILABLE note in qzjs.h. */
#ifndef QZ_HOST_SPLIT
int qz_ping_if_available(qz_t *rt, int32_t timeout_ms)
{
    QZ_UNUSED(rt);
    QZ_UNUSED(timeout_ms);
    return QZ_PING_UNAVAILABLE;
}

int qz_ping_path_if_available(qz_t *rt, const int32_t *path, int path_len,
                             int32_t timeout_ms)
{
    QZ_UNUSED(rt);
    QZ_UNUSED(path);
    QZ_UNUSED(path_len);
    QZ_UNUSED(timeout_ms);
    return QZ_PING_UNAVAILABLE;
}
#endif

/* ── Explicit GC drive (declared in qzjs.h) ──
 *
 * Semantics: enqueue "run one mark-sweep" to a safepoint of the main execution
 * body's event loop; returns 0 = **enqueued** (not collected -- it is async). Two
 * paths split by process model:
 *
 *   ISOLATED (QZ_HOST_SPLIT): the host process has no JSRuntime (JS lives in the
 *   main RT process), so a system CONTROL {"qzjs":1,"gc":1} goes over the channel --
 *   same family as ping, but **not through control-plane routing**
 *   (qz_control_route is gated by the control_plane setting, and OFF would drop it
 *   silently; GC driving is memory management, orthogonal to "whether the control
 *   plane is exposed"). The main RT's read callback turns it into msgq
 *   flags=GC_RUN, and JS_RunGC runs in place at the wake fork point.
 *
 *   THREAD: same process, so qz_msg_push + uv_async_send to wake the qzjs thread.
 *
 * It does not block for collection to finish: collection happens on the event
 * loop, and callers that want the outcome use the control-plane "gc" op (whose
 * receipt carries heap_bytes). This deliberately differs from qz_ping's blocking
 * wait -- ping measures loop health (it must wait), gc only needs "queued to a
 * definite point".
 */
int qz_gc(qz_t *rt)
{
    if (!rt || rt->magic != QZ_MAGIC) return -1;
    if (__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) return -1;
#ifdef QZ_HOST_SPLIT
    /* Host side: only the channel to the main RT. proc is NULL before startup
     * (qz_create not yet finished) -- fail explicitly instead of dropping silently
     * (§5.3). */
    if (!rt->proc || rt->proc->state != QZ_PROC_RUN) return -1;
    if (qz_proc_post(rt->proc, QZ_IPC_HOST_ID, QZ_IPC_MAIN_ID,
                       IPC_ENV_KIND_CONTROL, 0,
                       (const uint8_t *)QZ_IPC_CTL_GC_MSG,
                       (uint32_t)(sizeof QZ_IPC_CTL_GC_MSG - 1)) < 0)
        return -1;
    return 0;
#else
    /* THREAD: this process is the execution body, enqueue + wake. */
    if (qz_msg_push(rt, QZ_IPC_CTL_GC_MSG, sizeof QZ_IPC_CTL_GC_MSG - 1,
                      QZ_MSG_SRC_HOST, QZ_MSG_FLAG_GC_RUN) != 0)
        return -1;
    uv_async_send(&rt->wake);
    return 0;
#endif
}

/* The single implementation of explicit GC drive points (declared in qz_rt.h,
 * constraints ③ ⑤). Every host-side place that runs JS_RunGC in place goes through
 * here -- accounting and collection in one place keeps the count hole-free (a new
 * JS_RunGC call site that misses this = an undercount, and nothing turns red).
 * Timing uses uv_hrtime (monotonic, ns precision) → microseconds. */
void qz_gc_drive(qz_t *rt)
{
    if (!rt || !rt->jsrt) return;
    uint64_t t0 = uv_hrtime();
    JS_RunGC(rt->jsrt);
    uint64_t dt_us = (uv_hrtime() - t0) / 1000u;
    rt->gc_runs++;
    rt->gc_last_us = dt_us;
    rt->gc_total_us += dt_us;
}

void  qz_free(void *ptr) {
    if (!ptr) return;
    qz_t *rt = (qz_t *)ptr;
    /* Dual role: an rt settled by qz_wait_idle gets full reclamation -- mailbox
     * drained + wakeup fd closed + config buffers; anything else (bare malloc
     * blocks like qz_compile's output) is just freed.
     * A blob has no magic, so never dereference config on it. */
    if (rt->magic == QZ_MAGIC) {
        if (!__atomic_load_n(&rt->thread_joined, __ATOMIC_ACQUIRE)) {
            /* It is an rt, but its thread was never joined. Freeing it directly
             * pulls the struct out from under a still-running thread (UAF), far
             * worse than a leak, so **touch nothing** and just say so clearly.
             *
             * This used to "do the parts that can be done" -- drain the mailbox
             * and close the eventfd -- out of reluctance to waste a host fd slot
             * and a full box of messages. **That was wrong; both parts are
             * unsafe**:
             *   · qz_mailbox_teardown's contract is "call after join" (the
             *     qz_destroy call-site comment also says "after join there are
             *     no concurrent producers, draining is safe"), while the whole
             *     premise of this branch is that the thread was never joined. Its
             *     qz_out_pop would race the producer's
             *     __atomic_exchange_n(&tail) + store_n(&prev->q.next): after pop
             *     returns NULL it still frees prev, so the producer's prev becomes
             *     freed memory, and that message is **silently lost** at the same
             *     time -- exactly what "no silent degradation" most needs to avoid.
             *   · Closing out_efd is worse: the producer does write(rt->out_efd, …)
             *     in qz_out_link. After closing, it either hits EBADF or, when the
             *     fd number has been reused by the host, **writes 8 bytes into an
             *     unrelated host file descriptor**. That is the library reaching in
             *     and corrupting something the host owns -- far worse than a leak,
             *     and a direct violation of "the host's shape is not qzjs's to
             *     meddle with".
             * Nothing outside magic can prove the thread really exited
             * (shutting_down is set before the thread returns), so "the thread
             * may still be running" must be the default assumption. To really
             * reclaim, the host must go through qz_destroy (which joins) or call
             * qz_wait_idle first. */
            fprintf(stderr,
                    "qz_free: runtime's thread was never joined — the runtime, its "
                    "mailbox and its wake fd are all left untouched (freeing them "
                    "would race with a still-running thread; that is a use-after-free "
                    "at best and could write into an unrelated host fd at worst). "
                    "Call qz_wait_idle(rt) then qz_free(rt), or qz_destroy(rt), to "
                    "release it.\n");
            return;
        }
        qz_mailbox_teardown(rt);
        free((void *)rt->config.initial_script);
        free((void *)rt->config.initial_bytecode);
    }
    free(ptr);
}
/* ================================================================
 * qz_compile -- host-side bytecode compilation (standalone, no runtime instance needed)
 * ================================================================ */

int qz_runtime_init(qz_t *rt)
{
    /* Create JSRuntime (shared across all contexts) */
    rt->jsrt = JS_NewRuntime();
    if (!rt->jsrt) return -1;
#ifdef QZ_SANITIZE_BUILD
    /* sanitizer (ASan/UBSan) instrumentation inflates the C stack cost of every
     * JS frame 2-5x: QuickJS's default 1MB JS stack budget (JS_DEFAULT_STACK_SIZE)
     * falsely reports "stack overflow" with a deep host call chain (observed on the
     * synchronous fetch/streams chain). Enlarge the budget to half the qzjs
     * thread's default stack (8MB/2); normal builds are unaffected (the macro is
     * only injected in sanitizer builds, see CMakeLists sanitizer detection). */
    JS_SetMaxStackSize(rt->jsrt, 4 * 1024 * 1024);
#elif defined(QZ_JS_STACK_SIZE)
    /* Explicitly configured JS stack budget (CMake -DQZ_JS_STACK_SIZE=...). Only
     * relaxes the engine's check limit, reserves no memory; the caller is
     * responsible for keeping it well below the thread stack. */
    JS_SetMaxStackSize(rt->jsrt, (size_t)QZ_JS_STACK_SIZE);
#endif
    /* CTL-0 §3.9: install the runtime-level interrupt handler -- it only reads the
     * ctl_interrupt atomic flag. */
    JS_SetInterruptHandler(rt->jsrt, qz_ctl_interrupt_handler, rt);

    /* Deterministic memory (brain/pages/qzvm-qzjs-layering.md constraint ③):
     * the engine's automatic GC (quickjs initial threshold 256KB, firing at
     * random points on any allocation path) makes **cycle collection timing
     * nondeterministic** -- two runs of the same script can differ in heap peak /
     * collection count, breaking "output and memory behavior are bit-reproducible".
     * By default (gc_threshold == 0) implicit threshold GC is disabled: collection
     * only happens at definite points (qz_gc() driven by the host / the
     * control-plane "gc" op). gc_threshold > 0 explicitly opts into the safety net
     * (long runs, host not driving collection) -- at the cost of nondeterministic
     * collection timing.
     * Note: after JS_SetGCThreshold((size_t)-1) the host can still collect
     * explicitly via qz_gc() / the control-plane "gc" op; both call JS_RunGC
     * directly and bypass the threshold. */
    JS_SetGCThreshold(rt->jsrt, rt->config.gc_threshold ? rt->config.gc_threshold
                                                        : (size_t)-1);

    /* Deterministic randomness (constraint ③): with random_seed != 0 all of the
     * runtime's contexts use it as the initial random_state (the engine patch's
     * JS_SetRandomSeed) → Math.random() and Map/Set iteration order are
     * reproducible run to run. It must take effect **before** any context is
     * created (JS_NewContextRaw derives hash_seed from random_state).
     * 0 = keep clock seeding. */
    JS_SetRandomSeed(rt->jsrt, rt->config.random_seed);

    /* Hard heap cap (constraint ③): with memory_limit != 0, pass it to the
     * engine's JS_SetMemoryLimit -- when an allocation pushes the heap past it the
     * engine makes the allocation fail → JS gets InternalError: out of memory
     * (catchable), orthogonal to gc_threshold's "lazy trigger point".
     * 0 = unlimited (engine default).
     * It is the engine's heap accounting (malloc usage + MALLOC_OVERHEAD), not RSS;
     * the checkpoint lives in rt->malloc_state (not per-context), so setting it
     * before the first allocation is enough. */
    if (rt->config.memory_limit)
        JS_SetMemoryLimit(rt->jsrt, rt->config.memory_limit);

    JS_SetRuntimeOpaque(rt->jsrt, rt);

    /* Initialize context table */
    rt->context_count = 0;
    rt->active_ctx_id = -1;
    for (int i = 0; i < QZ_MAX_CONTEXTS; i++) rt->contexts[i] = NULL;

    /* Create initial context: the kernel builds the realm + host wiring
     * (polyfill / ext init) */
    qz_ctx_t *ctx = qz_ctx_create_host(rt, &rt->config);
    if (!ctx) {
        JS_FreeRuntime(rt->jsrt);
        rt->jsrt = NULL;
        return -1;
    }
    rt->active_ctx_id = ctx->context_id;

#ifdef QZ_DEBUG_SUPPORT
    /* Auto-attach the DAP debugger when enabled (env QZ_DEBUG=1 or
     * config->debug bit 1). qz_dap_configure blocks reading the DAP
     * initialize/setBreakpoints/configurationDone exchange, so breakpoints
     * are armed before the host's first message.
     *
     * Scope semantics (A4 multi-context breakpoints): DAP uses the single
     * stdio channel, and a process has only one stdin/stdout, so it cannot
     * serve protocol sessions for two runtimes at once. Hence a worker runtime
     * (rt->worker_self != NULL, its own thread + its own JSRuntime) does not
     * auto-attach -- otherwise it would race the parent runtime reading the
     * same stdin (the parent's configure/on_stopped loop would swallow the
     * worker's protocol messages → deadlock/garbling). Result: breakpoints
     * only affect source execution in the runtime that attached; breakpoints
     * set in the parent runtime do not affect the worker. */
    {
        int enable = 0;
        if (rt->worker_self == NULL) {
            const char *env = getenv("QZ_DEBUG");
            if (env && (env[0] == '1' || env[0] == 't' || env[0] == 'T'))
                enable = 1;
            if (rt->config.debug & 0x2)  /* bit 1 = debug-enable */
                enable = 1;
        }
        if (enable) {
            qz_dap_config_t dcfg;
            dcfg.stop_on_entry = 1;
            dcfg.in = NULL;   /* stdin */
            dcfg.out = NULL;  /* stdout */
            int rc = qz_dap_attach(rt, &dcfg);
            if (rc == 0) {
                qz_dap_configure(rt);  /* blocks until configurationDone */
            } else if (rc == -2) {
                /* M-R1 §13.2: stdio was already claimed by another runtime in
                 * this process. Fail explicitly (qz_create returns NULL) rather
                 * than silently degrading to running without a debugger -- in
                 * line with the "no silent degradation" ruling of open point #2. */
                rt->ready_err = -2;
            }
            /* rc == -1 (qz_debug_attach failed or other error): keep the old
             * behavior, the runtime continues without a debugger. */
        }
    }
#endif

    return 0;
}

static void qz_close_walk_cb(uv_handle_t *h, void *arg)
{
    QZ_UNUSED(arg);
    /* ctx/ext teardown (step 4) may already have closed some handles without
     * their close callbacks running
     * (the loop is not run again); walk still sees those handles in the queue,
     * so skip the ones already closing. */
    if (!uv_is_closing(h)) uv_close(h, NULL);
}

void qz_thread_teardown(qz_t *rt)
{
    /* -1) Close the local control endpoint (CTL-2 §2.3): disconnect external
     * controller connections (also clearing their outstanding receipt entries),
     * unlink the endpoint file. uv_close reclamation is handled by the uv_run in
     * step 2.5 below; the endpoint holds no JSRuntime/context state, so closing
     * it first is safest. */
    qz_ctl_endpoint_close(rt);

    /* 0) Terminate all workers first (Task 4). This must happen before
     * draining queues / freeing the JSRuntime: worker threads may still push
     * messages into this queue (msg_mutex must stay alive during join), and
     * after the JSRuntime is freed a worker's own teardown no longer needs any
     * parent-side state. The join happens on this thread, then the struct is
     * freed. */
    for (int i = 0; i < QZ_MAX_WORKERS; i++) {
        qz_worker_t *w = rt->workers[i];
        if (w) {
            qz_worker_terminate(rt, w);
            /* Thread backend: join the worker thread that was asked to exit
             * (process workers are managed by the JS layer's processTerminate --
             * the C-level qz_worker_t serves only the thread backend, spawn
             * layering Phase C). */
            if (w->self)
                uv_thread_join(&w->thread);
            rt->workers[i] = NULL;
            qz_worker_free(w);
        }
    }

#ifndef QZ_USE_MOCK_LIBUV
    /* 0.5) Terminate leftover pal.processSpawn handles (spawn layering, Phase B):
     *      handles the JS side never explicitly processTerminate'd are finalized
     *      here -- 3-tier kill of the child process + release of the proc struct.
     *      onmsg is a JS callback function reference: it must be JS_FreeValue'd
     *      here (this step runs before contexts are destroyed / JS_FreeRuntime,
     *      so h->ctx->jsctx is valid), otherwise the leftover reference makes
     *      JS_FreeRuntime's gc_obj_list assertion fail. */
    for (int i = 0; i < QZ_MAX_PROC_HANDLES; i++) {
        qz_proc_handle_t *h = &rt->proc_handles[i];
        if (h->live && h->proc) {
            qz_proc_terminate(h->proc, 0);
            qz_proc_free(h->proc);
        }
        if (h->live && h->ctx && h->ctx->jsctx)
            JS_FreeValue(h->ctx->jsctx, h->onmsg);
        h->onmsg = JS_UNDEFINED;
        h->ctx = NULL;
        h->proc = NULL;
        h->live = 0;
    }
#endif
    /* 1) drain any remaining inbound queue (pop already frees passed nodes;
     *    the final node stays on head) */
    qz_msg_t *m;
    while ((m = qz_msg_pop(rt)) != NULL) {}
    if (rt->msg_head != &rt->msg_stub) qz_msg_free(rt->msg_head);
    rt->msg_head = &rt->msg_stub;

    /* 1.5) abort in-flight HTTP ops (streaming and non-streaming).
     * uv_io_http_abort synchronously triggers consumer callbacks (streaming
     * goes through on_end / JS_Call, bridge_stream_on_end frees bs;
     * non-streaming goes through op->cb, bridge_io_done frees cb_data) and
     * closes the tcp/timer handles; this must happen before contexts are
     * destroyed / the JSRuntime is freed, otherwise callbacks touch freed ctx.
     * The JS jobs abort queues are digested by the loop in step 2.
     *
     * `if (rt->active_stream)` must **not** be used as a guard here.
     * active_stream is a single slot: with several ops in flight only the last
     * holder is stored, and when B finishes first cleanup zeroes it while A is
     * still in flight -- the guard is false, abort is never called, A's
     * callback never fires: exactly the leak chain ab55d71e fixed. The
     * authoritative "anything in flight" indicator is the rt->http_ops list
     * head; uv_io_http_abort walks it, an empty list is naturally a no-op, so
     * no guard is needed here. */
    uv_io_http_abort(rt);

    /* 2) Drain pending JS jobs BEFORE freeing contexts/runtime, otherwise
     * JS_FreeRuntime asserts on a non-empty gc_obj_list (Promise reactions
     * reference closures/values not yet executed). */
    if (rt->jsrt) {
        qz_tick(rt);
    }
    /* 2.5) Drain libuv request completions queued but not yet processed
     * (work_done). This must happen before contexts are destroyed / the
     * JSRuntime is freed: completion callbacks (bridge_io_done) JS_Call
     * resolve, needing a live ctx and jsrt. The wait_idle path is guaranteed
     * clean at teardown by qz_loop_idle's active_reqs check; this covers the
     * transient window of a forced shutdown (qz_destroy). Rounds are capped to
     * prevent in-flight slow requests from busy-spinning (UV_RUN_NOWAIT's
     * return value is loop-alive, not "processed count"). */
    for (int i = 0; i < 16; i++) {
        if (uv_run(&rt->loop, UV_RUN_NOWAIT) == 0) break;
        if (rt->jsrt) qz_tick(rt);
    }

    /* 3) DAP detach must precede contexts/JSRuntime release: qz_debug_detach
     * calls JS_SetDebuggerHandler(jsrt, NULL) (writing on a freed runtime is a
     * UAF), and frees the cached paused-frame snapshot (JS_FreeCallFrames
     * needs a live ctx). */
#ifdef QZ_DEBUG_SUPPORT
    if (rt->dbg_session) {
        qz_dap_detach(rt);
        rt->dbg_session = NULL;
    }
#endif
    /* CTL-0: reclaim outstanding receipt entries + destroy ctl_lock. Must be
     * before the loop is closed: entries/lock do not depend on loop/JSRuntime. */
    qz_ctl_teardown(rt);

    /* 4) Destroy all contexts (host wiring: extension destroy + resource cleanup) */
    for (int i = 0; i < QZ_MAX_CONTEXTS; i++) {
        if (rt->contexts[i]) qz_ctx_destroy_host(rt, rt->contexts[i]);
    }

    /* 5) Free the JSRuntime (gc_obj_list is now empty) */
    if (rt->jsrt) JS_FreeRuntime(rt->jsrt);

    /* 6) Free uv_io in-memory storage (both key and value are heap-allocated) */
    for (int i = 0; i < rt->store_count; i++) {
        free(rt->store[i].key);
        free(rt->store[i].value);
    }
    free(rt->store);
    rt->store = NULL;
    rt->store_count = 0;

    /* 6.5) Free the Proxy-Authorization cache (allocated by
     * uv_io_http_apply_proxy). All in-flight ops were aborted in step 1.5
     * above, so no op borrows the pointer anymore. */
    free(rt->proxy_auth_url);
    free(rt->proxy_auth_value);
    rt->proxy_auth_url = NULL;
    rt->proxy_auth_value = NULL;

    /* 6.6) Free the runtime CA trust store (allocated by qz_add_ca_pem). Same as
     * proxy_auth: in-flight ops were aborted in step 1.5, no handshake still
     * borrows the buffer. */
    free(rt->ca_pem);
    rt->ca_pem = NULL;
    rt->ca_pem_len = 0;
    rt->ca_pem_cap = 0;

    /* 6.7) Free the polyfill bytecode cache (lazily loaded by qz_ctx_wire_up,
     * shared by all contexts). Mode C has no heap allocation (unload is a
     * no-op); A/B/D free the heap buffer. */
    qz_polyfill_unload(rt->polyfill_owner);
    rt->polyfill_owner = NULL;
    rt->polyfill = NULL;
    rt->polyfill_len = 0;

    /* 7) Close the loop: close all handles → process close callbacks → loop_close
     * (in libuv a handle that was stopped but is still open also makes
     * uv_loop_close EBUSY, so walk-close is required, not just closing wake). */
    uv_walk(&rt->loop, qz_close_walk_cb, NULL);
    uv_run(&rt->loop, UV_RUN_NOWAIT);
    qz_close_loop(&rt->loop);
    /* close-failed: still free rt (uv_loop_t is embedded in it by value) -- see the
     * trade-off note in qz_close_loop. */
}
