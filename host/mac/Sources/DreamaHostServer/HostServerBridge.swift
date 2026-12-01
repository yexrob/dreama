import DreamaHostCore
import DreamaNet
import Foundation

/// Connects the host service (capture, encode, depth, input) to the network server
/// (`DreamaServer`, docs/specs/dreama-host-protocol.md): server callbacks become service calls,
/// the pipeline's media goes to the server, STATUS and Mac-side stops go back.
///
/// The PIN reaches only `service.pairingRequested` (the menu-bar prompt) and, for the headless
/// test bench only, `pairingObserver`. It is never logged.
public final class HostServerBridge: HostServerHandle, DreamaServerDelegate, MediaSink, @unchecked Sendable {
    public let server: DreamaServer
    private let service: HostService
    private let pairingObserver: ((String?) -> Void)?
    private let lock = NSLock()
    /// Name of the headset that most recently paired or asked to pair (the facade does not say
    /// which device sent START_STREAM).
    private var lastDeviceName: String?

    /// Creates, wires and starts the server. `pairingObserver` (test bench only) receives the PIN
    /// while a pairing is pending and nil when it ends; `downlinkLossPct` (test bench only) drops
    /// that share of the media datagrams the server sends.
    public static func start(service: HostService, port: UInt16, stateDirectory: URL, hostName: String,
                             advertise: Bool, pairingObserver: ((String?) -> Void)? = nil,
                             downlinkLossPct: Double = 0) throws -> HostServerBridge {
        try FileManager.default.createDirectory(at: stateDirectory, withIntermediateDirectories: true,
                                                attributes: [.posixPermissions: 0o700])
        var configuration = ServerConfiguration(hostName: hostName, hostVersion: DreamaHostVersion.string,
                                                hostCaps: service.hostCaps, stateDirectory: stateDirectory,
                                                controlPort: port, advertise: advertise)
        configuration.hostCapsProvider = { [weak service] in service?.hostCaps ?? 0 }
        configuration.hostMaxExtraScreensProvider = { [weak service] in service?.advertisedMaxExtraScreens ?? 0 }
        configuration.logger = DreamaLogBridge()
        if downlinkLossPct > 0 { configuration.linkConditioner = LinkConditioner(dropRate: downlinkLossPct / 100, seed: 11) }
        let server = try DreamaServer(configuration: configuration)
        let bridge = HostServerBridge(server: server, service: service, pairingObserver: pairingObserver)
        server.delegate = bridge
        service.onStatus = { [weak bridge] status in bridge?.server.updateStatus(HostServerBridge.snapshot(status)) }
        service.onStopRequest = { [weak bridge] reason, generation in
            // Only the stream that failed: a newer one may already have replaced it.
            bridge?.server.stopStream(reason: StopReason(rawValue: reason.rawValue), generation: generation)
        }
        service.onScreenStatus = { [weak bridge] update, generation in
            let state: ScreenState = update.available ? .active : .unavailable
            let reason = ScreenStatusReason(rawValue: update.reason.rawValue)
            bridge?.server.sendScreenStatus(ScreenStatus(screenIndex: update.screenIndex, state: state, reason: reason),
                                            generation: generation)
        }
        try server.start()
        server.updateStatus(snapshot(service.statusInfo()))
        DreamaLog.info("server listening on port \(server.controlPort), host fp \(server.hostFingerprintHex.prefix(16))",
                       category: "server")
        return bridge
    }

    init(server: DreamaServer, service: HostService, pairingObserver: ((String?) -> Void)?) {
        self.server = server
        self.service = service
        self.pairingObserver = pairingObserver
    }

    // MARK: HostServerHandle

    public var controlPort: UInt16 { server.controlPort }
    public var hostFingerprintHex: String { server.hostFingerprintHex }

    public func pairedDevices() -> [PairedDeviceInfo] {
        server.pairedDevices().map { PairedDeviceInfo(name: $0.name, fingerprintHex: $0.fingerprintHex, pairedAt: $0.pairedAt) }
    }

    public func removePairedDevice(fingerprintHex: String) {
        server.removePairedDevice(fingerprintHex: fingerprintHex)
        service.onChange?()
    }

    public func rejectPendingPairing() { server.rejectPendingPairing() }
    public func openPairing() { server.openPairing() }
    public func closePairing() { server.closePairing() }

    public func stop() {
        service.stopStream()
        server.stop()
        pairingObserver?(nil)
    }

    // MARK: MediaSink (pipeline output queue)

    public func submitVideo(_ frame: EncodedVideoFrame) {
        server.submitVideo(VideoFrameOut(screenIndex: frame.screenIndex, frameId: frame.frameId, captureTimeNs: frame.captureNs,
                                         isKeyframe: frame.isKeyframe, hasDepth: frame.hasDepth,
                                         hasParameterSets: frame.hasParameterSets, data: frame.data))
    }

    public func submitDepth(_ frame: DepthFrameOutput) {
        server.submitDepth(DepthFrameOut(frameId: frame.frameId, captureTimeNs: frame.captureNs,
                                         hostDelayUs: frame.hostDelayUs, payload: frame.payload))
    }

    public func submitAudio(_ packet: AudioPacketOutput) {
        server.submitAudio(AudioPacketOut(captureTimeNs: packet.captureNs, samples: packet.samples, data: packet.data))
    }

    public var sendBacklogNs: UInt64 { server.sendBacklogNs }

    // MARK: DreamaServerDelegate (server delegate queue)

    public func server(_ s: DreamaServer, pairingRequested r: PairingRequest) {
        lock.withLock { lastDeviceName = r.deviceName }
        service.pairingRequested(deviceName: r.deviceName, pin: r.pin, expiresAt: r.expiresAt)
        pairingObserver?(r.pin)
    }

    public func server(_ s: DreamaServer, pairingEnded outcome: PairingOutcome, device: PairedDevice?) {
        if let device { lock.withLock { lastDeviceName = device.name } }
        pairingObserver?(nil)
        service.pairingEnded()
        DreamaLog.info("pairing ended: \(outcome)", category: "pairing")
    }

    public func server(_ s: DreamaServer, pairingWindowChanged state: PairingWindowState) {
        service.pairingWindowChanged(HostService.PairingWindow(isOpen: state.isOpen, closesAt: state.closesAt))
    }

    public func server(_ s: DreamaServer, startStream req: StartStreamRequest, generation: UInt64,
                       respond: @escaping (Result<StreamSetup, StreamStartError>) -> Void) {
        let request = StreamStartRequest(videoCodecs: req.videoCodecs, audioCodecs: req.audioCodecs, flags: req.flags,
                                         maxWidth: Int(req.maxWidth), maxHeight: Int(req.maxHeight), fps: Int(req.fps),
                                         maxBitrateKbps: req.maxBitrateKbps, displayId: req.displayId,
                                         depthWidth: Int(req.depthWidth), depthHeight: Int(req.depthHeight),
                                         depthFps: Int(req.depthFps), depthKind: req.depthKind, depthCodec: req.depthCodec,
                                         extraScreens: Int(req.extraScreens), extraScreenFps: Int(req.extraScreenFps),
                                         extraScreenFlags: req.extraScreenFlags)
        service.startStream(request, generation: generation, deviceName: streamingDeviceName(), sink: self) { result in
            switch result {
            case .success(let setup): respond(.success(Self.setup(setup)))
            case .failure(let failure): respond(.failure(Self.startError(failure)))
            }
        }
    }

    public func server(_ s: DreamaServer, streamStopped reason: StopReason, generation: UInt64) {
        DreamaLog.info("stream \(generation) ended by server: reason \(reason.rawValue)", category: "server")
        // Only that stream (also lifts every held key and button): a superseded start reports its
        // stop while the stream that replaced it may already be running.
        service.stopStream(generation: generation)
    }

    public func server(_ s: DreamaServer, streamPaused paused: Bool) {
        service.setMediaPaused(paused)
    }

    public func server(_ s: DreamaServer, paramsChanged p: StreamParams) {
        service.applyParams(StreamParamsUpdate(maxBitrateKbps: p.maxBitrateKbps, fps: Int(p.fps),
                                               depthFps: Int(p.depthFps), flags: p.flags))
    }

    public func serverKeyframeRequested(_ s: DreamaServer) { service.keyframeRequested(screenIndex: 0) }

    public func server(_ s: DreamaServer, keyframeRequestedForScreen screenIndex: UInt8) {
        service.keyframeRequested(screenIndex: screenIndex)
    }

    public func server(_ s: DreamaServer, targetBitrateKbps kbps: UInt32) { service.setTargetBitrate(kbps) }

    public func server(_ s: DreamaServer, input e: DreamaProtocol.InputEvent) {
        service.handleInput(Self.input(e))
    }

    public func server(_ s: DreamaServer, screenStatusChanged status: ScreenStatus, generation: UInt64) {
        guard status.screenIndex > 0, status.state == .unavailable else { return }
        let reason = ScreenStatusUpdate.Reason(rawValue: status.reason.rawValue) ?? .decoderFailed
        service.dropSecondaryScreen(status.screenIndex, reason: reason, generation: generation, notifyClient: false)
    }

    public func server(_ s: DreamaServer, screenArrangeChanged arrange: ScreenArrange, generation: UInt64) {
        let directions = arrange.entries.map {
            ScreenDirection(screenIndex: $0.screenIndex, azCentiDeg: $0.azCentiDeg, elCentiDeg: $0.elCentiDeg)
        }
        service.updateScreenArrangement(directions, generation: generation)
    }

    // MARK: Mapping

    private func streamingDeviceName() -> String {
        if let name = lock.withLock({ lastDeviceName }), !name.isEmpty { return name }
        let devices = server.pairedDevices()
        if devices.count == 1 { return devices[0].name }
        return L10n.text(.deviceUnknown)
    }

    static func snapshot(_ s: HostStatusInfo) -> HostStatusSnapshot {
        HostStatusSnapshot(flags: s.flags, bitrateKbps: s.bitrateKbps, fps10: s.fps10, depthFps10: s.depthFps10,
                           encodeMs10: s.encodeMs10, depthMs10: s.depthMs10)
    }

    static func setup(_ s: StreamSetupInfo) -> StreamSetup {
        func u16(_ v: Int) -> UInt16 { UInt16(clamping: v) }
        func u32(_ v: Int) -> UInt32 { UInt32(clamping: v) }
        let extras = s.extraScreens.map {
            ExtraScreenInfo(screenIndex: $0.screenIndex, created: $0.created, videoCodec: $0.videoCodec,
                            fps: UInt8(clamping: $0.fps), width: u16($0.width), height: u16($0.height),
                            displayWidth: u32($0.displayWidth), displayHeight: u32($0.displayHeight))
        }
        return StreamSetup(videoCodec: s.videoCodec, audioCodec: s.audioCodec, width: u16(s.width), height: u16(s.height),
                           fps: u16(s.fps), initialBitrateKbps: s.initialBitrateKbps,
                           displayWidth: u32(s.displayWidth), displayHeight: u32(s.displayHeight),
                           audioSampleRate: u32(s.audioSampleRate), audioChannels: UInt8(clamping: s.audioChannels),
                           audioFrameSamples: u16(s.audioFrameSamples), depthWidth: u16(s.depthWidth),
                           depthHeight: u16(s.depthHeight), depthFps: u16(s.depthFps), depthKind: s.depthKind,
                           depthCodec: s.depthCodec, audioConfig: s.audioConfig, extraScreens: extras)
    }

    static func startError(_ f: StreamStartFailure) -> StreamStartError {
        switch f {
        case .screenCaptureNotPermitted: return .captureFailed
        case .encoderUnavailable: return .encodeFailed
        case .noCommonVideoCodec, .invalidRequest: return .unsupported
        }
    }

    static func input(_ e: DreamaProtocol.InputEvent) -> DreamaHostCore.InputEvent {
        switch e {
        case let .pointerMove(x, y): return .pointerMove(x: x, y: y)
        case let .pointerMoveRelative(dx, dy): return .pointerMoveRel(dx: dx, dy: dy)
        case let .pointerButton(button, down): return .button(button, down: down)
        case let .scroll(dx, dy): return .scroll(dx: dx, dy: dy)
        case let .key(vk, down, modifiers): return .key(vk: vk, down: down, modifiers: InputModifiers(rawValue: modifiers))
        case let .text(text): return .text(text)
        case let .modifiers(m): return .modifiers(InputModifiers(rawValue: m))
        case let .pointerMoveScreen(screen, x, y): return .pointerMoveScreen(screen: screen, x: x, y: y)
        }
    }
}

/// Server log lines into the host log (the server never passes keys, PINs or certificates; only
/// 16-hex fingerprints).
final class DreamaLogBridge: DreamaLogger, @unchecked Sendable {
    func log(_ level: DreamaLogLevel, _ category: String, _ message: @autoclosure () -> String) {
        switch level {
        case .debug: DreamaLog.debug(message(), category: category)
        case .info: DreamaLog.info(message(), category: category)
        case .warning: DreamaLog.warning(message(), category: category)
        case .error: DreamaLog.error(message(), category: category)
        }
    }
}
