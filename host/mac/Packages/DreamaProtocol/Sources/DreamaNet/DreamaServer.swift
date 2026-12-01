import DreamaProtocol
import Foundation
import Network

public enum DreamaServerError: Error, LocalizedError {
    case listenerFailed(String)
    case alreadyStarted

    public var errorDescription: String? {
        switch self {
        case let .listenerFailed(m): return "control listener failed: \(m)"
        case .alreadyStarted: return "server already started"
        }
    }
}

/// Dreama Host server: TLS control channel, pairing, one stream at a time, UDP media.
///
/// Threading: all state lives on a private serial queue (`dreama.server`); the media plane of the
/// active stream on its own serial queue (`dreama.server.media`); delegate callbacks on
/// `delegateQueue` (`dreama.server.delegate`). Public methods are thread-safe. `start()` blocks until
/// the listener is bound (≤ 5 s) and must not be called from a delegate callback.
public final class DreamaServer: @unchecked Sendable {
    public weak var delegate: DreamaServerDelegate?
    public let delegateQueue = DispatchQueue(label: "dreama.server.delegate")

    public let configuration: ServerConfiguration
    public let identity: HostIdentity
    public let trustStore: TrustStore

    private let queue = DispatchQueue(label: "dreama.server")
    private let logger: DreamaLogger
    private let clock: MonotonicClock

    private var listener: NWListener?
    private var boundPort: UInt16 = 0
    private var tickTimer: DispatchSourceTimer?
    private var running = false

    private var peers: [Int: Peer] = [:]
    private var nextPeerId = 1
    private let limits: ServerLimits
    private var rateLimiter = PairingRateLimiter()
    private var backoff: PairingBackoff
    /// PIN of the last attempt, so the next one is always different (memory only, never logged).
    private var lastPin: UInt32?
    /// The pairing window the user opened on the Mac (nil = closed): PAIR_START is accepted only
    /// while it is open. `closesAtNs` nil = no deadline.
    private var pairingWindow: (closesAtNs: UInt64?, closeAfterPairing: Bool)?
    private var stream: ActiveStream?
    private var pendingStart: (peerId: Int, generation: UInt64)?
    private var nextGeneration: UInt64 = 1
    private var status = HostStatusSnapshot()
    private var lastStatusSentNs: UInt64 = 0

    // The media session reference is read from any thread by submit*/sendBacklogNs.
    private let mediaLock = NSLock()
    private var media: HostMediaSession?

    private final class Peer {
        let id: Int
        let conn: ControlConnection
        let createdNs: UInt64
        /// Remote address (without port): the key of the per-source pairing backoff.
        var source = ""
        var readyNs: UInt64?
        var lastRxNs: UInt64
        var fingerprint = Data()
        var fingerprintHex = ""
        var helloDone = false
        var deviceName = ""
        var clientCaps: UInt32 = 0
        var advertisedHostCaps: UInt32 = 0
        var pairing: HostPairingSession?
        init(id: Int, conn: ControlConnection, now: UInt64) {
            self.id = id; self.conn = conn; createdNs = now; lastRxNs = now
        }
        var multiScreenNegotiated: Bool {
            (clientCaps & ClientCaps.multiScreen) != 0 && (advertisedHostCaps & HostCaps.multiScreen) != 0
        }
        var screenArrangeNegotiated: Bool {
            multiScreenNegotiated
                && (clientCaps & ClientCaps.screenArrange) != 0
                && (advertisedHostCaps & HostCaps.screenArrange) != 0
        }
    }

    private struct ActiveStream {
        var peerId: Int
        var generation: UInt64
        var sessionId: UInt32
        var request: StartStreamRequest
        var media: HostMediaSession
    }

    public init(configuration: ServerConfiguration) throws {
        self.configuration = configuration
        logger = configuration.logger
        clock = configuration.clock
        limits = configuration.limits
        backoff = PairingBackoff(baseNs: configuration.limits.pairingBackoffBaseNs,
                                 maxNs: configuration.limits.pairingBackoffMaxNs)
        identity = try HostIdentity.loadOrCreate(stateDirectory: configuration.stateDirectory,
                                                 commonName: configuration.hostName, logger: logger)
        trustStore = try TrustStore(stateDirectory: configuration.stateDirectory)
        logger.log(.info, "server", "host fp=\(identity.tls.shortFingerprint)")
    }

    deinit {
        listener?.cancel()
        tickTimer?.cancel()
        media?.stop()
    }

    public var hostFingerprintHex: String { identity.tls.fingerprintHex }
    public var hostId: String { identity.hostId }

    /// The bound control port (valid after `start()`).
    public var controlPort: UInt16 { queue.sync { boundPort } }

    public func pairedDevices() -> [PairedDevice] { trustStore.list() }

    /// Removes a paired headset; its open connections end with BYE(2) right away.
    public func removePairedDevice(fingerprintHex: String) {
        let fp = fingerprintHex.lowercased()
        do { try trustStore.remove(fingerprintHex: fp) } catch {
            logger.log(.error, "server", "cannot update paired devices: \(error.localizedDescription)")
        }
        queue.async { [self] in
            for p in peers.values where p.fingerprintHex == fp {
                logger.log(.info, "server", "dropping removed device fp=\(Fingerprint.short(fp))")
                disconnect(p, .notPaired, "device removed")
            }
        }
    }

    /// Media counters of the active stream (nil when not streaming).
    public func mediaStats() -> MediaStats? {
        mediaLock.lock(); let m = media; mediaLock.unlock()
        return m?.snapshot()
    }

    // MARK: Lifecycle

    public func start() throws {
        let result: Result<UInt16, Error> = queue.sync {
            guard !running else { return .failure(DreamaServerError.alreadyStarted) }
            return .success(0)
        }
        if case let .failure(e) = result { throw e }

        var port = configuration.controlPort
        if port != 0 && !Self.tcpPortIsFree(port) {
            logger.log(.warning, "server", "port \(port) busy, using an ephemeral port")
            port = 0
        }
        do {
            try startListener(port: port)
        } catch {
            guard port != 0 else { throw error }
            logger.log(.warning, "server", "port \(port) unavailable (\(error.localizedDescription)), using an ephemeral port")
            try startListener(port: 0)
        }
        queue.sync {
            running = true
            let t = DispatchSource.makeTimerSource(queue: queue)
            t.schedule(deadline: .now() + .milliseconds(100), repeating: .milliseconds(100), leeway: .milliseconds(10))
            t.setEventHandler { [weak self] in self?.tick() }
            tickTimer = t
            t.resume()
        }
        logger.log(.info, "server", "listening on port \(controlPort)")
    }

    private func startListener(port: UInt16) throws {
        let params = TLSSetup.serverParameters(identity: identity.tls, queue: queue)
        params.allowLocalEndpointReuse = true
        let nwPort: NWEndpoint.Port = port == 0 ? .any : (NWEndpoint.Port(rawValue: port) ?? .any)
        let l: NWListener
        do { l = try NWListener(using: params, on: nwPort) } catch {
            throw DreamaServerError.listenerFailed(error.localizedDescription)
        }
        if configuration.advertise {
            var txt = NWTXTRecord()
            txt["v"] = "1"
            txt["id"] = identity.hostId
            txt["name"] = String(configuration.hostName.prefix(200))
            txt["fp"] = Fingerprint.short(identity.tls.fingerprint)
            l.service = NWListener.Service(name: configuration.hostName, type: DreamaConstants.serviceType,
                                           domain: nil, txtRecord: txt)
        }
        let sem = DispatchSemaphore(value: 0)
        var outcome: Result<UInt16, Error>?
        l.stateUpdateHandler = { [weak self, weak l] state in
            switch state {
            case .ready:
                if outcome == nil { outcome = .success(l?.port?.rawValue ?? 0); sem.signal() }
            case let .failed(err):
                if outcome == nil { outcome = .failure(DreamaServerError.listenerFailed("\(err)")); sem.signal() }
                else { self?.logger.log(.error, "server", "listener failed: \(err)") }
            case let .waiting(err):
                if outcome == nil { outcome = .failure(DreamaServerError.listenerFailed("\(err)")); sem.signal() }
            default: break
            }
        }
        l.newConnectionHandler = { [weak self] c in self?.accept(c) }
        l.start(queue: queue)
        if sem.wait(timeout: .now() + 5) == .timedOut {
            l.cancel()
            throw DreamaServerError.listenerFailed("timeout")
        }
        switch queue.sync(execute: { outcome }) {
        case let .success(p)?:
            queue.sync { listener = l; boundPort = p }
        case let .failure(e)?:
            l.cancel()
            throw e
        case nil:
            l.cancel()
            throw DreamaServerError.listenerFailed("unknown")
        }
    }

    /// True when nothing is bound to the TCP port (IPv4 or IPv6 wildcard).
    static func tcpPortIsFree(_ port: UInt16) -> Bool {
        let s = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP)
        guard s >= 0 else { return true }
        defer { close(s) }
        var off: Int32 = 0
        setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &off, socklen_t(MemoryLayout<Int32>.size))
        // A port left in TIME_WAIT by the previous run is free for the listener, which reuses it too.
        var on: Int32 = 1
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_in6()
        addr.sin6_len = UInt8(MemoryLayout<sockaddr_in6>.size)
        addr.sin6_family = sa_family_t(AF_INET6)
        addr.sin6_port = port.bigEndian
        addr.sin6_addr = in6addr_any
        let r = withUnsafePointer(to: &addr) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
            bind(s, $0, socklen_t(MemoryLayout<sockaddr_in6>.size)) } }
        return r == 0
    }

    /// Ends every connection with BYE(4) and stops listening.
    public func stop() {
        queue.sync {
            guard running else { return }
            running = false
            tickTimer?.cancel(); tickTimer = nil
            listener?.cancel(); listener = nil
            endStream(sendStop: nil, notify: .normal)
            closePairingWindow("server stopping")
            for p in peers.values {
                p.pairing?.cancel()
                p.conn.sendByeAndClose(.hostShutdown, "host stopping")
            }
        }
    }

    /// The user pressed "拒绝" on the pairing prompt.
    public func rejectPendingPairing() {
        queue.async { [self] in rejectPairingInProgress() }
    }

    private func rejectPairingInProgress() {
        for p in Array(peers.values) {
            guard let s = p.pairing, let step = s.reject() else { continue }
            apply(step, peer: p)
        }
    }

    // MARK: Pairing window

    /// The user chose 「配对新头显…」: PAIR_START is accepted for `durationSec` (nil = until
    /// `closePairing()`). The window also closes after a successful pairing unless
    /// `closeAfterPairing` is false (the headless test bench only). Opening again restarts it.
    public func openPairing(durationSec: TimeInterval? = TimeInterval(DreamaConstants.pairingWindowSec),
                            closeAfterPairing: Bool = true) {
        queue.sync {
            let closesAt = durationSec.map { clock.nowNs() &+ UInt64(min(max(0, $0), 1e9) * 1e9) }
            pairingWindow = (closesAt, closeAfterPairing)
            logger.log(.info, "server", "pairing opened" + (durationSec.map { " for \(Int($0.rounded())) s" } ?? ""))
            notifyPairingWindow()
        }
    }

    /// The user stopped pairing: PAIR_START is refused again, and a pairing in progress is rejected
    /// (PAIR_RESULT(4)).
    public func closePairing() {
        queue.sync {
            rejectPairingInProgress()
            closePairingWindow("stopped")
        }
    }

    /// Whether PAIR_START is accepted now.
    public var pairingWindowState: PairingWindowState { queue.sync { currentPairingWindowState() } }

    private func currentPairingWindowState() -> PairingWindowState {
        guard let w = pairingWindow else { return .closed }
        let closesAt = w.closesAtNs.map { Date().addingTimeInterval(TimeInterval($0.since(clock.nowNs())) / 1e9) }
        return PairingWindowState(isOpen: true, closesAt: closesAt)
    }

    /// True while the window is open; closes it first if it has expired.
    private func pairingWindowIsOpen(now: UInt64) -> Bool {
        guard let w = pairingWindow else { return false }
        if let end = w.closesAtNs, now >= end {
            closePairingWindow("expired")
            return false
        }
        return true
    }

    private func closePairingWindow(_ why: String) {
        guard pairingWindow != nil else { return }
        pairingWindow = nil
        logger.log(.info, "server", "pairing closed (\(why))")
        notifyPairingWindow()
    }

    private func notifyPairingWindow() {
        let state = currentPairingWindowState()
        notifyDelegate { $1.server($0, pairingWindowChanged: state) }
    }

    // MARK: Media plane (any thread, never blocks)

    private var currentMedia: HostMediaSession? {
        mediaLock.lock(); defer { mediaLock.unlock() }
        return media
    }

    public func submitVideo(_ f: VideoFrameOut) { currentMedia?.submitVideo(f) }
    public func submitDepth(_ d: DepthFrameOut) { currentMedia?.submitDepth(d) }
    public func submitAudio(_ a: AudioPacketOut) { currentMedia?.submitAudio(a) }

    /// Pacer backlog of the active stream; skip encoding the next frame when it exceeds a frame time.
    public var sendBacklogNs: UInt64 { currentMedia?.backlogNs ?? 0 }

    /// STATUS: sent to paired connections on change, and every 1 s to the streaming connection.
    public func updateStatus(_ s: HostStatusSnapshot) {
        queue.async { [self] in
            guard s != status else { return }
            status = s
            for p in peers.values where p.helloDone && isPaired(p) { p.conn.send(.status(s)) }
            lastStatusSentNs = clock.nowNs()
        }
    }

    /// Ends the active stream from the Mac side (capture / encoder failure, user action).
    public func stopStream(reason: StopReason) {
        queue.async { [self] in endStream(sendStop: reason, notify: reason) }
    }

    /// Reports a mid-session secondary screen availability change to the streaming headset.
    /// When `generation` is provided, the message is sent only if that generation is still active.
    public func sendScreenStatus(_ status: ScreenStatus, generation: UInt64? = nil) {
        queue.async { [self] in
            guard let st = stream else { return }
            if let g = generation, st.generation != g { return }
            guard let p = peers[st.peerId], p.multiScreenNegotiated else { return }
            if status.state == .unavailable {
                st.media.markScreenInactive(status.screenIndex)
            }
            p.conn.send(.screenStatus(status))
            logger.log(.info, "server", "screen \(status.screenIndex) status=\(status.state) reason=\(status.reason)")
        }
    }

    /// Ends the stream of `generation` only (a pipeline reporting its own failure): a no-op when a
    /// newer stream has replaced it. A start of that generation still pending is answered with
    /// STOP_STREAM(`reason`) instead of STREAM_STARTED.
    public func stopStream(reason: StopReason, generation: UInt64) {
        queue.async { [self] in
            if stream?.generation == generation {
                endStream(sendStop: reason, notify: reason)
            } else if let pending = pendingStart, pending.generation == generation {
                pendingStart = nil
                peers[pending.peerId]?.conn.send(.stopStream(reason))
                logger.log(.info, "server", "stream start abandoned (\(reason))")
            }
        }
    }

    // MARK: Connections

    private func accept(_ c: NWConnection) {
        let now = clock.nowNs()
        let id = nextPeerId
        nextPeerId += 1
        let source = Self.sourceKey(c.endpoint)
        // Unpaired connections (including those still in the TLS handshake) never take a paired
        // headset's place, and a flood from one address only pushes out its own connections.
        guard makeRoomForUnpairedConnection(from: source) else { c.cancel(); return }
        let conn = ControlConnection(connection: c, queue: queue, id: id)
        let peer = Peer(id: id, conn: conn, now: now)
        peer.source = source
        peers[id] = peer
        conn.onReady = { [weak self, weak peer] in
            guard let self, let peer else { return }
            peer.readyNs = self.clock.nowNs()
            peer.lastRxNs = peer.readyNs!
            guard let der = conn.peerCertificateDER else {
                self.disconnect(peer, .notPaired, "client certificate required")
                return
            }
            peer.fingerprint = TLSIdentity.fingerprint(ofDER: der)
            peer.fingerprintHex = Hex.encode(peer.fingerprint)
            self.logger.log(.info, "server", "connection \(id) fp=\(Fingerprint.short(peer.fingerprint))")
            if self.isPaired(peer) {
                let others = self.peers.values.filter { $0.id != peer.id && $0.readyNs != nil && self.isPaired($0) }.count
                if others >= self.limits.maxPairedConnections {
                    self.disconnect(peer, .tooManyConnections, "too many connections")
                }
            }
        }
        conn.onMessage = { [weak self, weak peer] m in
            guard let self, let peer else { return }
            self.handle(m, from: peer)
        }
        conn.onProtocolError = { [weak self, weak peer] why in
            guard let self, let peer else { return }
            self.logger.log(.warning, "server", "connection \(id) protocol error: \(why)")
            self.disconnect(peer, .protocolError, "protocol error")
        }
        conn.onClosed = { [weak self] _ in self?.peerClosed(id) }
        conn.start()
    }

    private func isPaired(_ p: Peer) -> Bool {
        !p.fingerprintHex.isEmpty && trustStore.contains(fingerprintHex: p.fingerprintHex)
    }

    /// Makes room in the unpaired pool for a connection from `source` (see `UnpairedAdmission`).
    /// False when nothing may give way (then refuse the new one).
    private func makeRoomForUnpairedConnection(from source: String) -> Bool {
        let unpaired = peers.values.filter { !isPaired($0) }.map {
            UnpairedAdmission.Connection(id: $0.id, source: $0.source, createdNs: $0.createdNs,
                                         handshaking: $0.readyNs == nil, pairing: $0.pairing != nil)
        }
        let decision = UnpairedAdmission(limits: limits).decide(newSource: source, unpaired: unpaired)
        guard decision.admit else {
            logger.log(.info, "server", "new connection refused: no room")
            return false
        }
        for id in decision.close {
            guard let victim = peers[id] else { continue }
            logger.log(.info, "server", "connection \(victim.id) closed to make room for a new connection")
            if victim.readyNs == nil {
                victim.conn.close(); peerClosed(victim.id)
            } else {
                disconnect(victim, .tooManyConnections, "too many connections")
            }
        }
        return true
    }

    /// The remote address without the port (an IPv4-mapped IPv6 address as IPv4).
    static func sourceKey(_ endpoint: NWEndpoint) -> String {
        guard case let .hostPort(host, _) = endpoint else { return "\(endpoint)" }
        switch host {
        case let .ipv4(a): return "\(a)"
        case let .ipv6(a): return a.asIPv4.map { "\($0)" } ?? "\(a)"
        case let .name(n, _): return n
        @unknown default: return "\(host)"
        }
    }

    private func disconnect(_ p: Peer, _ reason: ByeReason, _ message: String) {
        p.conn.sendByeAndClose(reason, message)
        peerClosed(p.id)
    }

    private func peerClosed(_ id: Int) {
        guard let p = peers.removeValue(forKey: id) else { return }
        if let s = p.pairing, !s.isFinished {
            // The headset left mid-pairing (it may have failed to verify the Mac): the PIN is gone
            // and the pairing slot is free right away; this counts as a failed attempt.
            s.cancel()
            recordPairingFailure(p, now: clock.nowNs(), roundsStarted: s.roundsStarted)
            logger.log(.info, "server", "pairing cancelled: connection \(id) closed")
            notifyPairingEnded(.cancelled, nil)
        }
        p.pairing = nil
        if pendingStart?.peerId == id { pendingStart = nil }
        if stream?.peerId == id { endStream(sendStop: nil, notify: .normal) }
        // A connection ending with BYE closes itself once the BYE is flushed; closing it here would drop it.
        if !p.conn.closedForInput { p.conn.close() }
        logger.log(.info, "server", "connection \(id) closed")
    }

    private func tick() {
        let now = clock.nowNs()
        _ = pairingWindowIsOpen(now: now) // closes an expired window
        for p in Array(peers.values) {
            if p.readyNs == nil {
                if now.since(p.createdNs) >= limits.tlsHandshakeTimeoutNs {
                    logger.log(.info, "server", "connection \(p.id) TLS handshake timeout")
                    p.conn.close(); peerClosed(p.id)
                }
                continue
            }
            if !p.helloDone, let r = p.readyNs, now.since(r) >= limits.helloTimeoutNs {
                disconnect(p, .protocolError, "no HELLO")
                continue
            }
            if now.since(p.lastRxNs) >= limits.controlIdleTimeoutNs {
                logger.log(.info, "server", "connection \(p.id) idle timeout")
                disconnect(p, .normal, "control idle timeout")
                continue
            }
            if let s = p.pairing, let step = s.tick(nowNs: now) { apply(step, peer: p) }
            if peers[p.id] != nil, p.pairing == nil, now.since(p.createdNs) >= limits.unpairedLifetimeNs, !isPaired(p) {
                logger.log(.info, "server", "connection \(p.id) unpaired time limit")
                disconnect(p, .notPaired, "unpaired connection time limit")
            }
        }
        if let st = stream, let p = peers[st.peerId], now.since(lastStatusSentNs) >= 1_000_000_000 {
            p.conn.send(.status(status))
            lastStatusSentNs = now
        }
    }

    // MARK: Control messages

    private func handle(_ m: ControlMessage, from p: Peer) {
        guard p.readyNs != nil else { return }
        p.lastRxNs = clock.nowNs()
        if !p.helloDone {
            switch m {
            case let .hello(h): handleHello(h, p)
            case let .ping(ping): pong(ping, p)
            case .bye: p.conn.close(); peerClosed(p.id)
            case .unknown, .pong: break
            default: disconnect(p, .protocolError, "expected HELLO")
            }
            return
        }
        switch m {
        case .hello:
            disconnect(p, .protocolError, "duplicate HELLO")
        case let .ping(ping):
            pong(ping, p)
        case .pong, .unknown:
            break
        case .bye:
            p.conn.close(); peerClosed(p.id)
        case let .pairStart(name):
            startPairing(p, deviceName: name.isEmpty ? p.deviceName : name)
        case .pairCommitC, .pairRevealC, .pairDone:
            guard let s = p.pairing else { disconnect(p, .protocolError, "no pairing in progress"); return }
            apply(s.handle(m, nowNs: clock.nowNs()), peer: p)
        case let .startStream(req):
            guard requirePaired(p) else { return }
            startStream(req, p)
        case let .stopStream(reason):
            guard requirePaired(p) else { return }
            if stream?.peerId == p.id {
                logger.log(.info, "server", "headset stopped the stream (\(reason))")
                endStream(sendStop: nil, notify: .normal)
            } else if pendingStart?.peerId == p.id {
                pendingStart = nil
            }
        case let .setStreamParams(params):
            guard requirePaired(p) else { return }
            guard let st = stream, st.peerId == p.id else { return }
            if params.maxBitrateKbps != 0 { st.media.setMaxBitrate(kbps: params.maxBitrateKbps) }
            notifyDelegate { $1.server($0, paramsChanged: params) }
        case let .requestKeyframe(r), let .requestKeyframeScreen(r):
            guard requirePaired(p) else { return }
            guard let st = stream, st.peerId == p.id else { return }
            st.media.handleKeyframeRequest(r)
        case let .input(e):
            guard requirePaired(p) else { return }
            // Input only from the paired, streaming connection.
            guard let st = stream, st.peerId == p.id else { return }
            notifyDelegate { $1.server($0, input: e) }
        case let .screenStatus(status):
            guard requirePaired(p) else { return }
            guard let st = stream, st.peerId == p.id else { return }
            guard p.multiScreenNegotiated, status.screenIndex > 0, status.state == .unavailable else { return }
            st.media.markScreenInactive(status.screenIndex)
            let gen = st.generation
            notifyDelegate { $1.server($0, screenStatusChanged: status, generation: gen) }
        case let .screenArrange(arrange):
            guard requirePaired(p) else { return }
            guard let st = stream, st.peerId == p.id else { return }
            // Strictly gated on negotiated v1.2 screenArrange capability; v1.1 peers are unaffected.
            guard p.screenArrangeNegotiated else { return }
            let gen = st.generation
            notifyDelegate { $1.server($0, screenArrangeChanged: arrange, generation: gen) }
        case .helloAck, .pairReady, .pairCommitH, .pairRevealH, .pairResult, .streamStarted, .status:
            disconnect(p, .protocolError, "unexpected \(m.name)")
        }
    }

    private func requirePaired(_ p: Peer) -> Bool {
        if isPaired(p) { return true }
        disconnect(p, .notPaired, "not paired")
        return false
    }

    private func pong(_ ping: PingMessage, _ p: Peer) {
        let t1 = clock.nowNs()
        p.conn.send(.pong(PongMessage(id: ping.id, t0: ping.t0, t1: t1, t2: clock.nowNs())))
    }

    private func handleHello(_ h: Hello, _ p: Peer) {
        guard h.magic == DreamaConstants.magic else { disconnect(p, .protocolError, "bad magic"); return }
        guard h.versionMin <= DreamaConstants.protocolVersion, h.versionMax >= DreamaConstants.protocolVersion else {
            disconnect(p, .versionMismatch, "no common protocol version")
            return
        }
        p.helloDone = true
        p.deviceName = h.deviceName
        p.clientCaps = h.clientCaps
        let hostCaps = configuration.hostCapsProvider?() ?? configuration.hostCaps
        p.advertisedHostCaps = hostCaps
        let maxExtra: UInt8 = (hostCaps & HostCaps.multiScreen) != 0
            ? (configuration.hostMaxExtraScreensProvider?() ?? configuration.maxExtraScreens)
            : 0
        let ack = HelloAck(version: DreamaConstants.protocolVersion, hostCaps: hostCaps, paired: isPaired(p),
                           minorVersion: DreamaConstants.protocolMinorVersion,
                           hostId: identity.hostId, hostName: configuration.hostName, hostVersion: configuration.hostVersion,
                           maxExtraScreens: maxExtra)
        p.conn.send(.helloAck(ack))
        if isPaired(p) { p.conn.send(.status(status)) }
    }

    // MARK: Pairing

    private func startPairing(_ p: Peer, deviceName: String) {
        let now = clock.nowNs()
        if p.pairing != nil { disconnect(p, .protocolError, "pairing already in progress"); return }
        // Only while the user has opened pairing on the Mac. Outside it nothing happens on the Mac
        // (no PIN, no prompt) and nothing is recorded against the source or the Mac.
        guard pairingWindowIsOpen(now: now) else {
            logger.log(.info, "server", "pairing from connection \(p.id) refused: pairing is not open")
            p.conn.send(.pairResult(PairResult(result: .notOpen)))
            return
        }
        if let retry = rateLimiter.retryAfterSec(nowNs: now) {
            logger.log(.info, "server", "pairing rate limited")
            p.conn.send(.pairResult(PairResult(result: .busy, retryAfterSec: retry)))
            return
        }
        if let retry = backoff.retryAfterSec(source: p.source, nowNs: now) {
            logger.log(.info, "server", "pairing from connection \(p.id) backed off for \(retry) s")
            p.conn.send(.pairResult(PairResult(result: .busy, retryAfterSec: retry)))
            return
        }
        if let other = peers.values.first(where: { $0.pairing != nil }), let s = other.pairing {
            let left = UInt16(clamping: max(1, s.expiresAtNs.since(now) / 1_000_000_000))
            p.conn.send(.pairResult(PairResult(result: .busy, retryAfterSec: left)))
            return
        }
        // A fresh PIN for every attempt, never the previous one: a peer that failed a round (or a
        // headset that failed to verify the Mac) never gets to retry against the same PIN.
        var pin = PairingPIN.generate(random: configuration.random)
        while pin == lastPin { pin = PairingPIN.generate(random: configuration.random) }
        lastPin = pin
        let session = HostPairingSession(pin: pin, fpC: p.fingerprint, fpH: identity.tls.fingerprint, deviceName: deviceName,
                                         nowNs: now, timeoutNs: limits.pinTimeoutNs,
                                         roundsTimeoutNs: limits.pairingRoundsTimeoutNs, random: configuration.random)
        p.pairing = session
        p.conn.send(session.readyMessage)
        logger.log(.info, "server", "pairing requested by fp=\(Fingerprint.short(p.fingerprint))")
        let req = PairingRequest(deviceName: deviceName, pin: PairingPIN.format(pin),
                                 expiresAt: Date().addingTimeInterval(TimeInterval(limits.pinTimeoutNs) / 1e9),
                                 deviceFingerprintPrefix: Fingerprint.short(p.fingerprint))
        notifyDelegate { $1.server($0, pairingRequested: req) }
    }

    private func apply(_ step: PairingStep, peer p: Peer) {
        let now = clock.nowNs()
        if step.outcome == .success {
            finishPairing(p, success: step)
            return
        }
        for m in step.send { p.conn.send(m) }
        guard let outcome = step.outcome else { return }
        // Captured before the session is dropped: did a well-formed first commitment get accepted?
        let roundsStarted = p.pairing?.roundsStarted ?? false
        p.pairing = nil
        switch outcome {
        case .success:
            break // handled above
        case let .failed(code):
            logger.log(.info, "server", "pairing ended: \(code)")
            // A wrong PIN, or rounds that stalled, also count against the per-Mac limit.
            recordPairingFailure(p, now: now, roundsStarted: code == .wrongPin || roundsStarted)
            switch code {
            case .wrongPin: notifyPairingEnded(.wrongPin, nil)
            case .timeout: notifyPairingEnded(.timedOut, nil)
            case .rejected: notifyPairingEnded(.rejected, nil)
            default: notifyPairingEnded(.cancelled, nil)
            }
            if step.close { disconnect(p, .normal, "pairing failed") }
        case let .protocolViolation(why):
            // Before a valid first commitment this costs only the source's backoff: anyone on the
            // network can send garbage, and must not lock pairing for everyone.
            recordPairingFailure(p, now: now, roundsStarted: roundsStarted)
            logger.log(.warning, "server", "pairing protocol violation: \(why)")
            notifyPairingEnded(.cancelled, nil)
            disconnect(p, .protocolError, "pairing protocol error")
        case .hostVerificationFailed:
            disconnect(p, .protocolError, "pairing failed")
        }
    }

    /// All rounds verified and PAIR_DONE received: save the headset, and only then report success.
    /// If it cannot be saved the headset is not paired: PAIR_RESULT(3) and the connection ends.
    private func finishPairing(_ p: Peer, success step: PairingStep) {
        let deviceName = p.pairing?.deviceName ?? p.deviceName
        p.pairing = nil
        let device = PairedDevice(fingerprintHex: p.fingerprintHex, name: deviceName, pairedAt: Date())
        do {
            try trustStore.add(device)
        } catch {
            logger.log(.error, "server", "pairing failed: cannot save paired device fp=\(device.shortFingerprint): "
                       + "\(error.localizedDescription)")
            p.conn.send(.pairResult(PairResult(result: .busy, retryAfterSec: limits.saveFailedRetryAfterSec)))
            notifyPairingEnded(.saveFailed, nil)
            disconnect(p, .normal, "pairing failed")
            return
        }
        if pairingWindow?.closeAfterPairing == true { closePairingWindow("paired") }
        for m in step.send { p.conn.send(m) }
        backoff.recordSuccess(source: p.source)
        logger.log(.info, "server", "paired fp=\(device.shortFingerprint)")
        notifyPairingEnded(.paired, device)
    }

    /// An attempt that did not succeed: its source waits before the next PAIR_START. Attempts that
    /// got past a well-formed first commitment also count against the per-Mac failure limit.
    private func recordPairingFailure(_ p: Peer, now: UInt64, roundsStarted: Bool) {
        backoff.recordFailure(source: p.source, nowNs: now)
        if roundsStarted { rateLimiter.recordFailure(nowNs: now) }
    }

    private func notifyPairingEnded(_ o: PairingOutcome, _ d: PairedDevice?) {
        notifyDelegate { $1.server($0, pairingEnded: o, device: d) }
    }

    // MARK: Streams

    private func startStream(_ req: StartStreamRequest, _ p: Peer) {
        // A start still pending for another headset is superseded: that headset is told right away.
        if let pending = pendingStart, pending.peerId != p.id, let old = peers[pending.peerId] {
            old.conn.send(.stopStream(.replaced))
            logger.log(.info, "server", "pending stream start of connection \(pending.peerId) replaced")
        }
        if let st = stream {
            if st.peerId != p.id, let old = peers[st.peerId] {
                old.conn.send(.stopStream(.replaced))
                endStream(sendStop: nil, notify: .replaced)
            } else {
                endStream(sendStop: nil, notify: .normal)
            }
        }
        var effectiveReq = req
        if !p.multiScreenNegotiated {
            effectiveReq.extraScreens = 0
            effectiveReq.extraScreenFps = 0
            effectiveReq.extraScreenFlags = 0
        } else {
            let maxExtra = configuration.hostMaxExtraScreensProvider?() ?? configuration.maxExtraScreens
            if maxExtra > 0 {
                effectiveReq.extraScreens = min(effectiveReq.extraScreens, maxExtra)
            } else if configuration.hostMaxExtraScreensProvider != nil {
                // Provider explicitly reported 0 (e.g. virtual displays disabled or unavailable).
                effectiveReq.extraScreens = 0
            }
        }
        let generation = nextGeneration
        nextGeneration += 1
        let pid = p.id
        pendingStart = (pid, generation)
        notifyDelegate { server, d in
            d.server(server, startStream: effectiveReq, generation: generation) { [weak server] result in
                server?.queue.async { server?.finishStart(result, req: effectiveReq, peerId: pid, generation: generation) }
            }
        }
    }

    private func finishStart(_ result: Result<StreamSetup, StreamStartError>, req: StartStreamRequest, peerId: Int,
                             generation: UInt64) {
        guard let pending = pendingStart, pending.peerId == peerId, pending.generation == generation,
              let p = peers[peerId] else {
            // Superseded or the headset left: tell the pipeline the stream it prepared is not running.
            // The generation lets it ignore this when a newer stream is already running.
            if case .success = result { notifyDelegate { $1.server($0, streamStopped: .normal, generation: generation) } }
            return
        }
        pendingStart = nil
        switch result {
        case let .failure(err):
            logger.log(.warning, "server", "stream start failed: \(err)")
            p.conn.send(.stopStream(err.stopReason))
        case var .success(setup):
            if !p.multiScreenNegotiated {
                setup.extraScreens = []
            }
            var sid: UInt32 = 0
            while sid == 0 { sid = configuration.random.bytes(4).reduce(UInt32(0)) { $0 << 8 | UInt32($1) } }
            let key = configuration.random.bytes(32)
            let activeScreens = [UInt8(0)] + setup.extraScreens.filter(\.created).map(\.screenIndex)
            do {
                let m = try HostMediaSession(sessionId: sid, key: key, port: configuration.mediaPort,
                                             initialBitrateKbps: setup.initialBitrateKbps,
                                             maxBitrateKbps: req.maxBitrateKbps == 0 ? setup.initialBitrateKbps : req.maxBitrateKbps,
                                             activeScreens: activeScreens,
                                             clock: clock, logger: logger, conditioner: configuration.linkConditioner)
                m.callbacks = mediaCallbacks(sessionId: sid)
                m.start()
                stream = ActiveStream(peerId: peerId, generation: generation, sessionId: sid, request: req, media: m)
                mediaLock.lock(); media = m; mediaLock.unlock()
                p.conn.send(.streamStarted(StreamStarted(sessionId: sid, udpPort: m.udpPort, mediaKey: key, setup: setup)))
                p.conn.send(.status(status))
                lastStatusSentNs = clock.nowNs()
                logger.log(.info, "server", "stream started \(setup.width)x\(setup.height)@\(setup.fps) extra=\(setup.extraScreens.filter(\.created).count) udp=\(m.udpPort)")
            } catch {
                logger.log(.error, "server", "cannot open media socket: \(error)")
                p.conn.send(.stopStream(.encodeFailed))
                notifyDelegate { $1.server($0, streamStopped: .encodeFailed, generation: generation) }
            }
        }
    }

    private func mediaCallbacks(sessionId sid: UInt32) -> HostMediaSession.Callbacks {
        var cb = HostMediaSession.Callbacks()
        cb.paused = { [weak self] paused in
            self?.queue.async {
                guard let self, self.stream?.sessionId == sid else { return }
                self.notifyDelegate { $1.server($0, streamPaused: paused) }
            }
        }
        cb.timedOut = { [weak self] in
            self?.queue.async {
                guard let self, self.stream?.sessionId == sid else { return }
                self.endStream(sendStop: .mediaTimeout, notify: .mediaTimeout)
            }
        }
        cb.keyframeRequested = { [weak self] screenIndex in
            self?.queue.async {
                guard let self, self.stream?.sessionId == sid else { return }
                self.notifyDelegate { $1.server($0, keyframeRequestedForScreen: screenIndex) }
            }
        }
        cb.bitrateChanged = { [weak self] kbps in
            self?.queue.async {
                guard let self, self.stream?.sessionId == sid else { return }
                self.notifyDelegate { $1.server($0, targetBitrateKbps: kbps) }
            }
        }
        return cb
    }

    /// Tears down the active stream. `sendStop`: STOP_STREAM reason to send to the headset (nil = none).
    private func endStream(sendStop: StopReason?, notify: StopReason) {
        guard let st = stream else { return }
        stream = nil
        mediaLock.lock(); media = nil; mediaLock.unlock()
        st.media.stop()
        if let r = sendStop, let p = peers[st.peerId] { p.conn.send(.stopStream(r)) }
        logger.log(.info, "server", "stream ended (\(notify))")
        let generation = st.generation
        notifyDelegate { $1.server($0, streamStopped: notify, generation: generation) }
    }

    private func notifyDelegate(_ body: @escaping (DreamaServer, DreamaServerDelegate) -> Void) {
        delegateQueue.async { [weak self] in
            guard let self, let d = self.delegate else { return }
            body(self, d)
        }
    }
}
