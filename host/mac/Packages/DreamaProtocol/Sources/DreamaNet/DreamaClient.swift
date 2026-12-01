import DreamaProtocol
import Foundation
import Network

public enum DreamaClientError: Error, Equatable, LocalizedError {
    case invalidAddress
    case connectionFailed(String)
    case connectionClosed
    case timeout
    case notConnected
    case notPaired
    case busy
    /// The host's certificate differs from the one pinned at pairing ("主机身份变了").
    case hostIdentityChanged
    case bye(ByeReason, String)
    case pairingFailed(PairResultCode, retryAfterSec: UInt16)
    /// The host's reveal did not match its commitment: wrong PIN or a man in the middle.
    case pairingVerificationFailed
    case protocolViolation(String)
    case streamStopped(StopReason)

    public var errorDescription: String? { "\(self)" }
}

/// A completely received video frame.
public struct ReceivedVideoFrame: Sendable {
    public var screenIndex: UInt8
    public var frameId: UInt32
    public var captureTimeNs: UInt64
    public var frameFlags: UInt8
    public var hostDelayUs: UInt32
    public var data: Data
    /// Completion time converted to the host clock (nil before clock sync).
    public var receivedCompleteAtNs: UInt64?
    public var receivedCompleteAtLocalNs: UInt64
    public var fragmentCount: Int
    public var retransmittedFragments: Int

    public init(screenIndex: UInt8 = 0, frameId: UInt32, captureTimeNs: UInt64, frameFlags: UInt8, hostDelayUs: UInt32,
                data: Data, receivedCompleteAtNs: UInt64?, receivedCompleteAtLocalNs: UInt64,
                fragmentCount: Int, retransmittedFragments: Int) {
        self.screenIndex = screenIndex; self.frameId = frameId; self.captureTimeNs = captureTimeNs
        self.frameFlags = frameFlags; self.hostDelayUs = hostDelayUs; self.data = data
        self.receivedCompleteAtNs = receivedCompleteAtNs; self.receivedCompleteAtLocalNs = receivedCompleteAtLocalNs
        self.fragmentCount = fragmentCount; self.retransmittedFragments = retransmittedFragments
    }

    public var isKeyframe: Bool { frameFlags & FrameFlags.keyframe != 0 }
    public var hasDepth: Bool { frameFlags & FrameFlags.hasDepth != 0 }
    public var hasParameterSets: Bool { frameFlags & FrameFlags.parameterSets != 0 }
}

public struct ReceivedDepthFrame: Sendable {
    public var frameId: UInt32
    public var captureTimeNs: UInt64
    public var hostDelayUs: UInt32
    /// Spec depth data (20-byte header + pixels).
    public var payload: Data
    public var receivedCompleteAtNs: UInt64?
    public var fragmentCount: Int
    public var retransmittedFragments: Int
}

public struct ReceivedAudioPacket: Sendable {
    public var streamSeq: UInt32
    public var captureTimeNs: UInt64
    public var samples: UInt16
    public var data: Data
}

public enum DreamaClientEvent: Sendable {
    case video(ReceivedVideoFrame)
    case depth(ReceivedDepthFrame)
    case audio(ReceivedAudioPacket)
    case status(HostStatusSnapshot)
    /// Protocol v1.1: mid-session secondary screen availability change.
    case screenStatus(ScreenStatus)
    /// The host ended the stream (STOP_STREAM).
    case streamStopped(StopReason)
    /// No media datagram for 1 s (true) / media flowing again (false).
    case mediaStalled(Bool)
    case bye(Bye)
    case disconnected
}

public struct DreamaClientStats: Equatable, Sendable {
    public var datagramsReceived: UInt64 = 0
    public var authFailures: UInt64 = 0
    public var replays: UInt64 = 0
    public var foreignDatagrams: UInt64 = 0
    public var videoFragments: UInt64 = 0
    public var videoDuplicates: UInt64 = 0
    public var videoLostFragments: UInt64 = 0
    public var videoMalformed: UInt64 = 0
    public var videoFramesDelivered: UInt64 = 0
    public var videoFramesDeliveredPerScreen: [UInt8: UInt64] = [:]
    public var videoFramesAbandoned: UInt64 = 0
    public var videoFramesSkipped: UInt64 = 0
    public var retransmittedFragments: UInt64 = 0
    public var depthFramesDelivered: UInt64 = 0
    public var audioPackets: UInt64 = 0
    public var nackPacketsSent: UInt64 = 0
    public var keyframeRequestsSent: UInt64 = 0
    public var feedbackSent: UInt64 = 0
    public var udpPingsSent: UInt64 = 0
    public var clockRttNs: UInt64?
    public var clockOffsetNs: Int64?
    public var lastFeedback: FeedbackPacket?
}

/// Reference headset: control channel over TLS, pairing with fingerprint pinning, and the media
/// receiver following the spec's headset reference behaviour (NACK, abandonment, keyframe gating,
/// FEEDBACK, clock sync). Used by the tests and as executable documentation for the Android player.
///
/// Events are delivered both to `eventHandler` (called on the client's private serial queue) and to
/// `events` (an AsyncStream buffering the newest 4096 events).
public final class DreamaClient: @unchecked Sendable {
    public struct Configuration {
        public var deviceName: String
        public var clientCaps: UInt32
        public var stateDirectory: URL
        public var logger: DreamaLogger = NullLogger.shared
        public var clock: MonotonicClock = UptimeRawClock.shared
        public var random: RandomSource = SecureRandomSource.shared
        public var tuning = ReceiverTuning()
        /// Test hook: impairs datagrams the headset sends.
        public var uplinkConditioner: LinkConditioner?

        public init(deviceName: String, clientCaps: UInt32 = ClientCaps.hevc | ClientCaps.opus | ClientCaps.depthKind0 | ClientCaps.sendsInput,
                    stateDirectory: URL) {
            self.deviceName = deviceName; self.clientCaps = clientCaps; self.stateDirectory = stateDirectory
        }
    }

    public let configuration: Configuration
    public let identity: ClientIdentity
    public let trustStore: ClientTrustStore
    public let events: AsyncStream<DreamaClientEvent>
    /// Called on the client's private queue for each event.
    public var eventHandler: ((DreamaClientEvent) -> Void)? {
        get { onQueue { _eventHandler } }
        set { onQueue { _eventHandler = newValue } }
    }

    private let queue = DispatchQueue(label: "dreama.client", qos: .userInteractive)
    private let queueKey = DispatchSpecificKey<Bool>()

    /// Runs `body` on the private queue, inline when already on it (event handlers may call back in).
    private func onQueue<R>(_ body: () -> R) -> R {
        DispatchQueue.getSpecific(key: queueKey) == true ? body() : queue.sync(execute: body)
    }
    private let logger: DreamaLogger
    private let clock: MonotonicClock
    private let continuation: AsyncStream<DreamaClientEvent>.Continuation
    private var _eventHandler: ((DreamaClientEvent) -> Void)?

    // Control
    private var conn: ControlConnection?
    private var hostName = ""
    private var serverDER: Data?
    private var hostFingerprint = Data()
    private var helloAck: HelloAck?
    private var connectCont: CheckedContinuation<HelloAck, Error>?
    private var pairCont: CheckedContinuation<TrustedHost, Error>?
    private var startCont: CheckedContinuation<StreamStarted, Error>?
    private var pairing: ClientPairingSession?
    private var lastPairResult: PairResult?
    private var paired = false
    private var controlTimer: DispatchSourceTimer?
    private var pingId: UInt32 = 0
    private var pendingPings: [UInt32: UInt64] = [:]

    // Media
    private var media: MediaState?
    private var stats = DreamaClientStats()
    private var clockSync = ClockSync()

    /// Test hook: stop sending any datagram (simulates a dead uplink).
    var suppressUplink = false

    /// Test hook: sends a control message bypassing the client's own checks (e.g. START_STREAM unpaired).
    func sendRawControlForTesting(_ m: ControlMessage) {
        queue.async { [self] in conn?.send(m) }
    }

    private final class MediaState {
        let started: StreamStarted
        let cipher: MediaCipher
        let socket: UDPSocket
        let target: SocketAddress
        let tuning: ReceiverTuning
        var counter: UInt64 = 0
        var replay = ReplayWindow()
        var videos: [UInt8: VideoReceiver]
        let depth: DepthReceiver
        var gotMedia = false
        var lastHelloNs: UInt64 = 0
        var lastFeedbackNs: UInt64
        var lastMediaNs: UInt64
        var stalled = false
        var lastControlKeyframeNs: [UInt8: UInt64] = [:]
        var udpPingsSent = 0
        var lastUdpPingNs: UInt64 = 0
        var bytesSinceFeedback = 0
        /// (local arrival, one-way delay ns) for fragment 0 of video frames, last 2 s.
        var delaySamples: [(at: UInt64, delay: Int64)] = []
        var timer: DispatchSourceTimer?

        var primaryVideo: VideoReceiver { videos[0]! }

        init(started: StreamStarted, cipher: MediaCipher, socket: UDPSocket, target: SocketAddress, tuning: ReceiverTuning, now: UInt64) {
            self.started = started; self.cipher = cipher; self.socket = socket; self.target = target; self.tuning = tuning
            var v: [UInt8: VideoReceiver] = [0: VideoReceiver(screenIndex: 0, tuning: tuning)]
            for s in started.setup.extraScreens where s.created && s.screenIndex > 0 {
                v[s.screenIndex] = VideoReceiver(screenIndex: s.screenIndex, tuning: tuning)
            }
            videos = v
            depth = DepthReceiver(tuning: tuning)
            lastFeedbackNs = now
            lastMediaNs = now
        }

        func videoReceiver(for screenIndex: UInt8) -> VideoReceiver? {
            if let existing = videos[screenIndex] { return existing }
            let created = VideoReceiver(screenIndex: screenIndex, tuning: tuning)
            videos[screenIndex] = created
            return created
        }
    }

    public init(configuration: Configuration) throws {
        self.configuration = configuration
        logger = configuration.logger
        clock = configuration.clock
        identity = try ClientIdentity.loadOrCreate(stateDirectory: configuration.stateDirectory,
                                                   commonName: configuration.deviceName, logger: logger)
        trustStore = try ClientTrustStore(stateDirectory: configuration.stateDirectory)
        var c: AsyncStream<DreamaClientEvent>.Continuation!
        events = AsyncStream(bufferingPolicy: .bufferingNewest(4096)) { c = $0 }
        continuation = c
        queue.setSpecific(key: queueKey, value: true)
    }

    deinit {
        continuation.finish()
    }

    public var fingerprintHex: String { identity.tls.fingerprintHex }

    public func statistics() -> DreamaClientStats {
        onQueue {
            var s = stats
            if let m = media {
                var frags: UInt64 = 0, dups: UInt64 = 0, lost: UInt64 = 0, malformed: UInt64 = 0
                var deliv: UInt64 = 0, aband: UInt64 = 0, skipped: UInt64 = 0, kfReq: UInt64 = 0
                var perScreen: [UInt8: UInt64] = [:]
                for (idx, v) in m.videos {
                    let a = v.assembler
                    frags &+= a.uniqueReceived
                    dups &+= a.duplicates
                    lost &+= a.lostFragments
                    malformed &+= a.malformed
                    deliv &+= v.framesDelivered
                    aband &+= v.framesAbandoned
                    skipped &+= v.framesSkipped
                    kfReq &+= v.keyframeRequestsSent
                    perScreen[idx] = v.framesDelivered
                }
                s.videoFragments = frags
                s.videoDuplicates = dups
                s.videoLostFragments = lost
                s.videoMalformed = malformed
                s.videoFramesDelivered = deliv
                s.videoFramesDeliveredPerScreen = perScreen
                s.videoFramesAbandoned = aband
                s.videoFramesSkipped = skipped
                s.keyframeRequestsSent = kfReq
            }
            s.clockRttNs = clockSync.rttNs
            s.clockOffsetNs = clockSync.offsetNs
            return s
        }
    }

    public var isPaired: Bool { onQueue { paired } }
    public var currentHelloAck: HelloAck? { onQueue { helloAck } }

    private func emit(_ e: DreamaClientEvent) {
        _eventHandler?(e)
        continuation.yield(e)
    }

    // MARK: Connect

    /// Opens TLS to the host, sends HELLO and returns HELLO_ACK. Fails with `.hostIdentityChanged` when
    /// the host id is pinned to a different certificate.
    public func connect(host: String, port: UInt16) async throws -> HelloAck {
        guard let nwPort = NWEndpoint.Port(rawValue: port), port != 0 else { throw DreamaClientError.invalidAddress }
        return try await withCheckedThrowingContinuation { (cont: CheckedContinuation<HelloAck, Error>) in
            queue.async { [self] in
                guard conn == nil else { cont.resume(throwing: DreamaClientError.busy); return }
                hostName = host
                serverDER = nil
                let params = TLSSetup.clientParameters(identity: identity.tls, queue: queue) { [weak self] der in
                    // Accept any certificate here; pinning is checked against the host id after HELLO_ACK.
                    self?.serverDER = der
                    return true
                }
                let nw = NWConnection(host: NWEndpoint.Host(host), port: nwPort, using: params)
                let c = ControlConnection(connection: nw, queue: queue, id: 0)
                conn = c
                connectCont = cont
                c.onReady = { [weak self] in self?.controlReady() }
                c.onMessage = { [weak self] m in self?.handle(m) }
                c.onProtocolError = { [weak self] why in
                    guard let self else { return }
                    self.logger.log(.warning, "client", "protocol error: \(why)")
                    self.conn?.sendByeAndClose(.protocolError, "protocol error")
                    self.connectionEnded(DreamaClientError.protocolViolation(why))
                }
                c.onClosed = { [weak self, weak c] err in
                    // A previous connection finishing its BYE must not end a newer one.
                    guard let self, let c, self.conn === c else { return }
                    self.connectionEnded(err.map { DreamaClientError.connectionFailed("\($0)") } ?? DreamaClientError.connectionClosed)
                }
                c.start()
                queue.asyncAfter(deadline: .now() + 10) { [weak self, weak c] in
                    guard let self, let c, self.conn === c, self.connectCont != nil else { return }
                    c.close()
                    self.connectionEnded(DreamaClientError.timeout)
                }
            }
        }
    }

    private func controlReady() {
        guard let c = conn else { return }
        guard let der = serverDER ?? c.peerCertificateDER else {
            c.close()
            connectionEnded(DreamaClientError.connectionFailed("no server certificate"))
            return
        }
        hostFingerprint = TLSIdentity.fingerprint(ofDER: der)
        if let alpn = TLSSetup.negotiatedALPN(c.connection), alpn != DreamaConstants.alpn {
            logger.log(.warning, "client", "unexpected ALPN")
        }
        c.send(.hello(Hello(clientCaps: configuration.clientCaps, deviceName: configuration.deviceName)))
        let t = DispatchSource.makeTimerSource(queue: queue)
        t.schedule(deadline: .now() + 1, repeating: 1, leeway: .milliseconds(50))
        t.setEventHandler { [weak self] in self?.sendControlPing() }
        controlTimer = t
        t.resume()
    }

    private func sendControlPing() {
        guard let c = conn, !suppressUplink else { return }
        pingId &+= 1
        let t0 = clock.nowNs()
        pendingPings[pingId] = t0
        if pendingPings.count > 32, let oldest = pendingPings.keys.min() { pendingPings.removeValue(forKey: oldest) }
        c.send(.ping(PingMessage(id: pingId, t0: t0)))
    }

    /// Sends BYE(0) and closes everything.
    public func disconnect() {
        onQueue {
            guard let c = conn else { return }
            if media != nil { c.send(.stopStream(.normal)) }
            c.sendByeAndClose(.normal, "bye")
            connectionEnded(DreamaClientError.connectionClosed, emitDisconnected: false)
        }
    }

    private func connectionEnded(_ error: Error, emitDisconnected: Bool = true) {
        guard conn != nil else { return }
        conn = nil
        controlTimer?.cancel(); controlTimer = nil
        teardownMedia()
        pairing = nil
        helloAck = nil
        paired = false
        if let c = connectCont { connectCont = nil; c.resume(throwing: error) }
        if let c = pairCont { pairCont = nil; c.resume(throwing: error) }
        if let c = startCont { startCont = nil; c.resume(throwing: error) }
        if emitDisconnected { emit(.disconnected) }
    }

    // MARK: Control messages

    private func handle(_ m: ControlMessage) {
        switch m {
        case let .helloAck(ack):
            handleHelloAck(ack)
        case .pairReady, .pairCommitH, .pairRevealH, .pairResult:
            handlePairing(m)
        case let .streamStarted(s):
            handleStreamStarted(s)
        case let .stopStream(reason):
            teardownMedia()
            if let c = startCont { startCont = nil; c.resume(throwing: DreamaClientError.streamStopped(reason)) }
            else { emit(.streamStopped(reason)) }
        case let .status(s):
            emit(.status(s))
        case let .screenStatus(st):
            if st.state == .unavailable, st.screenIndex > 0 {
                media?.videos.removeValue(forKey: st.screenIndex)
            }
            emit(.screenStatus(st))
        case let .ping(p):
            let t1 = clock.nowNs()
            conn?.send(.pong(PongMessage(id: p.id, t0: p.t0, t1: t1, t2: clock.nowNs())))
        case let .pong(p):
            guard pendingPings.removeValue(forKey: p.id) == p.t0 else { return }
            _ = clockSync.add(t0: p.t0, t1: p.t1, t2: p.t2, t3: clock.nowNs())
        case let .bye(b):
            logger.log(.info, "client", "host said \(b.reason)")
            emit(.bye(b))
            conn?.close()
            connectionEnded(DreamaClientError.bye(b.reason, b.message))
        case .unknown:
            break
        default:
            // Headset → Mac message types arriving here are a protocol error.
            conn?.sendByeAndClose(.protocolError, "unexpected \(m.name)")
            connectionEnded(DreamaClientError.protocolViolation("unexpected \(m.name)"))
        }
    }

    private func handleHelloAck(_ ack: HelloAck) {
        guard helloAck == nil, let cont = connectCont else { return }
        connectCont = nil
        guard ack.magic == DreamaConstants.magic, ack.version == DreamaConstants.protocolVersion else {
            conn?.sendByeAndClose(.versionMismatch, "version")
            cont.resume(throwing: DreamaClientError.protocolViolation("bad HELLO_ACK"))
            connectionEnded(DreamaClientError.connectionClosed)
            return
        }
        if let pinned = trustStore.host(id: ack.hostId), pinned.fingerprintHex != Hex.encode(hostFingerprint) {
            logger.log(.warning, "client", "host identity changed for pinned host")
            conn?.sendByeAndClose(.normal, "host identity changed")
            cont.resume(throwing: DreamaClientError.hostIdentityChanged)
            connectionEnded(DreamaClientError.hostIdentityChanged)
            return
        }
        helloAck = ack
        paired = ack.paired
        cont.resume(returning: ack)
    }

    // MARK: Pairing

    /// Runs PIN pairing. `pinProvider` is asked for the 6 digits shown on the Mac (nil = cancel).
    /// On success the host is pinned in the client trust store.
    public func pair(pinProvider: @escaping @Sendable (PairReady) async -> String?) async throws -> TrustedHost {
        try await withCheckedThrowingContinuation { (cont: CheckedContinuation<TrustedHost, Error>) in
            queue.async { [self] in
                guard let c = conn, helloAck != nil else { cont.resume(throwing: DreamaClientError.notConnected); return }
                guard pairing == nil, pairCont == nil else { cont.resume(throwing: DreamaClientError.busy); return }
                let s = ClientPairingSession(fpC: identity.tls.fingerprint, fpH: hostFingerprint, random: configuration.random)
                pairing = s
                pairCont = cont
                pinProviderBox = pinProvider
                c.send(s.start(deviceName: configuration.deviceName))
            }
        }
    }

    private var pinProviderBox: (@Sendable (PairReady) async -> String?)?

    private func handlePairing(_ m: ControlMessage) {
        guard let s = pairing else {
            conn?.sendByeAndClose(.protocolError, "pairing message without pairing")
            connectionEnded(DreamaClientError.protocolViolation("unsolicited pairing message"))
            return
        }
        if case let .pairResult(r) = m { lastPairResult = r }
        apply(s.handle(m))
        if s.isAwaitingPin, let provider = pinProviderBox, let ready = s.ready {
            pinProviderBox = nil
            // Held strongly until the PIN comes back: an ObjectIdentifier of a session freed in the
            // meantime can match the next attempt's session at the same address.
            let session = s
            Task { [weak self] in
                let text = await provider(ready)
                self?.queue.async {
                    guard let self, let current = self.pairing, current === session else { return }
                    // An unparseable entry is treated like cancelling.
                    self.apply(current.providePin(text.flatMap { PairingPIN.parse($0) }))
                }
            }
        }
    }

    private func apply(_ step: PairingStep) {
        for m in step.send { conn?.send(m) }
        guard let outcome = step.outcome else { return }
        pairing = nil
        pinProviderBox = nil
        let cont = pairCont
        pairCont = nil
        switch outcome {
        case .success:
            paired = true
            let host = TrustedHost(hostId: helloAck?.hostId ?? "", name: helloAck?.hostName ?? "",
                                   fingerprintHex: Hex.encode(hostFingerprint), pairedAt: Date())
            do { try trustStore.add(host) } catch {
                logger.log(.error, "client", "cannot save trusted host: \(error.localizedDescription)")
            }
            logger.log(.info, "client", "paired with host fp=\(Fingerprint.short(hostFingerprint))")
            cont?.resume(returning: host)
        case let .failed(code):
            cont?.resume(throwing: DreamaClientError.pairingFailed(code, retryAfterSec: lastPairResult?.retryAfterSec ?? 0))
            if step.close { conn?.close(); connectionEnded(DreamaClientError.connectionClosed) }
        case .hostVerificationFailed:
            cont?.resume(throwing: DreamaClientError.pairingVerificationFailed)
            conn?.sendByeAndClose(.normal, "pairing failed")
            connectionEnded(DreamaClientError.connectionClosed)
        case let .protocolViolation(why):
            cont?.resume(throwing: DreamaClientError.protocolViolation(why))
            conn?.sendByeAndClose(.protocolError, "pairing protocol error")
            connectionEnded(DreamaClientError.connectionClosed)
        }
    }

    // MARK: Stream

    public func startStream(_ request: StartStreamRequest) async throws -> StreamStarted {
        try await withCheckedThrowingContinuation { (cont: CheckedContinuation<StreamStarted, Error>) in
            queue.async { [self] in
                guard let c = conn, helloAck != nil else { cont.resume(throwing: DreamaClientError.notConnected); return }
                guard paired else { cont.resume(throwing: DreamaClientError.notPaired); return }
                guard startCont == nil else { cont.resume(throwing: DreamaClientError.busy); return }
                teardownMedia()
                startCont = cont
                c.send(.startStream(request))
            }
        }
    }

    public func stopStream() {
        queue.async { [self] in
            guard media != nil else { return }
            conn?.send(.stopStream(.normal))
            teardownMedia()
        }
    }

    public func send(input: InputEvent) {
        queue.async { [self] in conn?.send(.input(input)) }
    }

    public func setStreamParams(_ p: StreamParams) {
        queue.async { [self] in conn?.send(.setStreamParams(p)) }
    }

    /// Sends REQUEST_KEYFRAME (screen 0) or REQUEST_KEYFRAME_SCREEN (screen > 0) on the control channel.
    public func requestKeyframe(screenIndex: UInt8 = 0) {
        queue.async { [self] in
            let last = media?.videos[screenIndex]?.lastDeliveredFrameId ?? 0
            let req = KeyframeRequest(lastGoodFrameId: last, requestId: 0, screenIndex: screenIndex)
            if screenIndex == 0 {
                conn?.send(.requestKeyframe(req))
            } else {
                conn?.send(.requestKeyframeScreen(req))
            }
        }
    }

    /// Reports a mid-session secondary screen status change to the Mac (e.g. decoder or surface failure).
    public func sendScreenStatus(_ status: ScreenStatus) {
        queue.async { [self] in
            if status.state == .unavailable, status.screenIndex > 0 {
                media?.videos.removeValue(forKey: status.screenIndex)
            }
            conn?.send(.screenStatus(status))
        }
    }

    /// Sends a v1.2 `SCREEN_ARRANGE` directional placement update to the Mac.
    public func sendScreenArrange(_ arrange: ScreenArrange) {
        queue.async { [self] in
            conn?.send(.screenArrange(arrange))
        }
    }

    private func handleStreamStarted(_ s: StreamStarted) {
        guard let cont = startCont else { return }
        startCont = nil
        do {
            guard let target = SocketAddress.resolve(host: hostName, port: s.udpPort) else { throw DreamaClientError.invalidAddress }
            let cipher = try MediaCipher(key: s.mediaKey, sessionId: s.sessionId)
            let sock = try UDPSocket(family: AF_INET6, port: 0, queue: queue)
            let m = MediaState(started: s, cipher: cipher, socket: sock, target: target, tuning: configuration.tuning, now: clock.nowNs())
            sock.onDatagram = { [weak self] d, _ in self?.receiveDatagram(d) }
            sock.start()
            media = m
            sendUdpHello(m)
            let t = DispatchSource.makeTimerSource(flags: .strict, queue: queue)
            t.schedule(deadline: .now() + .milliseconds(2), repeating: .milliseconds(2), leeway: .microseconds(500))
            t.setEventHandler { [weak self] in self?.mediaTick() }
            m.timer = t
            t.resume()
            cont.resume(returning: s)
        } catch {
            cont.resume(throwing: error)
            conn?.send(.stopStream(.normal))
        }
    }

    private func teardownMedia() {
        guard let m = media else { return }
        media = nil
        m.timer?.cancel()
        m.socket.close()
        stats.videoFragments = m.videos.values.reduce(0) { $0 &+ $1.assembler.uniqueReceived }
        stats.videoFramesDelivered = m.videos.values.reduce(0) { $0 &+ $1.framesDelivered }
        stats.videoFramesDeliveredPerScreen = m.videos.mapValues(\.framesDelivered)
    }

    // MARK: Media send

    private func sendMedia(_ m: MediaState, type: UInt8, payload: Data) {
        guard !suppressUplink else { return }
        m.counter &+= 1
        guard let d = try? m.cipher.seal(type: type, counter: m.counter, direction: DreamaConstants.directionClientToHost,
                                          plaintext: payload) else { return }
        if let c = configuration.uplinkConditioner {
            for x in c.process(d) { m.socket.send(x, to: m.target) }
        } else {
            m.socket.send(d, to: m.target)
        }
    }

    private func sendUdpHello(_ m: MediaState) {
        m.lastHelloNs = clock.nowNs()
        sendMedia(m, type: MediaType.udpHello, payload: UdpHello(sessionId: m.started.sessionId).encoded())
    }

    private func mediaTick() {
        guard let m = media else { return }
        let now = clock.nowNs()
        if let c = configuration.uplinkConditioner, !suppressUplink { for x in c.flush() { m.socket.send(x, to: m.target) } }
        if !m.gotMedia && now.since(m.lastHelloNs) >= 100_000_000 { sendUdpHello(m) }

        let rtt = clockSync.rttNs ?? 0
        for screenIdx in m.videos.keys.sorted() {
            guard let v = m.videos[screenIdx] else { continue }
            let vr = v.poll(nowNs: now, rttNs: rtt)
            for n in vr.nacks {
                if screenIdx == 0 {
                    sendMedia(m, type: MediaType.nack, payload: n.encoded())
                } else {
                    sendMedia(m, type: MediaType.nackScreen, payload: n.encodedWithScreen())
                }
                stats.nackPacketsSent &+= 1
            }
            if let k = vr.keyframeRequest {
                if screenIdx == 0 {
                    sendMedia(m, type: MediaType.keyframeRequest, payload: k.encoded())
                } else {
                    sendMedia(m, type: MediaType.keyframeRequestScreen, payload: k.encodedWithScreen())
                }
                // Fallback over TCP when the media path looks dead.
                let lastCtrl = m.lastControlKeyframeNs[screenIdx] ?? 0
                if now.since(m.lastMediaNs) >= 300_000_000, now.since(lastCtrl) >= 300_000_000 {
                    m.lastControlKeyframeNs[screenIdx] = now
                    if screenIdx == 0 {
                        conn?.send(.requestKeyframe(k))
                    } else {
                        conn?.send(.requestKeyframeScreen(k))
                    }
                }
            }
            deliver(vr.delivered, m)
        }
        for n in m.depth.poll(nowNs: now, rttNs: rtt) { sendMedia(m, type: MediaType.nack, payload: n.encoded()); stats.nackPacketsSent &+= 1 }

        if now.since(m.lastFeedbackNs) >= 100_000_000 { sendFeedback(m, now: now) }
        if m.gotMedia && now.since(m.lastUdpPingNs) >= ClockSync.pingInterval(afterPings: m.udpPingsSent) {
            m.lastUdpPingNs = now
            m.udpPingsSent += 1
            stats.udpPingsSent &+= 1
            pingId &+= 1
            pendingPings[pingId] = now
            if pendingPings.count > 32, let oldest = pendingPings.keys.min() { pendingPings.removeValue(forKey: oldest) }
            sendMedia(m, type: MediaType.udpPing, payload: PingMessage(id: pingId, t0: now).encoded())
        }
        let stalledNow = now.since(m.lastMediaNs) >= 1_000_000_000
        if stalledNow != m.stalled {
            m.stalled = stalledNow
            emit(.mediaStalled(stalledNow))
        }
    }

    private func sendFeedback(_ m: MediaState, now: UInt64) {
        let elapsed = max(1, now.since(m.lastFeedbackNs))
        m.lastFeedbackNs = now
        let kbps = UInt32(clamping: UInt64(m.bytesSinceFeedback) * 8_000_000 / elapsed)
        m.bytesSinceFeedback = 0
        m.delaySamples.removeAll { now.since($0.at) > 2_000_000_000 }
        var qd: Int32 = 0
        if clockSync.isSynced, let minDelay = m.delaySamples.map(\.delay).min() {
            let recent = m.delaySamples.filter { now.since($0.at) <= 100_000_000 }.map(\.delay)
            if !recent.isEmpty {
                let mean = recent.reduce(0, +) / Int64(recent.count)
                qd = Int32(clamping: max(0, mean - minDelay) / 1000)
            }
        }
        let primary = m.primaryVideo
        let totalReceived = m.videos.values.reduce(UInt64(0)) { $0 &+ $1.assembler.uniqueReceived }
        let totalLost = m.videos.values.reduce(UInt64(0)) { $0 &+ $1.assembler.lostFragments }
        let totalDropped = m.videos.values.reduce(UInt64(0)) { $0 &+ $1.framesDropped }
        let fb = FeedbackPacket(highestVideoSeq: primary.assembler.highestSequence,
                                videoReceived: UInt32(truncatingIfNeeded: totalReceived),
                                videoLost: UInt32(truncatingIfNeeded: totalLost),
                                lastDecodedFrameId: primary.lastDeliveredFrameId,
                                framesDropped: UInt32(truncatingIfNeeded: totalDropped),
                                queueDelayUs: qd, receiveKbps: kbps)
        stats.feedbackSent &+= 1
        stats.lastFeedback = fb
        sendMedia(m, type: MediaType.feedback, payload: fb.encoded())
    }

    // MARK: Media receive

    private func receiveDatagram(_ d: Data) {
        guard let m = media else { return }
        let now = clock.nowNs()
        stats.datagramsReceived &+= 1
        guard let h = MediaHeader.peek(d), h.sessionId == m.started.sessionId else { stats.foreignDatagrams &+= 1; return }
        guard m.replay.check(h.counter) else { stats.replays &+= 1; return }
        guard let (header, payload) = try? m.cipher.open(d, direction: DreamaConstants.directionHostToClient) else {
            stats.authFailures &+= 1
            return
        }
        guard m.replay.accept(header.counter) else { stats.replays &+= 1; return }
        m.gotMedia = true
        m.lastMediaNs = now
        m.bytesSinceFeedback += d.count

        switch header.type {
        case MediaType.video:
            guard let p = try? FragmentPacket.decode(payload) else { return }
            guard let receiver = m.videoReceiver(for: p.header.screenIndex) else { return }
            if p.header.screenIndex == 0, p.header.fragIndex == 0, !p.header.isRetransmit, let off = clockSync.offsetNs {
                // One-way delay: arrival (host clock) − first fragment send time (capture + hostDelay).
                let arrivalHost = Int64(bitPattern: now) &+ off
                let sent = Int64(bitPattern: p.header.captureTimeNs) &+ Int64(p.header.hostDelayUs) * 1000
                m.delaySamples.append((now, arrivalHost &- sent))
                if m.delaySamples.count > 4096 { m.delaySamples.removeFirst(m.delaySamples.count - 4096) }
            }
            deliver(receiver.ingest(p, nowNs: now), m)
        case MediaType.depth:
            guard let p = try? FragmentPacket.decode(payload), let f = m.depth.ingest(p, nowNs: now) else { return }
            stats.depthFramesDelivered &+= 1
            emit(.depth(ReceivedDepthFrame(frameId: f.frameId, captureTimeNs: f.captureTimeNs, hostDelayUs: f.hostDelayUs,
                                           payload: f.data, receivedCompleteAtNs: clockSync.toHost(localNs: f.completedAtNs),
                                           fragmentCount: f.fragmentCount, retransmittedFragments: f.retransmittedFragments)))
        case MediaType.audio:
            guard let a = try? AudioPayload.decode(payload) else { return }
            stats.audioPackets &+= 1
            emit(.audio(ReceivedAudioPacket(streamSeq: a.streamSeq, captureTimeNs: a.captureTimeNs, samples: a.samples, data: a.data)))
        case MediaType.udpPong:
            guard let p = try? PongMessage.decode(payload), pendingPings.removeValue(forKey: p.id) == p.t0 else { return }
            _ = clockSync.add(t0: p.t0, t1: p.t1, t2: p.t2, t3: now)
        default:
            break // FEC and unknown types are ignored
        }
    }

    private func deliver(_ frames: [AssembledFrame], _ m: MediaState) {
        for f in frames {
            stats.retransmittedFragments &+= UInt64(f.retransmittedFragments)
            emit(.video(ReceivedVideoFrame(screenIndex: f.screenIndex, frameId: f.frameId, captureTimeNs: f.captureTimeNs,
                                           frameFlags: f.frameFlags, hostDelayUs: f.hostDelayUs, data: f.data,
                                           receivedCompleteAtNs: clockSync.toHost(localNs: f.completedAtNs),
                                           receivedCompleteAtLocalNs: f.completedAtNs, fragmentCount: f.fragmentCount,
                                           retransmittedFragments: f.retransmittedFragments)))
        }
    }
}
