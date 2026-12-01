import Foundation

/// `frameFlags` bits of the fragment header.
public enum FrameFlags {
    public static let keyframe: UInt8 = 1 << 0
    public static let retransmit: UInt8 = 1 << 1
    public static let parameterSets: UInt8 = 1 << 2
    public static let hasDepth: UInt8 = 1 << 3
}

/// 32-byte fragment header of `VIDEO` and `DEPTH` packets.
public struct FragmentHeader: Equatable, Sendable {
    public static let size = WireLimits.fragmentHeaderSize
    /// Byte offset of `frameFlags` inside the header (retransmits patch it in place).
    public static let frameFlagsOffset = 12
    /// Byte offset of `screenIndex` inside the header (0 = primary, 1 = screen 2, 2 = screen 3).
    public static let screenIndexOffset = 13

    public var streamSeq: UInt32
    public var frameId: UInt32
    public var fragIndex: UInt16
    public var fragCount: UInt16
    public var frameFlags: UInt8
    public var screenIndex: UInt8
    public var captureTimeNs: UInt64
    public var hostDelayUs: UInt32
    public var frameSize: UInt32

    public init(streamSeq: UInt32, frameId: UInt32, fragIndex: UInt16, fragCount: UInt16, frameFlags: UInt8,
                screenIndex: UInt8 = 0, captureTimeNs: UInt64, hostDelayUs: UInt32, frameSize: UInt32) {
        self.streamSeq = streamSeq; self.frameId = frameId; self.fragIndex = fragIndex; self.fragCount = fragCount
        self.frameFlags = frameFlags; self.screenIndex = screenIndex; self.captureTimeNs = captureTimeNs
        self.hostDelayUs = hostDelayUs; self.frameSize = frameSize
    }

    public var isKeyframe: Bool { frameFlags & FrameFlags.keyframe != 0 }
    public var isRetransmit: Bool { frameFlags & FrameFlags.retransmit != 0 }

    public func encode(into w: inout ByteWriter) {
        w.u32(streamSeq); w.u32(frameId); w.u16(fragIndex); w.u16(fragCount); w.u8(frameFlags); w.u8(screenIndex); w.u16(0)
        w.u64(captureTimeNs); w.u32(hostDelayUs); w.u32(frameSize)
    }

    public static func decode(_ r: inout ByteReader) throws -> FragmentHeader {
        let seq = try r.u32(), fid = try r.u32(), idx = try r.u16(), cnt = try r.u16(), flags = try r.u8()
        let screen = try r.u8(); _ = try r.u16()
        return FragmentHeader(streamSeq: seq, frameId: fid, fragIndex: idx, fragCount: cnt, frameFlags: flags,
                              screenIndex: screen, captureTimeNs: try r.u64(), hostDelayUs: try r.u32(),
                              frameSize: try r.u32())
    }

    /// Payload length every fragment except the last must have: ceil(frameSize / fragCount).
    public static func chunkSize(frameSize: Int, fragCount: Int) -> Int {
        guard fragCount > 0 else { return 0 }
        return (frameSize + fragCount - 1) / fragCount
    }

    /// Expected data length of fragment `fragIndex`, or nil if the header is self-inconsistent.
    public func expectedDataLength() -> Int? {
        let size = Int(frameSize), count = Int(fragCount), idx = Int(fragIndex)
        guard count >= 1, idx < count, size <= WireLimits.maxFrameSize else { return nil }
        let chunk = Self.chunkSize(frameSize: size, fragCount: count)
        guard chunk <= WireLimits.maxFragmentData else { return nil }
        if idx < count - 1 { return chunk }
        let last = size - chunk * (count - 1)
        guard last >= 0, last <= chunk, size == 0 || last > 0 || count == 1 else { return nil }
        return last
    }
}

/// A `VIDEO` / `DEPTH` packet payload: fragment header + data.
public struct FragmentPacket: Equatable, Sendable {
    public var header: FragmentHeader
    public var data: Data

    public init(header: FragmentHeader, data: Data) { self.header = header; self.data = data }

    public func encoded() -> Data {
        var w = ByteWriter(capacity: FragmentHeader.size + data.count)
        header.encode(into: &w)
        w.raw(data)
        return w.data
    }

    public static func decode(_ payload: Data) throws -> FragmentPacket {
        guard payload.count >= FragmentHeader.size else {
            throw WireError.truncated(needed: FragmentHeader.size, available: payload.count)
        }
        var r = ByteReader(payload)
        let h = try FragmentHeader.decode(&r)
        return FragmentPacket(header: h, data: r.rest())
    }
}

/// `AUDIO` payload.
public struct AudioPayload: Equatable, Sendable {
    public static let headerSize = 14
    public var streamSeq: UInt32
    public var captureTimeNs: UInt64
    public var samples: UInt16
    public var data: Data

    public init(streamSeq: UInt32, captureTimeNs: UInt64, samples: UInt16, data: Data) {
        self.streamSeq = streamSeq; self.captureTimeNs = captureTimeNs; self.samples = samples; self.data = data
    }

    public func encoded() -> Data {
        var w = ByteWriter(capacity: Self.headerSize + data.count)
        w.u32(streamSeq); w.u64(captureTimeNs); w.u16(samples); w.raw(data)
        return w.data
    }

    public static func decode(_ payload: Data) throws -> AudioPayload {
        guard payload.count >= headerSize else { throw WireError.truncated(needed: headerSize, available: payload.count) }
        var r = ByteReader(payload)
        return AudioPayload(streamSeq: try r.u32(), captureTimeNs: try r.u64(), samples: try r.u16(), data: r.rest())
    }
}

/// `UDP_HELLO` payload.
public struct UdpHello: Equatable, Sendable {
    public static let size = 4
    public var sessionId: UInt32
    public init(sessionId: UInt32) { self.sessionId = sessionId }
    public func encoded() -> Data { var w = ByteWriter(); w.u32(sessionId); return w.data }
    public static func decode(_ payload: Data) throws -> UdpHello {
        var r = ByteReader(payload)
        return UdpHello(sessionId: try r.u32())
    }
}

/// `NACK` (0x11, screen 0) and `NACK_SCREEN` (0x15, per screen) payload.
public struct NackPacket: Equatable, Sendable {
    public static let maxRanges = 64
    public struct Range: Equatable, Sendable {
        public var firstSeq: UInt32
        public var count: UInt16
        public init(firstSeq: UInt32, count: UInt16) { self.firstSeq = firstSeq; self.count = count }
    }

    /// 1 video, 2 depth.
    public var stream: UInt8
    /// 0 = primary, 1 = screen 2, 2 = screen 3.
    public var screenIndex: UInt8
    public var ranges: [Range]

    public init(stream: UInt8, screenIndex: UInt8 = 0, ranges: [Range]) {
        self.stream = stream; self.screenIndex = screenIndex; self.ranges = ranges
    }

    /// v1 `NACK` (0x11) payload (screen 0).
    public func encoded() -> Data {
        let rs = ranges.prefix(Self.maxRanges)
        var w = ByteWriter(capacity: 2 + rs.count * 6)
        w.u8(stream); w.u8(UInt8(rs.count))
        for r in rs { w.u32(r.firstSeq); w.u16(r.count) }
        return w.data
    }

    /// v1.1 `NACK_SCREEN` (0x15) payload carrying `screenIndex`.
    public func encodedWithScreen() -> Data {
        let rs = ranges.prefix(Self.maxRanges)
        var w = ByteWriter(capacity: 3 + rs.count * 6)
        w.u8(stream); w.u8(screenIndex); w.u8(UInt8(rs.count))
        for r in rs { w.u32(r.firstSeq); w.u16(r.count) }
        return w.data
    }

    public static func decode(_ payload: Data) throws -> NackPacket {
        var r = ByteReader(payload)
        let stream = try r.u8(), count = Int(try r.u8())
        guard (1...maxRanges).contains(count) else { throw WireError.invalidField("nack count \(count)") }
        var ranges: [Range] = []
        ranges.reserveCapacity(count)
        for _ in 0..<count { ranges.append(Range(firstSeq: try r.u32(), count: try r.u16())) }
        return NackPacket(stream: stream, screenIndex: 0, ranges: ranges)
    }

    public static func decodeWithScreen(_ payload: Data) throws -> NackPacket {
        var r = ByteReader(payload)
        let stream = try r.u8(), screen = try r.u8(), count = Int(try r.u8())
        guard (1...maxRanges).contains(count) else { throw WireError.invalidField("nack count \(count)") }
        var ranges: [Range] = []
        ranges.reserveCapacity(count)
        for _ in 0..<count { ranges.append(Range(firstSeq: try r.u32(), count: try r.u16())) }
        return NackPacket(stream: stream, screenIndex: screen, ranges: ranges)
    }

    /// Coalesces sorted-or-not sequence numbers into NACK packets of at most 64 ranges each.
    public static func make(stream: UInt8, screenIndex: UInt8 = 0, seqs: [UInt32]) -> [NackPacket] {
        let sorted = Array(Set(seqs)).sorted()
        var ranges: [Range] = []
        var i = 0
        while i < sorted.count {
            let first = sorted[i]
            var n = 1
            while i + n < sorted.count, sorted[i + n] == first &+ UInt32(n), n < Int(UInt16.max) { n += 1 }
            ranges.append(Range(firstSeq: first, count: UInt16(n)))
            i += n
        }
        var out: [NackPacket] = []
        var start = 0
        while start < ranges.count {
            let end = min(start + maxRanges, ranges.count)
            out.append(NackPacket(stream: stream, screenIndex: screenIndex, ranges: Array(ranges[start..<end])))
            start = end
        }
        return out
    }
}

/// `FEEDBACK` payload (32 bytes).
public struct FeedbackPacket: Equatable, Sendable {
    public static let minSize = 32
    public var highestVideoSeq: UInt32
    public var videoReceived: UInt32
    public var videoLost: UInt32
    public var lastDecodedFrameId: UInt32
    public var framesDropped: UInt32
    public var queueDelayUs: Int32
    public var receiveKbps: UInt32

    public init(highestVideoSeq: UInt32 = 0, videoReceived: UInt32 = 0, videoLost: UInt32 = 0, lastDecodedFrameId: UInt32 = 0,
                framesDropped: UInt32 = 0, queueDelayUs: Int32 = 0, receiveKbps: UInt32 = 0) {
        self.highestVideoSeq = highestVideoSeq; self.videoReceived = videoReceived; self.videoLost = videoLost
        self.lastDecodedFrameId = lastDecodedFrameId; self.framesDropped = framesDropped
        self.queueDelayUs = queueDelayUs; self.receiveKbps = receiveKbps
    }

    public func encoded() -> Data {
        var w = ByteWriter(capacity: 32)
        w.u32(highestVideoSeq); w.u32(videoReceived); w.u32(videoLost); w.u32(lastDecodedFrameId)
        w.u32(framesDropped); w.i32(queueDelayUs); w.u32(receiveKbps); w.u32(0)
        return w.data
    }

    public static func decode(_ payload: Data) throws -> FeedbackPacket {
        guard payload.count >= minSize else { throw WireError.truncated(needed: minSize, available: payload.count) }
        var r = ByteReader(payload)
        return FeedbackPacket(highestVideoSeq: try r.u32(), videoReceived: try r.u32(), videoLost: try r.u32(),
                              lastDecodedFrameId: try r.u32(), framesDropped: try r.u32(), queueDelayUs: try r.i32(),
                              receiveKbps: try r.u32())
    }
}

/// The 20-byte header at the start of a reassembled depth frame.
public struct DepthDataHeader: Equatable, Sendable {
    public static let size = 20
    public var width: UInt16
    public var height: UInt16
    /// 0 raw relative inverse depth, 1 post-processed (phase 2).
    public var kind: UInt8
    /// 0 U8_LINEAR.
    public var format: UInt8
    /// 0 NONE, 1 DEFLATE_UP.
    public var codec: UInt8
    public var flags: UInt8
    public var lo: Float
    public var hi: Float
    public var modelMs10: UInt16

    public init(width: UInt16, height: UInt16, kind: UInt8 = 0, format: UInt8 = 0, codec: UInt8 = 1, flags: UInt8 = 0,
                lo: Float, hi: Float, modelMs10: UInt16) {
        self.width = width; self.height = height; self.kind = kind; self.format = format; self.codec = codec
        self.flags = flags; self.lo = lo; self.hi = hi; self.modelMs10 = modelMs10
    }

    public func encoded() -> Data {
        var w = ByteWriter(capacity: Self.size)
        w.u16(width); w.u16(height); w.u8(kind); w.u8(format); w.u8(codec); w.u8(flags)
        w.f32(lo); w.f32(hi); w.u16(modelMs10); w.u16(0)
        return w.data
    }

    public static func decode(_ data: Data) throws -> DepthDataHeader {
        guard data.count >= size else { throw WireError.truncated(needed: size, available: data.count) }
        var r = ByteReader([UInt8](data.prefix(size)))
        let w = try r.u16(), h = try r.u16(), kind = try r.u8(), format = try r.u8(), codec = try r.u8(), flags = try r.u8()
        let lo = try r.f32(), hi = try r.f32(), ms = try r.u16()
        return DepthDataHeader(width: w, height: h, kind: kind, format: format, codec: codec, flags: flags, lo: lo, hi: hi, modelMs10: ms)
    }

    /// header ‖ pixel bytes.
    public static func pack(header: DepthDataHeader, pixels: Data) -> Data { header.encoded() + pixels }

    /// Splits a depth frame into its header and the (possibly compressed) pixel bytes.
    public static func unpack(_ data: Data) throws -> (DepthDataHeader, Data) {
        let h = try decode(data)
        return (h, Data(data.dropFirst(size)))
    }

    /// Dequantisation per spec: value = lo + (hi - lo) * q / 255, with hi <= lo treated as lo + 1e-6.
    public func dequantise(_ q: UInt8) -> Float {
        let h = hi > lo ? hi : lo + 1e-6
        return lo + (h - lo) * Float(q) / 255
    }

    /// Applies the DEFLATE_UP predictor to quantised pixels (before DEFLATE).
    public static func upPredict(_ q: [UInt8], width: Int, height: Int) -> [UInt8] {
        guard width > 0, height > 0, q.count == width * height else { return q }
        var f = q
        for x in stride(from: width - 1, through: 1, by: -1) { f[x] = q[x] &- q[x - 1] }
        for y in 1..<max(height, 1) where y < height {
            for x in 0..<width { f[y * width + x] = q[y * width + x] &- q[(y - 1) * width + x] }
        }
        return f
    }

    /// Inverse of `upPredict`.
    public static func upReconstruct(_ f: [UInt8], width: Int, height: Int) -> [UInt8] {
        guard width > 0, height > 0, f.count == width * height else { return f }
        var q = f
        for x in 1..<max(width, 1) where x < width { q[x] = q[x - 1] &+ f[x] }
        for y in 1..<max(height, 1) where y < height {
            for x in 0..<width { q[y * width + x] = q[(y - 1) * width + x] &+ f[y * width + x] }
        }
        return q
    }
}
