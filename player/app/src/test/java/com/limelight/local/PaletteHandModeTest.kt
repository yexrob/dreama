package com.limelight.local

import com.limelight.R
import com.limelight.binding.video.XrShared
import com.limelight.local.stream.XmlStringLookup
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.charset.StandardCharsets
import java.nio.file.Files

/**
 * The palette's 「手模式」: the 屏幕 tab's second page, reached from the 「手模式 ›」 link beside the
 * gesture hint or the left stick, with one row [开] [关]. 开 draws a hand at each grip, 关 the
 * controller, and either way the model is switched on, so leaving hand mode never draws nothing.
 */
class PaletteHandModeTest {

    private val screen = XrShared.PALETTE_TAB_SCREEN
    private val row0Y = (XrShared.PALETTE_ROW_Y0 + 72).toFloat()
    private val row3Y = (XrShared.PALETTE_ROW_Y0 + 3 * XrShared.PALETTE_ROW_H + 60).toFloat()
    private val onChipX = (XrShared.PALETTE_ROW_X + XrShared.PALETTE_CTRL_OFFSET_X + 40).toFloat()
    private val offChipX = (XrShared.PALETTE_ROW_X + XrShared.PALETTE_CTRL_OFFSET_X +
        XrShared.PALETTE_CTRL_W - 40).toFloat()
    private val linkX = (PaletteController.SCREEN_MORE_BTN_X0 + PaletteController.SCREEN_MORE_BTN_X1) * 0.5f
    private val footerY = 740f

    private fun frame(
        c: PaletteController,
        x: Float = -1f,
        y: Float = -1f,
        click: Int = 0,
        rowStep: Int = 0,
        rowReset: Boolean = false,
        tabStep: Int = 0,
        pageStep: Int = 0,
    ): PaletteActionResult = c.processFrameInput(
        open = true, pinned = false, handTrackingMode = false, dimFallback = false,
        hoverX = x, hoverY = y, clickState = click,
        rowStep = rowStep, rowReset = rowReset, tabStep = tabStep, pageStep = pageStep,
    )

    private fun onHandModePage(modelOn: Boolean = true, hands: Boolean = true): PaletteController {
        val c = PaletteController()
        c.syncControllerLook(modelOn, hands)
        c.selectTab(screen)
        c.stepPage(-1)
        assertEquals(PaletteController.SCREEN_PAGE_HAND_MODE, c.screenPage)
        return c
    }

    @Test
    fun theRowReadsOnOnlyWhenHandsAreDrawn() {
        val c = PaletteController()
        // A new install: hands, the model on
        assertTrue(c.handModeOn)
        assertEquals(0, c.handModeChip)
        c.syncControllerLook(modelOn = true, hands = false)
        assertFalse(c.handModeOn)
        assertEquals(1, c.handModeChip)
        // The 显示 panel switched the model off: nothing is drawn, so neither 开 nor 关 is chosen,
        // whichever look is set
        c.syncControllerLook(modelOn = false, hands = true)
        assertFalse(c.handModeOn)
        assertEquals(-1, c.handModeChip)
        c.syncControllerLook(modelOn = false, hands = false)
        assertFalse(c.handModeOn)
        assertEquals(-1, c.handModeChip)
        c.syncControllerLook(modelOn = true, hands = true)
        assertTrue(c.handModeOn)
        assertEquals(0, c.handModeChip)
    }

    @Test
    fun theLinkBesideTheGestureHintOpensTheHandModePage() {
        val c = PaletteController()
        c.selectTab(screen)
        assertEquals(0, c.screenPage)
        assertEquals(PaletteHover.ScreenMoreFooter, c.hitTest(linkX, footerY))
        assertEquals(PaletteHover.ScreenMoreFooter,
            c.hitTest(PaletteController.SCREEN_MORE_BTN_X0, PaletteController.SUB_MORE_FOOTER_Y0))
        // Left of the link is the gesture hint (and the 环境 row above it), not the link
        assertNotEquals(PaletteHover.ScreenMoreFooter, c.hitTest(PaletteController.SCREEN_MORE_BTN_X0 - 2f, footerY))
        assertNotEquals(PaletteHover.ScreenMoreFooter, c.hitTest(linkX, PaletteController.SUB_MORE_FOOTER_Y0 - 4f))
        // Only on the 屏幕 tab's first page
        val other = PaletteController()
        assertNotEquals(PaletteHover.ScreenMoreFooter, other.hitTest(linkX, footerY))

        val before = c.renderHash()
        frame(c, linkX, footerY)
        assertNotEquals("the link lights up under the ray", before, c.renderHash())
        val res = frame(c, linkX, footerY, click = 1)
        assertTrue(res.changed)
        assertEquals(XrShared.PALETTE_HAPTIC_TICK, res.hapticKind)
        assertTrue(res.clickSound)
        assertEquals(PaletteController.SCREEN_PAGE_HAND_MODE, c.screenPage)
        assertEquals(PaletteController.SCREEN_PAGE_HAND_MODE, c.activePage)
        // No hand-mode change from opening the page
        assertFalse(res.handModeChanged)
        // On the second page the strip has no link
        assertNotEquals(PaletteHover.ScreenMoreFooter, c.hitTest(linkX, footerY))
    }

    @Test
    fun theLeftStickPagesTheScreenTabAndBackClosesThePage() {
        val c = PaletteController()
        c.selectTab(screen)
        // Up at the first page: the limit
        val top = frame(c, pageStep = 1)
        assertFalse(top.changed)
        assertEquals(XrShared.PALETTE_HAPTIC_LIMIT, top.hapticKind)
        // Down: the hand-mode page, then passthrough-window page (with ALPHA_BLEND), then limit
        assertTrue(frame(c, pageStep = -1).changed)
        assertEquals(PaletteController.SCREEN_PAGE_HAND_MODE, c.screenPage)
        assertTrue(frame(c, pageStep = -1).changed)
        assertEquals(PaletteController.SCREEN_PAGE_PT_WINDOW, c.screenPage)
        val bottom = frame(c, pageStep = -1)
        assertFalse(bottom.changed)
        assertEquals(XrShared.PALETTE_HAPTIC_LIMIT, bottom.hapticKind)
        assertTrue(frame(c, pageStep = 1).changed)
        assertEquals(PaletteController.SCREEN_PAGE_HAND_MODE, c.screenPage)
        assertTrue(frame(c, pageStep = 1).changed)
        assertEquals(0, c.screenPage)

        // Without ALPHA_BLEND the passthrough-window page is hidden and hand-mode is the last page
        val noAlpha = PaletteController(alphaBlendSupported = false)
        noAlpha.selectTab(screen)
        assertTrue(frame(noAlpha, pageStep = -1).changed)
        assertEquals(PaletteController.SCREEN_PAGE_HAND_MODE, noAlpha.screenPage)
        val noAlphaBottom = frame(noAlpha, pageStep = -1)
        assertFalse(noAlphaBottom.changed)
        assertEquals(XrShared.PALETTE_HAPTIC_LIMIT, noAlphaBottom.hapticKind)

        // "‹ 返回" on row 3 goes back to the first page
        c.stepPage(-1)
        assertEquals(PaletteHover.Row(index = 3), c.hitTest(512f, row3Y))
        assertFalse(c.isRowAdjustable(screen, 1, 3))
        val back = frame(c, 512f, row3Y, click = 1)
        assertTrue(back.changed)
        assertEquals(0, c.screenPage)

        // Leaving the tab leaves the page, like the danmaku and subtitle pages
        c.stepPage(-1)
        c.selectTab(XrShared.PALETTE_TAB_DANMAKU)
        assertEquals(0, c.screenPage)
        c.selectTab(screen)
        assertEquals(0, c.screenPage)
        c.stepPage(-1)
        c.showQualityRow()
        // Not a plugin palette: nothing happens; the page stays
        assertEquals(screen, c.activeTab)
    }

    @Test
    fun thePageHasOneAdjustableChipRowAndTheFirstPageIsUnchanged() {
        val c = onHandModePage()
        assertTrue(c.isRowAdjustable(screen, 1, 0))
        assertFalse(c.isRowAdjustable(screen, 1, 1))
        assertFalse(c.isRowAdjustable(screen, 1, 2))
        assertEquals(PaletteController.RowControlKind.CHIPS, c.rowKind(screen, 1, 0))
        assertEquals(2, c.chipCount(screen, 1, 0))
        // Native: only row 0 is adjustable and nothing is a slider on this page
        assertEquals(0x001, c.nativeRowMask())
        // Hands drawn: no reset; the controller: reset back to hands
        assertFalse(c.isRowResetVisible(screen, 1, 0))
        c.syncControllerLook(modelOn = true, hands = false)
        assertTrue(c.isRowResetVisible(screen, 1, 0))
        c.syncControllerLook(modelOn = false, hands = true)
        assertTrue(c.isRowResetVisible(screen, 1, 0))

        // The first page keeps its four rows and their kinds
        assertEquals(PaletteController.RowControlKind.SLIDER, c.rowKind(screen, 0, 0))
        assertEquals(PaletteController.RowControlKind.FLOAT_SLIDER, c.rowKind(screen, 0, 1))
        assertEquals(PaletteController.RowControlKind.SLIDER, c.rowKind(screen, 0, 2))
        assertEquals(PaletteController.RowControlKind.CHIPS, c.rowKind(screen, 0, 3))
        assertEquals(4, c.chipCount(screen, 0, 3))

        // The chips under the ray: 开 on the left, 关 on the right
        assertEquals(PaletteHover.Row(index = 0, chipIndex = 0), c.hitTest(onChipX, row0Y))
        assertEquals(PaletteHover.Row(index = 0, chipIndex = 1), c.hitTest(offChipX, row0Y))
    }

    @Test
    fun clickingOffDrawsTheControllerAndOnDrawsHandsTheModelOnEitherWay() {
        val c = onHandModePage()
        val off = frame(c, offChipX, row0Y, click = 1)
        assertTrue(off.changed)
        assertTrue(off.handModeChanged)
        assertEquals(XrShared.PALETTE_HAPTIC_TICK, off.hapticKind)
        assertTrue(off.clickSound)
        // Nothing saved through the palette's own stores: the caller writes the controller prefs
        assertFalse(off.saveGlobalSettings)
        assertFalse(off.saveVideoOverrides)
        assertTrue(c.controllerModelOn)
        assertFalse(c.controllerHands)
        assertFalse(c.handModeOn)

        // Again: nothing to change
        frame(c)
        val again = frame(c, offChipX, row0Y, click = 1)
        assertFalse(again.handModeChanged)

        frame(c)
        val on = frame(c, onChipX, row0Y, click = 1)
        assertTrue(on.handModeChanged)
        assertTrue(c.controllerModelOn)
        assertTrue(c.controllerHands)
        assertTrue(c.handModeOn)
    }

    @Test
    fun withTheModelSwitchedOffEitherChipSwitchesItBackOn() {
        // Hands chosen, model off in the 显示 panel: neither chip is chosen, and 关 shows the
        // controller
        val c = onHandModePage(modelOn = false, hands = true)
        assertEquals(-1, c.handModeChip)
        val off = frame(c, offChipX, row0Y, click = 1)
        assertTrue(off.handModeChanged)
        assertTrue(c.controllerModelOn)
        assertFalse(c.controllerHands)
        assertEquals(1, c.handModeChip)

        val c2 = onHandModePage(modelOn = false, hands = false)
        val off2 = frame(c2, offChipX, row0Y, click = 1)
        assertTrue("关 with the model off still switches the model on", off2.handModeChanged)
        assertTrue(c2.controllerModelOn)
        assertFalse(c2.controllerHands)

        val c3 = onHandModePage(modelOn = false, hands = true)
        assertTrue(frame(c3, onChipX, row0Y, click = 1).handModeChanged)
        assertTrue(c3.handModeOn)
    }

    @Test
    fun theRightStickStepsAndTheStickClickResetsToHands() {
        val c = onHandModePage()
        // Hover the row, then step right: 关
        frame(c, offChipX, row0Y)
        val right = frame(c, offChipX, row0Y, rowStep = 1)
        assertTrue(right.handModeChanged)
        assertFalse(c.controllerHands)
        val limit = frame(c, offChipX, row0Y, rowStep = 1)
        assertFalse(limit.changed)
        assertEquals(XrShared.PALETTE_HAPTIC_LIMIT, limit.hapticKind)
        val left = frame(c, offChipX, row0Y, rowStep = -1)
        assertTrue(left.handModeChanged)
        assertTrue(c.handModeOn)
        assertEquals(XrShared.PALETTE_HAPTIC_LIMIT, frame(c, offChipX, row0Y, rowStep = -1).hapticKind)

        // The right stick click resets 关 back to 开
        c.stepRow(0, 1)
        assertFalse(c.handModeOn)
        val reset = frame(c, offChipX, row0Y, rowReset = true)
        assertTrue(reset.handModeChanged)
        assertTrue(c.handModeOn)
        // So does the reset button
        c.syncControllerLook(modelOn = false, hands = true)
        val resetX = (XrShared.PALETTE_ROW_X + XrShared.PALETTE_RESET_OFFSET_X + 20).toFloat()
        assertEquals(PaletteHover.Row(index = 0, onReset = true), c.hitTest(resetX, row0Y))
        frame(c, resetX, row0Y)
        assertTrue(frame(c, resetX, row0Y, click = 1).handModeChanged)
        assertTrue(c.handModeOn)
    }

    @Test
    fun theFirstPagesControlsDoNotReachThroughTheSecond() {
        val c = onHandModePage()
        val fov = c.global.screenFovDeg
        val env = c.global.environment
        // Row 0 is a slider on the first page: no drag, no step on size here
        assertFalse(c.handleSliderDrag(0, 600f).changed)
        c.stepRow(0, 1)
        assertEquals(fov, c.global.screenFovDeg, 0f)
        // Row 3 is "‹ 返回", never 环境's chips
        assertFalse(c.selectChip(3, 2).changed)
        assertFalse(c.stepRow(3, 1).changed)
        assertEquals(env, c.global.environment)
        // And on the first page the environment's chips still choose the environment
        c.stepPage(1)
        assertTrue(c.selectChip(3, 2).environmentChanged)
        assertFalse(c.selectChip(0, 0).handModeChanged)
    }

    @Test
    fun aRendererChangeIsRedrawn() {
        val c = onHandModePage()
        val before = c.renderHash()
        // The 显示 panel switched the model off mid-session; the row now has neither chosen
        c.syncControllerLook(modelOn = false, hands = true)
        assertNotEquals(before, c.renderHash())
        c.syncControllerLook(modelOn = true, hands = true)
        assertEquals(before, c.renderHash())
        c.stepPage(1)
        assertNotEquals("the page is part of the drawing", before, c.renderHash())
    }

    @Test
    fun mergeCarriesTheHandModeChange() {
        val c = onHandModePage()
        // A page step and a row step in one frame: the change survives the merge
        frame(c, offChipX, row0Y)
        val res = frame(c, offChipX, row0Y, rowStep = 1, tabStep = 0)
        assertTrue(res.handModeChanged)
    }

    @Test
    fun theStringsMatchTheShippedOnes() {
        val d = PaletteStrings()
        assertEquals(d.screenMoreHandMode, XmlStringLookup.get(R.string.vr_palette_screen_more_hand_mode))
        assertEquals(d.rowHandMode, XmlStringLookup.get(R.string.vr_palette_row_hand_mode))
        assertEquals(d.handModeHint, XmlStringLookup.get(R.string.vr_palette_hand_mode_hint))
        assertEquals(d.handModeModelOffHint, XmlStringLookup.get(R.string.vr_palette_hand_mode_model_off_hint))
        assertEquals("手柄模型已在显示面板关闭，点开或关恢复显示", d.handModeModelOffHint)
        assertEquals("手模式", d.rowHandMode)
        assertEquals("开", d.toggleOn)
        assertEquals("关", d.toggleOff)
        // The settings' 手柄外观 says the palette switches it too
        assertTrue(XmlStringLookup.get(R.string.settings_controller_look_sub).contains("「手模式」"))
    }

    private fun source(path: String): String {
        var f = File("src/main/java/com/limelight/$path")
        if (!f.isFile) f = File("app/src/main/java/com/limelight/$path")
        return String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8)
    }

    private fun body(src: String, signature: String): String {
        val start = src.indexOf(signature)
        assertTrue("$signature is there", start >= 0)
        var depth = 0
        var i = src.indexOf('{', start)
        val open = i
        while (i < src.length) {
            when (src[i]) {
                '{' -> depth++
                '}' -> if (--depth == 0) return src.substring(open, i + 1)
            }
            i++
        }
        return src.substring(open)
    }

    @Test
    fun theSwitchIsAppliedLiveAndSavedBothWays() {
        // The player hands the palette's choice to the renderer and to the preferences
        val player = source("local/LocalPlayerXR.java")
        assertTrue(player.contains("if (res.getHandModeChanged()) {\n            applyHandModeOnWorker(r);"))
        val apply = body(player, "private void applyHandModeOnWorker(XrRenderer r)")
        assertTrue(apply.contains("boolean hands = palette.getControllerHands();"))
        assertTrue(apply.contains("r.setControllerHandMode(hands);"))
        assertTrue(apply.contains("StreamSettingsMapper.setControllerHandMode(globalPaletteStore, hands);"))
        assertTrue(apply.contains("FileLog.event(\"hand mode \""))
        // The row is synced from the renderer before each drain's input
        val drain = body(player, "private void drainPaletteOnWorker()")
        assertTrue(drain.indexOf("syncControllerLookOnWorker(r);") in 0 until
            drain.indexOf("applyDrainedPaletteInput(palette, paletteDrained)"))

        // The renderer: the model on and the look, both, under the lock, on a live context
        val renderer = source("binding/video/XrRenderer.java")
        val set = body(renderer, "public void setControllerHandMode(boolean hands)")
        val locked = body(set, "synchronized (nativeLock)")
        assertTrue(locked.contains("if (nativeCtx != 0)"))
        assertTrue(locked.contains("nativeSetControllerModel(nativeCtx, true);"))
        assertTrue(locked.contains("nativeSetControllerLook(nativeCtx, hands);"))
        assertTrue(set.contains("p.vrControllerModel = true;"))
        assertTrue(set.contains("p.vrControllerHands = hands;"))
        // The 显示 panel's row updates what the palette reads
        val applySetting = body(renderer, "else if (setting == SETTING_CONTROLLER_MODEL)")
        assertTrue(applySetting.contains("noteControllerModel(on);"))
    }
}
