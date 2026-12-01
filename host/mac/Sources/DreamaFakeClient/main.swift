import DreamaHostCore
import DreamaNet
import Foundation

// dreama-fake-client: a headset stand-in. Connects to a Dreama Host, pairs (PIN from --pin,
// --pin-file or stdin), starts a stream, decodes the video with VideoToolbox and reports latency,
// rates and loss recovery. Text summary on stdout, optional JSON.

let usage = """
usage: dreama-fake-client [--host 127.0.0.1] [--port 48100] [--pin 123456 | --pin-file PATH]
                          [--duration 30] [--warmup 2] [--width 1920] [--height 1080] [--fps 60]
                          [--codec hevc|h264|any] [--depth on|off] [--depth-size 512x288] [--depth-fps 0]
                          [--extra-screens 0..2] [--extra-fps 30|60] [--extra-normal]
                          [--aligned] [--max-bitrate 40000] [--loss PCT] [--state-dir PATH] [--json PATH]
                          [--verbose]
  --pin-file  wait for the file (written by `dreama-host-bench serve --pin-file`) and read the PIN
  --loss      drops PCT % of the datagrams this client sends (NACKs, feedback, pings); use
              `dreama-host-bench serve --loss` for downlink loss
"""

struct Args {
    var values: [String: String] = [:]
    var flags: Set<String> = []
    init(_ argv: [String]) throws {
        var i = 0
        let booleans: Set<String> = ["--aligned", "--extra-normal", "--verbose", "--help"]
        while i < argv.count {
            let a = argv[i]
            guard a.hasPrefix("--") else { throw CLIError("unexpected argument \(a)") }
            if booleans.contains(a) { flags.insert(a); i += 1; continue }
            guard i + 1 < argv.count else { throw CLIError("\(a) needs a value") }
            values[a] = argv[i + 1]
            i += 2
        }
    }
    func string(_ k: String, _ d: String) -> String { values[k] ?? d }
    func int(_ k: String, _ d: Int) throws -> Int {
        guard let v = values[k] else { return d }
        guard let n = Int(v) else { throw CLIError("\(k) must be an integer") }
        return n
    }
    func double(_ k: String, _ d: Double) throws -> Double {
        guard let v = values[k] else { return d }
        guard let n = Double(v) else { throw CLIError("\(k) must be a number") }
        return n
    }
    func size(_ k: String, _ d: (Int, Int)) throws -> (Int, Int) {
        guard let v = values[k] else { return d }
        let parts = v.lowercased().split(separator: "x").compactMap { Int($0) }
        guard parts.count == 2 else { throw CLIError("\(k) must be WxH") }
        return (parts[0], parts[1])
    }
}

struct CLIError: Error, CustomStringConvertible {
    let description: String
    init(_ d: String) { description = d }
}

func percentile(_ values: [Double], _ p: Double) -> Double? {
    guard !values.isEmpty else { return nil }
    let s = values.sorted()
    return s[min(s.count - 1, max(0, Int((Double(s.count) * p).rounded(.up)) - 1))]
}

func summary(_ values: [Double]) -> [String: Any] {
    guard !values.isEmpty else { return ["n": 0] }
    return ["n": values.count, "median": percentile(values, 0.5)!, "p95": percentile(values, 0.95)!,
            "max": values.max()!]
}

func fmt(_ name: String, _ values: [Double]) -> String {
    guard let m = percentile(values, 0.5), let p = percentile(values, 0.95) else { return "\(name): no samples" }
    return "\(name.padding(toLength: 26, withPad: " ", startingAt: 0)) median \(String(format: "%7.2f", m)) ms, "
        + "p95 \(String(format: "%7.2f", p)) ms (n=\(values.count))"
}

/// Signed milliseconds `b − a` for two nanosecond clock readings.
func ms(_ a: UInt64, _ b: UInt64) -> Double { Double(Int64(bitPattern: b &- a)) / 1e6 }

final class Collector: @unchecked Sendable {
    let lock = NSLock()
    let warmupEndNs: UInt64
    let decodeQueue = DispatchQueue(label: "dev.dreama.fakeclient.decode", qos: .userInteractive)
    var decoders: [UInt8: VideoDecoder] = [:]

    var videoFrames = 0, keyframes = 0, depthFrames = 0, audioPackets = 0
    var perScreenFrames: [UInt8: Int] = [:]
    var perScreenTotalFrames: [UInt8: Int] = [:]
    var perScreenKeyframes: [UInt8: Int] = [:]
    var perScreenBytes: [UInt8: Int] = [:]
    var perScreenDecodedMeasured: [UInt8: Int] = [:]
    var perScreenLastFrameId: [UInt8: UInt32] = [:]
    var perScreenOutOfOrder: [UInt8: Int] = [:]
    var screenStatuses: [ScreenStatus] = []
    /// Frames received after the warmup that decoded (the decoder's own counters cover the whole run).
    var decodedMeasured = 0
    var videoBytes = 0, depthBytes = 0, audioBytes = 0
    var hostDelayMs: [Double] = []
    var captureToCompleteMs: [Double] = []
    var captureToDecodedMs: [Double] = []
    var depthHostDelayMs: [Double] = []
    var depthLatencyMs: [Double] = []
    var depthModelMs: [Double] = []
    var hasDepthIds = Set<UInt32>()
    var videoIds = Set<UInt32>()
    var depthIds = Set<UInt32>()
    var depthWithoutVideo = 0
    var depthAfterVideo = 0
    var outOfOrder = 0
    var stopped: StopReason?
    var disconnected = false
    var stalls = 0
    var lastStatus: HostStatusSnapshot?
    var firstMeasuredNs: UInt64?
    var lastMeasuredNs: UInt64 = 0

    init(warmupEndNs: UInt64) { self.warmupEndNs = warmupEndNs }

    func handle(_ e: DreamaClientEvent) {
        let now = HostClock.nowNs()
        lock.lock(); defer { lock.unlock() }
        let measuring = now >= warmupEndNs
        if measuring {
            if firstMeasuredNs == nil { firstMeasuredNs = now }
            lastMeasuredNs = now
        }
        switch e {
        case .video(let v):
            let s = v.screenIndex
            perScreenTotalFrames[s, default: 0] += 1
            if s == 0 {
                videoIds.insert(v.frameId)
                if v.hasDepth { hasDepthIds.insert(v.frameId) }
            }
            let prevId = perScreenLastFrameId[s] ?? 0
            if v.frameId <= prevId {
                outOfOrder += 1
                perScreenOutOfOrder[s, default: 0] += 1
            }
            perScreenLastFrameId[s] = max(prevId, v.frameId)
            // the host clock offset turns local decode time into host time
            let offset = v.receivedCompleteAtNs.map { Int64(bitPattern: $0 &- v.receivedCompleteAtLocalNs) }
            if measuring {
                perScreenFrames[s, default: 0] += 1
                if v.isKeyframe { perScreenKeyframes[s, default: 0] += 1 }
                perScreenBytes[s, default: 0] += v.data.count
                if s == 0 {
                    videoFrames += 1
                    if v.isKeyframe { keyframes += 1 }
                    videoBytes += v.data.count
                    hostDelayMs.append(Double(v.hostDelayUs) / 1000)
                    if let done = v.receivedCompleteAtNs { captureToCompleteMs.append(ms(v.captureTimeNs, done)) }
                }
            }
            let data = v.data, capture = v.captureTimeNs
            decodeQueue.async { [self] in
                guard let decoder = decoders[s] else { return }
                let image = decoder.decode(data)
                let decodedLocal = HostClock.nowNs()
                guard image != nil, measuring else { return }
                lock.withLock {
                    perScreenDecodedMeasured[s, default: 0] += 1
                    if s == 0 {
                        decodedMeasured += 1
                        if let offset {
                            let decodedHost = UInt64(bitPattern: Int64(bitPattern: decodedLocal) &+ offset)
                            captureToDecodedMs.append(ms(capture, decodedHost))
                        }
                    }
                }
            }
        case .depth(let d):
            depthIds.insert(d.frameId)
            if measuring {
                if videoIds.contains(d.frameId) { depthAfterVideo += 1 }
                depthFrames += 1
                depthBytes += d.payload.count
                depthHostDelayMs.append(Double(d.hostDelayUs) / 1000)
                if let done = d.receivedCompleteAtNs { depthLatencyMs.append(ms(d.captureTimeNs, done)) }
                if let header = try? DepthPayload.parseHeader(d.payload) { depthModelMs.append(Double(header.modelMs10) / 10) }
            }
        case .audio(let a):
            if measuring {
                audioPackets += 1
                audioBytes += a.data.count
            }
        case .status(let s):
            lastStatus = s
        case .screenStatus(let st):
            screenStatuses.append(st)
        case .streamStopped(let r):
            stopped = r
        case .mediaStalled(let stalled):
            if stalled { stalls += 1 }
        case .bye:
            disconnected = true
        case .disconnected:
            disconnected = true
        }
    }

    func finish() {
        decodeQueue.sync {}
        lock.withLock {
            // depth for a frame whose video was never complete (lost / abandoned) or never promised
            depthWithoutVideo = depthIds.subtracting(hasDepthIds).count
        }
    }
}

func readPin(_ args: Args) async throws -> String {
    if let pin = args.values["--pin"] { return pin }
    if let path = args.values["--pin-file"] {
        // the bench writes the file while pairing is pending (mode 0600) and removes it afterwards
        let deadline = Date().addingTimeInterval(30)
        while Date() < deadline {
            if let text = try? String(contentsOfFile: path, encoding: .utf8) {
                let digits = text.filter(\.isNumber)
                if digits.count == 6 { return digits }
            }
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        throw CLIError("no PIN appeared in the PIN file within 30 s")
    }
    FileHandle.standardError.write(Data("输入 Mac 上显示的 PIN: ".utf8))
    guard let line = readLine() else { throw CLIError("no PIN on stdin") }
    return line
}

func run() async throws -> Int32 {
    let args = try Args(Array(CommandLine.arguments.dropFirst()))
    if args.flags.contains("--help") {
        print(usage)
        return 0
    }
    if args.flags.contains("--verbose") { DreamaLog.setEchoToStderr(true) }
    let host = args.string("--host", "127.0.0.1")
    let port = UInt16(try args.int("--port", Int(DreamaConstants.defaultControlPort)))
    let duration = try args.double("--duration", 30)
    let warmup = try args.double("--warmup", min(2, duration / 4))
    let width = try args.int("--width", 1920), height = try args.int("--height", 1080), fps = try args.int("--fps", 60)
    let (depthW, depthH) = try args.size("--depth-size", (512, 288))
    let depthOn = args.string("--depth", "on") != "off"
    let extraScreens = max(0, min(Int(UInt8.max), try args.int("--extra-screens", 0)))
    let extraFps = try args.int("--extra-fps", 30)
    let extraNormal = args.flags.contains("--extra-normal")
    let aligned = args.flags.contains("--aligned")
    let loss = try args.double("--loss", 0)
    let codecs: UInt8
    switch args.string("--codec", "any") {
    case "hevc": codecs = 0b01
    case "h264": codecs = 0b10
    case "any": codecs = 0b11
    default: throw CLIError("--codec must be hevc, h264 or any")
    }

    let stateDir: URL
    if let path = args.values["--state-dir"] {
        stateDir = URL(fileURLWithPath: path, isDirectory: true)
    } else {
        stateDir = FileManager.default.temporaryDirectory.appendingPathComponent("dreama-fake-client-\(UUID().uuidString)")
    }
    try FileManager.default.createDirectory(at: stateDir, withIntermediateDirectories: true,
                                            attributes: [.posixPermissions: 0o700])
    var caps = ClientCaps.opus | ClientCaps.aacLC | ClientCaps.aacELD | ClientCaps.sendsInput | ClientCaps.multiScreen
    if codecs & 1 != 0 { caps |= ClientCaps.hevc }
    if codecs & 2 != 0 { caps |= ClientCaps.h264 }
    if depthOn { caps |= ClientCaps.depthKind0 }
    var configuration = DreamaClient.Configuration(deviceName: "dreama-fake-client", clientCaps: caps, stateDirectory: stateDir)
    configuration.logger = FakeClientLogger(verbose: args.flags.contains("--verbose"))
    if loss > 0 { configuration.uplinkConditioner = LinkConditioner(dropRate: loss / 100, seed: 7) }
    let client = try DreamaClient(configuration: configuration)

    let ack = try await client.connect(host: host, port: port)
    print("connected to \(ack.hostName) \(ack.hostVersion), host caps 0x\(String(ack.hostCaps, radix: 16)), "
          + "minor v\(ack.minorVersion), paired \(ack.paired)")
    if !ack.paired {
        do {
            _ = try await client.pair { _ in try? await readPin(args) }
        } catch DreamaClientError.pairingFailed(.notOpen, _) {
            print("pairing is not open on the Mac: choose 配对新头显… in its menu, then run again")
            throw DreamaClientError.pairingFailed(.notOpen, retryAfterSec: 0)
        }
        print("paired")
    }

    var flags: UInt8 = StartStreamRequest.Flag.input
    if depthOn { flags |= StartStreamRequest.Flag.depth }
    if aligned { flags |= StartStreamRequest.Flag.alignedDepth }
    let extraFlags: UInt8 = extraNormal ? StartStreamRequest.ExtraScreenFlag.normalResolution : 0
    let request = StartStreamRequest(videoCodecs: codecs, audioCodecs: 0b111, flags: flags,
                                     maxWidth: UInt16(width), maxHeight: UInt16(height), fps: UInt16(fps),
                                     maxBitrateKbps: UInt32(try args.int("--max-bitrate", 40_000)),
                                     depthWidth: UInt16(depthW), depthHeight: UInt16(depthH),
                                     depthFps: UInt16(try args.int("--depth-fps", 0)),
                                     extraScreens: UInt8(extraScreens),
                                     extraScreenFps: UInt8(extraScreens > 0 ? extraFps : 0),
                                     extraScreenFlags: extraFlags)
    let startedAt = HostClock.nowNs()
    let collector = Collector(warmupEndNs: startedAt + UInt64(warmup * 1e9))
    client.eventHandler = { collector.handle($0) }
    let started = try await client.startStream(request)
    let s = started.setup
    let videoCodec: VideoCodec = s.videoCodec == 2 ? .h264 : .hevc
    collector.decodeQueue.sync {
        collector.decoders[0] = VideoDecoder(codec: videoCodec)
        for extra in s.extraScreens where extra.created {
            let c: VideoCodec = extra.videoCodec == 2 ? .h264 : .hevc
            collector.decoders[extra.screenIndex] = VideoDecoder(codec: c)
        }
    }
    let codecName = videoCodec.description
    let audioName = ["none", "Opus", "AAC-LC", "AAC-ELD"][Int(min(s.audioCodec, 3))]
    print("stream \(s.width)x\(s.height)@\(s.fps) \(codecName) \(s.initialBitrateKbps) kbps, display "
          + "\(s.displayWidth)x\(s.displayHeight), audio \(audioName) \(s.audioFrameSamples) samples, depth "
          + (s.depthWidth > 0 ? "\(s.depthWidth)x\(s.depthHeight) codec \(s.depthCodec)" : "off")
          + (aligned ? ", aligned" : "")
          + (s.extraScreens.isEmpty ? "" : ", extraScreens=\(s.extraScreens.filter(\.created).count)/\(s.extraScreens.count)"))
    for extra in s.extraScreens {
        let cname = extra.videoCodec == 2 ? "H.264" : (extra.videoCodec == 1 ? "HEVC" : "none")
        print("  extra screen \(extra.screenIndex): created=\(extra.created) \(extra.width)x\(extra.height)@\(extra.fps) \(cname)")
    }

    let end = startedAt + UInt64(duration * 1e9)
    while HostClock.nowNs() < end {
        try await Task.sleep(nanoseconds: 100_000_000)
        if collector.lock.withLock({ collector.stopped != nil || collector.disconnected }) { break }
    }
    let stats = client.statistics()
    client.eventHandler = nil
    client.disconnect()
    collector.finish()

    let c = collector
    let perScreenDecodedWhole: [UInt8: (decoded: Int, failed: Int)] = c.decodeQueue.sync {
        c.decoders.mapValues { ($0.decodedFrames, $0.failedFrames) }
    }
    let decoded = perScreenDecodedWhole[0]?.decoded ?? 0
    let decodeFailures = perScreenDecodedWhole[0]?.failed ?? 0
    return try c.lock.withLock { () throws -> Int32 in
    let measuredS = max(0.001, Double(c.lastMeasuredNs &- (c.firstMeasuredNs ?? c.lastMeasuredNs)) / 1e9)
    func kbps(_ bytes: Int) -> Double { Double(bytes) * 8 / measuredS / 1000 }

    print("video  \(c.videoFrames) frames, \(String(format: "%.1f", Double(c.videoFrames) / measuredS)) fps, "
          + "\(String(format: "%.0f", kbps(c.videoBytes))) kbps, keyframes \(c.keyframes), decoded \(c.decodedMeasured), "
          + "whole run decoded \(decoded) / failed \(decodeFailures), out of order \(c.outOfOrder)")
    for extra in s.extraScreens where extra.created {
        let idx = extra.screenIndex
        let f = c.perScreenFrames[idx] ?? 0
        let b = c.perScreenBytes[idx] ?? 0
        let kf = c.perScreenKeyframes[idx] ?? 0
        let dMeas = c.perScreenDecodedMeasured[idx] ?? 0
        let dWhole = perScreenDecodedWhole[idx]?.decoded ?? 0
        let dFail = perScreenDecodedWhole[idx]?.failed ?? 0
        let ooo = c.perScreenOutOfOrder[idx] ?? 0
        print("screen\(idx) \(f) frames, \(String(format: "%.1f", Double(f) / measuredS)) fps, "
              + "\(String(format: "%.0f", kbps(b))) kbps, keyframes \(kf), decoded \(dMeas), "
              + "whole run decoded \(dWhole) / failed \(dFail), out of order \(ooo)")
    }
    print(fmt("video hostDelayUs", c.hostDelayMs))
    print(fmt("capture→complete (client)", c.captureToCompleteMs))
    print(fmt("capture→decoded", c.captureToDecodedMs))
    print("depth  \(c.depthFrames) frames, \(String(format: "%.1f", Double(c.depthFrames) / measuredS)) fps, "
          + "\(String(format: "%.0f", kbps(c.depthBytes))) kbps, without video \(c.depthWithoutVideo), "
          + "after its video \(c.depthAfterVideo)")
    print(fmt("depth hostDelayUs", c.depthHostDelayMs))
    print(fmt("depth capture→complete", c.depthLatencyMs))
    print(fmt("depth model", c.depthModelMs))
    print("audio  \(c.audioPackets) packets, \(String(format: "%.0f", kbps(c.audioBytes))) kbps")
    print("net    NACK packets \(stats.nackPacketsSent), retransmitted fragments \(stats.retransmittedFragments), "
          + "lost fragments \(stats.videoLostFragments), abandoned \(stats.videoFramesAbandoned), "
          + "keyframe requests \(stats.keyframeRequestsSent), stalls \(c.stalls), clock rtt "
          + (stats.clockRttNs.map { String(format: "%.2f ms", Double($0) / 1e6) } ?? "n/a"))
    if let r = c.stopped { print("host stopped the stream: reason \(r.rawValue)") }

    if let path = args.values["--json"] {
        var json: [String: Any] = [
            "config": ["width": Int(s.width), "height": Int(s.height), "fps": Int(s.fps), "codec": codecName,
                       "audio": audioName, "depth": depthOn, "aligned": aligned, "lossPct": loss,
                       "durationS": duration, "warmupS": warmup, "depthWidth": Int(s.depthWidth),
                       "depthHeight": Int(s.depthHeight), "initialBitrateKbps": Int(s.initialBitrateKbps)],
            "measuredS": measuredS,
            "video": ["frames": c.videoFrames, "fps": Double(c.videoFrames) / measuredS, "kbps": kbps(c.videoBytes),
                      "keyframes": c.keyframes, "decoded": c.decodedMeasured, "decodedWholeRun": decoded,
                      "decodeFailures": decodeFailures,
                      "outOfOrder": c.outOfOrder],
            "hostDelayMs": summary(c.hostDelayMs),
            "captureToCompleteMs": summary(c.captureToCompleteMs),
            "captureToDecodedMs": summary(c.captureToDecodedMs),
            "depth": ["frames": c.depthFrames, "fps": Double(c.depthFrames) / measuredS, "kbps": kbps(c.depthBytes),
                      "withoutVideo": c.depthWithoutVideo, "afterItsVideo": c.depthAfterVideo],
            "depthHostDelayMs": summary(c.depthHostDelayMs),
            "depthLatencyMs": summary(c.depthLatencyMs),
            "depthModelMs": summary(c.depthModelMs),
            "audio": ["packets": c.audioPackets, "kbps": kbps(c.audioBytes)],
            "net": ["nackPackets": stats.nackPacketsSent, "retransmittedFragments": stats.retransmittedFragments,
                    "lostFragments": stats.videoLostFragments, "abandonedFrames": stats.videoFramesAbandoned,
                    "keyframeRequests": stats.keyframeRequestsSent, "stalls": c.stalls,
                    "clockRttMs": stats.clockRttNs.map { Double($0) / 1e6 } ?? -1]
        ]
        if let status = c.lastStatus {
            json["lastStatus"] = ["flags": Int(status.flags), "bitrateKbps": Int(status.bitrateKbps),
                                  "fps": Double(status.fps10) / 10, "depthFps": Double(status.depthFps10) / 10,
                                  "encodeMs": Double(status.encodeMs10) / 10, "depthMs": Double(status.depthMs10) / 10]
        }
        let data = try JSONSerialization.data(withJSONObject: json, options: [.prettyPrinted, .sortedKeys])
        try data.write(to: URL(fileURLWithPath: path))
        print("wrote \(path)")
    }
    if args.values["--state-dir"] == nil { try? FileManager.default.removeItem(at: stateDir) }
    if extraScreens > 0 {
        let createdExtras = s.extraScreens.filter(\.created)
        guard createdExtras.count == extraScreens else {
            FileHandle.standardError.write(Data("expected \(extraScreens) extra screens, got \(createdExtras.count)\n".utf8))
            return 4
        }
        for extra in createdExtras {
            let d = perScreenDecodedWhole[extra.screenIndex]?.decoded ?? 0
            if d == 0 {
                FileHandle.standardError.write(Data("extra screen \(extra.screenIndex) decoded 0 frames\n".utf8))
                return 5
            }
        }
    }
    return decoded > 0 ? 0 : 3
    }
}

final class FakeClientLogger: DreamaLogger, @unchecked Sendable {
    let verbose: Bool
    init(verbose: Bool) { self.verbose = verbose }
    func log(_ level: DreamaLogLevel, _ category: String, _ message: @autoclosure () -> String) {
        guard verbose || level >= .warning else { return }
        FileHandle.standardError.write(Data("depth3d: [\(category)] \(message())\n".utf8))
    }
}

let exitCode: Int32
do {
    exitCode = try await run()
} catch {
    FileHandle.standardError.write(Data("dreama-fake-client: \(error)\n".utf8))
    exitCode = 1
}
exit(exitCode)
