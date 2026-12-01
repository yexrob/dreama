@_exported import DreamaProtocol
import Foundation

/// Configuration of a `DreamaServer`.
public struct ServerConfiguration {
    public var controlPort: UInt16 = DreamaConstants.defaultControlPort
    public var hostName: String
    public var hostVersion: String
    public var hostCaps: UInt32
    /// Optional dynamic capability provider (evaluated on every HELLO so runtime toggles take effect).
    public var hostCapsProvider: (@Sendable () -> UInt32)?
    /// Mac-reported max extra virtual screens advertised in `HELLO_ACK` (`0` = no fixed Mac-side cap).
    public var maxExtraScreens: UInt8 = 0
    /// Optional dynamic provider for `maxExtraScreens` (evaluated on every HELLO).
    public var hostMaxExtraScreensProvider: (@Sendable () -> UInt8)?
    public var stateDirectory: URL
    public var advertise: Bool = true

    // Additions beyond the facade contract (all optional):
    /// Media UDP port; 0 = ephemeral (recommended).
    public var mediaPort: UInt16 = 0
    public var logger: DreamaLogger = NullLogger.shared
    /// Clock of capture time stamps (CLOCK_UPTIME_RAW in production).
    public var clock: MonotonicClock = UptimeRawClock.shared
    /// Test hook: impairs outgoing media datagrams.
    public var linkConditioner: LinkConditioner?
    /// Randomness for PINs and pairing nonces (tests inject a deterministic source).
    public var random: RandomSource = SecureRandomSource.shared
    /// Connection limits, timeouts and pairing limits (tests shorten them).
    public var limits = ServerLimits()

    public init(hostName: String, hostVersion: String, hostCaps: UInt32, stateDirectory: URL,
                controlPort: UInt16 = DreamaConstants.defaultControlPort, advertise: Bool = true) {
        self.hostName = hostName; self.hostVersion = hostVersion; self.hostCaps = hostCaps
        self.stateDirectory = stateDirectory; self.controlPort = controlPort; self.advertise = advertise
    }
}

/// Connection limits and timeouts of a `DreamaServer` (defaults from the spec).
public struct ServerLimits: Sendable {
    public var tlsHandshakeTimeoutNs = DreamaConstants.tlsHandshakeTimeoutNs
    public var helloTimeoutNs = DreamaConstants.helloTimeoutNs
    public var controlIdleTimeoutNs = DreamaConstants.controlIdleTimeoutNs
    /// Control connections of paired headsets; one more is refused with BYE(5).
    public var maxPairedConnections = DreamaConstants.maxControlConnections
    /// Connections in the TLS handshake or not paired. When full, the source address holding the most
    /// of them (the newcomer counted) gives up its oldest one that is not pairing (BYE(5), or closed
    /// if still in the handshake). See `UnpairedAdmission`.
    public var maxUnpairedConnections = DreamaConstants.maxUnpairedConnections
    /// Connections of one source address still in the TLS handshake (where even a paired headset has
    /// no fingerprint yet). One more closes that source's oldest handshake, so a flood from one
    /// address only pushes out its own connections.
    public var maxHandshakingPerSource = DreamaConstants.maxHandshakingPerSource
    /// Lifetime of an unpaired connection that is not pairing (counted from accept).
    public var unpairedLifetimeNs = DreamaConstants.unpairedLifetimeNs
    /// PAIR_START → first PAIR_COMMIT_C (the PIN's validity).
    public var pinTimeoutNs = UInt64(DreamaConstants.pinTimeoutSec) * 1_000_000_000
    /// First PAIR_COMMIT_C → PAIR_DONE.
    public var pairingRoundsTimeoutNs = DreamaConstants.pairingRoundsTimeoutNs
    /// Per source address PAIR_START backoff after attempts that did not succeed (0 = off).
    public var pairingBackoffBaseNs = DreamaConstants.pairingBackoffBaseNs
    public var pairingBackoffMaxNs = DreamaConstants.pairingBackoffMaxNs
    /// Retry hint sent with PAIR_RESULT(3) when the paired device could not be saved.
    public var saveFailedRetryAfterSec: UInt16 = 30

    public init() {}
}

/// Whether the Mac accepts PAIR_START right now (the user opened pairing).
public struct PairingWindowState: Equatable, Sendable {
    public var isOpen: Bool
    /// When the window closes on its own; nil while closed, or when it has no deadline.
    public var closesAt: Date?

    public static let closed = PairingWindowState(isOpen: false, closesAt: nil)

    public init(isOpen: Bool, closesAt: Date?) { self.isOpen = isOpen; self.closesAt = closesAt }
}

/// A pairing attempt waiting for the user to read the PIN off the Mac.
public struct PairingRequest: Sendable {
    public var deviceName: String
    /// Six digits, e.g. "123456". Show it, never log it.
    public var pin: String
    public var expiresAt: Date
    /// First 16 hex characters of the headset certificate fingerprint.
    public var deviceFingerprintPrefix: String
}

public enum PairingOutcome: Equatable, Sendable {
    case paired
    case wrongPin
    case timedOut
    case rejected
    /// The headset disconnected or violated the protocol before finishing.
    case cancelled
    /// Every round verified, but the Mac could not save the paired device; the headset was told
    /// PAIR_RESULT(3) and is not paired.
    case saveFailed
}

public enum StreamStartError: Error, Equatable, Sendable {
    case captureFailed
    case encodeFailed
    /// No acceptable codec / display, or the request is otherwise unusable.
    case unsupported

    /// The STOP_STREAM reason sent to the headset.
    public var stopReason: StopReason {
        switch self {
        case .captureFailed: return .captureFailed
        case .encodeFailed, .unsupported: return .encodeFailed
        }
    }
}

/// One encoded video access unit.
public struct VideoFrameOut: Sendable {
    /// 0 = primary display, 1 = virtual screen 2 (right), 2 = virtual screen 3 (left).
    public var screenIndex: UInt8
    public var frameId: UInt32
    /// CLOCK_UPTIME_RAW nanoseconds of capture.
    public var captureTimeNs: UInt64
    public var isKeyframe: Bool
    public var hasDepth: Bool
    public var hasParameterSets: Bool
    /// Annex B bytes.
    public var data: Data

    public init(screenIndex: UInt8 = 0, frameId: UInt32, captureTimeNs: UInt64, isKeyframe: Bool, hasDepth: Bool,
                hasParameterSets: Bool, data: Data) {
        self.screenIndex = screenIndex; self.frameId = frameId; self.captureTimeNs = captureTimeNs
        self.isKeyframe = isKeyframe; self.hasDepth = hasDepth; self.hasParameterSets = hasParameterSets; self.data = data
    }
}

/// One depth frame (spec "深度数据", including its 20-byte header).
public struct DepthFrameOut: Sendable {
    /// frameId of the video frame the depth was computed from.
    public var frameId: UInt32
    public var captureTimeNs: UInt64
    /// Capture → depth done, microseconds.
    public var hostDelayUs: UInt32
    public var payload: Data

    public init(frameId: UInt32, captureTimeNs: UInt64, hostDelayUs: UInt32, payload: Data) {
        self.frameId = frameId; self.captureTimeNs = captureTimeNs; self.hostDelayUs = hostDelayUs; self.payload = payload
    }
}

/// One encoded audio frame (the server assigns streamSeq).
public struct AudioPacketOut: Sendable {
    public var captureTimeNs: UInt64
    public var samples: UInt16
    public var data: Data

    public init(captureTimeNs: UInt64, samples: UInt16, data: Data) {
        self.captureTimeNs = captureTimeNs; self.samples = samples; self.data = data
    }
}

/// Media-plane counters (snapshot).
public struct MediaStats: Equatable, Sendable {
    public var videoFramesSent: UInt64 = 0
    public var videoFramesDropped: UInt64 = 0
    public var depthFramesSent: UInt64 = 0
    public var depthFramesReplaced: UInt64 = 0
    public var audioPacketsSent: UInt64 = 0
    public var audioPacketsDropped: UInt64 = 0
    public var datagramsSent: UInt64 = 0
    public var datagramsNoAddress: UInt64 = 0
    public var retransmits: UInt64 = 0
    public var nacksReceived: UInt64 = 0
    public var feedbackReceived: UInt64 = 0
    public var authFailures: UInt64 = 0
    public var foreignDatagrams: UInt64 = 0
    public var replays: UInt64 = 0
    public var addressChanges: UInt64 = 0
    public var targetBitrateKbps: UInt32 = 0
    public var lastFeedback: FeedbackPacket?
}

public protocol DreamaServerDelegate: AnyObject {
    /// All delegate methods are called on one private serial queue (`DreamaServer.delegateQueue`,
    /// label "dreama.server.delegate"), never on the caller's thread and never concurrently.
    func server(_ s: DreamaServer, pairingRequested r: PairingRequest)
    func server(_ s: DreamaServer, pairingEnded outcome: PairingOutcome, device: PairedDevice?)
    /// Call `respond` exactly once, from any thread. `generation` identifies this stream (unique per
    /// server, increasing); the matching `streamStopped` carries the same value.
    func server(_ s: DreamaServer, startStream req: StartStreamRequest, generation: UInt64,
                respond: @escaping (Result<StreamSetup, StreamStartError>) -> Void)
    /// Called for every end of a stream (headset stop, replacement, media timeout, disconnect, or
    /// `stopStream(reason:)`), and for a stream that was prepared but superseded or abandoned before
    /// it started. Disconnects report `.normal`. Stop only the stream of this `generation`: a newer one
    /// may already be starting.
    func server(_ s: DreamaServer, streamStopped reason: StopReason, generation: UInt64)
    func server(_ s: DreamaServer, streamPaused paused: Bool)
    func server(_ s: DreamaServer, paramsChanged p: StreamParams)
    func serverKeyframeRequested(_ s: DreamaServer)
    func server(_ s: DreamaServer, keyframeRequestedForScreen screenIndex: UInt8)
    func server(_ s: DreamaServer, targetBitrateKbps kbps: UInt32)
    func server(_ s: DreamaServer, input e: InputEvent)
    /// The pairing window opened or closed (user action, expiry, or a successful pairing).
    func server(_ s: DreamaServer, pairingWindowChanged state: PairingWindowState)
    /// The headset reported a mid-session secondary screen status change (e.g. decoder or surface failure).
    func server(_ s: DreamaServer, screenStatusChanged status: ScreenStatus, generation: UInt64)
    /// Protocol v1.2: headset sent per-screen VR centre directions (`SCREEN_ARRANGE`) when negotiated.
    func server(_ s: DreamaServer, screenArrangeChanged arrange: ScreenArrange, generation: UInt64)
}

public extension DreamaServerDelegate {
    func server(_ s: DreamaServer, pairingWindowChanged state: PairingWindowState) {}
    func server(_ s: DreamaServer, screenStatusChanged status: ScreenStatus, generation: UInt64) {}
    func server(_ s: DreamaServer, screenArrangeChanged arrange: ScreenArrange, generation: UInt64) {}
    func server(_ s: DreamaServer, keyframeRequestedForScreen screenIndex: UInt8) {
        if screenIndex == 0 { serverKeyframeRequested(s) }
    }
}
