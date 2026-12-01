package com.limelight.local.dreamahost

import com.limelight.local.dreamahost.DreamaTestSupport.bytes
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** Every test vector in docs/specs/dreama-host-protocol.md ("测试向量"), byte for byte. */
class DreamaWireGoldenTest {

    @Test
    fun helloVector() {
        val expected = bytes("00 00 00 15 01 44 52 4d 48 00 01 00 01 00 00 00 a7 00 06 50 49 43 4f 20 34")
        val msg = ControlMessage.Hello(1, 1, 0xa7, "PICO 4")
        assertArrayEquals(expected, ControlCodec.frame(msg))
        val decoded = ControlFrameDecoder().feed(expected).single()
        assertEquals(msg, decoded)
    }

    @Test
    fun pingPongVectorsAndClockMath() {
        val ping = bytes("00 00 00 0d 20 00 00 00 03 00 00 00 01 2a 05 f2 00")
        val pong = bytes("00 00 00 1d 21 00 00 00 03 00 00 00 01 2a 05 f2 00 00 00 00 02 18 74 ea 90 00 00 00 02 18 76 71 30")
        assertArrayEquals(ping, ControlCodec.frame(ControlMessage.Ping(3, 5_000_000_000L)))
        assertArrayEquals(pong, ControlCodec.frame(ControlMessage.Pong(3, 5_000_000_000L, 9_000_250_000L, 9_000_350_000L)))
        // The media channel carries the same payloads.
        assertArrayEquals(ping.copyOfRange(5, ping.size), UdpPingCodec.encodePing(3, 5_000_000_000L))
        assertArrayEquals(pong.copyOfRange(5, pong.size),
            UdpPingCodec.encodePong(3, 5_000_000_000L, 9_000_250_000L, 9_000_350_000L))

        val p = ControlFrameDecoder().feed(pong).single() as ControlMessage.Pong
        val sample = ClockSync.compute(p.t0, p.t1, p.t2, 5_002_100_000L)!!
        assertEquals(2_000_000L, sample.rttNs)
        assertEquals(3_999_250_000L, sample.offsetNs)

        val sync = ClockSync()
        val id = sync.newPing(5_000_000_000L)
        assertEquals(true, sync.onPong(id, p.t0, p.t1, p.t2, 5_002_100_000L))
        assertEquals(3_999_250_000L, sync.offsetNs)
        assertEquals(2_000_000L, sync.minRttNs)
    }

    @Test
    fun audioDatagramVector() {
        val key = ByteArray(32) { it.toByte() }
        val header = bytes("01 03 00 00 01 02 03 04 00 00 00 00 00 00 00 05")
        val plain = bytes("00 00 00 09 00 00 00 00 3b 9a ca 00 01 e0 4f 50 55 53")
        val cipher = bytes("be 86 6d 1c 6e a6 95 6e d8 ea 43 e3 22 ef 3e ba 2c c4")
        val tag = bytes("04 44 88 c6 8c ba 1d e7 fd db 3c 10 59 11 6b be")
        val datagram = header + cipher + tag

        assertArrayEquals(plain, AudioPayload(9, 1_000_000_000L, 480, "OPUS".toByteArray()).encode())

        // Mac → headset is direction 1; sealing reproduces the vector exactly.
        val sealed = MediaSealer(key, 0x01020304L, DreamaProtocol.DIRECTION_HOST_TO_HEADSET)
            .sealWithCounter(MediaType.AUDIO, plain, 5)
        assertArrayEquals(datagram, sealed)

        val opener = MediaOpener(key, 0x01020304L, DreamaProtocol.DIRECTION_HOST_TO_HEADSET)
        val packet = opener.open(datagram, 0, datagram.size)
        assertNotNull(packet)
        assertEquals(MediaType.AUDIO, packet!!.type)
        assertEquals(5L, packet.counter)
        assertArrayEquals(plain, packet.payload)
        val audio = AudioPayload.decode(packet.payload)
        assertEquals(9L, audio.streamSeq)
        assertEquals(1_000_000_000L, audio.captureTimeNs)
        assertEquals(480, audio.samples)
        assertArrayEquals("OPUS".toByteArray(), audio.data)

        // The same bytes do not open as headset → Mac traffic (direction 2 nonce).
        val wrongDirection = MediaOpener(key, 0x01020304L, DreamaProtocol.DIRECTION_HEADSET_TO_HOST)
        assertNull(wrongDirection.open(datagram, 0, datagram.size))
        assertEquals(MediaDrop.AUTH_FAILED, wrongDirection.lastDrop)
    }

    @Test
    fun pairingCommitmentVectors() {
        val fpC = ByteArray(32) { 0x11 }
        val fpH = ByteArray(32) { 0x22 }
        val na = ByteArray(16) { 0x33 }
        val nb = ByteArray(16) { 0x44 }
        val pin = PairingCommitments.parsePin("123456")!!
        assertEquals(123456, pin)
        assertEquals(0, PairingCommitments.bit(pin, 0))
        assertEquals(1, PairingCommitments.bit(pin, 6))
        assertArrayEquals(
            bytes("90 98 97 f3 59 32 cb e1 56 77 31 fe 46 f4 92 a6 5d 59 41 6a 8f 12 06 6e 86 1b 45 b0 39 71 86 0e"),
            PairingCommitments.headset(na, fpC, fpH, 0, PairingCommitments.bit(pin, 0)),
        )
        assertArrayEquals(
            bytes("f2 31 99 15 e7 3e a3 31 e3 da 43 ee 29 15 5a 45 3c 06 c3 41 e3 87 6c 5a e4 f6 d0 32 51 84 d5 57"),
            PairingCommitments.host(nb, fpC, fpH, 0, PairingCommitments.bit(pin, 0)),
        )
        assertArrayEquals(
            bytes("97 22 eb 33 29 5a c0 d8 28 d3 cb 1e c0 c0 db 8a 14 a0 ee 53 02 87 cc 1e 7e be 85 45 a7 8a 91 f9"),
            PairingCommitments.headset(na, fpC, fpH, 6, PairingCommitments.bit(pin, 6)),
        )
    }

    @Test
    fun depthVectors() {
        val q = bytes("00 0a 14 1e 05 0f 19 23 ff 00 80 40")
        val up = bytes("00 0a 0a 0a 05 05 05 05 fa f1 67 1d")
        val deflate = bytes("63 e0 e2 e2 62 05 82 5f 1f d3 65 01")
        assertArrayEquals(up, DepthCodec.filterUp(q, 4, 3))
        assertArrayEquals(deflate, DreamaTestSupport.deflateRaw(up, 6))
        val inflated = DepthCodec.inflateExact(deflate, 0, deflate.size, 12)
        assertArrayEquals(up, inflated)
        DepthCodec.unfilterUp(inflated, 4, 3)
        assertArrayEquals(q, inflated)

        val data = bytes("00 04 00 03 00 00 01 00 3e 80 00 00 40 20 00 00 00 dd 00 00") + deflate
        val header = DepthDataHeader(4, 3, 0, 0, 1, 0, 0.25f, 2.5f, 221).encode()
        assertArrayEquals(data.copyOfRange(0, 20), header)
        val frame = DepthCodec.decode(77, data)
        assertEquals(77L, frame.frameId)
        assertEquals(4, frame.width)
        assertEquals(3, frame.height)
        assertEquals(0, frame.kind)
        assertEquals(0.25f, frame.lo)
        assertEquals(2.5f, frame.hi)
        assertEquals(221, frame.modelMs10)
        assertArrayEquals(q, frame.q)
        assertEquals(2.5f, frame.value(8), 1e-6f) // q = 255 → hi
        assertEquals(0.25f, frame.value(0), 0f)
    }

    @Test
    fun multiScreenV1_1Vectors() {
        // HELLO_ACK with multiScreen capability and maxExtraScreens=14
        val helloAckExpected = bytes(
            "00 00 00 1e 02 " +
                "44 52 4d 48 00 01 00 00 08 3f 01 01 " +
                "00 02 68 31 00 03 4d 61 63 00 03 31 2e 31 " +
                "00 01 0e"
        )
        val helloAckMsg = ControlMessage.HelloAck(
            version = 1, hostCaps = 0x0000_083fL, paired = true,
            hostId = "h1", hostName = "Mac", hostVersion = "1.1",
            minorVersion = 1, maxExtraScreens = 14,
        )
        assertArrayEquals(helloAckExpected, ControlCodec.frame(helloAckMsg))
        assertEquals(helloAckMsg, ControlFrameDecoder().feed(helloAckExpected).single())

        // START_STREAM with extraScreens=2, extraScreenFps=30, extraScreenFlags=0
        val startExpected = bytes(
            "00 00 00 1f 10 " +
                "01 01 03 00 " +
                "07 80 04 38 00 3c " +
                "00 00 9c 40 00 00 00 00 " +
                "02 00 01 20 00 1e 00 01 " +
                "02 1e 00 00"
        )
        val startMsg = ControlMessage.StartStream(
            videoCodecs = ControlMessage.StartStream.VIDEO_HEVC,
            audioCodecs = ControlMessage.StartStream.AUDIO_OPUS,
            flags = ControlMessage.StartStream.FLAG_DEPTH or ControlMessage.StartStream.FLAG_INPUT,
            maxWidth = 1920, maxHeight = 1080, fps = 60, maxBitrateKbps = 40_000, displayId = 0,
            depthWidth = 512, depthHeight = 288, depthFps = 30, depthKind = 0, depthCodec = 1,
            extraScreens = 2, extraScreenFps = 30, extraScreenFlags = 0,
        )
        assertArrayEquals(startExpected, ControlCodec.frame(startMsg))
        assertEquals(startMsg, ControlFrameDecoder().feed(startExpected).single())

        // STREAM_STARTED trailing multi-screen block
        val extras = listOf(
            ExtraScreenInfo(1, created = true, videoCodec = 1, fps = 30, width = 2560, height = 1440,
                displayWidth = 2560, displayHeight = 1440),
            ExtraScreenInfo(2, created = false, videoCodec = 0, fps = 0, width = 0, height = 0,
                displayWidth = 0, displayHeight = 0),
        )
        val started = ControlMessage.StreamStarted(
            sessionId = 1, udpPort = 50000, mediaKey = ByteArray(32), videoCodec = 1, audioCodec = 1,
            width = 1920, height = 1080, fps = 60, initialBitrateKbps = 24_000, displayWidth = 1920,
            displayHeight = 1080, audioSampleRate = 48_000, audioChannels = 2, audioFrameSamples = 480,
            depthWidth = 512, depthHeight = 288, depthFps = 30, depthKind = 0, depthCodec = 1,
            audioConfig = ByteArray(0), extraScreens = extras,
        )
        val startedFrame = ControlCodec.frame(started)
        // Byte 63 of payload (offset 5 + 63 = 68 in frame) must be 0x01 (FLAG_HAS_EXTRA_SCREENS)
        assertEquals(0x01.toByte(), startedFrame[5 + 63])
        val expectedExtraBlock = bytes(
            "00 21 02 " +
                "01 01 01 1e 0a 00 05 a0 00 00 0a 00 00 00 05 a0 " +
                "02 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00"
        )
        assertArrayEquals(expectedExtraBlock, startedFrame.copyOfRange(startedFrame.size - expectedExtraBlock.size, startedFrame.size))
        val startedDecoded = ControlFrameDecoder().feed(startedFrame).single() as ControlMessage.StreamStarted
        assertEquals(extras, startedDecoded.extraScreens)

        // POINTER_MOVE_SCREEN, SCREEN_STATUS, REQUEST_KEYFRAME_SCREEN
        val ptrExpected = bytes("00 00 00 06 47 01 80 00 40 00")
        val ptrMsg = ControlMessage.PointerMoveScreen(screen = 1, x = 32768, y = 16384)
        assertArrayEquals(ptrExpected, ControlCodec.frame(ptrMsg))
        assertEquals(ptrMsg, ControlFrameDecoder().feed(ptrExpected).single())

        val statusExpected = bytes("00 00 00 04 16 02 00 00")
        val statusMsg = ControlMessage.ScreenStatus(screenIndex = 2, state = 0, reason = 0)
        assertArrayEquals(statusExpected, ControlCodec.frame(statusMsg))
        assertEquals(statusMsg, ControlFrameDecoder().feed(statusExpected).single())

        val clientDropExpected = bytes("00 00 00 04 16 01 00 03")
        val clientDropMsg = ControlMessage.ScreenStatus(
            screenIndex = 1,
            state = ControlMessage.ScreenStatus.STATE_UNAVAILABLE,
            reason = ControlMessage.ScreenStatus.REASON_DECODER_FAILED,
        )
        assertArrayEquals(clientDropExpected, ControlCodec.frame(clientDropMsg))
        assertEquals(clientDropMsg, ControlFrameDecoder().feed(clientDropExpected).single())

        val kfCtlExpected = bytes("00 00 00 0a 17 00 00 00 2a 00 00 00 07 01")
        val kfCtlMsg = ControlMessage.RequestKeyframeScreen(lastGoodFrameId = 42, requestId = 7, screenIndex = 1)
        assertArrayEquals(kfCtlExpected, ControlCodec.frame(kfCtlMsg))
        assertEquals(kfCtlMsg, ControlFrameDecoder().feed(kfCtlExpected).single())

        // Media payloads: NACK_SCREEN, KEYFRAME_REQUEST_SCREEN, VIDEO fragment with screenIndex=1
        val nackExpected = bytes("01 01 01 00 00 00 0a 00 02")
        val nack = NackPayload(NackPayload.STREAM_VIDEO, listOf(NackRange(10, 2)), screenIndex = 1)
        assertArrayEquals(nackExpected, nack.encodeWithScreen())
        val nackDec = NackPayload.decodeWithScreen(nackExpected)
        assertEquals(1, nackDec.stream)
        assertEquals(1, nackDec.screenIndex)
        assertEquals(listOf(NackRange(10, 2)), nackDec.ranges)

        val kfMediaExpected = bytes("00 00 00 2a 00 00 00 07 01")
        val kfMedia = KeyframeRequestPayload(42, 7, screenIndex = 1)
        assertArrayEquals(kfMediaExpected, kfMedia.encodeWithScreen())
        assertEquals(kfMedia, KeyframeRequestPayload.decodeWithScreen(kfMediaExpected))

        val fragExpected = bytes(
            "00 00 00 01 00 00 00 01 00 00 00 01 05 01 00 00 " +
                "00 00 00 00 3b 9a ca 00 00 00 05 dc 00 00 00 04 " +
                "00 00 00 01"
        )
        val fragData = bytes("00 00 00 01")
        val frag = Fragment(1, 1, 0, 1, 0x05, 1_000_000_000L, 1500, 4, fragData, 0, 4, screenIndex = 1)
        assertArrayEquals(fragExpected, frag.encode())
        val fragDec = Fragment.decode(fragExpected)
        assertEquals(1, fragDec.screenIndex)
        assertEquals(1L, fragDec.streamSeq)
        assertEquals(1L, fragDec.frameId)
        assertEquals(0x05, fragDec.frameFlags)
        assertArrayEquals(fragData, fragDec.data.copyOfRange(fragDec.dataOffset, fragDec.dataOffset + fragDec.dataLength))
    }

    @Test
    fun v12ScreenArrangeWireVectors() {
        // Capability bits & minorVersion
        assertEquals(2, DreamaProtocol.MINOR_VERSION)
        assertEquals(1L shl 10, DreamaCaps.bit(DreamaCaps.CLIENT_SCREEN_ARRANGE))
        assertEquals(1L shl 12, DreamaCaps.bit(DreamaCaps.HOST_SCREEN_ARRANGE))
        assertTrue(DreamaCaps.has(DecoderSupport.ALL.clientCaps(), DreamaCaps.CLIENT_SCREEN_ARRANGE))
        assertFalse(DreamaCaps.has(DecoderSupport.ALL.clientCaps(multiScreen = false), DreamaCaps.CLIENT_SCREEN_ARRANGE))

        // HELLO_ACK v1.2 (hostCaps = 0x0000183f = multiScreen | screenArrange | v1.0 base,
        // minorVersion = 2, hostId = "h1", hostName = "Mac", hostVersion = "1.2", extLen = 1, maxExtra = 14)
        val ackExpected = bytes(
            "00 00 00 1e 02 " +
                "44 52 4d 48 00 01 00 00 18 3f 01 02 " +
                "00 02 68 31 00 03 4d 61 63 00 03 31 2e 32 " +
                "00 01 0e"
        )
        val ackMsg = ControlMessage.HelloAck(
            version = 1, hostCaps = 0x0000183fL, paired = true,
            hostId = "h1", hostName = "Mac", hostVersion = "1.2",
            minorVersion = 2, maxExtraScreens = 14,
        )
        assertArrayEquals(ackExpected, ControlCodec.frame(ackMsg))
        assertEquals(ackMsg, ControlFrameDecoder().feed(ackExpected).single())

        // SCREEN_ARRANGE (0x18): 2 entries:
        //   screen 1: az = +35.00 deg (+3500 = 0x0dac), el = 0.00 deg (0 = 0x0000)
        //   screen 2: az = -28.50 deg (-2850 = 0xf4de), el = +15.25 deg (+1525 = 0x05f5)
        val arrExpected = bytes("00 00 00 0c 18 02 01 0d ac 00 00 02 f4 de 05 f5")
        val arrMsg = ControlMessage.ScreenArrange(
            listOf(
                ScreenArrangeEntry(screenIndex = 1, azCentiDeg = 3500, elCentiDeg = 0),
                ScreenArrangeEntry(screenIndex = 2, azCentiDeg = -2850, elCentiDeg = 1525),
            ),
        )
        assertArrayEquals(arrExpected, ControlCodec.frame(arrMsg))
        assertEquals(arrMsg, ControlFrameDecoder().feed(arrExpected).single())

        // SCREEN_ARRANGE (0x18): empty reset (count = 0)
        val resetExpected = bytes("00 00 00 02 18 00")
        val resetMsg = ControlMessage.ScreenArrange(emptyList())
        assertArrayEquals(resetExpected, ControlCodec.frame(resetMsg))
        assertEquals(resetMsg, ControlFrameDecoder().feed(resetExpected).single())

        // Trailing bytes ignored; truncated entry list rejected
        val arrWithTrail = bytes("00 00 00 0e 18 02 01 0d ac 00 00 02 f4 de 05 f5 aa bb")
        assertEquals(arrMsg, ControlFrameDecoder().feed(arrWithTrail).single())
        var threw = false
        try {
            ControlCodec.decode(ControlType.SCREEN_ARRANGE, bytes("02 01 0d ac 00 00"), 0, 6)
        } catch (_: ProtocolException) {
            threw = true
        }
        assertTrue("truncated SCREEN_ARRANGE must throw ProtocolException", threw)
    }
}
