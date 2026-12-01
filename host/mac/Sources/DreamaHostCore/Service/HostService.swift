import CoreGraphics
import CoreML
import CoreVideo
import Foundation

/// Host-side behaviour behind the network server: turns stream requests into a running
/// `StreamPipeline`, applies parameter changes, keyframe and bitrate requests, routes input, and
/// keeps the state the menu bar shows. Knows nothing about the wire protocol; a thin bridge
/// connects it to `DreamaServer`.
public final class HostService {
    public enum CaptureChoice: Sendable, Equatable {
        case screen
        /// Moving test content with a pretend display size.
        case synthetic(width: Int, height: Int)
    }

    public enum ModelChoice: Sendable, Equatable {
        case coreML(URL)
        /// Luminance "depth" with an optional fixed inference time (tests, benchmarks).
        case fake(delayMs: Double)
        case none
    }

    public struct Options: Sendable {
        public var capture: CaptureChoice = .screen
        public var model: ModelChoice = .coreML(CoreMLDepthModel.defaultModelURL)
        public var computeUnits: MLComputeUnits = .cpuAndNeuralEngine
        public var requireHardwareEncoder = true
        public var pixelFormat: OSType = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
        public var maxPendingDepth = 1
        /// Directory for recovery markers (virtual displays). Nil disables marker persistence.
        public var stateDirectory: URL? = nil
        /// Mac-reported upper bound on extra virtual displays advertised in HELLO_ACK.
        public var maxExtraScreensLimit: UInt8 = VirtualDisplayManager.defaultAdvertisedMaxExtraScreens
        /// How long to keep virtual displays alive after a disconnect so brief Wi-Fi drops reuse them
        /// without moving macOS windows back to the main screen (0 = destroy immediately).
        public var virtualDisplayGracePeriodSec: TimeInterval = 10.0
        /// Debounce window before applying `SCREEN_ARRANGE` via `CGConfigureDisplayOrigin` (default 300 ms).
        public var screenArrangeDebounceNs: UInt64 = 300_000_000
        public init() {}
    }

    public enum ModelState: Equatable, Sendable {
        case notLoaded
        case loading
        case ready(String)
        case missing
        case failed(String)
    }

    /// Summary of one active extra virtual screen shown in the menu bar.
    public struct ExtraScreenSummary: Equatable, Sendable {
        public var screenIndex: UInt8
        public var name: String
        public var width: Int
        public var height: Int
        public var fps: Int
        public var displayID: CGDirectDisplayID

        public init(screenIndex: UInt8, name: String, width: Int, height: Int, fps: Int, displayID: CGDirectDisplayID) {
            self.screenIndex = screenIndex; self.name = name; self.width = width; self.height = height
            self.fps = fps; self.displayID = displayID
        }
    }

    /// What the menu shows about the current stream.
    public struct StreamInfo: Equatable, Sendable {
        public var deviceName: String
        public var width: Int
        public var height: Int
        public var fps: Int
        public var videoCodec: VideoCodec
        public var depthRequested: Bool
        public var aligned: Bool
        public var extraScreens: [ExtraScreenSummary] = []
    }

    /// A pairing request waiting for the PIN to be entered on the headset. The PIN is only for
    /// the on-screen prompt: never log it.
    public struct PairingPrompt: Equatable, Sendable {
        public var deviceName: String
        public var pin: String
        public var expiresAt: Date
    }

    /// Whether the user has opened pairing on this Mac (「配对新头显…」) and until when.
    public struct PairingWindow: Equatable, Sendable {
        public var isOpen: Bool
        /// nil while open without a deadline (the test bench).
        public var closesAt: Date?
        public static let closed = PairingWindow(isOpen: false, closesAt: nil)
        public init(isOpen: Bool, closesAt: Date?) {
            self.isOpen = isOpen
            self.closesAt = closesAt
        }
    }

    public static let allowVirtualDisplaysKey = "allowVirtualDisplays"
    public static let secondaryIdleHeartbeatNs: UInt64 = 2_000_000_000

    public let options: Options
    public let videoCodecs: [VideoCodec]
    public let audioCodecs: [AudioCodec]
    public var hostCaps: UInt32 {
        let canMulti = allowVirtualDisplays && virtualDisplayManager.isAvailable
        return HostCapabilities.compute(videoCodecs: videoCodecs, audioCodecs: audioCodecs,
                                        multiScreen: canMulti, screenArrange: canMulti)
    }

    /// Advertised max extra screens for `HELLO_ACK` (`0` when disabled or unavailable).
    public var advertisedMaxExtraScreens: UInt8 {
        (allowVirtualDisplays && virtualDisplayManager.isAvailable) ? options.maxExtraScreensLimit : 0
    }

    /// UI refresh hook; called on an arbitrary queue.
    public var onChange: (() -> Void)?
    /// STATUS to send (at least once a second while streaming, and on changes).
    public var onStatus: ((HostStatusInfo) -> Void)?
    /// The service wants the stream of this generation ended (capture or encoder failure).
    public var onStopRequest: ((StreamStopReason, UInt64) -> Void)?
    /// Mid-session secondary screen status change (screen removed / failed).
    public var onScreenStatus: ((ScreenStatusUpdate, UInt64) -> Void)?

    private let lock = NSLock()
    private let injector: InputInjector
    private let virtualDisplayManager: VirtualDisplayManager
    private let defaults: UserDefaults
    private var allowVirtualDisplaysValue: Bool
    private var model: DepthModel?
    private var modelStateValue: ModelState = .notLoaded
    private var pipeline: StreamPipeline?
    private var secondaryPipelines: [UInt8: StreamPipeline] = [:]
    private var secondarySources: [UInt8: CaptureSource] = [:]
    private var screenDisplayMap: [UInt8: CGDirectDisplayID] = [:]
    private var totalTargetBitrateKbps: UInt32 = 20_000
    /// The server's generation of the running pipeline's stream.
    private var pipelineGeneration: UInt64?
    private var source: CaptureSource?
    private var streamInfoValue: StreamInfo?
    private var wantsInput = false
    private var mediaPaused = false
    private var depthPausedByClient = false
    private var audioMuted = false
    private var pairing: PairingPrompt?
    private var pairingWindowValue = PairingWindow.closed
    private var displayOverrideValue: CGDirectDisplayID?
    private var lastTrusted = false
    private var timer: DispatchSourceTimer?
    private let timerQueue = DispatchQueue(label: "dev.dreama.service.timer")
    private let startQueue = DispatchQueue(label: "dev.dreama.service.start", qos: .userInitiated)
    private static let startQueueKey = DispatchSpecificKey<Bool>()
    /// Serialized on `startQueue`: grace timer keeping virtual displays alive for brief disconnects.
    private var virtualDisplayGraceTimer: DispatchSourceTimer?
    /// Serialized on `startQueue`: 300 ms debounce timer coalescing rapid `SCREEN_ARRANGE` updates.
    private var screenArrangeTimer: DispatchSourceTimer?
    private var pendingScreenArrange: (directions: [ScreenDirection], generation: UInt64)?
    /// Serialized on `startQueue`: arrangement received before `generation`'s pipelines were ready,
    /// applied automatically once that generation starts.
    private var deferredScreenArrange: (directions: [ScreenDirection], generation: UInt64)?
    /// Serialized on `startQueue`: last applied arrangement for the active client so topology
    /// changes (display recreation / preset switch / reconnect) re-apply it when screens match.
    private var lastArrangeDeviceName: String?
    private var lastClientScreenArrange: [ScreenDirection]?
    /// Monotonic lease epoch advanced on every stream start/teardown on `startQueue`.
    private var virtualDisplayLeaseEpoch: UInt64 = 0
    /// Optional test/bench hook to customize primary capture source (e.g. slow-stop source in tests).
    public var primarySourceFactory: (() -> CaptureSource)?
    /// Optional test/bench hook to customize secondary capture sources (e.g. failing or synthetic sources).
    public var secondarySourceFactory: ((VirtualDisplaySlot) -> CaptureSource)?

    public init(options: Options = Options(), injector: InputInjector? = nil,
                virtualDisplayBackend: VirtualDisplayBackend? = nil,
                defaults: UserDefaults = .standard) {
        self.options = options
        self.injector = injector ?? CGEventInjector()
        self.defaults = defaults
        if defaults.object(forKey: Self.allowVirtualDisplaysKey) == nil {
            self.allowVirtualDisplaysValue = true
        } else {
            self.allowVirtualDisplaysValue = defaults.bool(forKey: Self.allowVirtualDisplaysKey)
        }
        let resolvedBackend: VirtualDisplayBackend
        if let virtualDisplayBackend {
            resolvedBackend = virtualDisplayBackend
        } else if case .synthetic = options.capture {
            resolvedBackend = SyntheticVirtualDisplayBackend()
        } else {
            resolvedBackend = CoreGraphicsVirtualDisplayBackend()
        }
        self.virtualDisplayManager = VirtualDisplayManager(backend: resolvedBackend, stateDirectory: options.stateDirectory)
        self.startQueue.setSpecific(key: Self.startQueueKey, value: true)
        self.videoCodecs = VideoEncoder.availableCodecs(requireHardware: options.requireHardwareEncoder)
        self.audioCodecs = AudioEncoder.availableCodecs()
        lastTrusted = AccessibilityPermission.isTrusted
        let t = DispatchSource.makeTimerSource(queue: timerQueue)
        t.schedule(deadline: .now() + 1, repeating: 1)
        t.setEventHandler { [weak self] in self?.tick() }
        t.resume()
        timer = t
        DreamaLog.info("host service: video \(videoCodecs.map(\.description)), audio \(audioCodecs.map(\.description)), "
                       + "virtualDisplays=\(virtualDisplayManager.isAvailable) allowed=\(allowVirtualDisplaysValue)",
                       category: "service")
    }

    deinit {
        timer?.cancel()
        virtualDisplayGraceTimer?.cancel()
        screenArrangeTimer?.cancel()
        virtualDisplayManager.destroyAllDisplays()
    }

    private func onStartQueueSync<T>(_ work: () -> T) -> T {
        if DispatchQueue.getSpecific(key: Self.startQueueKey) == true {
            return work()
        }
        return startQueue.sync(execute: work)
    }

    /// True when the macOS CGVirtualDisplay API (or synthetic backend) is available.
    public var virtualDisplaysAvailable: Bool { virtualDisplayManager.isAvailable }

    /// Settings toggle: 「允许头显创建虚拟屏幕」 (default true).
    /// Turning it off mid-session drops active secondary screens live via `SCREEN_STATUS` and
    /// immediately tears down all virtual displays (bypassing any disconnect grace period).
    public var allowVirtualDisplays: Bool {
        get { lock.withLock { allowVirtualDisplaysValue } }
        set {
            lock.withLock {
                allowVirtualDisplaysValue = newValue
                defaults.set(newValue, forKey: Self.allowVirtualDisplaysKey)
            }
            DreamaLog.info("depth3d: allowVirtualDisplays=\(newValue)", category: "service")
            if !newValue {
                startQueue.async { [weak self] in
                    self?.disableVirtualDisplaysLiveOnStartQueue()
                }
            }
            onChange?()
        }
    }

    /// Display IDs of Dreama's currently live virtual screens (filtered out of the primary display picker).
    public var activeVirtualDisplayIDs: Set<CGDirectDisplayID> {
        Set(virtualDisplayManager.activeDisplays.map(\.displayID))
    }

    // MARK: Model

    public var modelState: ModelState { lock.withLock { modelStateValue } }

    /// Loads the depth model in the background (compiles on first use). A stream that is already
    /// running gets depth as soon as the model is ready.
    public func loadModel() {
        lock.lock()
        guard modelStateValue == .notLoaded || { if case .failed = modelStateValue { return true }; return modelStateValue == .missing }() else {
            lock.unlock()
            return
        }
        modelStateValue = .loading
        lock.unlock()
        onChange?()
        let choice = options.model
        let units = options.computeUnits
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result: (DepthModel?, ModelState)
            switch choice {
            case .none:
                result = (nil, .missing)
            case .fake(let delayMs):
                let fake = FakeDepthModel(delay: delayMs / 1000)
                result = (fake, .ready(fake.name))
            case .coreML(let url):
                if !FileManager.default.fileExists(atPath: url.path) {
                    DreamaLog.warning("depth model not installed (run scripts/fetch-model.sh)", category: "model")
                    result = (nil, .missing)
                } else {
                    do {
                        let m = try CoreMLDepthModel(url: url, computeUnits: units)
                        DreamaLog.info("depth model ready: \(m.name) \(m.inputSize.width)x\(m.inputSize.height), "
                                       + "\(m.inputKind.rawValue) input, load \(String(format: "%.1f", m.loadSeconds)) s",
                                       category: "model")
                        result = (m, .ready(m.name))
                    } catch {
                        DreamaLog.error("depth model failed to load: \(error)", category: "model")
                        result = (nil, .failed("\(error)"))
                    }
                }
            }
            guard let self else { return }
            let pipeline: StreamPipeline? = self.lock.withLock {
                self.model = result.0
                self.modelStateValue = result.1
                return self.pipeline
            }
            if let m = result.0, let pipeline { pipeline.setModel(m) }
            self.onChange?()
            self.publishStatus()
        }
    }

    public var modelAvailable: Bool { lock.withLock { model != nil } }

    // MARK: Display

    public var displayOverride: CGDirectDisplayID? {
        get { lock.withLock { displayOverrideValue } }
        set {
            lock.withLock { displayOverrideValue = newValue }
            onChange?()
        }
    }

    /// The display a request streams: the request's display if online, else the menu's choice,
    /// else the main display.
    public func resolveDisplay(_ requested: UInt32) -> CGDirectDisplayID {
        if case .synthetic = options.capture { return requested == 0 ? CGMainDisplayID() : requested }
        if requested != 0, DisplayCatalog.online().contains(where: { $0.id == requested }) { return requested }
        return DisplayCatalog.resolve(displayOverride)
    }

    private func displaySize(_ id: CGDirectDisplayID) -> (width: Int, height: Int) {
        if case .synthetic(let w, let h) = options.capture { return (w, h) }
        return DisplayCatalog.pixelSize(of: id)
    }

    // MARK: Stream lifecycle

    public var streamInfo: StreamInfo? { lock.withLock { streamInfoValue } }
    public var isStreaming: Bool { lock.withLock { pipeline != nil } }

    /// Decides the stream setup, builds and starts the pipeline, and answers. Replaces a running
    /// stream (the server has already told the old headset). `generation` is the server's id of this
    /// stream: `stopStream(generation:)` with an older one leaves this stream running.
    public func startStream(_ request: StreamStartRequest, generation: UInt64 = 0, deviceName: String, sink: MediaSink,
                            respond: @escaping (Result<StreamSetupInfo, StreamStartFailure>) -> Void) {
        startQueue.async { [weak self] in
            guard let self else { return }
            respond(self.startStreamNow(request, generation: generation, deviceName: deviceName, sink: sink))
        }
    }

    func startStreamNow(_ request: StreamStartRequest, generation: UInt64 = 0, deviceName: String,
                        sink: MediaSink) -> Result<StreamSetupInfo, StreamStartFailure> {
        onStartQueueSync {
            startStreamOnStartQueue(request, generation: generation, deviceName: deviceName, sink: sink)
        }
    }

    private func startStreamOnStartQueue(_ request: StreamStartRequest, generation: UInt64, deviceName: String,
                                         sink: MediaSink) -> Result<StreamSetupInfo, StreamStartFailure> {
        cancelVirtualDisplayGraceTimerOnStartQueue()
        virtualDisplayLeaseEpoch &+= 1
        // Stop any previously running pipelines while keeping virtual displays alive so
        // `ensureDisplays` below can reuse matching displays (or diff them) without moving windows.
        stopRunningPipelinesOnStartQueue(generation: nil)
        guard request.maxWidth >= 16, request.maxHeight >= 16, request.fps > 0 else {
            scheduleGraceOrDestroyCurrentDisplaysOnStartQueue()
            return .failure(.invalidRequest("size or fps"))
        }
        if case .screen = options.capture, !ScreenCapturePermission.preflight() {
            scheduleGraceOrDestroyCurrentDisplaysOnStartQueue()
            return .failure(.screenCaptureNotPermitted)
        }
        let codecs = videoCodecs.filter { request.videoCodecs & $0.capabilityBit != 0 }
        guard !codecs.isEmpty else {
            scheduleGraceOrDestroyCurrentDisplaysOnStartQueue()
            return .failure(.noCommonVideoCodec)
        }
        let audio = audioCodecs.first { request.audioCodecs & $0.requestBit != 0 }

        let displayID = resolveDisplay(request.displayId)
        let display = displaySize(displayID)
        let size = StreamGeometry.fit(displayWidth: display.width, displayHeight: display.height,
                                      maxWidth: request.maxWidth, maxHeight: request.maxHeight)
        let fps = min(max(1, request.fps), 120)
        let primaryInitial = InitialBitrate.kbps(width: size.width, height: size.height, fps: fps, maxKbps: request.maxBitrateKbps)

        // Keep stored directional arrangement scoped to the same client across topology changes /
        // reconnects; clear it if a different headset connects.
        if let prevDevice = lastArrangeDeviceName, prevDevice != deviceName {
            lastArrangeDeviceName = nil
            lastClientScreenArrange = nil
            virtualDisplayManager.clearStoredArrangement()
        } else if lastArrangeDeviceName == deviceName, let stored = lastClientScreenArrange {
            virtualDisplayManager.setStoredArrangement(stored)
        }

        // Clamp requested extra screens to options.maxExtraScreensLimit (0 when disabled), then
        // ensure virtual displays reusing any matching live displays and diffing only additions/removals.
        let maxAllowedExtras = allowVirtualDisplays ? Int(options.maxExtraScreensLimit) : 0
        let requestedExtras = max(0, min(request.extraScreens, maxAllowedExtras))
        let extraPreset: VirtualDisplayPreset = request.wantsNormalExtraResolution ? .normal1080 : .hidpi1440
        let extraFps = request.extraScreenFps == 60 ? 60 : 30
        let createdSlots = virtualDisplayManager.ensureDisplays(
            count: requestedExtras,
            preset: extraPreset,
            relativeTo: displayID,
            onTerminated: { [weak self] screenIndex in
                self?.dropSecondaryScreen(screenIndex, reason: .displayRemoved, generation: generation, notifyClient: true)
            }
        )

        // When extra screens are active, size the initial aggregate bitrate so primary keeps its
        // target share (60 % up to 3 screens, 40 % beyond) up to maxBitrateKbps; AIMD adapts from there.
        let totalBitrate: UInt32
        if createdSlots.isEmpty {
            totalBitrate = primaryInitial
        } else {
            let primaryShare = BitrateAllocator.primaryShare(forTotalScreens: 1 + createdSlots.count)
            let expanded = UInt32((Double(primaryInitial) / primaryShare).rounded())
            let ceiling = request.maxBitrateKbps > 0 ? request.maxBitrateKbps : expanded
            totalBitrate = max(BitrateAllocator.minTotalKbps, min(ceiling, expanded))
        }

        // Tentative bitrate split (re-split below if any secondary encoder fails to start).
        var split = BitrateAllocator.allocate(totalKbps: totalBitrate, secondaryScreens: createdSlots.map(\.screenIndex))
        let primaryBitrate = split[0] ?? totalBitrate

        let modelInstalled: Bool = {
            switch options.model {
            case .none: return false
            case .fake: return true
            case .coreML(let url): return FileManager.default.fileExists(atPath: url.path)
            }
        }()
        var depth: DepthSettings?
        if request.wantsDepth, modelInstalled, request.depthWidth > 0, request.depthHeight > 0,
           request.depthWidth <= 2048, request.depthHeight <= 2048 {
            depth = DepthSettings(width: request.depthWidth, height: request.depthHeight, fps: request.depthFps,
                                  codec: DepthCodec(rawValue: request.depthCodec) ?? .deflateUp,
                                  // aligned mode: a frame queued behind a running inference would wait
                                  // about 2 × the inference time, past the hold timeout, and its video
                                  // would go without it; only start depth when the model is idle
                                  maxPending: request.aligned ? 0 : options.maxPendingDepth)
        }
        let config = StreamConfiguration(screenIndex: 0, displayID: displayID, width: size.width, height: size.height, fps: fps,
                                         pixelFormat: options.pixelFormat, videoCodecs: codecs, bitrateKbps: primaryBitrate,
                                         requireHardwareEncoder: options.requireHardwareEncoder, depth: depth,
                                         aligned: request.aligned, audioCodec: audio)
        let source: CaptureSource
        if let customPrimary = primarySourceFactory {
            source = customPrimary()
        } else {
            switch options.capture {
            case .screen: source = ScreenCaptureSource()
            case .synthetic(let w, let h): source = SyntheticCaptureSource(displayWidth: w, displayHeight: h)
            }
        }
        let pipeline: StreamPipeline
        do {
            pipeline = try StreamPipeline(configuration: config, source: source, model: lock.withLock { model }, sink: sink)
        } catch {
            virtualDisplayManager.destroyAllDisplays()
            return .failure(.encoderUnavailable("\(error)"))
        }
        pipeline.onFailure = { [weak self] failure in
            guard let self else { return }
            let reason: StreamStopReason
            switch failure {
            case .capture: reason = .captureFailed
            case .encoder: reason = .encoderFailed
            }
            self.stopStream(generation: generation)
            self.onStopRequest?(reason, generation)
        }

        // Build secondary pipelines (HEVC preferred, no depth, no audio, 2 s idle keyframe heartbeat).
        // If any secondary encoder cannot be created (e.g. Apple Silicon session limit), drop that screen
        // cleanly and report created=false in STREAM_STARTED without affecting primary or other secondaries.
        let secondaryCodecs: [VideoCodec] = codecs.contains(.hevc) ? [.hevc] : codecs
        var secPipelines: [UInt8: StreamPipeline] = [:]
        var secSources: [UInt8: CaptureSource] = [:]
        var extraSetupInfos: [ExtraScreenSetupInfo] = []
        var extraSummaries: [ExtraScreenSummary] = []
        var displayMap: [UInt8: CGDirectDisplayID] = [0: displayID]

        let slotByIndex = Dictionary(uniqueKeysWithValues: createdSlots.map { ($0.screenIndex, $0) })
        if requestedExtras > 0 {
            var stoppedDueToFailure = false
            for idx in 1...UInt8(requestedExtras) {
                if stoppedDueToFailure {
                    if slotByIndex[idx] != nil {
                        virtualDisplayManager.destroyDisplay(screenIndex: idx)
                    }
                    extraSetupInfos.append(ExtraScreenSetupInfo(screenIndex: idx, created: false, videoCodec: 0, fps: 0))
                    continue
                }
                guard let slot = slotByIndex[idx] else {
                    stoppedDueToFailure = true
                    extraSetupInfos.append(ExtraScreenSetupInfo(screenIndex: idx, created: false, videoCodec: 0, fps: 0))
                    continue
                }
                let secBitrate = split[idx] ?? BitrateAllocator.minSecondaryKbps
                let secConfig = StreamConfiguration(
                    screenIndex: idx,
                    displayID: slot.displayID,
                    width: slot.pixelWidth,
                    height: slot.pixelHeight,
                    fps: extraFps,
                    pixelFormat: options.pixelFormat,
                    videoCodecs: secondaryCodecs,
                    bitrateKbps: secBitrate,
                    requireHardwareEncoder: options.requireHardwareEncoder,
                    depth: nil,
                    aligned: false,
                    audioCodec: nil,
                    idleKeyframeHeartbeatNs: Self.secondaryIdleHeartbeatNs
                )
                let secSource: CaptureSource
                if let customFactory = secondarySourceFactory {
                    secSource = customFactory(slot)
                } else {
                    switch options.capture {
                    case .screen: secSource = ScreenCaptureSource()
                    case .synthetic: secSource = SyntheticCaptureSource(displayWidth: slot.pixelWidth, displayHeight: slot.pixelHeight)
                    }
                }
                do {
                    let secPipe = try StreamPipeline(configuration: secConfig, source: secSource, model: nil, sink: sink)
                    secPipe.onFailure = { [weak self] failure in
                        let reason: ScreenStatusUpdate.Reason
                        switch failure {
                        case .capture: reason = .captureFailed
                        case .encoder: reason = .encodeFailed
                        }
                        self?.dropSecondaryScreen(idx, reason: reason, generation: generation)
                    }
                    secPipelines[idx] = secPipe
                    secSources[idx] = secSource
                    displayMap[idx] = slot.displayID
                    extraSetupInfos.append(ExtraScreenSetupInfo(
                        screenIndex: idx, created: true, videoCodec: secPipe.videoCodec.rawValue, fps: extraFps,
                        width: slot.pixelWidth, height: slot.pixelHeight,
                        displayWidth: slot.pixelWidth, displayHeight: slot.pixelHeight
                    ))
                    extraSummaries.append(ExtraScreenSummary(
                        screenIndex: idx, name: slot.name, width: slot.pixelWidth, height: slot.pixelHeight,
                        fps: extraFps, displayID: slot.displayID
                    ))
                } catch {
                    DreamaLog.warning("depth3d: secondary screen \(idx) encoder unavailable (\(error)); stopping at \(secPipelines.count)/\(requestedExtras)",
                                      category: "service")
                    virtualDisplayManager.destroyDisplay(screenIndex: idx)
                    stoppedDueToFailure = true
                    extraSetupInfos.append(ExtraScreenSetupInfo(screenIndex: idx, created: false, videoCodec: 0, fps: 0))
                }
            }
        }

        // Re-split bitrate across the actually active screens if any secondary failed to start.
        let activeSecIndices = secPipelines.keys.sorted()
        let effectiveTotalBitrate: UInt32
        if activeSecIndices.isEmpty {
            effectiveTotalBitrate = primaryInitial
        } else {
            let share = BitrateAllocator.primaryShare(forTotalScreens: 1 + activeSecIndices.count)
            let expanded = UInt32((Double(primaryInitial) / share).rounded())
            let ceiling = request.maxBitrateKbps > 0 ? request.maxBitrateKbps : expanded
            effectiveTotalBitrate = max(BitrateAllocator.minTotalKbps, min(ceiling, expanded))
        }
        split = BitrateAllocator.allocate(totalKbps: effectiveTotalBitrate, secondaryScreens: activeSecIndices)
        pipeline.setBitrate(kbps: split[0] ?? effectiveTotalBitrate)
        for idx in activeSecIndices {
            secPipelines[idx]?.setBitrate(kbps: split[idx] ?? BitrateAllocator.minSecondaryKbps)
        }

        let info = StreamInfo(deviceName: deviceName, width: size.width, height: size.height, fps: fps,
                              videoCodec: pipeline.videoCodec, depthRequested: depth != nil, aligned: request.aligned,
                              extraScreens: extraSummaries)
        lock.withLock {
            self.pipeline = pipeline
            self.secondaryPipelines = secPipelines
            self.secondarySources = secSources
            self.screenDisplayMap = displayMap
            self.totalTargetBitrateKbps = effectiveTotalBitrate
            self.pipelineGeneration = generation
            self.source = source
            self.streamInfoValue = info
            self.wantsInput = request.wantsInput
            self.mediaPaused = false
            self.depthPausedByClient = false
            self.audioMuted = false
        }
        injector.setScreenDisplays(displayMap)
        pipeline.start()
        for idx in activeSecIndices {
            secPipelines[idx]?.start()
        }
        // Apply any SCREEN_ARRANGE that arrived before this generation's pipelines were ready.
        if let deferred = deferredScreenArrange {
            if deferred.generation == generation {
                deferredScreenArrange = nil
                if !activeSecIndices.isEmpty {
                    lastArrangeDeviceName = deviceName
                    lastClientScreenArrange = deferred.directions.isEmpty ? nil : deferred.directions
                    _ = virtualDisplayManager.rearrangeDisplays(directions: deferred.directions, relativeTo: displayID)
                }
            } else if deferred.generation < generation {
                deferredScreenArrange = nil
            }
        }
        if model == nil, depth != nil { loadModel() }
        DreamaLog.info("depth3d: stream started: \(size.width)x\(size.height)@\(fps) \(pipeline.videoCodec) \(effectiveTotalBitrate) kbps, "
                       + "extraScreens=\(activeSecIndices.count)/\(requestedExtras)@\(extraFps)fps, "
                       + "depth \(depth.map { "\($0.width)x\($0.height)" } ?? "off"), "
                       + "audio \(audio?.description ?? "off"), aligned \(request.aligned)", category: "service")
        onChange?()
        publishStatus()

        let encoder = pipeline.audioEncoder
        return .success(StreamSetupInfo(
            videoCodec: pipeline.videoCodec.rawValue, audioCodec: audio?.rawValue ?? 0,
            width: size.width, height: size.height, fps: fps, initialBitrateKbps: effectiveTotalBitrate,
            displayWidth: display.width, displayHeight: display.height,
            audioSampleRate: encoder?.sampleRate ?? 48_000, audioChannels: encoder?.channels ?? 2,
            audioFrameSamples: encoder?.frameSamples ?? 0,
            depthWidth: depth?.width ?? 0, depthHeight: depth?.height ?? 0, depthFps: depth?.fps ?? 0,
            depthKind: DepthKind.rawRelative.rawValue, depthCodec: depth?.codec.rawValue ?? 0,
            audioConfig: encoder?.decoderConfig ?? Data(),
            extraScreens: extraSetupInfos))
    }

    /// Stops a single secondary screen mid-session without disturbing primary streaming, destroys its
    /// virtual display, re-splits bitrate across remaining screens, and (when `notifyClient` is true)
    /// notifies the headset via `SCREEN_STATUS`. Serialized on `startQueue`.
    public func dropSecondaryScreen(_ screenIndex: UInt8, reason: ScreenStatusUpdate.Reason,
                                    generation: UInt64, notifyClient: Bool = true) {
        startQueue.async { [weak self] in
            self?.dropSecondaryScreenOnStartQueue(screenIndex, reason: reason, generation: generation,
                                                  notifyClient: notifyClient)
        }
    }

    private func dropSecondaryScreenOnStartQueue(_ screenIndex: UInt8, reason: ScreenStatusUpdate.Reason,
                                                 generation: UInt64, notifyClient: Bool) {
        let removed: (StreamPipeline, CGDirectDisplayID?, [UInt8: StreamPipeline], StreamPipeline?, UInt32, [UInt8: CGDirectDisplayID])? = lock.withLock {
            guard pipelineGeneration == generation, let sec = secondaryPipelines.removeValue(forKey: screenIndex) else {
                return nil
            }
            secondarySources.removeValue(forKey: screenIndex)
            let removedDisplayID = screenDisplayMap.removeValue(forKey: screenIndex)
            if var info = streamInfoValue {
                info.extraScreens.removeAll { $0.screenIndex == screenIndex }
                streamInfoValue = info
            }
            return (sec, removedDisplayID, secondaryPipelines, pipeline, totalTargetBitrateKbps, screenDisplayMap)
        }
        guard let (sec, removedDisplayID, remainingSecs, primary, totalKbps, displayMap) = removed else { return }
        sec.onFailure = nil
        sec.stop()
        virtualDisplayManager.destroyDisplay(screenIndex: screenIndex, expectedDisplayID: removedDisplayID)
        injector.setScreenDisplays(displayMap)
        // Re-split bitrate across remaining active screens.
        let split = BitrateAllocator.allocate(totalKbps: totalKbps, secondaryScreens: remainingSecs.keys.sorted())
        primary?.setBitrate(kbps: split[0] ?? totalKbps)
        for (idx, p) in remainingSecs {
            p.setBitrate(kbps: split[idx] ?? BitrateAllocator.minSecondaryKbps)
        }
        DreamaLog.warning("depth3d: dropped secondary screen \(screenIndex) mid-session (reason=\(reason.rawValue), notifyClient=\(notifyClient))",
                          category: "service")
        if notifyClient {
            onScreenStatus?(ScreenStatusUpdate(screenIndex: screenIndex, available: false, reason: reason), generation)
        }
        onChange?()
    }

    private func disableVirtualDisplaysLiveOnStartQueue() {
        cancelVirtualDisplayGraceTimerOnStartQueue()
        virtualDisplayLeaseEpoch &+= 1
        let (gen, activeIndices): (UInt64?, [UInt8]) = lock.withLock {
            (pipelineGeneration, secondaryPipelines.keys.sorted())
        }
        if let gen, !activeIndices.isEmpty {
            for idx in activeIndices {
                dropSecondaryScreenOnStartQueue(idx, reason: .optionDisabled, generation: gen, notifyClient: true)
            }
        }
        // Destroy any remaining virtual displays immediately (e.g. displays held in disconnect grace period).
        if !virtualDisplayManager.activeDisplays.isEmpty {
            virtualDisplayManager.destroyAllDisplays()
            onChange?()
        }
    }

    private func cancelVirtualDisplayGraceTimerOnStartQueue() {
        virtualDisplayGraceTimer?.cancel()
        virtualDisplayGraceTimer = nil
    }

    private func scheduleVirtualDisplayGraceTimerOnStartQueue(displayIDs: Set<CGDirectDisplayID>) {
        cancelVirtualDisplayGraceTimerOnStartQueue()
        guard !displayIDs.isEmpty else { return }
        let graceSec = options.virtualDisplayGracePeriodSec
        guard graceSec > 0 else {
            virtualDisplayManager.destroyDisplays(matching: displayIDs)
            return
        }
        virtualDisplayLeaseEpoch &+= 1
        let epoch = virtualDisplayLeaseEpoch
        let t = DispatchSource.makeTimerSource(queue: startQueue)
        t.schedule(deadline: .now() + graceSec)
        t.setEventHandler { [weak self] in
            guard let self else { return }
            self.virtualDisplayGraceTimer?.cancel()
            self.virtualDisplayGraceTimer = nil
            guard self.virtualDisplayLeaseEpoch == epoch, !self.isStreaming else { return }
            self.virtualDisplayManager.destroyDisplays(matching: displayIDs)
            DreamaLog.info("depth3d: virtual display grace period elapsed; destroyed displays", category: "service")
            self.onChange?()
        }
        virtualDisplayGraceTimer = t
        t.resume()
        DreamaLog.info("depth3d: keeping \(displayIDs.count) virtual display(s) for \(String(format: "%.1f", graceSec))s grace period",
                       category: "service")
    }

    private func scheduleGraceOrDestroyCurrentDisplaysOnStartQueue() {
        let ids = Set(virtualDisplayManager.activeDisplays.map(\.displayID))
        if !ids.isEmpty {
            scheduleVirtualDisplayGraceTimerOnStartQueue(displayIDs: ids)
        }
    }

    /// Schedules a debounced (300 ms default) macOS display arrangement update matching headset
    /// VR directions (`SCREEN_ARRANGE`, v1.2). Rapid updates within the debounce window coalesce so
    /// `CGConfigureDisplayOrigin` runs once with the latest geometry. Serialized on `startQueue`.
    public func updateScreenArrangement(_ directions: [ScreenDirection], generation: UInt64) {
        startQueue.async { [weak self] in
            self?.scheduleScreenArrangeOnStartQueue(directions: directions, generation: generation)
        }
    }

    private func cancelScreenArrangeTimerOnStartQueue() {
        screenArrangeTimer?.cancel()
        screenArrangeTimer = nil
        pendingScreenArrange = nil
    }

    private func scheduleScreenArrangeOnStartQueue(directions: [ScreenDirection], generation: UInt64) {
        let state: (running: Bool, currentGen: UInt64?, hasSecondaries: Bool) = lock.withLock {
            (pipeline != nil, pipelineGeneration, !secondaryPipelines.isEmpty)
        }
        if state.running, state.currentGen == generation {
            guard state.hasSecondaries else { return }

            pendingScreenArrange = (directions: directions, generation: generation)
            screenArrangeTimer?.cancel()
            screenArrangeTimer = nil

            let debounceNs = options.screenArrangeDebounceNs
            if debounceNs == 0 {
                applyPendingScreenArrangeOnStartQueue()
                return
            }
            let t = DispatchSource.makeTimerSource(queue: startQueue)
            t.schedule(deadline: .now() + .nanoseconds(Int(min(debounceNs, UInt64(Int.max)))))
            t.setEventHandler { [weak self] in
                self?.applyPendingScreenArrangeOnStartQueue()
            }
            screenArrangeTimer = t
            t.resume()
            return
        }

        // Ignore strictly older generations once a newer stream is already running.
        if state.running, let currentGen = state.currentGen, generation < currentGen {
            return
        }

        // Generation mismatch (pipelines for `generation` not ready yet): retain the latest
        // arrangement and apply it once `generation` finishes starting.
        if let existing = deferredScreenArrange, generation < existing.generation {
            return
        }
        deferredScreenArrange = (directions: directions, generation: generation)
    }

    private func applyPendingScreenArrangeOnStartQueue() {
        screenArrangeTimer?.cancel()
        screenArrangeTimer = nil
        guard let pending = pendingScreenArrange else { return }
        pendingScreenArrange = nil

        let active: (mainID: CGDirectDisplayID, deviceName: String)? = lock.withLock {
            guard pipeline != nil, pipelineGeneration == pending.generation, !secondaryPipelines.isEmpty else {
                return nil
            }
            return (screenDisplayMap[0] ?? CGMainDisplayID(), streamInfoValue?.deviceName ?? "")
        }
        guard let active else { return }
        lastArrangeDeviceName = active.deviceName
        lastClientScreenArrange = pending.directions.isEmpty ? nil : pending.directions
        _ = virtualDisplayManager.rearrangeDisplays(directions: pending.directions, relativeTo: active.mainID)
    }

    /// Stops currently running pipelines (serialized on `startQueue`) and returns the secondary virtual
    /// display IDs owned by the stopped stream, or `nil` if no matching stream was running.
    @discardableResult
    private func stopRunningPipelinesOnStartQueue(generation: UInt64?) -> Set<CGDirectDisplayID>? {
        let stopped: (StreamPipeline, [StreamPipeline], Set<CGDirectDisplayID>)? = lock.withLock {
            if let generation, generation != pipelineGeneration { return nil }
            guard let primary = self.pipeline else { return nil }
            let secs = Array(self.secondaryPipelines.values)
            let ownedDisplays = Set(self.screenDisplayMap.filter { $0.key > 0 }.values)
            self.pipeline = nil
            self.secondaryPipelines.removeAll()
            self.secondarySources.removeAll()
            self.screenDisplayMap.removeAll()
            self.pipelineGeneration = nil
            self.source = nil
            self.streamInfoValue = nil
            self.wantsInput = false
            return (primary, secs, ownedDisplays)
        }
        guard let (pipeline, secPipelines, ownedDisplays) = stopped else {
            if let generation { DreamaLog.debug("stop of stream \(generation) ignored: not running", category: "service") }
            return nil
        }
        cancelScreenArrangeTimerOnStartQueue()
        // lift held keys and buttons first: stopping the pipelines can take a while
        injector.releaseAll()
        for sec in secPipelines {
            sec.onFailure = nil
            sec.stop()
        }
        pipeline.onFailure = nil
        pipeline.stop()
        return ownedDisplays
    }

    /// Stops the current stream (server reported it stopped, or the service ended it) and releases
    /// held input. Serialized on `startQueue` so a superseded stop can never tear down a newer
    /// stream's virtual displays or recovery marker.
    ///
    /// - With a `generation`: stops only that generation and keeps its virtual displays alive for
    ///   `options.virtualDisplayGracePeriodSec` (default 10 s) so a quick reconnect reuses them.
    /// - Without a `generation` (user stop / app quit / server shutdown): stops any running stream
    ///   and destroys all virtual displays immediately.
    public func stopStream(generation: UInt64? = nil, destroyVirtualDisplaysImmediately: Bool? = nil) {
        onStartQueueSync {
            let immediateDestroy = destroyVirtualDisplaysImmediately ?? (generation == nil)
            if generation == nil {
                deferredScreenArrange = nil
                lastArrangeDeviceName = nil
                lastClientScreenArrange = nil
                virtualDisplayManager.clearStoredArrangement()
            } else if deferredScreenArrange?.generation == generation {
                deferredScreenArrange = nil
            }
            let ownedDisplays = stopRunningPipelinesOnStartQueue(generation: generation)
            if immediateDestroy {
                if generation == nil {
                    // Explicit host stop / quit: tear down everything including grace-period displays.
                    cancelVirtualDisplayGraceTimerOnStartQueue()
                    virtualDisplayLeaseEpoch &+= 1
                    virtualDisplayManager.destroyAllDisplays()
                } else if let ownedDisplays {
                    cancelVirtualDisplayGraceTimerOnStartQueue()
                    virtualDisplayLeaseEpoch &+= 1
                    virtualDisplayManager.destroyDisplays(matching: ownedDisplays)
                }
            } else if let ownedDisplays {
                scheduleVirtualDisplayGraceTimerOnStartQueue(displayIDs: ownedDisplays)
            }
            if ownedDisplays != nil || (generation == nil && immediateDestroy) {
                DreamaLog.info("depth3d: stream stopped", category: "service")
                onChange?()
            }
        }
    }

    /// Media heartbeat lost / regained.
    public func setMediaPaused(_ paused: Bool) {
        let (pipeline, secs): (StreamPipeline?, [StreamPipeline]) = lock.withLock {
            mediaPaused = paused
            return (self.pipeline, Array(self.secondaryPipelines.values))
        }
        pipeline?.setPaused(paused)
        for s in secs { s.setPaused(paused) }
        if paused { injector.releaseAll() }
        onChange?()
    }

    public func applyParams(_ params: StreamParamsUpdate) {
        let (pipeline, secs, currentTotal): (StreamPipeline?, [UInt8: StreamPipeline], UInt32) = lock.withLock {
            depthPausedByClient = params.depthPaused
            audioMuted = params.audioMuted
            return (self.pipeline, self.secondaryPipelines, self.totalTargetBitrateKbps)
        }
        guard let pipeline else { return }
        if params.fps > 0 { pipeline.setFrameRate(params.fps) }
        if params.depthFps > 0 { pipeline.setDepthFps(params.depthFps) }
        if params.maxBitrateKbps > 0, currentTotal > params.maxBitrateKbps {
            applyTotalBitrate(max(BitrateAllocator.minTotalKbps, params.maxBitrateKbps))
        }
        _ = secs
        pipeline.setDepthPaused(params.depthPaused)
        publishStatus()
    }

    public func keyframeRequested(screenIndex: UInt8 = 0) {
        let target: StreamPipeline? = lock.withLock {
            screenIndex == 0 ? pipeline : secondaryPipelines[screenIndex]
        }
        target?.requestKeyframe()
    }

    public func setTargetBitrate(_ kbps: UInt32) {
        applyTotalBitrate(kbps)
    }

    private func applyTotalBitrate(_ totalKbps: UInt32) {
        let (primary, secs): (StreamPipeline?, [UInt8: StreamPipeline]) = lock.withLock {
            totalTargetBitrateKbps = max(BitrateAllocator.minTotalKbps, totalKbps)
            return (pipeline, secondaryPipelines)
        }
        let split = BitrateAllocator.allocate(totalKbps: totalKbps, secondaryScreens: secs.keys.sorted())
        primary?.setBitrate(kbps: split[0] ?? totalKbps)
        for (idx, p) in secs {
            p.setBitrate(kbps: split[idx] ?? BitrateAllocator.minSecondaryKbps)
        }
    }

    /// Snapshot of a secondary screen's pipeline stats (for tests and diagnostics).
    public func secondaryPipelineSnapshot(screenIndex: UInt8) -> PipelineStats? {
        lock.withLock { secondaryPipelines[screenIndex] }?.snapshot()
    }

    /// Input from the headset: only while streaming to a client that asked to send input, and
    /// only with Accessibility permission (the injector drops it otherwise).
    public func handleInput(_ event: InputEvent) {
        guard lock.withLock({ pipeline != nil && wantsInput && !mediaPaused }) else { return }
        injector.handle(event)
    }

    /// Disconnect of the streaming client: lift everything held.
    public func releaseInput() { injector.releaseAll() }

    public func pipelineSnapshot() -> PipelineStats? { lock.withLock { pipeline }?.snapshot() }

    // MARK: Pairing UI

    public var pairingPrompt: PairingPrompt? { lock.withLock { pairing } }

    public func pairingRequested(deviceName: String, pin: String, expiresAt: Date) {
        lock.withLock { pairing = PairingPrompt(deviceName: deviceName, pin: pin, expiresAt: expiresAt) }
        DreamaLog.info("pairing requested by \(deviceName)", category: "pairing")
        onChange?()
    }

    public func pairingEnded() {
        lock.withLock { pairing = nil }
        onChange?()
    }

    public var pairingWindow: PairingWindow { lock.withLock { pairingWindowValue } }

    /// The server opened or closed pairing (user action, expiry, or a successful pairing).
    public func pairingWindowChanged(_ window: PairingWindow) {
        lock.withLock { pairingWindowValue = window }
        DreamaLog.info("pairing \(window.isOpen ? "open" : "closed")", category: "pairing")
        onChange?()
    }

    /// Time left as "m:ss" (rounded up, so the display reaches 0:00 only at the deadline).
    public static func timeLeft(until deadline: Date, now: Date = Date()) -> String {
        let seconds = max(0, Int(deadline.timeIntervalSince(now).rounded(.up)))
        return String(format: "%d:%02d", seconds / 60, seconds % 60)
    }

    // MARK: Status

    public func statusInfo() -> HostStatusInfo {
        let (pipeline, hasModel) = lock.withLock { (self.pipeline, self.model != nil) }
        let s = pipeline?.snapshot()
        var flags: UInt16 = 0
        if case .synthetic = options.capture { flags |= HostStatusInfo.screenRecording }
        else if ScreenCapturePermission.preflight() { flags |= HostStatusInfo.screenRecording }
        if AccessibilityPermission.isTrusted { flags |= HostStatusInfo.accessibility }
        if hasModel { flags |= HostStatusInfo.depthModel }
        if s?.depthPaused == true { flags |= HostStatusInfo.depthPaused }
        if s?.screenStatic == true { flags |= HostStatusInfo.screenStatic }
        return HostStatusInfo(flags: flags, bitrateKbps: s?.bitrateKbps ?? 0,
                              fps10: HostStatusInfo.tenths(s?.encodedFps), depthFps10: HostStatusInfo.tenths(s?.depthFps),
                              encodeMs10: HostStatusInfo.tenths(s?.encodeMsMedian),
                              depthMs10: HostStatusInfo.tenths(s?.depthLatencyMsMedian))
    }

    private func publishStatus() {
        guard isStreaming else { return }
        onStatus?(statusInfo())
    }

    private func tick() {
        let trusted = AccessibilityPermission.isTrusted
        let changed: Bool = lock.withLock {
            defer { lastTrusted = trusted }
            return trusted != lastTrusted
        }
        if changed {
            DreamaLog.info("accessibility permission \(trusted ? "granted" : "not granted")", category: "service")
            onChange?()
        }
        if let prompt = pairingPrompt, prompt.expiresAt < Date() { pairingEnded() }
        // The countdown in the menu and the waiting panel.
        if pairingWindow.closesAt != nil, !changed { onChange?() }
        publishStatus()
    }
}
