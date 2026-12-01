import DreamaProtocol
import Foundation

/// The Mac side of one stream's media channel. Everything runs on `queue` (a private serial queue);
/// public entry points hop onto it and never block the caller.
///
/// Send path: frame → fragments → pacer (bounded) → at send time: patch hostDelayUs, seal with the next
/// counter, keep in the retransmit buffer, pass the link conditioner, sendto(latest peer address).
final class HostMediaSession: @unchecked Sendable {
    struct Callbacks {
        var addressLearned: () -> Void = {}
        var paused: (Bool) -> Void = { _ in }
        var timedOut: () -> Void = {}
        var keyframeRequested: (UInt8) -> Void = { _ in }
        var bitrateChanged: (UInt32) -> Void = { _ in }
    }

    /// Per-frame context shared by its queued fragments.
    private final class FrameContext {
        let stream: UInt8
        let screenIndex: UInt8
        let frameId: UInt32
        let captureTimeNs: UInt64
        var hostDelayUs: UInt32?
        var started = false
        init(stream: UInt8, screenIndex: UInt8 = 0, frameId: UInt32, captureTimeNs: UInt64, hostDelayUs: UInt32?) {
            self.stream = stream; self.screenIndex = screenIndex; self.frameId = frameId
            self.captureTimeNs = captureTimeNs; self.hostDelayUs = hostDelayUs
        }
    }

    private enum Item {
        case fragment(FrameContext, FragmentPacket)
        case plain(type: UInt8, payload: Data)
    }

    let sessionId: UInt32
    let queue: DispatchQueue
    private let cipher: MediaCipher
    private let socket: UDPSocket
    private let clock: MonotonicClock
    private let logger: DreamaLogger
    private let conditioner: LinkConditioner?
    var callbacks = Callbacks()

    private var counter: UInt64 = 0
    private var replay = ReplayWindow()
    private var peer: SocketAddress?
    private var pacer: Pacer<Item>
    private var videoFragmenters: [UInt8: Fragmenter] = [0: Fragmenter()]
    private var depthFragmenter = Fragmenter()
    private let retransmit = RetransmitBuffer()
    private let bitrate: BitrateController
    private var keyframeFilters: [UInt8: KeyframeRequestFilter] = [0: KeyframeRequestFilter()]
    private var activeScreens: Set<UInt8> = [0]
    private var audioSeq: UInt32 = 0
    private var latestDepthFrameId: UInt32 = 0
    private var pendingDepth: FrameContext?
    private var lastAuthNs: UInt64
    private var paused = false
    private var timedOut = false
    private var timer: DispatchSourceTimer?
    private var stopped = false
    private var needsKeyframeOnAddress = true

    private var stats = MediaStats()
    private let statsLock = NSLock()
    private var backlogSnapshot: UInt64 = 0

    var udpPort: UInt16 { socket.localPort }

    init(sessionId: UInt32, key: Data, port: UInt16, initialBitrateKbps: UInt32, maxBitrateKbps: UInt32,
         activeScreens: [UInt8] = [0], clock: MonotonicClock, logger: DreamaLogger, conditioner: LinkConditioner?) throws {
        self.sessionId = sessionId
        queue = DispatchQueue(label: "dreama.server.media", qos: .userInteractive)
        cipher = try MediaCipher(key: key, sessionId: sessionId)
        socket = try UDPSocket(family: AF_INET6, port: port, queue: queue)
        self.clock = clock
        self.logger = logger
        self.conditioner = conditioner
        let now = clock.nowNs()
        bitrate = BitrateController(initialKbps: initialBitrateKbps, maxKbps: maxBitrateKbps, startNs: now)
        pacer = Pacer(targetBitrateKbps: bitrate.targetKbps)
        lastAuthNs = now
        stats.targetBitrateKbps = bitrate.targetKbps
        self.activeScreens = Set(activeScreens).union([0])
        for s in self.activeScreens {
            videoFragmenters[s] = Fragmenter()
            keyframeFilters[s] = KeyframeRequestFilter()
        }
    }

    func start() {
        socket.onDatagram = { [weak self] data, addr in self?.receive(data, from: addr) }
        socket.start()
        let t = DispatchSource.makeTimerSource(flags: .strict, queue: queue)
        t.schedule(deadline: .now(), repeating: .milliseconds(1), leeway: .microseconds(200))
        t.setEventHandler { [weak self] in self?.tick() }
        timer = t
        t.resume()
    }

    /// Stops sending and closes the socket. Safe to call from any thread, more than once.
    func stop() {
        queue.async { [self] in
            guard !stopped else { return }
            stopped = true
            timer?.cancel()
            timer = nil
            pacer.removeAll()
            retransmit.removeAll()
            socket.close()
        }
    }

    var backlogNs: UInt64 {
        statsLock.lock(); defer { statsLock.unlock() }
        return backlogSnapshot
    }

    func snapshot() -> MediaStats {
        statsLock.lock(); defer { statsLock.unlock() }
        var s = stats
        s.datagramsSent = socket.datagramsSent
        return s
    }

    private func updateStats(_ change: (inout MediaStats) -> Void) {
        statsLock.lock(); change(&stats); backlogSnapshot = pacer.backlogNs; statsLock.unlock()
    }

    // MARK: Submit (any thread)

    func submitVideo(_ f: VideoFrameOut) {
        queue.async { [self] in
            guard !stopped else { return }
            let screen = f.screenIndex
            guard Int(screen) < DreamaConstants.maxTotalScreens else { return }
            let now = clock.nowNs()
            if f.isKeyframe {
                var kf = keyframeFilters[screen] ?? KeyframeRequestFilter()
                kf.noteKeyframeSubmitted(frameId: f.frameId, nowNs: now)
                keyframeFilters[screen] = kf
            }
            guard peer != nil else {
                updateStats { $0.videoFramesDropped += 1; $0.datagramsNoAddress += 1 }
                return
            }
            var flags: UInt8 = 0
            if f.isKeyframe { flags |= FrameFlags.keyframe }
            if f.hasParameterSets { flags |= FrameFlags.parameterSets }
            if screen == 0 && f.hasDepth { flags |= FrameFlags.hasDepth }
            guard let layout = Fragmenter.layout(frameSize: f.data.count) else {
                updateStats { $0.videoFramesDropped += 1 }
                return
            }
            let bytes = layout.count * (WireLimits.maxDatagram)
            if pacer.queuedBytes + bytes > pacer.maxQueuedBytes {
                // Never queue without bound: drop the frame and ask the encoder for an IDR.
                updateStats { $0.videoFramesDropped += 1 }
                logger.log(.warning, "media", "pacer full, dropping video frame \(f.frameId) screen \(screen)")
                var kf = keyframeFilters[screen] ?? KeyframeRequestFilter()
                let send = kf.forceRequest(nowNs: now)
                keyframeFilters[screen] = kf
                if send { callbacks.keyframeRequested(screen) }
                return
            }
            let ctx = FrameContext(stream: 1, screenIndex: screen, frameId: f.frameId, captureTimeNs: f.captureTimeNs, hostDelayUs: nil)
            var fragmenter = videoFragmenters[screen] ?? Fragmenter()
            let frags = fragmenter.fragment(frameId: f.frameId, frameFlags: flags, screenIndex: screen,
                                            captureTimeNs: f.captureTimeNs, data: f.data)
            videoFragmenters[screen] = fragmenter
            for frag in frags {
                pacer.enqueue(.fragment(ctx, frag), size: frag.data.count + 64, priority: .normal)
            }
            updateStats { $0.videoFramesSent += 1 }
            pump()
        }
    }

    func submitDepth(_ d: DepthFrameOut) {
        queue.async { [self] in
            guard !stopped else { return }
            guard peer != nil else { return }
            latestDepthFrameId = max(latestDepthFrameId, d.frameId)
            // Only one depth frame waits to be sent: replace a queued one that has not started.
            if let pending = pendingDepth, !pending.started {
                pacer.removeNormal(where: { item in
                    if case let .fragment(ctx, _) = item { return ctx === pending }
                    return false
                }, size: { _ in 0 })
                updateStats { $0.depthFramesReplaced += 1 }
            }
            guard let layout = Fragmenter.layout(frameSize: d.payload.count),
                  pacer.queuedBytes + layout.count * WireLimits.maxDatagram <= pacer.maxQueuedBytes else { return }
            let ctx = FrameContext(stream: 2, frameId: d.frameId, captureTimeNs: d.captureTimeNs, hostDelayUs: d.hostDelayUs)
            for frag in depthFragmenter.fragment(frameId: d.frameId, frameFlags: 0, captureTimeNs: d.captureTimeNs,
                                                 hostDelayUs: d.hostDelayUs, data: d.payload) {
                pacer.enqueue(.fragment(ctx, frag), size: frag.data.count + 64, priority: .normal)
            }
            pendingDepth = ctx
            updateStats { $0.depthFramesSent += 1 }
            pump()
        }
    }

    func submitAudio(_ a: AudioPacketOut) {
        queue.async { [self] in
            guard !stopped else { return }
            audioSeq &+= 1
            guard peer != nil else { return }
            let payload = AudioPayload(streamSeq: audioSeq, captureTimeNs: a.captureTimeNs, samples: a.samples, data: a.data).encoded()
            guard payload.count <= WireLimits.maxMediaPlaintext,
                  pacer.enqueue(.plain(type: MediaType.audio, payload: payload), size: payload.count + 32, priority: .high) else {
                updateStats { $0.audioPacketsDropped += 1 }
                return
            }
            updateStats { $0.audioPacketsSent += 1 }
            pump()
        }
    }

    func setMaxBitrate(kbps: UInt32) {
        queue.async { [self] in
            if let new = bitrate.setMax(kbps: kbps) { applyBitrate(new) }
        }
    }

    /// REQUEST_KEYFRAME / REQUEST_KEYFRAME_SCREEN from the control channel.
    func handleKeyframeRequest(_ r: KeyframeRequest) {
        queue.async { [self] in
            forwardKeyframeRequest(r, nowNs: clock.nowNs())
        }
    }

    /// Marks a secondary screen inactive (no longer sends keyframe requests on reconnect/address change).
    func markScreenInactive(_ screenIndex: UInt8) {
        guard screenIndex > 0 else { return }
        queue.async { [self] in
            activeScreens.remove(screenIndex)
        }
    }

    private func forwardKeyframeRequest(_ r: KeyframeRequest, nowNs: UInt64) {
        let screen = r.screenIndex
        guard Int(screen) < DreamaConstants.maxTotalScreens else { return }
        var kf = keyframeFilters[screen] ?? KeyframeRequestFilter()
        let should = kf.shouldForward(r, nowNs: nowNs)
        keyframeFilters[screen] = kf
        if should { callbacks.keyframeRequested(screen) }
    }

    private func applyBitrate(_ kbps: UInt32) {
        pacer.setTargetBitrate(kbps: kbps)
        updateStats { $0.targetBitrateKbps = kbps }
        callbacks.bitrateChanged(kbps)
    }

    // MARK: Send

    private func tick() {
        guard !stopped else { return }
        pump()
        if let c = conditioner, let p = peer { for d in c.flush() { _ = socket.send(d, to: p) } }
        let now = clock.nowNs()
        let silent = now.since(lastAuthNs)
        if !paused && silent >= DreamaConstants.mediaPauseAfterNs {
            paused = true
            logger.log(.info, "media", "no headset datagrams for 3 s, pausing")
            callbacks.paused(true)
        }
        if !timedOut && silent >= DreamaConstants.mediaStopAfterNs {
            timedOut = true
            logger.log(.info, "media", "no headset datagrams for 13 s, stopping")
            callbacks.timedOut()
        }
    }

    private func pump() {
        guard let p = peer else { return }
        let now = clock.nowNs()
        for item in pacer.dequeueReady(nowNs: now) {
            switch item {
            case let .fragment(ctx, frag):
                var f = frag
                if ctx.hostDelayUs == nil {
                    // VIDEO: capture → first fragment handed to the socket.
                    ctx.hostDelayUs = UInt32(clamping: now.since(ctx.captureTimeNs) / 1000)
                }
                ctx.started = true
                f.header.hostDelayUs = ctx.hostDelayUs ?? 0
                let payload = f.encoded()
                retransmit.store(stream: ctx.stream, screenIndex: ctx.screenIndex, seq: f.header.streamSeq,
                                 frameId: ctx.frameId, payload: payload, nowNs: now)
                sendSealed(type: ctx.stream == 1 ? MediaType.video : MediaType.depth, payload: payload, to: p)
            case let .plain(type, payload):
                sendSealed(type: type, payload: payload, to: p)
            }
        }
        statsLock.lock(); backlogSnapshot = pacer.backlogNs; statsLock.unlock()
    }

    private func sendSealed(type: UInt8, payload: Data, to address: SocketAddress) {
        counter &+= 1
        guard let datagram = try? cipher.seal(type: type, counter: counter, direction: DreamaConstants.directionHostToClient,
                                               plaintext: payload) else { return }
        if let c = conditioner {
            for d in c.process(datagram) { _ = socket.send(d, to: address) }
        } else {
            _ = socket.send(datagram, to: address)
        }
    }

    // MARK: Receive

    private func receive(_ datagram: Data, from address: SocketAddress) {
        guard !stopped else { return }
        let rxNs = clock.nowNs()
        guard let header = MediaHeader.peek(datagram), header.version == DreamaConstants.mediaVersion,
              header.sessionId == sessionId else {
            updateStats { $0.foreignDatagrams += 1 }
            return
        }
        guard replay.check(header.counter) else { updateStats { $0.replays += 1 }; return }
        guard let (h, payload) = try? cipher.open(datagram, direction: DreamaConstants.directionClientToHost) else {
            updateStats { $0.authFailures += 1 }
            return
        }
        guard replay.accept(h.counter) else { updateStats { $0.replays += 1 }; return }

        lastAuthNs = rxNs
        if paused {
            paused = false
            callbacks.paused(false)
        }
        if peer != address {
            let first = peer == nil
            peer = address
            updateStats { $0.addressChanges += 1 }
            logger.log(.info, "media", first ? "headset media address learned" : "headset media address changed")
            if first || needsKeyframeOnAddress {
                needsKeyframeOnAddress = false
                callbacks.addressLearned()
                // Anything encoded before this point went nowhere.
                for screen in activeScreens.sorted() {
                    var kf = keyframeFilters[screen] ?? KeyframeRequestFilter()
                    let should = kf.forceRequest(nowNs: rxNs)
                    keyframeFilters[screen] = kf
                    if should { callbacks.keyframeRequested(screen) }
                }
            }
        }

        switch h.type {
        case MediaType.udpHello:
            break
        case MediaType.nack:
            guard let nack = try? NackPacket.decode(payload) else { return }
            handleNack(nack, rxNs: rxNs)
        case MediaType.nackScreen:
            guard let nack = try? NackPacket.decodeWithScreen(payload) else { return }
            handleNack(nack, rxNs: rxNs)
        case MediaType.feedback:
            guard let fb = try? FeedbackPacket.decode(payload) else { return }
            updateStats { $0.feedbackReceived += 1; $0.lastFeedback = fb }
            if let new = bitrate.onFeedback(fb, nowNs: rxNs) { applyBitrate(new) }
        case MediaType.keyframeRequest:
            guard let r = try? KeyframeRequest.decode(payload) else { return }
            forwardKeyframeRequest(r, nowNs: rxNs)
        case MediaType.keyframeRequestScreen:
            guard let r = try? KeyframeRequest.decodeWithScreen(payload) else { return }
            forwardKeyframeRequest(r, nowNs: rxNs)
        case MediaType.udpPing:
            guard let ping = try? PingMessage.decode(payload) else { return }
            // Bypass the pacer so t2 is the real send time.
            let pong = PongMessage(id: ping.id, t0: ping.t0, t1: rxNs, t2: clock.nowNs())
            sendSealed(type: MediaType.udpPong, payload: pong.encoded(), to: address)
        default:
            break // unknown types are skipped
        }
    }

    private func handleNack(_ nack: NackPacket, rxNs: UInt64) {
        updateStats { $0.nacksReceived += 1 }
        guard nack.stream == 1 || (nack.stream == 2 && nack.screenIndex == 0) else { return }
        guard Int(nack.screenIndex) < DreamaConstants.maxTotalScreens else { return }
        let resend = retransmit.retransmits(for: nack, rttNs: 0, nowNs: rxNs,
                                            minFrameId: nack.stream == 2 ? latestDepthFrameId : nil)
        let type = nack.stream == 1 ? MediaType.video : MediaType.depth
        for p in resend { pacer.enqueue(.plain(type: type, payload: p), size: p.count + 32, priority: .high) }
        updateStats { $0.retransmits += UInt64(resend.count) }
        pump()
    }
}
