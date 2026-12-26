/* Headless host for Windows arm64 (CI harness): the same engine as the iPad app,
   built with llvm-mingw and driven from the command line. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "winvm.h"

static HvWinVmConfig cfg;
static int timeout_sec;
static volatile int stop_flag;

static void on_sig(int sig) { (void)sig; stop_flag = 1; hv_winvm_stop(); }

static DWORD WINAPI timer_thread(LPVOID unused) {
    (void)unused;
    for (int i = 0; i < timeout_sec && !stop_flag; i++) {
        Sleep(1000);
        if (i % 10 == 9) fflush(stderr);
    }
    if (!stop_flag) {
        fprintf(stderr, "\nwinvm: timeout (%ds) reached - stopping VM.\n", timeout_sec);
        fflush(stderr);
        hv_winvm_stop();
    }
    return 0;
}

static void usage(const char *p) {
    fprintf(stderr, "usage: %s --code code.fd --vars vars.fd [--disk img] [--cd0 iso] [--cd1 iso] [--cd2 iso] [--cpus N] [--ram MB] [--stats S] [--log L] [--timeout S]\n", p);
    exit(2);
}

int main(int argc, char **argv) {
    cfg.ncpus = 4;
    cfg.ram_mb = 4096;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--no-net")) { cfg.no_net = 1; continue; }
        if (!strcmp(argv[i], "--help") || i + 1 >= argc) usage(argv[0]);
        if (!strcmp(argv[i], "--code")) cfg.code_fd = argv[++i];
        else if (!strcmp(argv[i], "--vars")) cfg.vars_fd = argv[++i];
        else if (!strcmp(argv[i], "--disk")) cfg.disk0 = argv[++i];
        else if (!strcmp(argv[i], "--disk1")) cfg.disk1 = argv[++i];
        else if (!strcmp(argv[i], "--cd0")) cfg.cd0 = argv[++i];
        else if (!strcmp(argv[i], "--cd1")) cfg.cd1 = argv[++i];
        else if (!strcmp(argv[i], "--cd2")) cfg.cd2 = argv[++i];
        else if (!strcmp(argv[i], "--cpus")) cfg.ncpus = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ram")) cfg.ram_mb = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--stats")) cfg.stats_interval = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--log")) cfg.log = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--timeout")) timeout_sec = atoi(argv[++i]);
        else usage(argv[0]);
    }
    if (!cfg.code_fd || !cfg.vars_fd) usage(argv[0]);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    char err[512] = {0};
    if (hv_winvm_create(&cfg, err, sizeof err) != 0) {
        fprintf(stderr, "winvm: failed to create VM: %s\n", err);
        return 1;
    }
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    if (timeout_sec > 0) CreateThread(NULL, 0, timer_thread, NULL, 0, NULL);
    fprintf(stderr, "winvm: starting headless (%d vCPUs, %llu MB RAM)...\n", cfg.ncpus, (unsigned long long)cfg.ram_mb);
    hv_winvm_start(0, NULL);
    int r = hv_winvm_run_cpu0();
    fprintf(stderr, "\nwinvm: stopped (%s)\n", stop_flag ? "timeout" : hv_winvm_reason_name(r));
    hv_winvm_flush_disks();
    return 0;
}
