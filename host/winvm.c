/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "winvm.h"

#include <CoreFoundation/CoreFoundation.h>
#include <TargetConditionals.h>
#include <os/lock.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <signal.h>
#include <stdatomic.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/ucontext.h>
#endif
#include <time.h>
#include <unistd.h>

#include "audio_mac.h"
#include "dispatch.h"
#include "net_slirp.h"
#include "share.h"
#include "halo3d/virtio_gpu.h"
#include "halo3d/gpu_renderer.h"

static HvMachine m;
static HvCpu cpus[HV_MAX_CPUS];
static pthread_t sec_threads[HV_MAX_CPUS];
static int ncpus = 1;
static HvWinVirt board;
static HvDisk disk0 = {.fd = -1};
static HvDisk disk1 = {.fd = -1};
static int net_on;
static int share_on;
static _Atomic int stop_requested;

static os_unfair_lock display_lock = OS_UNFAIR_LOCK_INIT;
static CFTypeRef display_layer;
static int display_layer_set;
static _Atomic(HvFbDisplay *) display_fb;

static void (*exit_cb)(int reason);

static double vm_t0;
static double vm_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int hv_winvm_share_up(void) { return share_on; }
HvMachine *hv_winvm_machine(void) { return &m; }
HvWinVirt *hv_winvm_board(void) { return &board; }

const char *hv_winvm_reason_name(int r) {
    switch (r) {
    case HV_EXIT_HALT: return "halt";
    case HV_EXIT_WFI: return "wfi with nothing to wake it";
    case HV_EXIT_UNSUPPORTED: return "unsupported instruction";
    case HV_EXIT_FAULT_LOOP: return "fault loop on exception vector";
    default: return "other";
    }
}

static void board_poll(void) {
    if (net_on) hv_net_poll();
}

static int fail(char *err, size_t n, const char *msg) {
    if (err && n) snprintf(err, n, "%s", msg);
    return -1;
}

#if defined(_WIN32)
#include <windows.h>
static LONG CALLBACK win_veh(PEXCEPTION_POINTERS ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    uint64_t rip = (uint64_t)ep->ContextRecord->Pc;
    uint64_t rx = (uint64_t)(uintptr_t)m.jit.base;
    uint64_t size = (uint64_t)m.jit.capacity * 4;
    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_PRIV_INSTRUCTION || code == EXCEPTION_DATATYPE_MISALIGNMENT ||
        code == EXCEPTION_SINGLE_STEP || code == STATUS_STACK_BUFFER_OVERRUN) {
        char mod[MAX_PATH] = "?"; const char *base = mod;
        HMODULE hm = NULL;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (const char *)(uintptr_t)rip, &hm) && hm) {
            GetModuleFileNameA(hm, mod, sizeof mod);
            base = strrchr(mod, '\\'); base = base ? base + 1 : mod;
        }
        fprintf(stderr, "winvm: VE %s+%llx x18=%llx x19=%llx x20=%llx x29=%llx\n", base,
                (unsigned long long)(rip - (uint64_t)(uintptr_t)hm),
                (unsigned long long)ep->ContextRecord->X[18], (unsigned long long)ep->ContextRecord->X[19],
                (unsigned long long)ep->ContextRecord->X[20], (unsigned long long)ep->ContextRecord->Fp);
        if (rip >= rx && rip < rx + size) {
            uint32_t *w = (uint32_t *)(uintptr_t)(rip - 16);
            fprintf(stderr, "winvm: jit around pc: %08x %08x %08x %08x [%08x] %08x %08x %08x\n",
                    w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
        }
        fprintf(stderr, "winvm: VE %lx host_pc=%llx (rx=%llx %+lld) addr=%p sp=%llx lr=%llx x0=%llx x1=%llx\n",
                (unsigned long)code, (unsigned long long)rip, (unsigned long long)rx,
                (long long)(rip - rx), (void *)ep->ExceptionRecord->ExceptionInformation[1],
                (unsigned long long)ep->ContextRecord->Sp, (unsigned long long)ep->ContextRecord->Lr,
                (unsigned long long)ep->ContextRecord->X[0], (unsigned long long)ep->ContextRecord->X[1]);
        for (int i = 0; i < ncpus; i++)
            fprintf(stderr, "  cpu %d: guest_pc=%llx el=%u\n", i, (unsigned long long)cpus[i].pc, cpus[i].el);
        fflush(stderr);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static void on_ill(int sig) {
    fprintf(stderr, "winvm: signal %d\n", sig);
    for (int i = 0; i < ncpus; i++)
        fprintf(stderr, "  cpu %d: guest_pc=%llx el=%u\n", i, (unsigned long long)cpus[i].pc, cpus[i].el);
    fflush(stderr);
    signal(sig, SIG_DFL);
}
#else
static struct sigaction prior_ill, prior_bus, prior_segv;
static void on_ill(int sig, siginfo_t *info, void *ctx) {
    ucontext_t *uc = ctx;
    uint64_t pc = uc->uc_mcontext->__ss.__pc;
    uint64_t rx = (uint64_t)(uintptr_t)m.jit.base;
    uint64_t size = (uint64_t)m.jit.capacity * 4;
    int in_rx = pc >= rx && pc < rx + size;
    if (sig == SIGILL || in_rx) {
        fprintf(stderr, "winvm: signal %d in JIT: host_pc=%llx (rx=%llx +%lld) addr=%p\n",
                sig, (unsigned long long)pc, (unsigned long long)rx, (long long)(pc - rx), info->si_addr);
        for (int i = 0; i < ncpus; i++) {
            fprintf(stderr, "  cpu %d: guest_pc=%llx el=%u sctlr=%llx\n",
                    i, (unsigned long long)cpus[i].pc, cpus[i].el, (unsigned long long)cpus[i].sctlr_el1);
        }
        fflush(stderr);
    }
    struct sigaction *prior = sig == SIGILL ? &prior_ill : sig == SIGBUS ? &prior_bus : &prior_segv;
    sigaction(sig, prior, NULL);
}
#endif

/* The iOS sampling profiler (host/prof_ios.c, HV_PROF_IOS): every guest CPU thread registers itself. */
void (*hv_prof_register)(void);
#if TARGET_OS_IPHONE
void hv_prof_ios_start(void);
#endif

static void prepare_cpu_thread(void) {
    if (hv_prof_register) hv_prof_register();
    static __thread int done;
    if (done) return;
    done = 1;
#if !defined(_WIN32)
    stack_t ss = {.ss_sp = malloc(1u << 16), .ss_size = 1u << 16, .ss_flags = 0};
    if (ss.ss_sp) sigaltstack(&ss, NULL);
    sigset_t set;
    sigfillset(&set);
    sigdelset(&set, SIGSEGV);
    sigdelset(&set, SIGBUS);
    sigdelset(&set, SIGILL);
    sigdelset(&set, SIGTRAP);
    sigdelset(&set, SIGFPE);
    pthread_sigmask(SIG_BLOCK, &set, NULL);
#endif

    const char *q = getenv("HV_QOS");
#if TARGET_OS_IPHONE
    /* Schedule guest vCPUs on P-cores while staying strictly below UI (USER_INTERACTIVE) */
    qos_class_t c = QOS_CLASS_USER_INITIATED;
#else
    qos_class_t c = QOS_CLASS_USER_INTERACTIVE;
#endif
    if (q && !strcmp(q, "ui")) c = QOS_CLASS_USER_INTERACTIVE;
    else if (q && !strcmp(q, "init")) c = QOS_CLASS_USER_INITIATED;
    else if (q && !strcmp(q, "default")) c = QOS_CLASS_DEFAULT;
    if (c != QOS_CLASS_DEFAULT) pthread_set_qos_class_self_np(c, 0);
}

void hv_winvm_set_display_layer(void *layer) {
    CFTypeRef retained = layer ? CFRetain(layer) : NULL;
    os_unfair_lock_lock(&display_lock);
    CFTypeRef previous = display_layer;
    display_layer = retained;
    display_layer_set = 1;
    HvFbDisplay *fb = atomic_load_explicit(&display_fb, memory_order_acquire);
    if (fb) hv_fb_metal_set_layer(fb, layer);
    os_unfair_lock_unlock(&display_lock);
    if (previous) CFRelease(previous);
}

int hv_winvm_display_size(uint32_t *w, uint32_t *h) {
    HvFbDisplay *fb = atomic_load_explicit(&display_fb, memory_order_acquire);
    if (!fb) return -1;
    const uint8_t *px = NULL;
    uint32_t fw = 0, fh = 0, st = 0;
    if (hv_fb_display_get_frame(fb, &px, &fw, &fh, &st) != 0) return -1;
    if (w) *w = fw;
    if (h) *h = fh;
    return 0;
}

uint64_t hv_winvm_display_frames(void) {
    HvFbDisplay *fb = atomic_load_explicit(&display_fb, memory_order_acquire);
    return fb ? hv_fb_metal_frames(fb) : 0;
}

int hv_winvm_gpu_status(char *buf, unsigned len) {
    if (board.gpu_halo) {
        if (buf && len) snprintf(buf, len, "halo3d (HvGpuRenderer, virglrenderer %s)",
                                 hv_gpu_renderer_virgl() ? "linked" : "not linked: 2D only");
        return 0;
    }
    return hv_virtio_gpu_describe(board.gpu, buf, len);
}

void hv_winvm_set_preferred_display(uint32_t w, uint32_t h) {
    if (board.gpu_halo) {
        hv_virtio_gpu_halo_set_preferred((HvVirtioGpuHalo *)board.gpu_halo, w, h);
        return;
    }
    hv_virtio_gpu_set_preferred(board.gpu, w, h);
}

int hv_winvm_save_png(const char *path) {
    HvFbDisplay *fb = atomic_load_explicit(&display_fb, memory_order_acquire);
    return fb ? hv_fb_save_png(fb, path) : -1;
}

int hv_winvm_create(const HvWinVmConfig *c, char *err, size_t errlen) {
    if (!c || !c->code_fd || !c->vars_fd)
        return fail(err, errlen, "UEFI firmware (code.fd) and NVRAM (vars.fd) are required.");

    atomic_store(&stop_requested, 0);
    vm_t0 = vm_now();

#if defined(_WIN32)
    AddVectoredExceptionHandler(1, win_veh);
    signal(SIGILL, on_ill);
    signal(SIGSEGV, on_ill);
#else
    struct sigaction ill = {.sa_flags = SA_SIGINFO | SA_ONSTACK};
    ill.sa_sigaction = on_ill;
    sigaction(SIGILL, &ill, &prior_ill);
    sigaction(SIGBUS, &ill, &prior_bus);
    sigaction(SIGSEGV, &ill, &prior_segv);
    signal(SIGPIPE, SIG_IGN);
#endif

    HvDisk *d0_ptr = NULL, *d1_ptr = NULL;
    if (c->disk0 && *c->disk0) {
        if (hv_disk_open(&disk0, c->disk0, 0, 0) != 0) {
            fprintf(stderr, "winvm: primary disk open failed: path=%s errno=%d\n", c->disk0, errno);
            return fail(err, errlen, "Cannot open primary NVMe disk image.");
        }
        d0_ptr = &disk0;
    }
    if (c->disk1 && *c->disk1) {
        if (hv_disk_open(&disk1, c->disk1, 0, 1) != 0)
            return fail(err, errlen, "Cannot open secondary/installer disk image.");
        d1_ptr = &disk1;
    }

    size_t jit = c->jit_bytes ? c->jit_bytes : ((size_t)768 << 20);
    int r = c->jit_rx ? hv_machine_init_jit(&m, c->jit_rx, c->jit_rw, jit) : hv_machine_init(&m, jit);
    if (r != 0) return fail(err, errlen, "Cannot initialize ARM64 JIT region (is JIT active?).");

#if TARGET_OS_IPHONE
    /* Defer synchronous guest NVMe FLUSH fsyncs on iOS APFS NAND; explicit host checkpoints call hv_disk_sync(). */
    if (!getenv("HV_FLUSH")) hv_knob[HV_K_FLUSH] = 1;
#endif

    m.log = c->log;
    m.stats_interval = c->stats_interval;
    if (getenv("HV_SLOW_MEM")) m.slow_mem = 1;
    ncpus = c->ncpus < 1 ? 1 : c->ncpus > HV_MAX_CPUS ? HV_MAX_CPUS : c->ncpus;
    m.big_lock_on = ncpus > 1 && getenv("HV_BIG_LOCK") != NULL;

    uint64_t ram_bytes = (c->ram_mb ? c->ram_mb : 4096ULL) << 20;
    static const uint8_t mac[6] = {0x02, 0x57, 0x49, 0x4e, 0x00, 0x01};
    if (hv_winvirt_create(&board, &m, cpus, ncpus, ram_bytes, c->prealloc_ram, c->code_fd, c->vars_fd,
                          d0_ptr, d1_ptr, mac, c->enable_sound) != 0) {
        return fail(err, errlen, "Cannot create virtual ARM64 Windows board (insufficient RAM or missing firmware).");
    }
    /* Installation media ride on xHCI ports 3..5 as USB CD-ROMs. Attach before any
       CPU starts so the firmware's first enumeration sees every tray. */
    if (c->cd0 && *c->cd0 && hv_winvirt_attach_cd(&board, c->cd0) != 0)
        return fail(err, errlen, "Cannot attach first CD image (cd0).");
    if (c->cd1 && *c->cd1 && hv_winvirt_attach_cd(&board, c->cd1) != 0)
        return fail(err, errlen, "Cannot attach second CD image (cd1).");
    if (c->cd2 && *c->cd2 && hv_winvirt_attach_cd(&board, c->cd2) != 0)
        return fail(err, errlen, "Cannot attach third CD image (cd2).");
    hv_winvirt_reset_cpu(&board);

    share_on = 0;
    if (c->share_dir && *c->share_dir && c->share_sock && *c->share_sock) {
        if (hv_share_start(c->share_dir, c->share_sock, NULL) == 0) {
            hv_net_set_share_socket(c->share_sock);
            share_on = 1;
        }
    }
    if (board.net && !c->no_net) {
        if (hv_net_attach(&m, board.net) == 0) net_on = 1;
        else fprintf(stderr, "winvm: user-mode SLIRP networking unavailable\n");
    }
    if (board.hda && c->enable_sound) hv_audio_attach_hda(board.hda);
    board.poll = board_poll;

    os_unfair_lock_lock(&display_lock);
    if (display_layer_set && board.fb) hv_fb_metal_set_layer(board.fb, (void *)display_layer);
    atomic_store_explicit(&display_fb, board.fb, memory_order_release);
    os_unfair_lock_unlock(&display_lock);

    return 0;
}

/* halowin-applevm bring-up aid (HV_DIAG=0 turns it off): once a second, what the
   guest paints into the framebuffer vs. how many frames actually reach the screen,
   plus a PNG of every new non-black picture into HV_DIAG_DIR (default: the folder
   holding HV_PVG_TRACE_FILE, i.e. the app's Documents). The PNGs are a ring of 48
   slots (diag-00.png .. diag-47.png, overwritten oldest-first) so that an animated
   screen early on (the TianoCore spinner) cannot use up the budget and the final
   picture is always kept; a picture unchanged for 30 s is also saved as diag-stall.png. */
static void *diag_thread(void *unused) {
    (void)unused;
    char dir[768] = "";
    const char *d = getenv("HV_DIAG_DIR");
    if (d && *d) snprintf(dir, sizeof dir, "%s", d);
    else if ((d = getenv("HV_PVG_TRACE_FILE")) != NULL) {
        snprintf(dir, sizeof dir, "%s", d);
        char *slash = strrchr(dir, '/');
        if (slash) *slash = 0;
    }
    uint64_t last_hash = 0;
    int saved = 0;
    int same = 0;
    for (int sec = 1; sec <= 3600 && !atomic_load_explicit(&stop_requested, memory_order_relaxed); sec++) {
        sleep(1);
        HvFbDisplay *fb = atomic_load_explicit(&display_fb, memory_order_acquire);
        uint64_t frames = fb ? hv_fb_metal_frames(fb) : 0;
        const uint8_t *px = NULL;
        uint32_t w = 0, h = 0, stride = 0;
        int ok = fb ? hv_fb_display_get_frame(fb, &px, &w, &h, &stride) : -1;
        uint64_t hash = 1469598103934665603ull;
        uint32_t lit = 0;
        if (ok == 0 && px && stride) {
            uint32_t stepy = h > 64 ? h / 64 : 1;
            for (uint32_t y = 0; y < h; y += stepy) {
                const uint8_t *row = px + (size_t)y * stride;
                for (uint32_t x = 0; x < w; x += 16) {
                    uint32_t p = (uint32_t)row[x * 4] | (uint32_t)row[x * 4 + 1] << 8 | (uint32_t)row[x * 4 + 2] << 16;
                    if (p & 0x00f8f8f8u) lit++;
                    hash = (hash ^ p) * 1099511628211ull;
                }
            }
        }
        if (ok == 0)
            fprintf(stderr, "winvm-diag[%3ds]: wall=%.0fs frames=%llu fb=%ux%u lit=%u hash=%llx pc0=%llx el%u\n", sec,
                    vm_now() - vm_t0, (unsigned long long)frames, w, h, lit, (unsigned long long)hash,
                    (unsigned long long)cpus[0].pc, cpus[0].el);
        else
            fprintf(stderr, "winvm-diag[%3ds]: wall=%.0fs frames=%llu fb=none\n", sec, vm_now() - vm_t0,
                    (unsigned long long)frames);
        /* Every vCPU's pc once a second: the STALL line below only fires when the
           picture is frozen, and an animated spinner hides where the other CPUs are. */
        if (ok == 0) {
            char cbus[256] = "";
            size_t cbl = 0;
            for (int ci = 0; ci < ncpus && cbl + 32 < sizeof cbus; ci++)
                cbl += (size_t)snprintf(cbus + cbl, sizeof cbus - cbl, " c%d=%llx/el%u", ci,
                                        (unsigned long long)cpus[ci].pc, cpus[ci].el);
            fprintf(stderr, "winvm-cpu[%3ds]:%s\n", sec, cbus);
        }
        fflush(stderr);
        /* One line a second of what the block devices are being asked for, so a
           long boot screen can be told apart: "slow disk" vs "just waiting". */
        {
            static uint64_t p_cd_cmd[HV_CD_TRAYS], p_cd_b[HV_CD_TRAYS], p_nv_r[2], p_nv_w[2];
            for (int t = 0; t < HV_CD_TRAYS; t++) {
                HvUsbCd *cd = board.usb ? &board.usb->cd[t] : NULL;
                if (!cd || !cd->present) continue;
                uint64_t c = cd->st_read_cmds, bsum = cd->st_read_bytes;
                fprintf(stderr, "winvm-io[%3ds]: cd%d READ cmds=%llu (+%llu) bytes=%llu (+%llu) last_lba=%u nblk=%u\n",
                        sec, t + 1, (unsigned long long)c, (unsigned long long)(c - p_cd_cmd[t]),
                        (unsigned long long)bsum, (unsigned long long)(bsum - p_cd_b[t]), cd->st_last_lba,
                        cd->st_last_nblk);
                p_cd_cmd[t] = c;
                p_cd_b[t] = bsum;
            }
            HvNvme *nv[2] = {board.nvme0, board.nvme1};
            for (int k = 0; k < 2; k++) {
                if (!nv[k]) continue;
                uint64_t r = nv[k]->rd_bytes, w = nv[k]->wr_bytes;
                if (r != p_nv_r[k] || w != p_nv_w[k] || sec == 2)
                    fprintf(stderr, "winvm-io[%3ds]: nvme%d rd=%llu (+%llu) wr=%llu (+%llu)\n", sec, k, (unsigned long long)r,
                            (unsigned long long)(r - p_nv_r[k]), (unsigned long long)w, (unsigned long long)(w - p_nv_w[k]));
                p_nv_r[k] = r;
                p_nv_w[k] = w;
            }
        }
        /* Same picture for half a minute: say so loudly, with where CPU 0 is. */
        if (ok == 0 && hash == last_hash) same++;
        else same = 0;
        if (same > 0 && same % 30 == 0) {
            char cbus[256] = "";
            size_t cbl = 0;
            for (int ci = 0; ci < ncpus && cbl + 32 < sizeof cbus; ci++)
                cbl += (size_t)snprintf(cbus + cbl, sizeof cbus - cbl, " c%d=%llx/el%u", ci,
                                        (unsigned long long)cpus[ci].pc, cpus[ci].el);
            fprintf(stderr, "winvm-diag: STALL picture unchanged for %ds: frames=%llu:%s\n", same,
                    (unsigned long long)frames, cbus);
            if (dir[0]) {
                char path[1024];
                snprintf(path, sizeof path, "%s/diag-stall.png", dir);
                hv_fb_save_png(fb, path);
            }
        }
        if (dir[0] && ok == 0 && lit && hash != last_hash) {
            char path[1024];
            int slot = saved % 48;
            snprintf(path, sizeof path, "%s/diag-%02d.png", dir, slot);
            int pr = hv_fb_save_png(fb, path);
            fprintf(stderr, "winvm-diag: screenshot %s (wall=%.0fs slot=%d) %s\n", path, vm_now() - vm_t0, slot,
                    pr == 0 ? "saved" : "FAILED");
            fflush(stderr);
            if (pr == 0) {
                last_hash = hash;
                saved++;
            }
        }
    }
    return NULL;
}

static void *kicker_thread(void *unused) {
    (void)unused;
    while (!atomic_load_explicit(&stop_requested, memory_order_relaxed)) {
#if TARGET_OS_IPHONE
        usleep(2500);
#else
        usleep(1000);
#endif
        hv_machine_kick_all(&m);
    }
    return NULL;
}

static void *secondary_thread(void *arg) {
    HvCpu *c = arg;
    prepare_cpu_thread();
    int r = hv_run(c);
    if (!c->halted) {
        fprintf(stderr, "winvm: cpu %u stopped (%s) at pc=%llx el=%u\n",
                c->index, hv_winvm_reason_name(r), (unsigned long long)c->pc, c->el);
    }
    return NULL;
}

static void spawn_secondaries(void) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8u << 20);
    for (int i = 1; i < ncpus; i++) {
        pthread_create(&sec_threads[i], &attr, secondary_thread, &cpus[i]);
    }
    pthread_attr_destroy(&attr);
}

static void join_secondaries(void) {
    for (int i = 1; i < ncpus; i++) {
        cpus[i].halted = 1;
        hv_cpu_wake(&cpus[i]);
    }
    hv_machine_kick_all(&m);
    for (int i = 1; i < ncpus; i++) {
        if (sec_threads[i]) {
            pthread_join(sec_threads[i], NULL);
            sec_threads[i] = 0;
        }
    }
}

void hv_winvm_set_paused(int paused) {
    __atomic_store_n(&m.paused, paused ? 1 : 0, __ATOMIC_RELEASE);
    if (paused) hv_machine_kick_all(&m);
    else for (int i = 0; i < ncpus; i++) hv_cpu_wake(&cpus[i]);
}

void hv_winvm_flush_disks(void) {
    if (disk0.fd >= 0) hv_disk_sync(&disk0);
}

int hv_winvm_run_cpu0(void) {
#if TARGET_OS_IPHONE
    hv_prof_ios_start(); /* before the CPU threads start, so they all register */
#endif
    prepare_cpu_thread();
    for (;;) {
        int r = hv_run(&cpus[0]);
        hv_winvm_flush_disks();
        /* PSCI SYSTEM_RESET sets halted == 2: perform warm reboot without tearing down RAM/JIT! */
        if (cpus[0].halted == 2 && !atomic_load(&stop_requested)) {
            fprintf(stderr, "winvm: guest requested PSCI SYSTEM_RESET — rebooting...\n");
            join_secondaries();
            /* Reset GIC, ITS, PCIe, and pflash state for warm reboot */
            if (board.gic) {
                pthread_mutex_lock(&board.gic->mu);
                board.gic->ctlr = 0;
                memset(board.gic->enabled, 0, sizeof board.gic->enabled);
                memset(board.gic->latch, 0, sizeof board.gic->latch);
                memset(board.gic->level, 0, sizeof board.gic->level);
                memset(board.gic->active, 0, sizeof board.gic->active);
                memset(board.gic->spi_on, 0, sizeof board.gic->spi_on);
                for (int c = 0; c < HV_MAX_CPUS; c++) {
                    memset(&board.gic->cpu[c], 0, sizeof board.gic->cpu[c]);
                    board.gic->cpu[c].waker = 6;
                    for (int q = 0; q < 16; q++) board.gic->cpu[c].edge[q] = 1;
                    m.percpu[c].irq_line = 0;
                    m.percpu[c].fiq_line = 0;
                }
                pthread_mutex_unlock(&board.gic->mu);
            }
            hv_gicv3_its_reset(board.its);
            hv_pcie_reset(board.pcie);
            if (board.flash1) {
                board.flash1->cmd = 0xff;
                board.flash1->wcycle = 0;
                board.flash1->status = 0x80;
            }
            if (board.fb) board.fb->active = 0;
            hv_virtio_gpu_reset(board.gpu);
            hv_winvirt_reset_cpu(&board);
            m.flush_pending = 1;
            spawn_secondaries();
            continue;
        }
        return r;
    }
}

static void *cpu0_thread(void *unused) {
    (void)unused;
    int r = hv_winvm_run_cpu0();
    fprintf(stderr, "winvm: cpu 0 returned %d (%s) after %.1fs: halted=%u pc=%llx el=%u\n", r, hv_winvm_reason_name(r),
            vm_now() - vm_t0, cpus[0].halted, (unsigned long long)cpus[0].pc, cpus[0].el);
    fflush(stderr);
    atomic_store(&stop_requested, 1);
    join_secondaries();
    if (exit_cb) exit_cb(r);
    return NULL;
}

void hv_winvm_start(int spawn_cpu0, void (*on_exit)(int reason)) {
    exit_cb = on_exit;
    const char *dg = getenv("HV_DIAG");
    if (!dg || strcmp(dg, "0") != 0) {
        pthread_t dt;
        if (pthread_create(&dt, NULL, diag_thread, NULL) == 0) pthread_detach(dt);
    }
    spawn_secondaries();
    pthread_t kt;
    pthread_create(&kt, NULL, kicker_thread, NULL);
    pthread_detach(kt);
    if (spawn_cpu0) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 8u << 20);
        pthread_t ct;
        pthread_create(&ct, &attr, cpu0_thread, NULL);
        pthread_detach(ct);
        pthread_attr_destroy(&attr);
    }
}

void hv_winvm_stop(void) {
    atomic_store(&stop_requested, 1);
    hv_audio_shutdown();
    for (int i = 0; i < ncpus; i++) cpus[i].halted = 3;
    hv_machine_kick_all(&m);
    for (int i = 0; i < ncpus; i++) hv_cpu_wake(&cpus[i]);
    hv_winvm_flush_disks();
}

void hv_winvm_power_button(void) {
    hv_winvirt_power_button(&board);
}

/* Bytes typed into the guest's serial console (Linux: its login on ttyAMA0). Waits while the
   UART's receive FIFO is full; the guest drains it at its own pace. */
void hv_winvm_serial_send(const char *bytes, size_t n) {
    if (!board.uart) return;
    for (size_t i = 0; i < n && !atomic_load_explicit(&stop_requested, memory_order_relaxed);) {
        hv_dev_lock(&m);
        int ok = hv_pl011_receive(board.uart, (uint8_t)bytes[i]);
        hv_dev_unlock(&m);
        if (ok) i++;
        else usleep(2000);
    }
}

void hv_winvm_key_hid(uint8_t usage, int down) {
    if (board.usb) hv_xhci_key(board.usb, usage, down);
}

void hv_winvm_key_linux(uint16_t code, int down) {
    if (board.usb) hv_xhci_key_linux(board.usb, code, down);
}

void hv_winvm_tablet(double x_norm, double y_norm, uint8_t buttons, int8_t wheel) {
    if (!board.usb) return;
    if (x_norm < 0.0) x_norm = 0.0;
    if (x_norm > 1.0) x_norm = 1.0;
    if (y_norm < 0.0) y_norm = 0.0;
    if (y_norm > 1.0) y_norm = 1.0;
    int ax = (int)(x_norm * 32767.0 + 0.5);
    int ay = (int)(y_norm * 32767.0 + 0.5);
    hv_xhci_tablet(board.usb, ax, ay, buttons, wheel);
}

void hv_winvm_send_ctrl_alt_del(void) {
    if (!board.usb) return;
    /* Left Ctrl (0xe0), Left Alt (0xe2), Delete (0x4c) */
    hv_xhci_key(board.usb, 0xe0, 1);
    hv_xhci_key(board.usb, 0xe2, 1);
    hv_xhci_key(board.usb, 0x4c, 1);
    hv_xhci_key(board.usb, 0x4c, 0);
    hv_xhci_key(board.usb, 0xe2, 0);
    hv_xhci_key(board.usb, 0xe0, 0);
}

void hv_winvm_usb_stats(int *kbd_ready, int *tab_ready, uint64_t *delivered) {
    HvXhci *x = board.usb;
    if (!x) {
        if (kbd_ready) *kbd_ready = 0;
        if (tab_ready) *tab_ready = 0;
        if (delivered) *delivered = 0;
        return;
    }
    pthread_mutex_lock(&x->mu);
    int ks = x->kbd_slot;
    int ts = x->tab_slot;
    if (kbd_ready) *kbd_ready = (ks >= 1 && ks <= HV_XHCI_SLOTS && x->slots[ks].ep_running[3]) ? 1 : 0;
    if (tab_ready) *tab_ready = (ts >= 1 && ts <= HV_XHCI_SLOTS && x->slots[ts].ep_running[3]) ? 1 : 0;
    if (delivered) *delivered = x->delivered;
    pthread_mutex_unlock(&x->mu);
}

void hv_winvm_engine_stats(uint64_t *jit_used_bytes, uint64_t *jit_cap_bytes,
                           uint64_t *jit_full_flushes, uint64_t *wfi_ticks) {
    if (jit_used_bytes) *jit_used_bytes = (uint64_t)m.jit.used * 4ull;
    if (jit_cap_bytes) *jit_cap_bytes = (uint64_t)m.jit.capacity * 4ull;
    if (jit_full_flushes) *jit_full_flushes = m.stats.flush_full;
    if (wfi_ticks) *wfi_ticks = m.stats.wfi_ticks;
}
