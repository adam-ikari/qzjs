// test_cli_gtest.cpp -- qzjs CLI end-to-end (fork a child process and assert stdout/stderr/exit code)
//
// Drives the real qzjs executable (QZ_CLI_BIN), covering:
//   - script / -e / REPL top-level execution and the console output stream
//   - waiting for async work (exits only after the timer fires)
//   - script throws -> exit code 1 + stderr
//   - missing file -> exit code 1 + stderr
//   - --help / --version -> stdout + exit code 0
//   - unknown flag -> exit code 2
//   - globalThis.arguments injection (toward WinterCG proposal-cli-api)
#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifndef QZ_CLI_BIN
#define QZ_CLI_BIN "qzjs"
#endif

#ifndef CLI_SCRIPTS_DIR
#define CLI_SCRIPTS_DIR "test/cli_scripts"
#endif

namespace {

struct CliResult {
    int exit_code;
    std::string out, err;
};

CliResult run_cli(const std::vector<std::string>& args) {
    int out_pipe[2], err_pipe[2];
    if (pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        return {-1, "", ""};
    }
    pid_t pid = fork();
    if (pid == 0) {
        /* child: redirect stdout/stderr to the pipe and exec the CLI */
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[0]);
        close(err_pipe[1]);
        std::vector<std::string> argv0 = {QZ_CLI_BIN};
        argv0.insert(argv0.end(), args.begin(), args.end());
        std::vector<char*> cargv;
        for (auto& a : argv0) cargv.push_back(const_cast<char*>(a.c_str()));
        cargv.push_back(nullptr);
        execv(QZ_CLI_BIN, cargv.data());
        _exit(127); /* exec failed */
    }
    /* parent: read the pipe -> waitpid */
    close(out_pipe[1]);
    close(err_pipe[1]);
    char buf[4096];
    ssize_t n;
    std::string out, err;
    while ((n = read(out_pipe[0], buf, sizeof buf)) > 0) out.append(buf, n);
    while ((n = read(err_pipe[0], buf, sizeof buf)) > 0) err.append(buf, n);
    close(out_pipe[0]);
    close(err_pipe[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    int code = WIFEXITED(status)
                   ? WEXITSTATUS(status)
                   : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1);
    return {code, out, err};
}

std::string script(const char* name) {
    return std::string(CLI_SCRIPTS_DIR) + "/" + name;
}

}  // namespace

TEST(CliTest, HelloWorld) {
    auto r = run_cli({"-e", "console.log('hello from qzjs')"});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_NE(std::string::npos, r.out.find("hello from qzjs"));
}

TEST(CliTest, ScriptFile) {
    auto r = run_cli({script("hello.js")});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_NE(std::string::npos, r.out.find("hello from qzjs"));
}

TEST(CliTest, AsyncTimerWaits) {
    /* Top-level output appears first, then it exits only after the 50ms timer fires -- verifying wait_idle semantics */
    auto r = run_cli({script("timer.js")});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_NE(std::string::npos, r.out.find("after timer setup"));
    EXPECT_NE(std::string::npos, r.out.find("timer fired"));
}

TEST(CliTest, ScriptErrorExitCode) {
    auto r = run_cli({script("throw.js")});
    EXPECT_EQ(1, r.exit_code);
    EXPECT_FALSE(r.err.empty());
}

TEST(CliTest, MissingFile) {
    auto r = run_cli({"/nonexistent/script.js"});
    EXPECT_EQ(1, r.exit_code);
    EXPECT_NE(std::string::npos, r.err.find("cannot open"));
}

TEST(CliTest, ConsoleFormatSpecifiers) {
    auto r = run_cli({"-e", "console.log('%s=%d %i %f %c!', 'x', 42, '12px', '1.5px', 'color:red')"});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_EQ(std::string("x=42 12 1.5 !\n"), r.out);
}

TEST(CliTest, ConsoleObjectFormatting) {
    auto r = run_cli({"-e", "console.log({a: 1, b: 'x', c: [1, 2]}, new Map([['k', 1]]))"});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_EQ(std::string("{a: 1, b: 'x', c: [1, 2]} Map(1) {'k' => 1}\n"), r.out);
}

TEST(CliTest, ConsoleGroupsIndent) {
    auto r = run_cli({"-e", "console.group('g'); console.log('x'); console.groupEnd(); console.log('y')"});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_EQ(std::string("g\n  x\ny\n"), r.out);
}

TEST(CliTest, ConsoleWarnGoesToStderr) {
    auto r = run_cli({"-e", "console.warn('careful')"});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_NE(std::string::npos, r.err.find("careful"));
    EXPECT_EQ(std::string::npos, r.out.find("careful"));
}

TEST(CliTest, ErrorStackHasMessageHead) {
    auto r = run_cli({"-e", "console.log(new Error('boom').stack.split('\\n')[0])"});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_NE(std::string::npos, r.out.find("Error: boom"));
}

TEST(CliTest, ErrorStackCustomValuePreserved) {
    auto r = run_cli({"-e", "var e = new Error('x'); e.stack = 'custom stack'; console.log(e.stack)"});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_NE(std::string::npos, r.out.find("custom stack"));
}

TEST(CliTest, HelpExitZero) {
    auto r = run_cli({"--help"});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_NE(std::string::npos, r.out.find("Usage"));
}

TEST(CliTest, VersionPrintsVersion) {
    auto r = run_cli({"--version"});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_NE(std::string::npos, r.out.find("qzjs"));
}

TEST(CliTest, ArgsInjected) {
    /* Toward WinterCG proposal-cli-api: arguments excludes the executable name and script path */
    auto r = run_cli({"-e",
                      "console.log(JSON.stringify(globalThis.arguments))",
                      "a", "b"});
    EXPECT_EQ(0, r.exit_code);
    EXPECT_NE(std::string::npos, r.out.find("[\"a\",\"b\"]"));
}

TEST(CliTest, UnknownFlag) {
    auto r = run_cli({"--bogus"});
    EXPECT_EQ(2, r.exit_code);
}

#ifdef __linux__
/* Child peak RSS (KiB): wait4's ru_maxrss is accounted by the kernel and readable after the process exits,
 * so no sampling is needed (qzjs runs only a second or two, and a sampler would miss it). */
static long run_cli_peak_rss_kb(const std::vector<std::string>& args,
                                std::string* out_all) {
    int out_pipe[2];
    if (pipe(out_pipe) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(out_pipe[1], STDERR_FILENO);
        close(out_pipe[0]);
        close(out_pipe[1]);
        std::vector<std::string> argv0 = {QZ_CLI_BIN};
        argv0.insert(argv0.end(), args.begin(), args.end());
        std::vector<char*> cargv;
        for (auto& a : argv0) cargv.push_back(const_cast<char*>(a.c_str()));
        cargv.push_back(nullptr);
        execv(QZ_CLI_BIN, cargv.data());
        _exit(127);
    }
    close(out_pipe[1]);
    /* drain the output so the child does not block on a full pipe */
    char buf[4096];
    ssize_t n;
    while ((n = read(out_pipe[0], buf, sizeof buf)) > 0) out_all->append(buf, n);
    close(out_pipe[0]);
    int status = 0;
    struct rusage ru;
    memset(&ru, 0, sizeof ru);
    wait4(pid, &status, 0, &ru);
    EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0) << *out_all;
    EXPECT_NE(std::string::npos, out_all->find("done 200000"));
    return ru.ru_maxrss;   /* the unit is KiB on Linux */
}

/* A long-running host no longer accumulates without bound: the CLI enables the engine's threshold GC safety net by default (--gc-threshold).
 * The criterion is peak RSS: under pure deterministic GC (--gc-threshold=0), garbage with reference cycles can only be
 * collected at explicit host drive points, and the CLI never drives -> linear growth (measured 1.2GB over 200k rounds); with the safety net
 * on, the same load stays at ~25MB. Budget 256MB: 10x headroom after the fix, over 4x
 * exceeded without it, and allocator jitter cannot eat it. */
TEST(CliTest, CyclicGarbageDoesNotAccumulate) {
#ifdef QZ_SANITIZE_BUILD
    /* Peak RSS is not a valid criterion under ASan/UBSan: shadow memory,
     * redzones and the quarantine dominate (the same workload measured
     * ~455 MiB under ASan vs ~25 MiB normally), independent of the GC. */
    GTEST_SKIP() << "peak RSS is not a valid criterion in sanitizer builds";
#else
    std::string out;
    long rss_kb = run_cli_peak_rss_kb({script("gc_cycles.js")}, &out);
    ASSERT_GT(rss_kb, 0);
    EXPECT_LE(rss_kb, 256 * 1024)
        << "peak RSS for the 200k-round cyclic load " << rss_kb << " KiB (budget 256 MiB)"
           "-- the CLI's threshold GC safety net is not working, reference cycles are accumulating without bound.";
#endif
}
#else
TEST(CliTest, CyclicGarbageDoesNotAccumulate) {
    GTEST_SKIP() << "the RSS criterion only covers Linux (wait4 ru_maxrss)";
}
#endif
