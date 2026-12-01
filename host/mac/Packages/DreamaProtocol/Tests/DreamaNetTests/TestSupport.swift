@testable import DreamaNet
import Foundation
import XCTest

/// Thread-safe recorder for everything the server tells its delegate.
final class RecordingDelegate: DreamaServerDelegate, @unchecked Sendable {
    private let lock = NSLock()
    private var _pins: [PairingRequest] = []
    private var _pairingEnded: [(PairingOutcome, PairedDevice?)] = []
    private var _startRequests: [StartStreamRequest] = []
    private var _startGenerations: [UInt64] = []
    private var _heldStarts: [(UInt64, (Result<StreamSetup, StreamStartError>) -> Void)] = []
    private var _stopped: [StopReason] = []
    private var _stoppedGenerations: [UInt64] = []
    private var _paused: [Bool] = []
    private var _params: [StreamParams] = []
    private var _keyframeRequests = 0
    private var _keyframeRequestsByScreen: [UInt8: Int] = [:]
    private var _pendingKeyframe = false
    private var _pendingKeyframeByScreen: [UInt8: Bool] = [:]
    private var _bitrates: [UInt32] = []
    private var _inputs: [InputEvent] = []
    private var _windows: [PairingWindowState] = []
    private var _screenStatuses: [(ScreenStatus, UInt64)] = []
    private var _screenArranges: [(ScreenArrange, UInt64)] = []
    var startResult: Result<StreamSetup, StreamStartError> = .success(StreamSetup(
        width: 1920, height: 1080, fps: 60, initialBitrateKbps: 40_000, displayWidth: 3840, displayHeight: 2160,
        depthWidth: 512, depthHeight: 288, depthFps: 30, depthKind: 0, depthCodec: 1, audioConfig: Data([0x4f, 0x70])))

    /// When set, START_STREAM requests wait until `releaseStart(generation:)`.
    var holdStarts = false

    private func locked<T>(_ f: () -> T) -> T { lock.lock(); defer { lock.unlock() }; return f() }

    var pins: [PairingRequest] { locked { _pins } }
    var pairingEnded: [(PairingOutcome, PairedDevice?)] { locked { _pairingEnded } }
    var startRequests: [StartStreamRequest] { locked { _startRequests } }
    var startGenerations: [UInt64] { locked { _startGenerations } }
    var stopped: [StopReason] { locked { _stopped } }
    var stoppedGenerations: [UInt64] { locked { _stoppedGenerations } }
    var paused: [Bool] { locked { _paused } }
    var params: [StreamParams] { locked { _params } }
    var keyframeRequests: Int { locked { _keyframeRequests } }
    var keyframeRequestsByScreen: [UInt8: Int] { locked { _keyframeRequestsByScreen } }
    var bitrates: [UInt32] { locked { _bitrates } }
    var inputs: [InputEvent] { locked { _inputs } }
    var windows: [PairingWindowState] { locked { _windows } }
    var screenStatuses: [(ScreenStatus, UInt64)] { locked { _screenStatuses } }
    var screenArranges: [(ScreenArrange, UInt64)] { locked { _screenArranges } }
    /// Returns true once per keyframe request (the producer encodes the next frame as IDR).
    func takeKeyframeRequest() -> Bool { locked { defer { _pendingKeyframe = false }; return _pendingKeyframe } }
    func takeKeyframeRequest(screen: UInt8) -> Bool {
        locked { defer { _pendingKeyframeByScreen[screen] = false }; return _pendingKeyframeByScreen[screen] ?? false }
    }

    func server(_ s: DreamaServer, pairingRequested r: PairingRequest) {
        dispatchPrecondition(condition: .onQueue(s.delegateQueue))
        locked { _pins.append(r) }
    }
    func server(_ s: DreamaServer, pairingEnded outcome: PairingOutcome, device: PairedDevice?) {
        locked { _pairingEnded.append((outcome, device)) }
    }
    func server(_ s: DreamaServer, startStream req: StartStreamRequest, generation: UInt64,
                respond: @escaping (Result<StreamSetup, StreamStartError>) -> Void) {
        let (r, hold) = locked { () -> (Result<StreamSetup, StreamStartError>, Bool) in
            _startRequests.append(req)
            _startGenerations.append(generation)
            if holdStarts { _heldStarts.append((generation, respond)) }
            return (startResult, holdStarts)
        }
        guard !hold else { return }
        // Respond from another thread, as a real capture pipeline would.
        DispatchQueue.global().asyncAfter(deadline: .now() + 0.01) { respond(r) }
    }
    /// Answers a held START_STREAM with `startResult`.
    func releaseStart(generation: UInt64) {
        let (respond, r) = locked { () -> (((Result<StreamSetup, StreamStartError>) -> Void)?, Result<StreamSetup, StreamStartError>) in
            guard let i = _heldStarts.firstIndex(where: { $0.0 == generation }) else { return (nil, startResult) }
            return (_heldStarts.remove(at: i).1, startResult)
        }
        respond?(r)
    }
    func server(_ s: DreamaServer, streamStopped reason: StopReason, generation: UInt64) {
        locked { _stopped.append(reason); _stoppedGenerations.append(generation) }
    }
    func server(_ s: DreamaServer, streamPaused paused: Bool) { locked { _paused.append(paused) } }
    func server(_ s: DreamaServer, paramsChanged p: StreamParams) { locked { _params.append(p) } }
    func serverKeyframeRequested(_ s: DreamaServer) {
        locked { _keyframeRequests += 1; _pendingKeyframe = true; _keyframeRequestsByScreen[0, default: 0] += 1; _pendingKeyframeByScreen[0] = true }
    }
    func server(_ s: DreamaServer, keyframeRequestedForScreen screenIndex: UInt8) {
        locked {
            if screenIndex == 0 { _keyframeRequests += 1; _pendingKeyframe = true }
            _keyframeRequestsByScreen[screenIndex, default: 0] += 1
            _pendingKeyframeByScreen[screenIndex] = true
        }
    }
    func server(_ s: DreamaServer, targetBitrateKbps kbps: UInt32) { locked { _bitrates.append(kbps) } }
    func server(_ s: DreamaServer, input e: InputEvent) { locked { _inputs.append(e) } }
    func server(_ s: DreamaServer, pairingWindowChanged state: PairingWindowState) { locked { _windows.append(state) } }
    func server(_ s: DreamaServer, screenStatusChanged status: ScreenStatus, generation: UInt64) {
        locked { _screenStatuses.append((status, generation)) }
    }
    func server(_ s: DreamaServer, screenArrangeChanged arrange: ScreenArrange, generation: UInt64) {
        locked { _screenArranges.append((arrange, generation)) }
    }
}

/// Thread-safe recorder of client events.
final class EventLog: @unchecked Sendable {
    private let lock = NSLock()
    private var _events: [DreamaClientEvent] = []
    func append(_ e: DreamaClientEvent) { lock.lock(); _events.append(e); lock.unlock() }
    var events: [DreamaClientEvent] { lock.lock(); defer { lock.unlock() }; return _events }
    var video: [ReceivedVideoFrame] { events.compactMap { if case let .video(v) = $0 { return v }; return nil } }
    var depth: [ReceivedDepthFrame] { events.compactMap { if case let .depth(v) = $0 { return v }; return nil } }
    var audio: [ReceivedAudioPacket] { events.compactMap { if case let .audio(v) = $0 { return v }; return nil } }
    var statuses: [HostStatusSnapshot] { events.compactMap { if case let .status(v) = $0 { return v }; return nil } }
    var screenStatuses: [ScreenStatus] { events.compactMap { if case let .screenStatus(v) = $0 { return v }; return nil } }
    var byes: [Bye] { events.compactMap { if case let .bye(v) = $0 { return v }; return nil } }
    var disconnected: Bool { events.contains { if case .disconnected = $0 { return true }; return false } }
    var stalls: [Bool] { events.compactMap { if case let .mediaStalled(v) = $0 { return v }; return nil } }
}

func makeTempDirectory(_ name: String) throws -> URL {
    let url = FileManager.default.temporaryDirectory
        .appendingPathComponent("dreama-tests-\(name)-\(UUID().uuidString.prefix(8))", isDirectory: true)
    try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
    return url
}

func makeServer(_ dir: URL, delegate: RecordingDelegate, conditioner: LinkConditioner? = nil,
                limits: ServerLimits? = nil) throws -> DreamaServer {
    var cfg = ServerConfiguration(hostName: "Test Mac", hostVersion: "0.1.0-test", hostCaps: 0,
                                  stateDirectory: dir, controlPort: 0, advertise: false)
    cfg.linkConditioner = conditioner
    if let limits { cfg.limits = limits }
    let s = try DreamaServer(configuration: cfg)
    s.delegate = delegate
    return s
}

func makeClient(_ dir: URL, log: EventLog) throws -> DreamaClient {
    let c = try DreamaClient(configuration: .init(deviceName: "Test PICO", stateDirectory: dir))
    c.eventHandler = { log.append($0) }
    return c
}

/// Polls `condition` until it holds or `timeout` passes.
func eventually(_ timeout: TimeInterval = 5, _ condition: @escaping () -> Bool) async -> Bool {
    let deadline = Date().addingTimeInterval(timeout)
    while Date() < deadline {
        if condition() { return true }
        try? await Task.sleep(nanoseconds: 5_000_000)
    }
    return condition()
}

/// PIN provider that waits for the server's delegate to show the PIN, optionally altering it.
func pinFrom(_ delegate: RecordingDelegate, index: Int = 0, transform: @escaping @Sendable (String) -> String? = { $0 })
    -> @Sendable (PairReady) async -> String? {
    { _ in
        guard await eventually(5, { delegate.pins.count > index }) else { return nil }
        return transform(delegate.pins[index].pin)
    }
}

func filePermissions(_ url: URL) -> Int? {
    (try? FileManager.default.attributesOfItem(atPath: url.path)[.posixPermissions] as? NSNumber)?.intValue
}

/// Deterministic frame content.
func frameBytes(frameId: UInt32, size: Int, salt: UInt32 = 0) -> Data {
    var d = [UInt8](repeating: 0, count: size)
    var x = ((frameId &+ salt) &* 2_654_435_761) | 1
    for i in 0..<size {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5
        d[i] = UInt8(truncatingIfNeeded: x)
    }
    return Data(d)
}

/// `XCTAssertTrue` whose condition is evaluated before the call (so it may contain `await`).
func assertTrue(_ value: Bool, _ message: @autoclosure () -> String = "", file: StaticString = #filePath, line: UInt = #line) {
    XCTAssertTrue(value, message(), file: file, line: line)
}
