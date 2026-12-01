package com.limelight.local.dreamahost

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.util.Random

class DreamaWireRobustnessTest {

    private val allMessages: List<ControlMessage> = listOf(
        ControlMessage.Hello(1, 1, 0xa7, "PICO 4"),
        ControlMessage.HelloAck(1, 0xFF, true, "0b1c2d3e-0000-4000-8000-000000000001", "Studio Mac", "1.0.0"),
        ControlMessage.PairStart("PICO 4"),
        ControlMessage.PairReady(6, 120),
        ControlMessage.PairCommit(ControlType.PAIR_COMMIT_C, 3, ByteArray(32) { 1 }),
        ControlMessage.PairCommit(ControlType.PAIR_COMMIT_H, 3, ByteArray(32) { 2 }),
        ControlMessage.PairReveal(ControlType.PAIR_REVEAL_C, 3, ByteArray(16) { 3 }),
        ControlMessage.PairReveal(ControlType.PAIR_REVEAL_H, 3, ByteArray(16) { 4 }),
        ControlMessage.PairDone(1),
        ControlMessage.PairResult(3, 600),
        StartStreamRequest().toMessage(),
        ControlMessage.StreamStarted(0xDEADBEEFL, 50000, ByteArray(32) { 9 }, 1, 1, 1920, 1080, 60, 20000,
            3024, 1964, 48000, 2, 480, 512, 288, 30, 0, 1, byteArrayOf(1, 2, 3)),
        ControlMessage.StopStream(3),
        ControlMessage.SetStreamParams(30000, 60, 30, 1, Float.NaN, 0.5f),
        ControlMessage.RequestKeyframe(41, 7),
        ControlMessage.ScreenStatus(2, ControlMessage.ScreenStatus.STATE_UNAVAILABLE,
            ControlMessage.ScreenStatus.REASON_DISPLAY_REMOVED),
        ControlMessage.RequestKeyframeScreen(41, 7, 1),
        ControlMessage.ScreenArrange(
            listOf(
                ScreenArrangeEntry(1, 3500, 0),
                ScreenArrangeEntry(2, -2850, 1525),
            ),
        ),
        ControlMessage.Ping(1, 2),
        ControlMessage.Pong(1, 2, 3, 4),
        ControlMessage.Status(0x1F, 20000, 600, 300, 42, 180),
        ControlMessage.PointerMove(0, 65535),
        ControlMessage.PointerMoveRel(-5, 7),
        ControlMessage.PointerButton(1, true),
        ControlMessage.Scroll(-120, 240),
        ControlMessage.Key(0x0D, true, 3),
        ControlMessage.Text("你好 world"),
        ControlMessage.Modifiers(9),
        ControlMessage.PointerMoveScreen(1, 32768, 16384),
        ControlMessage.Bye(3, "protocol error"),
    )

    private fun roundTrip(m: ControlMessage): ControlMessage = ControlFrameDecoder().feed(ControlCodec.frame(m)).single()

    @Test
    fun everyMessageRoundTripsAndMeetsMinimumSize() {
        for (m in allMessages) {
            val framed = ControlCodec.frame(m)
            val payloadLen = framed.size - 5
            assertTrue("${m.javaClass.simpleName} below minimum", payloadLen >= ControlCodec.minPayload(m.type)!!)
            val back = roundTrip(m)
            assertEquals(m.type, back.type)
            assertArrayEquals("re-encode ${m.javaClass.simpleName}", framed, ControlCodec.frame(back))
        }
        val started = roundTrip(allMessages[11]) as ControlMessage.StreamStarted
        assertArrayEquals(ByteArray(32) { 9 }, started.mediaKey)
        assertFalse("media key must not be printed", started.toString().contains("0909"))
        val params = roundTrip(allMessages[13]) as ControlMessage.SetStreamParams
        assertTrue(params.convergence.isNaN())
        assertEquals(0.5f, params.strength)
    }

    @Test
    fun streamingDecoderHandlesArbitraryChunking() {
        val stream = allMessages.flatMap { ControlCodec.frame(it).toList() }.toByteArray()
        val rnd = Random(42)
        repeat(50) {
            val dec = ControlFrameDecoder()
            val out = ArrayList<ControlMessage>()
            var p = 0
            while (p < stream.size) {
                val n = minOf(stream.size - p, 1 + rnd.nextInt(if (it % 2 == 0) 3 else 200))
                out += dec.feed(stream, p, n)
                p += n
            }
            assertEquals(allMessages.size, out.size)
            assertFalse(dec.hasPartial)
            for (i in out.indices) assertArrayEquals(ControlCodec.frame(allMessages[i]), ControlCodec.frame(out[i]))
        }
    }

    @Test
    fun lengthBoundsAreEnforced() {
        expectProtocolError { ControlFrameDecoder().feed(byteArrayOf(0, 0, 0, 0)) }
        expectProtocolError { ControlFrameDecoder().feed(byteArrayOf(0, 1, 0, 1)) } // 65537
        // 65536 is the largest legal length.
        val big = ByteWriter().u32(65536).u8(0x55).raw(ByteArray(65535)).toByteArray()
        val msg = ControlFrameDecoder().feed(big).single()
        assertEquals(ControlMessage.Unknown(0x55, 65535), msg)
    }

    @Test
    fun trailingBytesIgnoredAndShortPayloadsRejected() {
        val hello = ControlCodec.frame(ControlMessage.Hello(1, 1, 7, "X"))
        val extended = ByteWriter().u32((hello.size - 4 + 5).toLong()).raw(hello, 4, hello.size - 4)
            .raw(byteArrayOf(1, 2, 3, 4, 5)).toByteArray()
        assertEquals(ControlMessage.Hello(1, 1, 7, "X"), ControlFrameDecoder().feed(extended).single())

        for (m in allMessages) {
            val min = ControlCodec.minPayload(m.type)!!
            val framed = ControlCodec.frame(m)
            val shortPayload = framed.copyOfRange(5, 5 + min - 1)
            expectProtocolError { ControlCodec.decode(m.type, shortPayload, 0, shortPayload.size) }
        }
        // A string whose length runs past the payload is a truncation error, not a crash.
        expectProtocolError { ControlCodec.decode(ControlType.PAIR_START, byteArrayOf(0, 9, 65), 0, 3) }
    }

    @Test
    fun unknownAndReservedTypesAreSkipped() {
        val frames = ByteWriter()
            .u32(4).u8(0x50).raw(byteArrayOf(1, 2, 3)) // stage-2 reserved
            .u32(1).u8(0x6F) // stage-3 reserved, empty
            .raw(ControlCodec.frame(ControlMessage.Ping(9, 9)))
            .toByteArray()
        val out = ControlFrameDecoder().feed(frames)
        assertEquals(3, out.size)
        assertTrue(out[0] is ControlMessage.Unknown)
        assertTrue(out[1] is ControlMessage.Unknown)
        assertEquals(ControlMessage.Ping(9, 9), out[2])
    }

    @Test
    fun stringCaps() {
        val longName = "名".repeat(200) // 600 bytes
        val hello = ControlCodec.frame(ControlMessage.Hello(1, 1, 0, longName))
        val back = ControlFrameDecoder().feed(hello).single() as ControlMessage.Hello
        assertTrue(back.deviceName.toByteArray().size <= 256)
        assertTrue(longName.startsWith(back.deviceName))

        // A 257-byte string from the peer is a protocol error.
        val payload = ByteWriter().u32(DreamaProtocol.MAGIC).u16(1).u16(1).u32(0).u16(257).raw(ByteArray(257) { 65 })
            .toByteArray()
        expectProtocolError { ControlCodec.decode(ControlType.HELLO, payload, 0, payload.size) }

        // TEXT allows 4096 bytes and is split on code points by InputEvent.
        val text = "ab😀".repeat(1000) // 6000 bytes
        val parts = InputEvent.Text(text).toMessages().map { it as ControlMessage.Text }
        assertTrue(parts.size >= 2)
        assertEquals(text, parts.joinToString("") { it.text })
        for (p in parts) assertTrue(p.text.toByteArray().size <= 4096)
        for (p in parts) assertEquals(p, roundTrip(p))
    }

    @Test
    fun badMagicIsProtocolError() {
        val payload = ByteWriter().u32(0x44524D41).u16(1).u16(1).u32(0).string("x").toByteArray()
        expectProtocolError { ControlCodec.decode(ControlType.HELLO, payload, 0, payload.size) }
    }

    @Test
    fun randomGarbageOnlyEverRaisesProtocolException() {
        val rnd = Random(7)
        repeat(3000) {
            val len = rnd.nextInt(300)
            val junk = ByteArray(len).also { rnd.nextBytes(it) }
            if (len >= 4 && rnd.nextBoolean()) {
                // Plausible lengths so decoding of message bodies is exercised too.
                junk[0] = 0; junk[1] = 0; junk[2] = 0; junk[3] = (rnd.nextInt(len - 3) + 1).toByte()
                junk[4.coerceAtMost(len - 1)] = listOf(1, 2, 0x0B, 0x0D, 0x0F, 0x11, 0x20, 0x21, 0x30, 0x7F)[rnd.nextInt(10)].toByte()
            }
            try {
                ControlFrameDecoder().feed(junk)
            } catch (_: ProtocolException) {
            }
            for (type in listOf(MediaType.VIDEO, MediaType.AUDIO, MediaType.UDP_PONG)) {
                try {
                    when (type) {
                        MediaType.VIDEO -> Fragment.decode(junk)
                        MediaType.AUDIO -> AudioPayload.decode(junk)
                        else -> UdpPingCodec.decodePong(junk)
                    }
                } catch (_: ProtocolException) {
                }
            }
            try {
                DepthCodec.decode(1, junk)
            } catch (_: ProtocolException) {
            }
            try {
                NackPayload.decode(junk); FeedbackPayload.decode(junk); KeyframeRequestPayload.decode(junk)
            } catch (_: ProtocolException) {
            }
        }
    }

    @Test
    fun truncatedControlMessagesAreDetected() {
        for (m in allMessages) {
            val framed = ControlCodec.frame(m)
            for (cut in 1 until framed.size) {
                val dec = ControlFrameDecoder()
                assertTrue(dec.feed(framed, 0, cut).isEmpty())
                assertTrue(dec.hasPartial)
            }
        }
    }

    // --- media -----------------------------------------------------------------------------------

    private val key = ByteArray(32) { (it * 3).toByte() }

    @Test
    fun sessionIdCheckedBeforeDecryptAndTamperingFails() {
        val sealer = MediaSealer(key, 0x1234, DreamaProtocol.DIRECTION_HOST_TO_HEADSET)
        val d = sealer.seal(MediaType.AUDIO, AudioPayload(1, 2, 3, byteArrayOf(4)).encode())
        val other = MediaOpener(key, 0x9999, DreamaProtocol.DIRECTION_HOST_TO_HEADSET)
        assertNull(other.open(d, 0, d.size))
        assertEquals(MediaDrop.WRONG_SESSION, other.lastDrop)

        val opener = MediaOpener(key, 0x1234, DreamaProtocol.DIRECTION_HOST_TO_HEADSET)
        for (i in d.indices) {
            val t = d.copyOf(); t[i] = (t[i].toInt() xor 0x01).toByte()
            val o = MediaOpener(key, 0x1234, DreamaProtocol.DIRECTION_HOST_TO_HEADSET)
            assertNull("byte $i flip accepted", o.open(t, 0, t.size))
        }
        val badVersion = d.copyOf().also { it[0] = 2 }
        assertNull(opener.open(badVersion, 0, badVersion.size))
        assertEquals(MediaDrop.MALFORMED, opener.lastDrop)
        assertNull(opener.open(d, 0, 31))
        assertNotNull(opener.open(d, 0, d.size))
        // Oversized datagram is refused even if authentic.
        val big = ByteArray(1401)
        assertNull(opener.open(big, 0, big.size))
        assertEquals(MediaDrop.MALFORMED, opener.lastDrop)
        try {
            sealer.seal(MediaType.VIDEO, ByteArray(DreamaProtocol.MAX_MEDIA_PLAINTEXT + 1))
            fail("oversized payload sealed")
        } catch (_: IllegalArgumentException) {
        }
        assertEquals(1400, sealer.seal(MediaType.VIDEO, ByteArray(DreamaProtocol.MAX_MEDIA_PLAINTEXT)).size)
    }

    @Test
    fun replayWindow() {
        val sealer = MediaSealer(key, 5, 1)
        val opener = MediaOpener(key, 5, 1)
        val packets = (1..3000).map { sealer.seal(MediaType.AUDIO, byteArrayOf(it.toByte())) }
        fun open(i: Int) = opener.open(packets[i - 1], 0, packets[i - 1].size)

        assertNotNull(open(1))
        assertNull(open(1)); assertEquals(MediaDrop.REPLAY, opener.lastDrop)
        assertNotNull(open(5))
        assertNotNull(open(3)) // reordered but inside the window
        assertNull(open(3))
        assertNotNull(open(1028))
        assertNull(open(4)) // 1028 − 4 = 1024: just outside the window
        assertNotNull(open(6)) // 1022 behind: inside
        assertNull(open(6))
        assertNotNull(open(2500)) // big jump clears the window
        assertNull(open(1400))
        assertNotNull(open(1477)) // 1023 behind
        assertNull(open(2500))

        val w = ReplayWindow()
        assertFalse(w.check(0))
        assertFalse(w.check(-1))
    }

    @Test
    fun fragmentValidation() {
        fun frag(size: Long, count: Int, index: Int, dataLen: Int) =
            ByteWriter().u32(1).u32(1).u16(index).u16(count).u8(0).u8(0).u16(0).u64(0).u32(0).u32(size)
                .raw(ByteArray(dataLen)).toByteArray()
        assertEquals(500, Fragment.decode(frag(1000, 2, 0, 500)).dataLength)
        assertEquals(500, Fragment.decode(frag(1000, 2, 1, 500)).dataLength)
        assertEquals(333, Fragment.decode(frag(1001, 3, 2, 333)).dataLength) // chunk 334, last 333
        expectProtocolError { Fragment.decode(frag(1001, 3, 0, 333)) }
        expectProtocolError { Fragment.decode(frag(1000, 2, 2, 500)) }
        expectProtocolError { Fragment.decode(frag(1000, 0, 0, 500)) }
        expectProtocolError { Fragment.decode(frag(3000, 2, 0, 1337)) }
        expectProtocolError { Fragment.decode(frag(1000, 2, 1, 501)) }
        expectProtocolError { Fragment.decode(frag(1, 2, 1, 0)) } // empty last fragment
        expectProtocolError { Fragment.decode(ByteArray(31)) }
    }

    @Test
    fun mediaPayloadCodecs() {
        assertEquals(0xCAFEL, UdpHello.decode(UdpHello.encode(0xCAFE)))
        val nack = NackPayload(1, listOf(NackRange(10, 3), NackRange(20, 1)))
        val nb = nack.encode()
        assertArrayEquals(DreamaTestSupport.bytes("01 02 00 00 00 0a 00 03 00 00 00 14 00 01"), nb)
        assertEquals(nack.ranges, NackPayload.decode(nb).ranges)
        expectProtocolError { NackPayload.decode(byteArrayOf(1, 0)) }
        expectProtocolError { NackPayload.decode(byteArrayOf(1, 65)) }
        expectProtocolError { NackPayload.decode(byteArrayOf(3, 1, 0, 0, 0, 1, 0, 1)) }

        val fb = FeedbackPayload(1, 2, 3, 4, 5, -6, 7)
        assertEquals(32, fb.encode().size)
        assertEquals(fb, FeedbackPayload.decode(fb.encode()))
        assertArrayEquals(DreamaTestSupport.bytes("00 00 00 29 00 00 00 07"), KeyframeRequestPayload(41, 7).encode())
        assertEquals(KeyframeRequestPayload(41, 7), KeyframeRequestPayload.decode(KeyframeRequestPayload(41, 7).encode()))
        // The control-channel REQUEST_KEYFRAME has the same layout.
        val ctl = ControlCodec.frame(ControlMessage.RequestKeyframe(41, 7))
        assertArrayEquals(KeyframeRequestPayload(41, 7).encode(), ctl.copyOfRange(5, ctl.size))
    }

    @Test
    fun depthRejectsMismatches() {
        val q = ByteArray(64 * 36) { (it % 251).toByte() }
        val good = DreamaTestSupport.encodeDepth(64, 36, q, 0f, 1f)
        assertArrayEquals(q, DepthCodec.decode(1, good).q)
        val raw = DreamaTestSupport.encodeDepth(64, 36, q, 0f, 1f, codec = 0)
        assertArrayEquals(q, DepthCodec.decode(1, raw).q)

        // Header claims a different size than the compressed stream inflates to.
        val wrongSize = DreamaTestSupport.encodeDepth(64, 36, q, 0f, 1f).also { it[3] = 35 }
        expectProtocolError { DepthCodec.decode(1, wrongSize) }
        val bigger = DreamaTestSupport.encodeDepth(64, 36, q, 0f, 1f).also { it[3] = 37 }
        expectProtocolError { DepthCodec.decode(1, bigger) }
        expectProtocolError { DepthCodec.decode(1, good.copyOf(good.size - 3)) }
        expectProtocolError { DepthCodec.decode(1, raw.copyOf(raw.size - 1)) }
        expectProtocolError { DepthCodec.decode(1, raw + byteArrayOf(0)) }
        expectProtocolError { DepthCodec.decode(1, good.copyOf().also { it[5] = 1 }) } // format
        expectProtocolError { DepthCodec.decode(1, good.copyOf().also { it[6] = 2 }) } // codec
        expectProtocolError { DepthCodec.decode(1, good.copyOf().also { it[4] = 2 }) } // kind
        expectProtocolError { DepthCodec.decode(1, good.copyOf().also { it[0] = 0; it[1] = 0 }) }
        // hi ≤ lo is repaired to lo + 1e-6.
        val flat = DepthCodec.decode(1, DreamaTestSupport.encodeDepth(64, 36, q, 2f, 1f))
        assertTrue(flat.hi > flat.lo)
    }

    @Test
    fun depthMustHaveTheNegotiatedSize() {
        val q = ByteArray(64 * 36) { (it % 251).toByte() }
        val good = DreamaTestSupport.encodeDepth(64, 36, q, 0f, 1f)
        val raw = DreamaTestSupport.encodeDepth(64, 36, q, 0f, 1f, codec = 0)
        assertArrayEquals(q, DepthCodec.decode(1, good, expectedWidth = 64, expectedHeight = 36).q)
        assertArrayEquals(q, DepthCodec.decode(1, raw, expectedWidth = 64, expectedHeight = 36).q)
        // A self-consistent frame of another size (here 36 x 64) is still not what STREAM_STARTED promised.
        val transposed = DreamaTestSupport.encodeDepth(36, 64, q, 0f, 1f)
        assertArrayEquals(q, DepthCodec.decode(1, transposed).q)
        expectProtocolError { DepthCodec.decode(1, transposed, expectedWidth = 64, expectedHeight = 36) }
        expectProtocolError { DepthCodec.decode(1, good, expectedWidth = 512, expectedHeight = 288) }
        expectProtocolError { DepthCodec.decode(1, raw, expectedWidth = 64, expectedHeight = 35) }
    }

    @Test
    fun streamStartedSizesAreChecked() {
        assertNull(StreamStartedCheck.problem(50_000, 512, 288))
        assertNull(StreamStartedCheck.problem(1, 0, 0)) // no depth
        assertNull(StreamStartedCheck.problem(65535, 4096, 4096))
        assertNotNull(StreamStartedCheck.problem(0, 512, 288))
        assertNotNull(StreamStartedCheck.problem(65536, 512, 288))
        assertNotNull(StreamStartedCheck.problem(-1, 512, 288))
        assertNotNull(StreamStartedCheck.problem(50_000, 0xFFFF, 0xFFFF)) // ~4.3 G samples
        assertNotNull(StreamStartedCheck.problem(50_000, 4097, 4096))
        assertNotNull(StreamStartedCheck.problem(50_000, 512, 0))
        assertNotNull(StreamStartedCheck.problem(50_000, 0, 288))
        assertNotNull(StreamStartedCheck.problem(50_000, -512, -288))
        // The receiver refuses the same sizes, and bounds its depth reassembly by the cap.
        val key = ByteArray(32)
        try {
            MediaReceiverConfig(1, key, 0xFFFF, 0xFFFF)
            fail("expected IllegalArgumentException")
        } catch (_: IllegalArgumentException) {
        }
        assertTrue(MediaReceiver.maxDepthBytes(MediaReceiverConfig(1, key, 4096, 4096)) < 17 * 1024 * 1024)
        assertFalse(MediaReceiverConfig(1, key, 0, 0).hasDepth)
    }

    @Test
    fun streamStartedExtraScreensBlockLengthIsValidated() {
        val extras = listOf(
            ExtraScreenInfo(1, true, 1, 30, 2560, 1440, 2560, 1440),
        )
        val msg = ControlMessage.StreamStarted(
            1, 50000, ByteArray(32) { 1 }, 1, 1, 1920, 1080, 60, 20000, 1920, 1080, 48000, 2, 480,
            0, 0, 0, 0, 0, byteArrayOf(), extras,
        )
        val framed = ControlCodec.frame(msg)
        val payload = framed.copyOfRange(5, framed.size)
        // Valid with extra trailing bytes after the declared block.
        val withTrailing = payload + byteArrayOf(9, 9, 9, 9)
        val dec = ControlCodec.decode(ControlType.STREAM_STARTED, withTrailing, 0, withTrailing.size) as ControlMessage.StreamStarted
        assertEquals(extras, dec.extraScreens)
        // Truncated inside the extra-screens block must throw.
        val truncated = payload.copyOf(payload.size - 1)
        expectProtocolError { ControlCodec.decode(ControlType.STREAM_STARTED, truncated, 0, truncated.size) }
        // Declared blockLen too small for count=1 (needs 17, say 5) must throw.
        val badBlockLen = payload.copyOf()
        val blockLenOffset = payload.size - (2 + 1 + 16)
        badBlockLen[blockLenOffset] = 0
        badBlockLen[blockLenOffset + 1] = 5
        expectProtocolError { ControlCodec.decode(ControlType.STREAM_STARTED, badBlockLen, 0, badBlockLen.size) }

        // Arbitrary length list (11 extra screens -> 12 total screens) round-trips cleanly.
        val eleven = (1..11).map { idx ->
            ExtraScreenInfo(idx, created = idx <= 9, videoCodec = if (idx <= 9) 1 else 0,
                fps = if (idx <= 9) 30 else 0, width = if (idx <= 9) 2560 else 0,
                height = if (idx <= 9) 1440 else 0, displayWidth = if (idx <= 9) 2560 else 0,
                displayHeight = if (idx <= 9) 1440 else 0)
        }
        val manyMsg = ControlMessage.StreamStarted(
            1, 50000, ByteArray(32) { 1 }, 1, 1, 1920, 1080, 60, 20000, 1920, 1080, 48000, 2, 480,
            0, 0, 0, 0, 0, byteArrayOf(), eleven,
        )
        val manyFrame = ControlCodec.frame(manyMsg)
        val manyDec = ControlFrameDecoder().feed(manyFrame).single() as ControlMessage.StreamStarted
        assertEquals(eleven, manyDec.extraScreens)
    }

    @Test
    fun helloAckMultiScreenExtensionIsValidated() {
        val ack = ControlMessage.HelloAck(
            version = 1, hostCaps = DreamaCaps.bit(DreamaCaps.HOST_MULTI_SCREEN) or 0x3FL,
            paired = true, hostId = "h1", hostName = "Mac", hostVersion = "1.1",
            minorVersion = 1, maxExtraScreens = 15,
        )
        val framed = ControlCodec.frame(ack)
        val payload = framed.copyOfRange(5, framed.size)
        val dec = ControlCodec.decode(ControlType.HELLO_ACK, payload, 0, payload.size) as ControlMessage.HelloAck
        assertEquals(15, dec.maxExtraScreens)
        // Truncated extension block throws.
        expectProtocolError { ControlCodec.decode(ControlType.HELLO_ACK, payload.copyOf(payload.size - 1), 0, payload.size - 1) }
    }

    @Test
    fun streamStartedClampsExtraScreenDimsTo4096AndSanitizes() {
        // Wire decoder clamps oversized extra screen dimensions to 4096 (M2).
        val oversized = listOf(
            ExtraScreenInfo(1, created = true, videoCodec = 1, fps = 30,
                width = 8192, height = 65535, displayWidth = 8192, displayHeight = 65535),
        )
        val msg = ControlMessage.StreamStarted(
            1, 50000, ByteArray(32) { 1 }, 1, 1, 1920, 1080, 60, 20000, 1920, 1080, 48000, 2, 480,
            0, 0, 0, 0, 0, byteArrayOf(), oversized,
        )
        val dec = ControlFrameDecoder().feed(ControlCodec.frame(msg)).single() as ControlMessage.StreamStarted
        assertEquals(1, dec.extraScreens.size)
        assertEquals(ExtraScreenInfo.MAX_DIM, dec.extraScreens[0].width)
        assertEquals(ExtraScreenInfo.MAX_DIM, dec.extraScreens[0].height)

        // sanitizeActive drops screenIndex<=0, created=false, zero dims, duplicates, clamps 4096, and caps by min(req, renderer).
        val dirty = listOf(
            ExtraScreenInfo(0, created = true, videoCodec = 1, fps = 30, width = 1920, height = 1080, displayWidth = 1920, displayHeight = 1080),
            ExtraScreenInfo(1, created = true, videoCodec = 1, fps = 30, width = 7680, height = 4320, displayWidth = 7680, displayHeight = 4320),
            ExtraScreenInfo(1, created = true, videoCodec = 1, fps = 60, width = 1280, height = 720, displayWidth = 1280, displayHeight = 720), // duplicate
            ExtraScreenInfo(2, created = false, videoCodec = 0, fps = 0, width = 0, height = 0, displayWidth = 0, displayHeight = 0),
            ExtraScreenInfo(3, created = true, videoCodec = 1, fps = 30, width = 0, height = 1080, displayWidth = 0, displayHeight = 1080), // zero width
            ExtraScreenInfo(4, created = true, videoCodec = 1, fps = 30, width = 2560, height = 1440, displayWidth = 2560, displayHeight = 1440),
            ExtraScreenInfo(5, created = true, videoCodec = 1, fps = 30, width = 1920, height = 1080, displayWidth = 1920, displayHeight = 1080),
        )
        val cleaned = ExtraScreenInfo.sanitizeActive(dirty, maxRequested = 3, maxRenderer = 2)
        assertEquals(2, cleaned.size)
        assertEquals(1, cleaned[0].screenIndex)
        assertEquals(4096, cleaned[0].width)
        assertEquals(4096, cleaned[0].height)
        assertEquals(30, cleaned[0].fps) // first entry won over duplicate
        assertEquals(4, cleaned[1].screenIndex)
        assertEquals(2560, cleaned[1].width)
        assertEquals(1440, cleaned[1].height)

        // Zero requested or zero renderer cap yields empty list.
        assertTrue(ExtraScreenInfo.sanitizeActive(dirty, maxRequested = 0, maxRenderer = 15).isEmpty())
        assertTrue(ExtraScreenInfo.sanitizeActive(dirty, maxRequested = 5, maxRenderer = 0).isEmpty())
    }

    private fun expectProtocolError(block: () -> Unit) {
        try {
            block()
            fail("expected ProtocolException")
        } catch (_: ProtocolException) {
        }
    }
}
