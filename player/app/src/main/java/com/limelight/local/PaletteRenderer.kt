package com.limelight.local

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.PorterDuff
import android.graphics.RectF
import android.graphics.Typeface
import com.limelight.binding.video.ScreenReadout
import com.limelight.binding.video.XrShared
import com.limelight.local.danmaku.DanmakuPosition
import com.limelight.local.danmaku.DanmakuSettings
import com.limelight.local.dreamahost.DreamaDepthAlign
import com.limelight.local.stream.DepthStrength
import com.limelight.local.subtitle.SubtitlePosition
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.abs

/**
 * Draws the 1024x768 VR Quick Palette texture matching `design-opus/mockups/vr-palette.html`
 * and `design-opus/ux-spec.md` §6.3 onto a single preallocated Bitmap + double-buffered
 * DirectByteBuffer (zero per-frame allocations; redrawn ONLY when [PaletteController.renderSignature]
 * changes).
 */
class PaletteRenderer {
    private val width = XrShared.PALETTE_TEX_W
    private val height = XrShared.PALETTE_TEX_H

    private var bitmap: Bitmap? = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
    private var canvasRef: Canvas? = bitmap?.let { Canvas(it) }
    private val canvas: Canvas get() = canvasRef!!
    private val paint: Paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val textPaint: Paint = createTextPaint(bold = false, textSizePx = 30f, align = Paint.Align.LEFT)
    private val strokePaint: Paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val rect: RectF = RectF()
    private val iconPath: Path = Path()
    private val buffers: Array<ByteBuffer?> = arrayOf(
        ByteBuffer.allocateDirect(width * height * 4).order(ByteOrder.nativeOrder()),
        ByteBuffer.allocateDirect(width * height * 4).order(ByteOrder.nativeOrder()),
    )
    private var nextBuf = 0
    private var hasDrawn = false
    private var released = false
    private var lastHashLo = 0L
    private var lastHashHi = 0L
    private val hashScratch = LongArray(2)

    private val regularTypeface = createRegularTypeface()
    private val boldTypeface = createBoldTypeface()

    /**
     * Redraws ONLY if [controller.computeRenderHash] differs from the last uploaded sheet.
     * Zero heap allocations when unchanged.
     * Returns the ready-to-upload top-down RGBA [ByteBuffer], or `null` if unchanged.
     */
    fun drawIfChanged(controller: PaletteController): ByteBuffer? {
        if (released || bitmap == null || canvasRef == null) return null
        controller.computeRenderHash(hashScratch)
        if (hasDrawn && hashScratch[0] == lastHashLo && hashScratch[1] == lastHashHi) return null
        hasDrawn = true
        lastHashLo = hashScratch[0]
        lastHashHi = hashScratch[1]
        return drawNow(controller)
    }

    /** Forces a fresh render on next call (e.g., when session restarts). */
    fun invalidate() {
        hasDrawn = false
    }

    /** Releases bitmap and both direct staging buffers once the palette worker is shutting down. */
    fun release() {
        released = true
        hasDrawn = false
        val bmp = bitmap
        bitmap = null
        canvasRef = null
        for (i in buffers.indices) {
            buffers[i] = null
        }
        if (bmp != null && !bmp.isRecycled) {
            bmp.recycle()
        }
    }

    private fun drawNow(c: PaletteController): ByteBuffer? {
        val bmp = bitmap ?: return null
        if (canvasRef == null || bmp.isRecycled) return null
        canvas.drawColor(0, PorterDuff.Mode.SRC)
        val dimAlpha = if (c.isDimFallback) 102 else 255 // 40% software fallback when colorScale unsupported
        val saveCount = if (dimAlpha < 255) {
            rect.set(0f, 0f, width.toFloat(), height.toFloat())
            canvas.saveLayerAlpha(rect, dimAlpha)
        } else {
            canvas.save()
        }

        // Outer rounded card (1024x768, radius 48px)
        paint.style = Paint.Style.FILL
        paint.color = COLOR_BG
        rect.set(1f, 1f, width - 1f, height - 1f)
        canvas.drawRoundRect(rect, CARD_RADIUS, CARD_RADIUS, paint)

        strokePaint.style = Paint.Style.STROKE
        strokePaint.strokeWidth = 2f
        strokePaint.color = COLOR_BORDER
        canvas.drawRoundRect(rect, CARD_RADIUS, CARD_RADIUS, strokePaint)

        drawHeader(c)
        drawBody(c)

        canvas.restoreToCount(saveCount)

        val buf = buffers[nextBuf] ?: return null
        nextBuf = (nextBuf + 1) % buffers.size
        buf.rewind()
        bmp.copyPixelsToBuffer(buf)
        buf.rewind()
        return buf
    }

    private fun drawHeader(c: PaletteController) {
        val hs = c.hostStrings
        val tabLabels = if (c.isDreamaHost) {
            arrayOf(
                c.strings.tab3d,
                c.strings.tabScreen,
                hs.tabPicture,
                hs.tabStream,
            )
        } else {
            arrayOf(
                c.strings.tab3d,
                // Round the viewer the 屏幕 tab is the 舒适 tab: there is no screen, only the eyes
                if (c.immersiveActive) c.immersiveStrings.comfort.tab else c.strings.tabScreen,
                c.strings.tabDanmaku,
                c.strings.tabSubAudio,
            )
        }
        val ty = XrShared.PALETTE_TAB_Y.toFloat()
        val th = XrShared.PALETTE_TAB_H.toFloat()
        for (i in 0 until XrShared.PALETTE_TAB_COUNT) {
            val tx = PaletteController.TAB_X[i]
            val tw = PaletteController.TAB_W[i]
            val active = c.activeTab == i
            val hovered = c.hover is PaletteHover.Tab && (c.hover as PaletteHover.Tab).index == i
            if (active || hovered) {
                paint.style = Paint.Style.FILL
                paint.color = if (active) COLOR_TAB_ACTIVE_BG else COLOR_HOVER_BG
                rect.set(tx, ty, tx + tw, ty + th)
                canvas.drawRoundRect(rect, TAB_RADIUS, TAB_RADIUS, paint)
            }
            textPaint.typeface = if (active) boldTypeface else regularTypeface
            textPaint.textSize = 32f
            textPaint.textAlign = Paint.Align.CENTER
            textPaint.color = when {
                active -> COLOR_TEXT
                hovered -> COLOR_TEXT2
                else -> COLOR_TEXT3
            }
            val cy = ty + th * 0.5f + 11f
            canvas.drawText(tabLabels[i], tx + tw * 0.5f, cy, textPaint)
        }

        // Pin / Unpin (controller) or Close × (hand-tracking) button
        val px = XrShared.PALETTE_PIN_X.toFloat()
        val py = XrShared.PALETTE_PIN_Y.toFloat()
        val ps = XrShared.PALETTE_PIN_SIZE.toFloat()
        val pinHot = c.hover is PaletteHover.Pin
        paint.style = Paint.Style.FILL
        paint.color = when {
            !c.isHandTrackingMode && c.isPinned -> COLOR_AMBER_TINT
            pinHot -> COLOR_CHIP_HOVER_BG
            else -> COLOR_CHIP_BG
        }
        rect.set(px, py, px + ps, py + ps)
        canvas.drawRoundRect(rect, TAB_RADIUS, TAB_RADIUS, paint)

        val cx = px + ps * 0.5f
        val cy = py + ps * 0.5f
        if (c.isHandTrackingMode) {
            drawCloseIcon(cx, cy, if (pinHot) COLOR_TEXT else COLOR_TEXT2)
        } else {
            drawPinIcon(cx, cy, c.isPinned, if (c.isPinned) COLOR_AMBER else if (pinHot) COLOR_TEXT else COLOR_TEXT2)
        }

        // Divider below header (between tab bottom 152 and row0 top 168)
        paint.style = Paint.Style.FILL
        paint.color = COLOR_DIVIDER
        canvas.drawRect(24f, 159f, width - 24f, 161f, paint)
    }

    private fun drawBody(c: PaletteController) {
        if (c.isDreamaHost) {
            when (c.activeTab) {
                XrShared.PALETTE_TAB_3D -> drawHostTab3d(c)
                XrShared.PALETTE_TAB_SCREEN -> drawTabScreen(c)
                XrShared.PALETTE_TAB_DANMAKU -> drawHostTabPicture(c)
                XrShared.PALETTE_TAB_SUBTITLE -> drawHostTabStream(c)
            }
            return
        }
        when (c.activeTab) {
            XrShared.PALETTE_TAB_3D -> drawTab3d(c)
            XrShared.PALETTE_TAB_SCREEN -> if (c.immersiveActive) drawTabComfort(c) else drawTabScreen(c)
            XrShared.PALETTE_TAB_DANMAKU -> drawTabDanmaku(c)
            XrShared.PALETTE_TAB_SUBTITLE -> drawTabSubAudio(c)
        }
    }

    private fun drawHostTab3d(c: PaletteController) {
        val s = c.strings
        val hs = c.hostStrings
        val strengthErr = c.strengthDisabledMessage
        if (strengthErr != null) {
            drawDisabledRow(c, 0, s.row3dStrength, strengthErr)
        } else {
            drawChipsRow(
                c, 0, s.row3dStrength,
                arrayOf(s.strengthOff, s.strengthSoft, s.strengthStandard, s.strengthStrong),
                c.effectiveStrength.ordinal, enabled = true,
            )
        }
        drawChipsRow(
            c, 1, s.row3dLayer,
            arrayOf(s.layerOff, s.layerShallow, s.layerMedium, s.layerDeep),
            c.global.depthLayer.ordinal, enabled = true,
        )
        val defaultConvFrac = ((c.hostDefaultConvergencePct - 10) / 80f).coerceIn(0f, 1f)
        drawSliderRow(
            c, 2, hs.row3dConvergence,
            progress = c.sliderNormalized(XrShared.PALETTE_TAB_3D, 0, 2),
            valueText = c.formatConvergenceValue(),
            onDetent = c.hostConvergencePct == c.hostDefaultConvergencePct,
            ticks = floatArrayOf(defaultConvFrac),
            enabled = true,
        )
        val dotColor = when {
            c.effectiveStrength == DepthStrength.OFF -> COLOR_TEXT3
            c.hostDepthSourceStatus == HostDepthSourceStatus.MAC -> HostSessionStrip.COLOR_QUALITY_GOOD
            c.hostDepthSourceStatus == HostDepthSourceStatus.WAITING_MAC -> COLOR_AMBER
            c.hostDepthSourceStatus == HostDepthSourceStatus.CROSSFADE -> COLOR_AMBER
            c.hostDepthSourceStatus == HostDepthSourceStatus.DEVICE -> COLOR_AMBER
            c.hostDepthSourceStatus == HostDepthSourceStatus.DEVICE_LOADING -> COLOR_AMBER
            else -> COLOR_TEXT3
        }
        drawStatusRow(3, hs.row3dDepthSource, c.formatHostDepthSourceLabel(), dotColor)
    }

    private fun drawHostTabPicture(c: PaletteController) {
        val hs = c.hostStrings
        val labels = arrayOf(hs.rowBrightness, hs.rowContrast, hs.rowGamma, hs.rowSaturation)
        val defaults = floatArrayOf(0.5f, 0.5f, 50f / 150f, 0.5f)
        val atDefaults = booleanArrayOf(
            c.hostPictureBrightness == XrShared.PICTURE_BRIGHTNESS_DEFAULT,
            c.hostPictureContrast == XrShared.PICTURE_CONTRAST_DEFAULT,
            c.hostPictureGamma == XrShared.PICTURE_GAMMA_DEFAULT,
            c.hostPictureSaturation == XrShared.PICTURE_SATURATION_DEFAULT,
        )
        for (row in 0..3) {
            drawSliderRow(
                c, row, labels[row],
                progress = c.sliderNormalized(XrShared.PALETTE_TAB_DANMAKU, 0, row),
                valueText = c.formatHostPictureValue(row),
                onDetent = atDefaults[row],
                ticks = floatArrayOf(defaults[row]),
                enabled = true,
            )
        }
    }

    private fun drawHostTabStream(c: PaletteController) {
        val s = c.strings
        val hs = c.hostStrings
        drawChipsRow(
            c, 0, hs.rowDepthAlign,
            arrayOf(hs.alignExact, hs.alignLowLatency),
            if (c.hostDepthAlign == DreamaDepthAlign.EXACT) 0 else 1,
            enabled = true,
        )
        drawChipsRow(
            c, 1, hs.rowStatsOverlay,
            arrayOf(s.toggleOn, s.toggleOff),
            if (c.hostStatsOverlay) 0 else 1,
            enabled = true,
        )
        val connText = c.hostConnectionSummary.ifBlank { "Mac" }
        drawStatusRow(
            2, hs.rowConnection, connText,
            HostSessionStrip.qualityColor(c.hostConnectionQuality),
        )
        drawDangerActionRow(c, PaletteController.HOST_DISCONNECT_ROW, hs.actionDisconnect, hs.actionDisconnectSub)
    }

    private fun drawTab3d(c: PaletteController) {
        val s = c.strings
        val strengthErr = c.strengthDisabledMessage
        if (strengthErr != null) {
            drawDisabledRow(c, 0, s.row3dStrength, strengthErr)
        } else {
            drawChipsRow(
                c, 0, s.row3dStrength,
                arrayOf(s.strengthOff, s.strengthSoft, s.strengthStandard, s.strengthStrong),
                c.effectiveStrength.ordinal, enabled = true,
            )
        }
        val imm = c.immersiveStrings
        drawChipsRow(
            c, 1, s.row3dSource,
            arrayOf(s.sourceAuto, s.sourceSbs, s.sourceOu, imm.source180, imm.source360),
            c.effectiveSourceFormat.ordinal, enabled = true,
        )
        if (c.immersiveActive) {
            // A round picture: how its eyes are packed, in place of the danmaku's float
            drawChipsRow(
                c, 2, imm.rowLayout,
                arrayOf(imm.layoutMono, imm.layoutSbs, imm.layoutOu),
                c.effectiveImmersiveLayout.ordinal, enabled = true,
            )
            // How it goes up, with the way out for a headset that shows it wrong or not at all
            drawChipsRowWithHint(
                c, imm.rowDisplay,
                arrayOf(imm.displayStandard, imm.displayCompat),
                if (c.global.immersiveOwnPass) 1 else 0,
                imm.displayHint,
            )
        } else {
            drawFloatRow(c, 2, s.row3dFloat)
            drawChipsRow(
                c, 3, s.row3dLayer,
                arrayOf(s.layerOff, s.layerShallow, s.layerMedium, s.layerDeep),
                c.global.depthLayer.ordinal, enabled = true,
            )
        }
    }

    /**
     * The 舒适 tab round the viewer (ImmersiveComfort.kt): a page's three sliders, each with its
     * tick at the player's own default and its reset, and the fourth row the way to the other
     * page. A 单眼 picture's eye rows say why they cannot be used. Under the first page's 更多
     * row the 「手模式 ›」 link leads to the 屏幕 tab's 「手模式」 page, shown here as a third.
     */
    private fun drawTabComfort(c: PaletteController) {
        if (c.onHandModePage) {
            drawTabScreenHandMode(c)
            return
        }
        val s = c.immersiveStrings.comfort
        val page = c.activePage
        for (row in 0 until ImmersiveComfortRow.NAV_ROW) {
            val r = ImmersiveComfortRow.at(page, row) ?: continue
            val label = when (r) {
                ImmersiveComfortRow.UI_DIST -> s.rowUiDist
                ImmersiveComfortRow.PARALLAX -> s.rowParallax
                ImmersiveComfortRow.VERTICAL -> s.rowVertical
                ImmersiveComfortRow.PITCH -> s.rowPitch
                ImmersiveComfortRow.ROLL -> s.rowRoll
                ImmersiveComfortRow.DIM -> s.rowDim
            }
            val reason = c.comfortDisabledMessage(r)
            if (reason != null) {
                drawDisabledRow(c, row, label, reason)
                continue
            }
            drawSliderRow(
                c, row, label,
                progress = c.sliderNormalized(XrShared.PALETTE_TAB_SCREEN, page, row),
                valueText = c.formatComfortValue(r),
                onDetent = c.global.immersiveComfort.steps(r) == r.defaultSteps,
                ticks = floatArrayOf(r.fraction(r.defaultSteps)),
                enabled = true,
            )
        }
        if (page == 0) {
            drawCompactNavRow(c, ImmersiveComfortRow.NAV_ROW, s.more)
            drawFooterDivider()
            drawScreenMoreLink(c)
        } else {
            drawNavRow(c, ImmersiveComfortRow.NAV_ROW, s.back, forward = false, enabled = true)
        }
    }

    private fun drawTabScreen(c: PaletteController) {
        if (c.screenPage == PaletteController.SCREEN_PAGE_HAND_MODE) {
            drawTabScreenHandMode(c)
            return
        }
        if (c.onPtWindowPage) {
            drawTabScreenPtWindow(c)
            return
        }
        if (c.onMultiScreenPage) {
            drawTabScreenMultiScreen(c)
            return
        }
        val s = c.strings
        val sizeErr = c.screenSizeDisabledMessage
        if (sizeErr != null) {
            drawDisabledRow(c, 0, s.rowScreenSize, sizeErr)
        } else {
            drawSliderRow(
                c, 0, s.rowScreenSize,
                progress = c.sliderNormalized(XrShared.PALETTE_TAB_SCREEN, 0, 0),
                valueText = c.formatSizeValue(),
                onDetent = PaletteController.isFovDetent(c.global.screenFovDeg),
                ticks = ScreenReadout.SIZE_TICK_POSITIONS,
                enabled = true,
            )
        }
        val distErr = c.screenDistDisabledMessage
        if (distErr != null) {
            drawDisabledRow(c, 1, s.rowScreenDist, distErr)
        } else {
            // [巨幕] chip, the distance, then its track (the 3D page's float row layout)
            drawChipSliderRow(
                c, 1, s.rowScreenDist,
                chipLabel = s.screenGiant,
                chipActive = c.global.screenGiant,
                progress = c.sliderNormalized(XrShared.PALETTE_TAB_SCREEN, 0, 1),
                ticks = ScreenReadout.DIST_TICK_POSITIONS,
                valueText = c.formatDistValue(),
                valueOnDetent = PaletteController.isDistDetent(c.global.screenDistM),
            )
        }
        val curveErr = c.curvatureDisabledMessage
        if (curveErr != null) {
            drawDisabledRow(c, 2, s.rowScreenCurve, curveErr)
        } else {
            drawSliderRow(
                c, 2, s.rowScreenCurve,
                progress = c.sliderNormalized(XrShared.PALETTE_TAB_SCREEN, 0, 2),
                valueText = c.formatCurveValue(),
                onDetent = c.global.screenCurvaturePct == 0,
                ticks = null,
                enabled = true,
            )
        }
        val envErr = c.environmentDisabledMessage
        if (envErr != null) {
            drawDisabledRow(c, 3, s.rowScreenEnv, envErr)
            // The way to 「多屏」, 「透视键盘区」, and 「手模式」 stays, the gesture hint goes with the room
            drawFooterDivider()
            if (c.canShowMultiScreen) {
                drawScreenMultiLink(c)
            }
            if (c.canShowPtWindow) {
                drawScreenPtWinLink(c)
            }
            drawScreenMoreLink(c)
        } else {
            drawChipsRowWithHint(
                c, s.rowScreenEnv,
                arrayOf(s.envPassthrough, s.envDim, s.envTheater, s.envVoid),
                c.global.environment.ordinal,
                if (c.isDreamaHost) c.hostStrings.hostScreenGestureHint else s.screenGestureHint,
                screenMoreLink = true,
            )
        }
    }

    /**
     * The 屏幕 tab's second page: 「手模式」 [开] [关] (开 draws a hand at each grip, 关 the
     * controller; either way the model is shown), a dim line saying so, and "‹ 返回". With the
     * model off in the 显示 panel neither chip is chosen and the line says how to bring it back.
     * In Dreama Host sessions, Row 2 also offers 「影院房间」 (家庭影院 / 巨幕影厅 / 霓虹空间).
     */
    private fun drawTabScreenHandMode(c: PaletteController) {
        val s = c.strings
        val hs = c.hostStrings
        drawChipsRow(
            c, PaletteController.SCREEN_HAND_MODE_ROW, s.rowHandMode,
            arrayOf(s.toggleOn, s.toggleOff),
            c.handModeChip, enabled = true,
        )
        drawInfoRow(1, if (c.controllerModelOn) s.handModeHint else s.handModeModelOffHint, primary = false)
        if (c.isDreamaHost) {
            val selectedRoom = if (c.global.environment == PaletteEnvironment.THEATER) {
                DreamaHostPaletteStore.roomIndexForEnvId(c.hostRoomEnvId)
            } else {
                -1
            }
            drawChipsRow(
                c, PaletteController.HOST_SCREEN_ROOM_ROW, hs.rowRoomStyle,
                arrayOf(hs.roomHomeTheater, hs.roomGrandCinema, hs.roomSynthwave),
                selectedRoom, enabled = true,
            )
        }
        drawNavRow(c, 3, s.danmakuBack, forward = false, enabled = true)
    }

    /**
     * The 屏幕 tab's passthrough keyboard window page (only shown when ALPHA_BLEND is supported):
     * Row 0 = 「透视键盘区」 [开] [关], Row 1 = 「重新划定」/「划定区域」/「完成划定」 action button,
     * Row 2 = usage/editing hint, Row 3 = "‹ 返回".
     */
    private fun drawTabScreenPtWindow(c: PaletteController) {
        val s = c.strings
        drawChipsRow(
            c, PaletteController.SCREEN_PT_WIN_TOGGLE_ROW, s.rowPtWindow,
            arrayOf(s.toggleOn, s.toggleOff),
            if (c.ptWindowEnabled) 0 else 1,
            enabled = true,
        )

        // Row 1: 「重新划定」 / 「划定区域」 / 「完成划定」 action pill
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + PaletteController.SCREEN_PT_WIN_ACTION_ROW * XrShared.PALETTE_ROW_H).toFloat()
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val hot = rowHover(c, PaletteController.SCREEN_PT_WIN_ACTION_ROW) != null
        val editing = c.ptWindowEditing
        val pillY = ry + 24f
        val pillH = 96f
        paint.style = Paint.Style.FILL
        paint.color = when {
            editing -> COLOR_AMBER
            hot -> COLOR_CHIP_HOVER_BG
            else -> COLOR_CHIP_BG
        }
        rect.set(rx + 12f, pillY, rx + rw - 12f, pillY + pillH)
        canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)

        val actionLabel = when {
            editing -> s.ptWindowDone
            c.ptWindowHasRegion -> s.ptWindowRemark
            else -> s.ptWindowMark
        }
        textPaint.typeface = if (editing) boldTypeface else regularTypeface
        textPaint.textSize = 32f
        textPaint.textAlign = Paint.Align.CENTER
        textPaint.color = when {
            editing -> COLOR_ON_AMBER
            hot -> COLOR_TEXT
            else -> COLOR_TEXT2
        }
        canvas.drawText(actionLabel, rx + rw * 0.5f, pillY + pillH * 0.5f + 11f, textPaint)

        val hint = if (editing) s.ptWindowEditingHint else s.ptWindowHint
        drawInfoRow(2, hint, primary = editing)
        drawNavRow(c, 3, s.danmakuBack, forward = false, enabled = true)
    }

    /**
     * Dreama Host 屏幕 tab's multi-screen page (「多屏」):
     * - Row 0: 「多屏」 stepper (1..min(Mac max, headset limit)), or greyed with reason if unsupported
     * - Row 1: 「副屏帧率」 chips ([30 fps] [60 fps]), or greyed when multi-screen unavailable
     * - Row 2: 「重新排列」 action pill (with inline 「确认重新排列」 | 「取消」 confirmation)
     * - Row 3: "‹ 返回" + bottom status strip (applying / >3-screen smoothness hint / limit hint)
     */
    private fun drawTabScreenMultiScreen(c: PaletteController) {
        val s = c.strings
        val hs = c.hostStrings
        val disabledReason = c.hostMultiScreenDisabledMessage
        if (disabledReason != null) {
            drawDisabledRow(c, PaletteController.SCREEN_MULTI_COUNT_ROW, hs.rowMultiScreen, disabledReason)
            drawDisabledRow(c, PaletteController.SCREEN_MULTI_FPS_ROW, hs.rowExtraScreenFps, disabledReason)
            drawNavRow(c, 3, s.danmakuBack, forward = false, enabled = true)
            return
        }
        val count = c.hostMultiScreenDisplayCount
        val maxTotal = c.hostMultiScreenMaxTotal
        val applyText = if (c.hostMultiScreenAdding) hs.multiScreenApplying else hs.multiScreenUpdating
        drawStepperRow(
            c = c,
            row = PaletteController.SCREEN_MULTI_COUNT_ROW,
            label = hs.rowMultiScreen,
            valueLabel = c.formatMultiScreenCount(),
            suffix = if (c.hostMultiScreenApplying) applyText else null,
            suffixIsReason = false,
            prevEnabled = count > 1,
            nextEnabled = count < maxTotal,
            changing = c.hostMultiScreenApplying,
        )
        drawChipsRow(
            c = c,
            row = PaletteController.SCREEN_MULTI_FPS_ROW,
            label = hs.rowExtraScreenFps,
            options = arrayOf(hs.multiScreenFps30, hs.multiScreenFps60),
            selected = if (c.hostExtraScreenFps >= DreamaHostPaletteStore.EXTRA_SCREEN_FPS_HIGH) 1 else 0,
            enabled = true,
        )
        drawMultiScreenRearrangeRow(c, PaletteController.SCREEN_MULTI_REARRANGE_ROW)
        val infoText = when {
            c.hostMultiScreenApplying -> applyText
            c.hostMultiScreenShowSoftHint -> hs.multiScreenSoftHint
            else -> c.formatMultiScreenLimitHint()
        }
        val highlight = c.hostMultiScreenApplying || c.hostMultiScreenShowSoftHint
        drawNavRowWithStatusFooter(
            c = c,
            row = 3,
            text = s.danmakuBack,
            forward = false,
            enabled = true,
            statusText = infoText,
            statusHighlight = highlight,
        )
    }

    /** Row 2 on 多屏 page: 「重新排列」 button, expanding into 「确认重新排列」 | 「取消」 inline. */
    private fun drawMultiScreenRearrangeRow(c: PaletteController, row: Int) {
        val hs = c.hostStrings
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val pillH = 88f
        val pillY = ry + (rh - pillH) * 0.5f
        val leftX = rx + 12f
        val rightX = rx + rw - 12f
        val enabled = c.hostMultiScreenCanRearrange
        val hover = rowHover(c, row)

        if (c.hostMultiScreenConfirmRearrange && enabled) {
            val gap = 16f
            val midX = (leftX + rightX) * 0.5f
            val leftHot = hover != null && hover.splitSide <= 0
            val rightHot = hover != null && hover.splitSide > 0

            // Left pill: 「确认重新排列」 (warm amber highlight)
            paint.style = Paint.Style.FILL
            paint.color = if (leftHot) COLOR_AMBER else COLOR_AMBER_TINT
            rect.set(leftX, pillY, midX - gap * 0.5f, pillY + pillH)
            canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)
            if (!leftHot) {
                strokePaint.style = Paint.Style.STROKE
                strokePaint.strokeWidth = 2f
                strokePaint.color = COLOR_AMBER
                canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, strokePaint)
            }
            textPaint.typeface = boldTypeface
            textPaint.textSize = 30f
            textPaint.textAlign = Paint.Align.CENTER
            textPaint.color = if (leftHot) COLOR_ON_AMBER else COLOR_AMBER
            canvas.drawText(
                hs.multiScreenRearrangeConfirm,
                (leftX + midX - gap * 0.5f) * 0.5f,
                pillY + pillH * 0.5f + 10f,
                textPaint,
            )

            // Right pill: 「取消」
            paint.style = Paint.Style.FILL
            paint.color = if (rightHot) COLOR_CHIP_HOVER_BG else COLOR_CHIP_BG
            rect.set(midX + gap * 0.5f, pillY, rightX, pillY + pillH)
            canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)
            textPaint.typeface = regularTypeface
            textPaint.textSize = 30f
            textPaint.textAlign = Paint.Align.CENTER
            textPaint.color = if (rightHot) COLOR_TEXT else COLOR_TEXT2
            canvas.drawText(
                hs.multiScreenRearrangeCancel,
                (midX + gap * 0.5f + rightX) * 0.5f,
                pillY + pillH * 0.5f + 10f,
                textPaint,
            )
            return
        }

        val hot = enabled && hover != null
        paint.style = Paint.Style.FILL
        paint.color = when {
            !enabled -> COLOR_CHIP_DISABLED_BG
            hot -> COLOR_CHIP_HOVER_BG
            else -> COLOR_CHIP_BG
        }
        rect.set(leftX, pillY, rightX, pillY + pillH)
        canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)

        textPaint.typeface = if (hot) boldTypeface else regularTypeface
        textPaint.textSize = 30f
        textPaint.textAlign = Paint.Align.CENTER
        textPaint.color = when {
            !enabled -> COLOR_DISABLED
            hot -> COLOR_TEXT
            else -> COLOR_TEXT2
        }
        canvas.drawText(
            hs.multiScreenRearrange,
            (leftX + rightX) * 0.5f,
            pillY + pillH * 0.5f + 10f,
            textPaint,
        )
    }

    /** The 「多屏 ›」 pill on the Dreama Host 屏幕 tab's first page footer. */
    private fun drawScreenMultiLink(c: PaletteController) {
        val x0 = c.screenMultiBtnX0()
        val x1 = c.screenMultiBtnX1()
        val hot = c.hover is PaletteHover.ScreenMultiScreenFooter
        val activeMulti = c.hostMultiScreenDisabledMessage == null && c.hostMultiScreenDisplayCount > 1
        paint.style = Paint.Style.FILL
        paint.color = if (hot) COLOR_CHIP_HOVER_BG else COLOR_CHIP_BG
        rect.set(x0, 718f, x1, 760f)
        canvas.drawRoundRect(rect, 14f, 14f, paint)

        val textShift = if (activeMulti) 10f else 0f
        if (activeMulti) {
            paint.color = COLOR_AMBER
            canvas.drawCircle(x0 + 18f, 739f, 5.5f, paint)
        }
        textPaint.typeface = regularTypeface
        textPaint.textSize = 25f
        textPaint.textAlign = Paint.Align.CENTER
        textPaint.color = when {
            hot -> COLOR_TEXT
            activeMulti -> COLOR_AMBER
            else -> COLOR_TEXT2
        }
        val label = if (activeMulti) {
            "${c.hostStrings.rowMultiScreen} ${c.hostMultiScreenDisplayCount} ›"
        } else {
            "${c.hostStrings.rowMultiScreen}  ›"
        }
        canvas.drawText(
            ellipsize(label, x1 - x0 - 20f - textShift),
            (x0 + x1) * 0.5f + textShift * 0.5f, 748f, textPaint,
        )
    }

    /** The 「透视键盘区 ›」 pill beside 「手模式 ›」 on the 屏幕 tab's first page footer. */
    private fun drawScreenPtWinLink(c: PaletteController) {
        val x0 = PaletteController.SCREEN_PT_WIN_BTN_X0
        val x1 = PaletteController.SCREEN_PT_WIN_BTN_X1
        val hot = c.hover is PaletteHover.ScreenPtWinFooter
        paint.style = Paint.Style.FILL
        paint.color = if (hot) COLOR_CHIP_HOVER_BG else COLOR_CHIP_BG
        rect.set(x0, 718f, x1, 760f)
        canvas.drawRoundRect(rect, 14f, 14f, paint)

        val textShift = if (c.ptWindowEnabled) 10f else 0f
        if (c.ptWindowEnabled) {
            paint.color = COLOR_AMBER
            canvas.drawCircle(x0 + 20f, 739f, 5.5f, paint)
        }
        textPaint.typeface = regularTypeface
        textPaint.textSize = 25f
        textPaint.textAlign = Paint.Align.CENTER
        textPaint.color = when {
            hot -> COLOR_TEXT
            c.ptWindowEnabled -> COLOR_AMBER
            else -> COLOR_TEXT2
        }
        canvas.drawText(
            ellipsize("${c.strings.rowPtWindow}  ›", x1 - x0 - 24f - textShift),
            (x0 + x1) * 0.5f + textShift * 0.5f, 748f, textPaint,
        )
    }

    /**
     * A forward nav row drawn high in its row, as [drawNavRowWithStoragePermFooter] does, so the
     * footer strip under it (y = 714..760) has room for a link.
     */
    private fun drawCompactNavRow(c: PaletteController, row: Int, text: String) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val hot = rowHover(c, row) != null
        val pillY = ry + 14f
        val pillH = 76f
        paint.style = Paint.Style.FILL
        paint.color = if (hot) COLOR_CHIP_HOVER_BG else COLOR_CHIP_BG
        rect.set(rx + 12f, pillY, rx + rw - 12f, pillY + pillH)
        canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)

        textPaint.typeface = regularTypeface
        textPaint.textSize = 30f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = if (hot) COLOR_TEXT else COLOR_TEXT2
        canvas.drawText("$text  ›", rx + 40f, pillY + pillH * 0.5f + 10f, textPaint)
    }

    private fun drawFooterDivider() {
        paint.style = Paint.Style.FILL
        paint.color = COLOR_DIVIDER
        canvas.drawRect(36f, 712f, width - 36f, 714f, paint)
    }

    /** The 「手模式 ›」 pill at the right of the 屏幕 tab's footer strip (y = 718..760). */
    private fun drawScreenMoreLink(c: PaletteController) {
        val x0 = PaletteController.SCREEN_MORE_BTN_X0
        val x1 = PaletteController.SCREEN_MORE_BTN_X1
        val hot = c.hover is PaletteHover.ScreenMoreFooter
        paint.style = Paint.Style.FILL
        paint.color = if (hot) COLOR_CHIP_HOVER_BG else COLOR_CHIP_BG
        rect.set(x0, 718f, x1, 760f)
        canvas.drawRoundRect(rect, 14f, 14f, paint)

        textPaint.typeface = regularTypeface
        textPaint.textSize = 25f
        textPaint.textAlign = Paint.Align.CENTER
        textPaint.color = if (hot) COLOR_TEXT else COLOR_TEXT2
        canvas.drawText(
            ellipsize("${c.strings.screenMoreHandMode}  ›", x1 - x0 - 16f),
            (x0 + x1) * 0.5f, 748f, textPaint,
        )
    }

    /**
     * Draws Row 3 as chips, slightly compact vertically, so a crisp, unobstructed hint strip sits
     * along the bottom edge (y = 714..760): the Screen tab's environment with its gesture hint,
     * and the 3D tab's 显示方式 round the viewer with its way out.
     */
    private fun drawChipsRowWithHint(
        c: PaletteController,
        label: String,
        options: Array<String>,
        selected: Int,
        hint: String,
        screenMoreLink: Boolean = false,
    ) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + 3 * XrShared.PALETTE_ROW_H).toFloat() // 600
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val rowTop = ry + 6f   // 606
        val rowBot = ry + 106f // 706
        val rowMid = (rowTop + rowBot) * 0.5f // 656
        val hovered = rowHover(c, 3) != null
        if (hovered) {
            paint.style = Paint.Style.FILL
            paint.color = COLOR_ROW_HOVER
            rect.set(rx, rowTop, rx + rw, rowBot)
            canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)
        }
        textPaint.typeface = regularTypeface
        textPaint.textSize = 32f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = if (hovered) COLOR_TEXT else COLOR_TEXT2
        canvas.drawText(label, rx + XrShared.PALETTE_LABEL_OFFSET_X, rowMid + 11f, textPaint)

        val startX = rx + XrShared.PALETTE_CTRL_OFFSET_X
        val totalW = XrShared.PALETTE_CTRL_W.toFloat()
        val count = options.size
        val gap = PaletteController.chipGapForCount(count)
        val chipW = (totalW - gap * (count - 1)) / count
        val chipH = 76f
        val chipY = rowMid - chipH * 0.5f
        val hoverChip = rowHover(c, 3)?.chipIndex ?: -1
        for (i in 0 until count) {
            val cx = startX + i * (chipW + gap)
            val isSel = i == selected
            val isHot = i == hoverChip
            paint.style = Paint.Style.FILL
            paint.color = when {
                isSel -> COLOR_AMBER
                isHot -> COLOR_CHIP_HOVER_BG
                else -> COLOR_CHIP_BG
            }
            rect.set(cx, chipY, cx + chipW, chipY + chipH)
            canvas.drawRoundRect(rect, CHIP_RADIUS, CHIP_RADIUS, paint)

            textPaint.typeface = if (isSel) boldTypeface else regularTypeface
            textPaint.textSize = 28f
            textPaint.textAlign = Paint.Align.CENTER
            textPaint.color = when {
                isSel -> COLOR_ON_AMBER
                isHot -> COLOR_TEXT
                else -> COLOR_TEXT2
            }
            canvas.drawText(options[i], cx + chipW * 0.5f, chipY + chipH * 0.5f + 10f, textPaint)
        }

        if (c.isRowResetVisible(c.activeTab, c.activePage, 3)) {
            val hitCx = rx + XrShared.PALETTE_RESET_OFFSET_X + XrShared.PALETTE_RESET_SIZE * 0.5f
            val visSize = 76f
            val hot = rowHover(c, 3)?.onReset == true
            paint.style = Paint.Style.FILL
            paint.color = if (hot) COLOR_CHIP_HOVER_BG else COLOR_CHIP_BG
            rect.set(hitCx - visSize * 0.5f, rowMid - visSize * 0.5f, hitCx + visSize * 0.5f, rowMid + visSize * 0.5f)
            canvas.drawRoundRect(rect, 20f, 20f, paint)
            drawResetIcon(hitCx, rowMid, if (hot) COLOR_TEXT else COLOR_TEXT2)
        }

        // Subtle divider + screen manipulation gesture hint line
        drawFooterDivider()

        textPaint.typeface = regularTypeface
        textPaint.textSize = 26f
        textPaint.color = COLOR_TEXT3
        if (screenMoreLink) {
            // The hint moves left to make room for 「多屏 ›」 (Dreama Host), 「透视键盘区 ›」, and 「手模式 ›」
            textPaint.textAlign = Paint.Align.LEFT
            val showMultiLink = c.canShowMultiScreen
            val showPtLink = c.canShowPtWindow
            val hintRight = when {
                showMultiLink -> c.screenMultiBtnX0()
                showPtLink -> PaletteController.SCREEN_PT_WIN_BTN_X0
                else -> PaletteController.SCREEN_MORE_BTN_X0
            }
            canvas.drawText(ellipsize(hint, hintRight - 56f), 40f, 748f, textPaint)
            if (showMultiLink) {
                drawScreenMultiLink(c)
            }
            if (showPtLink) {
                drawScreenPtWinLink(c)
            }
            drawScreenMoreLink(c)
        } else {
            textPaint.textAlign = Paint.Align.CENTER
            canvas.drawText(ellipsize(hint, width - 72f), width * 0.5f, 748f, textPaint)
        }
    }

    private fun drawTabDanmaku(c: PaletteController) {
        val s = c.strings
        if (c.danmakuGlUnavailable) {
            drawInfoRow(0, s.danmakuGlUnavailableTitle, primary = true)
            drawInfoRow(1, s.danmakuGlUnavailableSub, primary = false)
            return
        }
        if (c.danmakuLoadFailed) {
            drawDanmakuFailedRow(c)
            return
        }
        val on = c.danmakuControlsEnabled
        val pos = c.global.danmakuPosition
        val footerText = when {
            // Danmaku stays off a round picture (no screen to keep it beside); the settings
            // here are everyone's and still change
            c.immersiveActive -> c.immersiveStrings.danmakuHidden
            c.showDanmakuAboveFallbackBanner -> s.dmAboveFallbackBanner
            c.showDanmakuBelowFallbackBanner -> s.dmBelowFallbackBanner
            c.showDanmakuEmptyNotice -> s.danmakuEmptyNotice
            else -> null
        }

        when (c.danmakuPage) {
            0 -> {
                // F3 + Part B: Position control is Row 0 in order 上方 / 下方 / 环绕 / 跨屏 / 屏内
                drawChipsRow(
                    c, 0, s.rowDanmakuPos,
                    PaletteController.danmakuPosChipLabels(s),
                    PaletteController.danmakuPositionToChipIndex(pos), enabled = on,
                )
                if (c.danmakuSupported) {
                    drawChipsRow(
                        c, 1, s.rowDanmakuToggle,
                        arrayOf(s.toggleOn, s.toggleOff),
                        if (c.global.danmakuOn) 0 else 1, enabled = true,
                    )
                } else {
                    drawInfoRow(1, s.dmUnsupportedBanner, primary = false)
                }
                drawSliderRow(
                    c, 2, s.rowDanmakuOpacity,
                    progress = c.sliderNormalized(XrShared.PALETTE_TAB_DANMAKU, 0, 2),
                    valueText = "${c.global.danmakuOpacityPct}%",
                    onDetent = c.global.danmakuOpacityPct == PaletteController.DEFAULT_DANMAKU_OPACITY,
                    ticks = null,
                    enabled = on,
                )
                when {
                    c.showDanmakuStoragePermHint ->
                        drawNavRowWithStoragePermFooter(c, 3, s.danmakuMoreZone, forward = true, enabled = on, hintText = s.danmakuStoragePermHint)
                    footerText != null ->
                        drawNavRowWithStatusFooter(c, 3, s.danmakuMoreZone, forward = true, enabled = on, statusText = footerText)
                    else ->
                        drawNavRow(c, 3, s.danmakuMoreZone, forward = true, enabled = on)
                }
            }
            1 -> {
                val isStrip = pos == DanmakuPosition.ABOVE || pos == DanmakuPosition.BELOW
                val isSurround = pos == DanmakuPosition.SURROUND
                if (pos == DanmakuPosition.INSIDE) {
                    drawDisabledRow(c, 0, s.rowDmWidth, s.dmWidthInsideDisabled)
                } else if (isSurround) {
                    drawDisabledRow(c, 0, s.rowDmWidth, s.dmWidthSurroundDisabled)
                } else {
                    val defE = if (pos == DanmakuPosition.CROSS) DanmakuSettings.DEFAULT_CROSS_OVERHANG_DEG
                    else DanmakuSettings.DEFAULT_STRIP_OVERHANG_DEG
                    drawSliderRow(
                        c, 0, s.rowDmWidth,
                        progress = c.sliderNormalized(XrShared.PALETTE_TAB_DANMAKU, 1, 0),
                        valueText = c.formatDanmakuWidthValue(),
                        onDetent = kotlin.math.abs(c.global.activeDanmakuOverhangDeg() - defE) < 0.2f,
                        ticks = c.danmakuWidthTicks(),
                        enabled = on,
                    )
                }
                if (isSurround) {
                    drawDisabledRow(c, 1, s.rowDmGap, s.dmGapSurroundDisabled)
                    drawSliderRow(
                        c, 2, s.rowDmRows,
                        progress = c.sliderNormalized(XrShared.PALETTE_TAB_DANMAKU, 1, 2),
                        valueText = c.formatDanmakuRowsValue(),
                        onDetent = c.global.activeDanmakuRows() == DanmakuSettings.DEFAULT_STRIP_ROWS,
                        ticks = floatArrayOf(0.5f),
                        enabled = on,
                    )
                } else if (!isStrip) {
                    drawChipsRow(
                        c, 1, s.rowDanmakuArea,
                        arrayOf(s.areaFull, s.areaHalf, s.areaQuarter),
                        c.global.danmakuArea.ordinal, enabled = on,
                    )
                    drawDisabledRow(
                        c, 2, s.rowDmDepth,
                        if (pos == DanmakuPosition.INSIDE) s.dmDepthInsideHint else s.dmDepthCrossHint,
                    )
                } else {
                    val gap = c.global.activeDanmakuGapDeg()
                    drawSliderRow(
                        c, 1, s.rowDmGap,
                        progress = c.sliderNormalized(XrShared.PALETTE_TAB_DANMAKU, 1, 1),
                        valueText = c.formatDanmakuGapValue(),
                        onDetent = kotlin.math.abs(gap - DanmakuSettings.DEFAULT_STRIP_GAP_DEG) < 0.05f,
                        ticks = c.danmakuGapTicks(),
                        enabled = on,
                    )
                    drawSliderRow(
                        c, 2, s.rowDmRows,
                        progress = c.sliderNormalized(XrShared.PALETTE_TAB_DANMAKU, 1, 2),
                        valueText = c.formatDanmakuRowsValue(),
                        onDetent = c.global.activeDanmakuRows() == DanmakuSettings.DEFAULT_STRIP_ROWS,
                        ticks = floatArrayOf(0.5f),
                        enabled = on,
                    )
                }
                drawSplitNavRow(c, 3, s.danmakuBack, s.danmakuMoreLook, enabled = on, statusText = footerText)
            }
            else -> {
                drawChipsRow(
                    c, 0, s.rowDanmakuSize,
                    arrayOf(s.sizeSmall, s.sizeMedium, s.sizeLarge),
                    c.global.danmakuSize.ordinal, enabled = on,
                )
                drawChipsRow(
                    c, 1, s.rowDanmakuSpeed,
                    arrayOf(s.speedSlow, s.speedNormal, s.speedFast),
                    c.global.danmakuSpeed.ordinal, enabled = on,
                )
                drawBlockChipsRow(
                    c, 2, s.rowDanmakuBlock,
                    arrayOf(s.blockScroll, s.blockTop, s.blockBottom, s.blockColor),
                    c.global.danmakuBlockMask, enabled = on,
                )
                if (footerText != null) {
                    drawNavRowWithStatusFooter(c, 3, s.danmakuBack, forward = false, enabled = true, statusText = footerText)
                } else {
                    drawNavRow(c, 3, s.danmakuBack, forward = false, enabled = true)
                }
            }
        }
    }

    private fun drawTabSubAudio(c: PaletteController) {
        if (c.qualityLayout) {
            drawTabSubAudioWithQuality(c)
            return
        }
        val s = c.strings
        if (c.subtitlePage == 0) {
            if (c.subtitleGlUnavailable) {
                drawDisabledRow(c, 0, s.rowSubtitle, s.subGlUnavailableReason)
            } else if (c.subtitleTracks.isEmpty()) {
                drawDisabledRow(c, 0, s.rowSubtitle, s.subtitleNoneReason)
            } else {
                val subLabel = c.selectedSubtitleTrack?.label ?: s.subtitleOff
                drawStepperRow(c, 0, s.rowSubtitle, subLabel)
            }
            if (c.audioTracks.size <= 1) {
                drawDisabledRow(c, 1, s.rowAudio, s.audioSingleReason)
            } else {
                val audLabel = c.selectedAudioTrack?.label.orEmpty()
                drawStepperRow(c, 1, s.rowAudio, audLabel)
            }

            val subStyleEnabled = c.subtitleTracks.isNotEmpty() && c.selectedSubtitleIndex > 0 &&
                !c.subtitleLoadFailed && !c.selectedSubtitleIsUnsupported && !c.subtitleGlUnavailable
            val unsupMsg = c.subtitleUnsupportedMessage
            if (c.subtitleGlUnavailable) {
                drawDisabledRow(c, 2, s.rowSubSize, s.subGlUnavailableReason)
            } else if (c.subtitleLoadFailed && c.selectedSubtitleIndex > 0) {
                drawSubtitleFailedRow(c, 2)
            } else if (unsupMsg != null) {
                drawDisabledRow(c, 2, s.rowSubSize, unsupMsg)
            } else if (c.selectedSubtitleIsBitmap) {
                drawSliderRow(
                    c, 2, s.rowSubScale,
                    progress = c.sliderNormalized(XrShared.PALETTE_TAB_SUBTITLE, 0, 2),
                    valueText = "${c.global.subtitleBitmapScalePct}%",
                    onDetent = c.global.subtitleBitmapScalePct == PaletteController.DEFAULT_SUB_BITMAP_SCALE,
                    ticks = null,
                    enabled = subStyleEnabled,
                )
            } else {
                drawChipsRow(
                    c, 2, s.rowSubSize,
                    arrayOf(s.sizeSmall, s.sizeMedium, s.sizeLarge),
                    c.global.subtitleTextSize.ordinal,
                    enabled = subStyleEnabled,
                )
            }

            if (c.canShowSubtitleMoreFooter) {
                drawSubtitlePosRowWithMoreFooter(c)
            } else if (c.showSubtitleStoragePermHint) {
                drawSubtitlePosRowWithStoragePermFooter(c, subStyleEnabled)
            } else {
                drawChipsRow(
                    c, 3, s.rowSubPos,
                    arrayOf(s.subPosBelow, s.subPosInside),
                    c.global.subtitlePosition.ordinal,
                    enabled = subStyleEnabled,
                )
            }
        } else {
            if (c.selectedSubtitleIsBitmap) {
                drawDisabledRow(c, 0, s.rowSubBg, s.subBgBitmapDisabled)
            } else {
                drawChipsRow(
                    c, 0, s.rowSubBg,
                    arrayOf(s.subBgNone, s.subBgSemi),
                    c.global.subtitleBackground.ordinal,
                    enabled = true,
                )
            }
            drawSliderRow(
                c, 1, s.rowSubOffset,
                progress = c.sliderNormalized(XrShared.PALETTE_TAB_SUBTITLE, 1, 1),
                valueText = c.formatSubOffsetValue(),
                onDetent = c.video.subtitleOffsetMs == 0L,
                ticks = floatArrayOf(0.5f),
                enabled = true,
            )
            if (c.global.subtitlePosition == SubtitlePosition.INSIDE) {
                drawSliderRow(
                    c, 2, s.rowSubHeight,
                    progress = c.sliderNormalized(XrShared.PALETTE_TAB_SUBTITLE, 1, 2),
                    valueText = c.formatSubPosValue(),
                    onDetent = abs(c.global.subtitlePosDeg - PaletteController.DEFAULT_SUB_POS_DEG) < 0.05f,
                    ticks = floatArrayOf((PaletteController.DEFAULT_SUB_POS_DEG - 1.0f) / 11.0f),
                    enabled = true,
                )
            } else {
                drawDisabledRow(c, 2, s.rowSubDepth, s.subDepthBelowFlat)
            }
            if (c.showSubtitleStoragePermHint) {
                drawNavRowWithStoragePermFooter(c, 3, s.danmakuBack, forward = false, enabled = true, hintText = s.subStoragePermHint)
            } else {
                drawNavRow(c, 3, s.danmakuBack, forward = false, enabled = true)
            }
        }
    }

    /**
     * 字幕音轨 tab for plugin playback: three pages with a 清晰度 row on page 0
     * (layout table in [SubtitleTabLayout]). Page 0 keeps the rows people reach for
     * mid-film (字幕, 音轨, 清晰度); the subtitle styling rows move one page down.
     */
    private fun drawTabSubAudioWithQuality(c: PaletteController) {
        val s = c.strings
        val subStyleEnabled = c.subtitleTracks.isNotEmpty() && c.selectedSubtitleIndex > 0 &&
            !c.subtitleLoadFailed && !c.selectedSubtitleIsUnsupported && !c.subtitleGlUnavailable
        when (c.subtitlePage) {
            0 -> {
                if (c.subtitleGlUnavailable) {
                    drawDisabledRow(c, 0, s.rowSubtitle, s.subGlUnavailableReason)
                } else if (c.subtitleTracks.isEmpty()) {
                    drawDisabledRow(c, 0, s.rowSubtitle, s.subtitleNoneReason)
                } else {
                    drawStepperRow(c, 0, s.rowSubtitle, c.selectedSubtitleTrack?.label ?: s.subtitleOff)
                }
                if (c.audioTracks.size <= 1) {
                    drawDisabledRow(c, 1, s.rowAudio, s.audioSingleReason)
                } else {
                    drawStepperRow(c, 1, s.rowAudio, c.selectedAudioTrack?.label.orEmpty())
                }
                val qualityReason = c.qualityDisabledReason
                if (qualityReason != null) {
                    drawDisabledRow(c, 2, s.rowQuality, qualityReason)
                } else {
                    val shown = c.quality.shownOption
                    drawStepperRow(
                        c, 2, s.rowQuality, c.qualityValueLabel,
                        suffix = c.qualityValueSuffix,
                        suffixIsReason = shown?.locked == true,
                        prevEnabled = !c.quality.atStart,
                        nextEnabled = !c.quality.atEnd,
                        changing = c.qualityRowPending,
                    )
                }
                val unsupMsg = c.subtitleUnsupportedMessage
                if (c.subtitleGlUnavailable) {
                    drawDisabledRow(c, 3, s.rowSubSize, s.subGlUnavailableReason)
                } else if (c.subtitleLoadFailed && c.selectedSubtitleIndex > 0) {
                    drawSubtitleFailedRow(c, 3)
                } else if (unsupMsg != null) {
                    drawDisabledRow(c, 3, s.rowSubSize, unsupMsg)
                } else {
                    drawNavRow(c, 3, s.subtitleMoreStyle, forward = true, enabled = subStyleEnabled)
                }
            }
            1 -> {
                if (c.selectedSubtitleIsBitmap) {
                    drawSliderRow(
                        c, 0, s.rowSubScale,
                        progress = c.sliderNormalized(XrShared.PALETTE_TAB_SUBTITLE, 1, 0),
                        valueText = "${c.global.subtitleBitmapScalePct}%",
                        onDetent = c.global.subtitleBitmapScalePct == PaletteController.DEFAULT_SUB_BITMAP_SCALE,
                        ticks = null,
                        enabled = subStyleEnabled,
                    )
                } else {
                    drawChipsRow(
                        c, 0, s.rowSubSize,
                        arrayOf(s.sizeSmall, s.sizeMedium, s.sizeLarge),
                        c.global.subtitleTextSize.ordinal,
                        enabled = subStyleEnabled,
                    )
                }
                drawChipsRow(
                    c, 1, s.rowSubPos,
                    arrayOf(s.subPosBelow, s.subPosInside),
                    c.global.subtitlePosition.ordinal,
                    enabled = subStyleEnabled,
                )
                if (c.selectedSubtitleIsBitmap) {
                    drawDisabledRow(c, 2, s.rowSubBg, s.subBgBitmapDisabled)
                } else {
                    drawChipsRow(
                        c, 2, s.rowSubBg,
                        arrayOf(s.subBgNone, s.subBgSemi),
                        c.global.subtitleBackground.ordinal,
                        enabled = subStyleEnabled,
                    )
                }
                val more = if (c.global.subtitlePosition == SubtitlePosition.INSIDE) {
                    s.subtitleMoreOffsetHeight
                } else {
                    s.subtitleMoreOffsetDepth
                }
                drawSplitNavRow(c, 3, s.danmakuBack, more, enabled = true, statusText = null)
            }
            else -> {
                drawSliderRow(
                    c, 0, s.rowSubOffset,
                    progress = c.sliderNormalized(XrShared.PALETTE_TAB_SUBTITLE, 2, 0),
                    valueText = c.formatSubOffsetValue(),
                    onDetent = c.video.subtitleOffsetMs == 0L,
                    ticks = floatArrayOf(0.5f),
                    enabled = subStyleEnabled,
                )
                if (c.global.subtitlePosition == SubtitlePosition.INSIDE) {
                    drawSliderRow(
                        c, 1, s.rowSubHeight,
                        progress = c.sliderNormalized(XrShared.PALETTE_TAB_SUBTITLE, 2, 1),
                        valueText = c.formatSubPosValue(),
                        onDetent = abs(c.global.subtitlePosDeg - PaletteController.DEFAULT_SUB_POS_DEG) < 0.05f,
                        ticks = floatArrayOf((PaletteController.DEFAULT_SUB_POS_DEG - 1.0f) / 11.0f),
                        enabled = subStyleEnabled,
                    )
                } else {
                    drawDisabledRow(c, 1, s.rowSubDepth, s.subDepthBelowFlat)
                }
                drawNavRow(c, 3, s.danmakuBack, forward = false, enabled = true)
            }
        }
    }

    /**
     * Stepper value with a dim suffix (`720P 流畅 · 切换中`, `4K 超清 · 需要会员`), centred as
     * one unit. When both do not fit, the shorter part keeps its full width if it is under
     * half, and otherwise each part gets half; each part is ellipsized on its own so a
     * long label never hides the lock reason and a long reason never hides the label.
     * A lock reason that does not fit beside its label goes on a second, smaller line
     * instead (see [drawLabelOverReason]).
     */
    private fun drawLabelWithSuffix(
        label: String,
        suffix: String,
        suffixIsReason: Boolean,
        centerX: Float,
        baseline: Float,
        maxWidth: Float,
    ) {
        textPaint.textAlign = Paint.Align.LEFT
        val sepW = textPaint.measureText(SUFFIX_SEPARATOR)
        val avail = maxWidth - sepW
        val fullLabelW = textPaint.measureText(label)
        val fullSuffixW = textPaint.measureText(suffix)
        if (suffixIsReason && fullLabelW + fullSuffixW > avail) {
            textPaint.textAlign = Paint.Align.CENTER
            drawLabelOverReason(label, suffix, centerX, baseline, maxWidth)
            return
        }
        val half = avail * 0.5f
        val suffixBudget = when {
            fullLabelW + fullSuffixW <= avail -> fullSuffixW
            fullLabelW <= half -> avail - fullLabelW
            fullSuffixW <= half -> fullSuffixW
            else -> half
        }
        val shownSuffix = ellipsize(suffix, suffixBudget)
        val suffixW = textPaint.measureText(shownSuffix)
        val shownLabel = ellipsize(label, avail - suffixW)
        val labelW = textPaint.measureText(shownLabel)
        var x = centerX - (labelW + sepW + suffixW) * 0.5f
        // A locked option is shown but not selectable: label one step dimmer, reason in disabled grey.
        textPaint.color = if (suffixIsReason) COLOR_TEXT2 else COLOR_TEXT
        canvas.drawText(shownLabel, x, baseline, textPaint)
        x += labelW
        textPaint.color = COLOR_TEXT3
        canvas.drawText(SUFFIX_SEPARATOR, x, baseline, textPaint)
        x += sepW
        textPaint.color = if (suffixIsReason) COLOR_TEXT3 else COLOR_TEXT2
        canvas.drawText(shownSuffix, x, baseline, textPaint)
        textPaint.textAlign = Paint.Align.CENTER
    }

    /**
     * A locked option whose label and reason do not share one line: the label (one step
     * dimmer, as for every locked option) above, the reason in a smaller grey line below,
     * each ellipsized to the full width. [baseline] is the single-line baseline.
     */
    private fun drawLabelOverReason(label: String, reason: String, centerX: Float, baseline: Float, maxWidth: Float) {
        val size = textPaint.textSize
        textPaint.color = COLOR_TEXT2
        canvas.drawText(ellipsize(label, maxWidth), centerX, baseline - 15f, textPaint)
        textPaint.textSize = size * 0.78f
        textPaint.color = COLOR_TEXT3
        canvas.drawText(ellipsize(reason, maxWidth), centerX, baseline + 17f, textPaint)
        textPaint.textSize = size
    }

    /** Compact Row 3 (字幕位置: 屏幕下方 / 画面内) + clickable footer link to Subtitle Page 2. */
    private fun drawSubtitlePosRowWithMoreFooter(c: PaletteController) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + 3 * XrShared.PALETTE_ROW_H).toFloat() // 600
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val rowTop = ry + 6f   // 606
        val rowBot = ry + 106f // 706
        val rowMid = (rowTop + rowBot) * 0.5f // 656
        val hovered = rowHover(c, 3) != null
        if (hovered) {
            paint.style = Paint.Style.FILL
            paint.color = COLOR_ROW_HOVER
            rect.set(rx, rowTop, rx + rw, rowBot)
            canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)
        }
        textPaint.typeface = regularTypeface
        textPaint.textSize = 32f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = if (hovered) COLOR_TEXT else COLOR_TEXT2
        canvas.drawText(c.strings.rowSubPos, rx + XrShared.PALETTE_LABEL_OFFSET_X, rowMid + 11f, textPaint)

        drawCompactChips(
            c, 3, rowMid,
            arrayOf(c.strings.subPosBelow, c.strings.subPosInside),
            c.global.subtitlePosition.ordinal,
            enabled = true,
        )

        if (c.isRowResetVisible(c.activeTab, c.activePage, 3)) {
            val hitCx = rx + XrShared.PALETTE_RESET_OFFSET_X + XrShared.PALETTE_RESET_SIZE * 0.5f
            val visSize = 76f
            val hot = rowHover(c, 3)?.onReset == true
            paint.style = Paint.Style.FILL
            paint.color = if (hot) COLOR_CHIP_HOVER_BG else COLOR_CHIP_BG
            rect.set(hitCx - visSize * 0.5f, rowMid - visSize * 0.5f, hitCx + visSize * 0.5f, rowMid + visSize * 0.5f)
            canvas.drawRoundRect(rect, 20f, 20f, paint)
            drawResetIcon(hitCx, rowMid, if (hot) COLOR_TEXT else COLOR_TEXT2)
        }

        // Divider + clickable "更多：背景 · 偏移 · 深度 ›" footer bar (y = 714..762)
        paint.style = Paint.Style.FILL
        paint.color = COLOR_DIVIDER
        canvas.drawRect(36f, 712f, width - 36f, 714f, paint)

        val footerHot = c.hover is PaletteHover.SubtitleMoreFooter
        if (footerHot) {
            paint.style = Paint.Style.FILL
            paint.color = COLOR_CHIP_HOVER_BG
            rect.set(rx + 12f, 716f, rx + rw - 12f, 762f)
            canvas.drawRoundRect(rect, 16f, 16f, paint)
        }
        textPaint.typeface = if (footerHot) boldTypeface else regularTypeface
        textPaint.textSize = 27f
        textPaint.textAlign = Paint.Align.CENTER
        textPaint.color = if (footerHot) COLOR_TEXT else COLOR_TEXT2
        val moreText = if (c.global.subtitlePosition == SubtitlePosition.INSIDE) {
            c.strings.subtitleMoreInside
        } else {
            c.strings.subtitleMore
        }
        canvas.drawText("$moreText  ›", width * 0.5f, 748f, textPaint)
    }

    /** Compact Row 3 (字幕位置: 屏幕下方 / 画面内) + 1-line Android 11+ local sidecar permission hint strip (T6). */
    private fun drawSubtitlePosRowWithStoragePermFooter(c: PaletteController, enabled: Boolean) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + 3 * XrShared.PALETTE_ROW_H).toFloat() // 600
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val rowTop = ry + 6f
        val rowBot = ry + 106f
        val rowMid = (rowTop + rowBot) * 0.5f
        val hovered = enabled && rowHover(c, 3) != null
        if (hovered) {
            paint.style = Paint.Style.FILL
            paint.color = COLOR_ROW_HOVER
            rect.set(rx, rowTop, rx + rw, rowBot)
            canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)
        }
        textPaint.typeface = regularTypeface
        textPaint.textSize = 32f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = if (enabled) (if (hovered) COLOR_TEXT else COLOR_TEXT2) else COLOR_DISABLED
        canvas.drawText(c.strings.rowSubPos, rx + XrShared.PALETTE_LABEL_OFFSET_X, rowMid + 11f, textPaint)

        drawCompactChips(
            c, 3, rowMid,
            arrayOf(c.strings.subPosBelow, c.strings.subPosInside),
            c.global.subtitlePosition.ordinal,
            enabled = enabled,
        )
        drawStoragePermFooterStrip(c, c.strings.subStoragePermHint)
    }

    private fun drawCompactChips(
        c: PaletteController,
        row: Int,
        rowMidY: Float,
        options: Array<String>,
        selected: Int,
        enabled: Boolean,
    ) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val startX = rx + XrShared.PALETTE_CTRL_OFFSET_X
        val totalW = XrShared.PALETTE_CTRL_W.toFloat()
        val count = options.size
        val gap = PaletteController.chipGapForCount(count)
        val chipW = (totalW - gap * (count - 1)) / count
        val chipH = 74f
        val chipY = rowMidY - chipH * 0.5f
        val hoverChip = if (enabled) rowHover(c, row)?.chipIndex ?: -1 else -1

        for (i in 0 until count) {
            val cx = startX + i * (chipW + gap)
            val isSel = i == selected
            val isHot = i == hoverChip
            paint.style = Paint.Style.FILL
            paint.color = when {
                !enabled && isSel -> COLOR_CHIP_DISABLED_ACTIVE
                !enabled -> COLOR_CHIP_DISABLED_BG
                isSel -> COLOR_AMBER
                isHot -> COLOR_CHIP_HOVER_BG
                else -> COLOR_CHIP_BG
            }
            rect.set(cx, chipY, cx + chipW, chipY + chipH)
            canvas.drawRoundRect(rect, CHIP_RADIUS, CHIP_RADIUS, paint)

            textPaint.typeface = if (isSel && enabled) boldTypeface else regularTypeface
            textPaint.textSize = 28f
            textPaint.textAlign = Paint.Align.CENTER
            textPaint.color = when {
                !enabled -> COLOR_DISABLED
                isSel -> COLOR_ON_AMBER
                isHot -> COLOR_TEXT
                else -> COLOR_TEXT2
            }
            canvas.drawText(options[i], cx + chipW * 0.5f, chipY + chipH * 0.5f + 10f, textPaint)
        }
    }

    private fun drawNavRowWithStoragePermFooter(
        c: PaletteController,
        row: Int,
        text: String,
        forward: Boolean,
        enabled: Boolean,
        hintText: String,
    ) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val hot = enabled && rowHover(c, row) != null
        val pillY = ry + 14f
        val pillH = 76f

        paint.style = Paint.Style.FILL
        paint.color = when {
            !enabled -> COLOR_CHIP_DISABLED_BG
            hot -> COLOR_CHIP_HOVER_BG
            else -> COLOR_CHIP_BG
        }
        rect.set(rx + 12f, pillY, rx + rw - 12f, pillY + pillH)
        canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)

        textPaint.typeface = regularTypeface
        textPaint.textSize = 30f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = if (enabled) (if (hot) COLOR_TEXT else COLOR_TEXT2) else COLOR_DISABLED
        val display = if (forward) "$text  ›" else "‹  $text"
        canvas.drawText(display, rx + 40f, pillY + pillH * 0.5f + 10f, textPaint)
        drawStoragePermFooterStrip(c, hintText)
    }

    /** 1-line Android 11+ local sidecar permission hint strip + conditional "去授权" pill (T6). */
    private fun drawStoragePermFooterStrip(c: PaletteController, hintText: String) {
        paint.style = Paint.Style.FILL
        paint.color = COLOR_DIVIDER
        canvas.drawRect(36f, 712f, width - 36f, 714f, paint)

        if (c.canOpenAllFilesSettings) {
            val btnX0 = PaletteController.STORAGE_PERM_BTN_X0
            val btnX1 = PaletteController.STORAGE_PERM_BTN_X1
            val btnY0 = 718f
            val btnY1 = 760f
            val hot = c.hover is PaletteHover.StoragePermAction
            paint.style = Paint.Style.FILL
            paint.color = if (hot) COLOR_TEXT else COLOR_AMBER
            rect.set(btnX0, btnY0, btnX1, btnY1)
            canvas.drawRoundRect(rect, 14f, 14f, paint)

            textPaint.typeface = boldTypeface
            textPaint.textSize = 24f
            textPaint.textAlign = Paint.Align.CENTER
            textPaint.color = COLOR_ON_AMBER
            canvas.drawText(c.strings.actionOpenStoragePerm, (btnX0 + btnX1) * 0.5f, 747f, textPaint)

            textPaint.typeface = regularTypeface
            textPaint.textSize = 25f
            textPaint.textAlign = Paint.Align.LEFT
            textPaint.color = COLOR_TEXT3
            canvas.drawText(ellipsize(hintText, btnX0 - 56f), 40f, 748f, textPaint)
        } else {
            textPaint.typeface = regularTypeface
            textPaint.textSize = 25f
            textPaint.textAlign = Paint.Align.CENTER
            textPaint.color = COLOR_TEXT3
            canvas.drawText(ellipsize(hintText, width - 72f), width * 0.5f, 748f, textPaint)
        }
    }

    private fun drawSubtitleFailedRow(c: PaletteController, row: Int) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        textPaint.typeface = boldTypeface
        textPaint.textSize = 32f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = COLOR_DANGER
        canvas.drawText(c.strings.subFailedTitle, rx + 24f, ry + rh * 0.5f + 11f, textPaint)

        val bx = rx + PaletteController.RETRY_BTN_LOCAL_X
        val bw = PaletteController.RETRY_BTN_W
        val bh = 76f
        val by = ry + (rh - bh) * 0.5f
        val hot = rowHover(c, row)?.onRetry == true
        paint.style = Paint.Style.FILL
        paint.color = if (hot) COLOR_TEXT else COLOR_AMBER
        rect.set(bx, by, bx + bw, by + bh)
        canvas.drawRoundRect(rect, CHIP_RADIUS, CHIP_RADIUS, paint)

        textPaint.typeface = boldTypeface
        textPaint.textSize = 28f
        textPaint.textAlign = Paint.Align.CENTER
        textPaint.color = COLOR_ON_AMBER
        canvas.drawText(c.strings.actionRetry, bx + bw * 0.5f, by + bh * 0.5f + 10f, textPaint)
    }

    // ---- Row primitives ----

    private fun rowHover(c: PaletteController, row: Int): PaletteHover.Row? {
        val h = c.hover
        return if (h is PaletteHover.Row && h.index == row) h else null
    }

    /** [changing] draws the row as one whose value is being changed (also used for a pending 清晰度 switch). */
    private fun drawRowFrameAndLabel(
        c: PaletteController,
        row: Int,
        label: String,
        enabled: Boolean,
        changing: Boolean = false,
    ) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val changing = changing || c.dmZoneChangingRow == row
        val hovered = (rowHover(c, row) != null && enabled) || changing
        if (hovered) {
            paint.style = Paint.Style.FILL
            paint.color = if (changing) COLOR_ROW_CHANGING else COLOR_ROW_HOVER
            rect.set(rx, ry + 10f, rx + rw, ry + rh - 10f)
            canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)
        }
        textPaint.typeface = if (changing) boldTypeface else regularTypeface
        textPaint.textSize = 32f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = if (enabled) (if (hovered) COLOR_TEXT else COLOR_TEXT2) else COLOR_DISABLED
        canvas.drawText(label, rx + XrShared.PALETTE_LABEL_OFFSET_X, ry + rh * 0.5f + 11f, textPaint)
    }

    private fun drawResetButton(c: PaletteController, row: Int) {
        if (!c.isRowResetVisible(c.activeTab, c.activePage, row)) return
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val hitCx = rx + XrShared.PALETTE_RESET_OFFSET_X + XrShared.PALETTE_RESET_SIZE * 0.5f
        val hitCy = ry + rh * 0.5f
        val visSize = 80f
        val hot = rowHover(c, row)?.onReset == true

        paint.style = Paint.Style.FILL
        paint.color = if (hot) COLOR_CHIP_HOVER_BG else COLOR_CHIP_BG
        rect.set(hitCx - visSize * 0.5f, hitCy - visSize * 0.5f, hitCx + visSize * 0.5f, hitCy + visSize * 0.5f)
        canvas.drawRoundRect(rect, 20f, 20f, paint)
        drawResetIcon(hitCx, hitCy, if (hot) COLOR_TEXT else COLOR_TEXT2)
    }

    private fun drawChipsRow(
        c: PaletteController,
        row: Int,
        label: String,
        options: Array<String>,
        selected: Int,
        enabled: Boolean,
    ) {
        drawRowFrameAndLabel(c, row, label, enabled)
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val startX = rx + XrShared.PALETTE_CTRL_OFFSET_X
        val totalW = XrShared.PALETTE_CTRL_W.toFloat()
        val count = options.size
        val gap = PaletteController.chipGapForCount(count)
        val chipW = (totalW - gap * (count - 1)) / count
        val chipH = 80f
        val chipY = ry + (rh - chipH) * 0.5f
        val hoverChip = if (enabled) rowHover(c, row)?.chipIndex ?: -1 else -1

        for (i in 0 until count) {
            val cx = startX + i * (chipW + gap)
            val isSel = i == selected
            val isHot = i == hoverChip
            paint.style = Paint.Style.FILL
            paint.color = when {
                !enabled && isSel -> COLOR_CHIP_DISABLED_ACTIVE
                !enabled -> COLOR_CHIP_DISABLED_BG
                isSel -> COLOR_AMBER
                isHot -> COLOR_CHIP_HOVER_BG
                else -> COLOR_CHIP_BG
            }
            rect.set(cx, chipY, cx + chipW, chipY + chipH)
            canvas.drawRoundRect(rect, CHIP_RADIUS, CHIP_RADIUS, paint)

            textPaint.typeface = if (isSel && enabled) boldTypeface else regularTypeface
            textPaint.textSize = 28f
            textPaint.textAlign = Paint.Align.CENTER
            textPaint.color = when {
                !enabled -> COLOR_DISABLED
                isSel -> COLOR_ON_AMBER
                isHot -> COLOR_TEXT
                else -> COLOR_TEXT2
            }
            canvas.drawText(options[i], cx + chipW * 0.5f, chipY + chipH * 0.5f + 10f, textPaint)
        }
        drawResetButton(c, row)
    }

    private fun drawBlockChipsRow(
        c: PaletteController,
        row: Int,
        label: String,
        options: Array<String>,
        blockMask: Int,
        enabled: Boolean,
    ) {
        drawRowFrameAndLabel(c, row, label, enabled)
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val startX = rx + XrShared.PALETTE_CTRL_OFFSET_X
        val totalW = XrShared.PALETTE_CTRL_W.toFloat()
        val count = options.size
        val gap = PaletteController.chipGapForCount(count)
        val chipW = (totalW - gap * (count - 1)) / count
        val chipH = 80f
        val chipY = ry + (rh - chipH) * 0.5f
        val hoverChip = if (enabled) rowHover(c, row)?.chipIndex ?: -1 else -1

        for (i in 0 until count) {
            val cx = startX + i * (chipW + gap)
            val blocked = (blockMask and (1 shl i)) != 0
            val isHot = i == hoverChip
            paint.style = Paint.Style.FILL
            paint.color = when {
                !enabled -> COLOR_CHIP_DISABLED_BG
                blocked -> COLOR_DANGER_BG
                isHot -> COLOR_CHIP_HOVER_BG
                else -> COLOR_CHIP_BG
            }
            rect.set(cx, chipY, cx + chipW, chipY + chipH)
            canvas.drawRoundRect(rect, CHIP_RADIUS, CHIP_RADIUS, paint)

            textPaint.typeface = regularTypeface
            textPaint.textSize = 28f
            textPaint.textAlign = Paint.Align.CENTER
            textPaint.isStrikeThruText = blocked
            textPaint.color = when {
                !enabled -> COLOR_DISABLED
                blocked -> COLOR_DANGER
                else -> COLOR_TEXT
            }
            canvas.drawText(options[i], cx + chipW * 0.5f, chipY + chipH * 0.5f + 10f, textPaint)
            textPaint.isStrikeThruText = false
        }
        drawResetButton(c, row)
    }

    private fun drawSliderRow(
        c: PaletteController,
        row: Int,
        label: String,
        progress: Float,
        valueText: String,
        onDetent: Boolean,
        ticks: FloatArray?,
        enabled: Boolean,
    ) {
        drawRowFrameAndLabel(c, row, label, enabled)
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val cy = ry + rh * 0.5f
        val trackX = rx + XrShared.PALETTE_SLIDER_OFFSET_X
        val trackW = XrShared.PALETTE_SLIDER_W.toFloat()
        val hovered = enabled && rowHover(c, row) != null

        drawSliderTrack(trackX, cy, trackW, progress.coerceIn(0f, 1f), ticks, enabled, hovered)

        textPaint.typeface = if (onDetent && enabled) boldTypeface else regularTypeface
        textPaint.textSize = 30f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = when {
            !enabled -> COLOR_DISABLED
            onDetent -> COLOR_AMBER
            else -> COLOR_TEXT
        }
        val display = if (hovered) "‹ $valueText ›" else valueText
        canvas.drawText(display, rx + XrShared.PALETTE_CTRL_OFFSET_X, cy + 11f, textPaint)
        drawResetButton(c, row)
    }

    private fun drawFloatRow(c: PaletteController, row: Int, label: String) {
        drawChipSliderRow(
            c, row, label,
            chipLabel = c.strings.floatAuto,
            chipActive = c.global.floatAuto,
            progress = c.sliderNormalized(c.activeTab, c.activePage, row),
            ticks = floatArrayOf(0.0f, 0.2f, 0.7f), // §6.13: 0% / 10% (屏内上限) / 35% (默认)
            valueText = c.formatFloatValue(),
            valueOnDetent = false,
        )
    }

    /** A toggle chip, the value, then a slider track: the 3D page's float row, the 屏幕 page's 距离. */
    private fun drawChipSliderRow(
        c: PaletteController,
        row: Int,
        label: String,
        chipLabel: String,
        chipActive: Boolean,
        progress: Float,
        ticks: FloatArray?,
        valueText: String,
        valueOnDetent: Boolean,
    ) {
        drawRowFrameAndLabel(c, row, label, enabled = true)
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val cy = ry + rh * 0.5f
        val autoX = rx + XrShared.PALETTE_CTRL_OFFSET_X
        val autoW = XrShared.PALETTE_CHIP_W.toFloat()
        val chipH = 80f
        val chipY = ry + (rh - chipH) * 0.5f
        val hoverRow = rowHover(c, row)
        val autoActive = chipActive
        val autoHot = hoverRow?.onFloatAutoChip == true

        paint.style = Paint.Style.FILL
        paint.color = when {
            autoActive -> COLOR_AMBER
            autoHot -> COLOR_CHIP_HOVER_BG
            else -> COLOR_CHIP_BG
        }
        rect.set(autoX, chipY, autoX + autoW, chipY + chipH)
        canvas.drawRoundRect(rect, CHIP_RADIUS, CHIP_RADIUS, paint)

        textPaint.typeface = if (autoActive) boldTypeface else regularTypeface
        textPaint.textSize = 28f
        textPaint.textAlign = Paint.Align.CENTER
        textPaint.color = if (autoActive) COLOR_ON_AMBER else COLOR_TEXT2
        canvas.drawText(chipLabel, autoX + autoW * 0.5f, chipY + chipH * 0.5f + 10f, textPaint)

        val trackX = rx + XrShared.PALETTE_FLOAT_SLIDER_OFFSET_X
        val trackW = XrShared.PALETTE_FLOAT_SLIDER_W.toFloat()
        drawSliderTrack(trackX, cy, trackW, progress.coerceIn(0f, 1f), ticks, enabled = true,
            hovered = hoverRow != null)

        textPaint.typeface = if (valueOnDetent) boldTypeface else regularTypeface
        textPaint.textSize = 30f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = if (valueOnDetent) COLOR_AMBER else COLOR_TEXT
        canvas.drawText(valueText, rx + XrShared.PALETTE_FLOAT_VAL_OFFSET_X, cy + 11f, textPaint)
        drawResetButton(c, row)
    }

    private fun drawSliderTrack(
        x: Float,
        cy: Float,
        w: Float,
        progress: Float,
        ticks: FloatArray?,
        enabled: Boolean,
        hovered: Boolean,
    ) {
        val trackH = 10f
        paint.style = Paint.Style.FILL
        paint.color = if (enabled) COLOR_TRACK_BG else COLOR_CHIP_DISABLED_BG
        rect.set(x, cy - trackH * 0.5f, x + w, cy + trackH * 0.5f)
        canvas.drawRoundRect(rect, trackH * 0.5f, trackH * 0.5f, paint)

        val fillW = w * progress
        if (fillW > 2f) {
            paint.color = if (enabled) COLOR_AMBER else COLOR_DISABLED
            rect.set(x, cy - trackH * 0.5f, x + fillW, cy + trackH * 0.5f)
            canvas.drawRoundRect(rect, trackH * 0.5f, trackH * 0.5f, paint)
        }

        if (ticks != null && enabled) {
            for (t in ticks) {
                val tx = x + w * t
                val near = kotlin.math.abs(t - progress) < 0.025f
                paint.color = if (near) COLOR_AMBER else COLOR_TICK
                canvas.drawRect(tx - 1.5f, cy - 12f, tx + 1.5f, cy + 12f, paint)
            }
        }

        val thumbX = x + fillW
        val thumbR = if (hovered) 19f else 16f
        paint.color = if (enabled) COLOR_TEXT else COLOR_DISABLED
        canvas.drawCircle(thumbX, cy, thumbR, paint)
    }

    private fun drawStepperRow(
        c: PaletteController,
        row: Int,
        label: String,
        valueLabel: String,
        suffix: String? = null,
        suffixIsReason: Boolean = false,
        prevEnabled: Boolean = true,
        nextEnabled: Boolean = true,
        changing: Boolean = false,
    ) {
        drawRowFrameAndLabel(c, row, label, enabled = true, changing = changing)
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val sx = rx + XrShared.PALETTE_CTRL_OFFSET_X
        val sw = XrShared.PALETTE_CTRL_W.toFloat()
        val sh = 80f
        val sy = ry + (rh - sh) * 0.5f
        // An end of a list that does not wrap: that arrow is greyed and never lights up.
        val hoverDir = (rowHover(c, row)?.stepperDir ?: 0).let {
            if ((it < 0 && !prevEnabled) || (it > 0 && !nextEnabled)) 0 else it
        }

        paint.style = Paint.Style.FILL
        paint.color = COLOR_CHIP_BG
        rect.set(sx, sy, sx + sw, sy + sh)
        canvas.drawRoundRect(rect, CHIP_RADIUS, CHIP_RADIUS, paint)

        // Left / right arrow hover fills
        if (hoverDir < 0) {
            paint.color = COLOR_CHIP_HOVER_BG
            rect.set(sx, sy, sx + PaletteController.STEPPER_BTN_W, sy + sh)
            canvas.drawRoundRect(rect, CHIP_RADIUS, CHIP_RADIUS, paint)
        } else if (hoverDir > 0) {
            paint.color = COLOR_CHIP_HOVER_BG
            rect.set(sx + sw - PaletteController.STEPPER_BTN_W, sy, sx + sw, sy + sh)
            canvas.drawRoundRect(rect, CHIP_RADIUS, CHIP_RADIUS, paint)
        }

        val cy = sy + sh * 0.5f + 10f
        textPaint.typeface = boldTypeface
        textPaint.textSize = 36f
        textPaint.textAlign = Paint.Align.CENTER
        textPaint.color = if (!prevEnabled) COLOR_DISABLED else if (hoverDir < 0) COLOR_TEXT else COLOR_TEXT2
        canvas.drawText("‹", sx + PaletteController.STEPPER_BTN_W * 0.5f, cy, textPaint)
        textPaint.color = if (!nextEnabled) COLOR_DISABLED else if (hoverDir > 0) COLOR_TEXT else COLOR_TEXT2
        canvas.drawText("›", sx + sw - PaletteController.STEPPER_BTN_W * 0.5f, cy, textPaint)

        // Center ellipsized label
        textPaint.typeface = regularTypeface
        textPaint.textSize = 28f
        textPaint.color = COLOR_TEXT
        val maxCenterW = sw - 2f * PaletteController.STEPPER_BTN_W - 24f
        if (suffix != null) {
            drawLabelWithSuffix(valueLabel, suffix, suffixIsReason, sx + sw * 0.5f, sy + sh * 0.5f + 10f, maxCenterW)
        } else {
            val shown = ellipsize(valueLabel, maxCenterW)
            canvas.drawText(shown, sx + sw * 0.5f, sy + sh * 0.5f + 10f, textPaint)
        }
        drawResetButton(c, row)
    }

    private fun drawDisabledRow(c: PaletteController, row: Int, label: String, reason: String) {
        drawRowFrameAndLabel(c, row, label, enabled = false)
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        textPaint.typeface = regularTypeface
        textPaint.textSize = 28f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = COLOR_TEXT3
        canvas.drawText(reason, rx + XrShared.PALETTE_CTRL_OFFSET_X, ry + rh * 0.5f + 10f, textPaint)
    }

    /** Split half-and-half nav row for Danmaku Page 1 Row 3 (`‹ 返回 │ 字号 · 速度 ›`, §6.13 / dmzone.py). */
    private fun drawSplitNavRow(
        c: PaletteController,
        row: Int,
        leftText: String,
        rightText: String,
        enabled: Boolean,
        statusText: String?,
    ) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val pillH = if (statusText != null) 76f else 88f
        val pillY = if (statusText != null) ry + 14f else ry + (rh - pillH) * 0.5f
        val leftX = rx + 12f
        val rightX = rx + rw - 12f
        val midX = (leftX + rightX) * 0.5f
        val hv = if (enabled) rowHover(c, row) else null
        val leftHot = hv != null && hv.splitSide <= 0
        val rightHot = hv != null && hv.splitSide > 0

        paint.style = Paint.Style.FILL
        paint.color = if (!enabled) COLOR_CHIP_DISABLED_BG else COLOR_CHIP_BG
        rect.set(leftX, pillY, rightX, pillY + pillH)
        canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)

        if (leftHot) {
            paint.color = COLOR_CHIP_HOVER_BG
            rect.set(leftX, pillY, midX - 1f, pillY + pillH)
            canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)
        } else if (rightHot) {
            paint.color = COLOR_CHIP_HOVER_BG
            rect.set(midX + 1f, pillY, rightX, pillY + pillH)
            canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)
        }

        // Center divider matching dmzone.py L59
        paint.color = COLOR_DIVIDER
        canvas.drawRect(midX - 1.5f, pillY + 14f, midX + 1.5f, pillY + pillH - 14f, paint)

        val cy = pillY + pillH * 0.5f + 10f
        textPaint.typeface = regularTypeface
        textPaint.textSize = 30f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = if (enabled) (if (leftHot) COLOR_TEXT else COLOR_TEXT2) else COLOR_DISABLED
        canvas.drawText("‹  $leftText", leftX + 28f, cy, textPaint)

        textPaint.textAlign = Paint.Align.RIGHT
        textPaint.color = if (enabled) (if (rightHot) COLOR_TEXT else COLOR_TEXT2) else COLOR_DISABLED
        canvas.drawText("$rightText  ›", rightX - 28f, cy, textPaint)

        if (statusText != null) {
            paint.style = Paint.Style.FILL
            paint.color = COLOR_DIVIDER
            canvas.drawRect(36f, 712f, width - 36f, 714f, paint)
            textPaint.typeface = regularTypeface
            textPaint.textSize = 26f
            textPaint.textAlign = Paint.Align.CENTER
            textPaint.color = COLOR_TEXT3
            canvas.drawText(ellipsize(statusText, width - 72f), width * 0.5f, 748f, textPaint)
        }
    }

    private fun drawNavRow(c: PaletteController, row: Int, text: String, forward: Boolean, enabled: Boolean) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val hot = enabled && rowHover(c, row) != null
        val pillH = 88f
        val pillY = ry + (rh - pillH) * 0.5f

        paint.style = Paint.Style.FILL
        paint.color = when {
            !enabled -> COLOR_CHIP_DISABLED_BG
            hot -> COLOR_CHIP_HOVER_BG
            else -> COLOR_CHIP_BG
        }
        rect.set(rx + 12f, pillY, rx + rw - 12f, pillY + pillH)
        canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)

        textPaint.typeface = regularTypeface
        textPaint.textSize = 30f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = if (enabled) (if (hot) COLOR_TEXT else COLOR_TEXT2) else COLOR_DISABLED
        val display = if (forward) "$text  ›" else "‹  $text"
        canvas.drawText(display, rx + 40f, pillY + pillH * 0.5f + 10f, textPaint)
    }

    /** Compact Row 3 navigation pill + bottom status strip (D2: "这一段没有弹幕"). */
    private fun drawNavRowWithStatusFooter(
        c: PaletteController,
        row: Int,
        text: String,
        forward: Boolean,
        enabled: Boolean,
        statusText: String,
        statusHighlight: Boolean = false,
    ) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val hot = enabled && rowHover(c, row) != null
        val pillY = ry + 14f
        val pillH = 76f

        paint.style = Paint.Style.FILL
        paint.color = when {
            !enabled -> COLOR_CHIP_DISABLED_BG
            hot -> COLOR_CHIP_HOVER_BG
            else -> COLOR_CHIP_BG
        }
        rect.set(rx + 12f, pillY, rx + rw - 12f, pillY + pillH)
        canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)

        textPaint.typeface = regularTypeface
        textPaint.textSize = 30f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = if (enabled) (if (hot) COLOR_TEXT else COLOR_TEXT2) else COLOR_DISABLED
        val display = if (forward) "$text  ›" else "‹  $text"
        canvas.drawText(display, rx + 40f, pillY + pillH * 0.5f + 10f, textPaint)

        paint.style = Paint.Style.FILL
        paint.color = COLOR_DIVIDER
        canvas.drawRect(36f, 712f, width - 36f, 714f, paint)

        textPaint.typeface = if (statusHighlight) boldTypeface else regularTypeface
        textPaint.textSize = 26f
        textPaint.textAlign = Paint.Align.CENTER
        textPaint.color = if (statusHighlight) COLOR_AMBER else COLOR_TEXT3
        canvas.drawText(ellipsize(statusText, width - 72f), width * 0.5f, 748f, textPaint)
    }

    private fun drawInfoRow(row: Int, text: String, primary: Boolean) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        textPaint.typeface = if (primary) boldTypeface else regularTypeface
        textPaint.textSize = if (primary) 32f else 28f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = if (primary) COLOR_TEXT else COLOR_TEXT3
        canvas.drawText(text, rx + 24f, ry + rh * 0.5f + 10f, textPaint)
    }

    /** Read-only live status row (left label + colored status dot + right value text). */
    private fun drawStatusRow(row: Int, label: String, valueText: String, dotColor: Int) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val midY = ry + rh * 0.5f

        textPaint.typeface = regularTypeface
        textPaint.textSize = 32f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = COLOR_TEXT2
        canvas.drawText(label, rx + XrShared.PALETTE_LABEL_OFFSET_X, midY + 11f, textPaint)

        val ctrlX = rx + XrShared.PALETTE_CTRL_OFFSET_X
        val dotCx = ctrlX + 14f
        paint.style = Paint.Style.FILL
        paint.color = (dotColor and 0x00FFFFFF) or 0x38000000
        canvas.drawCircle(dotCx, midY, 14f, paint)
        paint.color = dotColor
        canvas.drawCircle(dotCx, midY, 8f, paint)

        val textX = dotCx + 24f
        val maxW = (rx + XrShared.PALETTE_ROW_W - 24f) - textX
        textPaint.typeface = regularTypeface
        textPaint.textSize = 29f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = COLOR_TEXT
        canvas.drawText(ellipsize(valueText, maxW), textX, midY + 10f, textPaint)
    }

    /** Full-width destructive action pill (Dreama Host Tab 3 Row 3 「断开连接」). */
    private fun drawDangerActionRow(c: PaletteController, row: Int, title: String, sub: String) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = (XrShared.PALETTE_ROW_Y0 + row * XrShared.PALETTE_ROW_H).toFloat()
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        val hot = rowHover(c, row) != null
        val pillH = 88f
        val pillY = ry + (rh - pillH) * 0.5f
        val leftX = rx + 12f
        val rightX = rx + rw - 12f

        paint.style = Paint.Style.FILL
        paint.color = if (hot) COLOR_DANGER else COLOR_DANGER_BG
        rect.set(leftX, pillY, rightX, pillY + pillH)
        canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, paint)

        if (!hot) {
            strokePaint.style = Paint.Style.STROKE
            strokePaint.strokeWidth = 2f
            strokePaint.color = 0x55EE8577
            canvas.drawRoundRect(rect, ROW_RADIUS, ROW_RADIUS, strokePaint)
        }

        val cy = pillY + pillH * 0.5f
        val fg = if (hot) COLOR_ON_AMBER else COLOR_DANGER
        // Power icon
        strokePaint.style = Paint.Style.STROKE
        strokePaint.strokeWidth = 3.5f
        strokePaint.strokeCap = Paint.Cap.ROUND
        strokePaint.color = fg
        val iconCx = leftX + 46f
        val r = 13f
        rect.set(iconCx - r, cy - r, iconCx + r, cy + r)
        canvas.drawArc(rect, -55f, 290f, false, strokePaint)
        canvas.drawLine(iconCx, cy - r - 3f, iconCx, cy - 1f, strokePaint)

        textPaint.typeface = boldTypeface
        textPaint.textSize = 31f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = fg
        canvas.drawText(title, iconCx + 30f, cy + 11f, textPaint)

        if (sub.isNotBlank()) {
            textPaint.typeface = regularTypeface
            textPaint.textSize = 26f
            textPaint.textAlign = Paint.Align.RIGHT
            textPaint.color = if (hot) 0xCC0E0F12.toInt() else COLOR_TEXT2
            canvas.drawText("$sub  ›", rightX - 32f, cy + 9f, textPaint)
        }
    }

    private fun drawDanmakuFailedRow(c: PaletteController) {
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val ry = XrShared.PALETTE_ROW_Y0.toFloat()
        val rh = XrShared.PALETTE_ROW_H.toFloat()
        textPaint.typeface = boldTypeface
        textPaint.textSize = 32f
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = COLOR_DANGER
        canvas.drawText(c.strings.danmakuFailedTitle, rx + 24f, ry + rh * 0.5f + 11f, textPaint)

        val bx = rx + PaletteController.RETRY_BTN_LOCAL_X
        val bw = PaletteController.RETRY_BTN_W
        val bh = 76f
        val by = ry + (rh - bh) * 0.5f
        val hot = rowHover(c, 0)?.onRetry == true
        paint.style = Paint.Style.FILL
        paint.color = if (hot) COLOR_TEXT else COLOR_AMBER
        rect.set(bx, by, bx + bw, by + bh)
        canvas.drawRoundRect(rect, CHIP_RADIUS, CHIP_RADIUS, paint)

        textPaint.typeface = boldTypeface
        textPaint.textSize = 28f
        textPaint.textAlign = Paint.Align.CENTER
        textPaint.color = COLOR_ON_AMBER
        canvas.drawText(c.strings.actionRetry, bx + bw * 0.5f, by + bh * 0.5f + 10f, textPaint)
    }

    // ---- Crisp vector icons ----

    private fun drawPinIcon(cx: Float, cy: Float, filled: Boolean, color: Int) {
        iconPath.reset()
        // Tilted push-pin silhouette (matching vr-palette.html)
        iconPath.moveTo(cx - 10f, cy - 14f)
        iconPath.lineTo(cx + 10f, cy - 14f)
        iconPath.lineTo(cx + 7f, cy + 2f)
        iconPath.lineTo(cx + 15f, cy + 7f)
        iconPath.lineTo(cx - 15f, cy + 7f)
        iconPath.lineTo(cx - 7f, cy + 2f)
        iconPath.close()
        if (filled) {
            paint.style = Paint.Style.FILL
            paint.color = color
            canvas.drawPath(iconPath, paint)
        } else {
            strokePaint.style = Paint.Style.STROKE
            strokePaint.strokeWidth = 3f
            strokePaint.color = color
            canvas.drawPath(iconPath, strokePaint)
        }
        strokePaint.style = Paint.Style.STROKE
        strokePaint.strokeWidth = 3.5f
        strokePaint.color = color
        canvas.drawLine(cx, cy + 7f, cx, cy + 19f, strokePaint)
    }

    private fun drawCloseIcon(cx: Float, cy: Float, color: Int) {
        strokePaint.style = Paint.Style.STROKE
        strokePaint.strokeWidth = 4f
        strokePaint.strokeCap = Paint.Cap.ROUND
        strokePaint.color = color
        canvas.drawLine(cx - 13f, cy - 13f, cx + 13f, cy + 13f, strokePaint)
        canvas.drawLine(cx + 13f, cy - 13f, cx - 13f, cy + 13f, strokePaint)
    }

    private fun drawResetIcon(cx: Float, cy: Float, color: Int) {
        strokePaint.style = Paint.Style.STROKE
        strokePaint.strokeWidth = 3.2f
        strokePaint.strokeCap = Paint.Cap.ROUND
        strokePaint.color = color
        val r = 13f
        rect.set(cx - r, cy - r, cx + r, cy + r)
        canvas.drawArc(rect, -135f, 290f, false, strokePaint)
        // Arrowhead at top-left end of arc
        iconPath.reset()
        iconPath.moveTo(cx - 13f, cy - 15f)
        iconPath.lineTo(cx - 13f, cy - 5f)
        iconPath.lineTo(cx - 3f, cy - 5f)
        canvas.drawPath(iconPath, strokePaint)
    }

    private fun ellipsize(text: String, maxWidth: Float): String {
        if (textPaint.measureText(text) <= maxWidth) return text
        var count = textPaint.breakText(text, true, maxWidth - 28f, null)
        // Never cut a character in half (an emoji or a rare CJK character is two chars).
        if (count in 1 until text.length && Character.isLowSurrogate(text[count]) &&
            Character.isHighSurrogate(text[count - 1])
        ) {
            count--
        }
        return if (count > 0 && count < text.length) text.substring(0, count) + "…" else text
    }

    companion object {
        // A11: Shared font/rasteriser configuration used by both PaletteRenderer and StickBadgeRenderer
        const val TEXT_PAINT_FLAGS: Int = Paint.ANTI_ALIAS_FLAG
        const val TEXT_FONT_FAMILY_NAME: String = "sans-serif"

        @JvmStatic
        fun createRegularTypeface(): Typeface = Typeface.create(Typeface.DEFAULT, Typeface.NORMAL)

        @JvmStatic
        fun createBoldTypeface(): Typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD)

        @JvmStatic
        fun createTextPaint(bold: Boolean, textSizePx: Float, align: Paint.Align): Paint =
            Paint(TEXT_PAINT_FLAGS).apply {
                typeface = if (bold) createBoldTypeface() else createRegularTypeface()
                textSize = textSizePx
                textAlign = align
            }

        private const val CARD_RADIUS = 48f
        private const val TAB_RADIUS = 22f
        private const val ROW_RADIUS = 26f
        private const val CHIP_RADIUS = 18f

        // Design tokens from design-opus/ux-spec.md §5.1 & vr-palette.html
        private const val SUFFIX_SEPARATOR = "  ·  "
        private const val COLOR_BG = 0xF0121317.toInt()
        private const val COLOR_BORDER = 0x1AFFFFFF
        private const val COLOR_DIVIDER = 0x14FFFFFF
        private const val COLOR_TAB_ACTIVE_BG = 0x1CFFFFFF
        private const val COLOR_HOVER_BG = 0x10FFFFFF
        private const val COLOR_ROW_HOVER = 0x0CFFFFFF
        private const val COLOR_ROW_CHANGING = 0x24FFFFFF
        private const val COLOR_CHIP_BG = 0x10FFFFFF
        private const val COLOR_CHIP_HOVER_BG = 0x22FFFFFF
        private const val COLOR_CHIP_DISABLED_BG = 0x08FFFFFF
        private const val COLOR_CHIP_DISABLED_ACTIVE = 0x16FFFFFF
        private const val COLOR_TRACK_BG = 0x24FFFFFF
        private const val COLOR_TICK = 0x48FFFFFF
        private const val COLOR_TEXT = 0xFFECECEE.toInt()
        private const val COLOR_TEXT2 = 0xFFA6A9B0.toInt()
        private const val COLOR_TEXT3 = 0xFF7D818A.toInt()
        private const val COLOR_DISABLED = 0xFF50535A.toInt()
        private const val COLOR_AMBER = 0xFFF0A957.toInt()
        private const val COLOR_AMBER_TINT = 0x2EF0A957
        private const val COLOR_ON_AMBER = 0xFF0E0F12.toInt()
        private const val COLOR_DANGER = 0xFFEE8577.toInt()
        private const val COLOR_DANGER_BG = 0x2EEE8577
    }
}
