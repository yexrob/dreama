import CoreGraphics
import CoreVideo
@testable import DreamaHostCore
@testable import DreamaHostServer
import DreamaNet
import Foundation
import XCTest

/// Tracks whether an attached `CVPixelBuffer` was released by the pipeline (never pinned).
private final class BufferDeinitFlag: NSObject, @unchecked Sendable {
    private let onDeinit: () -> Void
    init(_ onDeinit: @escaping () -> Void) { self.onDeinit = onDeinit }
    deinit { onDeinit() }
}

/// Capture source that emits one real frame (with a deinit-tracked CVPixelBuffer that it immediately drops)
/// followed by `.idle` ticks to test secondary screen idle-frame suppression, 2 s keyframe heartbeat,
/// and non-pinning of capture pixel buffers.
private final class IdleAfterFirstFrameSource: CaptureSource, @unchecked Sendable {
    let label = "idle-test"
    private var timer: DispatchSourceTimer?
    private let queue = DispatchQueue(label: "test.idle.source")
    private let flagLock = NSLock()
    private var _firstBufferDeallocated = false
    var firstBufferDeallocated: Bool { flagLock.withLock { _firstBufferDeallocated } }
    private var sentFirst = false

    func start(_ request: CaptureRequest, video: @escaping (CaptureEvent) -> Void,
               audio: @escaping (CapturedAudio) -> Void) {
        _ = audio
        let width = request.width
        let height = request.height
        let t = DispatchSource.makeTimerSource(queue: queue)
        t.schedule(deadline: .now(), repeating: .milliseconds(25))
        t.setEventHandler { [weak self] in
            guard let self else { return }
            if !self.sentFirst {
                self.sentFirst = true
                autoreleasepool {
                    var pb: CVPixelBuffer?
                    CVPixelBufferCreate(kCFAllocatorDefault, width, height,
                                        kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, nil, &pb)
                    if let buffer = pb {
                        let tracker = BufferDeinitFlag { [weak self] in
                            self?.flagLock.withLock { self?._firstBufferDeallocated = true }
                        }
                        CVBufferSetAttachment(buffer, "dreama.test.tracker" as CFString, tracker, .shouldNotPropagate)
                        video(.frame(CapturedFrame(pixelBuffer: buffer, captureNs: HostClock.nowNs())))
                    }
                }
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

/// Capture source whose `stop()` takes `stopDelaySec` so tests can simulate slow SCK teardown (H1).
private final class SlowStopCaptureSource: CaptureSource, @unchecked Sendable {
    let label = "slow-stop-test"
    private let inner: SyntheticCaptureSource
    private let stopDelaySec: TimeInterval
    init(width: Int, height: Int, stopDelaySec: TimeInterval) {
        self.inner = SyntheticCaptureSource(displayWidth: width, displayHeight: height)
        self.stopDelaySec = stopDelaySec
    }
    func start(_ request: CaptureRequest, video: @escaping (CaptureEvent) -> Void,
               audio: @escaping (CapturedAudio) -> Void) {
        inner.start(request, video: video, audio: audio)
    }
    func setFrameRate(_ fps: Int) { inner.setFrameRate(fps) }
    func stop() {
        Thread.sleep(forTimeInterval: stopDelaySec)
        inner.stop()
    }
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
    var createCount: Int = 0
    var boundsByID: [CGDirectDisplayID: CGRect] = [:]
    var nextID: CGDirectDisplayID = 700
    var mainBounds = CGRect(x: 0, y: 0, width: 1512, height: 982)
    var terminationHandlers: [UInt8: @Sendable () -> Void] = [:]
    private var _configureOriginsCalls = 0
    private var _lastConfiguredOrigins: [(displayID: CGDirectDisplayID, origin: CGPoint)] = []
    var configureOriginsCalls: Int { lock.withLock { _configureOriginsCalls } }
    var lastConfiguredOrigins: [(displayID: CGDirectDisplayID, origin: CGPoint)] {
        lock.withLock { _lastConfiguredOrigins }
    }

    func createDisplay(config: VirtualDisplayConfig,
                       onTerminated: @escaping @Sendable () -> Void) -> VirtualDisplayHandle? {
        lock.withLock {
            guard isAvailable else { return nil }
            let id = nextID
            nextID += 1
            createCount += 1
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
            _configureOriginsCalls += 1
            _lastConfiguredOrigins = origins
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
        let idleSource = IdleAfterFirstFrameSource()
        let config = StreamConfiguration(
            screenIndex: 1, displayID: 700, width: 320, height: 180, fps: 30,
            videoCodecs: [.hevc, .h264], bitrateKbps: 2_000, requireHardwareEncoder: false,
            depth: nil, aligned: false, audioCodec: nil,
            idleKeyframeHeartbeatNs: 180_000_000 // 180 ms for fast unit test
        )
        let pipeline = try StreamPipeline(configuration: config, source: idleSource,
                                          model: nil, sink: sink)
        pipeline.start()
        Thread.sleep(forTimeInterval: 0.60)
        // Before stop(): the source's CVPixelBuffer must already have been released (not pinned for heartbeat!).
        XCTAssertTrue(idleSource.firstBufferDeallocated,
                      "StreamPipeline must NOT pin capture source CVPixelBuffers for idle heartbeat")
        pipeline.stop()

        let frames = sink.frames
        // Expect 1 initial frame + >= 2 keyframe heartbeats (including cached-IDR replay; far fewer than 18 frames @ 30fps)
        XCTAssertGreaterThanOrEqual(frames.count, 3, "should emit initial frame plus multiple idle keyframe heartbeats")
        XCTAssertLessThan(frames.count, 9, "idle screen must not keep sending 30 fps frames")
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

    func testSupersededStopNeverDestroysNewerStreamsVirtualDisplaysOrMarker() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("dreama-h1-\(UUID().uuidString.prefix(8))", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let suiteName = "dev.dreama.test.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        var options = HostService.Options()
        options.capture = .synthetic(width: 640, height: 360)
        options.model = .none
        options.requireHardwareEncoder = false
        options.stateDirectory = dir
        options.virtualDisplayGracePeriodSec = 0 // worst case: immediate destroy on stop

        let vdisp = ControlledVirtualDisplayBackend()
        let service = HostService(options: options, injector: NoopInputInjector(),
                                  virtualDisplayBackend: vdisp, defaults: defaults)
        service.primarySourceFactory = { SlowStopCaptureSource(width: 640, height: 360, stopDelaySec: 0.12) }
        service.secondarySourceFactory = { _ in SlowStopCaptureSource(width: 640, height: 360, stopDelaySec: 0.06) }
        defer { service.stopStream() }

        let sink = RecordingSink()
        // START A (gen 1, 2 HiDPI displays)
        let resA: Result<StreamSetupInfo, StreamStartFailure> = await withCheckedContinuation { cont in
            service.startStream(
                StreamStartRequest(maxWidth: 640, maxHeight: 360, fps: 30, extraScreens: 2, extraScreenFlags: 0),
                generation: 1, deviceName: "A", sink: sink
            ) { cont.resume(returning: $0) }
        }
        guard case .success = resA else { return XCTFail("start A failed") }
        let displaysA = vdisp.liveIDs
        XCTAssertEqual(displaysA.count, 2)

        // Quickly START B (gen 2, normal1080 -> forces fresh displayIDs) while concurrently firing A's late stop!
        let startBTask = Task { () -> Result<StreamSetupInfo, StreamStartFailure> in
            await withCheckedContinuation { cont in
                service.startStream(
                    StreamStartRequest(maxWidth: 640, maxHeight: 360, fps: 30, extraScreens: 2, extraScreenFlags: 1),
                    generation: 2, deviceName: "B", sink: sink
                ) { cont.resume(returning: $0) }
            }
        }
        // Fire A's superseded stop on a background thread racing with B's start
        let stopATask = Task.detached {
            try? await Task.sleep(nanoseconds: 20_000_000)
            service.stopStream(generation: 1)
        }
        let resB = await startBTask.value
        await stopATask.value
        // Also fire another late stop for generation 1 after B is already running
        service.stopStream(generation: 1)

        guard case .success(let setupB) = resB else { return XCTFail("start B failed") }
        XCTAssertEqual(setupB.extraScreens.filter(\.created).count, 2)
        XCTAssertTrue(service.isStreaming, "stream B must remain running after A's superseded stop")
        XCTAssertEqual(vdisp.liveIDs.count, 2, "stream B's virtual displays must survive A's late stop")
        XCTAssertTrue(vdisp.liveIDs.isDisjoint(with: displaysA), "stream B must hold its own fresh displays")
        let marker = dir.appendingPathComponent(VirtualDisplayManager.recoveryFileName)
        XCTAssertTrue(FileManager.default.fileExists(atPath: marker.path),
                      "stream B's recovery marker must survive A's late stop")
    }

    func testHostServiceClampsExtraScreensAndReusesDisplaysAcrossGracePeriod() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("dreama-m1m8-\(UUID().uuidString.prefix(8))", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let suiteName = "dev.dreama.test.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        var options = HostService.Options()
        options.capture = .synthetic(width: 640, height: 360)
        options.model = .none
        options.requireHardwareEncoder = false
        options.stateDirectory = dir
        options.maxExtraScreensLimit = 3
        options.virtualDisplayGracePeriodSec = 0.25

        let vdisp = ControlledVirtualDisplayBackend()
        let service = HostService(options: options, injector: NoopInputInjector(),
                                  virtualDisplayBackend: vdisp, defaults: defaults)
        service.secondarySourceFactory = { _ in SyntheticCaptureSource(displayWidth: 640, displayHeight: 360) }
        defer { service.stopStream() }

        let sink = RecordingSink()
        // Request 10 extra screens -> clamped to options.maxExtraScreensLimit (3)
        let res1: Result<StreamSetupInfo, StreamStartFailure> = await withCheckedContinuation { cont in
            service.startStream(
                StreamStartRequest(maxWidth: 640, maxHeight: 360, fps: 30, extraScreens: 10, extraScreenFlags: 1),
                generation: 1, deviceName: "PICO", sink: sink
            ) { cont.resume(returning: $0) }
        }
        guard case .success(let setup1) = res1 else { return XCTFail("start 1 failed") }
        XCTAssertEqual(setup1.extraScreens.count, 3, "HostService must clamp extraScreens to maxExtraScreensLimit")
        let initialIDs = vdisp.liveIDs
        XCTAssertEqual(initialIDs.count, 3)
        let createsAfterStart1 = vdisp.createCount

        // Disconnect (generation stop) -> virtual displays stay alive during grace period
        service.stopStream(generation: 1)
        XCTAssertFalse(service.isStreaming)
        XCTAssertEqual(vdisp.liveIDs, initialIDs, "displays must stay alive during disconnect grace period")

        // Reconnect within grace period with same count (3) & preset -> reuses exact same displayIDs (0 new creates)
        try await Task.sleep(nanoseconds: 50_000_000)
        let res2: Result<StreamSetupInfo, StreamStartFailure> = await withCheckedContinuation { cont in
            service.startStream(
                StreamStartRequest(maxWidth: 640, maxHeight: 360, fps: 30, extraScreens: 3, extraScreenFlags: 1),
                generation: 2, deviceName: "PICO", sink: sink
            ) { cont.resume(returning: $0) }
        }
        guard case .success = res2 else { return XCTFail("start 2 failed") }
        XCTAssertEqual(vdisp.liveIDs, initialIDs, "reconnect during grace period must reuse exact display IDs")
        XCTAssertEqual(vdisp.createCount, createsAfterStart1, "reusing displays must not recreate them")

        // Change count 3 -> 1 -> keeps screen 1 displayID, removes only screens 2 & 3
        let screen1ID = service.streamInfo?.extraScreens.first(where: { $0.screenIndex == 1 })?.displayID
        let res3: Result<StreamSetupInfo, StreamStartFailure> = await withCheckedContinuation { cont in
            service.startStream(
                StreamStartRequest(maxWidth: 640, maxHeight: 360, fps: 30, extraScreens: 1, extraScreenFlags: 1),
                generation: 3, deviceName: "PICO", sink: sink
            ) { cont.resume(returning: $0) }
        }
        guard case .success = res3 else { return XCTFail("start 3 failed") }
        XCTAssertEqual(vdisp.liveIDs.count, 1)
        XCTAssertEqual(service.streamInfo?.extraScreens.first?.displayID, screen1ID)

        // Disconnect and wait past grace period -> displays destroyed & recovery marker removed
        service.stopStream(generation: 3)
        let deadline = Date().addingTimeInterval(2.0)
        while Date() < deadline && !vdisp.liveIDs.isEmpty {
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        XCTAssertTrue(vdisp.liveIDs.isEmpty, "displays must be destroyed after grace period expires")
        let marker = dir.appendingPathComponent(VirtualDisplayManager.recoveryFileName)
        XCTAssertFalse(FileManager.default.fileExists(atPath: marker.path))
    }

    func testClientScreenDropAndMidSessionOptionDisable() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("dreama-h2low1-\(UUID().uuidString.prefix(8))", isDirectory: true)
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
        service.secondarySourceFactory = { _ in SyntheticCaptureSource(displayWidth: 640, displayHeight: 360) }

        let pinBox = PinBox()
        let bridge = try HostServerBridge.start(
            service: service, port: 0, stateDirectory: options.stateDirectory!,
            hostName: "Test Drop Mac", advertise: false,
            pairingObserver: { pinBox.set($0) }
        )
        defer { bridge.stop() }
        bridge.server.openPairing(durationSec: 30)

        let client = try DreamaClient(configuration: DreamaClient.Configuration(
            deviceName: "Test PICO",
            clientCaps: ClientCaps.hevc | ClientCaps.h264 | ClientCaps.sendsInput | ClientCaps.multiScreen,
            stateDirectory: dir.appendingPathComponent("client", isDirectory: true)
        ))
        defer { client.disconnect() }
        let received = ScreenFrameBox()
        client.eventHandler = { e in
            if case .screenStatus(let st) = e { received.recordStatus(st) }
        }

        _ = try await client.connect(host: "127.0.0.1", port: bridge.controlPort)
        _ = try await client.pair { _ in
            let deadline = Date().addingTimeInterval(3)
            while Date() < deadline {
                if let p = pinBox.value { return p }
                try? await Task.sleep(nanoseconds: 10_000_000)
            }
            return nil
        }

        _ = try await client.startStream(StartStreamRequest(
            videoCodecs: 0b11, audioCodecs: 0, flags: StartStreamRequest.Flag.input,
            maxWidth: 640, maxHeight: 360, fps: 30, maxBitrateKbps: 20_000,
            depthWidth: 0, depthHeight: 0, extraScreens: 2, extraScreenFps: 30, extraScreenFlags: 1
        ))
        XCTAssertEqual(vdisp.liveIDs.count, 2)
        service.setTargetBitrate(20_000)

        // H2: Headset reports screen 1 decoder failure -> Mac drops screen 1, re-splits bitrate 60/40, no echo
        client.sendScreenStatus(ScreenStatus(screenIndex: 1, state: .unavailable, reason: .decoderFailed))
        let dropDeadline = Date().addingTimeInterval(3)
        while Date() < dropDeadline
            && (service.secondaryPipelineSnapshot(screenIndex: 1) != nil
                || vdisp.liveIDs.count != 1
                || service.secondaryPipelineSnapshot(screenIndex: 2)?.bitrateKbps != 8_000) {
            try await Task.sleep(nanoseconds: 15_000_000)
        }
        XCTAssertNil(service.secondaryPipelineSnapshot(screenIndex: 1))
        XCTAssertNotNil(service.secondaryPipelineSnapshot(screenIndex: 2))
        XCTAssertEqual(vdisp.liveIDs.count, 1)
        XCTAssertEqual(service.pipelineSnapshot()?.bitrateKbps, 12_000)
        XCTAssertEqual(service.secondaryPipelineSnapshot(screenIndex: 2)?.bitrateKbps, 8_000)
        XCTAssertTrue(received.statuses.isEmpty, "host must not echo client-initiated SCREEN_STATUS back")

        // LOW 1: Turn off 「允许头显创建虚拟屏幕」 mid-session -> drops remaining screen 2 live with optionDisabled
        service.allowVirtualDisplays = false
        let disableDeadline = Date().addingTimeInterval(3)
        while Date() < disableDeadline && !received.statuses.contains(
            ScreenStatus(screenIndex: 2, state: .unavailable, reason: .optionDisabled)
        ) {
            try await Task.sleep(nanoseconds: 15_000_000)
        }
        XCTAssertTrue(received.statuses.contains(
            ScreenStatus(screenIndex: 2, state: .unavailable, reason: .optionDisabled)
        ))
        XCTAssertNil(service.secondaryPipelineSnapshot(screenIndex: 2))
        XCTAssertTrue(vdisp.liveIDs.isEmpty)
        XCTAssertEqual(service.pipelineSnapshot()?.bitrateKbps, 20_000)
        XCTAssertTrue(service.isStreaming, "primary stream must keep running when virtual displays are disabled")
    }

    func testScreenArrangeDebounceCoalescesRapidUpdatesAndCancelsOnStop() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("dreama-arrange-debounce-\(UUID().uuidString.prefix(8))", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let suiteName = "dev.dreama.test.arrange.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        var opts = HostService.Options()
        opts.capture = .synthetic(width: 640, height: 360)
        opts.model = .none
        opts.requireHardwareEncoder = false
        opts.stateDirectory = dir
        opts.virtualDisplayGracePeriodSec = 0
        // Verify default debounce is exactly 300 ms
        XCTAssertEqual(opts.screenArrangeDebounceNs, 300_000_000)

        let vdisp = ControlledVirtualDisplayBackend()
        let service = HostService(options: opts, injector: NoopInputInjector(),
                                  virtualDisplayBackend: vdisp, defaults: defaults)
        defer { service.stopStream() }

        // Host capability toggles screenArrange alongside multiScreen
        XCTAssertNotEqual(service.hostCaps & HostCapabilities.screenArrange, 0)
        service.allowVirtualDisplays = false
        XCTAssertEqual(service.hostCaps & HostCapabilities.screenArrange, 0)
        service.allowVirtualDisplays = true
        XCTAssertNotEqual(service.hostCaps & HostCapabilities.screenArrange, 0)

        let sink = RecordingSink()
        let startExp = expectation(description: "stream started")
        service.startStream(
            StreamStartRequest(videoCodecs: 0b11, audioCodecs: 0, flags: 0, maxWidth: 640, maxHeight: 360,
                               fps: 30, maxBitrateKbps: 20_000, depthWidth: 0, depthHeight: 0,
                               extraScreens: 2, extraScreenFps: 30, extraScreenFlags: 1),
            generation: 1, deviceName: "Test PICO", sink: sink
        ) { result in
            if case .failure(let err) = result { XCTFail("start failed: \(err)") }
            startExp.fulfill()
        }
        await fulfillment(of: [startExp], timeout: 5)
        let baselineCalls = vdisp.configureOriginsCalls

        // Fire 5 rapid updates within ~100 ms: MUST NOT invoke configureOrigins before 300 ms
        for step in 1...4 {
            service.updateScreenArrangement([
                ScreenDirection(screenIndex: 1, azCentiDeg: Int16(step * 500), elCentiDeg: 0),
                ScreenDirection(screenIndex: 2, azCentiDeg: -3500, elCentiDeg: 0),
            ], generation: 1)
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        // Final burst update puts screen 1 ABOVE primary and screen 2 RIGHT of primary
        service.updateScreenArrangement([
            ScreenDirection(screenIndex: 1, azCentiDeg: 0, elCentiDeg: 3200),
            ScreenDirection(screenIndex: 2, azCentiDeg: 3500, elCentiDeg: 0),
        ], generation: 1)
        // Still within 300 ms debounce window -> 0 new calls
        try await Task.sleep(nanoseconds: 120_000_000)
        XCTAssertEqual(vdisp.configureOriginsCalls, baselineCalls,
                       "debounce must hold CGConfigureDisplayOrigin for 300 ms")

        // After 300 ms elapses -> exactly ONE coalesced configureOrigins call with the FINAL layout
        let deadline = Date().addingTimeInterval(2)
        while Date() < deadline && vdisp.configureOriginsCalls == baselineCalls {
            try await Task.sleep(nanoseconds: 20_000_000)
        }
        XCTAssertEqual(vdisp.configureOriginsCalls, baselineCalls + 1,
                       "5 rapid updates must coalesce into exactly 1 CGConfigureDisplayOrigin call")
        let idsSorted = vdisp.activeDisplayIDs()
        XCTAssertEqual(idsSorted.count, 2)
        let b1 = vdisp.displayBounds(idsSorted[0])
        let b2 = vdisp.displayBounds(idsSorted[1])
        XCTAssertLessThan(b1.maxY, vdisp.mainBounds.minY + 1, "screen 1 should be above primary")
        XCTAssertEqual(b2.minX, vdisp.mainBounds.maxX, "screen 2 should be right of primary")

        // Schedule another update then immediately stopStream -> timer must be cancelled (0 calls after stop)
        let callsBeforeStop = vdisp.configureOriginsCalls
        service.updateScreenArrangement([
            ScreenDirection(screenIndex: 1, azCentiDeg: -3500, elCentiDeg: 0),
        ], generation: 1)
        service.stopStream()
        try await Task.sleep(nanoseconds: 400_000_000)
        XCTAssertEqual(vdisp.configureOriginsCalls, callsBeforeStop,
                       "pending arrange timer must cancel cleanly on stopStream")
    }

    func testScreenArrangeEndToEndCapabilityGatingOverHostServerBridge() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("dreama-arrange-bridge-\(UUID().uuidString.prefix(8))", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let suiteName = "dev.dreama.test.arrange.bridge.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        var opts = HostService.Options()
        opts.capture = .synthetic(width: 640, height: 360)
        opts.model = .none
        opts.requireHardwareEncoder = false
        opts.stateDirectory = dir.appendingPathComponent("state")
        opts.virtualDisplayGracePeriodSec = 0
        opts.screenArrangeDebounceNs = 60_000_000 // 60 ms for snappy E2E loopback test

        let vdisp = ControlledVirtualDisplayBackend()
        let service = HostService(options: opts, injector: NoopInputInjector(),
                                  virtualDisplayBackend: vdisp, defaults: defaults)
        let pinBox = PinBox()
        let bridge = try HostServerBridge.start(
            service: service, port: 0, stateDirectory: dir.appendingPathComponent("server"),
            hostName: "Arrange Mac", advertise: false,
            pairingObserver: { pinBox.set($0) }
        )
        defer { bridge.stop() }
        bridge.openPairing()

        // 1. v1.1 client (multiScreen ONLY, NO screenArrange bit): SCREEN_ARRANGE must be ignored
        do {
            let c11 = try DreamaClient(configuration: DreamaClient.Configuration(
                deviceName: "PICO v1.1",
                clientCaps: ClientCaps.hevc | ClientCaps.h264 | ClientCaps.sendsInput | ClientCaps.multiScreen,
                stateDirectory: dir.appendingPathComponent("c11")
            ))
            defer { c11.disconnect() }
            let ack = try await c11.connect(host: "127.0.0.1", port: bridge.controlPort)
            XCTAssertNotEqual(ack.hostCaps & HostCaps.screenArrange, 0)
            _ = try await c11.pair { _ in
                let d = Date().addingTimeInterval(3)
                while Date() < d {
                    if let p = pinBox.value { return p }
                    try? await Task.sleep(nanoseconds: 10_000_000)
                }
                return nil
            }
            _ = try await c11.startStream(StartStreamRequest(
                videoCodecs: 0b11, audioCodecs: 0, flags: 0, maxWidth: 640, maxHeight: 360,
                fps: 30, maxBitrateKbps: 20_000, depthWidth: 0, depthHeight: 0,
                extraScreens: 2, extraScreenFps: 30, extraScreenFlags: 1
            ))
            let beforeCalls = vdisp.configureOriginsCalls
            c11.sendScreenArrange(ScreenArrange(entries: [
                ScreenArrangeEntry(screenIndex: 1, azCentiDeg: -3500, elCentiDeg: 0),
                ScreenArrangeEntry(screenIndex: 2, azCentiDeg: 3500, elCentiDeg: 0),
            ]))
            try await Task.sleep(nanoseconds: 180_000_000)
            XCTAssertEqual(vdisp.configureOriginsCalls, beforeCalls,
                           "v1.1 client without screenArrange bit must not rearrange displays")
            c11.stopStream()
        }

        // 2. v1.2 client (multiScreen + screenArrange): swaps screen 1 left & screen 2 right, then empty reset
        do {
            bridge.openPairing()
            pinBox.set(nil)
            let c12 = try DreamaClient(configuration: DreamaClient.Configuration(
                deviceName: "PICO v1.2",
                clientCaps: ClientCaps.hevc | ClientCaps.h264 | ClientCaps.sendsInput | ClientCaps.multiScreen | ClientCaps.screenArrange,
                stateDirectory: dir.appendingPathComponent("c12")
            ))
            defer { c12.disconnect() }
            _ = try await c12.connect(host: "127.0.0.1", port: bridge.controlPort)
            _ = try await c12.pair { _ in
                let d = Date().addingTimeInterval(3)
                while Date() < d {
                    if let p = pinBox.value { return p }
                    try? await Task.sleep(nanoseconds: 10_000_000)
                }
                return nil
            }
            _ = try await c12.startStream(StartStreamRequest(
                videoCodecs: 0b11, audioCodecs: 0, flags: 0, maxWidth: 640, maxHeight: 360,
                fps: 30, maxBitrateKbps: 20_000, depthWidth: 0, depthHeight: 0,
                extraScreens: 2, extraScreenFps: 30, extraScreenFlags: 1
            ))
            let beforeCalls = vdisp.configureOriginsCalls
            c12.sendScreenArrange(ScreenArrange(entries: [
                ScreenArrangeEntry(screenIndex: 1, azCentiDeg: -3500, elCentiDeg: 0),
                ScreenArrangeEntry(screenIndex: 2, azCentiDeg: 3500, elCentiDeg: 0),
            ]))
            let d1 = Date().addingTimeInterval(2)
            while Date() < d1 && vdisp.configureOriginsCalls == beforeCalls {
                try await Task.sleep(nanoseconds: 20_000_000)
            }
            XCTAssertEqual(vdisp.configureOriginsCalls, beforeCalls + 1)
            let ids12 = vdisp.activeDisplayIDs()
            XCTAssertEqual(ids12.count, 2)
            XCTAssertEqual(vdisp.displayBounds(ids12[0]).maxX, vdisp.mainBounds.minX, "screen 1 moved left of primary")
            XCTAssertEqual(vdisp.displayBounds(ids12[1]).minX, vdisp.mainBounds.maxX, "screen 2 moved right of primary")

            // Empty reset restores screen 1 right & screen 2 left
            let beforeReset = vdisp.configureOriginsCalls
            c12.sendScreenArrange(ScreenArrange(entries: []))
            let d2 = Date().addingTimeInterval(2)
            while Date() < d2 && vdisp.configureOriginsCalls == beforeReset {
                try await Task.sleep(nanoseconds: 20_000_000)
            }
            XCTAssertEqual(vdisp.configureOriginsCalls, beforeReset + 1)
            XCTAssertEqual(vdisp.displayBounds(ids12[0]).minX, vdisp.mainBounds.maxX, "reset puts screen 1 back right")
            XCTAssertEqual(vdisp.displayBounds(ids12[1]).maxX, vdisp.mainBounds.minX, "reset puts screen 2 back left")
            c12.stopStream()
        }
    }

    func testTopologyChangeReappliesClientArrangementAndIsolatesDifferentClient() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("dreama-topo-reapply-\(UUID().uuidString.prefix(8))", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let suiteName = "dev.dreama.test.topo.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        var options = HostService.Options()
        options.capture = .synthetic(width: 640, height: 360)
        options.model = .none
        options.requireHardwareEncoder = false
        options.stateDirectory = dir
        options.virtualDisplayGracePeriodSec = 0
        options.screenArrangeDebounceNs = 0

        let vdisp = ControlledVirtualDisplayBackend()
        let service = HostService(options: options, injector: NoopInputInjector(),
                                  virtualDisplayBackend: vdisp, defaults: defaults)
        service.secondarySourceFactory = { _ in SyntheticCaptureSource(displayWidth: 640, displayHeight: 360) }
        defer { service.stopStream() }

        let sink = RecordingSink()
        // 1. Client A starts gen 1 with 2 HiDPI screens and places screen 1 left, screen 2 above primary.
        let r1 = service.startStreamNow(
            StreamStartRequest(maxWidth: 640, maxHeight: 360, fps: 30, extraScreens: 2, extraScreenFlags: 0),
            generation: 1, deviceName: "PICO A", sink: sink
        )
        guard case .success = r1 else { return XCTFail("start gen 1 failed") }
        let baselineCalls = vdisp.configureOriginsCalls
        service.updateScreenArrangement([
            ScreenDirection(screenIndex: 1, azCentiDeg: -3500, elCentiDeg: 0),
            ScreenDirection(screenIndex: 2, azCentiDeg: 0, elCentiDeg: 3200),
        ], generation: 1)
        let d1 = Date().addingTimeInterval(2)
        while Date() < d1 && vdisp.configureOriginsCalls == baselineCalls {
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        let ids1 = vdisp.activeDisplayIDs()
        XCTAssertEqual(ids1.count, 2)
        XCTAssertEqual(vdisp.displayBounds(ids1[0]).maxX, vdisp.mainBounds.minX)
        XCTAssertEqual(vdisp.displayBounds(ids1[1]).maxY, vdisp.mainBounds.minY)

        // 2. Same client A restarts gen 2 with normal1080 preset -> displays recreated, topology changed,
        //    last arrangement MUST be re-applied automatically!
        let r2 = service.startStreamNow(
            StreamStartRequest(maxWidth: 640, maxHeight: 360, fps: 30, extraScreens: 2, extraScreenFlags: 1),
            generation: 2, deviceName: "PICO A", sink: sink
        )
        guard case .success = r2 else { return XCTFail("start gen 2 failed") }
        let ids2 = vdisp.activeDisplayIDs()
        XCTAssertEqual(ids2.count, 2)
        XCTAssertTrue(Set(ids2).isDisjoint(with: Set(ids1)), "preset switch must recreate displays")
        XCTAssertEqual(vdisp.displayBounds(ids2[0]).maxX, vdisp.mainBounds.minX,
                       "recreated screen 1 must keep client A's left placement")
        XCTAssertLessThanOrEqual(vdisp.displayBounds(ids2[1]).maxY, vdisp.mainBounds.minY,
                                 "recreated screen 2 must keep client A's above placement")
        XCTAssertFalse(vdisp.displayBounds(ids2[0]).intersects(vdisp.displayBounds(ids2[1])))

        // 3. Disconnect gen 2 (displays destroyed with 0 grace) then same client A reconnects gen 3 -> re-applied!
        service.stopStream(generation: 2)
        XCTAssertTrue(vdisp.activeDisplayIDs().isEmpty)
        let r3 = service.startStreamNow(
            StreamStartRequest(maxWidth: 640, maxHeight: 360, fps: 30, extraScreens: 2, extraScreenFlags: 1),
            generation: 3, deviceName: "PICO A", sink: sink
        )
        guard case .success = r3 else { return XCTFail("start gen 3 failed") }
        let ids3 = vdisp.activeDisplayIDs()
        XCTAssertEqual(ids3.count, 2)
        XCTAssertEqual(vdisp.displayBounds(ids3[0]).maxX, vdisp.mainBounds.minX)
        XCTAssertLessThanOrEqual(vdisp.displayBounds(ids3[1]).maxY, vdisp.mainBounds.minY)
        XCTAssertFalse(vdisp.displayBounds(ids3[0]).intersects(vdisp.displayBounds(ids3[1])))

        // 4. Different client B connects gen 4 -> must NOT inherit client A's arrangement (uses default).
        service.stopStream(generation: 3)
        let r4 = service.startStreamNow(
            StreamStartRequest(maxWidth: 640, maxHeight: 360, fps: 30, extraScreens: 2, extraScreenFlags: 1),
            generation: 4, deviceName: "PICO B", sink: sink
        )
        guard case .success = r4 else { return XCTFail("start gen 4 failed") }
        let ids4 = vdisp.activeDisplayIDs()
        XCTAssertEqual(ids4.count, 2)
        XCTAssertEqual(vdisp.displayBounds(ids4[0]).minX, vdisp.mainBounds.maxX,
                       "client B must start on default right/left arrangement")
        XCTAssertEqual(vdisp.displayBounds(ids4[1]).maxX, vdisp.mainBounds.minX)
    }

    func testScreenArrangeGenerationMismatchKeptPendingAndAppliedOnceReady() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("dreama-gen-pending-\(UUID().uuidString.prefix(8))", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let suiteName = "dev.dreama.test.genpending.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        var options = HostService.Options()
        options.capture = .synthetic(width: 640, height: 360)
        options.model = .none
        options.requireHardwareEncoder = false
        options.stateDirectory = dir
        options.virtualDisplayGracePeriodSec = 5.0
        options.screenArrangeDebounceNs = 0

        let vdisp = ControlledVirtualDisplayBackend()
        let service = HostService(options: options, injector: NoopInputInjector(),
                                  virtualDisplayBackend: vdisp, defaults: defaults)
        service.secondarySourceFactory = { _ in SyntheticCaptureSource(displayWidth: 640, displayHeight: 360) }
        defer { service.stopStream() }

        let sink = RecordingSink()
        // Case A: SCREEN_ARRANGE for gen 1 arrives BEFORE gen 1's pipelines are ready (no stream running yet).
        service.updateScreenArrangement([
            ScreenDirection(screenIndex: 1, azCentiDeg: 0, elCentiDeg: 3200),   // above primary
            ScreenDirection(screenIndex: 2, azCentiDeg: 3500, elCentiDeg: 0),   // right of primary
        ], generation: 1)
        let r1 = service.startStreamNow(
            StreamStartRequest(maxWidth: 640, maxHeight: 360, fps: 30, extraScreens: 2, extraScreenFlags: 1),
            generation: 1, deviceName: "PICO 4", sink: sink
        )
        guard case .success = r1 else { return XCTFail("start gen 1 failed") }
        let ids1 = vdisp.activeDisplayIDs()
        XCTAssertEqual(ids1.count, 2)
        XCTAssertLessThanOrEqual(vdisp.displayBounds(ids1[0]).maxY, vdisp.mainBounds.minY,
                                 "pending gen 1 arrangement must apply immediately once gen 1 pipelines are ready")
        XCTAssertEqual(vdisp.displayBounds(ids1[1]).minX, vdisp.mainBounds.maxX)
        XCTAssertFalse(vdisp.displayBounds(ids1[0]).intersects(vdisp.displayBounds(ids1[1])))

        // Case B: While gen 1 is still active, SCREEN_ARRANGE for gen 2 arrives (generation mismatch!).
        // It must NOT alter gen 1 yet, and MUST survive stopStream(generation: 1) and apply once gen 2 starts.
        let callsBeforeMismatch = vdisp.configureOriginsCalls
        service.updateScreenArrangement([
            ScreenDirection(screenIndex: 1, azCentiDeg: -3500, elCentiDeg: 0),  // left of primary
            ScreenDirection(screenIndex: 2, azCentiDeg: 0, elCentiDeg: -3200),  // below primary
        ], generation: 2)
        // Drain startQueue via stopStream(generation: 1): gen 2 message must not have fired during gen 1.
        service.stopStream(generation: 1)
        XCTAssertEqual(vdisp.configureOriginsCalls, callsBeforeMismatch,
                       "mismatched gen 2 message must not apply while gen 1 is active")

        let r2 = service.startStreamNow(
            StreamStartRequest(maxWidth: 640, maxHeight: 360, fps: 30, extraScreens: 2, extraScreenFlags: 1),
            generation: 2, deviceName: "PICO 4", sink: sink
        )
        guard case .success = r2 else { return XCTFail("start gen 2 failed") }
        let ids2 = vdisp.activeDisplayIDs()
        XCTAssertEqual(ids2.count, 2)
        XCTAssertEqual(vdisp.displayBounds(ids2[0]).maxX, vdisp.mainBounds.minX,
                       "pending gen 2 arrangement must apply once gen 2 pipelines are ready")
        XCTAssertGreaterThanOrEqual(vdisp.displayBounds(ids2[1]).minY, vdisp.mainBounds.maxY)
        XCTAssertFalse(vdisp.displayBounds(ids2[0]).intersects(vdisp.displayBounds(ids2[1])))

        // Case C: Stale gen 1 message arriving after gen 2 is running must be ignored.
        let callsOnGen2 = vdisp.configureOriginsCalls
        service.updateScreenArrangement([
            ScreenDirection(screenIndex: 1, azCentiDeg: 3500, elCentiDeg: 0),
        ], generation: 1)
        try await Task.sleep(nanoseconds: 50_000_000)
        XCTAssertEqual(vdisp.configureOriginsCalls, callsOnGen2,
                       "stale generation < active generation must be ignored")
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
