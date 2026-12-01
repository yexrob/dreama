@testable import DreamaNet
import DreamaProtocol
import Foundation
import XCTest

final class MultiScreenNetTests: XCTestCase {
    private func pairAndConnect(hostCaps: UInt32, clientCaps: UInt32,
                                conditioner: LinkConditioner? = nil,
                                extraSetup: [ExtraScreenInfo] = [],
                                maxExtraScreens: UInt8 = 0,
                                maxExtraScreensProvider: (@Sendable () -> UInt8)? = nil) async throws
        -> (DreamaServer, RecordingDelegate, DreamaClient, EventLog, URL) {
        let dir = try makeTempDirectory("multiscreen")
        let sDir = dir.appendingPathComponent("server", isDirectory: true)
        let cDir = dir.appendingPathComponent("client", isDirectory: true)
        let delegate = RecordingDelegate()
        delegate.startResult = .success(StreamSetup(
            videoCodec: 1, audioCodec: 1, width: 1920, height: 1080, fps: 60, initialBitrateKbps: 30_000,
            displayWidth: 1920, displayHeight: 1080, depthWidth: 512, depthHeight: 288, depthFps: 30,
            depthKind: 0, depthCodec: 1, audioConfig: Data([0x4f, 0x70]), extraScreens: extraSetup
        ))
        var scfg = ServerConfiguration(hostName: "Multi Mac", hostVersion: "1.1.0-test", hostCaps: hostCaps,
                                       stateDirectory: sDir, controlPort: 0, advertise: false)
        scfg.linkConditioner = conditioner
        scfg.maxExtraScreens = maxExtraScreens
        scfg.hostMaxExtraScreensProvider = maxExtraScreensProvider
        let server = try DreamaServer(configuration: scfg)
        server.delegate = delegate
        try server.start()

        let log = EventLog()
        let ccfg = DreamaClient.Configuration(deviceName: "Multi PICO", clientCaps: clientCaps, stateDirectory: cDir)
        let client = try DreamaClient(configuration: ccfg)
        client.eventHandler = { log.append($0) }

        let ack = try await client.connect(host: "127.0.0.1", port: server.controlPort)
        XCTAssertEqual(ack.minorVersion, DreamaConstants.protocolMinorVersion)
        XCTAssertEqual(ack.hostCaps, hostCaps)
        server.openPairing(durationSec: 30)
        _ = try await client.pair(pinProvider: pinFrom(delegate))
        return (server, delegate, client, log, dir)
    }

    func testThreeScreenDeliveryPointerAndMidSessionStatus() async throws {
        let extras = [
            ExtraScreenInfo(screenIndex: 1, created: true, videoCodec: 1, fps: 30,
                            width: 2560, height: 1440, displayWidth: 2560, displayHeight: 1440),
            ExtraScreenInfo(screenIndex: 2, created: true, videoCodec: 1, fps: 30,
                            width: 2560, height: 1440, displayWidth: 2560, displayHeight: 1440),
        ]
        let (server, delegate, client, log, dir) = try await pairAndConnect(
            hostCaps: HostCaps.hevc | HostCaps.opus | HostCaps.input | HostCaps.multiScreen,
            clientCaps: ClientCaps.hevc | ClientCaps.opus | ClientCaps.sendsInput | ClientCaps.multiScreen,
            extraSetup: extras
        )
        defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }

        let req = StartStreamRequest(extraScreens: 2, extraScreenFps: 30, extraScreenFlags: 0)
        let started = try await client.startStream(req)
        XCTAssertEqual(started.setup.extraScreens, extras)
        XCTAssertEqual(delegate.startRequests.last?.extraScreens, 2)
        XCTAssertEqual(delegate.startRequests.last?.extraScreenFps, 30)

        // Wait until the server learns the headset's UDP address (signalled by initial keyframe requests).
        let ready = await eventually(3) {
            (delegate.keyframeRequestsByScreen[0] ?? 0) >= 1 &&
            (delegate.keyframeRequestsByScreen[1] ?? 0) >= 1 &&
            (delegate.keyframeRequestsByScreen[2] ?? 0) >= 1
        }
        assertTrue(ready, "server must request initial IDR for all 3 active screens")

        // Submit frames concurrently across screens 0, 1, 2 with distinct payloads (and hasDepth ignored on 1, 2).
        for screen: UInt8 in 0...2 {
            for fid: UInt32 in 1...6 {
                let bytes = frameBytes(frameId: fid, size: 4200, salt: UInt32(screen) * 1000)
                server.submitVideo(VideoFrameOut(screenIndex: screen, frameId: fid,
                                                 captureTimeNs: UptimeRawClock.shared.nowNs(),
                                                 isKeyframe: fid == 1, hasDepth: true,
                                                 hasParameterSets: fid == 1, data: bytes))
            }
        }

        let gotAll = await eventually(5) {
            let s = client.statistics().videoFramesDeliveredPerScreen
            return (s[0] ?? 0) >= 6 && (s[1] ?? 0) >= 6 && (s[2] ?? 0) >= 6
        }
        assertTrue(gotAll, "all 3 screens should deliver 6 frames each: \(client.statistics().videoFramesDeliveredPerScreen)")

        for screen: UInt8 in 0...2 {
            let frames = log.video.filter { $0.screenIndex == screen }
            XCTAssertEqual(frames.map(\.frameId), [1, 2, 3, 4, 5, 6], "screen \(screen) frame order")
            for f in frames {
                XCTAssertEqual(f.data, frameBytes(frameId: f.frameId, size: 4200, salt: UInt32(screen) * 1000))
                if screen == 0 {
                    XCTAssertTrue(f.hasDepth)
                } else {
                    XCTAssertFalse(f.hasDepth, "secondary screens must never carry hasDepth")
                }
            }
        }

        // Send POINTER_MOVE_SCREEN and verify delegate receives it intact.
        client.send(input: .pointerMoveScreen(screen: 2, x: 12345, y: 54321))
        assertTrue(await eventually(2) { delegate.inputs.contains(.pointerMoveScreen(screen: 2, x: 12345, y: 54321)) })

        // Send mid-session SCREEN_STATUS unavailable for screen 2.
        let unavailable = ScreenStatus(screenIndex: 2, state: .unavailable, reason: .displayRemoved)
        server.sendScreenStatus(unavailable)
        assertTrue(await eventually(2) { log.screenStatuses.contains(unavailable) })
    }

    func testPerScreenNackAndKeyframeRouting() async throws {
        // 15 % packet loss forces NACK_SCREEN retransmits on secondary screens.
        let cond = LinkConditioner(dropRate: 0.15, seed: 42)
        let extras = [
            ExtraScreenInfo(screenIndex: 1, created: true, videoCodec: 1, fps: 30,
                            width: 1920, height: 1080, displayWidth: 1920, displayHeight: 1080),
        ]
        let (server, delegate, client, log, dir) = try await pairAndConnect(
            hostCaps: HostCaps.hevc | HostCaps.multiScreen,
            clientCaps: ClientCaps.hevc | ClientCaps.multiScreen,
            conditioner: cond,
            extraSetup: extras
        )
        defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }

        _ = try await client.startStream(StartStreamRequest(extraScreens: 1, extraScreenFps: 30))
        assertTrue(await eventually(3) { (delegate.keyframeRequestsByScreen[1] ?? 0) >= 1 })

        // Send multi-fragment frames on both screen 0 and screen 1.
        for fid: UInt32 in 1...15 {
            for screen: UInt8 in 0...1 {
                let forceIdr = fid == 1 || delegate.takeKeyframeRequest(screen: screen)
                server.submitVideo(VideoFrameOut(screenIndex: screen, frameId: fid,
                                                 captureTimeNs: UptimeRawClock.shared.nowNs(),
                                                 isKeyframe: forceIdr, hasDepth: false,
                                                 hasParameterSets: forceIdr,
                                                 data: frameBytes(frameId: fid, size: 6500, salt: UInt32(screen) * 500)))
            }
            try await Task.sleep(nanoseconds: 15_000_000)
        }

        assertTrue(await eventually(4) {
            let s = client.statistics().videoFramesDeliveredPerScreen
            return (s[0] ?? 0) >= 10 && (s[1] ?? 0) >= 10
        })
        XCTAssertGreaterThan(server.mediaStats()?.retransmits ?? 0, 0, "NACK / NACK_SCREEN retransmits should fire")

        // Explicit per-screen control keyframe request targets only screen 1.
        let before0 = delegate.keyframeRequestsByScreen[0] ?? 0
        let before1 = delegate.keyframeRequestsByScreen[1] ?? 0
        try await Task.sleep(nanoseconds: 120_000_000)
        client.requestKeyframe(screenIndex: 1)
        assertTrue(await eventually(2) { (delegate.keyframeRequestsByScreen[1] ?? 0) > before1 })
        XCTAssertEqual(delegate.keyframeRequestsByScreen[0] ?? 0, before0, "screen 1 keyframe request must not hit screen 0")
        XCTAssertFalse(log.video.filter { $0.screenIndex == 1 }.isEmpty)
    }

    func testManyScreensBeyondThreeAndAdvertisedMaxExtraScreens() async throws {
        // Request 5 extra screens (6 total screens) with partial failure on screen 5 (created=false).
        let extras: [ExtraScreenInfo] = [
            ExtraScreenInfo(screenIndex: 1, created: true, videoCodec: 1, fps: 30,
                            width: 1920, height: 1080, displayWidth: 1920, displayHeight: 1080),
            ExtraScreenInfo(screenIndex: 2, created: true, videoCodec: 1, fps: 30,
                            width: 1920, height: 1080, displayWidth: 1920, displayHeight: 1080),
            ExtraScreenInfo(screenIndex: 3, created: true, videoCodec: 1, fps: 30,
                            width: 1920, height: 1080, displayWidth: 1920, displayHeight: 1080),
            ExtraScreenInfo(screenIndex: 4, created: true, videoCodec: 1, fps: 30,
                            width: 1920, height: 1080, displayWidth: 1920, displayHeight: 1080),
            ExtraScreenInfo(screenIndex: 5, created: false, videoCodec: 0, fps: 0,
                            width: 0, height: 0, displayWidth: 0, displayHeight: 0),
        ]
        let (server, delegate, client, _, dir) = try await pairAndConnect(
            hostCaps: HostCaps.hevc | HostCaps.multiScreen,
            clientCaps: ClientCaps.hevc | ClientCaps.multiScreen,
            extraSetup: extras
        )
        defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }

        let started = try await client.startStream(StartStreamRequest(extraScreens: 5, extraScreenFps: 30))
        XCTAssertEqual(delegate.startRequests.last?.extraScreens, 5)
        XCTAssertEqual(started.setup.extraScreens.count, 5)
        XCTAssertEqual(started.setup.extraScreens.filter(\.created).map(\.screenIndex), [1, 2, 3, 4])

        assertTrue(await eventually(3) {
            (0...4).allSatisfy { (delegate.keyframeRequestsByScreen[UInt8($0)] ?? 0) >= 1 }
        })
        XCTAssertNil(delegate.keyframeRequestsByScreen[5], "uncreated screen 5 must not get keyframe requests")

        for screen: UInt8 in 0...4 {
            let bytes = frameBytes(frameId: 1, size: 2200, salt: UInt32(screen) * 700)
            server.submitVideo(VideoFrameOut(screenIndex: screen, frameId: 1,
                                             captureTimeNs: UptimeRawClock.shared.nowNs(),
                                             isKeyframe: true, hasDepth: false,
                                             hasParameterSets: true, data: bytes))
        }
        assertTrue(await eventually(4) {
            let s = client.statistics().videoFramesDeliveredPerScreen
            return (0...4).allSatisfy { (s[UInt8($0)] ?? 0) >= 1 }
        })
    }

    func testCapabilityGatingFallsBackToV1WhenEitherSideLacksMultiScreen() async throws {
        let extras = [
            ExtraScreenInfo(screenIndex: 1, created: true, videoCodec: 1, fps: 30,
                            width: 2560, height: 1440, displayWidth: 2560, displayHeight: 1440),
        ]
        // Case 1: Host advertises multiScreen, client does NOT (v1 client).
        do {
            let (server, delegate, client, _, dir) = try await pairAndConnect(
                hostCaps: HostCaps.hevc | HostCaps.multiScreen,
                clientCaps: ClientCaps.hevc | ClientCaps.sendsInput,
                extraSetup: extras
            )
            defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }
            let started = try await client.startStream(StartStreamRequest(extraScreens: 2, extraScreenFps: 60))
            XCTAssertEqual(delegate.startRequests.last?.extraScreens, 0)
            XCTAssertTrue(started.setup.extraScreens.isEmpty)
        }
        // Case 2: Client advertises multiScreen, host does NOT (e.g., disabled in Settings or unavailable).
        do {
            let (server, delegate, client, _, dir) = try await pairAndConnect(
                hostCaps: HostCaps.hevc | HostCaps.input,
                clientCaps: ClientCaps.hevc | ClientCaps.sendsInput | ClientCaps.multiScreen,
                extraSetup: extras
            )
            defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }
            let started = try await client.startStream(StartStreamRequest(extraScreens: 2, extraScreenFps: 60))
            XCTAssertEqual(delegate.startRequests.last?.extraScreens, 0)
            XCTAssertTrue(started.setup.extraScreens.isEmpty)
        }
    }

    func testClientDropScreenStatusNotifiesHostAndStopsMedia() async throws {
        let extras = [
            ExtraScreenInfo(screenIndex: 1, created: true, videoCodec: 1, fps: 30,
                            width: 1920, height: 1080, displayWidth: 1920, displayHeight: 1080),
            ExtraScreenInfo(screenIndex: 2, created: true, videoCodec: 1, fps: 30,
                            width: 1920, height: 1080, displayWidth: 1920, displayHeight: 1080),
        ]
        let (server, delegate, client, log, dir) = try await pairAndConnect(
            hostCaps: HostCaps.hevc | HostCaps.multiScreen,
            clientCaps: ClientCaps.hevc | ClientCaps.multiScreen,
            extraSetup: extras
        )
        defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }

        _ = try await client.startStream(StartStreamRequest(extraScreens: 2, extraScreenFps: 30))
        let gen = delegate.startGenerations.last ?? 0
        assertTrue(await eventually(3) {
            (delegate.keyframeRequestsByScreen[0] ?? 0) >= 1 &&
            (delegate.keyframeRequestsByScreen[1] ?? 0) >= 1 &&
            (delegate.keyframeRequestsByScreen[2] ?? 0) >= 1
        })

        // Client drops screen 2 due to MediaCodec failure -> server receives SCREEN_STATUS with matching generation.
        let drop = ScreenStatus(screenIndex: 2, state: .unavailable, reason: .decoderFailed)
        client.sendScreenStatus(drop)
        assertTrue(await eventually(2) {
            delegate.screenStatuses.contains { $0.0 == drop && $0.1 == gen }
        }, "host delegate must receive client SCREEN_STATUS drop with stream generation")

        // Server must keep connection alive (no BYE/disconnect) and stop forwarding screen 2 frames while screen 0/1 flow.
        server.submitVideo(VideoFrameOut(screenIndex: 0, frameId: 1, captureTimeNs: UptimeRawClock.shared.nowNs(),
                                         isKeyframe: true, hasDepth: false, hasParameterSets: true,
                                         data: frameBytes(frameId: 1, size: 1600, salt: 10)))
        server.submitVideo(VideoFrameOut(screenIndex: 1, frameId: 1, captureTimeNs: UptimeRawClock.shared.nowNs(),
                                         isKeyframe: true, hasDepth: false, hasParameterSets: true,
                                         data: frameBytes(frameId: 1, size: 1600, salt: 20)))
        server.submitVideo(VideoFrameOut(screenIndex: 2, frameId: 1, captureTimeNs: UptimeRawClock.shared.nowNs(),
                                         isKeyframe: true, hasDepth: false, hasParameterSets: true,
                                         data: frameBytes(frameId: 1, size: 1600, salt: 30)))
        assertTrue(await eventually(3) {
            let s = client.statistics().videoFramesDeliveredPerScreen
            return (s[0] ?? 0) >= 1 && (s[1] ?? 0) >= 1
        })
        XCTAssertEqual(client.statistics().videoFramesDeliveredPerScreen[2] ?? 0, 0,
                       "dropped screen 2 must not deliver frames")
        XCTAssertTrue(log.byes.isEmpty, "client SCREEN_STATUS must not disconnect session")
    }

    func testServerStartStreamClampsExtraScreensToConfiguredLimit() async throws {
        // Static configuration cap = 3
        do {
            let (server, delegate, client, _, dir) = try await pairAndConnect(
                hostCaps: HostCaps.hevc | HostCaps.multiScreen,
                clientCaps: ClientCaps.hevc | ClientCaps.multiScreen,
                maxExtraScreens: 3
            )
            defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }
            _ = try await client.startStream(StartStreamRequest(extraScreens: 12, extraScreenFps: 30))
            XCTAssertEqual(delegate.startRequests.last?.extraScreens, 3)
        }
        // Dynamic provider cap = 2
        do {
            let (server, delegate, client, _, dir) = try await pairAndConnect(
                hostCaps: HostCaps.hevc | HostCaps.multiScreen,
                clientCaps: ClientCaps.hevc | ClientCaps.multiScreen,
                maxExtraScreens: 10,
                maxExtraScreensProvider: { 2 }
            )
            defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }
            _ = try await client.startStream(StartStreamRequest(extraScreens: 9, extraScreenFps: 30))
            XCTAssertEqual(delegate.startRequests.last?.extraScreens, 2)
        }
        // Dynamic provider returning 0 (disabled) clamps to 0
        do {
            let (server, delegate, client, _, dir) = try await pairAndConnect(
                hostCaps: HostCaps.hevc | HostCaps.multiScreen,
                clientCaps: ClientCaps.hevc | ClientCaps.multiScreen,
                maxExtraScreens: 10,
                maxExtraScreensProvider: { 0 }
            )
            defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }
            _ = try await client.startStream(StartStreamRequest(extraScreens: 4, extraScreenFps: 30))
            XCTAssertEqual(delegate.startRequests.last?.extraScreens, 0)
        }
    }

    func testScreenArrangeCapabilityGatingAndDelivery() async throws {
        let extras = [
            ExtraScreenInfo(screenIndex: 1, created: true, videoCodec: 1, fps: 30,
                            width: 1920, height: 1080, displayWidth: 1920, displayHeight: 1080),
            ExtraScreenInfo(screenIndex: 2, created: true, videoCodec: 1, fps: 30,
                            width: 1920, height: 1080, displayWidth: 1920, displayHeight: 1080),
        ]
        let sample = ScreenArrange(entries: [
            ScreenArrangeEntry(screenIndex: 1, azCentiDeg: 3500, elCentiDeg: 0),
            ScreenArrangeEntry(screenIndex: 2, azCentiDeg: -2850, elCentiDeg: 1525),
        ])

        // 1. Both sides advertise multiScreen + screenArrange -> delivered intact
        do {
            let (server, delegate, client, log, dir) = try await pairAndConnect(
                hostCaps: HostCaps.hevc | HostCaps.multiScreen | HostCaps.screenArrange,
                clientCaps: ClientCaps.hevc | ClientCaps.multiScreen | ClientCaps.screenArrange,
                extraSetup: extras
            )
            defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }
            _ = try await client.startStream(StartStreamRequest(extraScreens: 2, extraScreenFps: 30))
            client.sendScreenArrange(sample)
            client.sendScreenArrange(ScreenArrange(entries: []))
            assertTrue(await eventually(2) { delegate.screenArranges.count >= 2 })
            XCTAssertEqual(delegate.screenArranges[0].0, sample)
            XCTAssertEqual(delegate.screenArranges[1].0, ScreenArrange(entries: []))
            XCTAssertTrue(log.byes.isEmpty)
        }

        // 2. Client lacks screenArrange (v1.1 client) -> server ignores SCREEN_ARRANGE, stream continues
        do {
            let (server, delegate, client, log, dir) = try await pairAndConnect(
                hostCaps: HostCaps.hevc | HostCaps.input | HostCaps.multiScreen | HostCaps.screenArrange,
                clientCaps: ClientCaps.hevc | ClientCaps.sendsInput | ClientCaps.multiScreen,
                extraSetup: extras
            )
            defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }
            _ = try await client.startStream(StartStreamRequest(extraScreens: 2, extraScreenFps: 30))
            client.sendScreenArrange(sample)
            // Send a subsequent input message as a fence to prove SCREEN_ARRANGE was processed and ignored
            client.send(input: .pointerMoveScreen(screen: 1, x: 1000, y: 2000))
            assertTrue(await eventually(2) { delegate.inputs.contains(.pointerMoveScreen(screen: 1, x: 1000, y: 2000)) })
            XCTAssertTrue(delegate.screenArranges.isEmpty, "v1.1 client must not trigger screenArrangeChanged")
            XCTAssertTrue(log.byes.isEmpty)
        }

        // 3. Server lacks screenArrange (v1.1 host) -> server ignores SCREEN_ARRANGE, stream continues
        do {
            let (server, delegate, client, log, dir) = try await pairAndConnect(
                hostCaps: HostCaps.hevc | HostCaps.input | HostCaps.multiScreen,
                clientCaps: ClientCaps.hevc | ClientCaps.sendsInput | ClientCaps.multiScreen | ClientCaps.screenArrange,
                extraSetup: extras
            )
            defer { client.disconnect(); server.stop(); try? FileManager.default.removeItem(at: dir) }
            _ = try await client.startStream(StartStreamRequest(extraScreens: 2, extraScreenFps: 30))
            client.sendScreenArrange(sample)
            client.send(input: .pointerMoveScreen(screen: 2, x: 3000, y: 4000))
            assertTrue(await eventually(2) { delegate.inputs.contains(.pointerMoveScreen(screen: 2, x: 3000, y: 4000)) })
            XCTAssertTrue(delegate.screenArranges.isEmpty, "v1.1 host must not trigger screenArrangeChanged")
            XCTAssertTrue(log.byes.isEmpty)
        }
    }
}
