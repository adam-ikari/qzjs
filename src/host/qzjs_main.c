/*
 * qzjs single entry -- qz_cli (CLI interactive/script) and qz_rt (multi-process
 * worker/main RT server) merged into one ELF, dispatched by argv:
 *   --qzjs-worker / --qzjs-rt-server  → rt_main_entry (M-P1/M-P2 process mode)
 *   anything else                     → cli_main (script/REPL/-e)
 *
 * Why merged: two entries produced two ELFs (qzjs + qzjs-rt) and scattered the
 * host connection logic; one binary with argv deciding the run mode. rt_main needs
 * a real-libuv pipe (non-test builds only).
 */

#include <string.h>

int cli_main(int argc, char **argv);

#ifdef QZ_WITH_RT_MAIN
int rt_main_entry(int argc, char **argv);
#endif

int main(int argc, char **argv)
{
#ifdef QZ_WITH_RT_MAIN
    /* RT process mode (child spawned by the parent): --qzjs-worker / --qzjs-rt-server */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--qzjs-worker") == 0 ||
            strcmp(argv[i], "--qzjs-rt-server") == 0) {
            return rt_main_entry(argc, argv);
        }
    }
#endif
    /* Default: CLI interactive/script/-e/REPL */
    return cli_main(argc, argv);
}
