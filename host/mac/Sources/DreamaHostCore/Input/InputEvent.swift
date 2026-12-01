import ApplicationServices
import CoreGraphics

/// Input from the headset (spec「输入」, control messages 0x40–0x47).
public enum InputEvent: Equatable, Sendable {
    /// Absolute position on the streamed primary display, 0...65535 = left/top ... right/bottom.
    case pointerMove(x: UInt16, y: UInt16)
    /// Protocol v1.1: absolute position on `screen` (0 = primary, 1 = screen 2, 2 = screen 3).
    case pointerMoveScreen(screen: UInt8, x: UInt16, y: UInt16)
    /// Relative move in display pixels, right/down positive.
    case pointerMoveRel(dx: Int16, dy: Int16)
    /// 0 left, 1 right, 2 middle.
    case button(UInt8, down: Bool)
    /// 120 = one notch; `dy > 0` scrolls up (away from the user), `dx > 0` right.
    case scroll(dx: Int16, dy: Int16)
    /// Windows virtual-key code with the modifiers held for this key.
    case key(vk: UInt16, down: Bool, modifiers: InputModifiers)
    case text(String)
    /// The modifiers to hold from now on; others are released.
    case modifiers(InputModifiers)
}

/// bit0 Ctrl, bit1 Shift, bit2 Alt (Option), bit3 Win (Command).
public struct InputModifiers: OptionSet, Hashable, Sendable {
    public let rawValue: UInt8
    public init(rawValue: UInt8) { self.rawValue = rawValue & 0x0f }

    public static let control = InputModifiers(rawValue: 1 << 0)
    public static let shift = InputModifiers(rawValue: 1 << 1)
    public static let option = InputModifiers(rawValue: 1 << 2)
    public static let command = InputModifiers(rawValue: 1 << 3)

    public static let all: [InputModifiers] = [.control, .shift, .option, .command]

    public var cgFlags: CGEventFlags {
        var f: CGEventFlags = []
        if contains(.control) { f.insert(.maskControl) }
        if contains(.shift) { f.insert(.maskShift) }
        if contains(.option) { f.insert(.maskAlternate) }
        if contains(.command) { f.insert(.maskCommand) }
        return f
    }

    /// The left-hand macOS key code that produces this single modifier.
    public var macKeyCode: CGKeyCode? {
        switch self {
        case .control: return 0x3B
        case .shift: return 0x38
        case .option: return 0x3A
        case .command: return 0x37
        default: return nil
        }
    }
}

/// Something that turns headset input into Mac input. The app uses `CGEventInjector`; tests use a
/// recorder.
public protocol InputInjector: AnyObject {
    func handle(_ event: InputEvent)
    /// Releases every held button and modifier (stream stop, disconnect).
    func releaseAll()
    /// The primary display absolute coordinates refer to.
    func setDisplay(_ id: CGDirectDisplayID)
    /// Maps screen indices (0 = primary, 1 = screen 2, 2 = screen 3) to their macOS display IDs.
    func setScreenDisplays(_ displays: [UInt8: CGDirectDisplayID])
}

public extension InputInjector {
    func setScreenDisplays(_ displays: [UInt8: CGDirectDisplayID]) {
        if let primary = displays[0] { setDisplay(primary) }
    }
}

/// Accessibility (input injection) permission. `isTrusted` never shows UI; `prompt()` shows the
/// system dialog and is only called from the menu on an explicit user action.
public enum AccessibilityPermission {
    public static var isTrusted: Bool { AXIsProcessTrusted() }

    @discardableResult
    public static func prompt() -> Bool {
        let key = kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String
        return AXIsProcessTrustedWithOptions([key: true] as CFDictionary)
    }

    public static let settingsURLString =
        "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility"
}
