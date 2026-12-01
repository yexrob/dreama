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

    private func rectsTouch(_ a: CGRect, _ b: CGRect) -> Bool {
        let touchX = (a.maxX == b.minX || b.maxX == a.minX) && min(a.maxY, b.maxY) > max(a.minY, b.minY)
        let touchY = (a.maxY == b.minY || b.maxY == a.minY) && min(a.maxX, b.maxX) > max(a.minX, b.minX)
        return touchX || touchY
    }

    private func assertConnectedAndNonOverlapping(_ rects: [CGRect], file: StaticString = #filePath, line: UInt = #line) {
        for i in 0..<rects.count {
            for j in (i + 1)..<rects.count {
                XCTAssertFalse(rects[i].intersects(rects[j]),
                               "rect \(i) (\(rects[i])) overlaps rect \(j) (\(rects[j]))", file: file, line: line)
            }
        }
        // BFS from rect[0] (mainBounds) along touching edges: every display must be reachable
        guard !rects.isEmpty else { return }
        var visited: Set<Int> = [0]
        var queue = [0]
        while !queue.isEmpty {
            let cur = queue.removeFirst()
            for next in 0..<rects.count where !visited.contains(next) {
                if rectsTouch(rects[cur], rects[next]) {
                    visited.insert(next)
                    queue.append(next)
                }
            }
        }
        XCTAssertEqual(visited.count, rects.count,
                       "all displays must form one edge-touching connected graph (visited \(visited.count)/\(rects.count): \(rects))",
                       file: file, line: line)
    }

    func testDirectionalArrangementMapsDirectionsToRowsColumnsTouchingEdges() {
        let main = CGRect(x: 0, y: 0, width: 1512, height: 982)
        let size = CGSize(width: 1280, height: 720)
        let displays: [(screenIndex: UInt8, displayID: CGDirectDisplayID, size: CGSize)] = [
            (1, 101, size), // left of primary (-35 deg, 0 deg) -> swapped from default!
            (2, 102, size), // right of primary (+30 deg, 0 deg)
            (3, 103, size), // far right of primary (+65 deg, 0 deg)
            (4, 104, size), // above-left (-20 deg, +28 deg)
            (5, 105, size), // above-right (+20 deg, +30 deg)
            (6, 106, size), // high above row +2 (0 deg, +62 deg)
            (7, 107, size), // below primary (0 deg, -30 deg)
        ]
        let dirs: [ScreenDirection] = [
            ScreenDirection(screenIndex: 1, azCentiDeg: -3500, elCentiDeg: 0),
            ScreenDirection(screenIndex: 2, azCentiDeg: 3000, elCentiDeg: 0),
            ScreenDirection(screenIndex: 3, azCentiDeg: 6500, elCentiDeg: 0),
            ScreenDirection(screenIndex: 4, azCentiDeg: -2000, elCentiDeg: 2800),
            ScreenDirection(screenIndex: 5, azCentiDeg: 2000, elCentiDeg: 3000),
            ScreenDirection(screenIndex: 6, azCentiDeg: 0, elCentiDeg: 6200),
            ScreenDirection(screenIndex: 7, azCentiDeg: 0, elCentiDeg: -3000),
        ]

        let origins = VirtualDisplayManager.computeDirectionalArrangement(
            mainBounds: main,
            displays: displays,
            directions: dirs
        )
        let rectByID = Dictionary(uniqueKeysWithValues: origins.map { ($0.displayID, CGRect(origin: $0.origin, size: size)) })
        XCTAssertEqual(rectByID.count, 7)

        // Screen 1 snapped flush to left of primary; Screen 2 flush to right; Screen 3 flush to right of Screen 2
        XCTAssertEqual(rectByID[101]!.maxX, main.minX)
        XCTAssertEqual(rectByID[102]!.minX, main.maxX)
        XCTAssertEqual(rectByID[103]!.minX, rectByID[102]!.maxX)

        // Row +1: Screen 4 left of Screen 5, touching horizontally and sitting flush on top of main (y = 0)
        XCTAssertLessThan(rectByID[104]!.minX, rectByID[105]!.minX)
        XCTAssertEqual(rectByID[104]!.maxX, rectByID[105]!.minX)
        XCTAssertEqual(rectByID[104]!.maxY, main.minY)
        XCTAssertEqual(rectByID[105]!.maxY, main.minY)

        // Row +2: Screen 6 stacked flush on top of Row +1 (macOS negative Y)
        XCTAssertEqual(rectByID[106]!.maxY, rectByID[104]!.minY)

        // Row -1: Screen 7 flush beneath primary (macOS positive Y)
        XCTAssertEqual(rectByID[107]!.minY, main.maxY)

        // Zero overlaps & fully edge-connected graph from primary
        assertConnectedAndNonOverlapping([main] + origins.map { CGRect(origin: $0.origin, size: size) })
    }

    func testDirectionalArrangementNeverOverlapsPhysicalDisplaysAndEmptyRestoresDefault() throws {
        let dir = try tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        let main = CGRect(x: 0, y: 0, width: 1512, height: 982)
        let physRight = CGRect(x: 1512, y: 0, width: 1920, height: 1080)
        let physLeft = CGRect(x: -1440, y: 0, width: 1440, height: 900)
        let physAbove = CGRect(x: 0, y: -1080, width: 1512, height: 1080)
        let physBelow = CGRect(x: 0, y: 982, width: 1512, height: 900)

        let backend = MockVirtualDisplayBackend()
        backend.mainDisplayBounds = main
        backend.physicalDisplayBounds = [1: main, 2: physRight, 3: physLeft, 4: physAbove, 5: physBelow]
        let manager = VirtualDisplayManager(backend: backend, stateDirectory: dir)
        let slots = manager.ensureDisplays(count: 4, preset: .hidpi1440, relativeTo: 1)
        XCTAssertEqual(slots.count, 4)

        // Place virtual displays in all 4 cardinal directions directly behind physical monitors
        let dirs = [
            ScreenDirection(screenIndex: 1, azCentiDeg: 3500, elCentiDeg: 0),    // right -> past physRight
            ScreenDirection(screenIndex: 2, azCentiDeg: -3500, elCentiDeg: 0),   // left -> past physLeft
            ScreenDirection(screenIndex: 3, azCentiDeg: 0, elCentiDeg: 3000),    // above -> past physAbove
            ScreenDirection(screenIndex: 4, azCentiDeg: 0, elCentiDeg: -3000),   // below -> past physBelow
        ]
        XCTAssertTrue(manager.rearrangeDisplays(directions: dirs, relativeTo: 1))
        let moved = manager.activeDisplays
        XCTAssertEqual(moved[0].bounds.minX, physRight.maxX)
        XCTAssertEqual(moved[1].bounds.maxX, physLeft.minX)
        XCTAssertEqual(moved[2].bounds.maxY, physAbove.minY)
        XCTAssertEqual(moved[3].bounds.minY, physBelow.maxY)

        assertConnectedAndNonOverlapping([main, physRight, physLeft, physAbove, physBelow] + moved.map(\.bounds))

        // Empty directions falls back to exact v1.1 computeArrangement
        let expectedDefault = VirtualDisplayManager.computeArrangement(
            mainBounds: main,
            existingDisplayBounds: [main, physRight, physLeft, physAbove, physBelow],
            displays: moved.map { ($0.screenIndex, $0.displayID, $0.bounds.size) }
        )
        XCTAssertTrue(manager.rearrangeDisplays(directions: [], relativeTo: 1))
        let restored = manager.activeDisplays
        for (slot, exp) in zip(restored, expectedDefault) {
            XCTAssertEqual(slot.displayID, exp.displayID)
            XCTAssertEqual(slot.bounds.origin, exp.origin)
        }
    }

    func testEnsureDisplaysReappliesStoredArrangementOnTopologyChangeWhenScreensMatch() throws {
        let dir = try tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }

        let main = CGRect(x: 0, y: 0, width: 1512, height: 982)
        let backend = MockVirtualDisplayBackend()
        backend.mainDisplayBounds = main
        backend.physicalDisplayBounds = [1: main]
        let manager = VirtualDisplayManager(backend: backend, stateDirectory: dir)

        // Start with 2 HiDPI displays (default: screen 1 right, screen 2 left).
        let initial = manager.ensureDisplays(count: 2, preset: .hidpi1440, relativeTo: 1)
        XCTAssertEqual(initial.count, 2)
        XCTAssertEqual(initial[0].bounds.minX, main.maxX)
        XCTAssertEqual(initial[1].bounds.maxX, main.minX)

        // Apply custom directional arrangement: swap screen 1 left, screen 2 right.
        let customDirs = [
            ScreenDirection(screenIndex: 1, azCentiDeg: -3500, elCentiDeg: 0),
            ScreenDirection(screenIndex: 2, azCentiDeg: 3500, elCentiDeg: 0),
        ]
        XCTAssertTrue(manager.rearrangeDisplays(directions: customDirs, relativeTo: 1))
        XCTAssertEqual(manager.activeDisplays[0].bounds.maxX, main.minX)
        XCTAssertEqual(manager.activeDisplays[1].bounds.minX, main.maxX)

        // Topology change #1: preset switch forces recreation of both displays -> custom arrangement re-applied!
        let recreated = manager.ensureDisplays(count: 2, preset: .normal1080, relativeTo: 1)
        XCTAssertEqual(recreated.count, 2)
        XCTAssertNotEqual(recreated[0].displayID, initial[0].displayID)
        XCTAssertEqual(recreated[0].bounds.maxX, main.minX, "recreated screen 1 must stay left of primary")
        XCTAssertEqual(recreated[1].bounds.minX, main.maxX, "recreated screen 2 must stay right of primary")

        // Topology change #2: system terminates screen 2, then ensureDisplays recreates it -> arrangement re-applied!
        backend.simulateSystemTermination(displayID: recreated[1].displayID)
        XCTAssertEqual(manager.activeDisplays.count, 1)
        let recovered = manager.ensureDisplays(count: 2, preset: .normal1080, relativeTo: 1)
        XCTAssertEqual(recovered.count, 2)
        XCTAssertEqual(recovered[0].bounds.maxX, main.minX)
        XCTAssertEqual(recovered[1].bounds.minX, main.maxX)

        // Topology change #3: shrink count 2 -> 1 (active {1} is subset of stored {1, 2}) -> screen 1 stays left!
        let shrunk = manager.ensureDisplays(count: 1, preset: .normal1080, relativeTo: 1)
        XCTAssertEqual(shrunk.count, 1)
        XCTAssertEqual(shrunk[0].bounds.maxX, main.minX, "remaining screen 1 must retain its stored left position")

        // Topology change #4: grow count 1 -> 3 (screen 3 not in stored {1, 2}) -> falls back safely to default!
        let grown = manager.ensureDisplays(count: 3, preset: .normal1080, relativeTo: 1)
        XCTAssertEqual(grown.count, 3)
        XCTAssertEqual(grown[0].bounds.minX, main.maxX, "unmatched screen set falls back to default layout")
        assertConnectedAndNonOverlapping([main] + grown.map(\.bounds))

        // Empty reset clears stored arrangement so subsequent preset recreation stays on default.
        XCTAssertTrue(manager.rearrangeDisplays(directions: customDirs, relativeTo: 1))
        XCTAssertTrue(manager.rearrangeDisplays(directions: [], relativeTo: 1))
        let afterReset = manager.ensureDisplays(count: 2, preset: .hidpi1440, relativeTo: 1)
        XCTAssertEqual(afterReset[0].bounds.minX, main.maxX)
        XCTAssertEqual(afterReset[1].bounds.maxX, main.minX)
    }
}
