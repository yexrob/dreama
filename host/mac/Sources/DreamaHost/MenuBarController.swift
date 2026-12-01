import AppKit
import DreamaHostCore
import ServiceManagement

/// The menu-bar shell: stream status, the pairing prompt, paired devices, display picker,
/// permissions, depth model state, launch at login, logs, quit. The menu is rebuilt each time it
/// opens, so it always shows the current state.
final class MenuBarController: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private let service: HostService
    private let startServer: () throws -> HostServerHandle
    private var server: HostServerHandle?
    private var serverFailed = false
    private var statusItem: NSStatusItem?
    private let menu = NSMenu()
    private let pairingPanel = PairingPanel()
    /// The status line in the open menu, kept current for the pairing countdown.
    private weak var statusMenuItem: NSMenuItem?
    private static let requestedPermissionKey = "didRequestScreenCaptureOnFirstLaunch"

    init(service: HostService, startServer: @escaping () throws -> HostServerHandle) {
        self.service = service
        self.startServer = startServer
        super.init()
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        item.button?.image = NSImage(systemSymbolName: "view.3d", accessibilityDescription: L10n.text(.appName))
            ?? NSImage(systemSymbolName: "cube.transparent", accessibilityDescription: L10n.text(.appName))
        item.button?.toolTip = L10n.text(.appName)
        menu.delegate = self
        menu.autoenablesItems = false
        item.menu = menu
        statusItem = item

        pairingPanel.onReject = { [weak self] in self?.server?.rejectPendingPairing() }
        pairingPanel.onStop = { [weak self] in self?.server?.closePairing() }
        service.onChange = { [weak self] in
            DispatchQueue.main.async { self?.refresh() }
        }
        DreamaLog.info("Dreama Host \(DreamaHostVersion.string) started (menu bar)")
        requestPermissionOnFirstLaunchIfNeeded()
        service.loadModel()
        do {
            server = try startServer()
        } catch {
            serverFailed = true
            DreamaLog.error("server failed to start: \(error)", category: "app")
        }
        refresh()
    }

    func applicationWillTerminate(_ notification: Notification) {
        service.stopStream()
        server?.stop()
    }

    /// Only the real app bundle, only once, and only if not yet granted.
    private func requestPermissionOnFirstLaunchIfNeeded() {
        guard Bundle.main.bundleIdentifier == DreamaHostVersion.bundleIdentifier,
              case .screen = service.options.capture,
              !ScreenCapturePermission.preflight(),
              !UserDefaults.standard.bool(forKey: Self.requestedPermissionKey) else { return }
        UserDefaults.standard.set(true, forKey: Self.requestedPermissionKey)
        ScreenCapturePermission.request()
    }

    private func refresh() {
        let window = service.pairingWindow
        if let prompt = service.pairingPrompt {
            pairingPanel.show(prompt)
        } else if window.isOpen {
            pairingPanel.showWaiting(window)
        } else {
            pairingPanel.close()
        }
        let streaming = service.streamInfo != nil
        statusItem?.button?.appearsDisabled = !streaming
        statusItem?.button?.toolTip = statusLine()
        statusMenuItem?.title = statusLine()
    }

    private func statusLine() -> String {
        if serverFailed { return L10n.text(.statusServerFailed) }
        if let prompt = service.pairingPrompt { return L10n.format(.statusPairing, prompt.deviceName) }
        let window = service.pairingWindow
        if window.isOpen { return PairingPanel.waitingText(window) }
        if let info = service.streamInfo { return L10n.format(.statusStreaming, info.deviceName) }
        return L10n.text(.statusWaiting)
    }

    // MARK: NSMenuDelegate

    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        menu.addItem(disabled(L10n.format(.aboutLine, L10n.text(.appName), DreamaHostVersion.string)))
        let status = disabled(statusLine())
        menu.addItem(status)
        statusMenuItem = status
        if let info = service.streamInfo {
            let stats = service.pipelineSnapshot()
            let mbps = String(format: "%.1f", Double(stats?.bitrateKbps ?? 0) / 1000)
            menu.addItem(disabled(L10n.format(.statusStreamDetail, info.width, info.height, info.fps,
                                              info.videoCodec.description, mbps)))
            for extra in info.extraScreens {
                menu.addItem(disabled(L10n.format(.statusExtraScreen, extra.name, extra.width, extra.height, extra.fps)))
            }
            let depth: String
            if !info.depthRequested || stats?.depthActive != true {
                depth = L10n.text(.depthOff)
            } else if stats?.depthPaused == true {
                depth = L10n.text(.depthPaused)
            } else {
                depth = L10n.format(.depthOn, String(format: "%.0f", stats?.depthFps ?? 0),
                                    String(format: "%.0f", stats?.depthLatencyMsMedian ?? 0))
            }
            menu.addItem(disabled(L10n.format(.statusDepth, depth)))
        }
        menu.addItem(.separator())

        if case .screen = service.options.capture {
            menu.addItem(permissionItem(.permissionScreen, granted: ScreenCapturePermission.preflight(),
                                        #selector(openScreenPermission)))
        }
        menu.addItem(permissionItem(.permissionAccessibility, granted: AccessibilityPermission.isTrusted,
                                    #selector(openAccessibilityPermission)))
        switch service.modelState {
        case .ready(let name): menu.addItem(disabled(L10n.format(.modelReady, name)))
        case .loading, .notLoaded: menu.addItem(disabled(L10n.text(.modelLoading)))
        case .missing: menu.addItem(disabled(L10n.text(.modelMissing)))
        case .failed: menu.addItem(disabled(L10n.text(.modelFailed)))
        }
        menu.addItem(.separator())

        let pairing = service.pairingWindow.isOpen
            ? action(L10n.text(.pairingStop), #selector(stopPairing))
            : action(L10n.text(.pairingOpen), #selector(openPairing))
        pairing.isEnabled = server != nil
        menu.addItem(pairing)
        let devices = NSMenuItem(title: L10n.text(.devicesMenu), action: nil, keyEquivalent: "")
        devices.submenu = devicesMenu()
        menu.addItem(devices)
        let displays = NSMenuItem(title: L10n.text(.displayMenu), action: nil, keyEquivalent: "")
        displays.submenu = displayMenu()
        menu.addItem(displays)
        if service.virtualDisplaysAvailable {
            let virtualToggle = action(L10n.text(.allowVirtualDisplays), #selector(toggleAllowVirtualDisplays))
            virtualToggle.state = service.allowVirtualDisplays ? .on : .off
            menu.addItem(virtualToggle)
        } else {
            menu.addItem(disabled(L10n.text(.allowVirtualDisplaysUnavailable)))
        }
        menu.addItem(.separator())

        let login = action(L10n.text(.launchAtLogin), #selector(toggleLaunchAtLogin))
        login.state = SMAppService.mainApp.status == .enabled ? .on : .off
        menu.addItem(login)
        menu.addItem(action(L10n.text(.openLogs), #selector(openLogs)))
        menu.addItem(.separator())
        menu.addItem(action(L10n.text(.quit), #selector(quit), key: "q"))
    }

    private func permissionItem(_ name: L10n.Key, granted: Bool, _ selector: Selector) -> NSMenuItem {
        let title = granted ? L10n.format(.permissionGranted, L10n.text(name))
                            : L10n.format(.permissionMissing, L10n.text(name))
        let item = action(title, selector)
        item.state = granted ? .on : .off
        return item
    }

    private func devicesMenu() -> NSMenu {
        let sub = NSMenu()
        sub.autoenablesItems = false
        let list = server?.pairedDevices() ?? []
        if list.isEmpty { sub.addItem(disabled(L10n.text(.devicesNone))) }
        for device in list {
            let item = NSMenuItem(title: L10n.format(.deviceEntry, device.name, device.shortFingerprint),
                                  action: nil, keyEquivalent: "")
            let actions = NSMenu()
            let remove = action(L10n.text(.deviceRemove), #selector(removeDevice(_:)))
            remove.representedObject = device.fingerprintHex
            actions.addItem(remove)
            item.submenu = actions
            sub.addItem(item)
        }
        if let server {
            sub.addItem(.separator())
            sub.addItem(disabled(L10n.format(.hostFingerprint, String(server.hostFingerprintHex.prefix(16)))))
        }
        return sub
    }

    private func displayMenu() -> NSMenu {
        let sub = NSMenu()
        sub.autoenablesItems = false
        let current = service.displayOverride
        let auto = action(L10n.text(.displayAutomatic), #selector(selectDisplay(_:)))
        auto.tag = 0
        auto.state = current == nil ? .on : .off
        sub.addItem(auto)
        let names = Self.screenNames()
        let virtualIDs = service.activeVirtualDisplayIDs
        for display in DisplayCatalog.online() where !virtualIDs.contains(display.id) {
            let name = names[display.id] ?? L10n.format(.displayFallbackName, display.id)
            let item = action(L10n.format(.displayEntry, name, display.pixelWidth, display.pixelHeight),
                              #selector(selectDisplay(_:)))
            item.tag = Int(display.id)
            item.state = current == display.id ? .on : .off
            sub.addItem(item)
        }
        return sub
    }

    static func screenNames() -> [CGDirectDisplayID: String] {
        var names: [CGDirectDisplayID: String] = [:]
        for screen in NSScreen.screens {
            if let number = screen.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? NSNumber {
                names[number.uint32Value] = screen.localizedName
            }
        }
        return names
    }

    private func disabled(_ title: String) -> NSMenuItem {
        let item = NSMenuItem(title: title, action: nil, keyEquivalent: "")
        item.isEnabled = false
        return item
    }

    private func action(_ title: String, _ selector: Selector, key: String = "") -> NSMenuItem {
        let item = NSMenuItem(title: title, action: selector, keyEquivalent: key)
        item.target = self
        item.isEnabled = true
        return item
    }

    // MARK: Actions

    @objc private func selectDisplay(_ sender: NSMenuItem) {
        service.displayOverride = sender.tag == 0 ? nil : CGDirectDisplayID(sender.tag)
    }

    @objc private func toggleAllowVirtualDisplays() {
        service.allowVirtualDisplays.toggle()
    }

    @objc private func openPairing() {
        server?.openPairing()
        DreamaLog.info("pairing opened from the menu", category: "app")
    }

    @objc private func stopPairing() {
        server?.closePairing()
        DreamaLog.info("pairing stopped from the menu", category: "app")
    }

    @objc private func removeDevice(_ sender: NSMenuItem) {
        guard let fingerprint = sender.representedObject as? String else { return }
        server?.removePairedDevice(fingerprintHex: fingerprint)
        DreamaLog.info("removed paired device \(fingerprint.prefix(16))", category: "app")
    }

    @objc private func openScreenPermission() {
        // explicit user action: allowed to show the system prompt
        if !ScreenCapturePermission.preflight() { ScreenCapturePermission.request() }
        if let url = URL(string: ScreenCapturePermission.settingsURLString) { NSWorkspace.shared.open(url) }
    }

    @objc private func openAccessibilityPermission() {
        // explicit user action: the system prompt, then the pane; HostService polls the state
        if !AccessibilityPermission.isTrusted { _ = AccessibilityPermission.prompt() }
        if let url = URL(string: AccessibilityPermission.settingsURLString) { NSWorkspace.shared.open(url) }
    }

    @objc private func openLogs() {
        let url = DreamaLog.logFileURL ?? DreamaLog.defaultLogDirectory
        if FileManager.default.fileExists(atPath: url.path) {
            NSWorkspace.shared.activateFileViewerSelecting([url])
        } else {
            NSWorkspace.shared.open(DreamaLog.defaultLogDirectory)
        }
    }

    @objc private func toggleLaunchAtLogin() {
        do {
            if SMAppService.mainApp.status == .enabled {
                try SMAppService.mainApp.unregister()
            } else {
                try SMAppService.mainApp.register()
            }
        } catch {
            DreamaLog.warning("launch at login change failed: \(error.localizedDescription)", category: "app")
            let alert = NSAlert()
            alert.messageText = L10n.text(.launchAtLoginFailedTitle)
            alert.informativeText = L10n.text(.launchAtLoginFailedBody)
            alert.addButton(withTitle: L10n.text(.ok))
            NSApp.activate(ignoringOtherApps: true)
            alert.runModal()
        }
    }

    @objc private func quit() {
        service.stopStream()
        server?.stop()
        NSApp.terminate(nil)
    }
}
