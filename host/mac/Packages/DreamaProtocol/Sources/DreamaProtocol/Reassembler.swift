import Foundation

/// Tunables of the headset reference behaviour ("丢包、重传与关键帧", values adjustable per spec).
public struct ReceiverTuning: Sendable {
    /// Wait after detecting a sequence gap before the first NACK…
    public var nackInitialWaitNs: UInt64 = 3_000_000
    /// …or until this many further packets arrived.
    public var nackAfterPackets: Int = 2
    /// Re-request a gap every max(nackMinRetryNs, nackRetryRttFactor × rtt).
    public var nackMinRetryNs: UInt64 = 10_000_000
    public var nackRetryRttFactor: Double = 1.5
    /// At most this many NACKs per missing fragment.
    public var maxNacksPerFragment: Int = 3
    /// Abandon an incomplete frame max(abandonMinNs, abandonRttFactor × rtt) after its first fragment.
    public var abandonMinNs: UInt64 = 50_000_000
    public var abandonRttFactor: Double = 4.5
    /// KEYFRAME_REQUEST repeat interval while waiting for a keyframe.
    public var keyframeRequestIntervalNs: UInt64 = 100_000_000
    /// Bounds (frames buffered / tracked, sequence gap tracked individually).
    public var maxPendingFrames: Int = 128
    public var maxTrackedGap: Int = 4096
    public var maxFrameIdGap: UInt32 = 512

    public init() {}

    public func nackRetryNs(rttNs: UInt64) -> UInt64 { max(nackMinRetryNs, UInt64(Double(rttNs) * nackRetryRttFactor)) }
    public func abandonNs(rttNs: UInt64) -> UInt64 { max(abandonMinNs, UInt64(Double(rttNs) * abandonRttFactor)) }
}

/// A completely reassembled VIDEO or DEPTH frame.
public struct AssembledFrame: Equatable, Sendable {
    public var screenIndex: UInt8 = 0
    public var frameId: UInt32
    public var frameFlags: UInt8
    public var captureTimeNs: UInt64
    public var hostDelayUs: UInt32
    public var data: Data
    public var fragmentCount: Int
    public var retransmittedFragments: Int
    /// Local (receiver clock) arrival of the first fragment and of the completing fragment.
    public var firstFragmentAtNs: UInt64
    public var completedAtNs: UInt64

    public var isKeyframe: Bool { frameFlags & FrameFlags.keyframe != 0 }
    public var hasDepth: Bool { frameFlags & FrameFlags.hasDepth != 0 }
    public var hasParameterSets: Bool { frameFlags & FrameFlags.parameterSets != 0 }
}

/// Per-stream fragment bookkeeping: duplicate suppression, sequence gap tracking with NACK scheduling,
/// and frame assembly with abandonment. Used for both VIDEO (stream 1) and DEPTH (stream 2).
public final class FragmentAssembler {
    public let stream: UInt8
    public let tuning: ReceiverTuning

    private struct Missing {
        var detectedAtNs: UInt64
        var arrivalsAtDetection: UInt64
        var nacks: Int
        var lastNackNs: UInt64
    }

    private struct Partial {
        var header: FragmentHeader
        var seqBase: UInt32
        var chunk: Int
        var data: Data
        var have: [Bool]
        var received: Int
        var retransmitted: Int
        var firstArrivalNs: UInt64
        var hostDelayUs: UInt32
    }

    private var window = ReplayWindow(width: 16384)
    private var highestSeq: UInt32?
    private var missing: [UInt32: Missing] = [:]
    private var partials: [UInt32: Partial] = [:]
    private var arrivals: UInt64 = 0
    private var lastArrivalNs: UInt64?

    // Statistics (FEEDBACK fields for video).
    public private(set) var uniqueReceived: UInt64 = 0
    public private(set) var duplicates: UInt64 = 0
    public private(set) var lostFragments: UInt64 = 0
    public private(set) var malformed: UInt64 = 0
    public private(set) var nacksSent: UInt64 = 0
    public var highestSequence: UInt32 { highestSeq ?? 0 }
    public var missingCount: Int { missing.count }
    public var pendingFrameIds: [UInt32] { Array(partials.keys) }

    public init(stream: UInt8, tuning: ReceiverTuning = ReceiverTuning()) {
        self.stream = stream
        self.tuning = tuning
    }

    public func isPending(_ frameId: UInt32) -> Bool { partials[frameId] != nil }

    /// Ingests one fragment. `acceptFrame` false still records the sequence number (cancelling NACKs)
    /// but does not start or extend a frame (late fragments of frames nobody needs any more).
    /// Returns the completed frame, if this fragment completed one.
    public func ingest(_ packet: FragmentPacket, nowNs: UInt64, acceptFrame: (UInt32) -> Bool = { _ in true }) -> AssembledFrame? {
        let h = packet.header
        guard let expected = h.expectedDataLength(), packet.data.count == expected else {
            malformed &+= 1
            return nil
        }
        let seq = h.streamSeq
        guard seq >= UInt32(h.fragIndex) else { malformed &+= 1; return nil }
        let base = seq - UInt32(h.fragIndex)

        if let p = partials[h.frameId] {
            // All fragments of one frame must agree on the frame layout.
            if p.header.fragCount != h.fragCount || p.header.frameSize != h.frameSize || p.seqBase != base {
                malformed &+= 1
                return nil
            }
        }

        guard window.accept(UInt64(seq)) else {
            duplicates &+= 1
            return nil
        }
        arrivals &+= 1
        lastArrivalNs = nowNs
        uniqueReceived &+= 1
        trackSequence(seq: seq, base: base, nowNs: nowNs)

        guard acceptFrame(h.frameId) else { return nil }

        var p: Partial
        if let existing = partials[h.frameId] {
            p = existing
        } else {
            if partials.count >= tuning.maxPendingFrames, let oldest = partials.keys.min() {
                abandonPartial(oldest)
            }
            let chunk = FragmentHeader.chunkSize(frameSize: Int(h.frameSize), fragCount: Int(h.fragCount))
            p = Partial(header: h, seqBase: base, chunk: chunk, data: Data(count: Int(h.frameSize)),
                        have: [Bool](repeating: false, count: Int(h.fragCount)), received: 0, retransmitted: 0,
                        firstArrivalNs: nowNs, hostDelayUs: h.hostDelayUs)
        }
        let idx = Int(h.fragIndex)
        if p.have[idx] { return nil }
        p.have[idx] = true
        p.received += 1
        if h.isRetransmit { p.retransmitted += 1 }
        if h.fragIndex == 0 { p.hostDelayUs = h.hostDelayUs }
        p.header.frameFlags |= (h.frameFlags & ~FrameFlags.retransmit)
        if !packet.data.isEmpty {
            let start = idx * p.chunk
            p.data.replaceSubrange(start..<(start + packet.data.count), with: packet.data)
        }
        if p.received == Int(h.fragCount) {
            partials.removeValue(forKey: h.frameId)
            return AssembledFrame(screenIndex: p.header.screenIndex, frameId: h.frameId,
                                  frameFlags: p.header.frameFlags & ~FrameFlags.retransmit,
                                  captureTimeNs: p.header.captureTimeNs, hostDelayUs: p.hostDelayUs, data: p.data,
                                  fragmentCount: Int(h.fragCount), retransmittedFragments: p.retransmitted,
                                  firstFragmentAtNs: p.firstArrivalNs, completedAtNs: nowNs)
        }
        partials[h.frameId] = p
        return nil
    }

    private func trackSequence(seq: UInt32, base: UInt32, nowNs: UInt64) {
        if missing.removeValue(forKey: seq) != nil { return }
        guard let highest = highestSeq else {
            // First packet: the earlier fragments of its frame are known to exist.
            highestSeq = seq
            if base < seq { addMissing(from: base, to: seq, nowNs: nowNs) }
            return
        }
        if seq > highest {
            if seq > highest &+ 1 { addMissing(from: highest &+ 1, to: seq, nowNs: nowNs) }
            highestSeq = seq
        }
    }

    /// Marks `[from, to)` missing (bounded).
    private func addMissing(from: UInt32, to: UInt32, nowNs: UInt64) {
        guard to > from else { return }
        let gap = Int(to - from)
        let start = gap > tuning.maxTrackedGap ? to - UInt32(tuning.maxTrackedGap) : from
        var s = start
        while s < to {
            if !window.check(UInt64(s)) { s += 1; continue } // already received
            missing[s] = Missing(detectedAtNs: nowNs, arrivalsAtDetection: arrivals, nacks: 0, lastNackNs: 0)
            s += 1
        }
        // Hard cap on tracked gaps.
        if missing.count > tuning.maxTrackedGap {
            let excess = missing.count - tuning.maxTrackedGap
            for k in missing.keys.sorted().prefix(excess) { missing.removeValue(forKey: k); lostFragments &+= 1 }
        }
    }

    /// Runs timers: returns sequence numbers to NACK now and frame ids abandoned now.
    public func poll(nowNs: UInt64, rttNs: UInt64) -> (nack: [UInt32], abandoned: [UInt32]) {
        let retry = tuning.nackRetryNs(rttNs: rttNs)
        detectLostTail(nowNs: nowNs)
        var nack: [UInt32] = []
        var giveUp: [UInt32] = []
        for (seq, var m) in missing {
            if m.nacks == 0 {
                if nowNs.since(m.detectedAtNs) >= tuning.nackInitialWaitNs
                    || arrivals &- m.arrivalsAtDetection >= UInt64(tuning.nackAfterPackets) {
                    m.nacks = 1; m.lastNackNs = nowNs; missing[seq] = m; nack.append(seq)
                }
            } else if nowNs.since(m.lastNackNs) >= retry {
                if m.nacks < tuning.maxNacksPerFragment {
                    m.nacks += 1; m.lastNackNs = nowNs; missing[seq] = m; nack.append(seq)
                } else {
                    giveUp.append(seq)
                }
            }
        }
        for seq in giveUp {
            missing.removeValue(forKey: seq)
            // Fragments of a known frame are counted when that frame is abandoned.
            if !partials.values.contains(where: { seq >= $0.seqBase && seq < $0.seqBase &+ UInt32($0.header.fragCount) }) {
                lostFragments &+= 1
            }
        }
        if !nack.isEmpty { nacksSent &+= 1 }

        let abandonAfter = tuning.abandonNs(rttNs: rttNs)
        var abandoned: [UInt32] = []
        for (fid, p) in partials where nowNs.since(p.firstArrivalNs) >= abandonAfter {
            abandoned.append(fid)
        }
        abandoned.sort()
        for fid in abandoned { abandonPartial(fid) }
        return (nack.sorted(), abandoned)
    }

    /// A lost last fragment produces no sequence gap until the next frame arrives (a frame interval
    /// later). Every fragment carries fragCount, so once the stream has been quiet for the initial NACK
    /// wait, the not-yet-seen tail of a pending frame is treated as a gap detected at the last arrival
    /// (i.e. NACKed right away).
    private func detectLostTail(nowNs: UInt64) {
        guard let last = lastArrivalNs, let highest = highestSeq,
              nowNs.since(last) >= tuning.nackInitialWaitNs else { return }
        var end = highest
        for p in partials.values {
            let frameEnd = p.seqBase &+ UInt32(p.header.fragCount) &- 1
            if frameEnd > end && frameEnd &- highest <= UInt32(tuning.maxTrackedGap) { end = frameEnd }
        }
        guard end > highest else { return }
        addMissing(from: highest &+ 1, to: end &+ 1, nowNs: last)
        highestSeq = end
    }

    /// Drops pending frames with id < `frameId` (no longer needed), counting their missing fragments lost.
    public func dropFrames(below frameId: UInt32) {
        for fid in partials.keys where fid < frameId { abandonPartial(fid) }
    }

    public func dropFrame(_ frameId: UInt32) {
        if partials[frameId] != nil { abandonPartial(frameId) }
    }

    private func abandonPartial(_ frameId: UInt32) {
        guard let p = partials.removeValue(forKey: frameId) else { return }
        lostFragments &+= UInt64(Int(p.header.fragCount) - p.received)
        for i in 0..<Int(p.header.fragCount) where !p.have[i] {
            missing.removeValue(forKey: p.seqBase &+ UInt32(i))
        }
    }
}

/// Headset-side video receiver: fragment assembly + in-order delivery by frameId + keyframe gating.
///
/// - Frames are delivered strictly in frameId order.
/// - An abandoned frame (incomplete after max(50 ms, 4.5 × rtt)) stops delivery until the next keyframe;
///   meanwhile KEYFRAME_REQUEST is emitted immediately and then every 100 ms.
/// - Before the first keyframe nothing is delivered either.
public final class VideoReceiver {
    public struct PollResult {
        public var nacks: [NackPacket] = []
        public var keyframeRequest: KeyframeRequest?
        public var delivered: [AssembledFrame] = []
    }

    public let screenIndex: UInt8
    public let assembler: FragmentAssembler
    public let tuning: ReceiverTuning

    private var completed: [UInt32: AssembledFrame] = [:]
    private var placeholders: [UInt32: UInt64] = [:]
    private var abandonedIds = Set<UInt32>()
    private var nextFrameId: UInt32?
    private var maxSeenFrameId: UInt32?
    public private(set) var awaitingKeyframe = true
    private var keyframeNeeded = false
    private var lastKeyframeRequestNs: UInt64?
    private var requestId: UInt32 = 0

    public private(set) var lastDeliveredFrameId: UInt32 = 0
    public private(set) var framesDelivered: UInt64 = 0
    public private(set) var framesAbandoned: UInt64 = 0
    public private(set) var framesSkipped: UInt64 = 0
    public private(set) var keyframeRequestsSent: UInt64 = 0
    /// FEEDBACK.framesDropped: abandoned plus complete frames discarded while waiting for a keyframe.
    public var framesDropped: UInt64 { framesAbandoned + framesSkipped }

    public init(screenIndex: UInt8 = 0, tuning: ReceiverTuning = ReceiverTuning()) {
        self.screenIndex = screenIndex
        self.tuning = tuning
        assembler = FragmentAssembler(stream: 1, tuning: tuning)
    }

    /// Ingests a VIDEO fragment; returns frames that became deliverable.
    public func ingest(_ packet: FragmentPacket, nowNs: UInt64) -> [AssembledFrame] {
        let fid = packet.header.frameId
        if fid == 0 { return [] }
        let accept: (UInt32) -> Bool = { f in
            if let n = self.nextFrameId, f < n { return false }
            if self.completed[f] != nil || self.abandonedIds.contains(f) { return false }
            return true
        }
        let willAccept = accept(fid)
        if willAccept { notice(frameId: fid, nowNs: nowNs) }
        if let frame = assembler.ingest(packet, nowNs: nowNs, acceptFrame: accept) {
            placeholders.removeValue(forKey: frame.frameId)
            completed[frame.frameId] = frame
            if completed.count > tuning.maxPendingFrames, let oldest = completed.keys.min() {
                completed.removeValue(forKey: oldest)
                markAbandoned(oldest)
            }
        } else if willAccept && assembler.isPending(fid) {
            placeholders.removeValue(forKey: fid)
        }
        return drain(nowNs: nowNs)
    }

    /// Creates placeholders for frame ids skipped over (their fragments may all be lost).
    private func notice(frameId fid: UInt32, nowNs: UInt64) {
        guard let maxSeen = maxSeenFrameId else { maxSeenFrameId = fid; return }
        guard fid > maxSeen else { return }
        if fid - maxSeen > tuning.maxFrameIdGap {
            // Discontinuity: forget everything older and resynchronise on a keyframe.
            for f in placeholders.keys { markAbandoned(f) }
            placeholders.removeAll()
            enterAwaitingKeyframe()
        } else {
            var f = maxSeen + 1
            while f < fid {
                if completed[f] == nil && !assembler.isPending(f) { placeholders[f] = nowNs }
                f += 1
            }
        }
        maxSeenFrameId = fid
    }

    public func poll(nowNs: UInt64, rttNs: UInt64) -> PollResult {
        var result = PollResult()
        let (nackSeqs, abandoned) = assembler.poll(nowNs: nowNs, rttNs: rttNs)
        result.nacks = NackPacket.make(stream: 1, screenIndex: screenIndex, seqs: nackSeqs)
        for f in abandoned { markAbandoned(f) }
        let timeout = tuning.abandonNs(rttNs: rttNs)
        for (f, at) in placeholders where nowNs.since(at) >= timeout {
            placeholders.removeValue(forKey: f)
            markAbandoned(f)
        }
        result.delivered = drain(nowNs: nowNs)
        if awaitingKeyframe && keyframeNeeded {
            if lastKeyframeRequestNs == nil || nowNs.since(lastKeyframeRequestNs!) >= tuning.keyframeRequestIntervalNs {
                lastKeyframeRequestNs = nowNs
                requestId &+= 1
                keyframeRequestsSent &+= 1
                result.keyframeRequest = KeyframeRequest(lastGoodFrameId: lastDeliveredFrameId,
                                                         requestId: requestId,
                                                         screenIndex: screenIndex)
            }
        }
        return result
    }

    private func markAbandoned(_ f: UInt32) {
        if let n = nextFrameId, f < n { return }
        abandonedIds.insert(f)
        framesAbandoned &+= 1
        if abandonedIds.count > 4096, let m = abandonedIds.min() { abandonedIds.remove(m) }
    }

    private func enterAwaitingKeyframe() {
        if !awaitingKeyframe {
            awaitingKeyframe = true
            lastKeyframeRequestNs = nil
        }
        keyframeNeeded = true
    }

    private func drain(nowNs: UInt64) -> [AssembledFrame] {
        var out: [AssembledFrame] = []
        while true {
            if awaitingKeyframe {
                guard let k = completed.values.filter({ $0.isKeyframe }).map(\.frameId).min() else {
                    // A non-keyframe or a lost frame while waiting means we need a keyframe.
                    if !completed.isEmpty || !abandonedIds.isEmpty { keyframeNeeded = true }
                    break
                }
                for f in completed.keys where f < k {
                    completed.removeValue(forKey: f)
                    framesSkipped &+= 1
                }
                for f in placeholders.keys where f < k { placeholders.removeValue(forKey: f) }
                abandonedIds = abandonedIds.filter { $0 > k }
                assembler.dropFrames(below: k)
                awaitingKeyframe = false
                keyframeNeeded = false
                nextFrameId = k
                continue
            }
            guard let n = nextFrameId else { break }
            if let f = completed.removeValue(forKey: n) {
                out.append(f)
                lastDeliveredFrameId = n
                framesDelivered &+= 1
                nextFrameId = n &+ 1
                continue
            }
            if abandonedIds.remove(n) != nil {
                nextFrameId = n &+ 1
                enterAwaitingKeyframe()
                continue
            }
            // Frame n is not known at all although later frames exist (all of its fragments lost, or its
            // partial state was evicted): give it the usual abandonment deadline.
            if placeholders[n] == nil, !assembler.isPending(n), let maxSeen = maxSeenFrameId, maxSeen > n {
                placeholders[n] = nowNs
            }
            break
        }
        return out
    }
}

/// Headset-side depth receiver: assembly + NACK; delivers each completed depth frame newer than the last.
public final class DepthReceiver {
    public let assembler: FragmentAssembler
    public private(set) var lastDeliveredFrameId: UInt32 = 0
    public private(set) var framesDelivered: UInt64 = 0
    public private(set) var framesAbandoned: UInt64 = 0

    public init(tuning: ReceiverTuning = ReceiverTuning()) {
        assembler = FragmentAssembler(stream: 2, tuning: tuning)
    }

    public func ingest(_ packet: FragmentPacket, nowNs: UInt64) -> AssembledFrame? {
        let last = lastDeliveredFrameId
        guard let f = assembler.ingest(packet, nowNs: nowNs, acceptFrame: { $0 > last }) else { return nil }
        lastDeliveredFrameId = f.frameId
        framesDelivered &+= 1
        assembler.dropFrames(below: f.frameId)
        return f
    }

    public func poll(nowNs: UInt64, rttNs: UInt64) -> [NackPacket] {
        let (seqs, abandoned) = assembler.poll(nowNs: nowNs, rttNs: rttNs)
        framesAbandoned &+= UInt64(abandoned.count)
        return NackPacket.make(stream: 2, seqs: seqs)
    }
}
