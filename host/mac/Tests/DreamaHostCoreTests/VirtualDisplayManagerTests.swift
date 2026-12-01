import CoreGraphics
@testable import DreamaHostCore
import Foundation
import XCTest

private final class MockVirtualDisplayHandle: VirtualDisplayHandle, @unchecked Sendable {
    let displayID: CGDirectDisplayID
    private let lock = NSLock()
    private var _invalidated = false
    private let onInvalidate: () -> Void

    init(displayID: CGDirectDisplayID, onInvalidate: @escaping () -> Void) {
        self.displayID = displayID
        self.onInvalidate = onInvalidate
    }

    var invalidated: Bool { lock.withLock { _invalidated } }

    func invalidate() {
        let shouldFire: Bool = lock.withLock {
            guard !_invalidated else { return false }
            _invalidated = true
            return true
        }
        if shouldFire { onInvalidate() }
    }
}

private final class MockVirtualDisplayBackend: VirtualDisplayBackend, @unchecked Sendable {
    private let lock = NSLock()
    var isAvailable: Bool = true
    var failScreenIndices: Set<UInt8> = []
    var mainDisplayBounds: CGRect = CGRect(x: 0, y: 0, width: 1512, height: 982)
    var nextID: CGDirectDisplayID = 500
    var createdConfigs: [VirtualDisplayConfig] = []
    var liveIDs: Set<CGDirectDisplayID> = []
    var physicalDisplayBounds: [CGDirectDisplayID: CGRect] = [:]
    var boundsByID: [CGDirectDisplayID: CGRect] = [:]
    var configuredOrigins: [(displayID: CGDirectDisplayID, origin: CGPoint)] = []
    var configureOriginsCalls = 0
    var restorePermanentCalls = 0
    var terminationHandlers: [UInt8: @Sendable () -> Void] = [:]
    var terminationHandlersByDisplayID: [CGDirectDisplayID: @Sendable () -> Void] = [:]

    func createDisplay(config: VirtualDisplayConfig,
                       onTerminated: @escaping @Sendable () -> Void) -> VirtualDisplayHandle? {
        lock.withLock {
            guard isAvailable, !failScreenIndices.contains(config.screenIndex) else { return nil }
            let id = nextID
            nextID += 1
            createdConfigs.append(config)
            liveIDs.insert(id)
            boundsByID[id] = CGRect(origin: .zero, size: config.preset.fallbackLogicalSize)
            terminationHandlers[config.screenIndex] = onTerminated
            terminationHandlersByDisplayID[id] = onTerminated
            return MockVirtualDisplayHandle(displayID: id) { [weak self] in
                self?.lock.withLock {
                    _ = self?.liveIDs.remove(id)
                }
            }
        }
    }

    func displayBounds(_ displayID: CGDirectDisplayID) -> CGRect {
        lock.withLock {
            if let b = boundsByID[displayID] { return b }
            if let b = physicalDisplayBounds[displayID] { return b }
            return mainDisplayBounds
        }
    }

    func activeDisplayIDs() -> [CGDirectDisplayID] {
        lock.withLock { Array(liveIDs.union(physicalDisplayBounds.keys)).sorted() }
    }

    func configureOrigins(_ origins: [(displayID: CGDirectDisplayID, origin: CGPoint)]) -> Bool {
        lock.withLock {
            configureOriginsCalls += 1
            configuredOrigins = origins
            for item in origins {
                if var b = boundsByID[item.displayID] {
                    b.origin = item.origin
                    boundsByID[item.displayID] = b
                }
            }
            return true
        }
    }

    func restorePermanentConfiguration() {
        lock.withLock { restorePermanentCalls += 1 }
    }

    func simulateSystemTermination(screenIndex: UInt8) {
        let handler = lock.withLock { terminationHandlers[screenIndex] }
        handler?()
    }

    func simulateSystemTermination(displayID: CGDirectDisplayID) {
        let handler = lock.withLock { terminationHandlersByDisplayID[displayID] }
        handler?()
    }
}

final class VirtualDisplayManagerTests: XCTestCase {
    private func tempDir() throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("dreama-vdisp-\(UUID().uuidString.prefix(8))", isDirectory: true)
        try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        return url
    }

    func testCreatesHiDPIAndNormalDisplaysNamedAndArrangedLeftAndRight() throws {
        let dir = try tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        let backend = MockVirtualDisplayBackend()
        backend.mainDisplayBounds = CGRect(x: 0, y: 0, width: 1512, height: 982)
        let manager = VirtualDisplayManager(backend: backend, stateDirectory: dir)
        XCTAssertTrue(manager.isAvailable)
        XCTAssertFalse(manager.recoveredFromCrash)

        // Create 2 HiDPI 1440p displays
        let slots = manager.createDisplays(count: 2, preset: .hidpi1440, relativeTo: 1)
        XCTAssertEqual(slots.count, 2)
        XCTAssertEqual(slots[0].screenIndex, 1)
        XCTAssertEqual(slots[0].name, "Dreama 屏幕 2")
        XCTAssertEqual(slots[0].pixelWidth, 2560)
        XCTAssertEqual(slots[0].pixelHeight, 1440)
        XCTAssertEqual(slots[1].screenIndex, 2)
        XCTAssertEqual(slots[1].name, "Dreama 屏幕 3")
        XCTAssertEqual(slots[1].pixelWidth, 2560)
        XCTAssertEqual(slots[1].pixelHeight, 1440)

        // Verify modes offered: 2560x1440 @ 60Hz + 1280x720 @ 60Hz, hiDPI = true
        XCTAssertEqual(backend.createdConfigs.count, 2)
        XCTAssertTrue(backend.createdConfigs[0].preset.hiDPI)
        XCTAssertEqual(backend.createdConfigs[0].preset.modes, [
            VirtualDisplayMode(width: 2560, height: 1440, refreshRate: 60.0),
            VirtualDisplayMode(width: 1280, height: 720, refreshRate: 60.0),
        ])

        // Verify arrangement: screen 2 right (x = 1512), screen 3 left (x = -1280), vertically centered (y = 131)
        XCTAssertEqual(slots[0].bounds.origin, CGPoint(x: 1512, y: 131))
        XCTAssertEqual(slots[1].bounds.origin, CGPoint(x: -1280, y: 131))
        XCTAssertEqual(backend.liveIDs.count, 2)

        // Recovery marker must exist while displays are live
        let markerURL = dir.appendingPathComponent(VirtualDisplayManager.recoveryFileName)
        XCTAssertTrue(FileManager.default.fileExists(atPath: markerURL.path))

        // Switch to "普通" 1920x1080 @ 1x destroys old displays and creates new 1080p display
        let normalSlots = manager.createDisplays(count: 1, preset: .normal1080, relativeTo: 1)
        XCTAssertEqual(normalSlots.count, 1)
        XCTAssertEqual(normalSlots[0].pixelWidth, 1920)
        XCTAssertEqual(normalSlots[0].pixelHeight, 1080)
        XCTAssertFalse(backend.createdConfigs.last!.preset.hiDPI)
        XCTAssertEqual(backend.createdConfigs.last!.preset.modes, [
            VirtualDisplayMode(width: 1920, height: 1080, refreshRate: 60.0),
        ])
        XCTAssertEqual(backend.liveIDs.count, 1)

        // Destroy removes displays and deletes recovery marker
        manager.destroyAllDisplays()
        XCTAssertTrue(manager.activeDisplays.isEmpty)
        XCTAssertTrue(backend.liveIDs.isEmpty)
        XCTAssertFalse(FileManager.default.fileExists(atPath: markerURL.path))
    }

    func testUnavailableApiAndPartialCreationFailureDegradeGracefully() throws {
        let dir = try tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        let backend = MockVirtualDisplayBackend()
        backend.isAvailable = false
        let manager = VirtualDisplayManager(backend: backend, stateDirectory: dir)
        XCTAssertFalse(manager.isAvailable)
        XCTAssertTrue(manager.createDisplays(count: 2, relativeTo: 1).isEmpty)

        // API available, but screen 2 fails -> screen 1 still created and arranged
        backend.isAvailable = true
        backend.failScreenIndices = [2]
        let slots = manager.createDisplays(count: 2, relativeTo: 1)
        XCTAssertEqual(slots.map(\.screenIndex), [1])
        XCTAssertEqual(backend.liveIDs.count, 1)

        // Single-screen destroy cleans up and clears marker when none remain
        manager.destroyDisplay(screenIndex: 1)
        XCTAssertTrue(manager.activeDisplays.isEmpty)
        XCTAssertTrue(backend.liveIDs.isEmpty)
        XCTAssertFalse(FileManager.default.fileExists(atPath: dir.appendingPathComponent(VirtualDisplayManager.recoveryFileName).path))
    }

    func testCrashRecoveryMarkerRestoresConfigurationAndCleansUpOnStartup() throws {
        let dir = try tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        // Simulate a crashed previous host by leaving a recovery marker on disk
        let markerURL = dir.appendingPathComponent(VirtualDisplayManager.recoveryFileName)
        let marker = VirtualDisplayRecoveryMarker(
            pid: 99999,
            mainDisplayID: 1,
            entries: [
                .init(screenIndex: 1, displayID: 500, name: "Dreama 屏幕 2",
                      vendorID: VirtualDisplayManager.dreamaVendorID, productID: 0xD301, serialNum: 2),
            ]
        )
        try JSONEncoder().encode(marker).write(to: markerURL)

        let backend = MockVirtualDisplayBackend()
        backend.liveIDs = [500]
        let manager = VirtualDisplayManager(backend: backend, stateDirectory: dir)
        XCTAssertTrue(manager.recoveredFromCrash)
        XCTAssertEqual(backend.restorePermanentCalls, 1)
        XCTAssertFalse(FileManager.default.fileExists(atPath: markerURL.path))
    }

    func testSystemTerminationCallbackRemovesDisplayAndNotifiesCaller() throws {
        let dir = try tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        let backend = MockVirtualDisplayBackend()
        let manager = VirtualDisplayManager(backend: backend, stateDirectory: dir)
        final class Recorder: @unchecked Sendable {
            private let lock = NSLock()
            private var items: [UInt8] = []
            func append(_ s: UInt8) { lock.withLock { items.append(s) } }
            var values: [UInt8] { lock.withLock { items } }
        }
        let recorder = Recorder()
        _ = manager.createDisplays(count: 2, relativeTo: 1) { screen in
            recorder.append(screen)
        }
        XCTAssertEqual(manager.activeDisplays.count, 2)

        backend.simulateSystemTermination(screenIndex: 2)
        XCTAssertEqual(recorder.values, [2])
        XCTAssertEqual(manager.activeDisplays.map(\.screenIndex), [1])
        // Marker still exists because screen 1 is still active
        let markerURL = dir.appendingPathComponent(VirtualDisplayManager.recoveryFileName)
        XCTAssertTrue(FileManager.default.fileExists(atPath: markerURL.path))

        backend.simulateSystemTermination(screenIndex: 1)
        XCTAssertEqual(recorder.values, [2, 1])
        XCTAssertTrue(manager.activeDisplays.isEmpty)
        XCTAssertFalse(FileManager.default.fileExists(atPath: markerURL.path))
    }

    func testCreatesManyDisplaysStopsOnFirstFailureAndArrangesWithoutOverlap() throws {
        let dir = try tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        let backend = MockVirtualDisplayBackend()
        backend.mainDisplayBounds = CGRect(x: 0, y: 0, width: 1512, height: 982)
        let manager = VirtualDisplayManager(backend: backend, stateDirectory: dir)

        // Request 11 extra displays (12 total screens): all 11 created, named Dreama 屏幕 2..12, zero overlap.
        let slots = manager.createDisplays(count: 11, preset: .hidpi1440, relativeTo: 1)
        XCTAssertEqual(slots.count, 11)
        XCTAssertEqual(slots[0].name, "Dreama 屏幕 2")
        XCTAssertEqual(slots[1].name, "Dreama 屏幕 3")
        XCTAssertEqual(slots[2].name, "Dreama 屏幕 4")
        XCTAssertEqual(slots[10].name, "Dreama 屏幕 12")
        let allRects = [backend.mainDisplayBounds] + slots.map(\.bounds)
        for i in 0..<allRects.count {
            for j in (i + 1)..<allRects.count {
                XCTAssertFalse(allRects[i].intersects(allRects[j]),
                               "rects \(i) (\(allRects[i])) and \(j) (\(allRects[j])) overlap")
            }
        }

        // If display #4 fails during creation of 8 displays, stop immediately at 3 created (do not create #5..#8).
        backend.failScreenIndices = [4]
        let partial = manager.createDisplays(count: 8, preset: .hidpi1440, relativeTo: 1)
        XCTAssertEqual(partial.map(\.screenIndex), [1, 2, 3])
        XCTAssertEqual(backend.liveIDs.count, 3)

        manager.destroyAllDisplays()
        XCTAssertTrue(backend.liveIDs.isEmpty)
    }

    func testEnsureDisplaysReusesAndAppliesDifferentialUpdates() throws {
        let dir = try tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        let backend = MockVirtualDisplayBackend()
        let manager = VirtualDisplayManager(backend: backend, stateDirectory: dir)

        // Start with 2 displays
        let initial = manager.ensureDisplays(count: 2, preset: .hidpi1440, relativeTo: 1)
        XCTAssertEqual(initial.count, 2)
        let id1 = initial[0].displayID
        let id2 = initial[1].displayID
        let createsAfterInitial = backend.createdConfigs.count
        let arrangesAfterInitial = backend.configureOriginsCalls

        // Reconnect with same count & preset -> reuses exact same displayIDs without creating or re-arranging
        let reused = manager.ensureDisplays(count: 2, preset: .hidpi1440, relativeTo: 1)
        XCTAssertEqual(reused.map(\.displayID), [id1, id2])
        XCTAssertEqual(backend.createdConfigs.count, createsAfterInitial)
        XCTAssertEqual(backend.configureOriginsCalls, arrangesAfterInitial)

        // Grow 2 -> 4 -> keeps id1 and id2, creates only screens 3 and 4
        let grown = manager.ensureDisplays(count: 4, preset: .hidpi1440, relativeTo: 1)
        XCTAssertEqual(grown.map(\.screenIndex), [1, 2, 3, 4])
        XCTAssertEqual(grown[0].displayID, id1)
        XCTAssertEqual(grown[1].displayID, id2)
        XCTAssertEqual(backend.createdConfigs.count, createsAfterInitial + 2)

        // Shrink 4 -> 1 -> keeps id1, destroys screens 2, 3, 4
        let shrunk = manager.ensureDisplays(count: 1, preset: .hidpi1440, relativeTo: 1)
        XCTAssertEqual(shrunk.map(\.displayID), [id1])
        XCTAssertEqual(backend.liveIDs, [id1])

        // Preset change (.hidpi1440 -> .normal1080) -> recreates with new displayID
        let changed = manager.ensureDisplays(count: 1, preset: .normal1080, relativeTo: 1)
        XCTAssertEqual(changed.count, 1)
        XCTAssertNotEqual(changed[0].displayID, id1)
        XCTAssertFalse(backend.liveIDs.contains(id1))
    }

    func testTerminationCallbackKeyedByDisplayIDIgnoresStaleDisplayAndUpdatesOnReuse() throws {
        let dir = try tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        final class Box: @unchecked Sendable {
            private let lock = NSLock()
            private var items: [String] = []
            func append(_ s: String) { lock.withLock { items.append(s) } }
            var values: [String] { lock.withLock { items } }
        }
        let log = Box()
        let backend = MockVirtualDisplayBackend()
        let manager = VirtualDisplayManager(backend: backend, stateDirectory: dir)

        let first = manager.ensureDisplays(count: 1, preset: .hidpi1440, relativeTo: 1) { idx in
            log.append("gen1:\(idx)")
        }
        let oldID = first[0].displayID

        // Reuse with gen2 callback -> termination must invoke gen2, not gen1
        let reused = manager.ensureDisplays(count: 1, preset: .hidpi1440, relativeTo: 1) { idx in
            log.append("gen2:\(idx)")
        }
        XCTAssertEqual(reused[0].displayID, oldID)

        // Recreate (new preset -> new displayID at screenIndex=1), then fire oldID's late termination callback
        let replaced = manager.ensureDisplays(count: 1, preset: .normal1080, relativeTo: 1) { idx in
            log.append("gen3:\(idx)")
        }
        let newID = replaced[0].displayID
        XCTAssertNotEqual(newID, oldID)

        backend.simulateSystemTermination(displayID: oldID)
        XCTAssertTrue(log.values.isEmpty, "stale displayID termination must be ignored")
        XCTAssertEqual(manager.activeDisplays.map(\.displayID), [newID], "new display must survive stale callback")

        // Firing the current displayID invokes gen3 callback and removes the display
        backend.simulateSystemTermination(displayID: newID)
        XCTAssertEqual(log.values, ["gen3:1"])
        XCTAssertTrue(manager.activeDisplays.isEmpty)
    }

    func testArrangementAvoidsUnionOfAllPhysicalDisplaysAndTallVirtualDisplays() throws {
        let dir = try tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        let backend = MockVirtualDisplayBackend()
        let mainRect = CGRect(x: 0, y: 0, width: 1512, height: 982)
        let extRight = CGRect(x: 1512, y: -200, width: 2560, height: 1440)
        let extLeft = CGRect(x: -1920, y: 0, width: 1920, height: 1080)
        backend.mainDisplayBounds = mainRect
        backend.physicalDisplayBounds = [1: mainRect, 2: extRight, 3: extLeft]

        let manager = VirtualDisplayManager(backend: backend, stateDirectory: dir)
        let slots = manager.ensureDisplays(count: 8, preset: .normal1080, relativeTo: 1)
        XCTAssertEqual(slots.count, 8)

        // Screen 1 must be right of extRight (x >= 4072), Screen 2 left of extLeft (maxX <= -1920).
        XCTAssertGreaterThanOrEqual(slots[0].bounds.minX, extRight.maxX)
        XCTAssertLessThanOrEqual(slots[1].bounds.maxX, extLeft.minX)

        // Zero overlap between any physical monitor or virtual display!
        let allRects = [mainRect, extRight, extLeft] + slots.map(\.bounds)
        for i in 0..<allRects.count {
            for j in (i + 1)..<allRects.count {
                XCTAssertFalse(allRects[i].intersects(allRects[j]),
                               "rect \(i) (\(allRects[i])) overlaps rect \(j) (\(allRects[j]))")
            }
        }
    }
}
