import CoreGraphics
import CoreVideo
import Foundation

/// Depth settings of a stream (from `START_STREAM`).
public struct DepthSettings: Equatable, Sendable {
    public var width: Int
    public var height: Int
    /// 0 = every frame the model can keep up with.
    public var fps: Int
    public var codec: DepthCodec
    /// Frames allowed to wait while an inference runs (spec: keep only the latest one queued).
    public var maxPending: Int

    public init(width: Int, height: Int, fps: Int = 0, codec: DepthCodec = .deflateUp, maxPending: Int = 1) {
        self.width = width
        self.height = height
        self.fps = fps
        self.codec = codec
        self.maxPending = maxPending
    }
}

public struct StreamConfiguration: Sendable {
    public var screenIndex: UInt8
    public var displayID: CGDirectDisplayID
    public var width: Int
    public var height: Int
    public var fps: Int
    public var pixelFormat: OSType
    public var videoCodecs: [VideoCodec]
    public var bitrateKbps: UInt32
    public var requireHardwareEncoder: Bool
    /// nil = no depth for this stream.
    public var depth: DepthSettings?
    public var aligned: Bool
    /// nil = no audio.
    public var audioCodec: AudioCodec?
    /// When > 0 (secondary screens: 2 s), re-encodes an IDR heartbeat of the last frame while the
    /// capture source is idle so static secondary screens use minimal bandwidth yet recover quickly.
    public var idleKeyframeHeartbeatNs: UInt64

    public init(screenIndex: UInt8 = 0, displayID: CGDirectDisplayID, width: Int, height: Int, fps: Int,
                pixelFormat: OSType = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                videoCodecs: [VideoCodec] = [.hevc, .h264], bitrateKbps: UInt32, requireHardwareEncoder: Bool = true,
                depth: DepthSettings? = nil, aligned: Bool = false, audioCodec: AudioCodec? = nil,
                idleKeyframeHeartbeatNs: UInt64 = 0) {
        self.screenIndex = screenIndex
        self.displayID = displayID
        self.width = width
        self.height = height
        self.fps = max(1, fps)
        self.pixelFormat = pixelFormat
        self.videoCodecs = videoCodecs
        self.bitrateKbps = bitrateKbps
        self.requireHardwareEncoder = requireHardwareEncoder
        self.depth = depth
        self.aligned = aligned
        self.audioCodec = audioCodec
        self.idleKeyframeHeartbeatNs = idleKeyframeHeartbeatNs
    }
}

public enum StreamFailure: Error, Equatable, Sendable {
    case capture(CaptureFailure)
    case encoder(String)
}

/// Counters and medians of a running stream (STATUS, menu, benchmarks).
public struct PipelineStats: Sendable {
    public var capturedFrames = 0
    public var encodedFrames = 0
    public var keyframes = 0
    public var sourceDropsBacklog = 0
    public var sourceDropsEncoderBusy = 0
    public var pausedDrops = 0
    public var depthFrames = 0
    public var audioPackets = 0
    public var encoderRebuilds = 0
    public var alignedTimeouts = 0
    public var videoBytes = 0
    public var depthBytes = 0
    public var audioBytes = 0
    /// Last 1 s.
    public var encodedFps = 0.0
    public var depthFps = 0.0
    public var encodeMsMedian: Double?
    /// Capture → encoded, ms.
    public var captureToEncodedMsMedian: Double?
    /// Capture → depth done, ms.
    public var depthLatencyMsMedian: Double?
    public var modelMsMedian: Double?
    public var scaleMsMedian: Double?
    public var screenStatic = false
    public var depthPaused = false
    public var depthActive = false
    public var bitrateKbps: UInt32 = 0
    public var videoCodec: VideoCodec?
    public var audioCodec: AudioCodec?
    public var hardwareEncoder = false
    public var lowLatencyRateControl = false
    public var sourceDrops: Int { sourceDropsBacklog + sourceDropsEncoderBusy }
}

/// One stream: capture → (skip?) → depth decision → encode → align → sink; audio alongside.
///
/// Threads: capture video queue (skip decision, frameId, depth admission + scale, encode submit),
/// VideoToolbox output thread, depth queue, audio queue, and one output queue that talks to the
/// sink in order.
public final class StreamPipeline {
    public let configuration: StreamConfiguration
    public private(set) var videoCodec: VideoCodec
    public let audioEncoder: AudioEncoder?
    /// Called once when the stream cannot continue (capture lost, encoder keeps failing).
    public var onFailure: ((StreamFailure) -> Void)?

    private let source: CaptureSource
    private weak var sink: MediaSink?
    private let outputQueue = DispatchQueue(label: "dev.dreama.pipeline.output", qos: .userInteractive)
    private let lock = NSLock()
    private var encoder: VideoEncoder?
    private var depthStage: DepthStage?
    private var aligner: FrameAligner
    private var audioDelay = AudioDelayLine()
    private var audioFramer: AudioFramer?
    private var outputTimer: DispatchSourceTimer?
    private var heartbeatTimer: DispatchSourceTimer?
    private let heartbeatQueue = DispatchQueue(label: "dev.dreama.pipeline.heartbeat", qos: .utility)
    /// Private CPU-allocated copy of the latest frame for secondary idle heartbeats (never pins a
    /// ScreenCaptureKit IOSurface buffer) plus cached encoded IDR bytes once static.
    private var heartbeatPixelBuffer: CVPixelBuffer?
    private var lastIdleIDR: Data?
    private var lastSubmittedFrameNs: UInt64 = 0
    private var running = false
    private var paused = false
    private var failed = false
    private var nextFrameId: UInt32 = 1
    private var frameIntervalNs: UInt64
    private var stats = PipelineStats()
    private var encodedWindow = RollingWindow()
    private var encodeTimes = RollingWindow()
    private var captureToEncoded = RollingWindow()
    private var depthWindow = RollingWindow()
    private var rebuildTimes: [UInt64] = []
    private var bitrateKbps: UInt32
    private var fps: Int

    public init(configuration: StreamConfiguration, source: CaptureSource, model: DepthModel?, sink: MediaSink) throws {
        self.configuration = configuration
        self.source = source
        self.sink = sink
        self.bitrateKbps = configuration.bitrateKbps
        self.fps = configuration.fps
        self.frameIntervalNs = 1_000_000_000 / UInt64(configuration.fps)
        self.aligner = FrameAligner(aligned: configuration.aligned)
        let encoder = try VideoEncoder(VideoEncoderConfiguration(
            width: configuration.width, height: configuration.height, fps: configuration.fps,
            bitrateKbps: configuration.bitrateKbps, codecs: configuration.videoCodecs,
            requireHardware: configuration.requireHardwareEncoder))
        self.encoder = encoder
        self.videoCodec = encoder.codec
        if let codec = configuration.audioCodec {
            let audio = try AudioEncoder(codec: codec)
            audioEncoder = audio
            audioFramer = AudioFramer(frameSamples: audio.frameSamples, channels: audio.channels, sampleRate: audio.sampleRate)
        } else {
            audioEncoder = nil
        }
        stats.videoCodec = encoder.codec
        stats.audioCodec = configuration.audioCodec
        stats.hardwareEncoder = encoder.isHardware
        stats.lowLatencyRateControl = encoder.lowLatencyRateControl
        attach(encoder)
        if let model { try installDepth(model) }
    }

    private func attach(_ encoder: VideoEncoder) {
        encoder.onOutput = { [weak self] frame in self?.encoded(frame) }
        encoder.onFailure = { [weak self] error in self?.encoderFailed(error) }
    }

    private func installDepth(_ model: DepthModel) throws {
        guard let depth = configuration.depth else { return }
        let stage = try DepthStage(model: model, width: depth.width, height: depth.height, codec: depth.codec,
                                   depthFps: depth.fps, maxPending: depth.maxPending)
        stage.onDepth = { [weak self] frame in self?.depthDone(frame) }
        lock.withLock {
            depthStage = stage
            stats.depthActive = true
        }
    }

    /// Supplies (or removes) the depth model while the stream runs (model finished loading).
    public func setModel(_ model: DepthModel?) {
        if let model {
            guard lock.withLock({ depthStage == nil }) else { return }
            do { try installDepth(model) } catch {
                DreamaLog.warning("depth stage unavailable: \(error)", category: "pipeline")
            }
        } else {
            lock.withLock {
                depthStage?.reset()
                depthStage = nil
                stats.depthActive = false
            }
        }
    }

    // MARK: Control

    public func start() {
        lock.withLock { running = true }
        if configuration.idleKeyframeHeartbeatNs > 0 {
            let intervalMs = max(50, Int(configuration.idleKeyframeHeartbeatNs / 4_000_000))
            let t = DispatchSource.makeTimerSource(queue: heartbeatQueue)
            t.schedule(deadline: .now() + .milliseconds(intervalMs), repeating: .milliseconds(intervalMs),
                       leeway: .milliseconds(25))
            t.setEventHandler { [weak self] in self?.heartbeatTick() }
            lock.withLock { heartbeatTimer = t }
            t.resume()
        }
        let request = CaptureRequest(displayID: configuration.displayID, width: configuration.width,
                                     height: configuration.height, fps: configuration.fps,
                                     pixelFormat: configuration.pixelFormat, showsCursor: true,
                                     captureAudio: audioEncoder != nil)
        source.start(request, video: { [weak self] event in self?.captured(event) },
                     audio: { [weak self] audio in self?.capturedAudio(audio) })
    }

    /// Stops capture and encoding and flushes what is held. Safe to call more than once.
    public func stop() {
        let (wasRunning, hbTimer): (Bool, DispatchSourceTimer?) = lock.withLock {
            defer {
                running = false
                heartbeatTimer = nil
                heartbeatPixelBuffer = nil
                lastIdleIDR = nil
            }
            return (running, heartbeatTimer)
        }
        hbTimer?.cancel()
        guard wasRunning else { return }
        source.stop()
        let (encoder, depth) = lock.withLock { (self.encoder, self.depthStage) }
        encoder?.flush()
        depth?.reset()
        outputQueue.sync {
            outputTimer?.cancel()
            outputTimer = nil
            for item in aligner.flush() { deliver(item) }
            if let sink { for packet in audioDelay.flush() { sink.submitAudio(packet) } }
        }
        encoder?.invalidate()
    }

    /// Media heartbeat lost / regained: stop feeding the encoder and the model meanwhile.
    public func setPaused(_ on: Bool) {
        lock.withLock { paused = on }
        if !on { requestKeyframe() }
    }

    public func requestKeyframe() {
        let enc: VideoEncoder? = lock.withLock {
            if configuration.idleKeyframeHeartbeatNs > 0, stats.screenStatic {
                lastSubmittedFrameNs = 0
            }
            return encoder
        }
        enc?.requestKeyframe()
    }

    public func setBitrate(kbps: UInt32) {
        let encoder: VideoEncoder? = lock.withLock {
            bitrateKbps = kbps
            stats.bitrateKbps = kbps
            return self.encoder
        }
        encoder?.setBitrate(kbps: kbps)
    }

    public func setFrameRate(_ fps: Int) {
        let fps = max(1, min(fps, configuration.fps))
        let encoder: VideoEncoder? = lock.withLock {
            self.fps = fps
            frameIntervalNs = 1_000_000_000 / UInt64(fps)
            return self.encoder
        }
        source.setFrameRate(fps)
        encoder?.setFrameRate(fps)
    }

    public func setDepthPaused(_ on: Bool) {
        let depth: DepthStage? = lock.withLock {
            stats.depthPaused = on
            return depthStage
        }
        depth?.setPaused(on)
    }

    public func setDepthFps(_ fps: Int) { lock.withLock { depthStage }?.setDepthFps(fps) }

    public var currentFps: Int { lock.withLock { fps } }
    public var currentBitrateKbps: UInt32 { lock.withLock { bitrateKbps } }

    // MARK: Capture (video queue)

    private func captured(_ event: CaptureEvent) {
        switch event {
        case .frame(let frame):
            handle(frame)
        case .idle:
            lock.withLock { stats.screenStatic = true }
        case .failed(let failure):
            fail(.capture(failure))
        }
    }

    private func handle(_ frame: CapturedFrame) {
        lock.lock()
        guard running, !failed else { lock.unlock(); return }
        stats.capturedFrames += 1
        stats.screenStatic = false
        if paused {
            stats.pausedDrops += 1
            lock.unlock()
            return
        }
        let encoder = self.encoder
        let interval = frameIntervalNs
        let depth = depthStage
        lock.unlock()
        guard let encoder else { return }

        if let reason = FrameSkipPolicy.skipReason(sendBacklogNs: sink?.sendBacklogNs ?? 0, frameIntervalNs: interval,
                                                   encoderInFlight: encoder.inFlight) {
            lock.withLock {
                if reason == .sendBacklog { stats.sourceDropsBacklog += 1 } else { stats.sourceDropsEncoderBusy += 1 }
            }
            return
        }
        let frameId: UInt32 = lock.withLock {
            if configuration.idleKeyframeHeartbeatNs > 0 {
                // Copy into a private pixel buffer so ScreenCaptureKit's IOSurface is never pinned.
                heartbeatPixelBuffer = Self.copyPixelBuffer(frame.pixelBuffer, into: heartbeatPixelBuffer)
                lastIdleIDR = nil
                lastSubmittedFrameNs = HostClock.nowNs()
            }
            defer { nextFrameId = nextFrameId == UInt32.max ? 1 : nextFrameId + 1 }
            return nextFrameId
        }
        // the depth decision is made now, so the video frame's hasDepth flag is final
        let hasDepth = depth?.offer(frame, frameId: frameId) ?? false
        if !encoder.encode(frame.pixelBuffer, frameId: frameId, captureNs: frame.captureNs, hasDepth: hasDepth) {
            rebuildEncoder()
        }
    }

    /// Secondary-screen idle heartbeat: while ScreenCaptureKit reports `.idle` (static screen),
    /// emit one IDR frame every `idleKeyframeHeartbeatNs` (2 s) without sending intermediate frames
    /// and without pinning any ScreenCaptureKit buffer. Re-emits the cached idle IDR after the first
    /// static keyframe so subsequent heartbeats avoid waking VideoToolbox.
    private func heartbeatTick() {
        enum HeartbeatAction {
            case replayIDR(Data, UInt32)
            case encodeCopy(VideoEncoder, CVPixelBuffer, UInt32)
        }
        let now = HostClock.nowNs()
        let action: HeartbeatAction? = lock.withLock {
            guard running, !failed, !paused, stats.screenStatic,
                  configuration.idleKeyframeHeartbeatNs > 0,
                  now &- lastSubmittedFrameNs >= configuration.idleKeyframeHeartbeatNs else {
                return nil
            }
            if let cachedIDR = lastIdleIDR {
                lastSubmittedFrameNs = now
                let fid = nextFrameId
                nextFrameId = nextFrameId == UInt32.max ? 1 : nextFrameId + 1
                return .replayIDR(cachedIDR, fid)
            }
            guard let encoder = self.encoder, let pb = self.heartbeatPixelBuffer else {
                return nil
            }
            lastSubmittedFrameNs = now
            let fid = nextFrameId
            nextFrameId = nextFrameId == UInt32.max ? 1 : nextFrameId + 1
            return .encodeCopy(encoder, pb, fid)
        }
        guard let action else { return }
        switch action {
        case let .replayIDR(idrData, fid):
            let frame = EncodedVideoFrame(
                screenIndex: configuration.screenIndex, frameId: fid, captureNs: now,
                isKeyframe: true, hasParameterSets: true, hasDepth: false,
                data: idrData, encodedNs: now, encodeNs: 0
            )
            encoded(frame)
        case let .encodeCopy(encoder, pb, fid):
            encoder.requestKeyframe()
            if !encoder.encode(pb, frameId: fid, captureNs: now, hasDepth: false) {
                rebuildEncoder()
            }
        }
    }

    /// Deep-copies `src` into a privately allocated `CVPixelBuffer` (reusing `existing` when dimensions
    /// and pixel format match) so capture source buffers are released immediately.
    private static func copyPixelBuffer(_ src: CVPixelBuffer, into existing: CVPixelBuffer?) -> CVPixelBuffer? {
        let width = CVPixelBufferGetWidth(src)
        let height = CVPixelBufferGetHeight(src)
        let format = CVPixelBufferGetPixelFormatType(src)
        let dst: CVPixelBuffer
        if let existing,
           CVPixelBufferGetWidth(existing) == width,
           CVPixelBufferGetHeight(existing) == height,
           CVPixelBufferGetPixelFormatType(existing) == format {
            dst = existing
        } else {
            var created: CVPixelBuffer?
            guard CVPixelBufferCreate(kCFAllocatorDefault, width, height, format, nil, &created) == kCVReturnSuccess,
                  let buffer = created else {
                return nil
            }
            dst = buffer
        }
        guard CVPixelBufferLockBaseAddress(src, .readOnly) == kCVReturnSuccess else { return dst }
        defer { CVPixelBufferUnlockBaseAddress(src, .readOnly) }
        guard CVPixelBufferLockBaseAddress(dst, []) == kCVReturnSuccess else { return dst }
        defer { CVPixelBufferUnlockBaseAddress(dst, []) }

        if CVPixelBufferIsPlanar(src) {
            let planes = CVPixelBufferGetPlaneCount(src)
            for p in 0..<planes {
                guard let sBase = CVPixelBufferGetBaseAddressOfPlane(src, p),
                      let dBase = CVPixelBufferGetBaseAddressOfPlane(dst, p) else { continue }
                let sBPR = CVPixelBufferGetBytesPerRowOfPlane(src, p)
                let dBPR = CVPixelBufferGetBytesPerRowOfPlane(dst, p)
                let rows = min(CVPixelBufferGetHeightOfPlane(src, p), CVPixelBufferGetHeightOfPlane(dst, p))
                let copyWidth = min(sBPR, dBPR)
                if sBPR == dBPR {
                    memcpy(dBase, sBase, copyWidth * rows)
                } else {
                    for r in 0..<rows {
                        memcpy(dBase.advanced(by: r * dBPR), sBase.advanced(by: r * sBPR), copyWidth)
                    }
                }
            }
        } else if let sBase = CVPixelBufferGetBaseAddress(src), let dBase = CVPixelBufferGetBaseAddress(dst) {
            let sBPR = CVPixelBufferGetBytesPerRow(src)
            let dBPR = CVPixelBufferGetBytesPerRow(dst)
            let copyWidth = min(sBPR, dBPR)
            if sBPR == dBPR {
                memcpy(dBase, sBase, copyWidth * height)
            } else {
                for r in 0..<height {
                    memcpy(dBase.advanced(by: r * dBPR), sBase.advanced(by: r * sBPR), copyWidth)
                }
            }
        }
        return dst
    }

    private func encoderFailed(_ error: VideoEncoderError) {
        DreamaLog.warning("rebuilding video encoder after: \(error)", category: "pipeline")
        rebuildEncoder()
    }

    /// A new session (its first frame is an IDR). Gives up after 3 rebuilds within 5 s.
    private func rebuildEncoder() {
        let now = HostClock.nowNs()
        let (giveUp, old): (Bool, VideoEncoder?) = lock.withLock {
            rebuildTimes = rebuildTimes.filter { now - $0 < 5_000_000_000 } + [now]
            stats.encoderRebuilds += 1
            let old = encoder
            encoder = nil
            return (rebuildTimes.count > 3, old)
        }
        old?.onOutput = nil
        old?.onFailure = nil
        DispatchQueue.global(qos: .userInitiated).async { old?.invalidate() }
        guard !giveUp else {
            fail(.encoder("video encoder keeps failing"))
            return
        }
        do {
            let (kbps, fps) = lock.withLock { (bitrateKbps, self.fps) }
            let fresh = try VideoEncoder(VideoEncoderConfiguration(
                width: configuration.width, height: configuration.height, fps: fps, bitrateKbps: kbps,
                codecs: [videoCodec], requireHardware: configuration.requireHardwareEncoder))
            attach(fresh)
            lock.withLock { encoder = fresh }
        } catch {
            fail(.encoder("\(error)"))
        }
    }

    private func fail(_ failure: StreamFailure) {
        let first: Bool = lock.withLock {
            defer { failed = true }
            return !failed && running
        }
        guard first else { return }
        DreamaLog.warning("stream failed: \(failure)", category: "pipeline")
        // off the capture / encoder thread: the handler stops the pipeline, which waits on those
        let handler = onFailure
        DispatchQueue.global(qos: .userInitiated).async { handler?(failure) }
    }

    // MARK: Encoded / depth / audio → output queue

    private func encoded(_ rawFrame: EncodedVideoFrame) {
        var frame = rawFrame
        frame.screenIndex = configuration.screenIndex
        let now = frame.encodedNs
        lock.withLock {
            stats.encodedFrames += 1
            if frame.isKeyframe {
                stats.keyframes += 1
                if configuration.idleKeyframeHeartbeatNs > 0, stats.screenStatic,
                   frame.hasParameterSets, !frame.data.isEmpty {
                    lastIdleIDR = frame.data
                }
            }
            stats.videoBytes += frame.data.count
            encodedWindow.add(1, at: now)
            encodeTimes.add(Double(frame.encodeNs) / 1e6, at: now)
            captureToEncoded.add(Double(now &- frame.captureNs) / 1e6, at: now)
        }
        outputQueue.async { [weak self] in
            guard let self else { return }
            for item in self.aligner.addVideo(frame, now: HostClock.nowNs()) { self.deliver(item) }
            self.rescheduleOutputTimer()
        }
    }

    private func depthDone(_ frame: DepthFrameOutput) {
        lock.withLock {
            stats.depthFrames += 1
            stats.depthBytes += frame.payload.count
            depthWindow.add(1, at: frame.doneNs)
        }
        outputQueue.async { [weak self] in
            guard let self else { return }
            if self.configuration.aligned, let model = self.lock.withLock({ self.depthStage })?.stats().modelMsMedian {
                // hold at most max(50 ms, 2 × inference median)
                self.aligner.timeoutNs = max(50_000_000, UInt64(2 * model * 1e6))
            }
            for item in self.aligner.addDepth(frame, now: HostClock.nowNs()) { self.deliver(item) }
            self.rescheduleOutputTimer()
        }
    }

    private func capturedAudio(_ audio: CapturedAudio) {
        guard lock.withLock({ running && !failed && !paused }), let encoder = audioEncoder else { return }
        guard var framer = audioFramer else { return }
        let frames = framer.push(audio.samples, frameCount: audio.frameCount, captureNs: audio.captureNs)
        audioFramer = framer
        var packets: [AudioPacketOutput] = []
        for frame in frames {
            do { packets += try encoder.encode(frame.samples, captureNs: frame.captureNs) } catch {
                DreamaLog.warning("\(error)", category: "audio")
            }
        }
        guard !packets.isEmpty else { return }
        lock.withLock {
            stats.audioPackets += packets.count
            stats.audioBytes += packets.reduce(0) { $0 + $1.data.count }
        }
        outputQueue.async { [weak self] in
            guard let self, let sink = self.sink else { return }
            if self.configuration.aligned {
                var due: [AudioPacketOutput] = []
                let now = HostClock.nowNs()
                for p in packets { due += self.audioDelay.add(p, now: now) }
                for p in due { sink.submitAudio(p) }
                self.rescheduleOutputTimer()
            } else {
                for p in packets { sink.submitAudio(p) }
            }
        }
    }

    /// On the output queue.
    private func deliver(_ item: FrameAligner.Output) {
        guard let sink else { return }
        switch item {
        case .video(let frame):
            if configuration.aligned { audioDelay.recordVideo(captureNs: frame.captureNs, releasedNs: HostClock.nowNs()) }
            sink.submitVideo(frame)
        case .depth(let depth):
            sink.submitDepth(depth)
        }
    }

    /// On the output queue: wake up for the next aligned-mode deadline (video timeout or audio).
    private func rescheduleOutputTimer() {
        guard configuration.aligned else { return }
        let deadlines = [aligner.nextDeadlineNs, audioDelay.nextDeadlineNs].compactMap { $0 }
        guard let next = deadlines.min() else {
            outputTimer?.cancel()
            outputTimer = nil
            return
        }
        if outputTimer == nil {
            let t = DispatchSource.makeTimerSource(flags: .strict, queue: outputQueue)
            t.setEventHandler { [weak self] in self?.outputTimerFired() }
            t.resume()
            outputTimer = t
        }
        let now = HostClock.nowNs()
        let delay = next > now ? next - now : 0
        outputTimer?.schedule(deadline: .now() + .nanoseconds(Int(delay)), leeway: .microseconds(200))
    }

    private func outputTimerFired() {
        let now = HostClock.nowNs()
        for item in aligner.poll(now: now) { deliver(item) }
        if let sink { for p in audioDelay.poll(now: now) { sink.submitAudio(p) } }
        lock.withLock { stats.alignedTimeouts = aligner.timeouts }
        rescheduleOutputTimer()
    }

    // MARK: Stats

    public func snapshot(now: UInt64 = HostClock.nowNs()) -> PipelineStats {
        let depth = lock.withLock { depthStage }?.stats(now: now)
        return lock.withLock {
            encodedWindow.trim(now: now)
            encodeTimes.trim(now: now)
            captureToEncoded.trim(now: now)
            depthWindow.trim(now: now)
            var s = stats
            s.bitrateKbps = bitrateKbps
            s.encodedFps = encodedWindow.rate(now: now)
            s.depthFps = depthWindow.rate(now: now)
            s.encodeMsMedian = encodeTimes.median()
            s.captureToEncodedMsMedian = captureToEncoded.median()
            s.depthLatencyMsMedian = depth?.latencyMsMedian
            s.modelMsMedian = depth?.modelMsMedian
            s.scaleMsMedian = depth?.scaleMsMedian
            s.depthActive = depthStage != nil
            return s
        }
    }
}
