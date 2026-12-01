import Foundation

/// Splits frames into fragments. Every fragment except the last carries exactly
/// `ceil(frameSize / fragCount)` bytes; `fragCount` is the smallest count whose chunk fits in 1336 bytes.
/// Assigns consecutive `streamSeq` numbers per stream (video and depth use separate fragmenters).
public struct Fragmenter {
    public private(set) var nextSeq: UInt32 = 1
    public let maxFragmentData: Int

    public init(maxFragmentData: Int = WireLimits.maxFragmentData) {
        self.maxFragmentData = max(1, min(maxFragmentData, WireLimits.maxFragmentData))
    }

    /// Fragment count and chunk size for a frame, or nil if the frame is too large to describe.
    public static func layout(frameSize: Int, maxFragmentData: Int = WireLimits.maxFragmentData) -> (count: Int, chunk: Int)? {
        guard frameSize >= 0, frameSize <= WireLimits.maxFrameSize else { return nil }
        if frameSize == 0 { return (1, 0) }
        var count = (frameSize + maxFragmentData - 1) / maxFragmentData
        // With the minimal count the last fragment is never empty, but stay defensive.
        while count <= Int(UInt16.max) {
            let chunk = FragmentHeader.chunkSize(frameSize: frameSize, fragCount: count)
            let last = frameSize - chunk * (count - 1)
            if chunk <= maxFragmentData && last > 0 { return (count, chunk) }
            count += 1
        }
        return nil
    }

    /// Produces the fragments of one frame. `hostDelayUs` is a placeholder the sender may patch at send time.
    public mutating func fragment(frameId: UInt32, frameFlags: UInt8, screenIndex: UInt8 = 0, captureTimeNs: UInt64,
                                  hostDelayUs: UInt32 = 0, data: Data) -> [FragmentPacket] {
        guard let (count, chunk) = Self.layout(frameSize: data.count, maxFragmentData: maxFragmentData) else { return [] }
        let bytes = Data(data) // zero-based indices
        var out: [FragmentPacket] = []
        out.reserveCapacity(count)
        for i in 0..<count {
            let start = i * chunk
            let end = min(start + chunk, bytes.count)
            let header = FragmentHeader(streamSeq: nextSeq, frameId: frameId, fragIndex: UInt16(i), fragCount: UInt16(count),
                                        frameFlags: frameFlags & ~FrameFlags.retransmit, screenIndex: screenIndex,
                                        captureTimeNs: captureTimeNs, hostDelayUs: hostDelayUs, frameSize: UInt32(bytes.count))
            out.append(FragmentPacket(header: header, data: bytes.subdata(in: start..<end)))
            nextSeq &+= 1
            if nextSeq == 0 { nextSeq = 1 }
        }
        return out
    }
}
