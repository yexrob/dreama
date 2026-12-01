package com.limelight.local

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import com.limelight.binding.video.XrShared
import com.limelight.local.dreamahost.DreamaDepthAlign
import com.limelight.local.stream.DepthStrength
import com.limelight.preferences.PreferenceConfiguration
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import java.io.File
import java.io.FileOutputStream
import kotlin.math.abs

/**
 * Off-screen Robolectric NATIVE-graphics render of every Dreama Host palette tab and the
 * [HostSessionStrip] through the real [PaletteRenderer] and [HostSessionStrip].
 *
 * Writes PNG previews into `player/app/build/host-ui-preview/` for visual inspection while
 * asserting active chip fills, readable text pixels, status dots, and layout integrity.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
@GraphicsMode(GraphicsMode.Mode.NATIVE)
class DreamaHostPalettePreviewTest {

    private val outDir = File("build/host-ui-preview").apply { mkdirs() }

    private fun newHostController(
        ui: DreamaHostUiState = DreamaHostUiState(),
        align: DreamaDepthAlign = DreamaDepthAlign.EXACT,
        statsOverlay: Boolean = false,
    ): PaletteController {
        val c = PaletteController(
            initialGlobal = ui.toGlobalPaletteSettings(),
            sessionKind = PaletteSessionKind.DREAMA_HOST,
        )
        c.seedDreamaHostState(ui, align, statsOverlay, defaultConvPct = 50)
        c.updateHostTelemetry(
            depthStatus = HostDepthSourceStatus.MAC,
            depthDetail = "60 fps",
            connectionSummary = "1080p · 60 fps · 14 ms",
            quality = HostConnectionQuality.GOOD,
        )
        c.syncControllerLook(modelOn = true, hands = true)
        return c
    }

    private fun renderPalette(c: PaletteController, name: String): Bitmap {
        val renderer = PaletteRenderer()
        val buf = renderer.drawIfChanged(c)
        assertNotNull("PaletteRenderer produced null buffer for $name", buf)
        val bmp = Bitmap.createBitmap(XrShared.PALETTE_TEX_W, XrShared.PALETTE_TEX_H, Bitmap.Config.ARGB_8888)
        bmp.copyPixelsFromBuffer(buf!!)
        renderer.release()
        savePng(bmp, name)
        return bmp
    }

    private fun renderStrip(
        macName: String,
        subtitle: String,
        quality: HostConnectionQuality,
        hotDisconnect: Boolean,
        name: String,
    ): Bitmap {
        val strip = HostSessionStrip("断开")
        val buf = strip.drawNow(macName, subtitle, quality, hotDisconnect, dimFallback = false)
        assertNotNull("HostSessionStrip produced null buffer for $name", buf)
        val bmp = Bitmap.createBitmap(HostSessionStrip.TEX_W, HostSessionStrip.TEX_H, Bitmap.Config.ARGB_8888)
        bmp.copyPixelsFromBuffer(buf!!)
        strip.release()
        savePng(bmp, name)
        return bmp
    }

    private fun savePng(bmp: Bitmap, name: String) {
        FileOutputStream(File(outDir, "$name.png")).use { bmp.compress(Bitmap.CompressFormat.PNG, 100, it) }
    }

    private fun brightPixels(bmp: Bitmap, x0: Int, y0: Int, x1: Int, y1: Int, minLuma: Int = 90): Int {
        var n = 0
        for (y in y0 until y1) for (x in x0 until x1) {
            val p = bmp.getPixel(x, y)
            val a = (p ushr 24) and 0xFF
            if (a < 32) continue
            val luma = (((p shr 16) and 0xFF) * 3 + ((p shr 8) and 0xFF) * 6 + (p and 0xFF)) / 10
            if (luma >= minLuma) n++
        }
        return n
    }

    private fun colorPixels(bmp: Bitmap, targetRgb: Int, tol: Int, x0: Int, y0: Int, x1: Int, y1: Int): Int {
        val tr = (targetRgb shr 16) and 0xFF
        val tg = (targetRgb shr 8) and 0xFF
        val tb = targetRgb and 0xFF
        var n = 0
        for (y in y0 until y1) for (x in x0 until x1) {
            val p = bmp.getPixel(x, y)
            if (((p ushr 24) and 0xFF) < 120) continue
            val r = (p shr 16) and 0xFF
            val g = (p shr 8) and 0xFF
            val b = p and 0xFF
            if (abs(r - tr) <= tol && abs(g - tg) <= tol && abs(b - tb) <= tol) n++
        }
        return n
    }

    @Test
    fun renderAllDreamaHostPaletteTabsAndSessionStrip() {
        // 1. Tab 0: 3D (强度 / 层次 / 会聚 / 深度来源)
        val tab3d = newHostController(
            ui = DreamaHostUiState(
                depthStrength = DepthStrength.STANDARD,
                depthLayer = DepthLayerLevel.SHALLOW,
                convergencePct = 56,
            ),
        )
        tab3d.selectTab(XrShared.PALETTE_TAB_3D)
        val bmp3d = renderPalette(tab3d, "palette-3d")
        assertTrue("3D tab renders amber active chips", colorPixels(bmp3d, 0xF0A957, 16, 0, 160, 1024, 460) > 4000)
        assertTrue(
            "3D tab row 3 shows green Mac depth dot",
            colorPixels(bmp3d, 0x5AD08E, 18, 250, 580, 520, 740) > 150,
        )

        // 2. Tab 1: 屏幕 (default cinema room 影院)
        val tabScreenRoom = newHostController(ui = DreamaHostUiState(environment = PaletteEnvironment.THEATER))
        tabScreenRoom.selectTab(XrShared.PALETTE_TAB_SCREEN)
        val bmpScreenRoom = renderPalette(tabScreenRoom, "palette-screen-room")
        assertTrue(
            "Screen tab in cinema room highlights 影院 chip",
            colorPixels(bmpScreenRoom, 0xF0A957, 16, 560, 560, 880, 720) > 2000,
        )

        // 3. Tab 1: 屏幕 (free screen in 调暗 with active size/dist/curve sliders)
        val tabScreenFree = newHostController(
            ui = DreamaHostUiState(
                environment = PaletteEnvironment.DIM,
                screenFovDeg = 62f,
                screenDistM = 2.6f,
                screenCurvaturePct = 40,
            ),
        )
        tabScreenFree.selectTab(XrShared.PALETTE_TAB_SCREEN)
        val bmpScreenFree = renderPalette(tabScreenFree, "palette-screen-free")
        assertTrue("Free screen renders active slider fills", colorPixels(bmpScreenFree, 0xF0A957, 18, 240, 170, 960, 580) > 1500)

        // 4. Tab 1 Page 1: 手模式 + 影院房间
        val tabScreenPage1 = newHostController(
            ui = DreamaHostUiState(
                environment = PaletteEnvironment.THEATER,
                roomEnvId = PreferenceConfiguration.VR_ENV_HOME_THEATER,
            ),
        )
        tabScreenPage1.selectTab(XrShared.PALETTE_TAB_SCREEN)
        tabScreenPage1.stepPage(-1)
        val bmpScreenHandRoom = renderPalette(tabScreenPage1, "palette-screen-hand-mode")
        assertTrue(
            "Hand mode + room style both render active amber chips",
            colorPixels(bmpScreenHandRoom, 0xF0A957, 16, 260, 168, 980, 620) > 4000,
        )

        // 5. Tab 2: 画面 (亮度 / 对比度 / 伽马 / 饱和度)
        val tabPicture = newHostController(
            ui = DreamaHostUiState(
                pictureBrightness = 10,
                pictureContrast = 110,
                pictureGamma = 100,
                pictureSaturation = 90,
            ),
        )
        tabPicture.selectTab(XrShared.PALETTE_TAB_DANMAKU)
        val bmpPicture = renderPalette(tabPicture, "palette-picture")
        assertTrue("Picture tab renders 4 sliders", brightPixels(bmpPicture, 40, 170, 980, 740, 90) > 6000)

        // 6. Tab 3: 串流 (深度对齐 / 统计信息 / 连接状态 / 断开连接 — no reset icons on rows 0 & 1)
        val tabStream = newHostController(align = DreamaDepthAlign.LOW_LATENCY, statsOverlay = true)
        tabStream.selectTab(XrShared.PALETTE_TAB_SUBTITLE)
        val bmpStream = renderPalette(tabStream, "palette-stream")
        assertTrue(
            "Stream tab renders disconnect danger pill",
            colorPixels(bmpStream, 0xEE8577, 24, 30, 580, 990, 745) > 300,
        )
        // Verify reset button column (x = 890..960) on rows 0 & 1 has NO bright reset glyph pixels
        assertTrue(
            "深度对齐 row must not draw a reset button",
            brightPixels(bmpStream, 890, 185, 960, 290, 110) == 0,
        )
        assertTrue(
            "统计信息 row must not draw a reset button",
            brightPixels(bmpStream, 890, 330, 960, 435, 110) == 0,
        )

        // 7. Session Strip states (good / degraded / hover disconnect)
        val stripGood = renderStrip(
            macName = "MacBook Pro",
            subtitle = "1080p · 60 fps · 14 ms",
            quality = HostConnectionQuality.GOOD,
            hotDisconnect = false,
            name = "session-strip-good",
        )
        assertTrue("Good strip has green quality dot", colorPixels(stripGood, 0x5AD08E, 18, 25, 45, 95, 125) > 200)
        // Bottom 16 px seam must stay fully transparent
        var seamOpaque = 0
        for (y in HostSessionStrip.CARD_H + 2 until HostSessionStrip.TEX_H) {
            for (x in 0 until HostSessionStrip.TEX_W) {
                if (((stripGood.getPixel(x, y) ushr 24) and 0xFF) > 0) seamOpaque++
            }
        }
        assertTrue("Bottom 16px seam is transparent", seamOpaque == 0)

        renderStrip(
            macName = "Studio Display Mac",
            subtitle = "1440p · 58 fps · 36 ms · 丢包 1.2%",
            quality = HostConnectionQuality.FAIR,
            hotDisconnect = false,
            name = "session-strip-fair",
        )
        renderStrip(
            macName = "MacBook Pro",
            subtitle = "正在重连…",
            quality = HostConnectionQuality.POOR,
            hotDisconnect = true,
            name = "session-strip-hover-disconnect",
        )

        // 8. Composite preview: Session Strip sitting directly above the Palette (exact VR stacking)
        val pad = 48
        val compW = XrShared.PALETTE_TEX_W + pad * 2
        val compH = HostSessionStrip.TEX_H + XrShared.PALETTE_TEX_H + pad * 2
        val comp = Bitmap.createBitmap(compW, compH, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(comp)
        canvas.drawColor(Color.rgb(20, 22, 28))
        canvas.drawBitmap(stripGood, pad.toFloat(), pad.toFloat(), null)
        canvas.drawBitmap(bmpStream, pad.toFloat(), (pad + HostSessionStrip.TEX_H).toFloat(), null)
        savePng(comp, "palette-with-strip")
    }

    @Test
    fun renderMultiScreenMoveBarHoverOutlineAndRearrangePalette() {
        // 1. Multi-screen palette sub-page: default 「重新排列」 and inline 「确认重新排列」 | 「取消」
        val ms = newHostController(
            ui = DreamaHostUiState(
                environment = PaletteEnvironment.DIM,
                multiScreenCount = 4,
                extraScreenFps = 30,
            ),
        )
        ms.syncHostMultiScreenCaps(macSupported = true, macMaxExtra = 15, headsetMaxExtra = 15)
        ms.syncHostMultiScreenPlacedCount(2)
        ms.selectTab(XrShared.PALETTE_TAB_SCREEN)
        val multiX = (ms.screenMultiBtnX0() + ms.screenMultiBtnX1()) * 0.5f
        val footerY = (PaletteController.SUB_MORE_FOOTER_Y0 + PaletteController.SUB_MORE_FOOTER_Y1) * 0.5f
        ms.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = multiX, hoverY = footerY, clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        val bmpMsDefault = renderPalette(ms, "palette-multiscreen-rearrange")
        assertTrue("Multi-screen rearrange page renders content", brightPixels(bmpMsDefault, 40, 170, 980, 740, 90) > 4000)

        // Tap Row 2 -> inline confirm state (hovering left 「确认重新排列」)
        val rearrangeY = XrShared.PALETTE_ROW_Y0 + PaletteController.SCREEN_MULTI_REARRANGE_ROW * XrShared.PALETTE_ROW_H +
            XrShared.PALETTE_ROW_H * 0.5f
        ms.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 512f, hoverY = rearrangeY, clickState = 1,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        ms.processFrameInput(
            open = true, pinned = false, handTrackingMode = false, dimFallback = false,
            hoverX = 280f, hoverY = rearrangeY, clickState = 0,
            rowStep = 0, rowReset = false, tabStep = 0, pageStep = 0,
        )
        val bmpMsConfirm = renderPalette(ms, "palette-multiscreen-rearrange-confirm")
        assertTrue(
            "Confirm state renders amber confirm pill",
            colorPixels(bmpMsConfirm, 0xF0A957, 16, 40, 420, 520, 560) > 4000,
        )

        // 2. HostMoveBarRenderer: render all 3 visual states (REST / HOVER / DRAG)
        val bar = HostMoveBarRenderer()
        fun grabBar(label: String, state: Int, pngName: String): Bitmap {
            val buf = bar.drawNow(label, state)
            assertNotNull("HostMoveBarRenderer produced null for $pngName", buf)
            val bmp = Bitmap.createBitmap(HostMoveBarRenderer.TEX_W, HostMoveBarRenderer.TEX_H, Bitmap.Config.ARGB_8888)
            bmp.copyPixelsFromBuffer(buf!!)
            savePng(bmp, pngName)
            return bmp
        }
        val barRest = grabBar("主屏", XrShared.HOST_BAR_STATE_REST, "move-bar-rest")
        val barHover = grabBar("屏幕 2", XrShared.HOST_BAR_STATE_HOVER, "move-bar-hover")
        val barDrag = grabBar("屏幕 10", XrShared.HOST_BAR_STATE_DRAG, "move-bar-drag")
        bar.release()

        assertTrue("Rest bar renders readable label", brightPixels(barRest, 80, 10, 432, 86, 120) > 300)
        assertTrue("Hover bar renders bright label", brightPixels(barHover, 80, 10, 432, 86, 160) > 400)
        assertTrue(
            "Drag bar renders warm amber grip and border",
            colorPixels(barDrag, 0xF0A957, 36, 40, 4, 472, 92) > 250,
        )

        // Composite sheet of all 3 move-bar states over VR dark backdrop
        val sheetW = 600
        val sheetH = 380
        val sheet = Bitmap.createBitmap(sheetW, sheetH, Bitmap.Config.ARGB_8888)
        val sc = Canvas(sheet)
        sc.drawColor(Color.rgb(18, 21, 28))
        sc.drawBitmap(barRest, 44f, 24f, null)
        sc.drawBitmap(barHover, 44f, 142f, null)
        sc.drawBitmap(barDrag, 44f, 260f, null)
        savePng(sheet, "move-bar-all-states")
    }
}
