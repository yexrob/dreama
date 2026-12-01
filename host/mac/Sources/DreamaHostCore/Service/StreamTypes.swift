import Foundation

/// `START_STREAM` as the host service sees it (protocol-package independent).
public struct StreamStartRequest: Equatable, Sendable {
    public var videoCodecs: UInt8
    public var audioCodecs: UInt8
    public var flags: UInt8
    public var maxWidth: Int
    public var maxHeight: Int
    public var fps: Int
    public var maxBitrateKbps: UInt32
    /// 0 = main display.
    public var displayId: UInt32
    public var depthWidth: Int
    public var depthHeight: Int
    public var depthFps: Int
    public var depthKind: UInt8
    public var depthCodec: UInt8
    /// Protocol v1.1: requested extra virtual displays (0..2).
    public var extraScreens: Int
    /// Protocol v1.1: requested secondary screen fps (0 = default 30, or 30/60).
    public var extraScreenFps: Int
    /// Protocol v1.1: bit0 = normal 1920×1080 @ 1x instead of default 2560×1440 HiDPI.
    public var extraScreenFlags: UInt8

    public init(videoCodecs: UInt8 = 0b11, audioCodecs: UInt8 = 0b111, flags: UInt8 = 0b0011, maxWidth: Int = 1920,
                maxHeight: Int = 1080, fps: Int = 60, maxBitrateKbps: UInt32 = 40_000, displayId: UInt32 = 0,
                depthWidth: Int = 512, depthHeight: Int = 288, depthFps: Int = 0, depthKind: UInt8 = 0,
                depthCodec: UInt8 = 1, extraScreens: Int = 0, extraScreenFps: Int = 0, extraScreenFlags: UInt8 = 0) {
        self.videoCodecs = videoCodecs
        self.audioCodecs = audioCodecs
        self.flags = flags
        self.maxWidth = maxWidth
        self.maxHeight = maxHeight
        self.fps = fps
        self.maxBitrateKbps = maxBitrateKbps
        self.displayId = displayId
        self.depthWidth = depthWidth
        self.depthHeight = depthHeight
        self.depthFps = depthFps
        self.depthKind = depthKind
        self.depthCodec = depthCodec
        self.extraScreens = extraScreens
        self.extraScreenFps = extraScreenFps
        self.extraScreenFlags = extraScreenFlags
    }

    public var wantsDepth: Bool { flags & 0b0001 != 0 }
    public var wantsInput: Bool { flags & 0b0010 != 0 }
    public var muteMac: Bool { flags & 0b0100 != 0 }
    public var aligned: Bool { flags & 0b1000 != 0 }
    public var wantsNormalExtraResolution: Bool { extraScreenFlags & 0b0001 != 0 }
}

/// Per-screen status returned in `STREAM_STARTED` for requested extra virtual screens.
public struct ExtraScreenSetupInfo: Equatable, Sendable {
    public var screenIndex: UInt8
    public var created: Bool
    public var videoCodec: UInt8
    public var fps: Int
    public var width: Int
    public var height: Int
    public var displayWidth: Int
    public var displayHeight: Int

    public init(screenIndex: UInt8, created: Bool, videoCodec: UInt8 = 1, fps: Int = 30,
                width: Int = 0, height: Int = 0, displayWidth: Int = 0, displayHeight: Int = 0) {
        self.screenIndex = screenIndex; self.created = created; self.videoCodec = videoCodec; self.fps = fps
        self.width = width; self.height = height; self.displayWidth = displayWidth; self.displayHeight = displayHeight
    }
}

/// Mid-session secondary screen availability change (forwarded to `SCREEN_STATUS` 0x16).
public struct ScreenStatusUpdate: Equatable, Sendable {
    public enum Reason: UInt8, Sendable {
        case displayRemoved = 0
        case captureFailed = 1
        case encodeFailed = 2
        case decoderFailed = 3
        case surfaceFailed = 4
        case optionDisabled = 5
    }

    public var screenIndex: UInt8
    public var available: Bool
    public var reason: Reason

    public init(screenIndex: UInt8, available: Bool, reason: Reason) {
        self.screenIndex = screenIndex; self.available = available; self.reason = reason
    }
}

/// Every `STREAM_STARTED` field the host decides (the server adds sessionId, udpPort, mediaKey).
public struct StreamSetupInfo: Equatable, Sendable {
    public var videoCodec: UInt8
    public var audioCodec: UInt8
    public var width: Int
    public var height: Int
    public var fps: Int
    public var initialBitrateKbps: UInt32
    public var displayWidth: Int
    public var displayHeight: Int
    public var audioSampleRate: Int
    public var audioChannels: Int
    public var audioFrameSamples: Int
    /// 0 = no depth.
    public var depthWidth: Int
    public var depthHeight: Int
    public var depthFps: Int
    public var depthKind: UInt8
    public var depthCodec: UInt8
    public var audioConfig: Data
    public var extraScreens: [ExtraScreenSetupInfo]

    public init(videoCodec: UInt8, audioCodec: UInt8, width: Int, height: Int, fps: Int,
                initialBitrateKbps: UInt32, displayWidth: Int, displayHeight: Int,
                audioSampleRate: Int, audioChannels: Int, audioFrameSamples: Int,
                depthWidth: Int, depthHeight: Int, depthFps: Int, depthKind: UInt8,
                depthCodec: UInt8, audioConfig: Data, extraScreens: [ExtraScreenSetupInfo] = []) {
        self.videoCodec = videoCodec; self.audioCodec = audioCodec; self.width = width; self.height = height
        self.fps = fps; self.initialBitrateKbps = initialBitrateKbps; self.displayWidth = displayWidth
        self.displayHeight = displayHeight; self.audioSampleRate = audioSampleRate; self.audioChannels = audioChannels
        self.audioFrameSamples = audioFrameSamples; self.depthWidth = depthWidth; self.depthHeight = depthHeight
        self.depthFps = depthFps; self.depthKind = depthKind; self.depthCodec = depthCodec
        self.audioConfig = audioConfig; self.extraScreens = extraScreens
    }
}

public enum StreamStartFailure: Error, Equatable, Sendable, CustomStringConvertible {
    case screenCaptureNotPermitted
    case noCommonVideoCodec
    case encoderUnavailable(String)
    case invalidRequest(String)

    public var description: String {
        switch self {
        case .screenCaptureNotPermitted: return "screen recording permission not granted"
        case .noCommonVideoCodec: return "no common video codec"
        case .encoderUnavailable(let s): return "encoder unavailable: \(s)"
        case .invalidRequest(let s): return "invalid request: \(s)"
        }
    }
}

/// `STOP_STREAM.reason`.
public enum StreamStopReason: UInt8, Sendable {
    case normal = 0
    case captureFailed = 1
    case encoderFailed = 2
    case replaced = 3
    case mediaTimeout = 4
}

/// `SET_STREAM_PARAMS` (0 = unchanged).
public struct StreamParamsUpdate: Equatable, Sendable {
    public var maxBitrateKbps: UInt32
    public var fps: Int
    public var depthFps: Int
    /// bit0 pause depth, bit1 mute audio, bit2 mute the Mac.
    public var flags: UInt8

    public init(maxBitrateKbps: UInt32 = 0, fps: Int = 0, depthFps: Int = 0, flags: UInt8 = 0) {
        self.maxBitrateKbps = maxBitrateKbps
        self.fps = fps
        self.depthFps = depthFps
        self.flags = flags
    }

    public var depthPaused: Bool { flags & 1 != 0 }
    public var audioMuted: Bool { flags & 2 != 0 }
}

/// `STATUS` payload.
public struct HostStatusInfo: Equatable, Sendable {
    public var flags: UInt16
    public var bitrateKbps: UInt32
    public var fps10: UInt16
    public var depthFps10: UInt16
    public var encodeMs10: UInt16
    public var depthMs10: UInt16

    public static let screenRecording: UInt16 = 1 << 0
    public static let accessibility: UInt16 = 1 << 1
    public static let depthModel: UInt16 = 1 << 2
    public static let depthPaused: UInt16 = 1 << 3
    public static let screenStatic: UInt16 = 1 << 4

    static func tenths(_ v: Double?) -> UInt16 {
        guard let v, v.isFinite, v > 0 else { return 0 }
        return UInt16(min(Double(UInt16.max), (v * 10).rounded()))
    }
}

/// Host capability bits (`HELLO_ACK.hostCaps`).
public enum HostCapabilities {
    public static let hevc: UInt32 = 1 << 0
    public static let h264: UInt32 = 1 << 1
    public static let depthKind0: UInt32 = 1 << 5
    public static let input: UInt32 = 1 << 6
    public static let displaySelection: UInt32 = 1 << 7
    public static let multiScreen: UInt32 = 1 << 11
    public static let screenArrange: UInt32 = 1 << 12

    public static func compute(videoCodecs: [VideoCodec], audioCodecs: [AudioCodec],
                               multiScreen: Bool = false, screenArrange: Bool? = nil) -> UInt32 {
        var caps: UInt32 = depthKind0 | input | displaySelection
        if videoCodecs.contains(.hevc) { caps |= hevc }
        if videoCodecs.contains(.h264) { caps |= h264 }
        for codec in audioCodecs { caps |= codec.hostCapBit }
        if multiScreen {
            caps |= Self.multiScreen
            if screenArrange ?? true {
                caps |= Self.screenArrange
            }
        }
        return caps
    }
}

/// Starting bitrate: 20 Mbit/s at 1080p60, 30 Mbit/s at 1440p60, scaled by pixel rate in
/// between and beyond, within [2 Mbit/s, max].
public enum InitialBitrate {
    public static func kbps(width: Int, height: Int, fps: Int, maxKbps: UInt32) -> UInt32 {
        let ratio = Double(width * height * max(1, fps)) / Double(1920 * 1080 * 60)
        // 1080p60 → 20 Mbit/s and 1440p60 (ratio 16/9) → 30 Mbit/s exactly; linear through and
        // beyond those two points, sub-linear below 1080p60
        let target = ratio <= 1 ? 20_000 * pow(max(ratio, 0.01), 0.7)
                                : 20_000 + (ratio - 1) / (16.0 / 9 - 1) * 10_000
        let cap = maxKbps > 0 ? Double(maxKbps) : 200_000
        return UInt32(max(2_000, min(cap, target.rounded())))
    }
}
