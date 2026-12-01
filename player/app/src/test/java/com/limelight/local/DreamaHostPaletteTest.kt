package com.limelight.local

import com.limelight.binding.video.XrShared
import com.limelight.local.dreamahost.DepthShown
import com.limelight.local.dreamahost.DreamaDepthAlign
import com.limelight.local.dreamahost.HostDepthHealth
import com.limelight.local.dreamahost.resolveHostDepthGating
import com.limelight.local.dreamahost.resolveHostDepthSourceStatus
import com.limelight.local.stream.DepthStrength
import com.limelight.local.stream.MapPrefsStore
import com.limelight.preferences.PreferenceConfiguration
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * Pure JVM unit tests for Dreama Host session-kind palette behavior and [HostSessionStrip]
 * hit-testing / quality classification.
 */
class DreamaHostPaletteTest {

    private fun newHostController(
        ui: DreamaHostUiState = DreamaHostUiState(),
        align: DreamaDepthAlign = DreamaDepthAlign.EXACT,
        statsOverlay: Boolean = false,
        defaultConvPct: Int = 50,
    ): PaletteController {
        val c = PaletteController(
            initialGlobal = ui.toGlobalPaletteSettings(),
            sessionKind = PaletteSessionKind.DREAMA_HOST,
        )
        c.seedDreamaHostState(ui, align, statsOverlay, defaultConvPct)
        return c
    }

    private fun rowCy(row: Int): Float =
        XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H + XrShared.PALETTE_ROW_H * 0.5f

    private fun chipCenterX(count: Int, index: Int): Float {
        val gap = PaletteController.chipGapForCount(count)
        val w = PaletteController.chipWidthForCount(count)
        return XrShared.PALETTE_ROW_X + XrShared.PALETTE_CTRL_OFFSET_X + index * (w + gap) + w * 0.5f
    }

    private val sliderRightX: Float
        get() = (XrShared.PALETTE_ROW_X + XrShared.PALETTE_SLIDER_OFFSET_X + XrShared.PALETTE_SLIDER_W).toFloat()

    @Test
    fun hostTab0_3d_strengthLayerConvergenceAndReadOnlyDepthSource() {
        val c = newHostController(
            ui = DreamaHostUiState(
                depthStrength = DepthStrength.STANDARD,
                depthLayer = DepthLayerLevel.OFF,
                convergencePct = 50,
            ),
            defaultConvPct = 50,
        )
        assertEquals(XrShared.PALETTE_TAB_3D, c.activeTab)

        // Row 0: 强度 -> switch to 强烈 (chip 3)
        val r0 = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(4, 3), hoverY = rowCy(0), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(r0.stereoChanged)
        assertTrue(r0.saveGlobalSettings)
        assertFalse("Host never writes per-video overrides", r0.saveVideoOverrides)
        assertEquals(DepthStrength.STRONG, c.effectiveStrength)

        // Row 1: 层次 -> switch to 深 (chip 3)
        val r1 = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(4, 3), hoverY = rowCy(1), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(r1.stereoChanged)
        assertTrue(r1.saveGlobalSettings)
        assertEquals(DepthLayerLevel.DEEP, c.global.depthLayer)

        // Row 2: 会聚 -> step +3 (step=2%) -> 56%, then verify computeStereoParams carries 0.56f
        val r2 = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(2), clickState = 0,
            rowStep = 3, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(r2.stereoChanged)
        assertEquals(56, c.hostConvergencePct)
        assertEquals("56%", c.formatConvergenceValue())
        assertEquals(0.56f, c.computeStereoParams(null).convergence, 1e-5f)

        // Row 2 reset -> back to default 50%
        val r2Reset = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(2), clickState = 0,
            rowStep = 0, rowReset = true, tabStep = 0, pageStep = 0,
        )
        assertTrue(r2Reset.stereoChanged)
        assertEquals(50, c.hostConvergencePct)

        // Row 3: 深度来源 is read-only (not adjustable, clicking does nothing)
        assertFalse(c.isRowAdjustable(XrShared.PALETTE_TAB_3D, 0, 3))
        c.updateHostTelemetry(HostDepthSourceStatus.MAC, "60 fps", "1080p · 60 fps · 14 ms", HostConnectionQuality.GOOD)
        assertEquals("Mac 深度 · 60 fps", c.formatHostDepthSourceLabel())

        // Turning 3D off reflects "已关闭" on depth source label
        c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(4, 0), hoverY = rowCy(0), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertEquals(DepthStrength.OFF, c.effectiveStrength)
        assertEquals("已关闭", c.formatHostDepthSourceLabel())
        assertFalse(c.computeStereoParams(null).on)
    }

    @Test
    fun hostTab1_screen_cinemaRoomDefault_roomSwitchAndEnvironmentReset() {
        val c = newHostController()
        c.selectTab(XrShared.PALETTE_TAB_SCREEN)

        // Default environment is THEATER (cinema room), so size/dist/curve are locked to room wall
        assertEquals(PaletteEnvironment.THEATER, c.global.environment)
        assertTrue(c.screenSizeDisabledMessage != null)
        assertFalse(c.isRowAdjustable(XrShared.PALETTE_TAB_SCREEN, 0, 0))
        assertFalse(c.isRowAdjustable(XrShared.PALETTE_TAB_SCREEN, 0, 1))
        assertFalse(c.isRowAdjustable(XrShared.PALETTE_TAB_SCREEN, 0, 2))
        assertTrue(c.isRowAdjustable(XrShared.PALETTE_TAB_SCREEN, 0, 3))

        // Switch environment to 调暗 (chip 1) -> unlocks screen size/dist/curve
        val envDim = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(4, 1), hoverY = rowCy(3), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(envDim.environmentChanged)
        assertEquals(PaletteEnvironment.DIM, c.global.environment)
        assertTrue(c.screenSizeDisabledMessage == null)
        assertTrue(c.isRowAdjustable(XrShared.PALETTE_TAB_SCREEN, 0, 0))
        assertTrue(c.isRowAdjustable(XrShared.PALETTE_TAB_SCREEN, 0, 1))
        assertTrue(c.isRowAdjustable(XrShared.PALETTE_TAB_SCREEN, 0, 2))

        // Resetting 环境 row in Dreama Host returns to THEATER (cinema room), NOT passthrough
        val envReset = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(3), clickState = 0,
            rowStep = 0, rowReset = true, tabStep = 0, pageStep = 0,
        )
        assertTrue(envReset.environmentChanged)
        assertEquals(PaletteEnvironment.THEATER, c.global.environment)

        // Navigate to Screen Page 1: Hand Mode (Row 0) + 影院房间 (Row 2) + 返回 (Row 3)
        val linkX = (PaletteController.SCREEN_MORE_BTN_X0 + PaletteController.SCREEN_MORE_BTN_X1) * 0.5f
        val linkY = (PaletteController.SUB_MORE_FOOTER_Y0 + PaletteController.SUB_MORE_FOOTER_Y1) * 0.5f
        c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = linkX, hoverY = linkY, clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertEquals(1, c.activePage)

        // Pick 巨幕影厅 (chip 1 on Row 2)
        val pickGrand = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(3, 1), hoverY = rowCy(2), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(pickGrand.environmentChanged)
        assertTrue(pickGrand.saveGlobalSettings)
        assertEquals(PreferenceConfiguration.VR_ENV_GRAND_CINEMA, c.hostRoomEnvId)
        assertEquals(PaletteEnvironment.THEATER, c.global.environment)

        // Pick 霓虹空间 (chip 2) while in DIM -> switches environment back to THEATER + synthwave
        c.stepPage(1) // back to page 0
        c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(4, 1), hoverY = rowCy(3), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertEquals(PaletteEnvironment.DIM, c.global.environment)
        c.stepPage(-1) // page 1
        val pickSynth = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(3, 2), hoverY = rowCy(2), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(pickSynth.environmentChanged)
        assertEquals(PaletteEnvironment.THEATER, c.global.environment)
        assertEquals(PreferenceConfiguration.VR_ENV_SYNTHWAVE, c.hostRoomEnvId)

        // Hand mode chip on Row 0 works identically to local playback
        c.syncControllerLook(modelOn = true, hands = true)
        val handOff = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(2, 1), hoverY = rowCy(0), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(handOff.handModeChanged)
        assertFalse(c.controllerHands)
    }

    @Test
    fun hostTab2_comfort_fourPictureSlidersDragStepAndReset() {
        val c = newHostController()
        c.selectTab(XrShared.PALETTE_TAB_DANMAKU) // Tab 2 = 舒适 in Dreama Host

        // Default values display "原样"
        for (row in 0..3) {
            assertEquals("原样", c.formatHostPictureValue(row))
            assertTrue(c.isRowAdjustable(XrShared.PALETTE_TAB_DANMAKU, 0, row))
        }

        // Row 0: 亮度 +2 steps -> +10
        val bStep = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(0), clickState = 0,
            rowStep = 2, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(bStep.pictureChanged)
        assertTrue(bStep.saveGlobalSettings)
        assertFalse(bStep.danmakuChanged)
        assertEquals(10, c.hostPictureBrightness)
        assertEquals("+10", c.formatHostPictureValue(0))

        // Row 1: 对比度 drag to right end -> 150%
        val cDrag = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = sliderRightX, hoverY = rowCy(1), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(cDrag.pictureChanged)
        assertEquals(150, c.hostPictureContrast)
        assertEquals("150%", c.formatHostPictureValue(1))

        // Row 2: 伽马 step +4 -> 120 (1.20)
        val gStep = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(2), clickState = 0,
            rowStep = 4, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(gStep.pictureChanged)
        assertEquals(120, c.hostPictureGamma)
        assertEquals("1.20", c.formatHostPictureValue(2))

        // Row 3: 饱和度 step -2 (step=10%) -> 80%
        val sStep = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(3), clickState = 0,
            rowStep = -2, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(sStep.pictureChanged)
        assertEquals(80, c.hostPictureSaturation)
        assertEquals("80%", c.formatHostPictureValue(3))

        // Verify hostPictureArray matches XrShared lane order
        val arr = c.hostPictureArray()
        assertEquals(10, arr[XrShared.PICTURE_BRIGHTNESS])
        assertEquals(150, arr[XrShared.PICTURE_CONTRAST])
        assertEquals(120, arr[XrShared.PICTURE_GAMMA])
        assertEquals(80, arr[XrShared.PICTURE_SATURATION])

        // Reset Row 1 -> back to 100 ("原样")
        val cReset = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(1), clickState = 0,
            rowStep = 0, rowReset = true, tabStep = 0, pageStep = 0,
        )
        assertTrue(cReset.pictureChanged)
        assertEquals(XrShared.PICTURE_CONTRAST_DEFAULT, c.hostPictureContrast)
        assertEquals("原样", c.formatHostPictureValue(1))

        // No second page (no danmaku pages exposed!)
        assertEquals(0, c.activePage)
        c.stepPage(-1)
        assertEquals(0, c.activePage)
    }

    @Test
    fun hostTab3_stream_depthAlignStatsOverlayAndDisconnect() {
        val c = newHostController(align = DreamaDepthAlign.EXACT, statsOverlay = false)
        c.selectTab(XrShared.PALETTE_TAB_SUBTITLE) // Tab 3 = 串流 in Dreama Host

        // Row 0: 深度对齐 -> 低延迟 (chip 1), and verify NO reset button is offered
        val alignLow = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(2, 1), hoverY = rowCy(0), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(alignLow.depthAlignChanged)
        assertFalse(alignLow.subtitleTrackChanged)
        assertEquals(DreamaDepthAlign.LOW_LATENCY, c.hostDepthAlign)
        assertFalse("深度对齐 must not show a reset button", c.isRowResetVisible(XrShared.PALETTE_TAB_SUBTITLE, 0, 0))

        // Row 0 reset must be a no-op since reset button is removed
        val alignReset = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(0), clickState = 0,
            rowStep = 0, rowReset = true, tabStep = 0, pageStep = 0,
        )
        assertFalse(alignReset.depthAlignChanged)
        assertEquals(DreamaDepthAlign.LOW_LATENCY, c.hostDepthAlign)

        // Row 1: 统计信息 -> 开 (chip 0), and verify NO reset button is offered
        val statsOn = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(2, 0), hoverY = rowCy(1), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(statsOn.statsOverlayChanged)
        assertTrue(c.hostStatsOverlay)
        assertFalse("统计信息 must not show a reset button", c.isRowResetVisible(XrShared.PALETTE_TAB_SUBTITLE, 0, 1))
        val statsReset = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(1), clickState = 0,
            rowStep = 0, rowReset = true, tabStep = 0, pageStep = 0,
        )
        assertFalse(statsReset.statsOverlayChanged)
        assertTrue(c.hostStatsOverlay)

        // Verify Dreama Host Tab 2 label is 「画面」 (while local playback keeps 舒适)
        assertEquals("画面", c.hostStrings.tabPicture)

        // Row 2: 连接状态 is read-only
        assertFalse(c.isRowAdjustable(XrShared.PALETTE_TAB_SUBTITLE, 0, 2))

        // Row 3: 断开连接 pill click -> disconnectRequested = true
        val disc = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 512f, hoverY = rowCy(3), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(disc.disconnectRequested)

        // No subtitle/audio sub-pages exposed
        c.stepPage(-1)
        assertEquals(0, c.activePage)
    }

    @Test
    fun hostSessionStrip_qualityClassificationAndHitTesting() {
        assertEquals(
            HostConnectionQuality.GOOD,
            HostSessionStrip.classifyQuality(connected = true, reconnecting = false, latencyMs = 14.0, lossPct = 0.0),
        )
        assertEquals(
            HostConnectionQuality.FAIR,
            HostSessionStrip.classifyQuality(connected = true, reconnecting = false, latencyMs = 30.0, lossPct = 0.0),
        )
        assertEquals(
            HostConnectionQuality.FAIR,
            HostSessionStrip.classifyQuality(connected = true, reconnecting = false, latencyMs = 12.0, lossPct = 0.8),
        )
        assertEquals(
            HostConnectionQuality.POOR,
            HostSessionStrip.classifyQuality(connected = true, reconnecting = false, latencyMs = 70.0, lossPct = 0.0),
        )
        assertEquals(
            HostConnectionQuality.POOR,
            HostSessionStrip.classifyQuality(connected = true, reconnecting = false, latencyMs = 10.0, lossPct = 3.5),
        )
        assertEquals(
            HostConnectionQuality.POOR,
            HostSessionStrip.classifyQuality(connected = false, reconnecting = true, latencyMs = 10.0, lossPct = 0.0),
        )

        // Palette-space point routing above palette top edge
        assertTrue(HostSessionStrip.isPalettePoint(850f, -120f))
        assertFalse(HostSessionStrip.isPalettePoint(850f, 0f))
        assertFalse(HostSessionStrip.isPalettePoint(850f, -HostSessionStrip.TEX_H - 1f))
        assertFalse(HostSessionStrip.isPalettePoint(-1f, -1f))
        assertEquals(120f, HostSessionStrip.dockY(-120f), 1e-4f)

        // Disconnect pill hit box
        val btnCx = (HostSessionStrip.BTN_X0 + HostSessionStrip.BTN_X1) * 0.5f
        val btnCy = (HostSessionStrip.BTN_Y0 + HostSessionStrip.BTN_Y1) * 0.5f
        assertTrue(HostSessionStrip.onDisconnect(btnCx, btnCy))
        assertFalse(HostSessionStrip.onDisconnect(200f, btnCy))
        assertFalse(HostSessionStrip.onDisconnect(Float.NaN, btnCy))
    }

    @Test
    fun localFileSessionKindRemainsUnchanged() {
        val local = PaletteController(danmakuSupported = true)
        assertFalse(local.isDreamaHost)
        assertEquals(PaletteSessionKind.LOCAL_FILE, local.sessionKind)
        assertEquals(PaletteEnvironment.PASSTHROUGH, local.global.environment)
        // Tab 2 Row 1 in LOCAL_FILE still toggles danmaku (chip 0 = 开, chip 1 = 关)
        local.selectTab(XrShared.PALETTE_TAB_DANMAKU)
        val res = local.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(2, 1), hoverY = rowCy(1), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(res.danmakuChanged)
        assertFalse(res.pictureChanged)
        assertFalse(local.global.danmakuOn)
    }

    @Test
    fun hostDepthSourceStatus_nullOrNoneShowsWaitingMacNeverStuckDeviceLoading() {
        // 3D off or unavailable -> OFF
        assertEquals(
            HostDepthSourceStatus.OFF,
            resolveHostDepthSourceStatus(
                stereoLive = false,
                depthModelUnavailable = false,
                macDepthConfigured = true,
                coreSource = null,
                coreShown = null,
            ),
        )
        assertEquals(
            HostDepthSourceStatus.OFF,
            resolveHostDepthSourceStatus(
                stereoLive = true,
                depthModelUnavailable = true,
                macDepthConfigured = true,
                coreSource = null,
                coreShown = null,
            ),
        )

        // Mac depth configured, core not yet created (null) or DepthShown.NONE while targeting HOST
        // -> WAITING_MAC ("等待 Mac 深度…"), never stuck "本机模型加载中…"
        assertEquals(
            HostDepthSourceStatus.WAITING_MAC,
            resolveHostDepthSourceStatus(
                stereoLive = true,
                depthModelUnavailable = false,
                macDepthConfigured = true,
                coreSource = null,
                coreShown = null,
            ),
        )
        assertEquals(
            HostDepthSourceStatus.WAITING_MAC,
            resolveHostDepthSourceStatus(
                stereoLive = true,
                depthModelUnavailable = false,
                macDepthConfigured = true,
                coreSource = HostDepthHealth.Source.HOST,
                coreShown = DepthShown.NONE,
            ),
        )

        // Once health falls back to LOCAL or reports DEVICE_LOADING -> DEVICE_LOADING
        assertEquals(
            HostDepthSourceStatus.DEVICE_LOADING,
            resolveHostDepthSourceStatus(
                stereoLive = true,
                depthModelUnavailable = false,
                macDepthConfigured = true,
                coreSource = HostDepthHealth.Source.LOCAL,
                coreShown = DepthShown.NONE,
            ),
        )
        assertEquals(
            HostDepthSourceStatus.DEVICE_LOADING,
            resolveHostDepthSourceStatus(
                stereoLive = true,
                depthModelUnavailable = false,
                macDepthConfigured = true,
                coreSource = HostDepthHealth.Source.LOCAL,
                coreShown = DepthShown.DEVICE_LOADING,
            ),
        )

        // Active Mac / Crossfade / Device states map cleanly
        assertEquals(
            HostDepthSourceStatus.MAC,
            resolveHostDepthSourceStatus(
                stereoLive = true,
                depthModelUnavailable = false,
                macDepthConfigured = true,
                coreSource = HostDepthHealth.Source.HOST,
                coreShown = DepthShown.MAC,
            ),
        )
        assertEquals(
            HostDepthSourceStatus.CROSSFADE,
            resolveHostDepthSourceStatus(
                stereoLive = true,
                depthModelUnavailable = false,
                macDepthConfigured = true,
                coreSource = HostDepthHealth.Source.HOST,
                coreShown = DepthShown.CROSSFADE,
            ),
        )
        assertEquals(
            HostDepthSourceStatus.DEVICE,
            resolveHostDepthSourceStatus(
                stereoLive = true,
                depthModelUnavailable = false,
                macDepthConfigured = false,
                coreSource = null,
                coreShown = null,
            ),
        )

        // Palette label renders "等待 Mac 深度…" when WAITING_MAC and 3D is on
        val c = newHostController(
            ui = DreamaHostUiState(depthStrength = DepthStrength.STANDARD),
        )
        c.updateHostTelemetry(
            HostDepthSourceStatus.WAITING_MAC,
            "",
            "1080p · 60 fps · 14 ms",
            HostConnectionQuality.GOOD,
        )
        assertEquals("等待 Mac 深度…", c.formatHostDepthSourceLabel())
    }

    @Test
    fun hostDepthGating_staysOffWhen3dOffOrUnavailable() {
        // 3D off -> never gate even when align is EXACT and core is null
        assertFalse(
            resolveHostDepthGating(
                align = DreamaDepthAlign.EXACT,
                streamHasDepth = true,
                stereoLive = false,
                depthModelUnavailable = false,
                coreSource = null,
                coreShown = null,
            ),
        )
        // Depth unavailable -> never gate
        assertFalse(
            resolveHostDepthGating(
                align = DreamaDepthAlign.EXACT,
                streamHasDepth = true,
                stereoLive = true,
                depthModelUnavailable = true,
                coreSource = HostDepthHealth.Source.HOST,
                coreShown = DepthShown.MAC,
            ),
        )
        // 3D on + EXACT + Mac depth + waiting for core -> gate on
        assertTrue(
            resolveHostDepthGating(
                align = DreamaDepthAlign.EXACT,
                streamHasDepth = true,
                stereoLive = true,
                depthModelUnavailable = false,
                coreSource = null,
                coreShown = null,
            ),
        )
        // 3D on + EXACT + HOST/MAC -> gate on; CROSSFADE / LOCAL / LOW_LATENCY -> gate off
        assertTrue(
            resolveHostDepthGating(
                align = DreamaDepthAlign.EXACT,
                streamHasDepth = true,
                stereoLive = true,
                depthModelUnavailable = false,
                coreSource = HostDepthHealth.Source.HOST,
                coreShown = DepthShown.MAC,
            ),
        )
        assertFalse(
            resolveHostDepthGating(
                align = DreamaDepthAlign.EXACT,
                streamHasDepth = true,
                stereoLive = true,
                depthModelUnavailable = false,
                coreSource = HostDepthHealth.Source.HOST,
                coreShown = DepthShown.CROSSFADE,
            ),
        )
        assertFalse(
            resolveHostDepthGating(
                align = DreamaDepthAlign.EXACT,
                streamHasDepth = true,
                stereoLive = true,
                depthModelUnavailable = false,
                coreSource = HostDepthHealth.Source.LOCAL,
                coreShown = DepthShown.DEVICE,
            ),
        )
        assertFalse(
            resolveHostDepthGating(
                align = DreamaDepthAlign.LOW_LATENCY,
                streamHasDepth = true,
                stereoLive = true,
                depthModelUnavailable = false,
                coreSource = HostDepthHealth.Source.HOST,
                coreShown = DepthShown.MAC,
            ),
        )
    }

    @Test
    fun hostRoomFallbackToDim_neverPersistsDimAfterUnrelatedSettingChange() {
        val store = MapPrefsStore()
        // Seed cinema room preference (Dreama Host default)
        val initial = DreamaHostUiState(
            environment = PaletteEnvironment.THEATER,
            roomEnvId = PreferenceConfiguration.VR_ENV_GRAND_CINEMA,
        )
        DreamaHostPaletteStore.save(store, initial)

        val c = newHostController(ui = DreamaHostPaletteStore.read(store))
        assertEquals(PaletteEnvironment.THEATER, c.global.environment)
        assertEquals(PaletteEnvironment.THEATER, c.persistedEnvironment)

        // Runtime fallback changes only what is shown, never persistedEnvironment
        c.applyFallbackEnvironment(PaletteEnvironment.DIM)
        assertEquals(PaletteEnvironment.DIM, c.global.environment)
        assertEquals(PaletteEnvironment.THEATER, c.persistedEnvironment)
        assertTrue("Screen controls unlock after falling back to 调暗", c.screenSizeDisabledMessage == null)

        // Change an unrelated setting (Tab 2 = Picture brightness +2 steps -> +10) and save
        c.selectTab(XrShared.PALETTE_TAB_DANMAKU)
        val res = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(0), clickState = 0,
            rowStep = 2, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(res.pictureChanged)
        assertTrue(res.saveGlobalSettings)
        assertEquals(10, c.hostPictureBrightness)

        DreamaHostPaletteStore.save(store, c.snapshotDreamaHostUiState())
        val reloaded = DreamaHostPaletteStore.read(store)
        assertEquals(
            "Saved Dreama Host environment must stay THEATER after dim fallback + unrelated save",
            PaletteEnvironment.THEATER,
            reloaded.environment,
        )
        assertEquals(PreferenceConfiguration.VR_ENV_GRAND_CINEMA, reloaded.roomEnvId)
        assertEquals(10, reloaded.pictureBrightness)
    }

    @Test
    fun localRoomFallbackToDim_neverPersistsDimThroughPaletteStoreSaveGlobal() {
        val store = MapPrefsStore()
        val initial = GlobalPaletteSettings(
            environment = PaletteEnvironment.THEATER,
            danmakuOn = true,
        )
        PaletteStore.saveGlobal(store, initial)

        val c = PaletteController(initialGlobal = initial, danmakuSupported = true)
        assertEquals(PaletteEnvironment.THEATER, c.global.environment)
        assertEquals(PaletteEnvironment.THEATER, c.persistedEnvironment)

        // Apply dim fallback, then change an unrelated setting (toggle danmaku OFF) and save
        c.applyFallbackEnvironment(PaletteEnvironment.DIM)
        assertEquals(PaletteEnvironment.DIM, c.global.environment)
        assertEquals(PaletteEnvironment.THEATER, c.persistedEnvironment)

        c.selectTab(XrShared.PALETTE_TAB_DANMAKU)
        val res = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(2, 1), hoverY = rowCy(1), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(res.danmakuChanged)
        assertTrue(res.saveGlobalSettings)
        assertFalse(c.global.danmakuOn)

        PaletteStore.saveGlobal(store, c)
        val reloaded = PaletteStore.readGlobal(store)
        assertEquals(
            "Saved local environment must stay THEATER after dim fallback + unrelated save",
            PaletteEnvironment.THEATER,
            reloaded.environment,
        )
        assertFalse(reloaded.danmakuOn)
    }

    @Test
    fun hostRoomFallbackToResident_syncsShownRoomToActualResidentRoom() {
        val c = newHostController(
            ui = DreamaHostUiState(
                environment = PaletteEnvironment.THEATER,
                roomEnvId = PreferenceConfiguration.VR_ENV_GRAND_CINEMA,
            ),
        )
        assertEquals(PreferenceConfiguration.VR_ENV_GRAND_CINEMA, c.hostRoomEnvId)
        assertEquals(PreferenceConfiguration.VR_ENV_GRAND_CINEMA, c.persistedHostRoomEnvId)

        c.applyFallbackRoom(PreferenceConfiguration.VR_ENV_HOME_THEATER)
        assertEquals(PaletteEnvironment.THEATER, c.global.environment)
        assertEquals(PreferenceConfiguration.VR_ENV_HOME_THEATER, c.hostRoomEnvId)
        assertEquals(PreferenceConfiguration.VR_ENV_GRAND_CINEMA, c.persistedHostRoomEnvId)
    }

    @Test
    fun hostRoomFallbackToResident_neverOverwritesPersistedRoomAfterUnrelatedSave() {
        val store = MapPrefsStore()
        val initialUi = DreamaHostUiState(
            environment = PaletteEnvironment.THEATER,
            roomEnvId = PreferenceConfiguration.VR_ENV_GRAND_CINEMA,
            pictureBrightness = 0,
        )
        DreamaHostPaletteStore.save(store, initialUi)
        val c = newHostController(ui = initialUi)

        // Switching to grand cinema failed and kept home theater resident: shown changes, persisted stays grand cinema
        c.applyFallbackRoom(PreferenceConfiguration.VR_ENV_HOME_THEATER)
        assertEquals(PaletteEnvironment.THEATER, c.global.environment)
        assertEquals(PreferenceConfiguration.VR_ENV_HOME_THEATER, c.hostRoomEnvId)
        assertEquals(PreferenceConfiguration.VR_ENV_GRAND_CINEMA, c.persistedHostRoomEnvId)

        // Unrelated setting edit (Tab 2 picture brightness +2 steps -> +10) and save
        c.selectTab(XrShared.PALETTE_TAB_DANMAKU)
        val res = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(0), clickState = 0,
            rowStep = 2, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(res.pictureChanged)
        assertTrue(res.saveGlobalSettings)
        assertEquals(10, c.hostPictureBrightness)

        DreamaHostPaletteStore.save(store, c.snapshotDreamaHostUiState())
        val reloaded = DreamaHostPaletteStore.read(store)
        assertEquals(PaletteEnvironment.THEATER, reloaded.environment)
        assertEquals(
            "Saved Dreama Host room must stay GRAND_CINEMA after resident fallback + unrelated save",
            PreferenceConfiguration.VR_ENV_GRAND_CINEMA,
            reloaded.roomEnvId,
        )
        assertEquals(10, reloaded.pictureBrightness)
    }

    @Test
    fun hostTab1_multiScreen_stepperBoundsSoftHintFpsAndPersistence() {
        val store = MapPrefsStore()
        val c = newHostController(ui = DreamaHostPaletteStore.read(store))
        c.selectTab(XrShared.PALETTE_TAB_SCREEN)

        // Mac reports up to 5 extra screens (6 total), headset swapchain budget allows 15 -> max = 6
        c.syncHostMultiScreenCaps(macSupported = true, macMaxExtra = 5, headsetMaxExtra = 15)
        assertEquals(6, c.hostMultiScreenMaxTotal)
        assertEquals(null, c.hostMultiScreenDisabledMessage)
        assertFalse(c.hostMultiScreenShowSoftHint)

        // Click 「多屏 ›」 footer pill on 屏幕 tab page 0
        val multiX = (c.screenMultiBtnX0() + c.screenMultiBtnX1()) * 0.5f
        val footerY = (PaletteController.SUB_MORE_FOOTER_Y0 + PaletteController.SUB_MORE_FOOTER_Y1) * 0.5f
        val openPage = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = multiX, hoverY = footerY, clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(openPage.changed)
        assertEquals(PaletteController.SCREEN_PAGE_MULTI_SCREEN, c.activePage)
        assertTrue(c.onMultiScreenPage)

        // Stepper right button clicks up through 2, 3, 4, 5, 6 and clamps at 6 with LIMIT haptic
        val stepperPlusX = XrShared.PALETTE_ROW_X + XrShared.PALETTE_CTRL_OFFSET_X +
            XrShared.PALETTE_CTRL_W - PaletteController.STEPPER_BTN_W * 0.5f
        val stepperMinusX = XrShared.PALETTE_ROW_X + XrShared.PALETTE_CTRL_OFFSET_X +
            PaletteController.STEPPER_BTN_W * 0.5f

        for (expected in 2..6) {
            val step = c.processFrameInput(
                open = true, pinned = false, handTrackingMode = false, dimFallback = false,
                hoverX = stepperPlusX, hoverY = rowCy(0), clickState = 1,
                rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
            )
            assertTrue(step.multiScreenChanged)
            assertTrue(step.saveGlobalSettings)
            assertEquals(expected, c.hostMultiScreenDisplayCount)
            assertEquals("$expected 屏", c.formatMultiScreenCount())
            // Soft hint 「屏幕较多时可能影响流畅度」 appears strictly above 3 screens
            assertEquals(expected > 3, c.hostMultiScreenShowSoftHint)
        }
        assertEquals("屏幕较多时可能影响流畅度", c.hostStrings.multiScreenSoftHint)

        // Pushing past max (6) hits LIMIT haptic and does not change count
        val overMax = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = stepperPlusX, hoverY = rowCy(0), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertFalse(overMax.multiScreenChanged)
        assertEquals(XrShared.PALETTE_HAPTIC_LIMIT, overMax.hapticKind)
        assertEquals(6, c.hostMultiScreenDisplayCount)

        // Stepper minus drops 6 -> 5
        val minus = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = stepperMinusX, hoverY = rowCy(0), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(minus.multiScreenChanged)
        assertEquals(5, c.hostMultiScreenDisplayCount)

        // Row 1: 「副屏帧率」 switch 30 -> 60 fps (chip 1)
        val fps60 = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = chipCenterX(2, 1), hoverY = rowCy(1), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(fps60.extraScreenFpsChanged)
        assertTrue(fps60.saveGlobalSettings)
        assertEquals(60, c.hostExtraScreenFps)

        // Persist via snapshotDreamaHostUiState -> DreamaHostPaletteStore -> reload
        DreamaHostPaletteStore.save(store, c.snapshotDreamaHostUiState())
        val reloaded = DreamaHostPaletteStore.read(store)
        assertEquals(5, reloaded.multiScreenCount)
        assertEquals(60, reloaded.extraScreenFps)

        // Reset Row 0 -> back to 1 screen; Reset Row 1 -> back to 30 fps
        val resetCount = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(0), clickState = 0,
            rowStep = 0, rowReset = true, tabStep = 0, pageStep = 0,
        )
        assertTrue(resetCount.multiScreenChanged)
        assertEquals(1, c.hostMultiScreenDisplayCount)
        assertFalse(c.hostMultiScreenShowSoftHint)

        val resetFps = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 500f, hoverY = rowCy(1), clickState = 0,
            rowStep = 0, rowReset = true, tabStep = 0, pageStep = 0,
        )
        assertTrue(resetFps.extraScreenFpsChanged)
        assertEquals(30, c.hostExtraScreenFps)

        // Row 3: 「‹ 返回」 returns to Screen tab page 0
        val back = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 512f, hoverY = rowCy(3), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(back.changed)
        assertEquals(0, c.activePage)
    }

    @Test
    fun hostTab1_multiScreen_greyedWithReasonWhenMacUnsupported_andHiddenInLocalPlayback() {
        // Unsupported Mac -> greyed with Chinese reason, rows non-adjustable
        val c = newHostController()
        c.selectTab(XrShared.PALETTE_TAB_SCREEN)
        c.syncHostMultiScreenCaps(macSupported = false, macMaxExtra = 0, headsetMaxExtra = 15)
        assertEquals(1, c.hostMultiScreenMaxTotal)
        assertEquals("当前 Mac 端暂不支持多屏", c.hostMultiScreenDisabledMessage)

        val multiX = (c.screenMultiBtnX0() + c.screenMultiBtnX1()) * 0.5f
        val footerY = (PaletteController.SUB_MORE_FOOTER_Y0 + PaletteController.SUB_MORE_FOOTER_Y1) * 0.5f
        c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = multiX, hoverY = footerY, clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(c.onMultiScreenPage)
        assertFalse(c.isRowAdjustable(XrShared.PALETTE_TAB_SCREEN, PaletteController.SCREEN_PAGE_MULTI_SCREEN, 0))
        assertFalse(c.isRowAdjustable(XrShared.PALETTE_TAB_SCREEN, PaletteController.SCREEN_PAGE_MULTI_SCREEN, 1))

        // Mac supports protocol but disabled virtual display creation -> clear Mac-side reason
        c.syncHostMultiScreenCaps(macSupported = true, macMaxExtra = 0, headsetMaxExtra = 15)
        assertEquals("Mac 端未开启允许创建虚拟屏幕", c.hostMultiScreenDisabledMessage)

        // Render hash changes when applying state toggles
        c.syncHostMultiScreenCaps(macSupported = true, macMaxExtra = 10, headsetMaxExtra = 15)
        val hBefore = LongArray(2)
        val hAfter = LongArray(2)
        c.computeRenderHash(hBefore)
        c.setHostMultiScreenApplying(true, adding = true)
        c.computeRenderHash(hAfter)
        assertFalse(hBefore.contentEquals(hAfter))

        // Local playback NEVER shows multi-screen footer or page
        val local = PaletteController(sessionKind = PaletteSessionKind.LOCAL_FILE)
        local.selectTab(XrShared.PALETTE_TAB_SCREEN)
        assertFalse(local.canShowMultiScreen)
        local.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = multiX, hoverY = footerY, clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertEquals(0, local.activePage)
    }

    @Test
    fun hostTab1_multiScreen_rearrangeRequiresConfirmAndCanCancel() {
        val c = newHostController()
        c.selectTab(XrShared.PALETTE_TAB_SCREEN)
        c.syncHostMultiScreenCaps(macSupported = true, macMaxExtra = 5, headsetMaxExtra = 15)

        // Open 多屏 page
        val multiX = (c.screenMultiBtnX0() + c.screenMultiBtnX1()) * 0.5f
        val footerY = (PaletteController.SUB_MORE_FOOTER_Y0 + PaletteController.SUB_MORE_FOOTER_Y1) * 0.5f
        c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = multiX, hoverY = footerY, clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(c.onMultiScreenPage)

        // With 1 screen and 0 placed overrides, rearrange is disabled (no-op)
        assertFalse(c.hostMultiScreenCanRearrange)
        val disabledTap = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 512f, hoverY = rowCy(PaletteController.SCREEN_MULTI_REARRANGE_ROW), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertFalse(disabledTap.multiScreenRearrangeRequested)
        assertFalse(c.hostMultiScreenConfirmRearrange)

        // Increase to 3 screens and mark 2 as user-placed
        c.setHostMultiScreenCount(3)
        c.syncHostMultiScreenPlacedCount(2)
        assertTrue(c.hostMultiScreenCanRearrange)

        val hBefore = LongArray(2)
        val hAfter = LongArray(2)
        c.computeRenderHash(hBefore)

        // First tap on Row 2 arms inline confirmation without rearranging yet
        val firstTap = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 512f, hoverY = rowCy(PaletteController.SCREEN_MULTI_REARRANGE_ROW), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(firstTap.changed)
        assertFalse(firstTap.multiScreenRearrangeRequested)
        assertTrue(c.hostMultiScreenConfirmRearrange)
        c.computeRenderHash(hAfter)
        assertFalse(hBefore.contentEquals(hAfter))

        // Tapping right half (「取消」) cancels cleanly
        val cancelTap = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 760f, hoverY = rowCy(PaletteController.SCREEN_MULTI_REARRANGE_ROW), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(cancelTap.changed)
        assertFalse(cancelTap.multiScreenRearrangeRequested)
        assertFalse(c.hostMultiScreenConfirmRearrange)
        assertEquals(2, c.hostMultiScreenPlacedCount)

        // Closing palette also clears pending confirm
        c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 512f, hoverY = rowCy(PaletteController.SCREEN_MULTI_REARRANGE_ROW), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(c.hostMultiScreenConfirmRearrange)
        c.processFrameInput(
            open = false, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = -1f, hoverY = -1f, clickState = 0,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertFalse(c.hostMultiScreenConfirmRearrange)

        // Re-arm and confirm on left half (「确认重新排列」)
        c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 512f, hoverY = rowCy(PaletteController.SCREEN_MULTI_REARRANGE_ROW), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(c.hostMultiScreenConfirmRearrange)
        val confirmTap = c.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 280f, hoverY = rowCy(PaletteController.SCREEN_MULTI_REARRANGE_ROW), clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        assertTrue(confirmTap.changed)
        assertTrue(confirmTap.multiScreenRearrangeRequested)
        assertEquals("已重新排列所有副屏", confirmTap.toastMessage)
        assertFalse(c.hostMultiScreenConfirmRearrange)
        assertEquals(0, c.hostMultiScreenPlacedCount)
    }
}
