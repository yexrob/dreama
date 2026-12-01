import CoreGraphics
import CoreMedia
import CoreVideo
import Foundation
import ScreenCaptureKit

/// Captures a display and its system audio with ScreenCaptureKit. The WindowServer scales the
/// display to the stream size and delivers IOSurface-backed buffers in the requested pixel format,
/// so the CPU never touches pixels.
///
/// Capture time is the sample buffer's presentation time, which ScreenCaptureKit stamps on the
/// host-time clock (mach ticks), converted to `CLOCK_UPTIME_RAW` ns by `HostClock`.
///
/// Never asks for Screen Recording permission: without it, `start` reports
/// `.failed(.permissionDenied)` (checked with `CGPreflightScreenCaptureAccess`, so no system
/// dialog appears).
public final class ScreenCaptureSource: NSObject, CaptureSource, SCStreamOutput, SCStreamDelegate {
    public let label = "screen"
    /// Small, so a slow consumer makes ScreenCaptureKit skip frames rather than queue them.
    public static let queueDepth = 3

    private let videoQueue = DispatchQueue(label: "dev.dreama.capture.video", qos: .userInteractive)
    private let audioQueue = DispatchQueue(label: "dev.dreama.capture.audio", qos: .userInitiated)
    private let control = DispatchQueue(label: "dev.dreama.capture.control")
    private var stream: SCStream?
    private var request: CaptureRequest?
    private var videoHandler: ((CaptureEvent) -> Void)?
    private var audioHandler: ((CapturedAudio) -> Void)?
    private var generation = 0
    /// Video queue only.
    private var diagnosticFrames = 0

    public override init() { super.init() }

    public func start(_ request: CaptureRequest, video: @escaping (CaptureEvent) -> Void,
                      audio: @escaping (CapturedAudio) -> Void) {
        control.async {
            self.generation += 1
            let generation = self.generation
            self.stopStreamLocked()
            self.request = request
            self.videoHandler = video
            self.audioHandler = audio
            guard ScreenCapturePermission.preflight() else {
                self.videoQueue.async { video(.failed(.permissionDenied)) }
                return
            }
            Task { await self.open(request, generation: generation) }
        }
    }

    public func setFrameRate(_ fps: Int) {
        control.async {
            guard var request = self.request, request.fps != fps, let stream = self.stream else { return }
            request.fps = max(1, fps)
            self.request = request
            stream.updateConfiguration(Self.configuration(for: request)) { error in
                if let error { DreamaLog.warning("capture frame-rate change failed: \(error.localizedDescription)", category: "capture") }
            }
        }
    }

    public func stop() {
        control.sync {
            generation += 1
            stopStreamLocked()
            request = nil
            videoHandler = nil
            audioHandler = nil
        }
    }

    /// Caller is on `control`.
    private func stopStreamLocked() {
        guard let stream else { return }
        self.stream = nil
        stream.stopCapture { error in
            if let error { DreamaLog.debug("capture stop: \(error.localizedDescription)", category: "capture") }
        }
    }

    static func configuration(for request: CaptureRequest) -> SCStreamConfiguration {
        let config = SCStreamConfiguration()
        config.width = request.width
        config.height = request.height
        config.pixelFormat = request.pixelFormat
        if request.pixelFormat != kCVPixelFormatType_32BGRA {
            config.colorMatrix = CGDisplayStream.yCbCrMatrix_ITU_R_709_2
        }
        config.colorSpaceName = CGColorSpace.sRGB
        config.showsCursor = request.showsCursor
        config.queueDepth = queueDepth
        config.minimumFrameInterval = CMTime(value: 1, timescale: CMTimeScale(max(1, request.fps)))
        config.scalesToFit = true
        config.capturesAudio = request.captureAudio
        if request.captureAudio {
            config.excludesCurrentProcessAudio = true
            config.sampleRate = 48_000
            config.channelCount = 2
        }
        return config
    }

    private func open(_ request: CaptureRequest, generation: Int) async {
        do {
            // A newly created CGVirtualDisplay can take a brief moment to appear in SCShareableContent.
            var foundDisplay: SCDisplay?
            for attempt in 0..<8 {
                let stillCurrent: Bool = control.sync { self.generation == generation }
                guard stillCurrent else { return }
                let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: true)
                if let d = content.displays.first(where: { $0.displayID == request.displayID }) {
                    foundDisplay = d
                    break
                }
                if attempt < 7 {
                    try? await Task.sleep(nanoseconds: 100_000_000)
                }
            }
            guard let display = foundDisplay else {
                emit(.failed(.displayNotFound(request.displayID)), generation: generation)
                return
            }
            let filter = SCContentFilter(display: display, excludingWindows: [])
            let stream = SCStream(filter: filter, configuration: Self.configuration(for: request), delegate: self)
            try stream.addStreamOutput(self, type: .screen, sampleHandlerQueue: videoQueue)
            if request.captureAudio {
                try stream.addStreamOutput(self, type: .audio, sampleHandlerQueue: audioQueue)
            }
            let current: Bool = control.sync {
                guard self.generation == generation else { return false }
                self.stream = stream
                return true
            }
            guard current else { return }
            try await stream.startCapture()
            DreamaLog.info("capture started: display \(request.displayID) → \(request.width)x\(request.height) "
                           + "@ \(request.fps) fps, format \(Self.fourCC(request.pixelFormat)), "
                           + "audio \(request.captureAudio ? "on" : "off")", category: "capture")
        } catch {
            emit(.failed(.streamFailed(error.localizedDescription)), generation: generation)
        }
    }

    static func fourCC(_ v: OSType) -> String {
        let bytes = [UInt8(v >> 24 & 0xff), UInt8(v >> 16 & 0xff), UInt8(v >> 8 & 0xff), UInt8(v & 0xff)]
        return String(bytes: bytes, encoding: .ascii) ?? "\(v)"
    }

    private func emit(_ event: CaptureEvent, generation: Int) {
        let handler: ((CaptureEvent) -> Void)? = control.sync { self.generation == generation ? self.videoHandler : nil }
        guard let handler else { return }
        videoQueue.async { handler(event) }
    }

    // MARK: SCStreamOutput

    public func stream(_ stream: SCStream, didOutputSampleBuffer sampleBuffer: CMSampleBuffer, of type: SCStreamOutputType) {
        guard sampleBuffer.isValid else { return }
        switch type {
        case .screen: handleVideo(sampleBuffer, from: stream)
        case .audio: handleAudio(sampleBuffer, from: stream)
        default: break
        }
    }

    private func handleVideo(_ sampleBuffer: CMSampleBuffer, from stream: SCStream) {
        let (handler, current) = control.sync { (self.videoHandler, self.stream) }
        guard let handler, current === stream else { return }
        guard let attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, createIfNecessary: false)
                as? [[SCStreamFrameInfo: Any]],
              let raw = attachments.first?[.status] as? Int,
              let status = SCFrameStatus(rawValue: raw) else { return }
        // ScreenCaptureKit stamps a frame with the display time of the refresh it belongs to,
        // which is up to one refresh interval *after* the frame reaches us (measured: 0.5–8.4 ms
        // ahead on a 120 Hz panel). A frame cannot have been captured after we hold it, so the
        // capture time is the earlier of the two; otherwise host delays would come out negative.
        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        let now = HostClock.nowNs()
        let stamped = HostClock.nanoseconds(fromHostTime: pts) ?? now
        let captureNs = min(stamped, now)
        if diagnosticFrames < 1 {
            diagnosticFrames += 1
            DreamaLog.debug("first frame: PTS \(HostClock.milliseconds(from: now, to: stamped)) ms after arrival",
                            category: "capture")
        }
        switch status {
        case .complete:
            guard let pixelBuffer = sampleBuffer.imageBuffer else { return }
            handler(.frame(CapturedFrame(pixelBuffer: pixelBuffer, captureNs: captureNs)))
        case .idle:
            handler(.idle(captureNs: captureNs))
        default:
            break
        }
    }

    private func handleAudio(_ sampleBuffer: CMSampleBuffer, from stream: SCStream) {
        let (handler, current) = control.sync { (self.audioHandler, self.stream) }
        guard let handler, current === stream,
              let audio = Self.interleavedFloat(from: sampleBuffer) else { return }
        handler(audio)
    }

    /// Copies a float32 PCM sample buffer (ScreenCaptureKit delivers non-interleaved float) into
    /// interleaved samples.
    static func interleavedFloat(from sampleBuffer: CMSampleBuffer) -> CapturedAudio? {
        guard let format = sampleBuffer.formatDescription,
              let asbdPointer = CMAudioFormatDescriptionGetStreamBasicDescription(format) else { return nil }
        let asbd = asbdPointer.pointee
        guard asbd.mFormatID == kAudioFormatLinearPCM, asbd.mFormatFlags & kAudioFormatFlagIsFloat != 0,
              asbd.mBitsPerChannel == 32 else { return nil }
        let channels = Int(asbd.mChannelsPerFrame)
        let frames = CMSampleBufferGetNumSamples(sampleBuffer)
        guard channels > 0, frames > 0 else { return nil }
        let nonInterleaved = asbd.mFormatFlags & kAudioFormatFlagIsNonInterleaved != 0
        var blockBuffer: CMBlockBuffer?
        var sizeNeeded = 0
        CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
            sampleBuffer, bufferListSizeNeededOut: &sizeNeeded, bufferListOut: nil, bufferListSize: 0,
            blockBufferAllocator: nil, blockBufferMemoryAllocator: nil, flags: 0, blockBufferOut: nil)
        guard sizeNeeded > 0 else { return nil }
        let listMemory = UnsafeMutableRawPointer.allocate(byteCount: sizeNeeded, alignment: 16)
        defer { listMemory.deallocate() }
        let list = listMemory.bindMemory(to: AudioBufferList.self, capacity: 1)
        let status = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
            sampleBuffer, bufferListSizeNeededOut: nil, bufferListOut: list, bufferListSize: sizeNeeded,
            blockBufferAllocator: nil, blockBufferMemoryAllocator: nil,
            flags: kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, blockBufferOut: &blockBuffer)
        guard status == noErr else { return nil }
        let buffers = UnsafeMutableAudioBufferListPointer(list)
        var out = [Float](repeating: 0, count: frames * channels)
        if nonInterleaved {
            for (c, buffer) in buffers.prefix(channels).enumerated() {
                guard let data = buffer.mData?.assumingMemoryBound(to: Float.self) else { continue }
                let n = min(frames, Int(buffer.mDataByteSize) / 4)
                for i in 0..<n { out[i * channels + c] = data[i] }
            }
        } else if let first = buffers.first, let data = first.mData?.assumingMemoryBound(to: Float.self) {
            let n = min(frames * channels, Int(first.mDataByteSize) / 4)
            for i in 0..<n { out[i] = data[i] }
        }
        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        let captureNs = HostClock.nanoseconds(fromHostTime: pts) ?? HostClock.nowNs()
        return CapturedAudio(samples: out, frameCount: frames, channels: channels,
                             sampleRate: Int(asbd.mSampleRate), captureNs: captureNs)
    }

    // MARK: SCStreamDelegate

    public func stream(_ stream: SCStream, didStopWithError error: Error) {
        let generation: Int? = control.sync {
            guard self.stream === stream else { return nil }
            self.stream = nil
            return self.generation
        }
        guard let generation else { return }
        DreamaLog.warning("capture stopped: \(error.localizedDescription)", category: "capture")
        emit(.failed(.streamFailed(error.localizedDescription)), generation: generation)
    }
}
