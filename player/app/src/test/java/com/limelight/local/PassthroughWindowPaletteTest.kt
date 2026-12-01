package com.limelight.local

import com.limelight.R
import com.limelight.binding.video.XrShared
import com.limelight.local.stream.XmlStringLookup
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * Pure JVM tests for the palette's 「透视键盘区」 toggle, 「重新划定」 action button,
 * first-enable toast + immediate placement entry, and ALPHA_BLEND availability gating
 * across both Local Playback and Dreama Host sessions.
 */
class PassthroughWindowPaletteTest {

    private val screen = XrShared.PALETTE_TAB_SCREEN
    private val ptLinkX = (PaletteController.SCREEN_PT_WIN_BTN_X0 + PaletteController.SCREEN_PT_WIN_BTN_X1) * 0.5f
    private val footerY = 740f
    private val row0Y = (XrShared.PALETTE_ROW_Y0 + 72).toFloat()
    private val row1Y = (XrShared.PALETTE_ROW_Y0 + XrShared.PALETTE_ROW_H + 72).toFloat()
    private val row3Y = (XrShared.PALETTE_ROW_Y0 + 3 * XrShared.PALETTE_ROW_H + 60).toFloat()
    private val onChipX = (XrShared.PALETTE_ROW_X + XrShared.PALETTE_CTRL_OFFSET_X + 40).toFloat()
    private val offChipX = (XrShared.PALETTE_ROW_X + XrShared.PALETTE_CTRL_OFFSET_X + XrShared.PALETTE_CTRL_W - 40).toFloat()

    private fun frame(
        c: PaletteController,
        x: Float = -1f,
        y: Float = -1f,
        click: Int = 0,
        rowStep: Int = 0,
        rowReset: Boolean = false,
        pageStep: Int = 0,
    ): PaletteActionResult = c.processFrameInput(
        open = true, pinned = false, handTrackingMode = false, dimFallback = false,
        hoverX = x, hoverY = y, clickState = click,
        rowStep = rowStep, rowReset = rowReset, tabStep = 0, pageStep = pageStep,
    )

    @Test
    fun featureIsCompletelyHiddenWhenAlphaBlendUnavailable() {
        val c = PaletteController(alphaBlendSupported = false)
        c.selectTab(screen)
        assertFalse(c.canShowPtWindow)
        assertNotEquals(PaletteHover.ScreenPtWinFooter, c.hitTest(ptLinkX, footerY))

        // Stepping down only reaches hand mode (page 1), never page 2
        assertTrue(frame(c, pageStep = -1).changed)
        assertEquals(PaletteController.SCREEN_PAGE_HAND_MODE, c.screenPage)
        assertFalse(frame(c, pageStep = -1).changed)
        assertEquals(PaletteController.SCREEN_PAGE_HAND_MODE, c.screenPage)

        // Direct API calls are no-ops without ALPHA_BLEND
        val res = c.setPassthroughWindowEnabled(true)
        assertFalse(res.changed)
        assertFalse(c.ptWindowEnabled)

        // Runtime flip from supported -> unsupported exits page 2 cleanly back to page 0
        val dynamic = PaletteController(alphaBlendSupported = true)
        dynamic.selectTab(screen)
        frame(dynamic, ptLinkX, footerY, click = 1)
        assertEquals(PaletteController.SCREEN_PAGE_PT_WINDOW, dynamic.screenPage)
        dynamic.alphaBlendSupported = false
        assertEquals(0, dynamic.screenPage)
    }

    @Test
    fun firstEnableWithNoRegionShowsToastAndEntersPlacementImmediately() {
        for (kind in arrayOf(PaletteSessionKind.LOCAL_FILE, PaletteSessionKind.DREAMA_HOST)) {
            val c = PaletteController(sessionKind = kind, alphaBlendSupported = true)
            c.selectTab(screen)
            assertEquals(PaletteHover.ScreenPtWinFooter, c.hitTest(ptLinkX, footerY))

            // Click 「透视键盘区 ›」 link -> opens page 2
            val nav = frame(c, ptLinkX, footerY, click = 1)
            assertTrue(nav.changed)
            assertEquals(PaletteController.SCREEN_PAGE_PT_WINDOW, c.screenPage)
            assertTrue(c.onPtWindowPage)

            // First click on 「开」 with no region yet: shows toast + enters edit mode immediately
            val onRes = frame(c, onChipX, row0Y, click = 1)
            assertTrue(onRes.changed)
            assertTrue(onRes.ptWindowToggleChanged)
            assertEquals(XrShared.PT_WIN_EDIT_CMD_BEGIN, onRes.ptWindowEditCommand)
            assertNotNull(onRes.toastMessage)
            assertTrue(onRes.toastMessage!!.contains("透视键盘区"))
            assertTrue(c.ptWindowEnabled)
            assertTrue(c.ptWindowEditing)

            // Clicking Row 1 while editing commits («完成划定»)
            val doneRes = frame(c, 512f, row1Y, click = 1)
            assertTrue(doneRes.changed)
            assertEquals(XrShared.PT_WIN_EDIT_CMD_COMMIT, doneRes.ptWindowEditCommand)
            assertFalse(c.ptWindowEditing)

            // Simulate native confirming region saved, then toggle off -> on again:
            // subsequent enable restores saved region WITHOUT re-entering edit mode or toast!
            c.syncPassthroughWindow(enabled = true, hasRegion = true, editing = false)
            val offRes = frame(c, offChipX, row0Y, click = 1)
            assertTrue(offRes.ptWindowToggleChanged)
            assertFalse(c.ptWindowEnabled)

            val reEnable = frame(c, onChipX, row0Y, click = 1)
            assertTrue(reEnable.ptWindowToggleChanged)
            assertEquals(XrShared.PT_WIN_EDIT_CMD_NONE, reEnable.ptWindowEditCommand)
            assertNull(reEnable.toastMessage)
            assertTrue(c.ptWindowEnabled)
            assertFalse(c.ptWindowEditing)

            // Clicking 「重新划定」 enters edit mode again with toast
            val remarkRes = frame(c, 512f, row1Y, click = 1)
            assertTrue(remarkRes.changed)
            assertEquals(XrShared.PT_WIN_EDIT_CMD_BEGIN, remarkRes.ptWindowEditCommand)
            assertNotNull(remarkRes.toastMessage)
            assertTrue(c.ptWindowEditing)

            // Row 3 "‹ 返回" goes back to Screen Page 0
            val back = frame(c, 512f, row3Y, click = 1)
            assertTrue(back.changed)
            assertEquals(0, c.screenPage)
        }
    }

    @Test
    fun stickStepAndResetWorkOnPtWindowToggleRow() {
        val c = PaletteController(alphaBlendSupported = true)
        c.syncPassthroughWindow(enabled = false, hasRegion = true, editing = false)
        c.selectTab(screen)
        frame(c, ptLinkX, footerY, click = 1)
        assertTrue(c.onPtWindowPage)
        assertFalse(c.isRowResetVisible(screen, PaletteController.SCREEN_PAGE_PT_WINDOW, 0))

        // Right stick left (-1) turns ON
        val onRes = frame(c, onChipX, row0Y, rowStep = -1)
        assertTrue(onRes.ptWindowToggleChanged)
        assertTrue(c.ptWindowEnabled)
        assertTrue(c.isRowResetVisible(screen, PaletteController.SCREEN_PAGE_PT_WINDOW, 0))

        // Reset turns OFF
        val resetRes = frame(c, onChipX, row0Y, rowReset = true)
        assertTrue(resetRes.ptWindowToggleChanged)
        assertFalse(c.ptWindowEnabled)
    }

    @Test
    fun toggleOffMidEditRequestsCommitAndCancelSyncRestoresPreEditState() {
        val c = PaletteController(alphaBlendSupported = true)
        c.selectTab(screen)
        frame(c, ptLinkX, footerY, click = 1)

        // Start editing from empty region
        val onRes = frame(c, onChipX, row0Y, click = 1)
        assertEquals(XrShared.PT_WIN_EDIT_CMD_BEGIN, onRes.ptWindowEditCommand)
        assertTrue(c.ptWindowEnabled)
        assertTrue(c.ptWindowEditing)

        // Turning toggle OFF mid-edit must emit BOTH ptWindowToggleChanged AND
        // PT_WIN_EDIT_CMD_COMMIT so the activity commits live native geometry (L3).
        val offMidEdit = frame(c, offChipX, row0Y, click = 1)
        assertTrue(offMidEdit.changed)
        assertTrue(offMidEdit.ptWindowToggleChanged)
        assertEquals(XrShared.PT_WIN_EDIT_CMD_COMMIT, offMidEdit.ptWindowEditCommand)
        assertFalse(c.ptWindowEnabled)
        assertFalse(c.ptWindowEditing)

        // Simulate native cancel sync restoring pre-edit empty state cleanly
        c.syncPassthroughWindow(enabled = false, hasRegion = false, editing = false)
        assertFalse(c.ptWindowEnabled)
        assertFalse(c.ptWindowHasRegion)
        assertFalse(c.ptWindowEditing)
    }

    @Test
    fun stringsMatchShippedResources() {
        val d = PaletteStrings()
        assertEquals(d.rowPtWindow, XmlStringLookup.get(R.string.vr_palette_row_pt_window))
        assertEquals(d.ptWindowMark, XmlStringLookup.get(R.string.vr_palette_pt_window_mark))
        assertEquals(d.ptWindowRemark, XmlStringLookup.get(R.string.vr_palette_pt_window_remark))
        assertEquals(d.ptWindowDone, XmlStringLookup.get(R.string.vr_palette_pt_window_done))
        assertEquals(d.ptWindowHint, XmlStringLookup.get(R.string.vr_palette_pt_window_hint))
        assertEquals(d.ptWindowEditingHint, XmlStringLookup.get(R.string.vr_palette_pt_window_editing_hint))
        assertEquals(d.ptWindowFirstToast, XmlStringLookup.get(R.string.vr_palette_pt_window_first_toast))
        assertEquals(d.ptWindowEditToast, XmlStringLookup.get(R.string.vr_palette_pt_window_edit_toast))
    }
}
