import Metal
import SwiftUI
import UIKit

/// The panel, as a Metal layer the engine blits into, plus the input devices the
/// design promised: the touchscreen drives an absolute tablet, a hardware
/// keyboard passes its HID usages through, and a hidden text field brings up the
/// iOS keyboard for the guest when there is no hardware one.
///
/// Two pointer styles share that one tablet:
///  - 触控 (default): absolute. Wherever the finger goes down is where Windows'
///    pointer goes; dragging drags, two quick taps are a double click (two
///    presses at the same spot), a two-finger tap is a right click, two fingers
///    moving scroll.
///  - 鼠标 (WinEngine.mouseMode): trackpad-like. Dragging moves the pointer
///    relative to where it is, a tap is a left click (two taps a double click),
///    a two-finger tap a right click, holding still and then dragging drags
///    with the left button held.
final class WinDisplayUIView: UIView, UITextFieldDelegate {
    override class var layerClass: AnyClass { CAMetalLayer.self }
    var metalLayer: CAMetalLayer { layer as! CAMetalLayer }

    /// The one on screen, so the controls can toggle the software keyboard.
    static weak var current: WinDisplayUIView?

    private enum Mode { case none, leftDrag, rightDrag, twoFinger, scroll, mouseMove, mouseDrag }
    private var mode: Mode = .none
    private var lastScrollY: CGFloat = 0
    /// Two fingers: where their midpoint was, and how far it has drifted since
    /// they went down. A short, still tap is a right click; drift turns it into scroll.
    private var lastTwoCenter: CGPoint = .zero
    private var twoFingerTravelled: CGFloat = 0
    /// Last point seen in mouse mode, for the relative delta.
    private var panLast: CGPoint = .zero
    private let keyField = UITextField()
    private lazy var accessory = WinKeyboardAccessoryView(display: self)

    /// A double tap is a right click: the previous tap's end, in this view's points.
    private var lastTapTime: CFTimeInterval = 0
    private var lastTapPoint: CGPoint = .zero
    /// Where the current touch went down and how far it has travelled since.
    private var touchStart: CGPoint = .zero
    private var touchStartTime: CFTimeInterval = 0
    private var travelled: CGFloat = 0
    /// Mouse mode: a finger held still this long picks the left button up, so
    /// the movement after that drags instead of merely moving the pointer.
    private var longPress: DispatchWorkItem?

    private static let doubleTapWindow: CFTimeInterval = 0.4
    private static let doubleTapSlop: CGFloat = 32
    private static let tapTime: CFTimeInterval = 0.3
    private static let tapSlop: CGFloat = 12
    /// Hold-then-drag becomes a left-button drag after this long without moving.
    private static let holdTime: TimeInterval = 0.45
    /// Mouse mode pointer travel per finger travel over the guest picture.
    private static let mouseSpeed: CGFloat = 1.35

    /// iOS only calls `shouldChangeCharactersIn` for a delete when there is at least one
    /// character to delete, so an empty field would swallow every backspace. Keep one
    /// zero-width space in the field as a deletable sentinel.
    private static let sentinel = "\u{200B}"
    private static var dbgTouch = 0

    override var canBecomeFirstResponder: Bool { true }

    /// AppleVM's presenter reads `metalLayer.drawableSize` and skips every frame while it is
    /// smaller than 4x4 (main's presenter used to assign drawableSize itself). A plain
    /// UIView's CAMetalLayer keeps drawableSize at zero until someone sets it, so track the
    /// bounds here -- AppleVM's own MetalCanvasUIView did the same. Without this the panel
    /// stays black even though the guest is painting (frames stayed 0 in the log).
    override func layoutSubviews() {
        super.layoutSubviews()
        let scale = window?.screen.scale ?? UIScreen.main.scale
        contentScaleFactor = scale
        metalLayer.contentsScale = scale
        let size = CGSize(width: max(1, bounds.width * scale), height: max(1, bounds.height * scale))
        if metalLayer.drawableSize != size { metalLayer.drawableSize = size }
    }

    override init(frame: CGRect) {
        super.init(frame: frame)
        keyField.delegate = self
        keyField.keyboardType = .asciiCapable
        keyField.autocorrectionType = .no
        keyField.autocapitalizationType = .none
        keyField.spellCheckingType = .no
        keyField.smartQuotesType = .no
        keyField.smartDashesType = .no
        keyField.returnKeyType = .default
        keyField.text = WinDisplayUIView.sentinel
        keyField.inputAccessoryView = accessory
        keyField.alpha = 0.02
        keyField.frame = CGRect(x: 0, y: 0, width: 1, height: 1)
        addSubview(keyField)
        WinDisplayUIView.current = self
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    /// Show or hide the iOS keyboard. The field is invisible; every character it
    /// receives is translated into the USB HID usage the guest expects.
    func toggleKeyboard() {
        if keyField.isFirstResponder {
            keyField.resignFirstResponder()
        } else {
            becomeFirstResponder()
            keyField.becomeFirstResponder()
        }
    }

    // MARK: - Coordinates

    /// Where the guest's picture actually is inside this view. The Metal
    /// presenter draws the guest frame aspect-fit and centred (letterboxed), so
    /// the picture is smaller than the view whenever the guest mode (800x600 in
    /// PE, a 4:3 desktop, ...) is not the view's aspect. The presenter's own
    /// aspect-fit math is mirrored here so touches land on the pixel the finger
    /// is over instead of drifting onto the black bars.
    private func guestRect() -> CGRect {
        let dst = bounds
        let src = WinEngine.shared.displaySize
        guard dst.width > 0, dst.height > 0, src.width > 0, src.height > 0 else { return dst }
        let dstAspect = dst.width / dst.height
        let srcAspect = src.width / src.height
        var w = dst.width, h = dst.height
        if dstAspect > srcAspect { w = dst.height * srcAspect } else { h = dst.width / srcAspect }
        return CGRect(x: dst.midX - w / 2, y: dst.midY - h / 2, width: w, height: h)
    }

    private func normalized(_ p: CGPoint) -> CGPoint {
        let r = guestRect()
        return CGPoint(x: max(0, min(1, (p.x - r.minX) / r.width)),
                       y: max(0, min(1, (p.y - r.minY) / r.height)))
    }

    private func moveMouse(_ loc: CGPoint) {
        let r = guestRect()
        let dx = (loc.x - panLast.x) / max(1, r.width) * WinDisplayUIView.mouseSpeed
        let dy = (loc.y - panLast.y) / max(1, r.height) * WinDisplayUIView.mouseSpeed
        panLast = loc
        if dx != 0 || dy != 0 { WinEngine.shared.mouseMove(by: CGPoint(x: dx, y: dy)) }
    }

    private func armDoubleTap(_ loc: CGPoint, _ now: CFTimeInterval) {
        lastTapTime = now
        lastTapPoint = loc
    }

    private func isDoubleTap(_ loc: CGPoint, _ now: CFTimeInterval) -> Bool {
        now - lastTapTime < WinDisplayUIView.doubleTapWindow &&
            hypot(loc.x - lastTapPoint.x, loc.y - lastTapPoint.y) < WinDisplayUIView.doubleTapSlop
    }

    /// The touches still on the glass (a finger that lifted is gone).
    private func activeTouches(_ event: UIEvent?) -> [UITouch] {
        guard let all = event?.allTouches else { return [] }
        return all.filter { $0.phase == .began || $0.phase == .moved || $0.phase == .stationary }
    }

    private func centroid(_ ts: [UITouch]) -> CGPoint {
        var x: CGFloat = 0, y: CGFloat = 0
        for t in ts {
            let p = t.location(in: self)
            x += p.x
            y += p.y
        }
        let n = CGFloat(max(1, ts.count))
        return CGPoint(x: x / n, y: y / n)
    }

    private func cancelLongPress() {
        longPress?.cancel()
        longPress = nil
    }

    /// The finger stayed still for holdTime in mouse mode: take the left button,
    /// so moving after this drags whatever is under the pointer.
    private func holdFired() {
        guard mode == .mouseMove else { return }
        mode = .mouseDrag
        WinEngine.shared.mousePress(1)
    }

    // MARK: - Touches

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        // Keep the software keyboard up while the finger moves the pointer.
        if !keyField.isFirstResponder { becomeFirstResponder() }
        cancelLongPress()
        guard let t = touches.first else { return }
        let loc = t.location(in: self)
        if WinDisplayUIView.dbgTouch < 12 {
            WinDisplayUIView.dbgTouch += 1
            print("[win] touch down at \(Int(loc.x)),\(Int(loc.y)) of \(Int(bounds.width))x\(Int(bounds.height)) mouseMode=\(WinEngine.shared.mouseMode) display=\(Int(WinEngine.shared.displaySize.width))x\(Int(WinEngine.shared.displaySize.height))")
        }

        let down = activeTouches(event)
        if down.count >= 2 {
            // Two fingers: a quick still tap is the right click, moving them
            // scrolls. Let go of whatever was held first so a button cannot
            // stay down while the wheel turns.
            if mode == .leftDrag || mode == .rightDrag {
                WinEngine.shared.pointer(normalized(touchStart), buttons: 0)
            } else if mode == .mouseDrag {
                WinEngine.shared.mousePress(0)
            }
            let c = centroid(down)
            mode = .twoFinger
            touchStartTime = CACurrentMediaTime()
            twoFingerTravelled = 0
            lastTwoCenter = c
            lastScrollY = c.y
            return
        }

        touchStart = loc
        touchStartTime = CACurrentMediaTime()
        travelled = 0
        panLast = loc

        if WinEngine.shared.mouseMode {
            // Trackpad: the click is decided on lift so a tap can click
            // without dragging the pointer; holding still picks the left
            // button up (drag).
            mode = .mouseMove
            let work = DispatchWorkItem { [weak self] in
                Task { @MainActor in self?.holdFired() }
            }
            longPress = work
            DispatchQueue.main.asyncAfter(deadline: .now() + WinDisplayUIView.holdTime, execute: work)
            return
        }

        let p = normalized(loc)
        let now = touchStartTime
        mode = .leftDrag
        if isDoubleTap(loc, now) {
            // Second press of a double click: press at the first tap's spot so
            // Windows' double-click rectangle is matched even if the finger
            // moved a few points between the two taps.
            lastTapTime = 0
            WinEngine.shared.pointer(normalized(lastTapPoint), buttons: 1)
        } else {
            WinEngine.shared.pointer(p, buttons: 1)
        }
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let t = touches.first else { return }
        let loc = t.location(in: self)
        travelled = max(travelled, hypot(loc.x - touchStart.x, loc.y - touchStart.y))
        switch mode {
        case .leftDrag:
            WinEngine.shared.pointer(normalized(loc), buttons: 1)
        case .rightDrag:
            WinEngine.shared.pointer(normalized(loc), buttons: 2)
        case .twoFinger:
            let down = activeTouches(event)
            guard down.count >= 2 else { break }
            let c = centroid(down)
            twoFingerTravelled = max(twoFingerTravelled, hypot(c.x - lastTwoCenter.x, c.y - lastTwoCenter.y))
            lastTwoCenter = c
            if twoFingerTravelled > 12 {
                mode = .scroll // it is a scroll gesture, not a right-click tap
                lastScrollY = c.y
            }
        case .scroll:
            let down = activeTouches(event)
            let c = down.count >= 2 ? centroid(down) : loc
            let dy = c.y - lastScrollY
            lastScrollY = c.y
            if abs(dy) >= 8 {
                // Finger down = wheel up: the sign the HID wheel expects.
                WinEngine.shared.pointer(normalized(c), buttons: 0, wheel: Int8(dy > 0 ? 1 : -1))
            }
        case .mouseMove:
            if travelled > 8 { cancelLongPress() } // it is a move, not a hold
            moveMouse(loc)
        case .mouseDrag:
            moveMouse(loc)
        case .none:
            break
        }
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        cancelLongPress()
        let loc = touches.first?.location(in: self) ?? touchStart
        let now = CACurrentMediaTime()
        let wasTap = now - touchStartTime < WinDisplayUIView.tapTime && travelled < WinDisplayUIView.tapSlop
        switch mode {
        case .leftDrag:
            // Every tap is a plain left press+release, so two taps in a row are
            // an ordinary double click; the second one just closes the pair.
            WinEngine.shared.pointer(normalized(loc), buttons: 0)
            if wasTap {
                if isDoubleTap(loc, now) { lastTapTime = 0 } else { armDoubleTap(loc, now) }
            }
        case .rightDrag:
            WinEngine.shared.pointer(normalized(loc), buttons: 0)
        case .twoFinger:
            if now - touchStartTime < WinDisplayUIView.tapTime && twoFingerTravelled < 12 {
                // Two-finger tap = right click.
                if WinEngine.shared.mouseMode {
                    WinEngine.shared.mouseClick(2)
                } else {
                    let p = normalized(lastTwoCenter)
                    WinEngine.shared.pointer(p, buttons: 2)
                    WinEngine.shared.pointer(p, buttons: 0)
                }
            }
            mode = .none
            return
        case .scroll:
            break
        case .mouseMove:
            if wasTap {
                if isDoubleTap(loc, now) { lastTapTime = 0 } else { armDoubleTap(loc, now) }
                WinEngine.shared.mouseClick(1) // left click; two taps = double click
            }
        case .mouseDrag:
            WinEngine.shared.mousePress(0) // drop the left button taken on the hold
        case .none:
            break
        }
        let stillTouching = event?.allTouches?.contains {
            $0.phase == .began || $0.phase == .moved || $0.phase == .stationary
        } ?? false
        if !stillTouching { mode = .none }
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        cancelLongPress()
        let loc = touches.first?.location(in: self) ?? touchStart
        switch mode {
        case .leftDrag, .rightDrag:
            WinEngine.shared.pointer(normalized(loc), buttons: 0)
        case .mouseDrag:
            WinEngine.shared.mousePress(0)
        default:
            break
        }
        mode = .none
    }

    override func pressesBegan(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        for p in presses {
            if let key = p.key { WinEngine.shared.key(hid: UInt8(key.keyCode.rawValue), down: true) }
        }
    }

    override func pressesEnded(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        for p in presses {
            if let key = p.key { WinEngine.shared.key(hid: UInt8(key.keyCode.rawValue), down: false) }
        }
    }

    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        pressesEnded(presses, with: event)
    }

    // MARK: - Software keyboard

    func textField(_ textField: UITextField,
                   shouldChangeCharactersIn range: NSRange,
                   replacementString string: String) -> Bool {
        if string.isEmpty { tap(0x2A) } // backspace
        for ch in string { send(ch) }
        textField.text = WinDisplayUIView.sentinel // keep a deletable char for next backspace
        return false
    }

    func textFieldShouldReturn(_ textField: UITextField) -> Bool {
        tap(0x28) // Enter
        return false
    }

    func textFieldDidEndEditing(_ textField: UITextField) {
        // Never leave a sticky Ctrl/Option/Command down after the keyboard closes.
        WinStickyKeys.shared.releaseAll()
    }

    private func send(_ ch: Character) {
        guard let a = ch.asciiValue, let hit = usage(for: a) else { return }
        if hit.1 && !WinStickyKeys.shared.isDown(WinHID.leftShift) {
            WinEngine.shared.key(hid: WinHID.leftShift, down: true) // left Shift
            tap(hit.0)
            WinEngine.shared.key(hid: WinHID.leftShift, down: false)
        } else {
            tap(hit.0)
        }
    }

    private func tap(_ usage: UInt8) {
        WinEngine.shared.key(hid: usage, down: true)
        WinEngine.shared.key(hid: usage, down: false)
        WinStickyKeys.shared.releaseAll()
    }

    /// US layout, ASCII to USB HID usage; the Bool is "needs Shift".
    private func usage(for a: UInt8) -> (UInt8, Bool)? {
        switch a {
        case 97...122: return (UInt8(a - 97) + 0x04, false) // a-z
        case 65...90:  return (UInt8(a - 65) + 0x04, true)  // A-Z
        case 49...57:  return (UInt8(a - 49) + 0x1E, false) // 1-9
        case 48:       return (0x27, false)                  // 0
        case 32:       return (0x2C, false)                  // space
        case 10, 13:   return (0x28, false)                  // Enter
        case 9:        return (0x2B, false)                  // Tab
        case 45:       return (0x2D, false)                  // -
        case 61:       return (0x2E, false)                  // =
        case 91:       return (0x2F, false)                  // [
        case 93:       return (0x30, false)                  // ]
        case 92:       return (0x31, false)                  // backslash
        case 59:       return (0x33, false)                  // ;
        case 39:       return (0x34, false)                  // '
        case 96:       return (0x35, false)                  // `
        case 44:       return (0x36, false)                  // ,
        case 46:       return (0x37, false)                  // .
        case 47:       return (0x38, false)                  // /
        case 33:       return (0x1E, true)                   // !
        case 64:       return (0x1F, true)                   // @
        case 35:       return (0x20, true)                   // #
        case 36:       return (0x21, true)                   // $
        case 37:       return (0x22, true)                   // %
        case 94:       return (0x23, true)                   // ^
        case 38:       return (0x24, true)                   // &
        case 42:       return (0x25, true)                   // *
        case 40:       return (0x26, true)                   // (
        case 41:       return (0x27, true)                   // )
        case 95:       return (0x2D, true)                   // _
        case 43:       return (0x2E, true)                   // +
        case 123:      return (0x2F, true)                   // {
        case 125:      return (0x30, true)                   // }
        case 124:      return (0x31, true)                   // |
        case 58:       return (0x33, true)                   // :
        case 34:       return (0x34, true)                   // "
        case 126:      return (0x35, true)                   // ~
        case 60:       return (0x36, true)                   // <
        case 62:       return (0x37, true)                   // >
        case 63:       return (0x38, true)                   // ?
        default:       return nil
        }
    }
}

/// SwiftUI wrapper. It reports its layer once, which is all the engine needs:
/// `fb_metal` keeps a reference and stops when the layer goes away.
struct WinDisplayView: UIViewRepresentable {
    /// Toggle the software keyboard from the controls below the panel.
    static func toggleKeyboard() { WinDisplayUIView.current?.toggleKeyboard() }

    func makeUIView(context: Context) -> WinDisplayUIView {
        // Explicit frame: the class now has its own init(frame:), so the bare
        // WinDisplayUIView() convenience initialiser is no longer inherited.
        let v = WinDisplayUIView(frame: .zero)
        v.backgroundColor = .black
        v.metalLayer.framebufferOnly = true
        v.metalLayer.isOpaque = true
        WinEngine.shared.attach(v.metalLayer)
        return v
    }

    func updateUIView(_ uiView: WinDisplayUIView, context: Context) {}
}