import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox

/// Video codec as numbered in `STREAM_STARTED.videoCodec`.
public enum VideoCodec: UInt8, Sendable, CustomStringConvertible {
    case hevc = 1
    case h264 = 2

    public var cmType: CMVideoCodecType { self == .hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264 }
    public var description: String { self == .hevc ? "HEVC" : "H.264" }
    /// Bit in `HELLO_ACK.hostCaps` / `START_STREAM.videoCodecs`.
    public var capabilityBit: UInt8 { self == .hevc ? 0b01 : 0b10 }
}

public struct VideoEncoderConfiguration: Sendable {
    public var width: Int
    public var height: Int
    public var fps: Int
    public var bitrateKbps: UInt32
    /// Preference order; the first codec whose session can be created wins.
    public var codecs: [VideoCodec]
    /// The app requires the hardware encoder; tests may allow software.
    public var requireHardware: Bool

    public init(width: Int, height: Int, fps: Int, bitrateKbps: UInt32,
                codecs: [VideoCodec] = [.hevc, .h264], requireHardware: Bool = true) {
        self.width = width
        self.height = height
        self.fps = fps
        self.bitrateKbps = bitrateKbps
        self.codecs = codecs
        self.requireHardware = requireHardware
    }
}

/// One encoded access unit, Annex B.
public struct EncodedVideoFrame: Sendable {
    public var screenIndex: UInt8
    public let frameId: UInt32
    public let captureNs: UInt64
    public let isKeyframe: Bool
    public let hasParameterSets: Bool
    public let hasDepth: Bool
    public let data: Data
    /// When the encoder handed the frame back, `CLOCK_UPTIME_RAW` ns.
    public let encodedNs: UInt64
    /// Time spent inside the encoder (submit → output), ns.
    public let encodeNs: UInt64

    public init(screenIndex: UInt8 = 0, frameId: UInt32, captureNs: UInt64, isKeyframe: Bool,
                hasParameterSets: Bool, hasDepth: Bool, data: Data, encodedNs: UInt64, encodeNs: UInt64) {
        self.screenIndex = screenIndex; self.frameId = frameId; self.captureNs = captureNs
        self.isKeyframe = isKeyframe; self.hasParameterSets = hasParameterSets; self.hasDepth = hasDepth
        self.data = data; self.encodedNs = encodedNs; self.encodeNs = encodeNs
    }
}

public enum VideoEncoderError: Error, CustomStringConvertible {
    case sessionCreationFailed(OSStatus)
    case noCodec
    case encodeFailed(OSStatus)

    public var description: String {
        switch self {
        case .sessionCreationFailed(let s): return "VTCompressionSessionCreate failed (\(s))"
        case .noCodec: return "no usable video encoder"
        case .encodeFailed(let s): return "encode failed (\(s))"
        }
    }
}

/// Real-time VideoToolbox encoder: HEVC Main (8-bit) with H.264 High as fallback, no frame
/// reordering, low-latency rate control where the codec supports it, no periodic keyframes (IDR
/// only on the first frame, on request, and after a rebuild).
public final class VideoEncoder {
    public let codec: VideoCodec
    public let width: Int
    public let height: Int
    public let lowLatencyRateControl: Bool
    public let isHardware: Bool
    public private(set) var bitrateKbps: UInt32

    /// Called on a VideoToolbox thread, in submission order.
    public var onOutput: ((EncodedVideoFrame) -> Void)?
    /// Called once when the session fails; the owner should rebuild the encoder.
    public var onFailure: ((VideoEncoderError) -> Void)?

    private var session: VTCompressionSession?
    private let lock = NSLock()
    private var inFlightCount = 0
    private var forceKeyframe = false
    private var failed = false

    public init(_ config: VideoEncoderConfiguration) throws {
        for codec in config.codecs {
            for lowLatency in [true, false] {
                if let session = Self.makeSession(codec: codec, config: config, lowLatency: lowLatency) {
                    self.session = session
                    self.codec = codec
                    self.width = config.width
                    self.height = config.height
                    self.lowLatencyRateControl = lowLatency
                    self.bitrateKbps = config.bitrateKbps
                    var hw: CFTypeRef?
                    _ = withUnsafeMutablePointer(to: &hw) {
                        VTSessionCopyProperty(session, key: kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder,
                                              allocator: nil, valueOut: $0)
                    }
                    // the session was created with RequireHardwareAcceleratedVideoEncoder, or else ask
                    self.isHardware = config.requireHardware || ((hw as? Bool) ?? false)
                    configure(session, config: config)
                    VTCompressionSessionPrepareToEncodeFrames(session)
                    DreamaLog.info("video encoder: \(codec) \(config.width)x\(config.height)@\(config.fps) "
                                   + "\(config.bitrateKbps) kbps, hardware \(isHardware), low-latency RC \(lowLatency)",
                                   category: "video")
                    return
                }
            }
        }
        throw VideoEncoderError.noCodec
    }

    deinit { invalidate() }

    /// Which codecs this Mac can encode in hardware, in preference order.
    public static func availableCodecs(requireHardware: Bool = true) -> [VideoCodec] {
        [VideoCodec.hevc, .h264].filter { codec in
            let config = VideoEncoderConfiguration(width: 1280, height: 720, fps: 60, bitrateKbps: 8000,
                                                   codecs: [codec], requireHardware: requireHardware)
            guard let session = makeSession(codec: codec, config: config, lowLatency: false) else { return false }
            VTCompressionSessionInvalidate(session)
            return true
        }
    }

    private static func makeSession(codec: VideoCodec, config: VideoEncoderConfiguration,
                                    lowLatency: Bool) -> VTCompressionSession? {
        var spec: [CFString: Any] = [:]
        if config.requireHardware {
            spec[kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder] = true
        }
        if lowLatency {
            spec[kVTVideoEncoderSpecification_EnableLowLatencyRateControl] = true
        }
        let sourceAttrs: [CFString: Any] = [
            kCVPixelBufferWidthKey: config.width,
            kCVPixelBufferHeightKey: config.height,
            kCVPixelBufferIOSurfacePropertiesKey: [:] as CFDictionary
        ]
        var session: VTCompressionSession?
        let status = VTCompressionSessionCreate(
            allocator: nil, width: Int32(config.width), height: Int32(config.height), codecType: codec.cmType,
            encoderSpecification: spec as CFDictionary, imageBufferAttributes: sourceAttrs as CFDictionary,
            compressedDataAllocator: nil, outputCallback: nil, refcon: nil, compressionSessionOut: &session)
        // an encoder without low-latency rate control rejects the specification: the caller then
        // retries without it
        guard status == noErr, let session else { return nil }
        return session
    }

    private func configure(_ session: VTCompressionSession, config: VideoEncoderConfiguration) {
        func set(_ key: CFString, _ value: Any, _ name: String) {
            let status = VTSessionSetProperty(session, key: key, value: value as CFTypeRef)
            if status != noErr { DreamaLog.debug("video encoder: \(name) not supported (\(status))", category: "video") }
        }
        set(kVTCompressionPropertyKey_RealTime, kCFBooleanTrue as Any, "RealTime")
        set(kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse as Any, "AllowFrameReordering")
        set(kVTCompressionPropertyKey_ProfileLevel,
            codec == .hevc ? kVTProfileLevel_HEVC_Main_AutoLevel : kVTProfileLevel_H264_High_AutoLevel, "ProfileLevel")
        if codec == .h264 {
            set(kVTCompressionPropertyKey_H264EntropyMode, kVTH264EntropyMode_CABAC, "H264EntropyMode")
        }
        set(kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality, kCFBooleanTrue as Any, "PrioritizeEncodingSpeedOverQuality")
        set(kVTCompressionPropertyKey_ExpectedFrameRate, config.fps as NSNumber, "ExpectedFrameRate")
        // no periodic keyframes: IDR only at start, on request and after a rebuild
        set(kVTCompressionPropertyKey_MaxKeyFrameInterval, Int32.max as NSNumber, "MaxKeyFrameInterval")
        set(kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, 0 as NSNumber, "MaxKeyFrameIntervalDuration")
        set(kVTCompressionPropertyKey_MaxFrameDelayCount, 0 as NSNumber, "MaxFrameDelayCount")
        applyBitrate(session, kbps: config.bitrateKbps)
    }

    private func applyBitrate(_ session: VTCompressionSession, kbps: UInt32) {
        let bps = Int(kbps) * 1000
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_AverageBitRate, value: bps as NSNumber)
        // peak: 1.5 × average over any 1 s window, so a scene change cannot burst far above target
        let limits = [NSNumber(value: Double(bps) * 1.5 / 8), NSNumber(value: 1.0)] as CFArray
        let status = VTSessionSetProperty(session, key: kVTCompressionPropertyKey_DataRateLimits, value: limits)
        if status != noErr { DreamaLog.debug("video encoder: DataRateLimits not supported (\(status))", category: "video") }
    }

    /// Frames submitted but not yet returned.
    public var inFlight: Int { lock.withLock { inFlightCount } }

    /// The next frame will be an IDR.
    public func requestKeyframe() { lock.withLock { forceKeyframe = true } }

    public func setBitrate(kbps: UInt32) {
        lock.lock()
        let session = self.session
        bitrateKbps = kbps
        lock.unlock()
        guard let session else { return }
        applyBitrate(session, kbps: kbps)
    }

    public func setFrameRate(_ fps: Int) {
        guard let session = lock.withLock({ self.session }) else { return }
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_ExpectedFrameRate, value: fps as NSNumber)
    }

    /// Submits one frame. Returns false if the session is gone or failed (the frame was not taken).
    @discardableResult
    public func encode(_ pixelBuffer: CVPixelBuffer, frameId: UInt32, captureNs: UInt64, hasDepth: Bool) -> Bool {
        lock.lock()
        guard let session, !failed else { lock.unlock(); return false }
        let keyframe = forceKeyframe
        forceKeyframe = false
        inFlightCount += 1
        lock.unlock()

        let submitNs = HostClock.nowNs()
        let pts = CMTime(value: CMTimeValue(captureNs), timescale: 1_000_000_000)
        let props: CFDictionary? = keyframe ? [kVTEncodeFrameOptionKey_ForceKeyFrame: kCFBooleanTrue] as CFDictionary : nil
        let codec = self.codec
        let status = VTCompressionSessionEncodeFrame(
            session, imageBuffer: pixelBuffer, presentationTimeStamp: pts, duration: .invalid,
            frameProperties: props, infoFlagsOut: nil
        ) { [weak self] status, _, sampleBuffer in
            guard let self else { return }
            self.lock.withLock { self.inFlightCount -= 1 }
            guard status == noErr else {
                self.fail(.encodeFailed(status))
                return
            }
            // nil sample buffer: the encoder dropped the frame
            guard let sampleBuffer, let frame = Self.annexBFrame(sampleBuffer, codec: codec, frameId: frameId,
                                                                captureNs: captureNs, hasDepth: hasDepth,
                                                                submitNs: submitNs) else { return }
            self.onOutput?(frame)
        }
        if status != noErr {
            lock.withLock {
                inFlightCount -= 1
                if keyframe { forceKeyframe = true }
            }
            fail(.encodeFailed(status))
            return false
        }
        return true
    }

    private func fail(_ error: VideoEncoderError) {
        let first: Bool = lock.withLock {
            defer { failed = true }
            return !failed
        }
        guard first else { return }
        DreamaLog.warning("video encoder failed: \(error)", category: "video")
        onFailure?(error)
    }

    /// Waits until all submitted frames are emitted.
    public func flush() {
        guard let session = lock.withLock({ self.session }) else { return }
        VTCompressionSessionCompleteFrames(session, untilPresentationTimeStamp: .invalid)
    }

    public func invalidate() {
        let session: VTCompressionSession? = lock.withLock {
            defer { self.session = nil }
            return self.session
        }
        guard let session else { return }
        VTCompressionSessionCompleteFrames(session, untilPresentationTimeStamp: .invalid)
        VTCompressionSessionInvalidate(session)
    }

    // MARK: Output conversion

    static func annexBFrame(_ sampleBuffer: CMSampleBuffer, codec: VideoCodec, frameId: UInt32, captureNs: UInt64,
                            hasDepth: Bool, submitNs: UInt64) -> EncodedVideoFrame? {
        guard let block = sampleBuffer.dataBuffer, let format = sampleBuffer.formatDescription else { return nil }
        var isKeyframe = true
        if let attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, createIfNecessary: false) as? [[CFString: Any]],
           let first = attachments.first, let notSync = first[kCMSampleAttachmentKey_NotSync] as? Bool {
            isKeyframe = !notSync
        }
        let (sets, lengthSize) = parameterSets(format, codec: codec)
        guard let contiguous = try? block.dataBytes() else { return nil }
        guard let annexB = try? AnnexB.convert(contiguous, nalLengthSize: lengthSize,
                                               parameterSets: isKeyframe ? sets : []) else { return nil }
        let now = HostClock.nowNs()
        return EncodedVideoFrame(frameId: frameId, captureNs: captureNs, isKeyframe: isKeyframe,
                                 hasParameterSets: isKeyframe && !sets.isEmpty, hasDepth: hasDepth, data: annexB,
                                 encodedNs: now, encodeNs: now &- submitNs)
    }

    /// VPS/SPS/PPS (HEVC) or SPS/PPS (H.264) and the NAL length-field size.
    static func parameterSets(_ format: CMFormatDescription, codec: VideoCodec) -> ([Data], Int) {
        var count = 0
        var lengthSize: Int32 = 4
        var sets: [Data] = []
        let get: (CMFormatDescription, Int, UnsafeMutablePointer<UnsafePointer<UInt8>?>?, UnsafeMutablePointer<Int>?,
                  UnsafeMutablePointer<Int>?, UnsafeMutablePointer<Int32>?) -> OSStatus =
            codec == .hevc ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex
                           : CMVideoFormatDescriptionGetH264ParameterSetAtIndex
        guard get(format, 0, nil, nil, &count, &lengthSize) == noErr else { return ([], 4) }
        for i in 0..<count {
            var pointer: UnsafePointer<UInt8>?
            var size = 0
            if get(format, i, &pointer, &size, nil, nil) == noErr, let pointer {
                sets.append(Data(bytes: pointer, count: size))
            }
        }
        return (sets, Int(lengthSize))
    }
}
