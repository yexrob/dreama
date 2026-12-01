import CoreGraphics
import Foundation

/// Injects headset input as CGEvents. Holds the pointer position, pressed buttons and held
/// modifiers itself, so drags produce dragged events, every key carries the right flags, and
/// `releaseAll` can lift everything when the stream ends.
///
/// Events go through `post` (the HID event tap in the app; a recorder in tests, so the event
/// sequence is unit-testable without Accessibility permission). While `isTrusted()` is false,
/// input is dropped (the system would ignore it anyway).
public final class CGEventInjector: InputInjector {
    public typealias Poster = (CGEvent) -> Void

    private let post: Poster
    private let isTrusted: () -> Bool
    private let boundsProvider: (CGDirectDisplayID) -> CGRect
    private let clock: () -> UInt64
    private let lock = NSLock()
    private let source: CGEventSource?

    private var displayID: CGDirectDisplayID
    private var screenDisplays: [UInt8: CGDirectDisplayID]
    private var bounds: CGRect
    private var position: CGPoint?
    private var buttonsDown: Set<UInt8> = []
    /// Modifiers held by MODIFIERS messages.
    private var heldModifiers: InputModifiers = []
    /// Modifier keys held down by KEY messages (code → modifier).
    private var heldModifierKeys: [CGKeyCode: InputModifiers] = [:]
    /// Ordinary keys currently down, to lift on release.
    private var keysDown: Set<CGKeyCode> = []
    private var scroll = ScrollConverter()
    private var clicks = ClickCounter()
    public private(set) var droppedUntrusted = 0

    public init(displayID: CGDirectDisplayID = CGMainDisplayID(),
                post: @escaping Poster = { $0.post(tap: .cghidEventTap) },
                isTrusted: @escaping () -> Bool = { AccessibilityPermission.isTrusted },
                bounds: @escaping (CGDirectDisplayID) -> CGRect = DisplayCatalog.bounds(of:),
                clock: @escaping () -> UInt64 = HostClock.nowNs) {
        self.post = post
        self.isTrusted = isTrusted
        self.boundsProvider = bounds
        self.clock = clock
        self.displayID = displayID
        self.screenDisplays = [0: displayID]
        self.bounds = bounds(displayID)
        self.source = CGEventSource(stateID: .hidSystemState)
    }

    public func setDisplay(_ id: CGDirectDisplayID) {
        lock.withLock {
            displayID = id
            screenDisplays = [0: id]
            bounds = boundsProvider(id)
            if let p = position { position = PointerMapper.clamp(p, to: bounds) }
        }
    }

    public func setScreenDisplays(_ displays: [UInt8: CGDirectDisplayID]) {
        lock.withLock {
            var updated = displays
            if let primary = updated[0] {
                displayID = primary
            } else {
                updated[0] = displayID
            }
            screenDisplays = updated
            bounds = boundsProvider(displayID)
            if let p = position {
                let union = combinedBoundsLocked()
                position = PointerMapper.clamp(p, to: union)
            }
        }
    }

    private func combinedBoundsLocked() -> CGRect {
        var union = CGRect.null
        for id in screenDisplays.values {
            let r = boundsProvider(id)
            if r.width > 0 && r.height > 0 { union = union.union(r) }
        }
        return union.isNull ? bounds : union
    }

    public func handle(_ event: InputEvent) {
        guard isTrusted() else {
            lock.withLock { droppedUntrusted += 1 }
            return
        }
        lock.withLock { handleLocked(event) }
    }

    private var flags: CGEventFlags {
        var f = heldModifiers.cgFlags
        for m in heldModifierKeys.values { f.formUnion(m.cgFlags) }
        return f
    }

    private func currentPosition() -> CGPoint {
        if let position { return position }
        let p = CGEvent(source: nil)?.location ?? CGPoint(x: bounds.midX, y: bounds.midY)
        let clamped = bounds.contains(p) ? p : CGPoint(x: bounds.midX, y: bounds.midY)
        position = clamped
        return clamped
    }

    private func handleLocked(_ event: InputEvent) {
        switch event {
        case .pointerMove(let x, let y):
            let rect = boundsProvider(screenDisplays[0] ?? displayID)
            bounds = rect
            move(to: PointerMapper.point(x: x, y: y, in: rect), delta: nil)
        case .pointerMoveScreen(let screen, let x, let y):
            guard let targetID = screenDisplays[screen] else { return }
            let rect = boundsProvider(targetID)
            guard rect.width > 0 && rect.height > 0 else { return }
            bounds = rect
            move(to: PointerMapper.point(x: x, y: y, in: rect), delta: nil)
        case .pointerMoveRel(let dx, let dy):
            let p = currentPosition()
            let clampRect = screenDisplays.count > 1 ? combinedBoundsLocked() : bounds
            move(to: PointerMapper.clamp(CGPoint(x: p.x + CGFloat(dx), y: p.y + CGFloat(dy)), to: clampRect),
                 delta: (Int64(dx), Int64(dy)))
        case .button(let button, let down):
            guard button <= 2 else { return }
            pressButton(button, down: down)
        case .scroll(let dx, let dy):
            guard let step = scroll.convert(dx: dx, dy: dy),
                  let e = CGEvent(scrollWheelEvent2Source: source, units: step.units, wheelCount: 2,
                                  wheel1: step.vertical, wheel2: step.horizontal, wheel3: 0) else { return }
            e.location = currentPosition()
            e.flags = flags
            post(e)
        case .key(let vk, let down, let modifiers):
            key(vk: vk, down: down, modifiers: modifiers)
        case .text(let text):
            type(text)
        case .modifiers(let modifiers):
            setModifiers(modifiers)
        }
    }

    private func move(to point: CGPoint, delta: (Int64, Int64)?) {
        let previous = currentPosition()
        position = point
        let type: CGEventType
        let button: CGMouseButton
        if buttonsDown.contains(0) { type = .leftMouseDragged; button = .left }
        else if buttonsDown.contains(1) { type = .rightMouseDragged; button = .right }
        else if buttonsDown.contains(2) { type = .otherMouseDragged; button = .center }
        else { type = .mouseMoved; button = .left }
        guard let e = CGEvent(mouseEventSource: source, mouseType: type, mouseCursorPosition: point,
                              mouseButton: button) else { return }
        let d = delta ?? (Int64(point.x - previous.x), Int64(point.y - previous.y))
        e.setIntegerValueField(.mouseEventDeltaX, value: d.0)
        e.setIntegerValueField(.mouseEventDeltaY, value: d.1)
        e.flags = flags
        post(e)
    }

    private func pressButton(_ button: UInt8, down: Bool) {
        if down == buttonsDown.contains(button) { return } // repeated down or stray up
        let p = currentPosition()
        let (type, cgButton): (CGEventType, CGMouseButton)
        switch (button, down) {
        case (0, true): (type, cgButton) = (.leftMouseDown, .left)
        case (0, false): (type, cgButton) = (.leftMouseUp, .left)
        case (1, true): (type, cgButton) = (.rightMouseDown, .right)
        case (1, false): (type, cgButton) = (.rightMouseUp, .right)
        case (_, true): (type, cgButton) = (.otherMouseDown, .center)
        default: (type, cgButton) = (.otherMouseUp, .center)
        }
        let clickState = down ? clicks.down(button: button, at: clock(), point: p) : clicks.current(button: button)
        if down { buttonsDown.insert(button) } else { buttonsDown.remove(button) }
        guard let e = CGEvent(mouseEventSource: source, mouseType: type, mouseCursorPosition: p,
                              mouseButton: cgButton) else { return }
        e.setIntegerValueField(.mouseEventClickState, value: clickState)
        if button == 2 { e.setIntegerValueField(.mouseEventButtonNumber, value: 2) }
        e.flags = flags
        post(e)
    }

    private func key(vk: UInt16, down: Bool, modifiers: InputModifiers) {
        guard let mac = KeyMap.macKey(forWindowsVK: vk) else { return }
        if let modifier = mac.modifier {
            if down { heldModifierKeys[mac.code] = modifier } else { heldModifierKeys[mac.code] = nil }
            postFlagsChanged(code: mac.code)
            return
        }
        if down { keysDown.insert(mac.code) } else { keysDown.remove(mac.code) }
        guard let e = CGEvent(keyboardEventSource: source, virtualKey: mac.code, keyDown: down) else { return }
        e.flags = flags.union(modifiers.cgFlags).union(mac.flags)
        post(e)
    }

    private func postFlagsChanged(code: CGKeyCode) {
        guard let e = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: true) else { return }
        e.type = .flagsChanged
        e.flags = flags
        post(e)
    }

    private func setModifiers(_ modifiers: InputModifiers) {
        for m in InputModifiers.all {
            let was = heldModifiers.contains(m), now = modifiers.contains(m)
            guard was != now, let code = m.macKeyCode else { continue }
            if now { heldModifiers.insert(m) } else { heldModifiers.remove(m) }
            postFlagsChanged(code: code)
        }
    }

    /// Unicode text in chunks of at most 20 UTF-16 units (the CGEvent limit), never splitting a
    /// surrogate pair. Sent without modifier flags so held keys cannot turn it into shortcuts.
    private func type(_ text: String) {
        for chunk in Self.chunks(text) {
            for down in [true, false] {
                guard let e = CGEvent(keyboardEventSource: source, virtualKey: 0, keyDown: down) else { continue }
                e.flags = []
                chunk.withUnsafeBufferPointer { e.keyboardSetUnicodeString(stringLength: $0.count, unicodeString: $0.baseAddress) }
                post(e)
            }
        }
    }

    static func chunks(_ text: String, limit: Int = 20) -> [[UniChar]] {
        let units = Array(text.utf16)
        var out: [[UniChar]] = []
        var i = 0
        while i < units.count {
            var end = min(units.count, i + limit)
            if end < units.count, UTF16.isLeadSurrogate(units[end - 1]) { end -= 1 }
            out.append(Array(units[i..<end]))
            i = end
        }
        return out
    }

    public func releaseAll() {
        lock.withLock {
            for button in buttonsDown.sorted() { pressButton(button, down: false) }
            for code in keysDown.sorted() {
                if let e = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: false) {
                    e.flags = []
                    post(e)
                }
            }
            keysDown.removeAll()
            let hadModifiers = !heldModifiers.isEmpty || !heldModifierKeys.isEmpty
            let codes = Set(heldModifierKeys.keys).union(heldModifiers.compactMapCodes())
            heldModifiers = []
            heldModifierKeys = [:]
            if hadModifiers { for code in codes.sorted() { postFlagsChanged(code: code) } }
            scroll.reset()
        }
    }
}

extension InputModifiers {
    func compactMapCodes() -> [CGKeyCode] {
        InputModifiers.all.filter { contains($0) }.compactMap(\.macKeyCode)
    }
}
