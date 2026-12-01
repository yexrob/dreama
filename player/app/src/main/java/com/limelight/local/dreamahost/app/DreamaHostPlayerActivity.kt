package com.limelight.local.dreamahost.app

import android.app.Activity
import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.os.SystemClock
import android.view.WindowManager
import android.widget.Toast
import com.limelight.LimeLog
import com.limelight.R
import com.limelight.binding.video.DepthPresets
import com.limelight.binding.video.ScreenReadout
import com.limelight.binding.video.XrLeakDiagnostics
import com.limelight.binding.video.XrRenderer
import com.limelight.binding.video.XrShared
import com.limelight.binding.video.XrStartFailure
import com.limelight.headset.Headsets
import com.limelight.local.DreamaHostPaletteStore
import com.limelight.local.DreamaHostPaletteStrings
import com.limelight.local.DreamaHostUiState
import com.limelight.local.HostConnectionQuality
import com.limelight.local.HostDepthSourceStatus
import com.limelight.local.HostMoveBarRenderer
import com.limelight.local.HostSessionStrip
import com.limelight.local.PaletteController
import com.limelight.local.PaletteDrainedInput
import com.limelight.local.PaletteEnvironment
import com.limelight.local.PaletteInputMailbox
import com.limelight.local.PaletteRenderer
import com.limelight.local.PaletteSaveDebouncer
import com.limelight.local.PaletteSessionKind
import com.limelight.local.PaletteStore
import com.limelight.local.PaletteStrings
import com.limelight.local.PassthroughWindowConfig
import com.limelight.local.VideoPaletteOverrides
import com.limelight.local.applyDrainedPaletteInput
import com.limelight.local.dreamahost.AudioDelayController
import com.limelight.local.dreamahost.AudioPacket
import com.limelight.local.dreamahost.ControlMessage
import com.limelight.local.dreamahost.DecoderSupport
import com.limelight.local.dreamahost.DepthFrame
import com.limelight.local.dreamahost.DepthFrameRing
import com.limelight.local.dreamahost.DepthShown
import com.limelight.local.dreamahost.DreamaCaps
import com.limelight.local.dreamahost.DreamaDepthAlign
import com.limelight.local.dreamahost.DreamaDepthSource
import com.limelight.local.dreamahost.DreamaEndKind
import com.limelight.local.dreamahost.DreamaHostEndpoint
import com.limelight.local.dreamahost.DreamaHostException
import com.limelight.local.dreamahost.DreamaHostListener
import com.limelight.local.dreamahost.DreamaHostSession
import com.limelight.local.dreamahost.DreamaHostSettings
import com.limelight.local.dreamahost.DreamaInputMapper
import com.limelight.local.dreamahost.DreamaProtocol
import com.limelight.local.dreamahost.DreamaStatsFormatter
import com.limelight.local.dreamahost.EndReason
import com.limelight.local.dreamahost.ExtraScreenInfo
import com.limelight.local.dreamahost.ScreenArrangeEntry
import com.limelight.local.dreamahost.FramePtsMap
import com.limelight.local.dreamahost.GatedDepthWindow
import com.limelight.local.dreamahost.GatedRingCheck
import com.limelight.local.dreamahost.HoldBoundEstimator
import com.limelight.local.dreamahost.HostDepthCore
import com.limelight.local.dreamahost.HostDepthHealth
import com.limelight.local.dreamahost.HostInfo
import com.limelight.local.dreamahost.PinProvider
import com.limelight.local.dreamahost.ReconnectPolicy
import com.limelight.local.dreamahost.RendererPlan
import com.limelight.local.dreamahost.SessionState
import com.limelight.local.dreamahost.StartStreamRequest
import com.limelight.local.dreamahost.StreamInfo
import com.limelight.local.dreamahost.VideoAccessUnit
import com.limelight.local.dreamahost.VideoFrameLog
import com.limelight.local.dreamahost.resolveHostDepthGating
import com.limelight.local.dreamahost.resolveHostDepthSourceStatus
import com.limelight.local.dreamahost.toLabel
import com.limelight.local.library.LibraryScanner
import com.limelight.local.stream.AndroidPrefsStore
import com.limelight.local.stream.DepthStrength
import com.limelight.local.stream.PrefsStore
import com.limelight.local.stream.StreamSettingsMapper
import com.limelight.preferences.PreferenceConfiguration
import java.util.Collections
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference
import kotlin.math.roundToInt
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineExceptionHandler
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/**
 * A Mac running Dreama Host, in VR: the session's video into a MediaCodec decoder drawing into the
 * renderer's input surface, Mac depth matched frame by frame (falling back to the on-device model), the
 * Mac's sound, and the controllers and keyboard driving the Mac.
 *
 * Started from the cast page once the Mac is paired. Retriable ends (connection lost, media timeout, ...)
 * reconnect in place with the renderer kept; anything else shows its message and closes. Leaving (the
 * bar's exit, or taking the headset off after it has been focused) ends the stream.
 */
class DreamaHostPlayerActivity : Activity(), XrRenderer.InputListener, XrRenderer.SessionListener {
    companion object {
        const val EXTRA_HOST = "dreama.host"
        const val EXTRA_PORT = "dreama.port"
        const val EXTRA_HOST_ID = "dreama.hostId"
        const val EXTRA_NAME = "dreama.name"

        private const val TAG = "depth3d: dreama-host:"
        private const val END_NOTICE_MS = 4_000L
        private const val STATS_PERIOD_MS = 1_000L
        private const val GATE_PERIOD_MS = 100L
        private const val DEPTH_WAIT_NS = 20_000_000L
        private const val MULTI_SCREEN_APPLY_DEBOUNCE_MS = 450L
    }

    private val playbackToken = Any()
    private val main = Handler(Looper.getMainLooper())
    // Last line of defence: a coroutine that still throws ends the stream with a message, not the process.
    private val crashHandler = CoroutineExceptionHandler { _, e ->
        LimeLog.severe("$TAG coroutine failed: $e")
        main.post { if (!destroyed) fail(getString(R.string.dreama_end_protocol)) }
    }
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate + crashHandler)
    private val lock = Any()

    // Written under lock; @Volatile so render/media/main/worker threads read lock-free.
    @Volatile private var renderer: XrRenderer? = null
    @Volatile private var decoder: HostVideoDecoder? = null
    @Volatile private var audio: HostAudioPlayer? = null
    @Volatile private var destroyed = false

    // Multi-screen virtual secondary displays (screenIndex >= 1 -> lazy MediaCodec decoder).
    private val extraDecoders = ConcurrentHashMap<Int, HostVideoDecoder>()
    // Dropped decoders awaiting release off the media/control thread; drained synchronously in onDestroy (LOW 8).
    private val pendingReleaseDecoders: MutableSet<HostVideoDecoder> =
        Collections.newSetFromMap(ConcurrentHashMap())
    private val extraCleanupExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "dreama-extra-cleanup").apply { isDaemon = true }
    }
    private val extraScreensSetupLock = Any()
    @Volatile private var desiredMultiScreenCount = DreamaHostPaletteStore.DEFAULT_MULTI_SCREEN_COUNT
    @Volatile private var desiredExtraScreenFps = DreamaHostPaletteStore.DEFAULT_EXTRA_SCREEN_FPS
    private val multiScreenApplyTask = Runnable { applyMultiScreenChangeOnMain() }

    private lateinit var endpoint: DreamaHostEndpoint
    @Volatile private var hostName = ""
    @Volatile private lateinit var settings: DreamaHostSettings
    private lateinit var prefsStore: PrefsStore
    private var decoders: DecoderSupport = DecoderSupport.ALL

    // In-headset VR quick palette & session strip (dedicated worker thread, zero render-thread allocs)
    private val paletteMailbox = PaletteInputMailbox()
    private val paletteDrained = PaletteDrainedInput()
    private val paletteSaveDebouncer = PaletteSaveDebouncer()
    private val pendingHostUiSave = AtomicReference<DreamaHostUiState?>(null)
    private val disconnectTriggered = AtomicBoolean(false)
    @Volatile private var paletteWorkerClosed = false
    @Volatile private var paletteOnRightHandUi = false
    @Volatile private var paletteDepthModelName: String? = null
    @Volatile private var stereoLiveUi = true
    private var paletteThread: HandlerThread? = null
    @Volatile private var paletteHandler: Handler? = null
    private var palette: PaletteController? = null
    private var paletteRenderer: PaletteRenderer? = null
    private var sessionStrip: HostSessionStrip? = null
    private var moveBarRenderer: HostMoveBarRenderer? = null
    @Volatile private var pendingBarScreen = 0
    @Volatile private var pendingBarState = XrShared.HOST_BAR_STATE_REST
    private val extraPlacementSync = com.limelight.local.dreamahost.ExtraScreenPlacementSync()
    private var lastPaletteRowMask = -1
    private var stripHotDisconnectRender = false
    private var stripDimFallbackRender = false
    @Volatile private var stripHotDisconnectWorker = false
    @Volatile private var stripDimFallbackWorker = false
    private var stripTelemetrySub = ""
    private var stripTelemetryQuality = HostConnectionQuality.GOOD
    @Volatile private var reconnectingUi = false
    @Volatile private var lastDecodedFps = 0.0
    private val paletteDrainTask = Runnable { drainPaletteOnWorker() }
    private val paletteDebounceSaveTask = Runnable { flushDebouncedPaletteSaveOnWorker() }
    private val stripRedrawTask = Runnable {
        val r = renderer ?: return@Runnable
        redrawSessionStripOnWorker(r)
    }
    private val moveBarRedrawTask = Runnable {
        val r = renderer ?: return@Runnable
        redrawMoveBarOnWorker(r)
    }

    @Volatile private var session: DreamaHostSession? = null
    /** The session that reached STREAM_STARTED; its later end is handled from its state. */
    private var streamingSession: DreamaHostSession? = null
    @Volatile private var host: HostInfo? = null
    @Volatile private var stream: StreamInfo? = null
    private var request: StartStreamRequest? = null
    private var rendererStarting = false
    private var streamStartedAtMs = 0L
    private var ending = false

    private val ptsMap = FramePtsMap()
    private val frameLog = VideoFrameLog()
    private val depthRing = DepthFrameRing()
    private val firstMacDepthLogged = AtomicBoolean(false)
    @Volatile private var depthCore: HostDepthCore? = null
    @Volatile private var depthModelUnavailableUi = false
    @Volatile private var roomFallbackToDimUi = false
    @Volatile private var roomFallbackResidentEnvIdUi = -1
    @Volatile private var hostModelAvailable = true
    @Volatile private var connected = true
    private val reconnect = ReconnectPolicy()

    // Status notices, each once per stream
    private var warnedScreen = false
    private var warnedInput = false
    private var warnedModel = false

    private var lastRendered = 0L
    private var lastStatsMs = 0L
    @Volatile private var overlayOn = false

    // 逐帧 depth (main thread): the gated ring's hold bound, the sound delay that follows its hold and
    // the last 5 s window for the overlay
    @Volatile private var gatedMode = false
    @Volatile private var holdBound: HoldBoundEstimator? = null
    private val audioDelay = AudioDelayController()
    private val gatedLags = LongArray(64)
    private val gatedStats = LongArray(GatedDepthWindow.SIZE)
    private var lastGatedWindow: GatedDepthWindow? = null
    // On the headset: that 逐帧 really got its ring (main thread, gateStep)
    private val gatedRingCheck = GatedRingCheck()
    private val gatedRingStatus = LongArray(GatedRingCheck.STATUS_SIZE)
    @Volatile private var gatingOn = false
    // What the renderer was started for: its size, rate, depth and 逐帧 ring stay with the first stream
    @Volatile private var rendererPlan: RendererPlan? = null

    private val input: DreamaInputMapper = DreamaInputMapper(
        send = { e -> session?.sendInput(e) },
        scheduleFlush = { delayNs -> main.postDelayed({ flushInput() }, maxOf(1L, delayNs / 1_000_000L)) },
    )

    private fun flushInput() {
        input.flush()
    }

    // ---- start ----

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val address = intent.getStringExtra(EXTRA_HOST)
        if (address.isNullOrBlank()) {
            finish()
            return
        }
        endpoint = DreamaHostEndpoint(address, intent.getIntExtra(EXTRA_PORT, DreamaProtocol.DEFAULT_CONTROL_PORT),
            intent.getStringExtra(EXTRA_HOST_ID))
        hostName = intent.getStringExtra(EXTRA_NAME).orEmpty()
        prefsStore = AndroidPrefsStore.defaultPrefs(applicationContext)
        settings = DreamaHostSettings.read(prefsStore)
        val initialUi = DreamaHostPaletteStore.read(prefsStore, Headsets.profile())
        desiredMultiScreenCount = initialUi.multiScreenCount
        desiredExtraScreenFps = initialUi.extraScreenFps
        LibraryScanner.acquirePlaybackHold(playbackToken)
        scope.launch { connectAndStart(first = true) }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
    }

    /** Connects, starts the stream and (the first time) the renderer. Main thread. */
    private suspend fun connectAndStart(first: Boolean) {
        val identity = DreamaHostDirectory.identity(this)
        if (identity == null) {
            fail(getString(R.string.dreama_identity_unavailable))
            return
        }
        decoders = DreamaHostDirectory.decoders()
        if (destroyed) return
        var pinAsked = false
        val l = SessionListener()
        val s = DreamaHostSession(identity, DreamaHostDirectory.trustStore(this), DreamaHostDirectory.deviceName(),
            decoders.clientCaps(), l)
        l.owner = s
        session = s
        try {
            // Pairing happens on the cast page (repair stays off here): a trusted Mac that no longer knows this
            // headset ends with HOST_FORGOT_HEADSET; one that wants a PIN here was never paired.
            val h = s.connect(endpoint, repair = false, PinProvider { pinAsked = true; null })
            host = h
            if (hostName.isEmpty()) hostName = h.hostName
            val headsetMaxExtra = renderer?.maxExtraScreens ?: XrShared.XR_MAX_EXTRA_SCREENS
            val macSupportsMulti = DreamaCaps.has(h.hostCaps, DreamaCaps.HOST_MULTI_SCREEN)
            val macMaxExtra = if (macSupportsMulti) h.maxExtraScreens else 0
            val effectiveMaxTotal = DreamaHostPaletteStore.effectiveMaxTotalScreens(
                macSupportsMultiScreen = macSupportsMulti,
                macMaxExtraScreens = macMaxExtra,
                headsetMaxExtraScreens = headsetMaxExtra,
            )
            val reqExtraScreens = (desiredMultiScreenCount - 1).coerceIn(0, (effectiveMaxTotal - 1).coerceAtLeast(0))
            val req = settings.toStartStreamRequest(
                decoders = decoders,
                hostCaps = h.hostCaps,
                extraScreens = reqExtraScreens,
                extraScreenFps = desiredExtraScreenFps,
            )
            request = req
            LimeLog.info("$TAG starting ${req.maxWidth}x${req.maxHeight}@${req.fps} depth=${req.wantDepth} " +
                "align=${settings.depthAlign.key} input=${req.wantInput} extraScreens=${req.extraScreens}@${req.extraScreenFps} on ${h.hostName}")
            val st = s.startStream(req)
            if (destroyed || session !== s) {
                s.stop()
                return
            }
            onStreamStarted(s, h, st, req, first)
        } catch (e: DreamaHostException) {
            if (session !== s) return
            val kind = if (pinAsked) DreamaEndKind.NOT_PAIRED else DreamaEndKind.of(e.reason)
            onSessionEnded(s, e.reason, kind)
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            // A bug or an unexpected platform error: end this session and say so instead of crashing.
            LimeLog.severe("$TAG connect/start failed: $e")
            s.stop()
            if (session !== s) return
            onSessionEnded(s, EndReason.ProtocolError("headset: ${e.javaClass.simpleName}"),
                DreamaEndKind.PROTOCOL_ERROR)
        }
    }

    private fun onStreamStarted(s: DreamaHostSession, h: HostInfo, st: StreamInfo, req: StartStreamRequest,
                                first: Boolean) {
        stream = st
        streamingSession = s
        streamStartedAtMs = SystemClock.uptimeMillis()
        connected = true
        reconnectingUi = false
        depthCore?.let {
            it.connected = true
            it.depthRequested = st.hasDepth
        }
        warnedScreen = false
        warnedInput = false
        warnedModel = false
        LimeLog.info("$TAG stream ${st.width}x${st.height}@${st.fps} video=${st.videoCodec} " +
            "audio=${st.audioCodec} depth=${st.depthWidth}x${st.depthHeight}@${st.depthFps} " +
            "extraScreens=${st.activeExtraScreens.size}/${req.extraScreens}")
        input.frameWidth = st.width
        input.frameHeight = st.height
        input.setScreenSize(0, st.width, st.height)
        for (sc in st.activeExtraScreens) {
            input.setScreenSize(sc.screenIndex, sc.width, sc.height)
        }
        val macSupportsMulti = DreamaCaps.has(h.hostCaps, DreamaCaps.HOST_MULTI_SCREEN)
        input.multiScreenActive = macSupportsMulti && st.activeExtraScreens.isNotEmpty()
        input.enabled = req.wantInput && DreamaCaps.has(h.hostCaps, DreamaCaps.HOST_INPUT)
        extraPlacementSync.onTransitionToStreaming { renderer?.requestScreenDirectionsSync() }
        syncHostMultiScreenCapsToPalette(h)
        startAudio(st)
        if (first) {
            if (!rendererStarting) {
                rendererStarting = true
                Thread({ startRenderer(st) }, "dreama-host-start").start()
            }
        } else {
            synchronized(lock) {
                decoder?.setStreamSize(st.width, st.height)
            }
            // A new stream: the gated ring forgets the last one's frames and the depths they waited for
            renderer?.resetLiveDepthGate()
            session?.requestKeyframe()
            val rNow = renderer
            if (rNow != null) {
                scope.launch(Dispatchers.IO) {
                    setupExtraScreens(rNow, st)
                    setPaletteMultiScreenApplying(false)
                }
            } else {
                setPaletteMultiScreenApplying(false)
            }
            // The renderer keeps the size, rate, depth and ring it was started for: say when this one differs
            val plan = rendererPlan
            val note = plan?.note(st.width, st.height, st.fps, st.hasDepth) ?: RendererPlan.Note.NONE
            val partialScreens = req.extraScreens > 0 && st.activeExtraScreens.size < req.extraScreens
            if (plan != null && note != RendererPlan.Note.NONE) {
                plan.logLine(note, st.width, st.height, st.fps, st.hasDepth)?.let { LimeLog.warning("$TAG $it") }
                renderer?.showNotice(getString(R.string.dreama_notice_reconnect_needed),
                    dreamaPlanNote(this, plan, note, st.width, st.height, st.fps))
            } else if (partialScreens) {
                renderer?.showNotice(
                    getString(R.string.dreama_multi_screen_partial, 1 + st.activeExtraScreens.size, 1 + req.extraScreens),
                    null,
                )
            } else {
                renderer?.showNotice(getString(R.string.dreama_connected_to, hostName), null)
            }
            pushHostTelemetryToPalette()
        }
        // An end that came in before this point was not handled by handleState (not streaming yet).
        (s.state.value as? SessionState.Ended)?.let { onStreamingEnded(s, it.reason) }
    }

    private fun startAudio(st: StreamInfo) {
        val old: HostAudioPlayer?
        synchronized(lock) {
            old = audio
            audio = null
        }
        old?.release()
        if (st.audioCodec == 0) return
        val p = HostAudioPlayer.create(st)
        // A new player keeps the delay the gated ring's hold asks for
        p?.jitter?.setExtraDelayNs(audioDelay.appliedNs)
        synchronized(lock) {
            if (destroyed) {
                p?.release()
                return
            }
            audio = p
        }
    }

    /** Off the main thread: start() waits for the OpenXR session. */
    private fun startRenderer(st: StreamInfo) {
        val prefs = PreferenceConfiguration.readPreferences(applicationContext)
        val ui = DreamaHostPaletteStore.read(prefsStore, Headsets.profile(), prefs.vrDepthModel)
        val defaultConvPct = PreferenceConfiguration.defaultConvergence(prefs.vrDepthModel).coerceIn(10, 90)
        val defaultSepUnits = PreferenceConfiguration.defaultSeparation(prefs.vrDepthModel)
        val flatW = ScreenReadout.flatWidthMeters(ui.screenFovDeg, ui.screenDistM)

        prefs.enableVrMode = true
        prefs.width = st.width
        prefs.height = st.height
        prefs.fps = st.fps
        prefs.vrDepthMode = XrShared.DEPTH_MODE_MODEL
        prefs.vrLocalDistanceCm = ScreenReadout.clampLocalDistCm((ui.screenDistM * 100f).roundToInt())
        prefs.vrLocalScreenSizeCm = ScreenReadout.clampLocalSizeCm((flatW * 100f).roundToInt())
        prefs.vrLocalNominalWidthMm = (ui.screenNominalWidthM * 1000f).roundToInt().coerceAtLeast(0)
        prefs.vrCurvature = ui.screenCurvaturePct
        prefs.vrPicture = ui.pictureArray()
        prefs.vrConvergence = ui.convergencePct
        prefs.vrDepthScale = ui.depthLayer.depthScale
        prefs.vrStereoSeparation = when (ui.depthStrength) {
            DepthStrength.OFF -> 0
            DepthStrength.SOFT -> DepthPresets.value(DepthPresets.COMFORT, defaultSepUnits)
            DepthStrength.STANDARD -> DepthPresets.value(DepthPresets.BALANCED, defaultSepUnits)
            DepthStrength.STRONG -> DepthPresets.value(DepthPresets.STRONG, defaultSepUnits)
        }
        prefs.vrPaletteOnRightHand = ui.paletteOnRightHand
        prefs.vrPassthroughDim = ui.passthroughDim
        paletteOnRightHandUi = ui.paletteOnRightHand
        paletteDepthModelName = prefs.vrDepthModel
        stereoLiveUi = ui.depthStrength != DepthStrength.OFF

        val macDepth = settings.depthSource == DreamaDepthSource.MAC && st.hasDepth
        if (macDepth) {
            // Mac depth is cheap here: take every map the Mac sends (up to the renderer's top rate).
            prefs.vrDepthRate = (if (st.depthFps > 0) st.depthFps else st.fps).coerceIn(prefs.vrDepthRate,
                XrShared.DEPTH_RATE_MAX)
        }
        prefs.enablePerfOverlay = settings.statsOverlay
        overlayOn = prefs.enablePerfOverlay
        val plan = RendererPlan(st.width, st.height, st.fps, macSource = settings.depthSource == DreamaDepthSource.MAC,
            hasDepth = st.hasDepth, exact = settings.depthAlign == DreamaDepthAlign.EXACT)
        rendererPlan = plan
        plan.logLine(plan.note(st.width, st.height, st.fps, st.hasDepth), st.width, st.height, st.fps,
            st.hasDepth)?.let { LimeLog.warning("$TAG $it") }

        val r = XrRenderer()
        r.setSessionKind(XrShared.SESSION_KIND_DREAMA_HOST)
        r.setInitialEnvironment(ui.envCell(), ui.passthroughDim)
        r.setInitialStereoLive(ui.depthStrength != DepthStrength.OFF)
        r.setStreamHostName(hostName)
        r.setInputListener(this)
        r.setSessionListener(this)
        extraPlacementSync.loadInitial(ui.extraScreenPlacements, ui.multiScreenCount)
        for ((idx, pl) in ui.extraScreenPlacements) {
            r.setExtraScreenPlacement(idx, pl.pose, pl.hasExplicitPitch, pl.faceRef, pl.nominalWidthM)
        }
        if (macDepth) {
            // Always wire the live depth gate when Mac depth is active so toggling
            // 「深度对齐：逐帧 / 低延迟」 in the palette takes effect live without reconnecting.
            val frameNs = 1_000_000_000L / maxOf(1, st.fps)
            val est = HoldBoundEstimator(frameNs)
            holdBound = est
            gatedMode = true
            r.setLiveDepthGate(object : XrRenderer.LiveDepthGate {
                override fun frameNeedsDepth(ptsUs: Long): Boolean =
                    depthCore?.frameNeedsDepth(ptsUs) ?: false

                override fun depthState(ptsUs: Long): Int =
                    depthCore?.depthState(ptsUs) ?: XrRenderer.LiveDepthGate.GONE

                override fun wantsDeviceDepth(): Boolean =
                    depthCore?.let { it.source != HostDepthHealth.Source.HOST } ?: false
            }, st.fps.toFloat())
            r.setDepthHoldBoundNs(est.boundNs)
            val exactOn = settings.depthAlign == DreamaDepthAlign.EXACT && stereoLiveUi
            r.setDepthGating(exactOn)
            gatingOn = exactOn
            if (exactOn) {
                LimeLog.info("$TAG depth align exact: hold bound ${est.boundNs / 1_000_000} ms to start")
            }
            r.setDepthSourceFactory { size, local ->
                val core = HostDepthCore(size.width, size.height, ptsMap, frameLog, ring = depthRing,
                    waitNs = DEPTH_WAIT_NS)
                core.cancelled = { destroyed }
                core.connected = connected
                core.hostModelAvailable = hostModelAvailable
                core.depthRequested = stream?.hasDepth ?: true
                depthCore = core
                HostDepthSource(core, local)
            }
        }
        synchronized(lock) {
            if (destroyed) {
                r.cleanup()
                return
            }
        }
        if (!r.start(this, st.width, st.height, prefs)) {
            onVrUnavailable(r.startFailure ?: XrStartFailure.unknown())
            return
        }
        val hevc = st.videoCodec == ControlMessage.StreamStarted.VIDEO_HEVC
        val d = HostVideoDecoder(r.inputSurface, hevc, ptsMap, frameLog,
            onFrameShown = { pts, releaseNs -> r.onVideoFrameMetadata(pts, releaseNs) },
            onNeedKeyframe = { session?.requestKeyframe() })
        d.setStreamSize(st.width, st.height)
        val late: Boolean
        synchronized(lock) {
            late = destroyed
            if (!late) {
                renderer = r
                decoder = d
            }
        }
        if (late) {
            d.release()
            r.prepareForStop()
            r.cleanup()
            return
        }
        startPaletteWorker(r, ui, defaultConvPct)
        setupExtraScreens(r, st)
        session?.requestKeyframe()
        main.post {
            val reqNow = request
            val activeExtrasCount = if (reqNow != null) {
                ExtraScreenInfo.sanitizeActive(st.extraScreens, reqNow.extraScreens, r.maxExtraScreens).size
            } else {
                0
            }
            if (reqNow != null && reqNow.extraScreens > 0 && activeExtrasCount < reqNow.extraScreens) {
                r.showNotice(
                    getString(R.string.dreama_multi_screen_partial, 1 + activeExtrasCount, 1 + reqNow.extraScreens),
                    null,
                )
            } else {
                r.showNotice(getString(R.string.dreama_connected_to, hostName), null)
            }
            pushHostTelemetryToPalette()
            scheduleStats()
            if (gatedMode) main.postDelayed(gateTick, GATE_PERIOD_MS)
        }
    }

    // ---- multi-screen secondary displays ----

    /** Off main thread: creates swapchain surfaces & lazy MediaCodec decoders for active secondary screens. */
    private fun setupExtraScreens(r: XrRenderer, st: StreamInfo) {
        synchronized(extraScreensSetupLock) {
            releaseAllExtraDecodersLocked()
            r.releaseAllExtraScreenSurfaces()
            if (destroyed) {
                input.multiScreenActive = false
                return
            }
            val maxReq = request?.extraScreens ?: 0
            val extras = ExtraScreenInfo.sanitizeActive(st.extraScreens, maxReq, r.maxExtraScreens)
            if (extras.isEmpty()) {
                input.multiScreenActive = false
                extraPlacementSync.onExtraScreensReady(emptySet()) { r.requestScreenDirectionsSync() }
                return
            }
            var createdAny = false
            val createdIndices = LinkedHashSet<Int>(extras.size)
            for (sc in extras) {
                if (destroyed) break
                val idx = sc.screenIndex
                val surf = r.acquireExtraScreenSurface(idx, sc.width, sc.height)
                if (surf == null) {
                    LimeLog.warning("$TAG extra screen $idx refused by swapchain budget")
                    session?.dropSecondaryScreen(idx, ControlMessage.ScreenStatus.REASON_SURFACE_FAILED)
                    r.showNotice(getString(R.string.dreama_multi_screen_surface_failed, idx + 1), null)
                    continue
                }
                val hevc = sc.videoCodec == ControlMessage.StreamStarted.VIDEO_HEVC
                val secPts = FramePtsMap()
                val secLog = VideoFrameLog()
                val decoderRef = AtomicReference<HostVideoDecoder?>(null)
                val secDecoder = HostVideoDecoder(
                    surface = surf,
                    hevc = hevc,
                    ptsMap = secPts,
                    frames = secLog,
                    onFrameShown = { _, _ -> },
                    onNeedKeyframe = { session?.requestKeyframe(idx) },
                    onPictureSize = { w, h ->
                        input.setScreenSize(idx, w, h)
                        renderer?.updateExtraScreenSize(idx, w, h, surf)
                    },
                    tagLabel = "screen-$idx",
                    onStartFailed = { e ->
                        LimeLog.warning("$TAG secondary MediaCodec failed on screen $idx: $e")
                        dropExtraScreenLocally(
                            screenIndex = idx,
                            showDecoderFailedToast = true,
                            expectedDecoder = decoderRef.get(),
                            notifyHostReason = ControlMessage.ScreenStatus.REASON_DECODER_FAILED,
                        )
                    },
                )
                decoderRef.set(secDecoder)
                secDecoder.setStreamSize(sc.width, sc.height)
                // Release any pre-existing decoder for idx before replacing (M2).
                extraDecoders.put(idx, secDecoder)?.release()
                createdAny = true
                createdIndices.add(idx)
                session?.requestKeyframe(idx)
            }
            if (destroyed) {
                releaseAllExtraDecodersLocked()
                r.releaseAllExtraScreenSurfaces()
                input.multiScreenActive = false
            } else {
                input.multiScreenActive = createdAny
                extraPlacementSync.onExtraScreensReady(createdIndices) { r.requestScreenDirectionsSync() }
            }
        }
    }

    private fun releaseAllExtraDecodersLocked() {
        val snapshot = ArrayList<HostVideoDecoder>(extraDecoders.size + pendingReleaseDecoders.size)
        snapshot.addAll(extraDecoders.values)
        extraDecoders.clear()
        val it = pendingReleaseDecoders.iterator()
        while (it.hasNext()) {
            val d = it.next()
            if (pendingReleaseDecoders.remove(d)) {
                snapshot.add(d)
            }
        }
        for (d in snapshot) {
            d.release()
        }
    }

    /**
     * Drops one secondary screen after lazy MediaCodec failure or Mac-side removal. Thread-safe.
     *
     * - When [expectedDecoder] is non-null, only drops if it is still the active decoder for [screenIndex].
     * - Releases the surface matched by exact [Surface] instance (M3) so a restart's new surface is never touched.
     * - Tracks the dropped decoder in [pendingReleaseDecoders] and cleans up on a non-cancellable executor
     *   (plus synchronous drain in [onDestroy]) so a drop racing exit never leaks a MediaCodec (LOW 8).
     */
    private fun dropExtraScreenLocally(
        screenIndex: Int,
        showDecoderFailedToast: Boolean,
        customToast: String? = null,
        expectedDecoder: HostVideoDecoder? = null,
        notifyHostReason: Int? = ControlMessage.ScreenStatus.REASON_DECODER_FAILED,
    ) {
        val removed = if (expectedDecoder != null) {
            if (extraDecoders.remove(screenIndex, expectedDecoder)) expectedDecoder else return
        } else {
            extraDecoders.remove(screenIndex) ?: return
        }
        // Register before anything else so a concurrent onDestroy drain always sees it.
        pendingReleaseDecoders.add(removed)
        if (notifyHostReason != null) {
            session?.dropSecondaryScreen(screenIndex, notifyHostReason, notifyHost = true)
        } else {
            session?.dropSecondaryScreen(screenIndex, notifyHost = false)
        }
        input.multiScreenActive = extraDecoders.isNotEmpty()
        extraPlacementSync.onExtraScreenDropped(screenIndex) { renderer?.requestScreenDirectionsSync() }
        val msg = customToast ?: if (showDecoderFailedToast) {
            getString(R.string.dreama_multi_screen_decoder_failed, screenIndex + 1)
        } else {
            null
        }
        if (msg != null) {
            renderer?.showNotice(msg, null)
        }
        val expectedSurface = removed.surface
        try {
            extraCleanupExecutor.execute {
                synchronized(extraScreensSetupLock) {
                    if (pendingReleaseDecoders.remove(removed)) {
                        removed.release()
                    }
                    renderer?.releaseExtraScreenSurface(screenIndex, expectedSurface)
                }
            }
        } catch (_: java.util.concurrent.RejectedExecutionException) {
            // Activity is already destroying. If onDestroy's drain already ran, release here.
            synchronized(extraScreensSetupLock) {
                if (pendingReleaseDecoders.remove(removed)) {
                    removed.release()
                }
            }
        }
    }

    private fun syncHostMultiScreenCapsToPalette(h: HostInfo?) {
        val info = h ?: return
        val macSupports = DreamaCaps.has(info.hostCaps, DreamaCaps.HOST_MULTI_SCREEN)
        val macMax = if (macSupports) info.maxExtraScreens else 0
        val headsetMax = renderer?.maxExtraScreens ?: XrShared.XR_MAX_EXTRA_SCREENS
        postToPaletteWorker {
            val p = palette ?: return@postToPaletteWorker
            p.syncHostMultiScreenCaps(
                macSupported = macSupports,
                macMaxExtra = macMax,
                headsetMaxExtra = headsetMax,
            )
            renderer?.let { redrawPaletteOnWorker(it) }
        }
    }

    private fun setPaletteMultiScreenApplying(applying: Boolean, adding: Boolean = true) {
        postToPaletteWorker {
            val p = palette ?: return@postToPaletteWorker
            p.setHostMultiScreenApplying(applying, adding)
            renderer?.let { redrawPaletteOnWorker(it) }
        }
    }

    /** Main thread: gracefully restarts the Dreama Host stream to apply a new multi-screen count/FPS. */
    private fun applyMultiScreenChangeOnMain() {
        if (destroyed || ending) return
        val old = session
        session = null
        streamingSession = null
        extraPlacementSync.onExtraScreensCleared()
        scope.launch {
            old?.stop()
            withContext(Dispatchers.IO) {
                synchronized(extraScreensSetupLock) {
                    releaseAllExtraDecodersLocked()
                    renderer?.releaseAllExtraScreenSurfaces()
                }
            }
            if (destroyed || ending) return@launch
            input.releaseAll()
            input.multiScreenActive = false
            ptsMap.newEpoch()
            frameLog.clear()
            firstMacDepthLogged.set(false)
            depthCore?.resetStream() ?: depthRing.clear()
            synchronized(lock) {
                decoder?.reset()
                audio?.clear()
            }
            connectAndStart(first = !rendererStarting)
        }
    }

    // ---- session events (media and control threads) ----

    private inner class SessionListener : DreamaHostListener {
        @Volatile var owner: DreamaHostSession? = null

        override fun onVideoFrame(unit: VideoAccessUnit) {
            if (unit.screenIndex == 0) {
                decoder?.feed(unit)
            } else {
                extraDecoders[unit.screenIndex]?.feed(unit)
            }
        }

        override fun onDepthFrame(frame: DepthFrame) {
            if (firstMacDepthLogged.compareAndSet(false, true)) {
                LimeLog.info("$TAG first Mac depth frame arrived: #${frame.frameId} ${frame.width}x${frame.height}")
            }
            val c = depthCore
            if (c != null) c.onDepthFrame(frame) else depthRing.put(frame)
        }

        override fun onAudioPacket(packet: AudioPacket) {
            audio?.push(packet)
        }

        override fun onStatus(status: ControlMessage.Status) {
            main.post { handleStatus(status) }
        }

        override fun onScreenStatus(status: ControlMessage.ScreenStatus) {
            if (status.screenIndex > 0 && !status.isActive) {
                LimeLog.info("$TAG Mac reported secondary screen ${status.screenIndex} unavailable (state=${status.state}, reason=${status.reason})")
                dropExtraScreenLocally(
                    screenIndex = status.screenIndex,
                    showDecoderFailedToast = false,
                    customToast = getString(R.string.dreama_multi_screen_removed, status.screenIndex + 1),
                    notifyHostReason = null,
                )
            }
        }

        override fun onStateChanged(state: SessionState) {
            val s = owner ?: return
            main.post { handleState(s, state) }
        }
    }

    private fun handleStatus(status: ControlMessage.Status) {
        if (destroyed) return
        hostModelAvailable = status.depthModelAvailable
        depthCore?.hostModelAvailable = status.depthModelAvailable
        val r = renderer ?: return
        if (!status.hasScreenRecording && !warnedScreen) {
            warnedScreen = true
            r.showNotice(getString(R.string.dreama_end_no_screen_recording), null)
        } else if (input.enabled && !status.hasAccessibility && !warnedInput) {
            warnedInput = true
            r.showNotice(getString(R.string.dreama_status_no_accessibility), null)
        } else if (request?.wantDepth == true && !status.depthModelAvailable && !warnedModel) {
            warnedModel = true
            r.showNotice(getString(R.string.dreama_status_no_model), null)
        }
    }

    private fun handleState(s: DreamaHostSession, state: SessionState) {
        if (destroyed || session !== s) return
        when (state) {
            is SessionState.Reconnecting -> {
                connected = false
                reconnectingUi = true
                depthCore?.connected = false
                extraPlacementSync.onSessionReconnecting()
                renderer?.showNotice(getString(R.string.dreama_reconnecting), null)
                pushHostTelemetryToPalette()
            }
            is SessionState.Streaming -> {
                connected = true
                reconnectingUi = false
                depthCore?.connected = true
                extraPlacementSync.onTransitionToStreaming { renderer?.requestScreenDirectionsSync() }
                pushHostTelemetryToPalette()
            }
            // Ends before streaming surface as the exception from connect/startStream instead.
            is SessionState.Ended -> if (streamingSession === s) onStreamingEnded(s, state.reason)
            else -> Unit
        }
    }

    /** A session that had started streaming ended on its own (onStateChanged → Ended). */
    private fun onStreamingEnded(s: DreamaHostSession, reason: EndReason) {
        if (session !== s) return
        onSessionEnded(s, reason, DreamaEndKind.of(reason))
    }

    private fun onSessionEnded(s: DreamaHostSession, reason: EndReason, kind: DreamaEndKind) {
        if (destroyed || ending || session !== s) return
        if (reason == EndReason.Local) return
        LimeLog.info("$TAG session ended: $kind")
        setPaletteMultiScreenApplying(false)
        input.releaseAll()
        connected = false
        depthCore?.connected = false
        if (streamStartedAtMs != 0L) reconnect.onStreamed(SystemClock.uptimeMillis() - streamStartedAtMs)
        streamStartedAtMs = 0L
        val delay = if (renderer != null || rendererStarting) reconnect.next(kind) else null
        if (delay != null) {
            reconnectingUi = true
            extraPlacementSync.onSessionReconnecting()
            renderer?.showNotice(getString(R.string.dreama_reconnecting), null)
            pushHostTelemetryToPalette()
            session = null
            main.postDelayed({ if (!destroyed) scope.launch { reconnectNow() } }, delay)
            return
        }
        if (kind == DreamaEndKind.HOST_FORGOT_HEADSET || kind == DreamaEndKind.NOT_PAIRED) {
            // The player never pairs: the Mac's card on the cast page offers 配对 from now on.
            DreamaHostDirectory.markNeedsRepair(endpoint.hostId ?: host?.hostId)
        }
        fail(getString(kind.messageRes()))
    }

    private suspend fun reconnectNow() {
        LimeLog.info("$TAG reconnecting (attempt ${reconnect.attempts})")
        extraPlacementSync.onExtraScreensCleared()
        ptsMap.newEpoch()
        frameLog.clear()
        firstMacDepthLogged.set(false)
        depthCore?.resetStream() ?: depthRing.clear()
        withContext(Dispatchers.IO) {
            synchronized(extraScreensSetupLock) {
                releaseAllExtraDecodersLocked()
                renderer?.releaseAllExtraScreenSurfaces()
            }
        }
        input.multiScreenActive = false
        synchronized(lock) {
            decoder?.reset()
            audio?.clear()
        }
        connectAndStart(first = !rendererStarting)
    }

    /** Shows [message] and closes: in the headset when the renderer is up, else as a toast. */
    private fun fail(message: String) {
        if (ending) return
        ending = true
        session?.stop()
        val r = renderer
        if (r != null) {
            r.showNotice(message, null)
            main.postDelayed({ finish() }, END_NOTICE_MS)
        } else {
            Toast.makeText(this, message, Toast.LENGTH_LONG).show()
            finish()
        }
    }

    // ---- stats overlay & palette telemetry ----

    private fun scheduleStats() {
        main.postDelayed(statsTick, STATS_PERIOD_MS)
    }

    private val statsTick = object : Runnable {
        override fun run() {
            if (destroyed) return
            postStats()
            main.postDelayed(this, STATS_PERIOD_MS)
        }
    }

    /**
     * 逐帧 depth, every 100 ms: Mac depth health (the depth thread only runs when a depth has come), gating on
     * while Mac depth is in use and off (draining) for on-device depth or a crossfade, the hold bound from the
     * lags the ring measured, the sound delay that follows the hold, and the ring's 5 s window.
     */
    private val gateTick = object : Runnable {
        override fun run() {
            if (destroyed) return
            val r = renderer
            val est = holdBound
            if (r != null && est != null) gateStep(r, est)
            main.postDelayed(this, GATE_PERIOD_MS)
        }
    }

    private fun gateStep(r: XrRenderer, est: HoldBoundEstimator) {
        val now = System.nanoTime()
        val exactActive = settings.depthAlign == DreamaDepthAlign.EXACT &&
            stream?.hasDepth == true && stereoLiveUi && !depthModelUnavailableUi
        if (!exactActive) {
            // LOW_LATENCY, 3D off, or depth unavailable: use the non-gated path, drain any
            // previously buffered frames, drop audio hold delay back to 0, and skip gated ring stats.
            if (gatingOn) {
                gatingOn = false
                r.setDepthGating(false)
                val reason = when {
                    settings.depthAlign != DreamaDepthAlign.EXACT -> "low-latency non-gated path"
                    !stereoLiveUi || depthModelUnavailableUi -> "3D off"
                    else -> "no Mac depth"
                }
                LimeLog.info("$TAG depth gating off (draining -> $reason)")
                pushHostTelemetryToPalette()
            }
            audioDelay.update(0L, now)?.let { d ->
                synchronized(lock) { audio }?.jitter?.setExtraDelayNs(d)
                LimeLog.info("$TAG audio delayed ${d / 1_000_000} ms for the depth hold")
            }
            return
        }
        val core = depthCore
        val src = core?.tickHealth(now)
        val shown = core?.shown
        val on = resolveHostDepthGating(
            align = settings.depthAlign,
            streamHasDepth = stream?.hasDepth == true,
            stereoLive = stereoLiveUi,
            depthModelUnavailable = depthModelUnavailableUi,
            coreSource = src,
            coreShown = shown,
        )
        if (on != gatingOn) {
            gatingOn = on
            r.setDepthGating(on)
            LimeLog.info("$TAG depth gating ${if (on) "on" else "off (draining)"}" +
                " (source ${src ?: "waiting"}, shown ${shown ?: "waiting"})")
            pushHostTelemetryToPalette()
        }
        val n = r.takeGatedDepthLags(gatedLags)
        for (i in 0 until n) est.add(gatedLags[i])
        r.setDepthHoldBoundNs(est.boundNs)
        est.takeLogLine(now)?.let { LimeLog.info("$TAG $it") }

        val hold = if (on) r.getGatedHoldNs() else 0L
        audioDelay.update(hold, now)?.let { d ->
            synchronized(lock) { audio }?.jitter?.setExtraDelayNs(d)
            LimeLog.info("$TAG audio delayed ${d / 1_000_000} ms for the depth hold")
        }
        if (r.takeGatedDepthStats(gatedStats)) {
            val w = GatedDepthWindow.of(gatedStats)
            lastGatedWindow = w
            LimeLog.info("$TAG ${w.logLine()}")
        }
        gatedRingCheck.step(if (r.getGatedRingStatus(gatedRingStatus)) gatedRingStatus else null)?.let {
            if (it.error) LimeLog.severe("$TAG ${it.text}") else LimeLog.info("$TAG ${it.text}")
        }
    }

    private fun postStats() {
        val r = renderer ?: return
        val s = session
        val st = stream
        val d = decoder
        val now = SystemClock.uptimeMillis()
        val rendered = d?.rendered?.get() ?: 0L
        val fps = if (lastStatsMs != 0L && now > lastStatsMs) (rendered - lastRendered) * 1000.0 / (now - lastStatsMs)
        else 0.0
        lastRendered = rendered
        lastStatsMs = now
        lastDecodedFps = fps

        pushHostTelemetryToPalette()

        if (!overlayOn || s == null || st == null) return
        val core = depthCore
        val shown = when {
            core != null -> core.shown
            settings.depthSource == DreamaDepthSource.DEVICE || !st.hasDepth -> DepthShown.DEVICE
            else -> DepthShown.NONE
        }
        val exactActive = gatedMode && settings.depthAlign == DreamaDepthAlign.EXACT &&
            stereoLiveUi && !depthModelUnavailableUi
        val a = audio
        val text = DreamaStatsFormatter.format(DreamaStatsFormatter.Input(
            stats = s.stats.value,
            decodedFps = fps,
            width = st.width,
            height = st.height,
            codec = if (st.videoCodec == ControlMessage.StreamStarted.VIDEO_HEVC) "HEVC" else "H.264",
            depthSource = shown.toLabel(),
            depthLagFrames = if (shown == DepthShown.MAC || shown == DepthShown.CROSSFADE)
                core?.lastHostLagFrames ?: -1 else -1,
            decoderDropped = d?.dropped?.get() ?: 0L,
            audioLate = a?.jitter?.late ?: 0L,
            audioGaps = a?.jitter?.gaps ?: 0L,
            gated = if (exactActive) lastGatedWindow else null,
            gatedRing = if (exactActive) gatedRingCheck.verdict else GatedRingCheck.Verdict.PENDING,
            planNote = rendererPlan?.let { p ->
                dreamaPlanNote(this, p, p.note(st.width, st.height, st.fps, st.hasDepth), st.width, st.height, st.fps)
            },
        ), dreamaStatsLabels(this), dreamaGatedLabels(this))
        r.setOverlayText(text)
    }

    // ---- input ----

    override fun onVrPointerMove(u: Float, v: Float) = input.pointerMoveScreen(0, u, v)
    override fun onVrPointerMoveScreen(screenIndex: Int, u: Float, v: Float) =
        input.pointerMoveScreen(screenIndex, u, v)
    override fun onVrMouseMove(dx: Int, dy: Int) = input.mouseMove(dx, dy)
    override fun onVrButton(button: Int, down: Boolean) = input.button(button, down)
    override fun onVrScroll(clicks: Int) = input.scroll(clicks)
    override fun onVrGamepadPlugged(plugged: Boolean) {}
    override fun onVrGamepadState(buttons: Int, lt: Int, rt: Int, lx: Int, ly: Int, rx: Int, ry: Int) {}
    override fun onVrKey(code: Int, modifiers: Int) = input.key(code, modifiers)
    override fun onVrModifiers(modifiers: Int) = input.modifiers(modifiers)

    override fun onVrExit() {
        main.post { finish() }
    }

    override fun onVrScreenDimensionsSaved(fovDeg: Float, distM: Float, nominalWidthM: Float) {
        if (paletteWorkerClosed) return
        if (paletteMailbox.offerSavedScreenDims(fovDeg, distM, nominalWidthM)) {
            val h = paletteHandler
            if (h != null && !paletteWorkerClosed) {
                h.post(paletteDrainTask)
            }
        }
    }

    override fun onVrPaletteFrame(
        open: Boolean,
        pinned: Boolean,
        handTrackingMode: Boolean,
        dimFallback: Boolean,
        hoverX: Float,
        hoverY: Float,
        clickState: Int,
        rowStep: Int,
        rowReset: Boolean,
        tabStep: Int,
        pageStep: Int,
    ) {
        trackSessionStripOnRenderThread(open, dimFallback, hoverX, hoverY, clickState)
        if (paletteWorkerClosed) return
        if (paletteMailbox.offerFromRenderThread(
                open, pinned, handTrackingMode, dimFallback,
                hoverX, hoverY, clickState, rowStep, rowReset, tabStep, pageStep,
            )
        ) {
            val h = paletteHandler
            if (h != null && !paletteWorkerClosed) {
                h.post(paletteDrainTask)
            }
        }
    }

    override fun onVrPaletteRaiseToggled(enabled: Boolean, showToast: Boolean) {
        val r = renderer
        if (showToast && r != null) {
            r.showNotice(getString(if (enabled) R.string.vr_toast_raise_on else R.string.vr_toast_raise_off), null)
        }
        postToPaletteWorker {
            PaletteStore.setRaiseToShowEnabled(prefsStore, enabled)
        }
    }

    override fun onVrPaletteUntrackedToast() {
        val r = renderer
        if (r != null) {
            r.showNotice(
                getString(
                    if (paletteOnRightHandUi) R.string.vr_toast_palette_untracked_right
                    else R.string.vr_toast_palette_untracked_left,
                ),
                null,
            )
        }
    }

    override fun onVrPaletteLeftHandHint() {
        val r = renderer
        postToPaletteWorker {
            if (PaletteStore.consumeLeftHandDiscoveryHint(prefsStore) && r != null) {
                r.showNotice(
                    getString(
                        if (paletteOnRightHandUi) R.string.vr_toast_right_hand_discovery
                        else R.string.vr_toast_left_hand_discovery,
                    ),
                    null,
                )
            }
        }
    }

    override fun onVrDepthModelUnavailable() {
        depthModelUnavailableUi = true
        val r = renderer
        if (r != null) {
            r.showNotice(getString(R.string.vr_depth_unavailable_toast), null)
        }
        postToPaletteWorker {
            val p = palette ?: return@postToPaletteWorker
            p.depthModelUnavailable = true
            val rr = renderer ?: return@postToPaletteWorker
            applyPaletteStereoOnWorker(rr)
            redrawPaletteOnWorker(rr)
            pushHostTelemetryToPalette()
        }
    }

    override fun onVrStereoFallbackTo2D() {
        // Native already displayed TOAST_STEREO_FALLBACK_2D; sync palette state to 2D
        // without overwriting the swapchain-fallback toast.
        depthModelUnavailableUi = true
        postToPaletteWorker {
            val p = palette ?: return@postToPaletteWorker
            p.depthModelUnavailable = true
            val rr = renderer ?: return@postToPaletteWorker
            applyPaletteStereoOnWorker(rr)
            redrawPaletteOnWorker(rr)
            pushHostTelemetryToPalette()
        }
    }

    // ---- VR Quick Palette & Session Strip worker (dedicated single thread) ----

    /** Strictly lock-free, zero-allocation session-strip hover/click tracker on the XR render thread. */
    private fun trackSessionStripOnRenderThread(
        open: Boolean,
        dimFallback: Boolean,
        hoverX: Float,
        hoverY: Float,
        clickState: Int,
    ) {
        val r = renderer
        val onStrip = open && r != null && r.isPaletteDock &&
            HostSessionStrip.isPalettePoint(hoverX, hoverY)
        val hotNow = onStrip && HostSessionStrip.onDisconnect(hoverX, HostSessionStrip.dockY(hoverY))
        if (clickState == 1 && hotNow) {
            r.triggerPaletteHaptic(XrShared.PALETTE_HAPTIC_TICK)
            r.playClickSound()
            disconnectFromPalette()
        }
        if (hotNow != stripHotDisconnectRender || dimFallback != stripDimFallbackRender) {
            stripHotDisconnectRender = hotNow
            stripDimFallbackRender = dimFallback
            stripHotDisconnectWorker = hotNow
            stripDimFallbackWorker = dimFallback
            val h = paletteHandler
            if (h != null && !paletteWorkerClosed) {
                h.post(stripRedrawTask)
            }
        }
    }

    private fun postToPaletteWorker(action: Runnable) {
        val h = paletteHandler
        if (h != null && !paletteWorkerClosed) {
            h.post(action)
        }
    }

    private fun startPaletteWorker(r: XrRenderer, ui: DreamaHostUiState, defaultConvPct: Int) {
        val thread = HandlerThread("dreama-host-palette")
        thread.start()
        val handler = Handler(thread.looper)
        synchronized(lock) {
            if (destroyed) {
                thread.quitSafely()
                return
            }
            paletteThread = thread
            paletteHandler = handler
            paletteWorkerClosed = false
        }
        handler.post {
            if (paletteWorkerClosed || destroyed) return@post
            paletteMailbox.reset()
            val ctrl = PaletteController(
                initialGlobal = ui.toGlobalPaletteSettings(),
                initialVideo = VideoPaletteOverrides(),
                strings = buildPaletteStrings(),
                cylinderSupported = r.isCylinderSupported,
                sessionKind = PaletteSessionKind.DREAMA_HOST,
                alphaBlendSupported = r.isAlphaBlendSupported,
            )
            ctrl.hostStrings = buildHostPaletteStrings()
            ctrl.seedDreamaHostState(ui, settings.depthAlign, settings.statsOverlay, defaultConvPct)
            val curHost = host
            val macSupportsMulti = curHost != null && DreamaCaps.has(curHost.hostCaps, DreamaCaps.HOST_MULTI_SCREEN)
            val macMaxExtra = if (macSupportsMulti) curHost.maxExtraScreens else 0
            ctrl.syncHostMultiScreenCaps(
                macSupported = macSupportsMulti,
                macMaxExtra = macMaxExtra,
                headsetMaxExtra = r.maxExtraScreens,
            )
            val ptCfg = DreamaHostPaletteStore.readPassthroughWindow(prefsStore)
            ctrl.syncPassthroughWindow(ptCfg.enabled, ptCfg.hasRegion, false)
            if (r.isAlphaBlendSupported) {
                val frameKind = if (ptCfg.referenceFrame == PassthroughWindowConfig.FRAME_STAGE) {
                    XrShared.PT_WIN_FRAME_STAGE
                } else {
                    XrShared.PT_WIN_FRAME_LOCAL
                }
                r.setPassthroughWindow(
                    ptCfg.enabled, ptCfg.hasRegion,
                    ptCfg.centerX, ptCfg.centerY, ptCfg.centerZ,
                    ptCfg.width, ptCfg.depth, ptCfg.boxHeight, ptCfg.yawRad,
                    frameKind,
                )
            }
            if (depthModelUnavailableUi) {
                ctrl.depthModelUnavailable = true
            }
            if (roomFallbackToDimUi) {
                ctrl.applyFallbackEnvironment(PaletteEnvironment.DIM)
            } else if (roomFallbackResidentEnvIdUi >= 0) {
                ctrl.applyFallbackRoom(roomFallbackResidentEnvIdUi)
            }
            palette = ctrl
            paletteRenderer = PaletteRenderer()
            sessionStrip = HostSessionStrip(getString(R.string.vr_host_strip_disconnect))
            moveBarRenderer = HostMoveBarRenderer()
            syncControllerLookOnWorker(r)
            applyPaletteStereoOnWorker(r)
            r.setPicture(ctrl.hostPictureArray())
            redrawPaletteOnWorker(r)
            redrawSessionStripOnWorker(r)
            redrawMoveBarOnWorker(r)
            r.notifyPalettePlaybackStart()
        }
    }

    private fun drainPaletteOnWorker() {
        val p = palette ?: return
        val r = renderer ?: return
        if (paletteWorkerClosed || destroyed) return
        if (!paletteMailbox.drainOnWorker(paletteDrained)) return

        syncControllerLookOnWorker(r)
        val res = applyDrainedPaletteInput(p, paletteDrained)
        if (paletteDrained.screenDimsSaved) {
            DreamaHostPaletteStore.saveScreenDimensions(
                prefsStore,
                paletteDrained.savedFovDeg,
                paletteDrained.savedDistM,
                paletteDrained.savedNominalWidthM,
            )
        }
        if (res == null) {
            redrawPaletteOnWorker(r)
            return
        }

        if (res.handModeChanged) {
            val hands = p.controllerHands
            r.setControllerHandMode(hands)
            StreamSettingsMapper.setControllerHandMode(prefsStore, hands)
        }
        if (res.stereoChanged) {
            applyPaletteStereoOnWorker(r)
            pushHostTelemetryToPalette()
        }
        if (res.screenGiantChanged) {
            val g = p.global
            r.setLocalScreenGiant(
                g.screenGiant,
                g.screenFovDeg,
                g.screenDistM,
                g.screenCurvaturePct / 100f,
                p.screenNominalWidthM,
            )
        } else if (res.screenChanged) {
            val g = p.global
            r.setLocalScreenDimensions(
                g.screenFovDeg,
                g.screenDistM,
                g.screenCurvaturePct / 100f,
                p.screenNominalWidthM,
            )
        }
        if (res.environmentChanged) {
            roomFallbackToDimUi = false
            roomFallbackResidentEnvIdUi = -1
            val snap = p.snapshotDreamaHostUiState()
            r.setLocalEnvironment(snap.envCell(), snap.passthroughDim)
        }
        if (res.ptWindowToggleChanged || res.ptWindowEditCommand != XrShared.PT_WIN_EDIT_CMD_NONE) {
            val editCmd = res.ptWindowEditCommand
            val wantOn = p.ptWindowEnabled
            if (editCmd == XrShared.PT_WIN_EDIT_CMD_BEGIN) {
                // First enable or 「重新划定」: let native snapshot pre-edit startRect before
                // enabling/seeding so cancel restores the exact starting state (L3).
                r.beginPassthroughWindowEdit()
            } else if (res.ptWindowToggleChanged && !wantOn
                && editCmd == XrShared.PT_WIN_EDIT_CMD_COMMIT
            ) {
                // L3: Toggle OFF mid-edit commits the live native edited rect without
                // overwriting it with stale ptWindowConfigOnWorker; native sends dirty=true.
                r.setPassthroughWindowEnabled(false)
            } else {
                if (res.ptWindowToggleChanged) {
                    // L3: Persist only after native applies the toggle and echoes
                    // dirty=true (appliedSeq >= sentSeq), so we never save an unapplied
                    // enabled value or overwrite a preserved STAGE rect during L1 temp-local.
                    r.setPassthroughWindowEnabled(wantOn)
                }
                when (editCmd) {
                    XrShared.PT_WIN_EDIT_CMD_COMMIT -> r.commitPassthroughWindowEdit()
                    XrShared.PT_WIN_EDIT_CMD_CANCEL -> r.cancelPassthroughWindowEdit()
                }
            }
        }
        if (res.pictureChanged) {
            r.setPicture(p.hostPictureArray())
        }
        if (res.depthAlignChanged) {
            val nextAlign = p.hostDepthAlign
            val updated = DreamaHostSettings.update(prefsStore) { it.copy(depthAlign = nextAlign) }
            settings = updated
            if (gatedMode) {
                main.post {
                    if (nextAlign == DreamaDepthAlign.EXACT) {
                        lastGatedWindow = null
                    }
                    val rr = renderer
                    val est = holdBound
                    if (!destroyed && rr != null && est != null) {
                        gateStep(rr, est)
                    }
                }
            } else {
                r.showNotice(getString(R.string.vr_palette_depth_align_mac_only_toast), null)
            }
        }
        if (res.statsOverlayChanged) {
            val nextStats = p.hostStatsOverlay
            val updated = DreamaHostSettings.update(prefsStore) { it.copy(statsOverlay = nextStats) }
            settings = updated
            overlayOn = nextStats
            r.setPerfOverlayEnabled(nextStats)
            if (nextStats) {
                main.post { if (!destroyed) postStats() }
            }
        }
        if (res.multiScreenChanged || res.extraScreenFpsChanged) {
            val nextCount = p.hostMultiScreenDisplayCount
            val nextFps = p.hostExtraScreenFps
            desiredMultiScreenCount = nextCount
            desiredExtraScreenFps = nextFps
            val snap = p.snapshotDreamaHostUiState()
            pendingHostUiSave.set(null)
            DreamaHostPaletteStore.save(prefsStore, snap)
            val needRestart = res.multiScreenChanged || nextCount > 1 || extraDecoders.isNotEmpty()
            if (needRestart) {
                p.setHostMultiScreenApplying(true, adding = p.hostMultiScreenAdding)
                r.showNotice(
                    getString(
                        if (p.hostMultiScreenAdding) R.string.vr_palette_multi_screen_applying
                        else R.string.vr_palette_multi_screen_updating,
                    ),
                    null,
                )
                main.removeCallbacks(multiScreenApplyTask)
                main.postDelayed(multiScreenApplyTask, MULTI_SCREEN_APPLY_DEBOUNCE_MS)
            }
        }
        if (res.multiScreenRearrangeRequested) {
            extraPlacementSync.onRearrange(
                store = prefsStore,
                resetNative = { r.resetAllExtraScreenPlacements() },
                sendArrange = { entries -> session?.sendScreenArrange(entries) == true },
            )
        }
        if (res.disconnectRequested) {
            disconnectFromPalette()
        }

        val editedNow = res.stereoChanged || res.screenChanged || res.environmentChanged ||
            res.handModeChanged || res.pictureChanged || res.depthAlignChanged || res.statsOverlayChanged ||
            res.ptWindowToggleChanged || res.ptWindowEditCommand != XrShared.PT_WIN_EDIT_CMD_NONE ||
            res.multiScreenChanged || res.extraScreenFpsChanged || res.multiScreenRearrangeRequested
        if (editedNow) {
            r.markPaletteEdited()
        }
        if (res.hapticKind > XrShared.PALETTE_HAPTIC_NONE) {
            r.triggerPaletteHaptic(res.hapticKind)
        }
        if (res.clickSound) {
            r.playClickSound()
        }
        res.toastMessage?.let { r.showNotice(it, null) }

        redrawPaletteOnWorker(r)

        val saveFlags = paletteSaveDebouncer.onFrameResult(
            p.isOpen,
            paletteDrained.clickState,
            res.saveGlobalSettings,
            false,
        )
        handleHostSaveDirectiveOnWorker(saveFlags, p)
    }

    private fun handleHostSaveDirectiveOnWorker(flags: Int, p: PaletteController) {
        val h = paletteHandler
        if ((flags and PaletteSaveDebouncer.FLAG_FLUSH_GLOBAL) != 0) {
            h?.removeCallbacks(paletteDebounceSaveTask)
            val snap = p.snapshotDreamaHostUiState()
            pendingHostUiSave.set(null)
            DreamaHostPaletteStore.save(prefsStore, snap)
        } else if (paletteSaveDebouncer.globalDirty) {
            pendingHostUiSave.set(p.snapshotDreamaHostUiState())
        }
        if ((flags and PaletteSaveDebouncer.FLAG_SCHEDULE_DEBOUNCE) != 0 && h != null) {
            h.removeCallbacks(paletteDebounceSaveTask)
            h.postDelayed(paletteDebounceSaveTask, PaletteSaveDebouncer.DEBOUNCE_MS)
        }
    }

    private fun flushDebouncedPaletteSaveOnWorker() {
        val p = palette ?: return
        val flags = paletteSaveDebouncer.onDebounceTimeout()
        handleHostSaveDirectiveOnWorker(flags, p)
    }

    private fun syncControllerLookOnWorker(r: XrRenderer) {
        val look = r.controllerLookState
        val p = palette
        if (look >= 0 && p != null) {
            p.syncControllerLook(
                (look and XrRenderer.CONTROLLER_LOOK_MODEL_ON) != 0,
                (look and XrRenderer.CONTROLLER_LOOK_HANDS) != 0,
            )
        }
    }

    private fun applyPaletteStereoOnWorker(r: XrRenderer) {
        val p = palette ?: return
        val params = p.computeStereoParams(paletteDepthModelName)
        stereoLiveUi = params.on
        r.setStereoSourceFormat(XrShared.STEREO_SRC_AUTO)
        r.setStereoStrength(params.on, params.separation, params.convergence, params.depthLocal)
    }

    private fun redrawPaletteOnWorker(r: XrRenderer) {
        val p = palette ?: return
        val pr = paletteRenderer ?: return
        val mask = p.nativeRowMask()
        if (mask != lastPaletteRowMask) {
            lastPaletteRowMask = mask
            r.setPaletteRowMask(mask)
        }
        val sheet = pr.drawIfChanged(p)
        if (sheet != null) {
            r.postPalette(sheet)
        }
    }

    private fun redrawSessionStripOnWorker(r: XrRenderer) {
        val strip = sessionStrip ?: return
        val sub = stripTelemetrySub.ifBlank { getString(R.string.vr_host_strip_connecting) }
        val buf = strip.drawIfChanged(
            macName = hostName,
            subtitle = sub,
            quality = stripTelemetryQuality,
            hotDisconnect = stripHotDisconnectWorker,
            dimFallback = stripDimFallbackWorker,
        )
        if (buf != null) {
            r.postDock(buf, false)
        }
    }

    private fun redrawMoveBarOnWorker(r: XrRenderer) {
        val bar = moveBarRenderer ?: return
        val screenIdx = pendingBarScreen
        val state = pendingBarState
        val label = if (screenIdx <= 0) {
            getString(R.string.vr_host_move_bar_primary)
        } else {
            getString(R.string.vr_host_move_bar_extra_fmt, screenIdx + 1)
        }
        val buf = bar.drawIfChanged(label, state)
        if (buf != null) {
            r.postHostMoveBar(buf)
        }
    }

    /** Computes compact live telemetry for both the session strip and Tab 3, posting to the palette worker. */
    private fun pushHostTelemetryToPalette() {
        if (paletteWorkerClosed || destroyed) return
        val st = stream
        val stats = session?.stats?.value
        val core = depthCore
        val latencyMs = stats?.captureToCompleteMs ?: stats?.rttMs
        val lossPct = stats?.videoLossPercent ?: 0.0
        val quality = HostSessionStrip.classifyQuality(
            connected = connected,
            reconnecting = reconnectingUi,
            latencyMs = latencyMs,
            lossPct = lossPct,
        )
        val summary = when {
            reconnectingUi || !connected -> getString(R.string.vr_host_strip_reconnecting)
            stats != null -> {
                val parts = ArrayList<String>(4)
                if (st != null && st.height > 0) {
                    parts.add("${st.height}p")
                }
                val fpsVal = if (lastDecodedFps >= 1.0) lastDecodedFps else stats.videoFps
                if (fpsVal >= 1.0) {
                    parts.add("${fpsVal.roundToInt()} fps")
                }
                if (latencyMs != null && latencyMs.isFinite() && latencyMs >= 0.0) {
                    parts.add(String.format(Locale.US, "%.0f ms", latencyMs))
                }
                if (lossPct >= 0.1) {
                    parts.add(String.format(Locale.US, "丢包 %.1f%%", lossPct))
                }
                if (parts.isEmpty()) getString(R.string.vr_host_strip_connecting)
                else parts.joinToString(" · ")
            }
            else -> getString(R.string.vr_host_strip_connecting)
        }
        val macDepthConfigured = settings.depthSource == DreamaDepthSource.MAC && st?.hasDepth == true
        val depthStatus = resolveHostDepthSourceStatus(
            stereoLive = stereoLiveUi,
            depthModelUnavailable = depthModelUnavailableUi,
            macDepthConfigured = macDepthConfigured,
            coreSource = core?.source,
            coreShown = core?.shown,
        )
        val depthDetail = if (depthStatus == HostDepthSourceStatus.MAC && stats != null && stats.depthFps >= 1.0) {
            "${stats.depthFps.roundToInt()} fps"
        } else {
            ""
        }
        postToPaletteWorker {
            stripTelemetrySub = summary
            stripTelemetryQuality = quality
            val p = palette
            val r = renderer
            if (p != null) {
                p.updateHostTelemetry(depthStatus, depthDetail, summary, quality)
                if (r != null) {
                    redrawPaletteOnWorker(r)
                    redrawSessionStripOnWorker(r)
                }
            }
        }
    }

    private fun disconnectFromPalette() {
        if (!disconnectTriggered.compareAndSet(false, true)) return
        LimeLog.info("$TAG disconnect requested from VR palette")
        main.post {
            if (!destroyed) {
                finish()
            }
        }
    }

    private fun stopPaletteWorker() {
        paletteWorkerClosed = true
        val h: Handler?
        val t: HandlerThread?
        synchronized(lock) {
            h = paletteHandler
            t = paletteThread
            paletteHandler = null
            paletteThread = null
        }
        if (h != null && t != null) {
            h.removeCallbacksAndMessages(null)
            val posted = h.post {
                // M1: Flush pendingHostUiSave on the worker after any in-flight drain completes
                // so the very last palette edit is never lost before the looper exits.
                pendingHostUiSave.getAndSet(null)?.let { DreamaHostPaletteStore.save(prefsStore, it) }
                paletteRenderer?.release()
                paletteRenderer = null
                sessionStrip?.release()
                sessionStrip = null
                moveBarRenderer?.release()
                moveBarRenderer = null
                palette = null
                t.quitSafely()
            }
            if (posted) {
                try {
                    t.join(500)
                } catch (_: InterruptedException) {
                    Thread.currentThread().interrupt()
                }
            } else {
                t.quitSafely()
                pendingHostUiSave.getAndSet(null)?.let { DreamaHostPaletteStore.save(prefsStore, it) }
            }
        } else {
            pendingHostUiSave.getAndSet(null)?.let { DreamaHostPaletteStore.save(prefsStore, it) }
        }
    }

    private fun buildPaletteStrings(): PaletteStrings = PaletteStrings(
        tab3d = getString(R.string.vr_palette_tab_3d),
        tabScreen = getString(R.string.vr_palette_tab_screen),
        row3dStrength = getString(R.string.vr_palette_row_strength),
        row3dLayer = getString(R.string.vr_palette_row_layer),
        strengthOff = getString(R.string.settings_depth_off),
        strengthSoft = getString(R.string.settings_depth_soft),
        strengthStandard = getString(R.string.settings_depth_standard),
        strengthStrong = getString(R.string.settings_depth_strong),
        layerOff = getString(R.string.vr_palette_layer_off),
        layerShallow = getString(R.string.vr_palette_layer_shallow),
        layerMedium = getString(R.string.vr_palette_layer_medium),
        layerDeep = getString(R.string.vr_palette_layer_deep),
        rowScreenSize = getString(R.string.vr_palette_row_size),
        rowScreenDist = getString(R.string.vr_palette_row_dist),
        rowScreenCurve = getString(R.string.vr_palette_row_curve),
        rowScreenEnv = getString(R.string.vr_palette_row_env),
        sizeSmall = getString(R.string.vr_screen_preset_small),
        sizeMedium = getString(R.string.vr_screen_preset_medium),
        sizeLarge = getString(R.string.vr_screen_preset_large),
        sizeGiant = getString(R.string.vr_screen_preset_giant),
        screenGiant = getString(R.string.vr_palette_screen_giant),
        curveFlat = getString(R.string.settings_curved_flat_label),
        curveDisabledInRoom = getString(R.string.vr_curve_disabled_in_room),
        curveUnsupportedHeadset = getString(R.string.vr_curve_unsupported_headset),
        screenSizeDisabledInRoom = getString(R.string.vr_screen_size_disabled_in_room),
        screenDistDisabledInRoom = getString(R.string.vr_screen_dist_disabled_in_room),
        envPassthrough = getString(R.string.vr_palette_env_passthrough),
        envDim = getString(R.string.vr_palette_env_dim),
        envTheater = getString(R.string.vr_palette_env_theater),
        envVoid = getString(R.string.vr_palette_env_void),
        screenMoreHandMode = getString(R.string.vr_palette_screen_more_hand_mode),
        rowHandMode = getString(R.string.vr_palette_row_hand_mode),
        handModeHint = getString(R.string.vr_palette_hand_mode_hint),
        handModeModelOffHint = getString(R.string.vr_palette_hand_mode_model_off_hint),
        rowPtWindow = getString(R.string.vr_palette_row_pt_window),
        ptWindowMark = getString(R.string.vr_palette_pt_window_mark),
        ptWindowRemark = getString(R.string.vr_palette_pt_window_remark),
        ptWindowDone = getString(R.string.vr_palette_pt_window_done),
        ptWindowHint = getString(R.string.vr_palette_pt_window_hint),
        ptWindowEditingHint = getString(R.string.vr_palette_pt_window_editing_hint),
        ptWindowFirstToast = getString(R.string.vr_palette_pt_window_first_toast),
        ptWindowEditToast = getString(R.string.vr_palette_pt_window_edit_toast),
        danmakuBack = getString(R.string.vr_palette_danmaku_back),
        toggleOn = getString(R.string.vr_palette_toggle_on),
        toggleOff = getString(R.string.vr_palette_toggle_off),
        depthModelUnavailableReason = getString(R.string.vr_depth_unavailable_reason),
    )

    private fun buildHostPaletteStrings(): DreamaHostPaletteStrings = DreamaHostPaletteStrings(
        tabPicture = getString(R.string.vr_palette_tab_picture),
        tabStream = getString(R.string.vr_palette_tab_stream),
        row3dConvergence = getString(R.string.vr_palette_row_convergence),
        row3dDepthSource = getString(R.string.vr_palette_row_depth_source),
        rowRoomStyle = getString(R.string.vr_palette_row_room_style),
        roomHomeTheater = getString(R.string.vr_palette_room_home_theater),
        roomGrandCinema = getString(R.string.vr_palette_room_grand_cinema),
        roomSynthwave = getString(R.string.vr_palette_room_synthwave),
        hostScreenGestureHint = getString(R.string.vr_palette_host_gesture_hint),
        rowBrightness = getString(R.string.vr_palette_row_brightness),
        rowContrast = getString(R.string.vr_palette_row_contrast),
        rowGamma = getString(R.string.vr_palette_row_gamma),
        rowSaturation = getString(R.string.vr_palette_row_saturation),
        pictureDefault = getString(R.string.vr_palette_picture_default),
        rowDepthAlign = getString(R.string.vr_palette_row_depth_align),
        alignExact = getString(R.string.vr_palette_align_exact),
        alignLowLatency = getString(R.string.vr_palette_align_low_latency),
        rowStatsOverlay = getString(R.string.vr_palette_row_stats_overlay),
        rowConnection = getString(R.string.vr_palette_row_connection),
        actionDisconnect = getString(R.string.vr_palette_action_disconnect),
        actionDisconnectSub = getString(R.string.vr_palette_action_disconnect_sub),
        depthSrcMac = getString(R.string.vr_palette_depth_src_mac),
        depthSrcWaitingMac = getString(R.string.vr_palette_depth_src_waiting_mac),
        depthSrcCrossfade = getString(R.string.vr_palette_depth_src_crossfade),
        depthSrcDevice = getString(R.string.vr_palette_depth_src_device),
        depthSrcLoading = getString(R.string.vr_palette_depth_src_loading),
        depthSrcOff = getString(R.string.vr_palette_depth_src_off),
        rowMultiScreen = getString(R.string.vr_palette_row_multi_screen),
        rowExtraScreenFps = getString(R.string.vr_palette_row_extra_screen_fps),
        multiScreenCountFmt = getString(R.string.vr_palette_multi_screen_count_fmt),
        multiScreenFps30 = getString(R.string.vr_palette_multi_screen_fps_30),
        multiScreenFps60 = getString(R.string.vr_palette_multi_screen_fps_60),
        multiScreenApplying = getString(R.string.vr_palette_multi_screen_applying),
        multiScreenUpdating = getString(R.string.vr_palette_multi_screen_updating),
        multiScreenSoftHint = getString(R.string.vr_palette_multi_screen_soft_hint),
        multiScreenLimitHintFmt = getString(R.string.vr_palette_multi_screen_limit_hint_fmt),
        multiScreenUnsupportedMac = getString(R.string.vr_palette_multi_screen_unsupported_mac),
        multiScreenDisabledOnMac = getString(R.string.vr_palette_multi_screen_disabled_on_mac),
        multiScreenVirtualUnavailable = getString(R.string.vr_palette_multi_screen_virtual_unavailable),
        multiScreenHeadsetLimit = getString(R.string.vr_palette_multi_screen_headset_limit),
        multiScreenRearrange = getString(R.string.vr_palette_multi_screen_rearrange),
        multiScreenRearrangeConfirm = getString(R.string.vr_palette_multi_screen_rearrange_confirm),
        multiScreenRearrangeCancel = getString(R.string.vr_palette_multi_screen_rearrange_cancel),
        multiScreenRearrangedToast = getString(R.string.vr_palette_multi_screen_rearranged_toast),
    )

    // ---- renderer session ----

    override fun onVrUnavailable(failure: XrStartFailure) {
        LimeLog.warning("$TAG VR unavailable: $failure")
        val msg = if (failure.isSessionBusy) R.string.vr_fail_session_busy else R.string.player_vr_unavailable
        main.post {
            Toast.makeText(this, getString(msg), Toast.LENGTH_LONG).show()
            finish()
        }
    }

    override fun onVrSessionEnded(reason: String) {
        LimeLog.info("$TAG VR session ended: $reason")
        main.post { finish() }
    }

    override fun onVrRoomFallbackToDim() {
        roomFallbackToDimUi = true
        roomFallbackResidentEnvIdUi = -1
        val r = renderer
        postToPaletteWorker {
            val p = palette ?: return@postToPaletteWorker
            p.applyFallbackEnvironment(PaletteEnvironment.DIM)
            if (r != null) {
                redrawPaletteOnWorker(r)
            }
        }
    }

    override fun onVrPassthroughWindowChanged(
        enabled: Boolean,
        hasRegion: Boolean,
        editing: Boolean,
        cx: Float,
        cy: Float,
        cz: Float,
        width: Float,
        depth: Float,
        boxHeight: Float,
        yawRad: Float,
        frameKind: Int,
        dirty: Boolean,
        commitToast: Boolean,
    ) {
        if (commitToast) {
            renderer?.showNotice(getString(R.string.vr_palette_pt_window_committed_toast), null)
        }
        val refFrame = if (frameKind == XrShared.PT_WIN_FRAME_STAGE) {
            PassthroughWindowConfig.FRAME_STAGE
        } else {
            PassthroughWindowConfig.FRAME_LOCAL
        }
        postToPaletteWorker {
            val cfg = PassthroughWindowConfig(
                enabled = enabled,
                hasRegion = hasRegion,
                centerX = cx,
                centerY = cy,
                centerZ = cz,
                width = width,
                depth = depth,
                boxHeight = boxHeight,
                yawRad = yawRad,
                referenceFrame = refFrame,
            )
            if (dirty) {
                DreamaHostPaletteStore.savePassthroughWindow(prefsStore, cfg)
            }
            val p = palette ?: return@postToPaletteWorker
            p.syncPassthroughWindow(enabled, hasRegion, editing)
            val r = renderer
            if (r != null) {
                redrawPaletteOnWorker(r)
            }
        }
    }

    override fun onVrRoomFallbackToResident(residentCell: Int) {
        val envId = com.limelight.binding.video.EnvironmentIds.idForCell(residentCell)
        roomFallbackToDimUi = false
        roomFallbackResidentEnvIdUi = envId
        val r = renderer
        postToPaletteWorker {
            val p = palette ?: return@postToPaletteWorker
            p.applyFallbackRoom(envId)
            if (r != null) {
                redrawPaletteOnWorker(r)
            }
        }
    }

    override fun onVrExtraScreenPlacementsDirty(
        rawEntries: FloatArray,
        count: Int,
        activeScreenCount: Int,
    ) {
        val parsed = DreamaHostPaletteStore.parseNativeExtraScreenPlacements(rawEntries, count)
        val plan = extraPlacementSync.onNativePlacementsDirty(
            parsed = parsed,
            activeScreenCount = activeScreenCount,
            fallbackScreenCount = desiredMultiScreenCount,
        )
        if (plan.shouldResetMacArrange) {
            extraPlacementSync.sendAutoResetIfNeeded { entries ->
                session?.sendScreenArrange(entries) == true
            }
        }
        postToPaletteWorker {
            val totalStored = extraPlacementSync.persistDirtySnapshot(prefsStore, parsed, plan)
                ?: return@postToPaletteWorker
            val p = palette ?: return@postToPaletteWorker
            p.syncHostMultiScreenPlacedCount(totalStored)
            val r = renderer
            if (r != null) {
                redrawPaletteOnWorker(r)
            }
        }
    }

    override fun onVrScreenDirectionsDirty(rawDirections: FloatArray, count: Int) {
        if (!extraPlacementSync.hasPlacedExtraScreens) {
            return
        }
        val stride = XrShared.SCREEN_DIR_FLOATS
        val limit = minOf(count, rawDirections.size / stride)
        if (limit <= 0) return
        val entries = ArrayList<ScreenArrangeEntry>(limit)
        for (i in 0 until limit) {
            val base = i * stride
            val idx = rawDirections[base].roundToInt()
            if (idx !in 1..DreamaProtocol.MAX_EXTRA_SCREENS_WIRE) continue
            val az = rawDirections[base + 1].roundToInt().coerceIn(Short.MIN_VALUE.toInt(), Short.MAX_VALUE.toInt())
            val el = rawDirections[base + 2].roundToInt().coerceIn(Short.MIN_VALUE.toInt(), Short.MAX_VALUE.toInt())
            entries.add(ScreenArrangeEntry(idx, az, el))
        }
        extraPlacementSync.onScreenDirectionsDirty(entries) { list ->
            session?.sendScreenArrange(list) == true
        }
    }

    override fun onVrHostMoveBarChanged(screenIndex: Int, barState: Int) {
        pendingBarScreen = screenIndex
        pendingBarState = barState
        val h = paletteHandler ?: return
        if (!paletteWorkerClosed && !destroyed) {
            h.removeCallbacks(moveBarRedrawTask)
            h.post(moveBarRedrawTask)
        }
    }

    // ---- lifecycle ----

    override fun onStop() {
        super.onStop()
        val r = synchronized(lock) { renderer }
        // Before the first focus a boundary prompt can stop us without the user having left.
        if (r != null && r.hasBeenFocused()) finish()
    }

    override fun onDestroy() {
        super.onDestroy()
        if (!this::endpoint.isInitialized) return
        LibraryScanner.releasePlaybackHold(playbackToken)
        main.removeCallbacksAndMessages(null)
        pendingHostUiSave.getAndSet(null)?.let { DreamaHostPaletteStore.save(prefsStore, it) }
        val r: XrRenderer?
        val d: HostVideoDecoder?
        val a: HostAudioPlayer?
        synchronized(lock) {
            destroyed = true
            r = renderer
            d = decoder
            a = audio
            renderer = null
            decoder = null
            audio = null
        }
        stopPaletteWorker()
        input.releaseAll()
        input.enabled = false
        session?.stop()
        session = null
        scope.cancel()
        // The decoders let go of the renderer's surfaces before the renderer frees them.
        // Also drains pendingReleaseDecoders so a drop racing onDestroy never leaks a codec (LOW 8).
        extraCleanupExecutor.shutdown()
        synchronized(extraScreensSetupLock) {
            releaseAllExtraDecodersLocked()
        }
        d?.release()
        a?.release()
        if (r != null) {
            r.prepareForStop()
            r.cleanup()
        }
        XrLeakDiagnostics.onOtherXrPlayerDestroyed("DreamaHostPlayerActivity", this)
    }

}
