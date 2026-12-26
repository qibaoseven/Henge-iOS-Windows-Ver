#!/bin/sh
# Build the headless Windows arm64 harness (build/win/winvm.exe) with llvm-mingw.
#   WIN_CC  cross compiler (default: aarch64-w64-mingw32-clang)
#   B    output directory (default: build/win)
#
# The engine is the same C core as on the iPad; host/win_compat holds shims for
# the handful of macOS/POSIX calls (mach_absolute_time, mmap, os_unfair_lock...),
# and host/win_stubs.c replaces CoreAudio, SLIRP, the WebDAV share and Metal.
set -e
CC=${WIN_CC:-aarch64-w64-mingw32-clang}
B=${B:-build/win}
CFLAGS=${CFLAGS:--O2 -g}
INC="-include host/win_compat/win_force.h -Ihost/win_compat -Icore -Ihost -Idevices -Idevices/halo3d -D_WIN32_WINNT=0x0A00"
mkdir -p "$B"

SRC="
core/classify.c core/operands.c core/translate.c core/dispatch.c core/mmu.c core/memop.c
core/exception.c core/sysreg.c core/machine.c
host/jit_region.c host/disk.c host/winvm.c host/win_stubs.c host/main_win.c
devices/acpi.c devices/fb_display.c devices/fdt.c devices/fw_cfg.c devices/gicv3.c devices/hda.c
devices/nvme.c devices/pcie.c devices/pflash.c devices/pl011.c devices/pl031.c devices/pl061.c devices/timer.c
devices/virtio.c devices/virtio_blk.c devices/virtio_input.c devices/virtio_net.c devices/virtio_snd.c devices/virtio_gpu.c
devices/winvirt.c devices/xhci.c devices/usb_storage.c devices/xhci_trace.c
devices/halo3d/virtio_gpu.c devices/halo3d/gpu_renderer.c devices/halo3d/gpu_renderer_virgl.c
"

OBJ=""
for f in $SRC; do
    o="$B/$(echo "$f" | sed 's|/|_|g; s|\.c$|.o|')"
    OBJ="$OBJ $o"
    "$CC" -std=gnu11 $CFLAGS $INC -c "$f" -o "$o"
done
"$CC" -c host/enter.S -o "$B/enter.o"
OBJ="$OBJ $B/enter.o"
"$CC" $CFLAGS $OBJ -o "$B/winvm.exe" -static -lws2_32 -lpthread
ls -l "$B/winvm.exe"