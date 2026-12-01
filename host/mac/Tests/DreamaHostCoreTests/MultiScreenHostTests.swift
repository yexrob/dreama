import CoreGraphics
import CoreVideo
@testable import DreamaHostCore
@testable import DreamaHostServer
import DreamaNet
import Foundation
import XCTest

/// Capture source that emits one real frame followed by `.idle` ticks to test secondary screen
/// idle-frame suppression and 2 s keyframe heartbeat.
private final class IdleAfterFirstFrameSource: CaptureSource, @unchecked Sendable {
    let label = "idle-test"
    private var timer: DispatchSourceTimer?
    private let queue = DispatchQueue(label: "test.idle.source")
    private var sentFirst = false

    func start(_ request: CaptureRequest, video: @escaping (CaptureEvent) -> Void,
               audio: @escaping (CapturedAudio) -> Void) {
        _ = audio
        var pb: CVPixelBuffer?
        CVPixelBufferCreate(kCFAllocatorDefault, request.width, request.height,
                            kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, nil, &pb)
        let buffer = pb!
        let t = DispatchSource.makeTimerSource(queue: queue)
        t.schedule(deadline: .now(), repeating: .milliseconds(25))
        t.setEventHandler { [weak self] in
            guard let self else { return }
            if !self.sentFirst {
                self.sentFirst = true
                video(.frame(CapturedFrame(pixelBuffer: buffer, captureNs: HostClock.nowNs())))
            } else {
                video(.idle(captureNs: HostClock.nowNs()))
            }
        }
        timer = t
        t.resume()
    }

    func setFrameRate(_ fps: Int) {}
    func stop() { queue.sync { timer?.cancel(); timer = nil } }
}

private final class RecordingSink: MediaSink, @unchecked Sendable {
    private let lock = NSLock()
    private var _frames: [EncodedVideoFrame] = []
    var frames: [EncodedVideoFrame] { lock.withLock { _frames } }
    func submitVideo(_ frame: EncodedVideoFrame) { lock.withLock { _frames.append(frame) } }
    func submitDepth(_ frame: DepthFrameOutput) {}
    func submitAudio(_ packet: AudioPacketOutput) {}
    var sendBacklogNs: UInt64 { 0 }
}

private final class ControlledVirtualDisplayBackend: VirtualDisplayBackend, @unchecked Sendable {
    private final class Handle: VirtualDisplayHandle, @unchecked Sendable {
        let displayID: CGDirectDisplayID
        private let onInv: () -> Void
        init(displayID: CGDirectDisplayID, onInv: @escaping () -> Void) { self.displayID = displayID; self.onInv = onInv }
        func invalidate() { onInv() }
    }

    private let lock = NSLock()
    var isAvailable: Bool = true
    var liveIDs: Set<CGDirectDisplayID> = []
    var boundsByID: [CGDirectDisplayID: CGRect] = [:]
    var nextID: CGDirectDisplayID = 700
    var mainBounds = CGRect(x: 0, y: 0, width: 1512, height: 982)
    var terminationHandlers: [UInt8: @Sendable () -> Void] = [:]

    func createDisplay(config: VirtualDisplayConfig,
                       onTerminated: @escaping @Sendable () -> Void) -> VirtualDisplayHandle? {
        lock.withLock {
            guard isAvailable else { return nil }
            let id = nextID
            nextID += 1
            liveIDs.insert(id)
            boundsByID[id] = CGRect(origin: .zero, size: config.preset.fallbackLogicalSize)
            terminationHandlers[config.screenIndex] = onTerminated
            return Handle(displayID: id) { [weak self] in
                self?.lock.withLock { _ = self?.liveIDs.remove(id) }
            }
        }
    }

    func displayBounds(_ displayID: CGDirectDisplayID) -> CGRect {
        lock.withLock { boundsByID[displayID] ?? mainBounds }
    }

    func activeDisplayIDs() -> [CGDirectDisplayID] {
        lock.withLock { Array(liveIDs).sorted() }
    }

    func configureOrigins(_ origins: [(displayID: CGDirectDisplayID, origin: CGPoint)]) -> Bool {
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

    func restorePermanentConfiguration() {}

    func terminate(screenIndex: UInt8) {
        let h = lock.withLock { terminationHandlers[screenIndex] }
        h?()
    }
}

final class MultiScreenHostTests: XCTestCase {
    func testBitrateAllocatorSplitAndResplit() {
        // Single screen -> 100 % to primary
        XCTAssertEqual(BitrateAllocator.allocate(totalKbps: 40_000, secondaryScreens: []), [0: 40_000])

        // 2 screens -> 60 % primary, 40 % secondary
        XCTAssertEqual(BitrateAllocator.allocate(totalKbps: 40_000, secondaryScreens: [1]), [0: 24_000, 1: 16_000])

        // 3 screens -> 60 % primary, 20 % each secondary
        XCTAssertEqual(BitrateAllocator.allocate(totalKbps: 40_000, secondaryScreens: [1, 2]),
                       [0: 24_000, 1: 8_000, 2: 8_000])

        // AIMD reduction -> proportional 60 / 20 / 20 re-split
        XCTAssertEqual(BitrateAllocator.allocate(totalKbps: 20_000, secondaryScreens: [1, 2]),
                       [0: 12_000, 1: 4_000, 2: 4_000])

        // 4 screens (beyond 3) -> primary keeps 40 %, remaining 60 % split evenly across 3 secondaries (20 % each)
        XCTAssertEqual(BitrateAllocator.allocate(totalKbps: 40_000, secondaryScreens: [1, 2, 3]),
                       [0: 16_000, 1: 8_000, 2: 8_000, 3: 8_000])

        // 6 screens -> primary keeps 40 % (16_000), 5 secondaries split 24_000 evenly (4_800 each)
        XCTAssertEqual(BitrateAllocator.allocate(totalKbps: 40_000, secondaryScreens: [1, 2, 3, 4, 5]),
                       [0: 16_000, 1: 4_800, 2: 4_800, 3: 4_800, 4: 4_800, 5: 4_800])

        // 12 screens -> primary keeps 40 % (16_000), 11 secondaries split 24_000 evenly (2_181 each)
        let twelve = BitrateAllocator.allocate(totalKbps: 40_000, secondaryScreens: Array(1...11))
        XCTAssertEqual(twelve[0], 16_000)
        XCTAssertGreaterThanOrEqual(Double(twelve[0]!) / 40_000.0, 0.40)
        for s: UInt8 in 1...11 {
            XCTAssertEqual(twelve[s], 2_181)
        }

        // Floor scaling: sum across all screens must NEVER exceed totalKbps even with many extras at low bitrate.
        let low2 = BitrateAllocator.allocate(totalKbps: 2_000, secondaryScreens: [1, 2])
        XCTAssertLessThanOrEqual(low2.values.reduce(0, +), 2_000)
        XCTAssertGreaterThanOrEqual(low2[0] ?? 0, 1_200) // primary keeps >= 60%
        XCTAssertGreaterThan(low2[1] ?? 0, 0)
        XCTAssertEqual(low2[1], low2[2])

        // 15 extras at 2000 kbps: nominal floors would be 9000 kbps, scaled floors must stay <= 2000 kbps
        let fifteenLow = BitrateAllocator.allocate(totalKbps: 2_000, secondaryScreens: Array(1...15))
        let fifteenLowSum = fifteenLow.values.reduce(0, +)
        XCTAssertLessThanOrEqual(fifteenLowSum, 2_000, "sum \(fifteenLowSum) must not exceed 2000 kbps")
        XCTAssertGreaterThanOrEqual(fifteenLow[0] ?? 0, 800, "primary must keep at least 40% (800 kbps)")
        for s: UInt8 in 1...15 {
            XCTAssertGreaterThan(fifteenLow[s] ?? 0, 0)
            XCTAssertEqual(fifteenLow[s], fifteenLow[1])
        }

        // Sweep total bitrates and screen counts to verify sum <= total and primary share invariant
        for total: UInt32 in [500, 1_500, 2_000, 5_000, 10_000, 40_000] {
            for extraCount in 1...20 {
                let secs = (1...extraCount).map { UInt8($0) }
                let split = BitrateAllocator.allocate(totalKbps: total, secondaryScreens: secs)
                let sum = split.values.reduce(0, +)
                XCTAssertLessThanOrEqual(sum, total, "sum \(sum) exceeded \(total) for \(extraCount) extras")
                let expectedShare = BitrateAllocator.primaryShare(forTotalScreens: 1 + extraCount)
                XCTAssertGreaterThanOrEqual(Double(split[0] ?? 0) + 1.0, Double(total) * expectedShare,
                                            "primary dropped below share for total=\(total) extras=\(extraCount)")
            }
        }
    }

    func testMultiDisplayInputMappingAndDragAcrossDisplays() {
        let boundsMap: [CGDirectDisplayID: CGRect] = [
            1: CGRect(x: 0, y: 0, width: 1512, height: 982),         // primary
            2: CGRect(x: 1512, y: 131, width: 1280, height: 720),    // screen 2 (right)
            3: CGRect(x: -1280, y: 131, width: 1280, height: 720),   // screen 3 (left)
        ]
        var posted: [CGEvent] = []
        let injector = CGEventInjector(
            displayID: 1,
            post: { posted.append($0) },
            isTrusted: { true },
            bounds: { boundsMap[$0] ?? .zero },
            clock: { 1_000_000 }
        )
        injector.setScreenDisplays([0: 1, 1: 2, 2: 3])

        // Center of primary
        injector.handle(.pointerMoveScreen(screen: 0, x: 32768, y: 32768))
        XCTAssertEqual(posted.last!.location.x, 756, accuracy: 1.0)
        XCTAssertEqual(posted.last!.location.y, 491, accuracy: 1.0)

        // Start left-drag on primary and drag into screen 2 (right)
        injector.handle(.button(0, down: true))
        injector.handle(.pointerMoveScreen(screen: 1, x: 0, y: 0))
        XCTAssertEqual(posted.last!.type, .leftMouseDragged)
        XCTAssertEqual(posted.last!.location.x, 1512, accuracy: 0.5)
        XCTAssertEqual(posted.last!.location.y, 131, accuracy: 0.5)

        // Drag into screen 3 (left, negative global X)
        injector.handle(.pointerMoveScreen(screen: 2, x: 65535, y: 65535))
        XCTAssertEqual(posted.last!.type, .leftMouseDragged)
        XCTAssertEqual(posted.last!.location.x, -1, accuracy: 1.0)
        XCTAssertEqual(posted.last!.location.y, 850, accuracy: 1.0)

        // Unknown screen index is silently dropped
        let countBefore = posted.count
        injector.handle(.pointerMoveScreen(screen: 9, x: 100, y: 100))
        XCTAssertEqual(posted.count, countBefore)

        // ReleaseAll lifts held mouse button
        injector.releaseAll()
        XCTAssertEqual(posted.last!.type, .leftMouseUp)
    }

    func testSecondaryIdleSuppressesFramesWithPeriodicKeyframeHeartbeat() throws {
        let sink = RecordingSink()
        let config = StreamConfiguration(
            screenIndex: 1, displayID: 700, width: 320, height: 180, fps: 30,
            videoCodecs: [.hevc, .h264], bitrateKbps: 2_000, requireHardwareEncoder: false,
            depth: nil, aligned: false, audioCodec: nil,
            idleKeyframeHeartbeatNs: 180_000_000 // 180 ms for fast unit test
        )
        let pipeline = try StreamPipeline(configuration: config, source: IdleAfterFirstFrameSource(),
                                          model: nil, sink: sink)
        pipeline.start()
        Thread.sleep(forTimeInterval: 0.55)
        pipeline.stop()

        let frames = sink.frames
        // Expect 1 initial frame + ~2 keyframe heartbeats (definitely far fewer than 16 frames @ 30fps!)
        XCTAssertGreaterThanOrEqual(frames.count, 2, "should emit initial frame plus idle keyframe heartbeat")
        XCTAssertLessThan(frames.count, 8, "idle screen must not keep sending 30 fps frames")
        XCTAssertTrue(frames.allSatisfy { $0.screenIndex == 1 && !$0.hasDepth })
        XCTAssertTrue(frames.allSatisfy(\.isKeyframe), "initial and heartbeat frames must all be IDR keyframes")
    }

    func testThreeScreenLoopbackE2EWithBitrateResplitAndMidSessionDrop() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("dreama-e2e-ms-\(UUID().uuidString.prefix(8))", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let suiteName = "dev.dreama.test.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        var options = HostService.Options()
        options.capture = .synthetic(width: 640, height: 360)
        options.model = .none
        options.requireHardwareEncoder = false
        options.stateDirectory = dir.appendingPathComponent("host", isDirectory: true)

        let vdisp = ControlledVirtualDisplayBackend()
        let service = HostService(options: options, injector: NoopInputInjector(),
                                  virtualDisplayBackend: vdisp, defaults: defaults)
        service.secondarySourceFactory = { (_: VirtualDisplaySlot) in SyntheticCaptureSource(displayWidth: 640, displayHeight: 360) }

        // Default allowVirtualDisplays == true -> multiScreen cap set
        XCTAssertTrue(service.allowVirtualDisplays)
        XCTAssertNotEqual(service.hostCaps & HostCapabilities.multiScreen, 0)
        service.allowVirtualDisplays = false
        XCTAssertEqual(service.hostCaps & HostCapabilities.multiScreen, 0)
        service.allowVirtualDisplays = true
        XCTAssertNotEqual(service.hostCaps & HostCapabilities.multiScreen, 0)

        let pinBox = PinBox()
        let bridge = try HostServerBridge.start(
            service: service, port: 0, stateDirectory: options.stateDirectory!,
            hostName: "Test Multi Mac", advertise: false,
            pairingObserver: { pinBox.set($0) }
        )
        defer { bridge.stop() }
        bridge.server.openPairing(durationSec: 30)

        let clientDir = dir.appendingPathComponent("client", isDirectory: true)
        let clientCfg = DreamaClient.Configuration(
            deviceName: "Test Multi PICO",
            clientCaps: ClientCaps.hevc | ClientCaps.h264 | ClientCaps.opus | ClientCaps.sendsInput | ClientCaps.multiScreen,
            stateDirectory: clientDir
        )
        let client = try DreamaClient(configuration: clientCfg)
        defer { client.disconnect() }

        let received = ScreenFrameBox()
        client.eventHandler = { e in
            switch e {
            case .video(let v): received.recordFrame(v)
            case .screenStatus(let st): received.recordStatus(st)
            default: break
            }
        }

        let ack = try await client.connect(host: "127.0.0.1", port: bridge.controlPort)
        XCTAssertNotEqual(ack.hostCaps & HostCaps.multiScreen, 0)
        _ = try await client.pair { _ in
            let deadline = Date().addingTimeInterval(3)
            while Date() < deadline {
                if let p = pinBox.value { return p }
                try? await Task.sleep(nanoseconds: 10_000_000)
            }
            return nil
        }

        let req = StartStreamRequest(
            videoCodecs: 0b11, audioCodecs: 0, flags: StartStreamRequest.Flag.input,
            maxWidth: 640, maxHeight: 360, fps: 30, maxBitrateKbps: 20_000,
            depthWidth: 0, depthHeight: 0, extraScreens: 2, extraScreenFps: 30, extraScreenFlags: 1
        )
        let started = try await client.startStream(req)
        XCTAssertEqual(started.setup.extraScreens.count, 2)
        XCTAssertTrue(started.setup.extraScreens.allSatisfy(\.created))
        XCTAssertEqual(service.streamInfo?.extraScreens.count, 2)
        XCTAssertEqual(vdisp.liveIDs.count, 2)

        // Verify 60 / 20 / 20 bitrate split on pipelines
        service.setTargetBitrate(20_000)
        XCTAssertEqual(service.pipelineSnapshot()?.bitrateKbps, 12_000)
        XCTAssertEqual(service.secondaryPipelineSnapshot(screenIndex: 1)?.bitrateKbps, 4_000)
        XCTAssertEqual(service.secondaryPipelineSnapshot(screenIndex: 2)?.bitrateKbps, 4_000)

        // Wait for frames on all 3 screens
        let deadline = Date().addingTimeInterval(5)
        while Date() < deadline {
            let counts = received.counts
            if (counts[0] ?? 0) >= 3 && (counts[1] ?? 0) >= 2 && (counts[2] ?? 0) >= 2 { break }
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        let counts = received.counts
        XCTAssertGreaterThanOrEqual(counts[0] ?? 0, 3, "primary screen should deliver frames")
        XCTAssertGreaterThanOrEqual(counts[1] ?? 0, 2, "screen 2 should deliver frames")
        XCTAssertGreaterThanOrEqual(counts[2] ?? 0, 2, "screen 3 should deliver frames")

        // Simulate macOS removing screen 3 mid-session -> SCREEN_STATUS arrives, bitrate re-splits 60/40
        vdisp.terminate(screenIndex: 2)
        let statusDeadline = Date().addingTimeInterval(3)
        while Date() < statusDeadline && received.statuses.isEmpty {
            try await Task.sleep(nanoseconds: 15_000_000)
        }
        XCTAssertEqual(received.statuses.last, ScreenStatus(screenIndex: 2, state: .unavailable, reason: .displayRemoved))
        XCTAssertEqual(service.pipelineSnapshot()?.bitrateKbps, 12_000)
        XCTAssertEqual(service.secondaryPipelineSnapshot(screenIndex: 1)?.bitrateKbps, 8_000)
        XCTAssertNil(service.secondaryPipelineSnapshot(screenIndex: 2))
        XCTAssertEqual(service.streamInfo?.extraScreens.map { $0.screenIndex }, [1])

        // Stop stream -> all virtual displays destroyed & recovery marker removed
        service.stopStream()
        XCTAssertTrue(vdisp.liveIDs.isEmpty)
        let marker = options.stateDirectory!.appendingPathComponent(VirtualDisplayManager.recoveryFileName)
        XCTAssertFalse(FileManager.default.fileExists(atPath: marker.path))
    }
}

private final class NoopInputInjector: InputInjector {
    func handle(_ event: DreamaHostCore.InputEvent) {}
    func releaseAll() {}
    func setDisplay(_ id: CGDirectDisplayID) {}
}

private final class PinBox: @unchecked Sendable {
    private let lock = NSLock()
    private var _v: String?
    func set(_ v: String?) { lock.withLock { _v = v } }
    var value: String? { lock.withLock { _v } }
}

private final class ScreenFrameBox: @unchecked Sendable {
    private let lock = NSLock()
    private var _counts: [UInt8: Int] = [:]
    private var _statuses: [ScreenStatus] = []
    func recordFrame(_ f: ReceivedVideoFrame) { lock.withLock { _counts[f.screenIndex, default: 0] += 1 } }
    func recordStatus(_ s: ScreenStatus) { lock.withLock { _statuses.append(s) } }
    var counts: [UInt8: Int] { lock.withLock { _counts } }
    var statuses: [ScreenStatus] { lock.withLock { _statuses } }
}
