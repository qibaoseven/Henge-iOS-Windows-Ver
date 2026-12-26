/* Windows CI harness stubs for the pieces that are macOS-only: CoreAudio,
   WebDAV share, SLIRP (the harness runs with --no-net), and the Metal
   presenter (replaced by a plain BMP writer so the diag screenshots can be
   looked at). */
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <windows.h>

#include "winvm.h"
#include "audio_mac.h"
#include "share.h"
#include "net_slirp.h"
#include "fb_display.h"
#include "virtio_gpu3d.h"

/* ---- virtio-gpu 3D (AppleVM) ---- */
void hv_vgpu3d_set_window(void *mem, uint64_t size) { (void)mem; (void)size; }
struct HvVgpu3d *hv_vgpu3d_create(struct HvVirtioGpu *g) { (void)g; return 0; }
uint64_t hv_vgpu3d_features(struct HvVgpu3d *s) { (void)s; return 0; }
uint32_t hv_vgpu3d_num_capsets(struct HvVgpu3d *s) { (void)s; return 0; }
uint64_t hv_vgpu3d_hostmem_size(struct HvVgpu3d *s) { (void)s; return 0; }
void hv_vgpu3d_kick(struct HvVgpu3d *s) { (void)s; }
void hv_vgpu3d_cursor(struct HvVgpu3d *s, uint32_t res) { (void)s; (void)res; }
void hv_vgpu3d_reset(struct HvVgpu3d *s) { (void)s; }
void hv_vgpu3d_bar_update(struct HvVgpu3d *s) { (void)s; }
int hv_vgpu3d_describe(struct HvVgpu3d *s, char *buf, unsigned len) { (void)s; (void)buf; (void)len; return -1; }

/* ---- audio ---- */
void hv_audio_attach_hda(HvHda *hda) { (void)hda; }
void hv_audio_shutdown(void) {}
void hv_audio_attach(HvVirtioSnd *d) { (void)d; }

/* ---- share / network ---- */
uint64_t hv_net_tx_frames, hv_net_rx_frames;
int hv_share_start(const char *folder, const char *socket_path, const char *agent) { (void)folder; (void)socket_path; (void)agent; return -1; }
void hv_net_set_share_socket(const char *path) { (void)path; }
int hv_net_attach(HvMachine *m, HvVirtioNet *n) { (void)m; (void)n; return -1; }
void hv_net_poll(void) {}
void hv_net_add_hostfwd(int host_port, int guest_port) { (void)host_port; (void)guest_port; }

/* ---- display ---- */
void hv_fb_metal_set_layer(HvFbDisplay *fb, void *ca_metal_layer) { (void)fb; (void)ca_metal_layer; }
static int g_fps = 60;
void hv_fb_metal_set_fps(int fps) { g_fps = fps; }
int hv_fb_metal_fps(void) { return g_fps; }
static uint64_t g_frames;
uint64_t hv_fb_metal_frames(HvFbDisplay *fb) { (void)fb; return __atomic_add_fetch(&g_frames, 1, __ATOMIC_RELAXED); }

/* BMP (24-bit bottom-up) instead of PNG; the diag files keep their .png names. */
int hv_fb_save_png(HvFbDisplay *fb, const char *path) {
    const uint8_t *px = NULL;
    uint32_t w = 0, h = 0, stride = 0;
    if (!fb || hv_fb_display_get_frame(fb, &px, &w, &h, &stride) != 0 || !px || !w || !h) return -1;
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    uint32_t row = (w * 3 + 3) & ~3u;
    uint32_t imgsize = row * h;
    uint8_t hdr[54] = {'B', 'M'};
    uint32_t fsize = 54 + imgsize;
    memcpy(hdr + 2, &fsize, 4);
    uint32_t off = 54; memcpy(hdr + 10, &off, 4);
    uint32_t hs = 40; memcpy(hdr + 14, &hs, 4);
    memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4);
    uint16_t planes = 1, bpp = 24; memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
    memcpy(hdr + 34, &imgsize, 4);
    fwrite(hdr, 1, 54, f);
    uint8_t *r = calloc(1, row);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *s = px + (size_t)(h - 1 - y) * stride;
        for (uint32_t x = 0; x < w; x++) { r[x * 3] = s[x * 4]; r[x * 3 + 1] = s[x * 4 + 1]; r[x * 3 + 2] = s[x * 4 + 2]; }
        fwrite(r, 1, row, f);
    }
    free(r);
    fclose(f);
    return 0;
}

/* ---- POSIX file calls on top of the Win32 handle ---- */
ssize_t pread(int fd, void *buf, size_t n, long long off) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)(uint64_t)off;
    ov.OffsetHigh = (DWORD)((uint64_t)off >> 32);
    DWORD got = 0;
    if (!ReadFile(h, buf, (DWORD)n, &got, &ov)) return -1;
    return (ssize_t)got;
}

ssize_t pwrite(int fd, const void *buf, size_t n, long long off) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)(uint64_t)off;
    ov.OffsetHigh = (DWORD)((uint64_t)off >> 32);
    DWORD put = 0;
    if (!WriteFile(h, buf, (DWORD)n, &put, &ov)) return -1;
    return (ssize_t)put;
}

int fsync(int fd) { return _commit(fd); }
