import Foundation

/// User-visible strings. The Chinese text lives in `Resources/zh-Hans.lproj/Localizable.strings`;
/// code only refers to keys. `allKeys` lets tests check that every key has a translation.
public enum L10n {
    public enum Key: String, CaseIterable, Sendable {
        case appName = "app.name"
        case aboutLine = "menu.about"                    // "%@ · 版本 %@"
        case statusWaiting = "status.waiting"
        case statusPairing = "status.pairing"            // "正在与 %@ 配对"
        case statusStreaming = "status.streaming"        // "正在串流到 %@"
        case statusStreamDetail = "status.stream_detail" // "%d × %d · %d 帧/秒 · %@ · %@ Mbit/s"
        case statusExtraScreen = "status.extra_screen"   // "虚拟副屏：%@（%d × %d · %d 帧/秒）"
        case statusDepth = "status.depth"                // "深度：%@"
        case statusPaused = "status.paused"
        case statusServerFailed = "status.server_failed"
        case depthOn = "depth.on"                        // "开（%@ 帧/秒，%@ 毫秒）"
        case depthOff = "depth.off"
        case depthPaused = "depth.paused"
        case pairingTitle = "pairing.title"              // "%@ 请求配对"
        case pairingPrompt = "pairing.prompt"            // "%@ 请求配对 — PIN %@"
        case pairingHelp = "pairing.help"
        case pairingReject = "pairing.reject"
        case pairingOpen = "menu.pairing.open"           // "配对新头显…"
        case pairingStop = "menu.pairing.stop"           // "停止配对"
        case statusPairingOpen = "status.pairing_open"   // "正在等待头显配对（还剩 %@）"
        case statusPairingOpenNoDeadline = "status.pairing_open_no_deadline"
        case pairingWaitingHelp = "pairing.waiting_help"
        case devicesMenu = "menu.devices"
        case devicesNone = "menu.devices.none"
        case deviceUnknown = "menu.devices.unknown"
        case deviceRemove = "menu.devices.remove"        // "移除"
        case deviceEntry = "menu.devices.entry"          // "%@（%@）"
        case hostFingerprint = "menu.host_fingerprint"   // "本机指纹：%@"
        case displayMenu = "menu.display"
        case displayAutomatic = "menu.display.automatic"
        case displayEntry = "menu.display.entry"         // "%@（%d × %d）"
        case displayFallbackName = "menu.display.fallback_name" // "显示器 %u"
        case virtualDisplayName2 = "virtual_display.name.2"     // "Dreama 屏幕 2"
        case virtualDisplayName3 = "virtual_display.name.3"     // "Dreama 屏幕 3"
        case virtualDisplayNameN = "virtual_display.name.n"     // "Dreama 屏幕 %u"
        case allowVirtualDisplays = "menu.allow_virtual_displays"
        case allowVirtualDisplaysUnavailable = "menu.allow_virtual_displays_unavailable"
        case permissionScreen = "permission.screen"
        case permissionAccessibility = "permission.accessibility"
        case permissionGranted = "permission.granted"    // "%@：已允许"
        case permissionMissing = "permission.missing"    // "%@：未允许，点按前往设置…"
        case modelReady = "model.ready"                  // "深度模型：%@"
        case modelLoading = "model.loading"
        case modelMissing = "model.missing"
        case modelFailed = "model.failed"
        case openLogs = "menu.open_logs"
        case launchAtLogin = "menu.launch_at_login"
        case launchAtLoginFailedTitle = "alert.launch_at_login_failed.title"
        case launchAtLoginFailedBody = "alert.launch_at_login_failed.body"
        case quit = "menu.quit"
        case ok = "button.ok"
    }

    public static func text(_ key: Key) -> String {
        guard let bundle = resourceBundle else { return key.rawValue }
        return bundle.localizedString(forKey: key.rawValue, value: key.rawValue, table: "Localizable")
    }

    public static func format(_ key: Key, _ args: CVarArg...) -> String {
        String(format: text(key), locale: Locale(identifier: "zh_Hans"), arguments: args)
    }

    /// Whether a translation exists for `key` (used by tests).
    public static func hasTranslation(_ key: Key) -> Bool {
        guard let bundle = resourceBundle else { return false }
        let sentinel = "\u{1}missing\u{1}"
        return bundle.localizedString(forKey: key.rawValue, value: sentinel, table: "Localizable") != sentinel
    }

    /// The bundle holding `zh-Hans.lproj/Localizable.strings`.
    ///
    /// `Bundle.module` traps when its bundle is not where the build put it, which happens once the
    /// executable is copied into an .app, so look in the known places ourselves: the app's
    /// Contents/Resources (build-app.sh copies the strings there), then a SwiftPM resource bundle
    /// next to the executable or inside Contents/Resources (both build systems name it
    /// `<package>_<target>.bundle`).
    public static let resourceBundle: Bundle? = {
        let fm = FileManager.default
        func hasStrings(_ url: URL) -> Bool {
            fm.fileExists(atPath: url.appendingPathComponent("zh-Hans.lproj/Localizable.strings").path)
        }
        if let res = Bundle.main.resourceURL, hasStrings(res) { return Bundle.main }
        var dirs: [URL] = []
        if let res = Bundle.main.resourceURL { dirs.append(res) }
        if let exe = Bundle.main.executableURL?.deletingLastPathComponent() { dirs.append(exe) }
        dirs.append(Bundle(for: BundleToken.self).bundleURL.deletingLastPathComponent())
        let names = ["DreamaHost_DreamaHostCore.bundle", "DreamaHostCore_DreamaHostCore.bundle"]
        for dir in dirs {
            for name in names {
                let url = dir.appendingPathComponent(name)
                let resources = url.appendingPathComponent("Contents/Resources")
                if hasStrings(url) || hasStrings(resources), let bundle = Bundle(url: url) { return bundle }
            }
            if let items = try? fm.contentsOfDirectory(at: dir, includingPropertiesForKeys: nil) {
                for url in items where url.pathExtension == "bundle" && url.lastPathComponent.contains("DreamaHostCore") {
                    if hasStrings(url) || hasStrings(url.appendingPathComponent("Contents/Resources")),
                       let bundle = Bundle(url: url) { return bundle }
                }
            }
        }
        return nil
    }()
}

private final class BundleToken {}
