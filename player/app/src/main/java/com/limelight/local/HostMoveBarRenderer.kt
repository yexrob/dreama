package com.limelight.local

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import com.limelight.binding.video.XrShared
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Renders the Dreama Host per-screen move bar (`HOST_BAR_TEX_W x HOST_BAR_TEX_H`,
 * `512 x 96`) with a tactile drag grip and the hovered Mac screen name (「主屏」,
 * 「屏幕 2」, 「屏幕 3」…), uploaded into Tile 1 of `outlineSwapchain` (zero extra
 * swapchains).
 *
 * Visual language matches [PaletteRenderer] and [HostSessionStrip] (frosted dark
 * capsule, restrained hairline border, subtle warm amber feedback when dragging).
 */
class HostMoveBarRenderer {
    private var bitmap: Bitmap? = Bitmap.createBitmap(TEX_W, TEX_H, Bitmap.Config.ARGB_8888)
    private var canvasRef: Canvas? = bitmap?.let { Canvas(it) }
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
    private val textPaint = PaletteRenderer.createTextPaint(
        bold = false,
        textSizePx = LABEL_TEXT_PX,
        align = Paint.Align.LEFT,
    )
    private val regular = PaletteRenderer.createRegularTypeface()
    private val bold = PaletteRenderer.createBoldTypeface()
    private val rect = RectF()
    private val buffers = arrayOf<ByteBuffer?>(
        ByteBuffer.allocateDirect(TEX_W * TEX_H * 4).order(ByteOrder.nativeOrder()),
        ByteBuffer.allocateDirect(TEX_W * TEX_H * 4).order(ByteOrder.nativeOrder()),
    )
    private var nextBuf = 0
    private var hasDrawn = false
    private var released = false
    private var lastLabel: String? = null
    private var lastState: Int = -1

    fun invalidate() {
        hasDrawn = false
    }

    /**
     * Redraws only when [label] or [state] (`XrShared.HOST_BAR_STATE_*`) changes.
     * Returns a direct premultiplied RGBA8 buffer ready for `XrRenderer.postHostMoveBar`.
     */
    fun drawIfChanged(label: String, state: Int): ByteBuffer? {
        if (released || bitmap == null || canvasRef == null) return null
        if (hasDrawn && label == lastLabel && state == lastState) return null
        hasDrawn = true
        lastLabel = label
        lastState = state
        return drawNow(label, state)
    }

    /** Draws unconditionally (used by host preview PNG tests). */
    fun drawNow(label: String, state: Int): ByteBuffer? {
        val bmp = bitmap ?: return null
        val canvas = canvasRef ?: return null
        if (released || bmp.isRecycled) return null

        canvas.drawColor(0, android.graphics.PorterDuff.Mode.SRC)

        val dragging = state == XrShared.HOST_BAR_STATE_DRAG
        val hovered = state == XrShared.HOST_BAR_STATE_HOVER

        val bgColor = when {
            dragging -> COLOR_BG_DRAG
            hovered -> COLOR_BG_HOVER
            else -> COLOR_BG_REST
        }
        val borderColor = when {
            dragging -> COLOR_BORDER_DRAG
            hovered -> COLOR_BORDER_HOVER
            else -> COLOR_BORDER_REST
        }
        val gripColor = when {
            dragging -> COLOR_AMBER
            hovered -> COLOR_TEXT_HOT
            else -> COLOR_GRIP_REST
        }
        val textColor = when {
            dragging -> COLOR_AMBER_TEXT
            hovered -> COLOR_TEXT_HOT
            else -> COLOR_TEXT_REST
        }

        // Measure label + grip bar so the pill hugs its content comfortably with clean margins.
        val display = label.ifBlank { "屏幕" }
        textPaint.typeface = if (dragging || hovered) bold else regular
        textPaint.textSize = LABEL_TEXT_PX
        textPaint.textAlign = Paint.Align.LEFT
        textPaint.color = textColor

        val maxLabelW = (TEX_W - PILL_OUTER_PAD_X * 2f) - PILL_INNER_PAD_X * 2f - GRIP_W - GRIP_GAP
        val drawnLabel = ellipsize(display, maxLabelW)
        val labelW = textPaint.measureText(drawnLabel)
        val contentW = GRIP_W + GRIP_GAP + labelW
        val pillW = (contentW + PILL_INNER_PAD_X * 2f)
            .coerceIn(PILL_MIN_W, TEX_W - PILL_OUTER_PAD_X * 2f)
        val pillX0 = (TEX_W - pillW) * 0.5f
        val pillY0 = PILL_OUTER_PAD_Y
        val pillX1 = pillX0 + pillW
        val pillY1 = TEX_H - PILL_OUTER_PAD_Y
        val radius = (pillY1 - pillY0) * 0.5f
        val cy = TEX_H * 0.5f

        // Frosted dark pill shell
        paint.style = Paint.Style.FILL
        paint.color = bgColor
        rect.set(pillX0, pillY0, pillX1, pillY1)
        canvas.drawRoundRect(rect, radius, radius, paint)

        // Crisp hairline border
        stroke.strokeWidth = if (dragging) 2.5f else 2.0f
        stroke.color = borderColor
        rect.set(pillX0 + 1f, pillY0 + 1f, pillX1 - 1f, pillY1 - 1f)
        canvas.drawRoundRect(rect, radius - 1f, radius - 1f, stroke)

        // Centered horizontal group: [6-dot grip icon] + gap + [screen name]
        val groupX0 = (TEX_W - contentW) * 0.5f
        drawGripDots(canvas, groupX0, cy, gripColor)

        val fm = textPaint.fontMetrics
        val baseline = cy - (fm.ascent + fm.descent) * 0.5f
        canvas.drawText(drawnLabel, groupX0 + GRIP_W + GRIP_GAP, baseline, textPaint)

        val buf = buffers[nextBuf] ?: return null
        nextBuf = (nextBuf + 1) % buffers.size
        buf.rewind()
        bmp.copyPixelsToBuffer(buf)
        buf.rewind()
        return buf
    }

    private fun drawGripDots(canvas: Canvas, x0: Float, cy: Float, color: Int) {
        paint.style = Paint.Style.FILL
        paint.color = color
        val r = 3.2f
        val colStep = 10.5f
        val rowStep = 11.0f
        val startX = x0 + r + 1f
        val topY = cy - rowStep * 0.5f
        val botY = cy + rowStep * 0.5f
        for (col in 0 until 3) {
            val cx = startX + col * colStep
            canvas.drawCircle(cx, topY, r, paint)
            canvas.drawCircle(cx, botY, r, paint)
        }
    }

    private fun ellipsize(text: String, maxWidth: Float): String {
        if (textPaint.measureText(text) <= maxWidth) return text
        var count = textPaint.breakText(text, true, maxWidth - 24f, null)
        if (count in 1 until text.length && Character.isLowSurrogate(text[count]) &&
            Character.isHighSurrogate(text[count - 1])
        ) {
            count--
        }
        return if (count <= 0) "…" else text.substring(0, count) + "…"
    }

    fun release() {
        released = true
        canvasRef = null
        bitmap?.recycle()
        bitmap = null
        for (i in buffers.indices) {
            buffers[i] = null
        }
    }

    companion object {
        const val TEX_W = XrShared.HOST_BAR_TEX_W
        const val TEX_H = XrShared.HOST_BAR_TEX_H

        private const val LABEL_TEXT_PX = 31f
        private const val PILL_OUTER_PAD_X = 20f
        private const val PILL_OUTER_PAD_Y = 12f
        private const val PILL_INNER_PAD_X = 34f
        private const val PILL_MIN_W = 248f
        private const val GRIP_W = 30f
        private const val GRIP_GAP = 16f

        private const val COLOR_BG_REST = 0xCC14171E.toInt()
        private const val COLOR_BG_HOVER = 0xE61D222D.toInt()
        private const val COLOR_BG_DRAG = 0xF0222630.toInt()
        private const val COLOR_BORDER_REST = 0x38FFFFFF
        private const val COLOR_BORDER_HOVER = 0x80FFFFFF.toInt()
        private const val COLOR_BORDER_DRAG = 0xCCF0A957.toInt()
        private const val COLOR_GRIP_REST = 0x99ECECEE.toInt()
        private const val COLOR_TEXT_REST = 0xDCECECEE.toInt()
        private const val COLOR_TEXT_HOT = 0xFFFFFFFF.toInt()
        private const val COLOR_AMBER = 0xFFF0A957.toInt()
        private const val COLOR_AMBER_TEXT = 0xFFF8D6A4.toInt()
    }
}
