# Henge iOS / Windows ARM64 — 交接 README

> 生成时间：2026-11-20（真机时间约 21:20）
> 交接对象：下一位接手这个仓库的 AI / 工程师
> 仓库：`qibaoseven/Henge-iOS-Windows-Ver`（public，GPL-2.0；上游原型 `Leviidev/Henge`）
> 本机工作区：`/home/user/Doubao/chats/38454163739964930/Henge-iOS-Windows-Ver`
> **当前唯一完整状态 = 本工作区，不是 `git HEAD`。** 见下面「Git 状态」一节，先读再动手。

---

## 0. 一句话现状

xHCI 的 CD-ROM 枚举问题已经修好，并在真机 Build #16 上验证：`pe.iso`、`payload.iso`、`drivers.iso` 三个托盘都能在 UEFI 里看到（`FS0/FS1/FS2`，`BLK1/4/6`）。

现在的卡点是 **Windows PE 启动**：从 `FS0:\EFI\BOOT\BOOTAA64.EFI` 执行后只出现一个 `-`，然后不动；`FS0` 根目录只有 `EFI`，没有 `sources` / `boot` / `BCD`；用户说 `FS1` 里才有 `sources`、`boot`、`EFI`，准备改从 `FS1` 启动，但还没验证能否进 PE。

同时还有三件已改代码、未构建验证的事：

1. iOS 虚拟键盘的 UTM 风格功能键排（`WinKeyboard.swift` + `WinDisplay.swift`）。
2. 显示刷新卡顿的修复：`HV_FB_SIG_STEP` 从 512 改成 16，并修了 `fb_metal.m` 的 blit 参数。
3. `xhci_trace.c` 的默认静音过滤（默认不再每个 MMIO/poll 都写日志）。

用户现在不让发大日志（说超过 500 MB 不让发），所以后续不要要求用户上传完整日志；只让用户抓关键行或最后几千行。

---

## 1. 快速开始（新 AI 先做这 5 步）

```bash
cd /home/user/Doubao/chats/38454163739964930/Henge-iOS-Windows-Ver

# 1) 先看工作区状态：这里的 M / ?? 都是预期，不要 reset、不要 checkout
git status --short

# 2) 看本交接文档和现有构建说明
sed -n '1,240p' README-HANDOFF.md

# 3) 确认关键修复还在文件里
grep -n "bNumConfigurations" devices/xhci.c
grep -n "HV_FB_SIG_STEP" devices/fb_metal.m
ls -l devices/xhci_trace.c devices/xhci_trace.h ios/Henge/Windows/WinKeyboard.swift

# 4) 本地只做 C 语法检查（这台 Linux 没 clang / 没 swiftc，不能构建 iOS）
gcc -std=gnu11 -I devices -I core -I host -I compat -fsyntax-only devices/xhci.c
gcc -std=gnu11 -I devices -fsyntax-only devices/xhci_trace.c

# 5) 需要出 IPA 时走 GitHub Actions 手动构建，不要在 Linux 上硬编 iOS
```

本机没有 `clang`、没有 `swiftc`、没有 Xcode；iOS/UIKit 代码只能在 macOS runner 上验证。`gcc` 只够做 C 文件的语法检查。

---

## 2. Git 状态（非常重要）

当前：

- `git HEAD`：`c6c0f8f`（`xhci: deliver one port change event per tick`），**不包含**最终的 `bNumConfigurations` 修复。
- `origin/main`（本地 remote-tracking）：`e01a939`（`firmware on CI, and the driver disc in the bundle`），也**不包含**最新 xHCI 修复。
- 工作区里有大量未提交改动和未跟踪文件；这些改动才是当前真正跑过真机的状态。

所以：

- **不要把工作区 `git reset --hard` / `git checkout -- .`。**
- 不要以为 `HEAD` 或 `origin/main` 就是最新代码。
- 需要提交时，先 `git status`、`git diff` 看清，再决定提交范围。
- 远端历史上出现过 `b553d6a`（补 `bNumConfigurations`，blob `abd0355`）等提交，但本地 clone 的历史和远端并不同步；以工作区文件为准。

当前工作区改动概览（`git diff --stat`）：

```text
 .github/workflows/build-henge.yml        | 123 +-
 .github/workflows/firmware.yml          |  20 +-
 devices/fb_metal.m                      |  14 +-
 devices/pvg_metal.m                     | 2888 +--------------------
 devices/xhci.c                          | 106 +-
 host/winvm.c                            |  21 -
 ios/Henge/HengeApp.swift                |  68 +-
 ios/Henge/Native/henge-vm.c             | 424 +----
 ios/Henge/Windows/WinDisplay.swift      | 136 +-
 ios/Henge/Windows/WinInstallView.swift  |   9 +
 ios/Henge/Windows/WinSettingsView.swift |  12 +-
 ios/project.yml                         |   4 +-
 ios/scripts/package_ipa.sh              |   3 +-
 tools/build-firmware.sh                 |  23 +-
 tools/build_ios_restore.sh              |  16 +
 tools/stage-app-resources.sh            |   6 +-
```

未跟踪文件：

```text
devices/xhci_trace.c
devices/xhci_trace.h
ios/Henge/RootViewTab.swift
ios/Henge/Windows/WinKeyboard.swift
```

`devices/pvg_metal.m` 的 2888 行删除不是误删：Windows 方向已经不再走 ParavirtualizedGraphics，文件被有意留成空占位，避免 iOS 库继续链接旧路径。`ios/Henge/Native/henge-vm.c` 的大量删除也是旧 macOS-guest bridge 被 Windows bridge 取代后的清理。

---

## 3. 已经做完的事

### 3.1 xHCI：三个 CD-ROM 托盘枚举（已完成，真机验证）

**现象**

- 早期 UEFI `devices` 只有 xHCI、键盘、NVMe；`map -r` 只有 `BLK0`。
- `dh -d 81` 的 xHCI 子设备只有键盘，三个 ISO 托盘完全不见。
- Swift 层已经正确把 `pe.iso` / `payload.iso` / `drivers.iso` 的绝对路径传给 C 引擎，不是导入遗漏。

**第一轮修复（不是完整根因）**

- `bar_write()` 在固件写 `USBCMD.RUN` 时，一次性把 5 个 Port Status Change 事件都塞进 event ring；键盘处理完后固件只清一次 EINT，其余事件丢失。
- 新增 `port_event_sent[]`，`hv_xhci_poll()` 每 tick 只发一个 `CSC && !sent` 的端口事件，保证每个端口单独中断。
- Build #13 安装后仍然只看到键盘，说明这个修复只是必要条件，不是充分条件。

**全量 trace**

- 新增 `devices/xhci_trace.h` / `devices/xhci_trace.c`。
- 输出路径优先级：
  1. `HV_XHCI_TRACE_FILE`
  2. `$HOME/Documents/xhci-trace.log`
  3. `/tmp/xhci-trace.log`
- append 打开，每行毫秒级 monotonic 时间戳，立即 flush；初始化时在 stderr 打 `xhci trace: ...`。
- `devices/xhci.c` 插桩覆盖：`bar_read`、`bar_write`、`port_write`、`ports_connect_init`、`reset`、`event_to`、`port_event`、`ring_peek`、`control`、`cd_control`、`run_ep0`、`deliver_hid_in`、`run_ep_in`、`address_device`、`configure_endpoints`、`run_commands`、`cmd_completion`、`run_tray`（含 CBW 字段）、`hv_xhci_key`、`hv_xhci_key_linux`、`hv_xhci_tablet`、`hv_xhci_poll`、`hv_xhci_attach_cd`、`hv_xhci_detach_cd`、`hv_xhci_create`。

**trace 里的关键证据（Build #15，约 288k 行 / 19 MB）**

- 三个 ISO 都成功 attach：

```text
attach_cd tray=1 port=3 portsc=00020ee1 present=1 bytes=474615808
attach_cd tray=2 port=4 portsc=00020ee1 present=1 bytes=4735295488
attach_cd tray=3 port=5 portsc=00020ee1 present=1 bytes=2349056
```

- 固件对每个托盘都做了 `Enable Slot` → `Address Device`（port=3/4/5）→ 读 8 字节设备描述符 → 读 18 字节设备描述符：

```text
address_device slot=3 port=3 slot_ctx=00003008
cd_control port=3 type=80 req=06 value=0100 index=0000 len=8
cd_control port=3 type=80 req=06 value=0100 index=0000 len=18
```

- 然后只发一个 `Evaluate Context` 就转去下一个端口；**没有**读配置描述符、**没有** `SET_CONFIGURATION`、**没有** `Configure Endpoints`，整份 trace 的 `CBW` 计数为 0。

**真正根因**

`devices/xhci.c` 里的 `cd_device_desc[18]` 只写了 17 个初始化值，最后的 `bNumConfigurations` 被 C 自动补成 `0`。UEFI 读到“0 个配置”直接放弃设备，不再读配置描述符，也就不会发 SCSI 命令。键盘描述符最后一位是 `1`，所以键盘一直正常。

**修复**

```c
static const uint8_t cd_device_desc[18] = {
    ...
    1, 2, 3,    /* strings: manufacturer, product, serial */
    1           /* bNumConfigurations: without this UEFI sees zero configurations */
};
_Static_assert(sizeof cd_device_desc == 18, "USB device descriptor must be 18 bytes");
```

**验证（Build #16，commit `b553d6a`）**

21:08 的 UEFI 映射表：

```text
FS0 -> CD1c0a:;BLK2:
       PciRoot(0x0)/Pci(0x3,0x0)/USB(0x2,0x0)/CDROM(0x0)
FS1 -> HD1c0:;BLK3:
       .../USB(0x2,0x0)/VenMedia(C5BD4D42-1A76-4996-8956-73CDA326CD0A)
FS2 -> HD1d0:;BLK5:
       .../USB(0x3,0x0)/VenMedia(C5BD4D42-...)
```

另外：

```text
BLK0 = NVMe
BLK1 = USB(0x2)
BLK4 = USB(0x3)
BLK6 = USB(0x4)
```

三个 CD 托盘全部被 UEFI 认出来了，xHCI 主线完成。

---

### 3.2 PE 启动卡在 `-`（当前卡点，未解决）

21:12 截图和用户描述：

- 在 `FS0:\EFI\BOOT>` 执行 `BOOTAA64.EFI` 后，屏幕只显示一个 `-`，不再返回 Shell。
- `FS0:\` 的 `dir` 只有 `EFI` 一个目录，没有 `sources`、`boot`、`BCD`。
- `BOOTAA64.EFI` 为 968,096 字节。
- 用户后来发现 `FS1` 里有 `sources`、`boot`、`EFI`，并说 `FS1` 的 boot 也是 Windows PE，准备改从 `FS1` 的 `\EFI\BOOT\BOOTAA64.EFI` 启动；结果尚未确认。

初步判断：

- `FS0` 只是引导壳（boot shell），缺少 PE 所需的 `boot.wim` / `BCD`，bootmgr 没有可加载配置，卡在早期阶段是合理的。
- `FS1` 才可能是真正的 PE 介质；应从 `FS1` 启动验证。
- 但也要排除“PE 已经在跑、只是显示还停在 ramfb”的可能，见 3.3。

建议的下一步实测：

```text
FS1:
dir
dir EFI\BOOT
\EFI\BOOT\BOOTAA64.EFI
```

如果 `FS1` 没有 `BOOTAA64.EFI`，先 `dir /s` 找 `BOOTAA64.EFI` 和 `boot.wim`。不要删 `FS0`，它仍可能是引导入口。

---

### 3.3 GPU 自动切换：代码事实与当前怀疑

用户问的是：“是不是 Windows 已经启动了，但 GPU 没切到 virtio-gpu，所以显示还留在 UEFI 的 ramfb，看起来一直卡在 Shell？”

代码事实：

- `devices/winvirt.c` 同时创建 ramfb 和 virtio-gpu（除非 `display_kind == HV_DISPLAY_RAMFB`）：

```c
b->fb = hv_fb_display_create(m, b->fw_cfg);
if (b->display_kind != HV_DISPLAY_RAMFB)
    b->gpu = hv_virtio_gpu_create(m, b->pcie, b->fb);
```

- 两者共用 `HvFbDisplay` 的一个 scanout，谁最后设置谁生效。
- virtio-gpu 收到 `SET_SCANOUT` 时，`devices/virtio_gpu.c` 直接调：

```c
hv_fb_display_set_scanout(g->fb, r->pixels + ..., r->width, r->height, r->width * 4, fourcc);
```

- `hv_fb_display_set_scanout()` 会把 `fb_host` 换成 virtio resource 指针，并在指针/尺寸变化时标一整帧 dirty；Metal presenter 下一帧就自动读新源。

结论：

- **没有额外的“频道切换”逻辑需要 App 手动做。** 只要 Windows 侧的 virtio-gpu 驱动（`viogpudo`）发出 `SET_SCANOUT`，显示会自动切过去。
- 如果还停在 UEFI Shell 的 `-`，更像是 **Windows PE 还没有走到 `SET_SCANOUT`**，而不是“切了但没显示”。
- 最直接的证据是 `henge-native.log` / stderr 里有没有：

```text
virtio-gpu: scanout 0 <- resource ...
```

- 已有 20:20 的 `henge-native.log` 里只有：

```text
virtio-gpu: 1af4:1050 attached (24 resources, 8 contexts, 2D only)
winvm: ramfb configured 800x600 stride=3200 fourcc=0x34325258 at PA 0x1bc7a0000
```

没有 `scanout 0 <- resource`。也就是说，至少那份日志对应的启动中，Windows 没有切到 virtio-gpu。

补充可能：

- Windows PE 不一定自带 `viogpudo`。`drivers.iso` 是单独托盘，PE 阶段可能还没装 virtio-gpu 驱动；此时 PE 可能继续用 ramfb/GOP 或 BasicDisplay，屏幕停在上一个 ramfb 帧是正常的“没切”，不是死机。
- 如果 PE 已经跑起来但显示没换，先看日志里有没有 `SET_SCANOUT`；没有就是驱动/阶段问题，不是 presenter 问题。

---

### 3.4 显示刷新卡顿（已定位，代码已改，未构建验证）

用户反馈：“显示输出好卡呀，每过几秒才会显示一下。”并明确说“没带那个（trace）之前也是一样的”，所以全量 trace 不是唯一原因。

已定位到 `devices/fb_metal.m` 的帧变化签名：

- 原 `HV_FB_SIG_STEP` 是 `512`，即每 512 个 32 位字（2 KB）才采样一次。
- UEFI 一个字符约 8×16 像素，只占约 128 个字，很多文本更新落在采样点之间，签名不变就不上传，直到光标闪/滚屏/大块重绘撞上采样点才刷新。
- 这正好解释“几秒才动一下”，且与 trace 无关。

本地已改：

```c
/* ... old step of 512 meant two kilobytes between samples ... */
#define HV_FB_SIG_STEP 16
```

同时 `fb_metal.m` 的 blit 调用也修了：

- `bytes:` block 参数类型从 `id<MTLBlitCommandEncoder>` 改成 `id<MTLCommandBuffer>`，与实际传入的 command buffer 一致。
- `copyFromBuffer:` 增加 `sourceBytesPerImage:` 和 `sourceSize:`，避免二维纹理 blit 的参数不完整。

这部分未推送、未构建、未真机验证。

---

### 3.5 iOS 虚拟键盘功能键排（本地完成，未构建验证）

用户要求：点键盘后上面加一排功能键，包含 Esc、Control、Option、Command 等，明确要“把 UTM 那一套虚拟键盘搬过来”，因为 Windows 下没有 `Control+C` 很难用。

参考：UTM `Platform/iOS/Display/VMKeyboardAccessoryView.swift`（Apache 2.0，Turing Software）。

本地新增 `ios/Henge/Windows/WinKeyboard.swift`（230 行）：

- 固定修饰键：⌃ `0xE0`、⌥ `0xE2`、⌘ `0xE3`、⇧ `0xE1`
- 横向滚动功能键：
  - Esc `0x29`、Tab `0x2B`
  - 方向键 `0x52/0x51/0x50/0x4F`
  - Del `0x4C`
  - F1–F12 `0x3A–0x45`
  - Caps `0x39`、Scroll `0x47`、Num `0x53`
  - PrScr `0x46`、Ins `0x49`、Home `0x4A`、End `0x4D`
  - PgUp `0x4B`、PgDn `0x4E`
- 额外 `⌃⌥⌦` 的 Ctrl+Alt+Del 按钮和隐藏键盘按钮。
- `WinStickyKeys` 单例：修饰键按一下保持，按下一个普通键/字符后自动释放；`Ctrl` 后点 `C` 会发真正的 Ctrl+C。

本地修改 `ios/Henge/Windows/WinDisplay.swift`：

- 隐藏 `UITextField` 承接 iOS 键盘输入，`inputAccessoryView` 接上功能键排。
- `textFieldDidEndEditing` 释放 sticky。
- `send` / `tap` 走 sticky 逻辑；大写字母在 sticky Shift 已按下时不再重复按 Shift。
- ASCII → USB HID usage 的完整映射（US 布局）。
- `WinDisplayView.toggleKeyboard()` 供界面按钮调用。

`ios/Henge/Windows/WinInstallView.swift` 加了键盘按钮；`WinSettingsView.swift` 加了 JIT 状态/设置入口。

这部分没有 `swiftc`，无法在 Linux 编译；需要在 iOS CI 或 Mac 上验证。

---

### 3.6 构建 / CI / 打包相关改动

这些改动是之前为了让 IPA 能持续构建而做的，和当前卡点关系较弱，但交接时必须知道：

- `.github/workflows/build-henge.yml`
  - 改为 `workflow_dispatch` 手动触发（push 不自动构建）。
  - 新增 `refresh_firmware` 输入；首次运行时从 `firmware-latest` 下载 `code.fd` / `vars.fd` 到 `ios/Henge/Resources` 并提交；默认缺失才拉。
  - 构建前校验两个 bank 各 64 MB 且前 8 KB 有 `_FVH`。
  - 新增上传 dSYM。
  - 构建失败时把 `xcodebuild` 日志写进 `ci-logs/henge-build.log` 并尝试提交，方便手机上看。
- `.github/workflows/firmware.yml`
  - 改为仅手动触发，避免每次 push 重建 128 MB 固件。
  - `_FVH` 检查范围从 4 KB 改为 8 KB（ArmVirtQemu 的 FV 在 0x1000，签名在 0x1028）。
- `tools/build-firmware.sh`
  - 正确导出 `GCC5_AARCH64_PREFIX` 环境变量；`build -D GCC5_AARCH64_PREFIX=...` 只定义 DSC 宏，不会改工具前缀。
  - `_FVH` 检查改到前 8 KB。
- `tools/stage-app-resources.sh`
  - `_FVH` 检查改到前 8 KB。
- `tools/build_ios_restore.sh`
  - 旧 restore 层源码已被删除，但链接仍需要 `libhengerestore.a`；检测到 `host/libusb_shim.c` 不存在时，生成一个空 archive 占位，避免构建失败。
- `ios/project.yml`
  - 构建脚本改成 `zsh ./tools/build_ios_restore.sh`，避免 API 写入的文件没有执行位导致失败。
- `ios/scripts/package_ipa.sh`
  - 校验产物里包含 `code.fd` / `vars.fd`。
- `host/winvm.c`
  - 删除一段误放在 `hv_winvm_run_cpu0()` 停机分支里的重复 CD attach / GPU 3D / reset 代码；正确的调用仍在 `hv_winvm_create()` 启动路径（约 204–221 行）。
- `devices/pvg_metal.m`
  - 有意清空，Windows 方向不再使用 ParavirtualizedGraphics。
- `ios/Henge/HengeApp.swift`
  - 根界面改为 Windows-only `NavigationStack { WinHomeView() }`。
  - LiveContainer 环境强制 1024 MB code cache。
  - JIT 预热等待逻辑调整：区分 `canGrantOwnJIT` / `isTraced`，失败可重试，不再因为一次失败放弃整个 launch。
- `ios/Henge/Native/henge-vm.c`
  - 旧 macOS-guest bridge 的大量删除，属于 Windows 方向清理；不要误以为文件损坏。

---

## 4. 现在正在调试什么

优先级从高到低：

### P0：PE 到底有没有启动

1. 从 `FS1:\EFI\BOOT\BOOTAA64.EFI` 启动，确认是否还只出 `-`。
2. 如果还是 `-`，让用户只抓这些关键行，不要发完整日志：

```bash
grep -nE "BOOTAA64|bootmgr|winload|BdsDxe|virtio-gpu: scanout|ramfb configured|Windows machine stopped" \
  Documents/henge-native.log | tail -80
```

3. 如果日志里有 `virtio-gpu: scanout 0 <- resource`，说明已经切到 virtio-gpu；如果屏幕仍旧，才是 presenter 问题。
4. 如果完全没有 `scanout`，说明 PE 还没加载 `viogpudo`，或者根本没进 PE；先解决 PE 介质/启动路径。

### P1：GPU 切换确认

- 代码上不需要 App 手动切换；`SET_SCANOUT` 会自动换 scanout。
- 需要日志确认，而不是继续猜。
- 如果 PE 阶段没有 virtio-gpu 驱动，考虑：
  - 先让 PE 用 ramfb 跑起来，进系统后再装 `drivers.iso` 里的 `viogpudo`；
  - 或者确认 PE 是否自带 virtio-gpu 驱动；
  - 不要为了“切频道”去改 presenter，先确认 guest 有没有发命令。

### P2：显示卡顿验证

- 本地 `HV_FB_SIG_STEP=16` 和 blit 修复需要构建后实测。
- 如果仍然几秒一动，下一步用 `HV_FB_SIG_STEP=4` 或改为“按行哈希/固定间隔全帧上传”做 A/B。
- 注意 `uploadRect` 每帧 `waitUntilCompleted`，如果 damage 很碎会拖慢；但当前 UEFI 文本场景应先解决签名漏帧。

### P3：虚拟键盘验证

- 构建后在真机点键盘按钮，检查：
  - 功能键排是否出现；
  - `Ctrl` + `C` 是否真的进 guest；
  - `Ctrl+Alt+Del` 是否生效；
  - 收起键盘后 sticky 是否释放；
  - 旋转/分屏后 accessory 是否还在。

---

## 5. 未完成清单（TODO）

### 必须做

- [ ] 从 `FS1` 启动 PE，确认能否进 Windows PE；记录 `FS1` 的实际目录结构（`sources`、`boot`、`EFI`、`boot.wim`、`BCD`）。
- [ ] 如果 `FS1` 仍卡 `-`，抓 `henge-native.log` 的关键行（不要整份上传），判断是 bootmgr 早期失败还是显示没切。
- [ ] 推送并构建本地未提交改动：
  - `devices/xhci.c` 的 `bNumConfigurations` 修复（如果远端还没有）
  - `devices/xhci_trace.c` 静音版
  - `devices/fb_metal.m` 的 `HV_FB_SIG_STEP=16` + blit 修复
  - `ios/Henge/Windows/WinKeyboard.swift` / `WinDisplay.swift` / `WinInstallView.swift`
- [ ] 构建后真机验证虚拟键盘功能排。
- [ ] 构建后真机验证显示刷新是否还“几秒一动”。

### 应该做

- [ ] 把 `README-HANDOFF.md` 里的结论同步到 `HANDOVER-WINDOWS.md` 或新建 `docs/xhci-cd.md`，避免下一任只看到旧文档。
- [ ] 给 `devices/xhci.c` 的 `cd_device_desc` 加一个回归测试（至少检查 `sizeof == 18` 和最后一位为 1）。
- [ ] 给 `xhci_trace.c` 加一个“日志大小上限/自动截断”，避免用户再次产生 500 MB 级日志。
- [ ] 确认 `ios/Henge/Resources/code.fd` / `vars.fd` 在 CI 里能正确嵌入；本地没有这两个文件是正常的（`.gitignore` 忽略 `firmware/*.fd`，CI 从 release 拉）。
- [ ] 检查 `devices/pvg_metal.m` 空占位是否还需要在 `Makefile` 的 `DEV` 列表里；如果 iOS 不再链接，考虑移除。

### 可选 / 以后

- [ ] 把 UTM 风格键盘扩展到硬件键盘的 Fn 行映射（当前只做软件键盘 accessory）。
- [ ] 给 `WinSettingsView` 的“仅 ramfb / 仅 virtio-gpu / 自动”加更明确的运行时提示。
- [ ] 记录 `drivers.iso` 里 `viogpudo` 的安装步骤，方便 PE 阶段后装驱动。

---

## 6. 关键文件地图

### xHCI / USB

- `devices/xhci.c` — xHCI 控制器、键盘、USB 平板、三个 CD 托盘；`cd_device_desc[18]` 是本次根因位置。
- `devices/xhci.h` — `port_event_sent[]`、端口/槽位定义。
- `devices/xhci_trace.c` / `.h` — 全量 trace；默认静音 `bar_read` / `poll #` / `run_tray`，设置 `HV_XHCI_TRACE_FULL` 恢复全量。
- `devices/usb_storage.c` — ISO 的 SCSI/BOT 后端。
- `host/winvm.c` — 启动路径；CD attach 在 `hv_winvm_create()` 里，约 204–221 行。

### 显示 / GPU

- `devices/fb_display.c` / `.h` — 共用 scanout；ramfb 写 `etc/ramfb`，virtio-gpu `SET_SCANOUT` 也写这里。
- `devices/virtio_gpu.c` — virtio-gpu 命令；`GPU_CMD_SET_SCANOUT` 调 `hv_fb_display_set_scanout`；`RESOURCE_FLUSH` 产生 damage。
- `devices/fb_metal.m` — Metal presenter；`HV_FB_SIG_STEP`、`signatureForPixels`、`uploadRect`、`presentFrame`。
- `devices/winvirt.c` — 板级创建；ramfb + virtio-gpu 共用 `b->fb`。
- `devices/pvg_metal.m` — 有意清空的旧 Apple GPU 路径。

### iOS / 键盘

- `ios/Henge/Windows/WinKeyboard.swift` — UTM 风格功能键排、`WinStickyKeys`、`WinKeyButton`。
- `ios/Henge/Windows/WinDisplay.swift` — `WinDisplayUIView`、隐藏 `UITextField`、ASCII→HID、accessory 接入。
- `ios/Henge/Windows/WinInstallView.swift` — 键盘按钮。
- `ios/Henge/Windows/WinSettingsView.swift` — JIT 状态/设置、显示后端选项。
- `ios/Henge/HengeApp.swift` — Windows-only 根界面、JIT 预热。
- `ios/Henge/RootViewTab.swift` — 旧视图兼容用的 `RootView.Tab` 枚举。

### 构建 / CI

- `.github/workflows/build-henge.yml` — 手动构建 IPA；固件嵌入；dSYM；失败日志。
- `.github/workflows/firmware.yml` — 手动构建 `firmware-latest`。
- `Makefile` — `IOS_SRC` 用 `wildcard devices/*.c`，所以 `xhci_trace.c` 会自动进 iOS 库；host target 的 `WINDEV` 已补 `xhci_trace.o`。
- `ios/project.yml` — XcodeGen；`sources: Henge` 自动包含新增 Swift 文件。
- `tools/build-firmware.sh` — EDK2 ArmVirtQemu 构建；`GCC5_AARCH64_PREFIX` 必须是环境变量。
- `tools/build_ios_restore.sh` — 旧 restore 层缺失时生成空 archive。
- `ios/scripts/package_ipa.sh` — 产物校验。

---

## 7. 构建与运行

### 7.1 本机（Linux）能做什么

- C 语法检查：

```bash
gcc -std=gnu11 -I devices -I core -I host -I compat -fsyntax-only devices/xhci.c
gcc -std=gnu11 -I devices -fsyntax-only devices/xhci_trace.c
```

- 不能构建 iOS：没有 `clang` / `swiftc` / Xcode。
- `make` 默认用 `clang`，本机也不可用；不要在这里反复试 `make`。

### 7.2 出 IPA（GitHub Actions）

1. 先把本地改动提交并推到 `qibaoseven/Henge-iOS-Windows-Ver` 的 `main`。
2. 打开 Actions → **Build Henge IPA** → **Run workflow**。
3. `refresh_firmware` 一般选 `false`；只有要更新固件时才选 `true`。
4. 产物：
   - `Henge-ipa-<sha>`（9 MB 左右）
   - `Henge-tipa-<sha>`（TrollStore）
   - `Henge-dSYM-<sha>`

已知：该 workflow 是手动触发，push 不会自动出 IPA。

如果本机 `git push` 被环境挡（SSH 被限制），用 GitHub connector 的 `push_files` / `create_or_update_file` 整文件推送；不要用 `xhci-trace.yml` 自动 patch 那条路，之前连续 `exit 128` 失败。

### 7.3 固件

- `ios/Henge/Resources/code.fd` / `vars.fd` 各 64 MB，`.gitignore` 忽略 `firmware/*.fd`，本地没有是正常的。
- CI 首次运行会从 `firmware-latest` release 下载并嵌入；也可以手动：

```bash
gh release download firmware-latest -p code.fd -p vars.fd -D /tmp/fw --clobber
cp /tmp/fw/code.fd /tmp/fw/vars.fd ios/Henge/Resources/
```

- 校验：64 MB 每个，前 8 KB 内有 `_FVH`（ArmVirtQemu 的 FV 在 0x1000，签名在 0x1028）。

---

## 8. 日志策略（用户不让发 >500 MB）

用户明确说日志超过 500 MB 不让发。后续：

- 不要让用户上传完整 `henge.log` / `henge-native.log` / `xhci-trace.log`。
- 只让用户抓最后 1k–2k 行，或按关键词 grep。
- 推荐命令（在设备 Documents 目录）：

```bash
# PE / GPU 判断
grep -nE "BOOTAA64|bootmgr|winload|BdsDxe|virtio-gpu: scanout|ramfb configured|Windows machine stopped|halt" henge-native.log | tail -100

# xHCI 托盘
grep -nE "attach_cd|address_device|cd_control|CBW|ports\(" xhci-trace.log | tail -120

# 只看最后 200 行
tail -n 200 henge-native.log
```

- 如果确实需要完整日志，先 `split -b 100m` 分片，或只导出关键段；不要直接传 500 MB+。

已有日志/证据（仅作参考，不建议再整份传）：

- `xhci-trace.log`：约 288k 行 / 19 MB，Build #15 的 trace；关键行已摘录在 3.1。
- `henge-native.log`：20:20 的那份显示 `ramfb 800x600`，没有 `virtio-gpu: scanout`。
- 更早的 `henge.log`、`henge-prev.log`、`henge-native-prev.log` 是历史对比，不是当前状态。

---

## 9. 已知坑 / 不要重复走的路

1. **不要 reset 工作区。** 当前改动是唯一最新状态，`HEAD` 是旧的。
2. **不要只推 `.h` 不推 `.c`。** 用户明确拒绝过；`xhci.c` 必须整文件推。
3. **不要用占位符推大文件。** 之前 `devices/xhci.c` 被写成 `@@FULL_XHCI_C@@`，Build #14 直接失败。推之前用 `grep`/`wc -l` 确认文件完整。
4. **不要走 `xhci-trace.yml` 自动 patch。** 连续失败（exit 128），公开 Actions 日志还要登录；已放弃。
5. **不要以为 `map -r` 只有 `BLK0` 还是 xHCI 问题。** 三托盘已在 Build #16 修好；现在的问题在 PE 启动路径。
6. **不要为了“GPU 没切”去改 presenter。** 先看日志有没有 `SET_SCANOUT`；没有就是 guest 没发命令。
7. **不要把“屏幕停在 `-`”直接判死机。** 可能 PE 在跑但显示还在 ramfb；先用日志区分。
8. **不要在 Linux 上硬编 iOS。** 没有 Swift/UIKit/Xcode；C 代码可以语法检查，iOS 必须走 macOS CI。
9. **不要要求用户发 500 MB 日志。** 只抓关键行。
10. **`devices/pvg_metal.m` 空文件是有意的。** 不要“修复”成旧内容。

---

## 10. 验收标准

### xHCI（已达成）

- UEFI `map` 能看到 `FS0`（CDROM）和 `FS1/FS2`（USB VenMedia）。
- `BLK1/4/6` 对应三个托盘。
- `dh -d 81` 能看到三个 CD 子设备。
- trace 里有 `CBW`（Build #16 之后应能看到 SCSI 命令）。

### PE（待达成）

- 从正确的介质启动后，能进入 Windows PE 界面（不是只有一个 `-`）。
- 或者日志明确显示 bootmgr/winload 阶段错误，能定位到缺文件/缺驱动。

### GPU / 显示（待达成）

- 日志出现 `virtio-gpu: scanout 0 <- resource ...` 后，屏幕切到 Windows 输出。
- UEFI 文本输入不再“几秒才刷新一次”；`HV_FB_SIG_STEP=16` 后应明显改善。
- 如果仍卡，记录 `presentFrame` 的帧计数和 damage 情况。

### 虚拟键盘（待达成）

- 键盘上方出现功能键排。
- `Ctrl` + `C` 在 Windows 里是真正的复制。
- `Ctrl+Alt+Del` 能触发安全界面。
- 收起键盘后没有粘住的修饰键。

---

## 11. 用户偏好 / 沟通约束

- 中文交流。
- 每做完一段就汇报“现在在干什么”，不要长时间无反馈。
- 用户等得急，宁可先给结论/下一步，也不要沉默。
- 明确拒绝“临时加一小段日志”，要求 xHCI 全量插桩并单独文件输出。
- 明确拒绝“只推 h 不推 c”，要求整文件一起推。
- 明确要求直接用 GitHub connector 推，不要研究复杂 workflow；对反复失败的工作流很不耐烦。
- 认为显示卡在加 trace 之前就有，不能把锅全甩给 trace。
- 需要虚拟键盘功能键，明确提到 UTM 那套，强调 Windows 下 `Control+C` 等工作流。
- 现在不让发 >500 MB 日志。

---

## 12. 交接时的最后状态（快照）

- 真机已安装：Build #16（commit `b553d6a`），三 CD 托盘可见。
- 当前屏幕：`FS0:\EFI\BOOT` 执行 `BOOTAA64.EFI` 后只显示 `-`。
- 用户准备：从 `FS1` 的 `\EFI\BOOT\BOOTAA64.EFI` 再试。
- 本地未提交：xHCI 最终修复、trace 静音、显示签名、虚拟键盘、构建脚本。
- 本地不能构建 iOS；需要 GitHub Actions 或 Mac。
- 下一步：先让用户从 FS1 启动并抓关键日志；同时把本地改动推上去构建一版，验证显示和键盘。

---

## 13. 附：本 bundle 里有什么

- 完整的 `Henge-iOS-Windows-Ver` 工作区（包含 `.git`、未提交改动、未跟踪文件）。
- `README-HANDOFF.md`（本文件）。
- `HANDOFF-STATE.txt`（git 状态、关键文件校验和、构建命令快照）。
- 不含：`ios/Henge/Resources/code.fd` / `vars.fd`（本地本来就没有，CI 会拉）、用户设备上的大日志。

解压后先读本文件，再 `git status`，不要 reset。
