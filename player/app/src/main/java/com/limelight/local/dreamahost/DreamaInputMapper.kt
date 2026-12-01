package com.limelight.local.dreamahost

import com.limelight.binding.input.VrKeyboard
import com.limelight.binding.input.XrClickAnchor
import com.limelight.nvstream.input.KeyboardPacket

/**
 * Turns the renderer's [com.limelight.binding.video.XrRenderer.InputListener] calls into Dreama Host input
 * messages (spec "输入"):
 *
 * - controller pointer (0..1 across the picture) → POINTER_MOVE, coalesced to at most 120 per second, with
 *   the same post-click drift hold the PC stream uses ([XrClickAnchor]);
 * - head aim → POINTER_MOVE_REL; buttons → POINTER_BUTTON; wheel clicks → SCROLL (positive = up, as XR
 *   reports them);
 * - the in-world keyboard through [VrKeyboard] (virtual keys, capitals inside Shift, other characters as
 *   TEXT), Ctrl/Alt/Win held as keys for as long as they are lit.
 *
 * Nothing is sent unless [enabled] (the Mac accepts input, hostCaps bit 6, and START_STREAM asked for it).
 * A release always goes out so nothing sticks. Thread-safe.
 */
class DreamaInputMapper(
    private val send: (InputEvent) -> Unit,
    private val nowNs: () -> Long = System::nanoTime,
    private val minMoveIntervalNs: Long = NS_PER_S / 120,
    /** Asked to call [flush] after the given delay when a move was held back, so the last one still goes. */
    private val scheduleFlush: ((delayNs: Long) -> Unit)? = null,
) {
    private var flushScheduled = false
    @Volatile var enabled: Boolean = false
    /** When true (multi-screen negotiated), sends POINTER_MOVE_SCREEN even for screen 0. */
    @Volatile var multiScreenActive: Boolean = false

    /** Streamed picture size (primary screen 0), for the click hold radius. */
    @Volatile var frameWidth: Int = 1920
        set(value) {
            field = value
            synchronized(this) {
                screenWidths[0] = value.coerceAtLeast(1)
                if (lastScreen <= 0) anchor = XrClickAnchor(screenWidths[0])
            }
        }
    @Volatile var frameHeight: Int = 1080
        set(value) {
            field = value
            synchronized(this) {
                screenHeights[0] = value.coerceAtLeast(1)
            }
        }

    private val screenWidths = IntArray(DreamaProtocol.MAX_EXTRA_SCREENS_WIRE + 1) { 1920 }
    private val screenHeights = IntArray(DreamaProtocol.MAX_EXTRA_SCREENS_WIRE + 1) { 1080 }
    private var anchor = XrClickAnchor(1920)
    private var lastMoveNs = Long.MIN_VALUE
    private var pending: InputEvent? = null
    private var lastScreen = -1
    private var lastSentX = -1
    private var lastSentY = -1
    private val buttonsDown = BooleanArray(3)

    @Synchronized
    fun setScreenSize(screen: Int, width: Int, height: Int) {
        if (screen !in 0..DreamaProtocol.MAX_EXTRA_SCREENS_WIRE) return
        val w = width.coerceAtLeast(1)
        val h = height.coerceAtLeast(1)
        screenWidths[screen] = w
        screenHeights[screen] = h
        if (screen == 0) {
            frameWidth = w
            frameHeight = h
        } else if (lastScreen == screen) {
            anchor = XrClickAnchor(w)
        }
    }

    private val keyboard = VrKeyboard(object : VrKeyboard.Sink {
        override fun key(keyCode: Short, action: Byte, modifiers: Byte) {
            emit(InputEvent.Key(keyCode.toInt() and 0xFFFF, action == KeyboardPacket.KEY_DOWN,
                modifiersFromKeyboardPacket(modifiers.toInt())))
        }

        override fun text(text: String) {
            emit(InputEvent.Text(text))
        }
    })

    private fun emit(e: InputEvent) {
        send(e)
    }

    @Synchronized
    fun pointerMove(u: Float, v: Float) = pointerMoveScreen(0, u, v)

    @Synchronized
    fun pointerMoveScreen(screen: Int, u: Float, v: Float) {
        if (!enabled || u.isNaN() || v.isNaN()) return
        val s = screen.coerceIn(0, DreamaProtocol.MAX_EXTRA_SCREENS_WIRE)
        val w = screenWidths[s]
        val h = screenHeights[s]
        val cu = u.coerceIn(0f, 1f)
        val cv = v.coerceIn(0f, 1f)
        val x = (cu * w).toInt().coerceIn(0, w - 1)
        val y = (cv * h).toInt().coerceIn(0, h - 1)
        val switchedScreen = lastScreen != -1 && lastScreen != s
        if (switchedScreen) {
            anchor = XrClickAnchor(w)
        } else {
            if (!anchor.onMove(x, y, nowNs() / NS_PER_MS)) return
            if (lastScreen == s && x == lastSentX && y == lastSentY) return
        }
        val move: InputEvent = if (s == 0 && !multiScreenActive) {
            InputEvent.PointerAbsolute(cu, cv)
        } else {
            InputEvent.PointerAbsoluteScreen(s, cu, cv)
        }
        val now = nowNs()
        if (!switchedScreen && lastMoveNs != Long.MIN_VALUE && now - lastMoveNs < minMoveIntervalNs) {
            pending = move
            pendingScreen = s
            pendingX = x
            pendingY = y
            if (!flushScheduled && scheduleFlush != null) {
                flushScheduled = true
                scheduleFlush.invoke(minMoveIntervalNs - (now - lastMoveNs))
            }
            return
        }
        sendMove(move, s, x, y, now)
    }

    private var pendingScreen = -1
    private var pendingX = -1
    private var pendingY = -1

    private fun sendMove(move: InputEvent, screen: Int, x: Int, y: Int, now: Long) {
        pending = null
        lastMoveNs = now
        lastScreen = screen
        lastSentX = x
        lastSentY = y
        emit(move)
    }

    /** Sends a coalesced move that is still waiting (before a click, or from a periodic tick). */
    @Synchronized
    fun flush() {
        flushScheduled = false
        val p = pending ?: return
        if (!enabled) {
            pending = null
            return
        }
        sendMove(p, pendingScreen, pendingX, pendingY, nowNs())
    }

    @Synchronized
    fun mouseMove(dx: Int, dy: Int) {
        if (!enabled || (dx == 0 && dy == 0)) return
        pending = null
        lastScreen = -1
        lastSentX = -1
        lastSentY = -1
        emit(InputEvent.PointerRelative(dx, dy))
    }

    @Synchronized
    fun button(button: Int, down: Boolean) {
        val b = button.coerceIn(0, 2)
        if (down && !enabled) return
        if (!down && !buttonsDown[b]) return
        flush()
        buttonsDown[b] = down
        if (b == 0) {
            if (down) anchor.onLeftDown(lastSentX, lastSentY, nowNs() / NS_PER_MS) else anchor.onLeftUp()
        }
        emit(InputEvent.Button(b, down))
    }

    @Synchronized
    fun scroll(clicks: Int) {
        if (!enabled || clicks == 0) return
        flush()
        emit(InputEvent.Scroll(clicks.toDouble()))
    }

    /** Keyboard code as XrRenderer reports it (Unicode, control codes, or KB_CODE_VK + vk). */
    @Synchronized
    fun key(code: Int, modifiers: Int) {
        if (!enabled) return
        keyboard.type(code, modifiers)
    }

    /** Ctrl/Alt/Win lit on the keyboard now (KB_MOD_ bits). */
    @Synchronized
    fun modifiers(modifiers: Int) {
        if (!enabled && modifiers != 0) return
        keyboard.hold(modifiers)
    }

    /** Lets go of every button and modifier (stream ending, input switched off). */
    @Synchronized
    fun releaseAll() {
        pending = null
        for (b in buttonsDown.indices) {
            if (buttonsDown[b]) {
                buttonsDown[b] = false
                emit(InputEvent.Button(b, false))
            }
        }
        keyboard.releaseAll()
    }

    companion object {
        /** KeyboardPacket MODIFIER_ bits (Shift 1, Ctrl 2, Alt 4, Meta 8) → Dreama (Ctrl 1, Shift 2, Alt 4, Win 8). */
        fun modifiersFromKeyboardPacket(m: Int): Int {
            var out = 0
            if (m and KeyboardPacket.MODIFIER_CTRL.toInt() != 0) out = out or InputEvent.MOD_CTRL
            if (m and KeyboardPacket.MODIFIER_SHIFT.toInt() != 0) out = out or InputEvent.MOD_SHIFT
            if (m and KeyboardPacket.MODIFIER_ALT.toInt() != 0) out = out or InputEvent.MOD_ALT
            if (m and KeyboardPacket.MODIFIER_META.toInt() != 0) out = out or InputEvent.MOD_WIN
            return out
        }
    }
}
