import CGVirtualDisplayShim
import CoreGraphics
import Foundation

/// Display mode specification for a virtual monitor.
public struct VirtualDisplayMode: Equatable, Sendable {
    public var width: UInt32
    public var height: UInt32
    public var refreshRate: Double

    public init(width: UInt32, height: UInt32, refreshRate: Double = 60.0) {
        self.width = width
        self.height = height
        self.refreshRate = refreshRate
    }
}

/// Resolution preset for virtual displays created on demand.
public enum VirtualDisplayPreset: Equatable, Sendable {
    /// 2560×1440 HiDPI-capable (offers 2560×1440 @ 1x and 1280×720 @ 2x, 60 Hz).
    case hidpi1440
    /// 1920×1080 @ 1x ("普通", 60 Hz).
    case normal1080

    public var maxPixelsWide: UInt32 {
        switch self {
        case .hidpi1440: return 2560
        case .normal1080: return 1920
        }
    }

    public var maxPixelsHigh: UInt32 {
        switch self {
        case .hidpi1440: return 1440
        case .normal1080: return 1080
        }
    }

    public var hiDPI: Bool {
        switch self {
        case .hidpi1440: return true
        case .normal1080: return false
        }
    }

    public var modes: [VirtualDisplayMode] {
        switch self {
        case .hidpi1440:
            return [
                VirtualDisplayMode(width: 2560, height: 1440, refreshRate: 60.0),
                VirtualDisplayMode(width: 1280, height: 720, refreshRate: 60.0),
            ]
        case .normal1080:
            return [
                VirtualDisplayMode(width: 1920, height: 1080, refreshRate: 60.0),
            ]
        }
    }

    /// Fallback logical point size if CGDisplayBounds temporarily reports zero before WindowServer settles.
    public var fallbackLogicalSize: CGSize {
        switch self {
        case .hidpi1440: return CGSize(width: 1280, height: 720)
        case .normal1080: return CGSize(width: 1920, height: 1080)
        }
    }
}

/// Parameters passed to the virtual display backend when creating one display.
public struct VirtualDisplayConfig: Equatable, Sendable {
    public var screenIndex: UInt8
    public var name: String
    public var preset: VirtualDisplayPreset
    public var vendorID: UInt32
    public var productID: UInt32
    public var serialNum: UInt32

    public init(screenIndex: UInt8, name: String, preset: VirtualDisplayPreset,
                vendorID: UInt32 = VirtualDisplayManager.dreamaVendorID,
                productID: UInt32? = nil, serialNum: UInt32? = nil) {
        self.screenIndex = screenIndex
        self.name = name
        self.preset = preset
        self.vendorID = vendorID
        self.productID = productID ?? (0xD300 + UInt32(screenIndex))
        self.serialNum = serialNum ?? (UInt32(screenIndex) + 1)
    }
}

/// Information about a live created virtual display.
public struct VirtualDisplaySlot: Equatable, Sendable {
    public var screenIndex: UInt8
    public var displayID: CGDirectDisplayID
    public var name: String
    public var preset: VirtualDisplayPreset
    public var pixelWidth: Int
    public var pixelHeight: Int
    public var bounds: CGRect

    public init(screenIndex: UInt8, displayID: CGDirectDisplayID, name: String,
                preset: VirtualDisplayPreset, pixelWidth: Int, pixelHeight: Int, bounds: CGRect) {
        self.screenIndex = screenIndex
        self.displayID = displayID
        self.name = name
        self.preset = preset
        self.pixelWidth = pixelWidth
        self.pixelHeight = pixelHeight
        self.bounds = bounds
    }
}

/// Handle owning one live virtual display. Releasing or calling `invalidate()` tears it down.
public protocol VirtualDisplayHandle: AnyObject, Sendable {
    var displayID: CGDirectDisplayID { get }
    func invalidate()
}

/// Abstraction over CoreGraphics virtual display APIs so tests can mock the shim cleanly.
public protocol VirtualDisplayBackend: Sendable {
    var isAvailable: Bool { get }
    func createDisplay(config: VirtualDisplayConfig,
                       onTerminated: @escaping @Sendable () -> Void) -> VirtualDisplayHandle?
    func displayBounds(_ displayID: CGDirectDisplayID) -> CGRect
    func activeDisplayIDs() -> [CGDirectDisplayID]
    @discardableResult
    func configureOrigins(_ origins: [(displayID: CGDirectDisplayID, origin: CGPoint)]) -> Bool
    func restorePermanentConfiguration()
}

/// Live handle wrapping `DreamaVirtualDisplayBox` from `CGVirtualDisplayShim`.
private final class ShimVirtualDisplayHandle: VirtualDisplayHandle, @unchecked Sendable {
    private let box: DreamaVirtualDisplayBox
    let displayID: CGDirectDisplayID

    init(box: DreamaVirtualDisplayBox) {
        self.box = box
        self.displayID = box.displayID
    }

    func invalidate() {
        box.invalidate()
    }
}

/// Production CoreGraphics backend backed by `DreamaCGVirtualDisplayShim`.
public final class CoreGraphicsVirtualDisplayBackend: VirtualDisplayBackend, @unchecked Sendable {
    private let callbackQueue = DispatchQueue(label: "dreama.virtualdisplay.callbacks")

    public init() {}

    public var isAvailable: Bool {
        DreamaCGVirtualDisplayShim.isAvailable()
    }

    public func createDisplay(config: VirtualDisplayConfig,
                              onTerminated: @escaping @Sendable () -> Void) -> VirtualDisplayHandle? {
        guard isAvailable else { return nil }
        let modes = config.preset.modes.map {
            DreamaVirtualDisplayModeSpec(width: $0.width, height: $0.height, refreshRate: $0.refreshRate)
        }
        guard let box = DreamaCGVirtualDisplayShim.createDisplay(
            withName: config.name,
            maxPixelsWide: config.preset.maxPixelsWide,
            maxPixelsHigh: config.preset.maxPixelsHigh,
            vendorID: config.vendorID,
            productID: config.productID,
            serialNum: config.serialNum,
            hiDPI: config.preset.hiDPI,
            modes: modes,
            queue: callbackQueue,
            terminationHandler: onTerminated
        ) else {
            return nil
        }
        return ShimVirtualDisplayHandle(box: box)
    }

    public func displayBounds(_ displayID: CGDirectDisplayID) -> CGRect {
        CGDisplayBounds(displayID)
    }

    public func activeDisplayIDs() -> [CGDirectDisplayID] {
        var count: UInt32 = 0
        guard CGGetActiveDisplayList(0, nil, &count) == .success, count > 0 else { return [] }
        var ids = [CGDirectDisplayID](repeating: 0, count: Int(count))
        guard CGGetActiveDisplayList(count, &ids, &count) == .success else { return [] }
        return Array(ids.prefix(Int(count)))
    }

    @discardableResult
    public func configureOrigins(_ origins: [(displayID: CGDirectDisplayID, origin: CGPoint)]) -> Bool {
        guard !origins.isEmpty else { return true }
        var cfg: CGDisplayConfigRef?
        guard CGBeginDisplayConfiguration(&cfg) == .success, let config = cfg else { return false }
        for item in origins {
            let err = CGConfigureDisplayOrigin(
                config,
                item.displayID,
                Int32(item.origin.x.rounded()),
                Int32(item.origin.y.rounded())
            )
            if err != .success {
                CGCancelDisplayConfiguration(config)
                return false
            }
        }
        return CGCompleteDisplayConfiguration(config, .forSession) == .success
    }

    public func restorePermanentConfiguration() {
        CGRestorePermanentDisplayConfiguration()
    }
}

/// In-memory virtual display backend for `.synthetic` bench/test capture modes so tests and
/// `dreama-host-bench --synthetic` can verify full 3-screen streaming without creating real macOS displays.
public final class SyntheticVirtualDisplayBackend: VirtualDisplayBackend, @unchecked Sendable {
    private final class Handle: VirtualDisplayHandle, @unchecked Sendable {
        let displayID: CGDirectDisplayID
        private let onInvalidate: () -> Void
        init(displayID: CGDirectDisplayID, onInvalidate: @escaping () -> Void) {
            self.displayID = displayID; self.onInvalidate = onInvalidate
        }
        func invalidate() { onInvalidate() }
    }

    private let lock = NSLock()
    private var nextID: CGDirectDisplayID = 900_001
    private var boundsByID: [CGDirectDisplayID: CGRect] = [:]
    public let mainBounds: CGRect

    public init(mainBounds: CGRect = CGRect(x: 0, y: 0, width: 1920, height: 1080)) {
        self.mainBounds = mainBounds
    }

    public var isAvailable: Bool { true }

    public func createDisplay(config: VirtualDisplayConfig,
                              onTerminated: @escaping @Sendable () -> Void) -> VirtualDisplayHandle? {
        _ = onTerminated
        return lock.withLock {
            let id = nextID
            nextID += 1
            boundsByID[id] = CGRect(origin: .zero, size: config.preset.fallbackLogicalSize)
            return Handle(displayID: id) { [weak self] in
                self?.lock.withLock { _ = self?.boundsByID.removeValue(forKey: id) }
            }
        }
    }

    public func displayBounds(_ displayID: CGDirectDisplayID) -> CGRect {
        lock.withLock { boundsByID[displayID] ?? mainBounds }
    }

    public func activeDisplayIDs() -> [CGDirectDisplayID] {
        lock.withLock { Array(boundsByID.keys).sorted() }
    }

    public func configureOrigins(_ origins: [(displayID: CGDirectDisplayID, origin: CGPoint)]) -> Bool {
        lock.withLock {
            for item in origins {
                if var b = boundsByID[item.displayID] {
                    b.origin = item.origin
                    boundsByID[item.displayID] = b
                }
            }
            return true
        }
    }

    public func restorePermanentConfiguration() {}
}

/// Persisted crash-recovery marker written before creating virtual displays and removed after clean teardown.
public struct VirtualDisplayRecoveryMarker: Codable, Equatable, Sendable {
    public struct Entry: Codable, Equatable, Sendable {
        public var screenIndex: UInt8
        public var displayID: UInt32
        public var name: String
        public var vendorID: UInt32
        public var productID: UInt32
        public var serialNum: UInt32
    }

    public var pid: Int32
    public var mainDisplayID: UInt32
    public var entries: [Entry]
}

/// Manages lifecycle, macOS display arrangement, and crash-recovery markers for Dreama's virtual screens
/// (`Dreama 屏幕 2`, `Dreama 屏幕 3`, `Dreama 屏幕 4`, …).
public final class VirtualDisplayManager: @unchecked Sendable {
    public static let dreamaVendorID: UInt32 = 0xD3D0
    /// Practical advertised ceiling on macOS; actual creation tries up to the requested `u8` count
    /// and stops cleanly at the first runtime failure.
    public static let defaultAdvertisedMaxExtraScreens: UInt8 = 15
    public static let recoveryFileName = "virtual-displays-recovery.json"

    private final class DisplayIDBox: @unchecked Sendable {
        private let lock = NSLock()
        private var value: CGDirectDisplayID = 0
        func set(_ id: CGDirectDisplayID) { lock.withLock { value = id } }
        func get() -> CGDirectDisplayID { lock.withLock { value } }
    }

    private struct ManagedDisplay {
        var slot: VirtualDisplaySlot
        var handle: VirtualDisplayHandle
        var vendorID: UInt32
        var productID: UInt32
        var serialNum: UInt32
        var onTerminated: @Sendable (UInt8) -> Void
    }

    private let backend: VirtualDisplayBackend
    private let recoveryFileURL: URL?
    private let pidProvider: () -> Int32
    private let lock = NSLock()

    private var managed: [UInt8: ManagedDisplay] = [:]
    private var lastMainDisplayID: CGDirectDisplayID = 0
    private var _recoveredFromCrash = false

    public init(backend: VirtualDisplayBackend = CoreGraphicsVirtualDisplayBackend(),
                stateDirectory: URL? = nil,
                recoveryFileURL: URL? = nil,
                pidProvider: @escaping () -> Int32 = { ProcessInfo.processInfo.processIdentifier }) {
        self.backend = backend
        self.recoveryFileURL = recoveryFileURL ?? stateDirectory?.appendingPathComponent(Self.recoveryFileName)
        self.pidProvider = pidProvider
        recoverFromPreviousCrashIfNeeded()
    }

    deinit {
        destroyAllDisplays()
    }

    /// True when the underlying CoreGraphics virtual display API is present in this runtime.
    public var isAvailable: Bool {
        backend.isAvailable
    }

    /// True if startup detected and cleaned up a recovery marker left by a crashed previous run.
    public var recoveredFromCrash: Bool {
        lock.withLock { _recoveredFromCrash }
    }

    /// Currently active virtual displays sorted by `screenIndex` (1, then 2).
    public var activeDisplays: [VirtualDisplaySlot] {
        lock.withLock { managed.values.map(\.slot).sorted { $0.screenIndex < $1.screenIndex } }
    }

    /// Lookup display ID for a screen index (1 or 2).
    public func displayID(for screenIndex: UInt8) -> CGDirectDisplayID? {
        lock.withLock { managed[screenIndex]?.slot.displayID }
    }

    /// Localized display name for a virtual screen index (1 -> 「Dreama 屏幕 2」, 2 -> 「Dreama 屏幕 3」, …).
    public static func displayName(for screenIndex: UInt8) -> String {
        switch screenIndex {
        case 1: return L10n.text(.virtualDisplayName2)
        case 2: return L10n.text(.virtualDisplayName3)
        default: return L10n.format(.virtualDisplayNameN, UInt32(screenIndex) + 1)
        }
    }

    /// Pure geometry helper: arranges any number of virtual displays outside the union of
    /// `mainBounds` and all other `existingDisplayBounds` with zero overlap, matching the VR
    /// multi-screen layout:
    /// - Screen 1 right of existing union, Screen 2 left of existing union (row 0)
    /// - Screens 3, 4, 5 above existing union (row +1: center, right, left; macOS negative Y)
    /// - Screens 6, 7, 8 below existing union (row -1: center, right, left; macOS positive Y)
    /// - Additional screens extend rows 0, +1, -1 outward alternating right / left.
    public static func computeArrangement(mainBounds: CGRect,
                                          existingDisplayBounds: [CGRect] = [],
                                          displays: [(screenIndex: UInt8, displayID: CGDirectDisplayID, size: CGSize)])
        -> [(displayID: CGDirectDisplayID, origin: CGPoint)] {
        var occupiedUnion = mainBounds
        for rect in existingDisplayBounds where rect.width > 0 && rect.height > 0 {
            occupiedUnion = occupiedUnion.union(rect)
        }
        let sorted = displays.sorted(by: { $0.screenIndex < $1.screenIndex })
        var origins: [(displayID: CGDirectDisplayID, origin: CGPoint)] = []
        var rowRightX: [Int: CGFloat] = [0: occupiedUnion.maxX]
        var rowLeftX: [Int: CGFloat] = [0: occupiedUnion.minX]
        var rowCount: [Int: Int] = [0: 1] // primary/physical union occupies slot 0 of row 0
        // Precompute vertical envelope of row 0 so upper (+1) and lower (-1) rows never overlap
        // row-0 virtual displays even when a virtual display is taller than `occupiedUnion`.
        var upperAnchorY = occupiedUnion.minY
        var lowerAnchorY = occupiedUnion.maxY
        for item in sorted where item.screenIndex > 0 {
            let y0 = (mainBounds.minY + (mainBounds.height - item.size.height) * 0.5).rounded()
            upperAnchorY = min(upperAnchorY, y0)
            lowerAnchorY = max(lowerAnchorY, y0 + item.size.height)
        }

        // Base row order: main row (0) up to 3 displays, then above (+1) up to 3, then below (-1) up to 3,
        // then extend outward alternating across rows 0, +1, -1.
        let primaryRowOrder = [0, 1, -1]
        var overflowCycle = 0

        for item in sorted where item.screenIndex > 0 {
            let row: Int
            if (rowCount[0] ?? 0) < 3 {
                row = 0
            } else if (rowCount[1] ?? 0) < 3 {
                row = 1
            } else if (rowCount[-1] ?? 0) < 3 {
                row = -1
            } else {
                row = primaryRowOrder[overflowCycle % primaryRowOrder.count]
                overflowCycle += 1
            }

            let countInRow = rowCount[row] ?? 0
            let y: CGFloat
            switch row {
            case 0:
                y = (mainBounds.minY + (mainBounds.height - item.size.height) * 0.5).rounded()
            case 1:
                y = (upperAnchorY - item.size.height).rounded()
            default:
                y = lowerAnchorY.rounded()
            }

            let x: CGFloat
            if countInRow == 0 {
                // First display in an upper/lower row sits centered over/under primary.
                let cx = (mainBounds.minX + (mainBounds.width - item.size.width) * 0.5).rounded()
                x = cx
                rowLeftX[row] = cx
                rowRightX[row] = cx + item.size.width
            } else if countInRow % 2 == 1 {
                // Odd index in row -> right side
                let rx = (rowRightX[row] ?? occupiedUnion.maxX).rounded()
                x = rx
                rowRightX[row] = rx + item.size.width
            } else {
                // Even index in row -> left side
                let lx = ((rowLeftX[row] ?? occupiedUnion.minX) - item.size.width).rounded()
                x = lx
                rowLeftX[row] = lx
            }
            rowCount[row] = countInRow + 1
            origins.append((displayID: item.displayID, origin: CGPoint(x: x, y: y)))
        }
        return origins
    }

    /// Creates up to `count` (`u8`) virtual displays arranged around `mainDisplayID` from scratch.
    /// Existing virtual displays are destroyed first. If the API is unavailable or creation fails for a
    /// screen, stops immediately and keeps the displays that succeeded so primary streaming is unaffected.
    @discardableResult
    public func createDisplays(count: Int,
                               preset: VirtualDisplayPreset = .hidpi1440,
                               relativeTo mainDisplayID: CGDirectDisplayID,
                               onTerminated: @escaping @Sendable (UInt8) -> Void = { _ in }) -> [VirtualDisplaySlot] {
        destroyAllDisplays()
        return ensureDisplays(count: count, preset: preset, relativeTo: mainDisplayID, onTerminated: onTerminated)
    }

    /// Ensures up to `count` (`u8`) virtual displays with `preset` exist around `mainDisplayID`,
    /// reusing existing displays when the preset matches and only adding or removing the difference
    /// so macOS windows stay put across reconnects and screen-count changes.
    @discardableResult
    public func ensureDisplays(count: Int,
                               preset: VirtualDisplayPreset = .hidpi1440,
                               relativeTo mainDisplayID: CGDirectDisplayID,
                               onTerminated: @escaping @Sendable (UInt8) -> Void = { _ in }) -> [VirtualDisplaySlot] {
        let wanted = max(0, min(count, Int(UInt8.max)))
        guard wanted > 0 else {
            destroyAllDisplays()
            return []
        }
        guard backend.isAvailable else {
            destroyAllDisplays()
            DreamaLog.warning("depth3d: CGVirtualDisplay API unavailable on this macOS runtime", category: "display")
            return []
        }

        // If any existing display uses a different preset, recreate cleanly.
        let presetMismatch: Bool = lock.withLock {
            managed.values.contains { $0.slot.preset != preset }
        }
        if presetMismatch {
            destroyAllDisplays()
        }

        // Remove surplus displays (> wanted) and update termination callbacks on retained displays.
        let (surplusHandles, previousMainID, existingIndices): ([VirtualDisplayHandle], CGDirectDisplayID, Set<UInt8>) = lock.withLock {
            var toInvalidate: [VirtualDisplayHandle] = []
            for key in Array(managed.keys) {
                if key > UInt8(wanted) {
                    if let removed = managed.removeValue(forKey: key) {
                        toInvalidate.append(removed.handle)
                    }
                } else if var entry = managed[key] {
                    entry.onTerminated = onTerminated
                    managed[key] = entry
                }
            }
            return (toInvalidate, lastMainDisplayID, Set(managed.keys))
        }
        for h in surplusHandles {
            h.invalidate()
        }

        // Ensure recovery marker exists before creating any new display so a crash mid-creation is caught.
        let needsMarkerSeed = existingIndices.isEmpty
        if needsMarkerSeed {
            writeRecoveryMarker(VirtualDisplayRecoveryMarker(pid: pidProvider(), mainDisplayID: mainDisplayID, entries: []))
        }

        var newlyCreated: [ManagedDisplay] = []
        for idx in 1...UInt8(wanted) {
            if existingIndices.contains(idx) { continue }
            let name = Self.displayName(for: idx)
            let config = VirtualDisplayConfig(screenIndex: idx, name: name, preset: preset)
            let idBox = DisplayIDBox()
            guard let handle = backend.createDisplay(config: config, onTerminated: { [weak self] in
                self?.handleDisplayTerminated(screenIndex: idx, displayID: idBox.get())
            }) else {
                DreamaLog.warning(
                    "depth3d: failed to create virtual display screen=\(idx) name=\(name); stopping at \(existingIndices.count + newlyCreated.count)/\(wanted)",
                    category: "display"
                )
                break
            }
            idBox.set(handle.displayID)
            let rawBounds = backend.displayBounds(handle.displayID)
            let effectiveSize = (rawBounds.width > 0 && rawBounds.height > 0) ? rawBounds.size : preset.fallbackLogicalSize
            let slot = VirtualDisplaySlot(
                screenIndex: idx,
                displayID: handle.displayID,
                name: name,
                preset: preset,
                pixelWidth: Int(preset.maxPixelsWide),
                pixelHeight: Int(preset.maxPixelsHigh),
                bounds: CGRect(origin: rawBounds.origin, size: effectiveSize)
            )
            newlyCreated.append(ManagedDisplay(slot: slot, handle: handle, vendorID: config.vendorID,
                                               productID: config.productID, serialNum: config.serialNum,
                                               onTerminated: onTerminated))
        }

        var allEntries: [ManagedDisplay] = lock.withLock {
            for item in newlyCreated {
                managed[item.slot.screenIndex] = item
            }
            lastMainDisplayID = mainDisplayID
            return managed.values.sorted { $0.slot.screenIndex < $1.slot.screenIndex }
        }

        guard !allEntries.isEmpty else {
            removeRecoveryMarker()
            return []
        }

        let topologyChanged = !newlyCreated.isEmpty || !surplusHandles.isEmpty || previousMainID != mainDisplayID
        if topologyChanged {
            let mainBounds = backend.displayBounds(mainDisplayID)
            if mainBounds.width > 0 && mainBounds.height > 0 {
                let virtualIDs = Set(allEntries.map(\.slot.displayID))
                var existingPhysicalBounds: [CGRect] = [mainBounds]
                for activeID in backend.activeDisplayIDs() where !virtualIDs.contains(activeID) && activeID != mainDisplayID {
                    let b = backend.displayBounds(activeID)
                    if b.width > 0 && b.height > 0 {
                        existingPhysicalBounds.append(b)
                    }
                }
                let inputs = allEntries.map { ($0.slot.screenIndex, $0.slot.displayID, $0.slot.bounds.size) }
                let origins = Self.computeArrangement(
                    mainBounds: mainBounds,
                    existingDisplayBounds: existingPhysicalBounds,
                    displays: inputs
                )
                if backend.configureOrigins(origins) {
                    for i in allEntries.indices {
                        if let placed = origins.first(where: { $0.displayID == allEntries[i].slot.displayID }) {
                            allEntries[i].slot.bounds.origin = placed.origin
                        }
                    }
                    lock.withLock {
                        for item in allEntries {
                            if var current = managed[item.slot.screenIndex], current.slot.displayID == item.slot.displayID {
                                current.slot.bounds.origin = item.slot.bounds.origin
                                managed[item.slot.screenIndex] = current
                            }
                        }
                    }
                } else {
                    DreamaLog.warning("depth3d: CGConfigureDisplayOrigin failed for virtual displays", category: "display")
                }
            }
        }

        persistActiveMarkerLockedState()
        if !newlyCreated.isEmpty || !surplusHandles.isEmpty {
            DreamaLog.info("depth3d: active \(allEntries.count) virtual display(s) (added \(newlyCreated.count), removed \(surplusHandles.count), reused \(existingIndices.count)) relative to main=\(mainDisplayID)",
                           category: "display")
        } else {
            DreamaLog.info("depth3d: reused \(allEntries.count) existing virtual display(s) relative to main=\(mainDisplayID)",
                           category: "display")
        }
        return allEntries.map(\.slot)
    }

    /// Destroys one virtual display (e.g. if capture/encoder setup failed for that screen).
    /// When `expectedDisplayID` is provided, only destroys the slot if its current displayID matches.
    public func destroyDisplay(screenIndex: UInt8, expectedDisplayID: CGDirectDisplayID? = nil) {
        let removed: ManagedDisplay? = lock.withLock {
            guard let current = managed[screenIndex] else { return nil }
            if let expectedDisplayID, current.slot.displayID != expectedDisplayID { return nil }
            return managed.removeValue(forKey: screenIndex)
        }
        guard let removed else { return }
        removed.handle.invalidate()
        persistActiveMarkerLockedState()
        DreamaLog.info("depth3d: destroyed virtual display screen=\(screenIndex) id=\(removed.slot.displayID)", category: "display")
    }

    /// Destroys only displays whose `displayID` is in `displayIDs`, leaving any newer displays untouched.
    public func destroyDisplays(matching displayIDs: Set<CGDirectDisplayID>) {
        guard !displayIDs.isEmpty else { return }
        let removedHandles: [VirtualDisplayHandle] = lock.withLock {
            var handles: [VirtualDisplayHandle] = []
            for (idx, entry) in managed where displayIDs.contains(entry.slot.displayID) {
                managed.removeValue(forKey: idx)
                handles.append(entry.handle)
            }
            if managed.isEmpty { lastMainDisplayID = 0 }
            return handles
        }
        guard !removedHandles.isEmpty else { return }
        for h in removedHandles {
            h.invalidate()
        }
        persistActiveMarkerLockedState()
        DreamaLog.info("depth3d: destroyed \(removedHandles.count) owned virtual display(s)", category: "display")
    }

    /// Destroys all managed virtual displays and clears the crash-recovery marker.
    public func destroyAllDisplays() {
        let handles: [VirtualDisplayHandle] = lock.withLock {
            let h = managed.values.map(\.handle)
            managed.removeAll()
            lastMainDisplayID = 0
            return h
        }
        for h in handles {
            h.invalidate()
        }
        removeRecoveryMarker()
        if !handles.isEmpty {
            DreamaLog.info("depth3d: destroyed \(handles.count) virtual display(s)", category: "display")
        }
    }

    private func handleDisplayTerminated(screenIndex: UInt8, displayID: CGDirectDisplayID) {
        guard displayID != 0 else { return }
        let removed: (ManagedDisplay, @Sendable (UInt8) -> Void)? = lock.withLock {
            guard let current = managed[screenIndex], current.slot.displayID == displayID else {
                return nil
            }
            managed.removeValue(forKey: screenIndex)
            return (current, current.onTerminated)
        }
        guard let (entry, handler) = removed else { return }
        entry.handle.invalidate()
        persistActiveMarkerLockedState()
        DreamaLog.warning("depth3d: virtual display screen=\(screenIndex) id=\(displayID) terminated by system", category: "display")
        handler(screenIndex)
    }

    // MARK: Crash recovery marker

    private func recoverFromPreviousCrashIfNeeded() {
        guard let url = recoveryFileURL,
              FileManager.default.fileExists(atPath: url.path) else { return }
        var staleIDs: [CGDirectDisplayID] = []
        if let data = try? Data(contentsOf: url),
           let marker = try? JSONDecoder().decode(VirtualDisplayRecoveryMarker.self, from: data) {
            let active = Set(backend.activeDisplayIDs())
            staleIDs = marker.entries.map(\.displayID).filter { active.contains($0) }
            DreamaLog.warning(
                "depth3d: recovering virtual display state from previous run pid=\(marker.pid) recorded=\(marker.entries.count) stillActive=\(staleIDs.count)",
                category: "display"
            )
        } else {
            DreamaLog.warning("depth3d: removing unreadable virtual display recovery marker", category: "display")
        }
        // Restore macOS permanent display configuration so no session arrangement or ghost geometry lingers.
        backend.restorePermanentConfiguration()
        removeRecoveryMarker()
        lock.withLock { _recoveredFromCrash = true }
    }

    private func persistActiveMarkerLockedState() {
        let (mainID, entries): (CGDirectDisplayID, [VirtualDisplayRecoveryMarker.Entry]) = lock.withLock {
            let list = managed.values.sorted { $0.slot.screenIndex < $1.slot.screenIndex }.map {
                VirtualDisplayRecoveryMarker.Entry(
                    screenIndex: $0.slot.screenIndex,
                    displayID: $0.slot.displayID,
                    name: $0.slot.name,
                    vendorID: $0.vendorID,
                    productID: $0.productID,
                    serialNum: $0.serialNum
                )
            }
            return (lastMainDisplayID, list)
        }
        if entries.isEmpty {
            removeRecoveryMarker()
        } else {
            writeRecoveryMarker(VirtualDisplayRecoveryMarker(pid: pidProvider(), mainDisplayID: mainID, entries: entries))
        }
    }

    private func writeRecoveryMarker(_ marker: VirtualDisplayRecoveryMarker) {
        guard let url = recoveryFileURL else { return }
        do {
            try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
            let data = try JSONEncoder().encode(marker)
            try data.write(to: url, options: .atomic)
            try? FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: url.path)
        } catch {
            DreamaLog.warning("depth3d: failed to write virtual display recovery marker: \(error.localizedDescription)", category: "display")
        }
    }

    private func removeRecoveryMarker() {
        guard let url = recoveryFileURL else { return }
        try? FileManager.default.removeItem(at: url)
    }
}
