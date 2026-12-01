import Foundation

/// Host-side store of recently sent VIDEO / DEPTH fragments for NACK-driven retransmission.
///
/// - Keeps fragments for `retentionNs` (300 ms) after their first transmission.
/// - A fragment is re-sent at most once per `max(10 ms, rtt)`.
/// - Retransmits keep the original `streamSeq` and set `frameFlags.bit1`; the caller seals them with a
///   fresh counter.
public final class RetransmitBuffer {
    public static let minResendIntervalNs: UInt64 = 10_000_000
    /// Upper bound on sequence lookups per NACK so a hostile NACK cannot make us spin.
    public static let maxLookupsPerNack = 8192

    private struct Entry {
        var payload: Data
        var frameId: UInt32
        var sentAtNs: UInt64
        var lastResentNs: UInt64?
    }

    private struct StreamKey: Hashable {
        var stream: UInt8
        var screenIndex: UInt8
    }

    private struct Stream {
        var entries: [UInt32: Entry] = [:]
        var order: [(seq: UInt32, sentAt: UInt64)] = []
        var head = 0
    }

    public let retentionNs: UInt64
    public let maxEntriesPerStream: Int
    private var streams: [StreamKey: Stream] = [:]

    public private(set) var retransmitCount: UInt64 = 0

    public init(retentionNs: UInt64 = DreamaConstants.retransmitRetentionNs, maxEntriesPerStream: Int = 32768) {
        self.retentionNs = retentionNs
        self.maxEntriesPerStream = maxEntriesPerStream
    }

    public func count(stream: UInt8, screenIndex: UInt8 = 0) -> Int {
        streams[StreamKey(stream: stream, screenIndex: screenIndex)]?.entries.count ?? 0
    }

    /// Records a fragment payload (fragment header + data, exactly as first sent).
    public func store(stream: UInt8, screenIndex: UInt8 = 0, seq: UInt32, frameId: UInt32, payload: Data, nowNs: UInt64) {
        let key = StreamKey(stream: stream, screenIndex: screenIndex)
        var s = streams[key] ?? Stream()
        purge(&s, nowNs: nowNs)
        if s.entries.count >= maxEntriesPerStream, s.head < s.order.count {
            s.entries.removeValue(forKey: s.order[s.head].seq)
            s.head += 1
        }
        s.entries[seq] = Entry(payload: payload, frameId: frameId, sentAtNs: nowNs, lastResentNs: nil)
        s.order.append((seq, nowNs))
        compact(&s)
        streams[key] = s
    }

    /// Returns patched payloads (retransmit flag set) for every requested fragment still retained and not
    /// re-sent within `max(10 ms, rtt)`. `minFrameId`: fragments of older frames are skipped (depth rule).
    public func retransmits(for nack: NackPacket, rttNs: UInt64, nowNs: UInt64, minFrameId: UInt32? = nil) -> [Data] {
        let key = StreamKey(stream: nack.stream, screenIndex: nack.screenIndex)
        guard var s = streams[key] else { return [] }
        purge(&s, nowNs: nowNs)
        let interval = max(Self.minResendIntervalNs, rttNs)
        var out: [Data] = []
        var lookups = 0
        outer: for range in nack.ranges {
            var i: UInt32 = 0
            while i < UInt32(range.count) {
                lookups += 1
                if lookups > Self.maxLookupsPerNack { break outer }
                let seq = range.firstSeq &+ i
                i += 1
                guard var e = s.entries[seq] else { continue }
                if let min = minFrameId, e.frameId < min { continue }
                if let last = e.lastResentNs, nowNs.since(last) < interval { continue }
                e.lastResentNs = nowNs
                s.entries[seq] = e
                var p = e.payload
                if p.count > FragmentHeader.frameFlagsOffset {
                    let idx = p.startIndex + FragmentHeader.frameFlagsOffset
                    p[idx] = p[idx] | FrameFlags.retransmit
                }
                out.append(p)
            }
        }
        retransmitCount &+= UInt64(out.count)
        streams[key] = s
        return out
    }

    public func removeAll() { streams.removeAll() }

    private func purge(_ s: inout Stream, nowNs: UInt64) {
        while s.head < s.order.count, nowNs.since(s.order[s.head].sentAt) > retentionNs {
            let seq = s.order[s.head].seq
            if let e = s.entries[seq], e.sentAtNs == s.order[s.head].sentAt { s.entries.removeValue(forKey: seq) }
            s.head += 1
        }
        compact(&s)
    }

    private func compact(_ s: inout Stream) {
        if s.head > 4096 && s.head * 2 > s.order.count {
            s.order.removeFirst(s.head)
            s.head = 0
        }
    }
}
