package com.limelight.local.dreamahost

import com.limelight.binding.video.XrShared
import com.limelight.nvstream.input.KeyboardPacket
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** XR input → Dreama Host input messages. */
class DreamaInputMapperTest {
    private var now = 1_000 * NS_PER_MS
    private val sent = ArrayList<InputEvent>()
    private val flushes = ArrayList<Long>()

    private fun mapper(enabled: Boolean = true) = DreamaInputMapper(
        send = { sent += it }, nowNs = { now }, scheduleFlush = { flushes += it },
    ).also {
        it.enabled = enabled
        it.frameWidth = 1920
        it.frameHeight = 1080
    }

    @Test
    fun nothingIsSentWhileDisabled() {
        val m = mapper(enabled = false)
        m.pointerMove(0.5f, 0.5f)
        m.mouseMove(3, 4)
        m.button(0, true)
        m.scroll(1)
        m.key('a'.code, 0)
        m.modifiers(XrShared.KB_MOD_CTRL)
        assertTrue(sent.isEmpty())
    }

    @Test
    fun pointerIsNormalisedClampedAndCoalesced() {
        val m = mapper()
        m.pointerMove(0.25f, 0.75f)
        assertEquals(listOf<InputEvent>(InputEvent.PointerAbsolute(0.25f, 0.75f)), sent)
        // Within 1/120 s: held back, one flush scheduled for the rest of the interval.
        now += 2 * NS_PER_MS
        m.pointerMove(0.3f, 0.75f)
        now += 1 * NS_PER_MS
        m.pointerMove(1.7f, -0.2f)
        assertEquals(1, sent.size)
        assertEquals(1, flushes.size)
        assertEquals(NS_PER_S / 120 - 2 * NS_PER_MS, flushes[0])
        m.flush()
        assertEquals(InputEvent.PointerAbsolute(1f, 0f), sent.last())
        // Same pixel again: nothing new.
        now += 20 * NS_PER_MS
        m.pointerMove(1f, 0f)
        assertEquals(2, sent.size)
        m.pointerMove(Float.NaN, 0.5f)
        assertEquals(2, sent.size)
    }

    @Test
    fun aClickSendsThePendingMoveFirst() {
        val m = mapper()
        m.pointerMove(0.1f, 0.1f)
        now += 1 * NS_PER_MS
        m.pointerMove(0.2f, 0.2f)
        m.button(0, true)
        assertEquals(
            listOf(InputEvent.PointerAbsolute(0.1f, 0.1f), InputEvent.PointerAbsolute(0.2f, 0.2f),
                InputEvent.Button(0, true)),
            sent,
        )
    }

    @Test
    fun driftRightAfterAClickIsHeldOnThePixel() {
        val m = mapper()
        m.pointerMove(0.5f, 0.5f)
        now += 20 * NS_PER_MS
        m.button(0, true)
        now += 20 * NS_PER_MS
        m.pointerMove(0.5f + 3f / 1920, 0.5f)
        assertEquals("small drift dropped", 2, sent.size)
        now += 20 * NS_PER_MS
        m.button(0, false)
        assertEquals(InputEvent.Button(0, false), sent.last())
        // A real move escapes the hold.
        now += 20 * NS_PER_MS
        m.pointerMove(0.7f, 0.5f)
        assertEquals(InputEvent.PointerAbsolute(0.7f, 0.5f), sent.last())
    }

    @Test
    fun releasesAlwaysGoOutAndOnlyOnce() {
        val m = mapper()
        m.button(1, true)
        m.enabled = false
        m.button(1, false)
        m.button(1, false)
        assertEquals(listOf<InputEvent>(InputEvent.Button(1, true), InputEvent.Button(1, false)), sent)
    }

    @Test
    fun headAimAndWheel() {
        val m = mapper()
        m.mouseMove(-5, 7)
        m.mouseMove(0, 0)
        m.scroll(-2)
        m.scroll(0)
        assertEquals(listOf(InputEvent.PointerRelative(-5, 7), InputEvent.Scroll(-2.0)), sent)
    }

    @Test
    fun lettersDigitsAndVirtualKeys() {
        val m = mapper()
        m.key('a'.code, 0)
        m.key('7'.code, 0)
        m.key(XrShared.KB_CODE_VK + 0x25, 0)
        assertEquals(
            listOf(
                InputEvent.Key(0x41, true), InputEvent.Key(0x41, false),
                InputEvent.Key(0x37, true), InputEvent.Key(0x37, false),
                InputEvent.Key(0x25, true), InputEvent.Key(0x25, false),
            ),
            sent,
        )
    }

    @Test
    fun capitalsGoInsideShift() {
        val m = mapper()
        m.key('Q'.code, 0)
        assertEquals(
            listOf(
                InputEvent.Key(0x10, true), InputEvent.Key('Q'.code, true, InputEvent.MOD_SHIFT),
                InputEvent.Key('Q'.code, false, InputEvent.MOD_SHIFT), InputEvent.Key(0x10, false),
            ),
            sent,
        )
    }

    @Test
    fun otherCharactersAreText() {
        val m = mapper()
        m.key('é'.code, 0)
        m.key('中'.code, 0)
        assertEquals(listOf<InputEvent>(InputEvent.Text("é"), InputEvent.Text("中")), sent)
    }

    @Test
    fun litModifiersAreHeldAsKeysAndReleased() {
        val m = mapper()
        m.modifiers(XrShared.KB_MOD_CTRL or XrShared.KB_MOD_ALT)
        m.key('c'.code, XrShared.KB_MOD_CTRL or XrShared.KB_MOD_ALT)
        m.releaseAll()
        val ctrlAlt = InputEvent.MOD_CTRL or InputEvent.MOD_ALT
        assertEquals(
            listOf(
                InputEvent.Key(0xA2, true, InputEvent.MOD_CTRL),
                InputEvent.Key(0xA4, true, ctrlAlt),
                InputEvent.Key(0x43, true, ctrlAlt), InputEvent.Key(0x43, false, ctrlAlt),
                InputEvent.Key(0xA4, false, InputEvent.MOD_CTRL),
                InputEvent.Key(0xA2, false, 0),
            ),
            sent,
        )
    }

    @Test
    fun releaseAllLetsGoOfButtonsEvenWhenDisabled() {
        val m = mapper()
        m.button(0, true)
        m.button(2, true)
        m.modifiers(XrShared.KB_MOD_WIN)
        m.enabled = false
        sent.clear()
        m.releaseAll()
        assertEquals(
            listOf(InputEvent.Button(0, false), InputEvent.Button(2, false), InputEvent.Key(0x5B, false, 0)),
            sent,
        )
        sent.clear()
        m.releaseAll()
        assertTrue(sent.isEmpty())
    }

    @Test
    fun keyboardPacketModifiersMapToDreamaBits() {
        val all = (KeyboardPacket.MODIFIER_SHIFT.toInt() or KeyboardPacket.MODIFIER_CTRL.toInt() or
            KeyboardPacket.MODIFIER_ALT.toInt() or KeyboardPacket.MODIFIER_META.toInt())
        assertEquals(InputEvent.MOD_CTRL or InputEvent.MOD_SHIFT or InputEvent.MOD_ALT or InputEvent.MOD_WIN,
            DreamaInputMapper.modifiersFromKeyboardPacket(all))
        assertEquals(InputEvent.MOD_SHIFT, DreamaInputMapper.modifiersFromKeyboardPacket(1))
        assertEquals(InputEvent.MOD_CTRL, DreamaInputMapper.modifiersFromKeyboardPacket(2))
    }

    @Test
    fun multiScreenPointerUsesPointerAbsoluteScreenAndResetsAnchorOnSwitch() {
        val m = mapper()
        m.multiScreenActive = true
        m.setScreenSize(1, 2560, 1440)
        m.setScreenSize(2, 2560, 1440)

        m.pointerMoveScreen(0, 0.5f, 0.5f)
        assertEquals(listOf<InputEvent>(InputEvent.PointerAbsoluteScreen(0, 0.5f, 0.5f)), sent)

        // Click on screen 0 engages post-click drift hold on screen 0...
        now += 20 * NS_PER_MS
        m.button(0, true)
        // ...but switching immediately to screen 1 (even within coalesce window or small delta) sends right away.
        now += 1 * NS_PER_MS
        m.pointerMoveScreen(1, 0.5f, 0.5f)
        assertEquals(InputEvent.PointerAbsoluteScreen(1, 0.5f, 0.5f), sent.last())

        // Same screen within coalesce interval is coalesced.
        now += 2 * NS_PER_MS
        m.pointerMoveScreen(1, 0.6f, 0.4f)
        assertEquals(InputEvent.PointerAbsoluteScreen(1, 0.5f, 0.5f), sent.last())
        m.flush()
        assertEquals(InputEvent.PointerAbsoluteScreen(1, 0.6f, 0.4f), sent.last())

        // Moving to screen 2 sends screen 2 immediately.
        now += 1 * NS_PER_MS
        m.pointerMoveScreen(2, 0.25f, 0.75f)
        assertEquals(InputEvent.PointerAbsoluteScreen(2, 0.25f, 0.75f), sent.last())

        // High screen indices beyond 3 (e.g. screen 11 for a 12-screen setup) map cleanly.
        m.setScreenSize(11, 1920, 1080)
        now += 1 * NS_PER_MS
        m.pointerMoveScreen(11, 0.4f, 0.6f)
        assertEquals(InputEvent.PointerAbsoluteScreen(11, 0.4f, 0.6f), sent.last())

        // Single-screen v1 fallback: when multiScreenActive is false, screen 0 uses PointerAbsolute.
        m.multiScreenActive = false
        now += 20 * NS_PER_MS
        m.pointerMoveScreen(0, 0.3f, 0.3f)
        assertEquals(InputEvent.PointerAbsolute(0.3f, 0.3f), sent.last())
    }

    @Test
    fun settingsGateMultiScreenByHostCapability() {
        val settings = DreamaHostSettings()
        val v1Caps = DreamaCaps.bit(DreamaCaps.HOST_HEVC) or DreamaCaps.bit(DreamaCaps.HOST_INPUT)
        val reqV1 = settings.toStartStreamRequest(DecoderSupport.ALL, v1Caps, extraScreens = 2, extraScreenFps = 60)
        assertEquals(0, reqV1.extraScreens)
        assertEquals(0, reqV1.extraScreenFps)
        assertEquals(0, reqV1.extraScreenFlags)

        val v11Caps = v1Caps or DreamaCaps.bit(DreamaCaps.HOST_MULTI_SCREEN)
        val reqV11 = settings.toStartStreamRequest(DecoderSupport.ALL, v11Caps, extraScreens = 2, extraScreenFps = 60,
            normalExtraResolution = true)
        assertEquals(2, reqV11.extraScreens)
        assertEquals(60, reqV11.extraScreenFps)
        assertEquals(ControlMessage.StartStream.EXTRA_FLAG_NORMAL_RES, reqV11.extraScreenFlags)
    }
}
