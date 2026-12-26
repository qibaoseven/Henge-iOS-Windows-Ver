import SwiftUI

/// Page 2: the machine while it is being installed. The picture is the real
/// machine, and one permanent line at the bottom says what the user's hands
/// have to do next. A button lifts the picture to full screen (the floating
/// pill in the corner brings it back).
struct WinInstallView: View {
    @Binding var machine: WinMachine
    @ObservedObject private var engine = WinEngine.shared
    @State private var showingSettings = false
    @State private var fullscreen = false
    @State private var powerFallback: Task<Void, Never>?
    @State private var showPowerAlert = false

    private var stage: Int { min(machine.stage, WinStage.titles.count - 1) }
    /// Skip mode: no PE, no installer, no five stages -- just boot the disk.
    private var direct: Bool { machine.bootMode == 1 }

    var body: some View {
        Group {
            if fullscreen {
                ZStack(alignment: .topTrailing) {
                    Color.black.ignoresSafeArea()
                    WinDisplayView()
                        .ignoresSafeArea()
                    fullscreenControls
                }
            } else {
                window
            }
        }
        .navigationBarBackButtonHidden(fullscreen)
        .toolbar(fullscreen ? .hidden : .visible, for: .navigationBar)
        .statusBarHidden(fullscreen)
        .sheet(isPresented: $showingSettings) { WinSettingsView(machine: $machine) }
        .onChange(of: engine.running) { _, running in
            // The machine stopped (shut down, crashed, forced off): come back to
            // the normal page so the reason and the controls are visible.
            if !running && fullscreen { fullscreen = false }
        }
        .onDisappear {
            powerFallback?.cancel()
            powerFallback = nil
        }
        .alert("Windows 还没有响应电源键", isPresented: $showPowerAlert) {
            Button("强制断电", role: .destructive) { engine.stop() }
            Button("再等等", role: .cancel) {}
        } message: {
            Text("电源键事件已经发给 Windows（ACPI），它可能正忙或者忽略了这个按键。强制断电等于拔电源，没保存的东西会丢。")
        }
    }

    /// The normal page: picture in a 16:10 box, the control strip, the hint line.
    private var window: some View {
        VStack(spacing: 0) {
            ZStack {
                Color.black
                WinDisplayView()
                if !engine.running {
                    idleOverlay
                }
            }
            .aspectRatio(16.0 / 10.0, contentMode: .fit)
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .clipped()

            controls
            hintBar
        }
        .background(Color(.systemBackground))
        .navigationTitle(machine.name)
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            ToolbarItem(placement: .primaryAction) {
                Button { showingSettings = true } label: { Image(systemName: "gearshape") }
            }
        }
    }

    /// Full screen keeps one way out on top of the picture: a small floating
    /// pill in the corner with the keyboard toggle and "退出全屏".
    private var fullscreenControls: some View {
        HStack(spacing: 6) {
            if engine.running {
                Button {
                    WinDisplayView.toggleKeyboard()
                } label: {
                    Image(systemName: "keyboard")
                        .font(.system(size: 17, weight: .semibold))
                        .frame(width: 46, height: 42)
                }
                .accessibilityLabel("键盘")
            }
            Button {
                fullscreen = false
            } label: {
                Label("退出全屏", systemImage: "arrow.down.right.and.arrow.up.left")
                    .font(.system(size: 15, weight: .semibold))
                    .padding(.horizontal, 6)
                    .frame(height: 42)
            }
            .accessibilityLabel("退出全屏")
        }
        .buttonStyle(.plain)
        .foregroundStyle(.white)
        .padding(.horizontal, 8)
        .background(.black.opacity(0.5), in: Capsule())
        .overlay(Capsule().strokeBorder(.white.opacity(0.2), lineWidth: 0.5))
        .padding(.trailing, 14)
        .padding(.top, 8)
    }

    private var idleOverlay: some View {
        VStack(spacing: 10) {
            Image(systemName: machine.stage >= 4 || direct ? "windows" : "opticaldiscdrive")
                .font(.system(size: 34, weight: .light))
                .foregroundStyle(.white.opacity(0.5))
            if let error = engine.errorText {
                Text(error)
                    .font(.footnote)
                    .multilineTextAlignment(.center)
                    .foregroundStyle(.orange)
                    .padding(.horizontal, 24)
            } else if !engine.exitReason.isEmpty {
                Text(engine.exitReason)
                    .font(.footnote)
                    .foregroundStyle(.white.opacity(0.6))
            }
        }
    }

    private var controls: some View {
        HStack(spacing: 10) {
            Button {
                if engine.running { engine.stop() } else { engine.start(machine) }
            } label: {
                Label(engine.running ? "关机" : (direct || machine.stage >= 4 ? "启动" : "开始安装"),
                      systemImage: engine.running ? "stop.fill" : "play.fill")
                    .frame(maxWidth: .infinity)
            }
            .buttonStyle(.borderedProminent)
            .controlSize(.large)

            Button {
                WinDisplayView.toggleKeyboard()
            } label: {
                Image(systemName: "keyboard")
            }
            .buttonStyle(.bordered)
            .controlSize(.large)
            .disabled(!engine.running)
            .accessibilityLabel("键盘")

            Button {
                engine.setMouseMode(!engine.mouseMode)
            } label: {
                Label(engine.mouseMode ? "鼠标" : "触控",
                      systemImage: engine.mouseMode ? "computermouse.fill" : "hand.point.up.left")
                    .labelStyle(.titleAndIcon)
            }
            .buttonStyle(.bordered)
            .controlSize(.large)
            .disabled(!engine.running)
            .accessibilityLabel(engine.mouseMode
                ? "鼠标模式：拖动移动指针，轻点左键，双指轻点右键，长按后拖动可拖拽"
                : "触控模式：点哪指哪，双指轻点右键")

            Button {
                fullscreen = true
            } label: {
                Image(systemName: "arrow.up.left.and.arrow.down.right")
            }
            .buttonStyle(.bordered)
            .controlSize(.large)
            .accessibilityLabel("全屏")

            Button {
                pressPower()
            } label: {
                Image(systemName: "power")
            }
            .buttonStyle(.bordered)
            .controlSize(.large)
            .disabled(!engine.running)
            .accessibilityLabel("电源键")

            if stage >= 1 && !engine.running && !direct {
                Button {
                    machine.stage = min(machine.stage + 1, 4)
                    WinLibrary.shared.update(machine)
                } label: {
                    Label("下一步", systemImage: "chevron.right")
                }
                .buttonStyle(.bordered)
                .controlSize(.large)
            }
        }
        .padding(.horizontal, 14)
        .padding(.top, 10)
    }

    /// The ACPI power button is a request, not a command: Windows may ignore it
    /// (or be too busy to look). If the machine is still running a few seconds
    /// later, offer the only other option — cutting the power.
    private func pressPower() {
        engine.powerButton()
        powerFallback?.cancel()
        powerFallback = Task { @MainActor in
            try? await Task.sleep(nanoseconds: 6_000_000_000)
            guard !Task.isCancelled, engine.running else { return }
            showPowerAlert = true
        }
    }

    /// The line the whole page exists for: one sentence, never scrolled away.
    private var hintBar: some View {
        HStack(alignment: .firstTextBaseline, spacing: 8) {
            Text(direct ? "直接启动" : "\(stage + 1)/5")
                .font(.caption2.monospacedDigit())
                .foregroundStyle(.secondary)
            Text(direct ? "跳过安装：直接用手动装载的那块盘启动，盘里要有能自举的 EFI 分区。" : WinStage.hint(stage))
                .font(.caption)
                .lineLimit(2)
                .foregroundStyle(.primary)
            Spacer(minLength: 0)
        }
        .padding(.horizontal, 14)
        .padding(.vertical, 8)
        .background(.thinMaterial)
    }
}