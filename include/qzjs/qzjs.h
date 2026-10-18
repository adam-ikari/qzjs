#ifndef QZ_H
#define QZ_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct qz_t qz_t;

/* ABI 版本号：qz_config_t 布局或公共 API 语义变更时 +1。宿主应在启动时调
 * qz_abi_version() 与编译期此宏比对——不等说明头文件与库不是同一版本，必须
 * 重新编译宿主。qz_config_t 按值跨库边界传递（qz_create 整块拷贝），跨版本
 * 混用会越界读宿主栈上的结构体尾部，abi_version 门控把这个静默的内存不安全
 * 变成显式的 qz_create 失败 + 诊断串。 */
#define QZ_ABI_VERSION 4

/* 库侧运行时 ABI 版本。宿主用它核对「编译时头文件」与「运行时库」是否同
 * 版本——动态链接场景下这是唯一能提前发现 ABI 错配的手段（否则症状是随机的
 * 越界读或配置静默失效）。 */
uint32_t qz_abi_version(void);


/* ================================================================
 * qzjs configuration
 * ================================================================ */

typedef struct qz_config_s {
    /* 结构体大小，宿主必须填 sizeof(qz_config_t)。与 abi_version 一起构成
     * 版本门控：qz_create 在整块拷贝进 rt->config 之前校验两者，缺一或错配
     * 即拒绝（新增字段只追加到尾部，abi 不变时本值恒等于库侧 sizeof）。 */
    uint32_t struct_size;
    uint32_t abi_version;           /* 必须 == QZ_ABI_VERSION */
    /* 主 context 启动时在 qzjs 线程上 eval；抛异常 → qz_create 返回 NULL。
     * initial_script（内联 JS）与 initial_script_path（文件，优先）二选一；
     * initial_bytecode 独立叠加——两者都设置时先跑脚本再跑字节码（宿主可
     * 用脚本装 bootstrap，再执行预编译主程序）。字节码由 qz_compile 产出
     * （或与本构建相同的 qjsc -b）；与引擎版本强绑定，跨 qzjs 版本不保证
     * 兼容。各缓冲在 qz_create 返回前保持有效（内部已拷贝）。 */
    const char *initial_script;
    const char *initial_script_path;
    const uint8_t *initial_bytecode;
    size_t         initial_bytecode_len;
    int  debug;                      /* 沿用 DAP bit 语义 */
    /* 控制面三档（CTL-0/CTL-2）：OFF（默认，qz_control 恒 -1）/
     * IN_PROC（进程内宿主线程命令）/ LOCAL（IN_PROC + 本机 uv_pipe 端点）。
     * 见 git 历史的 control-plane 设计稿 §4.1。 */
    int control_plane;               /* qz_control_plane_t 值 */
    /* LOCAL 档的端点路径（AF_UNIX）。NULL → 缺省 /tmp/qzjs-<pid>-<n>.ctl。
     * 端点文件权限 0600；连接方以 SO_PEERCRED 校验 uid（§2.3 / §4.2）。 */
    const char *control_pipe_path;
    /* Worker 执行后端（M-P1/M-P2 多进程模型 §1.4）。取值语义随编译模型
     * （QZ_PROCESS_MODEL）条件编译——见下方 qz_worker_backend_t 注释。
     * 粒度 per-rt：同一 qz_t 的全部 worker 同后端。M-P1 缺省 THREAD；
     * M-P2 起 ISOLATED 编译缺省 PROCESS（编译模型驱动缺省，§1.4）。 */
    int worker_backend;              /* qz_worker_backend_t 值 */
    /* ── 严格模式（strict mode）：安全运行第三方/不可信 JS ──
     * 引擎层 mechanism（非 policy 档位体系——见 brain/pages/strict-mode-sandbox.md）。
     * strict_mode=1 启用后堵三个宿主沦陷缺口：fs 限根、processSpawn 仅
     * qzjs-rt、env 白名单。不开 = 现状全开（trusted 场景兼容）。一次性配置
     * 于 qz_create，运行期不可降级（防 JS 自关闭）。
     *
     * sandbox_root：strict 下 fs 限根绝对路径。所有 fs 路径 realpath 解析后
     * 必须在该前缀内；相对路径相对 root 解析；拒符号链接逃逸。
     * NULL + strict → 拒绝所有 fs 操作。
     *
     * env_allowlist：strict 下注入 globalThis.env 的白名单（NULL 结尾的 env
     * 变量名数组，如 {"PATH","HOME",NULL}）。NULL + strict → 不注入任何 env。
     * 非 strict 下该字段被忽略（现状全量 environ 注入）。 */
    int strict_mode;                 /* 0 = off（默认）| 1 = on */
    const char *sandbox_root;
    const char *const *env_allowlist;
    /* ── GC 策略（确定性内存，brain/pages/qzvm-qzjs-layering.md 约束③）──
     * 引擎回收 = 引用计数（引用归 0 立即释放，确定性）+ 环回收（引用环只能靠
     * mark-sweep 收）。默认（gc_threshold == 0）：**关掉阈值驱动的隐式 GC**
     * ——回收只发生在确定点（qz_gc() / 控制面 "gc" op），环不会在任意分配点
     * 被非确定地回收。代价：无宿主显式驱动时环会累积。
     * gc_threshold > 0：恢复引擎的阈值自动 GC 作为安全网（长跑、宿主不驱动
     * 回收的场景）——代价是回收时机不确定（内存压力即触发）。
     * 增量语义同 quickjs（触发后阈值 = 当前用量 × 1.5），非绝对值上限；
     * 要**硬上限**用 memory_limit（见下）。 */
    size_t gc_threshold;
    /* ── 随机源种子（确定性执行，brain/pages/qzvm-qzjs-layering.md 约束③）──
     * 引擎的 `ctx->random_state` 默认由时钟播种（`js__gettimeofday_us()`），
     * 而 `hash_seed` 由它派生 → `Math.random()` 与 **Map/Set 迭代序**逐次运行
     * 不同，破坏「相同输入 → 逐位相同输出」。
     * random_seed != 0：runtime 的全部 context 以该值作初始 random_state
     * （经引擎 patch 的 `JS_SetRandomSeed`；同一 runtime 内各 context 起步种子
     * 相同，各自随调用推进）。
     * random_seed == 0（默认）：沿用引擎的时钟播种（非确定性，兼容旧行为）。
     * 须在建 context 前生效——qz_create 在 qz_runtime_init 里于 context 创建
     * 之前调用 JS_SetRandomSeed。 */
    uint64_t random_seed;
    /* ── 堆硬上限（确定性内存 + 资源约束，约束③）──
     * 透传引擎的 `JS_SetMemoryLimit`：一把**硬上限**——分配使堆超过该值时，
     * 引擎不比阈值 GC 而直接让分配失败 → 抛 `InternalError: out of memory`
     * （`JS_ThrowInternalError`）。**这是 quickjs-ng 的 uncatchable error**
     * （`is_uncatchable_error`，与栈溢出同类）：脚本自己的 try/catch **捕不到**，
     * 异常径直穿过到调 eval 的嵌入方。与 gc_threshold 的「惰性触发点」正交。
     *
     * memory_limit == 0（默认）：不限（引擎缺省）。
     * memory_limit > 0：堆字节上限。宿主用它把「不可信 JS 把进程撑爆」变成
     *   可预期的失败点，或在确定性回放里锁定内存包络。
     * 与 gc_threshold 同理：**相对引擎的堆账**（malloc 用量 + MALLOC_OVERHEAD），
     * 非 RSS。
     * 检查点在 runtime 的 malloc_state（`js_malloc_rt`/`js_calloc_rt`/
     * `js_realloc_rt` 每条路径，非 per-context），故首次分配前设置即可；
     * qz_runtime_init 在建 context 之前接线。
     *
     * ⚠ 超限后的可观测性：引擎抛的是 uncatchable error，JS 层捕不到。
     * qzjs 入站消息派发（`qz_dispatch_message`）在 `JS_Call` 后检测异常：
     * 若 `__qz_dispatch__` 抛异常（含 OOM 穿透 try/catch），投递
     * `{"type":"error","error":"dispatch-failed","detail":...}` 错误帧到宿主
     * 邮箱；OOM 双重失败（envelope 对象建不起来）退静态
     * `{"type":"error","error":"out-of-memory"}` 帧。故经 `qz_post_message`
     * 触发的 eval 超限时宿主会收到错误帧而非静默超时。用本字段的宿主仍应
     * 自行准备超时兜底（错误帧是 best-effort，极端双重 OOM 下也只退静态帧）。 */
    size_t memory_limit;
    /* 非主 context 是否也要跑宿主的 initial_bytecode。
     *   0（默认）= 现状：只有主 context 跑宿主字节码（thread.c / rt_main.c 的
     *     启动路径），`op:"context" new` / `qzContext.spawn` 建出来的子 context
     *     仅注入 qzjs 自带 polyfill。
     *   1 = 每个**非主** context 在建好（polyfill + ext init 完成）后，再求值一遍
     *     rt->config.initial_bytecode —— 宿主借此让它建立的「每个文档一个全新
     *     全局环境」都带上自己的引导程序（例如浏览器 polyfill）。子 context 的
     *     字节码求值失败 = 建 context 失败（不静默留一个没有引导程序、只能报
     *     一堆 "xxx is not defined" 的空 realm）。主 context（slot 0）仍由启动
     *     路径求值，这里跳过以免同一段字节码被求值两次。 */
    int per_context_bytecode;        /* 0 = 主 context only（默认）| 1 = 每个 context */
} qz_config_t;

/* 初始化 qz_config_t 的 ABI 门控字段（struct_size / abi_version）与其余字段的
 * 零值。宿主构造配置的标准起点：

     qz_config_t cfg;
     qz_config_init(&cfg);            // 或 qz_config_t cfg = QZ_CONFIG_INIT;
     cfg.initial_script = "...";
     qz_t *rt = qz_create(&cfg);

 * 也可以直接用 `= {0}` 零初始化——但那样 struct_size / abi_version 为 0，
 * qz_create 会以 ABI mismatch 拒绝（这是有意的：让「忘了声明版本」在开发期
 * 立刻暴露，而不是静默按旧布局跑）。用 qz_config_init 避免这个坑。 */
void qz_config_init(qz_config_t *cfg);

/* 把 JS 源码编译为字节码 blob。独立函数（无需 qz_t/运行时）。
 * 成功返回 0 并写 *out（malloc，用 free() 释放）与 *out_len；
 * 失败返回 -1，*err（若非 NULL）为 malloc 错误串（free() 释放）。
 * filename 仅用于错误定位（栈帧/报错），可 NULL。
 *
 * ⚠ 兼容性：字节码与本次构建的 qzjs（内嵌引擎版本、编译选项）强绑定，
 * 不保证跨 qzjs 版本/跨构建可加载——版本不匹配时运行时会显式报错拒绝。
 * 请在源码分发并在部署环境重编译，仅在受控部署中直接分发字节码。 */
int qz_compile(const char *source, size_t len, const char *filename,
               uint8_t **out, size_t *out_len, char **err);
typedef enum {
    QZ_CONTROL_OFF = 0,     /* 默认：控制面关闭 */
    QZ_CONTROL_IN_PROC = 1, /* 进程内命令（msgq 路径） */
    QZ_CONTROL_LOCAL = 2,   /* IN_PROC + uv_pipe 本地端点（CTL-2） */
} qz_control_plane_t;

/* Worker 执行后端（qz_config_t.worker_backend 取值）。
 *
 * 数值随编译模型条件编译（§2.1「C 枚举字段可以条件编译」），即 memset 清零的
 * 配置在两种编译下各自落到该模型的缺省后端：
 *   ISOLATED 编译：0 = PROCESS（缺省＝独立进程）、1 = THREAD（显式回退）
 *   THREAD  编译：0 = THREAD（现状基线）、1 = PROCESS（未启用 → 求值报错，§1.4）
 *   mock 测试构建（QZ_USE_MOCK_LIBUV，无 ipc 后端）：恒按 THREAD 排列
 * 铁律：只用符号常量，勿硬编码 0/1。消费方必须与库看到同一 QZ_PROCESS_MODEL_*
 * 宏——CMake 构建经 target_compile_definitions(qzjs PUBLIC …) 自动传递。 */
#if defined(QZ_PROCESS_MODEL_ISOLATED) && !defined(QZ_USE_MOCK_LIBUV)
typedef enum {
    QZ_WORKER_BACKEND_PROCESS = 0, /* 编译缺省：独立进程 worker（M-P1 机制） */
    QZ_WORKER_BACKEND_THREAD  = 1, /* 显式回退：真线程 */
} qz_worker_backend_t;
#else
typedef enum {
    QZ_WORKER_BACKEND_THREAD  = 0, /* 缺省：真线程（THREAD 编译 / mock 测试构建） */
    QZ_WORKER_BACKEND_PROCESS = 1, /* 独立进程 worker（THREAD 编译未启用 → 报错） */
} qz_worker_backend_t;
#endif

/* ================================================================
 * Core API
 * ================================================================
 * 主权原则：qzjs 从不执行宿主代码——库不调用任何宿主回调，公共 API 无函数
 * 指针字段；宿主与库的全部通讯走「邮箱」（见下）+ 入站 API。库完全自主
 * 管理自己的线程与 loop（ISOLATED = 主RT 子进程 + 库内宿主侧线程；
 * THREAD = 库内 qzjs 线程）。宿主可把 qzjs 嵌进任何事件系统（poll/epoll/
 * select/自己的线程模型），无 libuv 同链接义务。 */

/* 创建 qzjs。ISOLATED：spawn 主RT 进程 → 库内起宿主侧线程 → 阻塞等待
 * 主RT 的 CONTROL{ready}（ready 前到达的消息帧已在 create 返回前重放进邮
 * 箱，宿主第一次 recv 即得）。THREAD：起内部 qzjs 线程，阻塞到线程 ready；
 * initial_script 在 JS 线程上 eval，抛异常则返回 NULL。失败返回 NULL。
 * rt 由调用线程销毁（qz_destroy 或 qz_wait_idle + qz_free）。 */
qz_t *qz_create(const qz_config_t *config);

/* 优雅关停：强制终止主执行体（ISOLATED = 主RT 进程 + 库宿主侧线程；THREAD =
 * 内部线程）→ 回收 → free。ISOLATED 最坏阻塞 = 主RT 无视 shutdown 的三级
 * 终止预算（≤2s，冻结在库线程内处理，调用线程只等收尸）。关停后邮箱中未
 * 消费的消息被释放——如需读取，先 qz_recv_message(rt,NULL,NULL,0) 排干。 */
void qz_destroy(qz_t *rt);

/* 线程安全入站消息（任何线程可调）。json 会被拷贝。返回 0 成功，-1 失败。 */
int qz_post_message(qz_t *rt, const char *json, size_t len);
/* 请求「无待处理异步工作时自动退出」，并阻塞直到主执行体退出（ISOLATED =
 * qzjs-rt 进程 + 库宿主侧线程；THREAD = 内部线程）。等待期间出站消息（含崩溃
 * {"type":"error"} 上报）照常入邮箱，返回后、qz_free 前仍可 qz_recv_message
 * 取净。Thread-safe; mutually exclusive with qz_destroy (call one or the
 * other, never both)。返回后 rt 不得再使用（禁 post）；勿再 qz_destroy：
 * destroy 强制关停会取消 pending 异步工作（如活 timer），只可 qz_free。 */
void qz_wait_idle(qz_t *rt);

/* Liveness ping 家族（仅 ISOLATED 编译存在，见下方条件编译）。
 *
 * 条件编译的理由：这两个函数的实现住在 src/host/rt_host.c，而该文件只在
 * QZ_PROCESS_MODEL=ISOLATED 且非测试构建时编译。声明若无条件给出，THREAD
 * 构建的宿主会**编译通过、链接才炸**（undefined reference to `qz_ping`）——
 * 看起来像构建/配置坏了，而不是「这个编译模型没有跨进程 liveness 可测」。
 * 故声明与实现同条件：THREAD 下压根不声明，宿主 `#if` 一眼可见。
 * 需要跨两种模型都能跑的宿主，用下面的 qz_ping_if_available()。
 *
 * 返回值语义（两函数一致）：0 = 目标 loop 通畅；1 = 超时 = 目标 loop 阻塞；
 * -1 = 参数/状态错误。 */
#if defined(QZ_PROCESS_MODEL_ISOLATED) && !defined(QZ_USE_MOCK_LIBUV)

/* Liveness ping（宿主→主RT）：发 CONTROL ping（corr = 单调 seq）并等待主RT
 * C 层读回调直回的 PONG（不经 JS/msgq——pong 延迟只反映主RT 进程 uv loop 的
 * 健康度，JS 忙不误报）。阻塞等待发生在调用线程（带退避的短睡轮询），回执由
 * 库宿主侧线程的读回调回填；邮箱不受影响。
 * 0 = loop 通畅（deadline 内 PONG 命中）；1 = 超时 = 对端 loop 阻塞（或对端
 * 极度繁忙但读回调 starvation，见设计文档）；-1 = 参数/状态错误（未 ready、
 * 正在关停、通道已死——进程死亡另有 EOF 路径）。timeout_ms 建议 100–1000。 */
int qz_ping(qz_t *rt, int32_t timeout_ms);

/* Liveness ping 到树中任意 worker（§8.2 path 寻址）：path = root-relative
 * 槽位链（同命令面 target_path，如 {1001,1002} = 主RT 的 worker 1001 的 sub
 * worker 1002）。0 = 目标 loop 通畅；1 = 超时 = 目标 loop 阻塞；-1 =
 * 参数/状态错误/路径不存在/中间通道死（转发失败由中间节点回执快速判 -1，
 * 不白等 timeout）。PING 按链逐跳下投（读回调 C 层转发，不消费不进 JS），目标
 * 读回调直回 PONG（回显路径作过境标记）沿树上行；中间节点目标级 JS 零参与。
 * timeout_ms 建议 100–1000。 */
int qz_ping_path(qz_t *rt, const int32_t *path, int path_len,
                   int32_t timeout_ms);

#endif /* ISOLATED && !mock */

/* 「本编译模型做不了跨边界 liveness 探测」的返回值。与 -1（参数/状态错误）
 * 分开是刻意的：把「测不了」混进「参数错了」，宿主就无法区分「我的代码写错了」
 * 和「这个构建压根没有可测的边界」——而这两种情况该做的后续完全不同。 */
#define QZ_PING_UNAVAILABLE (-2)

/* 跨编译模型可用的 liveness 探测（两种模型都编，宿主无需 #if、无需知道
 * QZ_PROCESS_MODEL_ISOLATED / QZ_USE_MOCK_LIBUV 这些内部宏）：
 *   ISOLATED 编译 → 直接转发 qz_ping；
 *   THREAD  / mock 测试构建 → 恒返回 QZ_PING_UNAVAILABLE。JS 跑在库自有线程
 *   上，宿主与它之间没有可 ping 的边界，「问自己通不通」不是有意义的探测。
 *   这里刻意**不**返回 0：谎报健康比明说「测不了」危险得多——宿主会据此以为
 *   loop 验过了，而实际上什么都没验。
 * 返回 0 = 通畅 / 1 = 阻塞 / -1 = 参数或状态错误 / -2 = 本模型不可测。 */
int qz_ping_if_available(qz_t *rt, int32_t timeout_ms);
/* 显式回收引用环（**确定性 GC 的宿主驱动入口**，见 qz_config_t.gc_threshold）。
 * 引用计数回收（引用归 0）本就即时、确定，无需驱动；此函数只跑 mark-sweep
 * 回收引用环。默认配置下引擎的阈值自动 GC 已关闭，环只在两处回收：本函数，
 * 或控制面 {"op":"gc"}。**线程安全**：入队到主执行体（ISOLATED = 主RT 进程 /
 * THREAD = qzjs 线程）的事件循环安全点执行，返回 0 = 已入队（非已回收）。
 * 回收量不在此返回——需要可观测性用控制面 "gc" op（回执带回 heap_bytes）。
 * 返回 0 成功入队，-1 参数/状态错误（rt 无效或正在关停）。 */
int qz_gc(qz_t *rt);


/* qz_ping_path 的跨模型版本，返回值语义同上（path/path_len 语义见
 * qz_ping_path 注释；THREAD 构建下 path 不会被读）。 */
int qz_ping_path_if_available(qz_t *rt, const int32_t *path, int path_len,
                              int32_t timeout_ms);

/* 控制命令入队（线程安全，任何线程可调）。bytes 为命令 JSON，内部拷贝。
 * control_plane=OFF 时恒返回 -1。返回 0 成功，-1 失败（OFF/OOM/参数非法）。
 * 命令由主执行体（ISOLATED = 主RT 进程 / THREAD = qzjs 线程）在自己的事件
 * 循环安全点自主执行；回执异步入邮箱（qz_recv_message 取），JSON 顶层带
 * "ctl":true 标记位，correl 原样透传供配对。
 * 两条入口硬拒（不静默产出配不上的回执，§5.3）：
 *   - bytes 顶层带**数字** "qzjs" 键 = 通道层系统 CONTROL 的保留命名空间
 *     （ready/idle/shutdown/ping/pong/pfail 等），会被主RT 就地消费而不路由
 *     ——命令会静默消失，故拒收；
 *   - 缺 "correl"（或非字符串/空串）：回执唯一的配对依据就是它，缺了只会
 *     往邮箱投一条 correl="" 的孤儿回执，故拒收。
 *     **唯一例外是 op="interrupt"**：它是 fire-and-forget（效果 = 投递即置位
 *     原子标志，命令入队只为那份没人会等的回执），所以缺 correl 时**照收**、
 *     返回 0，且不登记回执条目、不入队——否则照样会造出 correl="" 的孤儿回执。
 *     传了 correl 的 interrupt 走常规路径（登记 + 入队 + 回执），随你。
 * 设计：git 历史的 control-plane 设计稿 §1-§3。 */
int qz_control(qz_t *rt, const char *bytes, size_t len);

/* ================================================================
 * TLS 信任库（CA）
 * ================================================================
 * 追加一张 PEM 格式的 CA 证书到该 rt 的信任库。系统 CA 照常加载
 * （Debian/RHEL/OpenSUSE/FreeBSD 四个路径），本信任库在系统 CA **之后**
 * 追加解析 —— 只增加信任根，绝不替换或削弱系统信任。用于自建 CA、
 * 私有 PKI、以及 CI 里用自签证书跑真实 TLS 回归。
 *
 * 证书校验本身不变：恒为 VERIFY_REQUIRED + 主机名校验，验证失败一律握手
 * 失败。本函数**不提供**跳过校验的开关（那会扩大攻击面，见 brain 页
 * decision-principles 极简哲学第 4 条）。
 *
 * 可重复调用（多张证书）。内部拷贝 pem，调用后可释放自己的缓冲。
 * 返回 0 成功，-1 失败（参数非法 / OOM）。
 *
 * 线程约束：本函数无锁（不复用 mailbox 的 lock-free 队列），调用方须在
 * JS 开始执行前调用 —— qz_create 之后、投递启动脚本之前。运行中调用
 * 与 in-flight 握手并发会改到别人正在读的信封，不做保护。
 *
 * **ISOLATED 执行模型下有个陷阱**：宿主与主 RT 是两个进程、各持一个 qz_t。
 * 在 qz_create() 之后对本进程 rt 调本函数，写的是**父进程**的信任库，而真正
 * 跑 JS、做握手的是 qzjs-rt 子进程（它自己的 ca_pem 恒为空）——于是本调用
 * 静默无效，fetch 报 X509 verification failed，看起来像证书问题，实际是
 * 信任库从没到达握手那一侧。要让 ISOLATED 的子进程带上信任根，走
 * 环境变量 **QZ_CA_FILE=<pem 文件路径>**（qzjs --ca 即是它的前端；qzjs-rt
 * 在启动时读它）。THREAD 模型下本函数直接生效，无需环境变量。
 *
 * QZ_WITH_TLS=OFF 的构建里本函数仍可调用并正常返回（无消费点）。 */
int qz_add_ca_pem(qz_t *rt, const char *pem);

/* ================================================================
 * Mailbox（出站消息邮箱）
 * ================================================================
 * 库 → 宿主方向的全部消息（JS postMessage、崩溃 {"type":"error"} 上报、
 * CONTROL 回执）进入 per-rt 的 FIFO 邮箱；qzjs 不调用任何宿主函数，宿主
 * 自选线程、自选时机消费。json 为 NUL 终止 UTF-8（len 不含终止符）。
 *
 * 消费协议（挂 fd 等待时的唯一正确姿势，防丢唤醒）：
 *   1. qz_recv_message(rt,&json,&len,0) 循环取空并处理；
 *   2. read(qz_message_fd(rt),...) 清计数直到 EAGAIN；
 *   3. 再探一次 qz_recv_message(...,0)——有消息回步骤 1，无才可 poll 阻塞。
 * （先清箱后清 fd 再复核：入箱先于写 fd，此序保证不丢唤醒。）
 *
 * 单消费者规则（严格）：同一 rt 的 qz_recv_message 同一时刻只允许一个线程
 * 调用。出站队列是 lock-free MPSC，pop 无锁无 CAS——两个线程并发弹出会各自
 * 读到同一个 head，同一条消息被投递两次、同一个节点被释放两次（double free）。
 * 跨线程取件与所有权移交由宿主自行串行化；做「fd 等待协程」的也只能是一个
 * 线程。
 *
 * **违反不再静默**：库对这条契约有运行时检查。已有线程在消费时，另一个线程
 * 调 qz_recv_message 会得到 **-1** 并在 stderr 收到一条说明——以前这里是双重
 * 释放，没有任何东西会变红。检查是 per-rt 的原子标记、**每次调用进出各一次**
 * （不是永久归属），所以「A 排干完、顺序交给 B」这种合法移交不受影响；阻塞
 * 等待期间标记持有，这正是单一消费者该有的样子。-1 与「参数/状态错误」共用，
 * 区分靠 stderr 那条诊断。
 * 未消费的消息在 qz_destroy/qz_free 时释放（不泄漏，也不再可达）。
 * out fd 归 rt 所有：宿主不得 close；qz_free 后 fd 失效。
 * Linux-only（eventfd）。 */

/* 从邮箱取出一条消息。timeout_ms：0 = 纯轮询不等待；>0 = 至多等待该时长；
 * -1 = 无限等待。返回 0 = 取到（*json 为 malloc 缓冲，用 qz_free_message 释
 * 放）；1 = 超时（*json 不变）；-1 = 参数/状态错误，**或已有另一个线程正在消费
 * 这个 rt 的邮箱**（见上面的单消费者规则，那条会带 stderr 诊断）。 */
int qz_recv_message(qz_t *rt, char **json, size_t *len, int timeout_ms);

/* 释放 qz_recv_message 返回的消息缓冲。NULL-safe。 */
void qz_free_message(void *json);

/* 返回该 rt 邮箱的唤醒 fd（eventfd，单调计数；非阻塞读、CLOEXEC）。
 * 与宿主自己的 poll/epoll/select/kevent（自行适配）一起等待；0 条可读时
 * read 返回 EAGAIN。等待本体在 qz_recv_message 内部已用之——宿主仅在
 * 「自己组织事件循环」时需要。失败（极少）返回 -1。 */
int qz_message_fd(qz_t *rt);

/* 释放对象（NULL-safe）。双角色：传入 qz_create 的 rt → 排干邮箱、关闭唤醒
 * fd、释放 config 缓冲与 rt（前提：已 qz_wait_idle 收束）；传入 qz_compile 等
 * 产出的裸 malloc 块 → 直接 free。内部按 magic 判别。
 *
 * **前提是硬性的**：线程没被 join 过时（thread_joined == 0）**什么都不碰**——
 * 不释放 rt、不排干邮箱、不关唤醒 fd。释放 rt 是 UAF；排干与关 fd 同样不安全：
 * 排干会与生产者的入链并发（丢掉消息并 free 掉生产者手里的节点），关 fd 会让
 * 生产者 write 到一个可能已被宿主复用的 fd。仅在 stderr 说明。返回值是 void，
 * 宿主无法编程判定这次拒绝，只能靠 qz_destroy（它会 join）或先 qz_wait_idle。 */
void qz_free(void *ptr);

/* ================================================================
 * Extension interface
 * ================================================================ */

typedef struct qz_ext_t qz_ext_t;

struct qz_ext_t {
    const char *name;
    int (*init)(qz_ext_t *ext, qz_t *rt);
    void (*destroy)(qz_ext_t *ext, qz_t *rt);
    int (*suspend)(qz_ext_t *ext, qz_t *rt);
    int (*resume)(qz_ext_t *ext, qz_t *rt);
    void *user_data;
};

/* Forward declaration for JSContext (kept for extension ABI compatibility) */
struct JSContext;

#ifdef __cplusplus
}
#endif

#endif /* QZ_H */
