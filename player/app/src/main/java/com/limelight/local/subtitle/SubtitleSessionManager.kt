package com.limelight.local.subtitle

import android.net.Uri
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import androidx.media3.common.text.CueGroup
import com.limelight.LimeLog
import com.limelight.binding.video.XrRenderer
import com.limelight.local.CancelTokenManagedStream
import com.limelight.local.DiagnosticLogSanitizer
import com.limelight.local.GlobalPaletteSettings
import com.limelight.local.LocalSidecarEntry
import com.limelight.local.LocalSidecarResolver
import com.limelight.local.SidecarCancelToken
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.job
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.ByteArrayOutputStream
import java.io.Closeable
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.util.Locale
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.atomic.AtomicReference
import kotlin.coroutines.AbstractCoroutineContextElement
import kotlin.coroutines.CoroutineContext

/** Opens a non-plugin local or WebDAV sidecar subtitle stream (implemented in audited host layer). */
fun interface SidecarSubtitleStreamOpener {
    fun open(videoUri: Uri?, subtitleUrl: String, headers: Map<String, String>): InputStream?
}

/**
 * Optional cancel-aware extension of [SidecarSubtitleStreamOpener] so blocked HTTP connect /
 * response-header / body reads disconnect immediately on cancellation or deadline expiry (T1).
 */
fun interface CancelableSidecarSubtitleStreamOpener : SidecarSubtitleStreamOpener {
    fun openCancelable(
        videoUri: Uri?,
        subtitleUrl: String,
        headers: Map<String, String>,
        cancelToken: SidecarCancelToken,
    ): InputStream?

    override fun open(videoUri: Uri?, subtitleUrl: String, headers: Map<String, String>): InputStream? =
        openCancelable(videoUri, subtitleUrl, headers, SidecarCancelToken())
}

/** Propagates the active [SidecarCancelToken] across `suspend () -> ByteArray` loaders (T1). */
class SidecarCancelElement(val token: SidecarCancelToken) : AbstractCoroutineContextElement(Key) {
    companion object Key : CoroutineContext.Key<SidecarCancelElement>
}

/** Raised when a per-candidate connect/header deadline or total body read deadline expires (T1). */
class SidecarDeadlineException(
    val phase: String,
    val deadlineMs: Long,
) : IOException("Sidecar $phase exceeded deadline (${deadlineMs}ms)")

/** Discovers sibling subtitle files for a `file://`, MediaStore `content://` or `smb://` video URI (S10). */
fun interface LocalSidecarSubtitleDiscoverer {
    fun discover(videoUri: Uri): List<LocalSidecarEntry>
}

/**
 * Dedicated off-render-thread coordinator for G3 VR static subtitle rendering:
 * - Owns [SubtitleTimelineController] & [SubtitleRasterizer] exclusively on `HandlerThread("depth3d-subtitle")`.
 * - Performs all external subtitle downloads (plugin `PlaybackInfo.subtitles` via policy-enforced
 *   loaders AND local/WebDAV sidecar `.srt`/`.ass`/`.vtt`) on a cancellable coroutine scope with
 *   explicit per-probe / per-fetch total deadlines (S5), completely decoupled from ExoPlayer.
 * - Cancels in-flight probes/fetches immediately on item switch, track switch, GL unavailability,
 *   or close, and reuses WebDAV probe bytes on first load without a second HTTP GET (S5).
 * - Automatically re-fetches an active `EXTERNAL_FAILED` track when stream refresh delivers fresh
 *   signed URLs via `bindPluginExternalSubtitles(..., preserveCache = true)` (S1).
 * - Stops rasterising & fetching immediately if native subtitle swapchain allocation fails (S8).
 */
class SubtitleSessionManager @JvmOverloads constructor(
    private val sidecarOpener: SidecarSubtitleStreamOpener,
    private val onExternalTracksDiscovered: (List<ExternalSubtitleDescriptor>) -> Unit,
    private val onExternalLoadFailedChanged: (trackId: String?, failed: Boolean) -> Unit,
    private val localDiscoverer: LocalSidecarSubtitleDiscoverer = LocalSidecarSubtitleDiscoverer { uri ->
        if (uri.scheme.equals("file", ignoreCase = true)) {
            uri.path?.let { LocalSidecarResolver.discoverSubtitlesInDirectory(File(it)) }.orEmpty()
        } else {
            emptyList()
        }
    },
    private val ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
    private val probeConnectDeadlineMs: Long = DEFAULT_PROBE_CONNECT_DEADLINE_MS,
    private val bodyReadDeadlineMs: Long = DEFAULT_BODY_READ_DEADLINE_MS,
) : SubtitlePlaybackSink, Closeable {

    private val thread = HandlerThread("depth3d-subtitle").apply { start() }
    private val handler = Handler(thread.looper)
    private val ioScope = CoroutineScope(SupervisorJob() + ioDispatcher)
    private val ioJobLock = Any()
    private var activeProbeJob: Job? = null
    private var activeProbeToken: SidecarCancelToken? = null
    private var activeFetchJob: Job? = null
    private var activeFetchToken: SidecarCancelToken? = null

    private val closed = AtomicBoolean(false)
    private val glUnavailable = AtomicBoolean(false)
    private val itemGen = AtomicLong(0L)

    private var rasterizer: SubtitleRasterizer? = null
    private var lastContentHeightFrac: Float = 0.38f
    private val controller = SubtitleTimelineController { SystemClock.elapsedRealtime() }

    private val externalSpecs = LinkedHashMap<String, ExternalSubtitleSpec>()
    private val parsedCache = HashMap<String, List<SubtitleCue>>()

    @Volatile private var rendererRef: XrRenderer? = null
    private var tickScheduled = false
    private val tickTask = Runnable {
        tickScheduled = false
        if (!closed.get() && !glUnavailable.get()) {
            evaluateAndPushOnWorker(forceUpload = false)
            scheduleTickIfNeeded()
        }
    }

    internal fun currentRendererForTest(): XrRenderer? = rendererRef

    fun attachRenderer(renderer: XrRenderer?) {
        if (closed.get()) {
            rendererRef = null
            return
        }
        rendererRef = renderer
        post {
            if (renderer != null && !closed.get() && !glUnavailable.get()) {
                evaluateAndPushOnWorker(forceUpload = true)
                scheduleTickIfNeeded()
            }
        }
    }

    /**
     * Permanently stops subtitle rasterising, uploading, and external fetching for this session
     * when native subtitle swapchain/flip-buffer allocation fails (S8).
     */
    fun markGlUnavailable() {
        if (!glUnavailable.compareAndSet(false, true)) return
        LimeLog.warning("depth3d: subtitle GL unavailable; stopping subtitle rasterization")
        cancelAllIoJobs()
        post {
            handler.removeCallbacks(tickTask)
            tickScheduled = false
            controller.selectOff()
            onExternalLoadFailedChanged(null, false)
            val xr = rendererRef
            if (xr != null) {
                val s = controller.settings
                xr.setSubtitleState(
                    false, 0, s.posDeg, s.curvatureMode.nativeCode, s.customCurvaturePct.toFloat(),
                    s.floatAuto, s.floatAutoOffsetSteps, s.floatFixedSteps, false,
                    s.position.nativeCode, false, lastContentHeightFrac, 0.0f, false,
                )
            }
        }
    }

    /**
     * Binds plugin-declared external subtitles (`PlaybackInfo.subtitles`).
     * On stream refresh (`preserveCache = true`), keeps already-parsed cues for unchanged track IDs
     * AND automatically re-fetches an active `EXTERNAL_FAILED` track using the refreshed URLs (S1).
     */
    fun bindPluginExternalSubtitles(specs: List<ExternalSubtitleSpec>, preserveCache: Boolean) {
        if (!preserveCache) {
            cancelAllIoJobs()
        }
        val gen = if (preserveCache) itemGen.get() else itemGen.incrementAndGet()
        LimeLog.info("depth3d: subtitle bind plugin count=${specs.size} preserveCache=$preserveCache")
        post {
            if (closed.get() || itemGen.get() != gen) return@post
            externalSpecs.clear()
            if (!preserveCache) {
                parsedCache.clear()
            }
            val descriptors = ArrayList<ExternalSubtitleDescriptor>(specs.size)
            for (s in specs) {
                externalSpecs[s.id] = s
                descriptors.add(ExternalSubtitleDescriptor(s.id, s.label, s.language, s.isDefault, s.origin))
            }
            onExternalTracksDiscovered(descriptors)

            // S1: if the active external track previously failed (e.g. expired URL), re-fetch with new URLs
            if (preserveCache && !glUnavailable.get() && controller.isExternalTrackFailed) {
                val failedId = controller.activeTrackId
                val refreshedSpec = failedId?.let { externalSpecs[it] }
                if (refreshedSpec != null) {
                    LimeLog.info(
                        "depth3d: subtitle auto-retrying failed track after refresh " +
                            "tag=${DiagnosticLogSanitizer.trackLogTag(failedId)} format=${refreshedSpec.formatHint ?: "auto"}",
                    )
                    parsedCache.remove(failedId)
                    startExternalFetchOnWorker(refreshedSpec)
                }
            }
        }
    }

    /**
     * Probes local (`file://` or MediaStore `content://`) or WebDAV sibling subtitle files (S5/S10/T1).
     * Per-candidate connect/header deadline is separate from body download deadline (10 MB + time cap),
     * partial results are preserved if a later candidate times out, and all timeouts are logged.
     */
    fun probeNonPluginSidecars(videoUri: Uri?, httpHeaders: Map<String, String>) {
        cancelAllIoJobs()
        val gen = itemGen.incrementAndGet()
        post {
            externalSpecs.clear()
            parsedCache.clear()
            onExternalTracksDiscovered(emptyList())
        }
        if (videoUri == null || glUnavailable.get()) return
        val headersCopy = HashMap(httpHeaders)
        val startNs = System.nanoTime()
        val probeRootToken = SidecarCancelToken()
        val job = ioScope.launch {
            try {
                val discovered = discoverNonPluginSidecarsSuspend(videoUri, headersCopy, probeRootToken)
                if (closed.get() || glUnavailable.get() || itemGen.get() != gen) return@launch
                val elapsed = ((System.nanoTime() - startNs) / 1_000_000L).coerceAtLeast(0L)
                LimeLog.info(
                    "depth3d: subtitle probe non-plugin scheme=${videoUri.scheme ?: "none"} " +
                        "found=${discovered.size} ms=$elapsed",
                )
                post {
                    if (closed.get() || glUnavailable.get() || itemGen.get() != gen) return@post
                    externalSpecs.clear()
                    val descriptors = ArrayList<ExternalSubtitleDescriptor>(discovered.size)
                    for (s in discovered) {
                        externalSpecs[s.id] = s
                        descriptors.add(ExternalSubtitleDescriptor(s.id, s.label, s.language, s.isDefault, s.origin))
                    }
                    onExternalTracksDiscovered(descriptors)
                }
            } catch (ce: CancellationException) {
                throw ce
            } catch (e: Throwable) {
                val elapsed = ((System.nanoTime() - startNs) / 1_000_000L).coerceAtLeast(0L)
                LimeLog.warning(
                    "depth3d: subtitle probe failed scheme=${videoUri.scheme ?: "none"} " +
                        "error=${e.javaClass.simpleName} msg=${DiagnosticLogSanitizer.sanitizeMessageHead(e.message)} ms=$elapsed",
                )
            }
        }
        setActiveProbeJob(job, probeRootToken)
    }

    /** Forces the current visible subtitle cue (if any) to re-rasterize and upload (e.g. after swapchain reclaim). */
    fun forceReuploadCurrentCue() {
        post {
            if (closed.get() || glUnavailable.get()) return@post
            evaluateAndPushOnWorker(forceUpload = true)
        }
    }

    /** Activates OFF, an embedded ExoPlayer track, an unsupported track, or an external track. */
    fun selectTrack(trackId: String?, isExternal: Boolean, isUnsupported: Boolean) {
        // S5: immediately disconnect any in-flight external fetch for the previous track
        cancelActiveFetchJob()
        post {
            if (glUnavailable.get()) {
                controller.selectOff()
                onExternalLoadFailedChanged(null, false)
                return@post
            }
            LimeLog.info(
                "depth3d: subtitle select tag=${DiagnosticLogSanitizer.trackLogTag(trackId)} " +
                    "external=$isExternal unsupported=$isUnsupported",
            )
            if (trackId == null) {
                controller.selectOff()
                onExternalLoadFailedChanged(null, false)
                evaluateAndPushOnWorker(forceUpload = false)
                return@post
            }
            if (isUnsupported) {
                controller.selectUnsupported(trackId)
                onExternalLoadFailedChanged(null, false)
                evaluateAndPushOnWorker(forceUpload = false)
                return@post
            }
            if (!isExternal) {
                controller.selectEmbedded(trackId)
                onExternalLoadFailedChanged(null, false)
                evaluateAndPushOnWorker(forceUpload = false)
                scheduleTickIfNeeded()
                return@post
            }
            val spec = externalSpecs[trackId]
            if (spec == null) {
                val loadGen = controller.beginExternalLoad(trackId)
                controller.onExternalLoadFailed(loadGen, trackId)
                onExternalLoadFailedChanged(trackId, true)
                LimeLog.warning(
                    "depth3d: subtitle load failed tag=${DiagnosticLogSanitizer.trackLogTag(trackId)} error=MissingSpec",
                )
                evaluateAndPushOnWorker(forceUpload = false)
                return@post
            }
            val cached = parsedCache[trackId]
            if (cached != null) {
                val loadGen = controller.beginExternalLoad(trackId)
                controller.onExternalLoadSucceeded(loadGen, trackId, cached)
                onExternalLoadFailedChanged(trackId, false)
                LimeLog.info(
                    "depth3d: subtitle load cache-hit tag=${DiagnosticLogSanitizer.trackLogTag(trackId)} " +
                        "format=${spec.formatHint ?: "auto"} cues=${cached.size}",
                )
                evaluateAndPushOnWorker(forceUpload = false)
                scheduleTickIfNeeded()
                return@post
            }
            startExternalFetchOnWorker(spec)
        }
    }

    /** Retries loading the currently selected external subtitle track after a failure. */
    fun retryActiveExternalTrack() {
        if (glUnavailable.get()) return
        cancelActiveFetchJob()
        post {
            if (glUnavailable.get()) return@post
            val id = controller.activeTrackId ?: return@post
            val spec = externalSpecs[id] ?: return@post
            parsedCache.remove(id)
            startExternalFetchOnWorker(spec)
        }
    }

    /**
     * Receives embedded text or bitmap cues from ExoPlayer `Player.Listener.onCues`.
     * T5: extracts lightweight metadata on the main thread WITHOUT copying bitmaps, then performs
     * software ARGB_8888 bitmap snapshotting exclusively on the subtitle worker thread.
     */
    fun onEmbeddedCues(cueGroup: CueGroup) {
        if (glUnavailable.get()) return
        val snap = SubtitleTextLayout.fromMedia3Cues(cueGroup.cues, copyBitmaps = false)
        post {
            if (glUnavailable.get()) return@post
            val workerSafe = snap.ensureWorkerSafeBitmaps()
            controller.onEmbeddedCues(workerSafe)
            evaluateAndPushOnWorker(forceUpload = false)
            scheduleTickIfNeeded()
        }
    }

    @JvmOverloads
    fun updateSettings(
        global: GlobalPaletteSettings,
        offsetMs: Long,
        screenFovDeg: Float,
        videoAspectRatio: Float = 16.0f / 9.0f,
        actualScreenFovDeg: Float = screenFovDeg,
        screenDistM: Float = 3.0f,
    ) {
        val settings = SubtitleSettings.fromGlobalPalette(global, offsetMs)
        post {
            controller.updateScreenContext(screenFovDeg, videoAspectRatio, actualScreenFovDeg, screenDistM)
            controller.updateSettings(settings)
            if (!glUnavailable.get()) {
                evaluateAndPushOnWorker(forceUpload = false)
                scheduleTickIfNeeded()
            }
        }
    }

    override fun onNewItemLoading() {
        cancelAllIoJobs()
        itemGen.incrementAndGet()
        post {
            externalSpecs.clear()
            parsedCache.clear()
            controller.onNewItemLoading()
            onExternalLoadFailedChanged(null, false)
            evaluateAndPushOnWorker(forceUpload = false)
        }
    }

    override fun onPluginRefreshStarted() {
        post {
            controller.onPluginRefreshStarted()
            evaluateAndPushOnWorker(forceUpload = false)
        }
    }

    override fun onPlayerReady(resolvedStartMs: Long, actuallyPlaying: Boolean, playbackSpeed: Float) {
        post {
            controller.onPlayerReady(resolvedStartMs, actuallyPlaying, playbackSpeed)
            if (!glUnavailable.get()) {
                evaluateAndPushOnWorker(forceUpload = false)
                scheduleTickIfNeeded()
            }
        }
    }

    override fun onPlaybackUpdate(
        mediaTimeMs: Long,
        actuallyPlaying: Boolean,
        buffering: Boolean,
        playbackSpeed: Float,
    ) {
        post {
            controller.onPlaybackUpdate(mediaTimeMs, actuallyPlaying, buffering, playbackSpeed)
            if (!glUnavailable.get()) {
                evaluateAndPushOnWorker(forceUpload = false)
                scheduleTickIfNeeded()
            }
        }
    }

    override fun onUserSeek(targetMs: Long) {
        post {
            controller.onUserSeek(targetMs)
            if (!glUnavailable.get()) {
                evaluateAndPushOnWorker(forceUpload = false)
                scheduleTickIfNeeded()
            }
        }
    }

    override fun onScrubbing(scrubbing: Boolean) {
        post {
            controller.onScrubbing(scrubbing)
            if (!glUnavailable.get()) {
                evaluateAndPushOnWorker(forceUpload = false)
            }
        }
    }

    private fun startExternalFetchOnWorker(spec: ExternalSubtitleSpec) {
        if (glUnavailable.get()) return
        cancelActiveFetchJob()
        val loadGen = controller.beginExternalLoad(spec.id)
        val curItemGen = itemGen.get()
        onExternalLoadFailedChanged(spec.id, false)
        evaluateAndPushOnWorker(forceUpload = false)

        val startNs = System.nanoTime()
        val trackTag = DiagnosticLogSanitizer.trackLogTag(spec.id)
        val fmtTag = spec.formatHint ?: "auto"
        val cancelToken = SidecarCancelToken()
        val job = ioScope.launch {
            if (closed.get() || glUnavailable.get() || itemGen.get() != curItemGen) return@launch
            try {
                val bytes = runInterruptibleWithDeadline(bodyReadDeadlineMs, "fetch", cancelToken) {
                    spec.loader()
                }
                ensureActive()
                if (closed.get() || glUnavailable.get() || itemGen.get() != curItemGen) return@launch
                val cues = SubtitleParsers.parse(bytes, spec.formatHint, spec.fileNameHint)
                val elapsed = ((System.nanoTime() - startNs) / 1_000_000L).coerceAtLeast(0L)
                LimeLog.info(
                    "depth3d: subtitle load ok tag=$trackTag format=$fmtTag " +
                        "cues=${cues.size} bytes=${bytes.size} ms=$elapsed",
                )
                post {
                    if (closed.get() || glUnavailable.get() || itemGen.get() != curItemGen) return@post
                    parsedCache[spec.id] = cues
                    if (controller.onExternalLoadSucceeded(loadGen, spec.id, cues)) {
                        onExternalLoadFailedChanged(spec.id, false)
                        evaluateAndPushOnWorker(forceUpload = false)
                        scheduleTickIfNeeded()
                    }
                }
            } catch (ce: CancellationException) {
                cancelToken.cancel()
                if (ce is kotlinx.coroutines.TimeoutCancellationException) {
                    val elapsed = ((System.nanoTime() - startNs) / 1_000_000L).coerceAtLeast(0L)
                    LimeLog.warning(
                        "depth3d: subtitle load failed tag=$trackTag format=$fmtTag error=TimeoutCancellationException " +
                            "msg=deadline_${bodyReadDeadlineMs}ms ms=$elapsed",
                    )
                    post {
                        if (closed.get() || itemGen.get() != curItemGen) return@post
                        if (controller.onExternalLoadFailed(loadGen, spec.id)) {
                            onExternalLoadFailedChanged(spec.id, true)
                            evaluateAndPushOnWorker(forceUpload = false)
                        }
                    }
                } else {
                    throw ce
                }
            } catch (e: Throwable) {
                cancelToken.cancel()
                val elapsed = ((System.nanoTime() - startNs) / 1_000_000L).coerceAtLeast(0L)
                LimeLog.warning(
                    "depth3d: subtitle load failed tag=$trackTag format=$fmtTag error=${e.javaClass.simpleName} " +
                        "msg=${DiagnosticLogSanitizer.sanitizeMessageHead(e.message)} ms=$elapsed",
                )
                post {
                    if (closed.get() || itemGen.get() != curItemGen) return@post
                    if (controller.onExternalLoadFailed(loadGen, spec.id)) {
                        onExternalLoadFailedChanged(spec.id, true)
                        evaluateAndPushOnWorker(forceUpload = false)
                    }
                }
            }
        }
        setActiveFetchJob(job, cancelToken)
    }

    private fun evaluateAndPushOnWorker(forceUpload: Boolean) {
        val xr = rendererRef ?: return
        if (glUnavailable.get()) return
        val cmd = controller.evaluate(forceUpload = forceUpload)
        if (!cmd.stateChanged && !cmd.needsTextureUpload) return

        var reserveFrac = cmd.reserveHeightFrac
        if (cmd.visible && cmd.needsTextureUpload) {
            val r = rasterizer ?: SubtitleRasterizer().also { rasterizer = it }
            val buf = if (cmd.isBitmap && cmd.bitmaps.isNotEmpty()) {
                r.rasterizeBitmaps(
                    cmd.bitmaps,
                    cmd.settings,
                    cmd.videoAspectRatio,
                    cmd.actualScreenFovDeg,
                    controller.screenFovDeg,
                )
            } else {
                r.rasterizeText(
                    cmd.lines,
                    cmd.settings,
                    controller.screenFovDeg,
                    cmd.actualScreenFovDeg,
                    cmd.authoredTopAligned,
                )
            }
            lastContentHeightFrac = r.lastContentHeightFrac
            // T1/U4: Tall bitmap cues and 4+ line text cues promote to 3 lines and, if taller
            // than the 3-line slot, grow the sticky track reserve to max(3-line slot, cue height).
            if (cmd.trackActive && (cmd.isBitmap || cmd.lines.size >= 4)) {
                reserveFrac = controller.recordMeasuredCueHeight(lastContentHeightFrac)
            }
            xr.postSubtitle(buf, cmd.cueId)
        }
        val s = cmd.settings
        xr.setSubtitleState(
            cmd.visible,
            cmd.cueId,
            s.posDeg,
            s.curvatureMode.nativeCode,
            s.customCurvaturePct.toFloat(),
            s.floatAuto,
            s.floatAutoOffsetSteps,
            s.floatFixedSteps,
            cmd.animateDepth,
            s.position.nativeCode,
            cmd.trackActive,
            lastContentHeightFrac,
            reserveFrac,
            cmd.authoredTopAligned,
        )
    }

    private fun scheduleTickIfNeeded() {
        if (closed.get() || glUnavailable.get() || tickScheduled) return
        if (controller.needsPeriodicTick) {
            tickScheduled = true
            handler.postDelayed(tickTask, TICK_INTERVAL_MS)
        }
    }

    private suspend fun discoverNonPluginSidecarsSuspend(
        videoUri: Uri,
        reqHeaders: Map<String, String>,
        probeRootToken: SidecarCancelToken,
    ): List<ExternalSubtitleSpec> {
        val scheme = videoUri.scheme?.lowercase(Locale.US).orEmpty()
        val out = ArrayList<ExternalSubtitleSpec>()

        // A share is listed like a local folder: one listing, language-suffixed names included
        if (scheme == "file" || scheme == "content" || scheme == "smb") {
            val entries = localDiscoverer.discover(videoUri)
            for (entry in entries) {
                coroutineContextCheck()
                val label = if (!entry.languageSuffix.isNullOrBlank()) {
                    "${entry.languageSuffix} (${entry.extension.uppercase(Locale.US)})"
                } else {
                    entry.extension.uppercase(Locale.US)
                }
                out.add(
                    ExternalSubtitleSpec(
                        id = "sidecar|file=${entry.displayName}",
                        label = label,
                        language = entry.languageSuffix,
                        formatHint = entry.extension,
                        fileNameHint = entry.displayName,
                        isDefault = out.isEmpty(),
                        origin = SubtitleTrackOrigin.EXTERNAL_SIDECAR,
                        loader = {
                            val token = currentCoroutineContext()[SidecarCancelElement]?.token ?: SidecarCancelToken()
                            readStreamCapped(
                                openSidecarStream(videoUri, entry.uriString, emptyMap(), token),
                                token,
                                bodyReadDeadlineMs,
                            )
                        },
                    ),
                )
            }
            return out
        }

        if (scheme == "http" || scheme == "https") {
            val candidates = SubtitleParsers.sidecarCandidateUrlsFor(videoUri.toString())
            for ((ext, candidateUrl) in candidates) {
                coroutineContextCheck()
                val token = SidecarCancelToken()
                val childLink = Closeable { token.cancel() }
                probeRootToken.register(childLink)
                try {
                    // T1: connect + response headers get their own per-candidate deadline
                    val stream = runInterruptibleWithDeadline(probeConnectDeadlineMs, "connect", token) {
                        openSidecarStream(videoUri, candidateUrl, reqHeaders, token)
                    } ?: continue
                    // T1: body download gets its own total time + 10 MB byte cap
                    val initialBytes = runInterruptibleWithDeadline(bodyReadDeadlineMs, "body", token) {
                        readStreamCapped(stream, token, bodyReadDeadlineMs)
                    }
                    if (initialBytes.isNotEmpty()) {
                        // S5: reuse probe bytes on first load without a 2nd HTTP GET;
                        // clearing after first consumption ensures explicit Retry re-fetches cleanly.
                        val prefetched = AtomicReference<ByteArray?>(initialBytes)
                        val id = "sidecar|webdav=$ext"
                        val spec = ExternalSubtitleSpec(
                            id = id,
                            label = ext.uppercase(Locale.US),
                            language = null,
                            formatHint = ext,
                            fileNameHint = "subtitle.$ext",
                            isDefault = out.isEmpty(),
                            origin = SubtitleTrackOrigin.EXTERNAL_SIDECAR,
                            loader = {
                                val cached = prefetched.getAndSet(null)
                                if (cached != null) {
                                    cached
                                } else {
                                    val retryToken = currentCoroutineContext()[SidecarCancelElement]?.token
                                        ?: SidecarCancelToken()
                                    val retryStream = runInterruptibleWithDeadline(
                                        probeConnectDeadlineMs, "connect", retryToken,
                                    ) {
                                        openSidecarStream(videoUri, candidateUrl, reqHeaders, retryToken)
                                    }
                                    readStreamCapped(retryStream, retryToken, bodyReadDeadlineMs)
                                }
                            },
                        )
                        out.add(spec)
                    }
                } catch (ce: CancellationException) {
                    token.cancel()
                    throw ce
                } catch (de: SidecarDeadlineException) {
                    token.cancel()
                    // T1: log timeout explicitly and KEEP all already-found partial candidates!
                    LimeLog.warning(
                        "depth3d: subtitle probe timeout ext=$ext phase=${de.phase} deadlineMs=${de.deadlineMs}",
                    )
                } catch (_: Throwable) {
                    token.cancel()
                    // Missing sidecar (404 / refused) is normal and must NEVER disrupt playback
                } finally {
                    probeRootToken.unregister(childLink)
                }
            }
        }
        return out
    }

    private fun openSidecarStream(
        videoUri: Uri?,
        subtitleUrl: String,
        headers: Map<String, String>,
        cancelToken: SidecarCancelToken,
    ): InputStream? {
        if (cancelToken.isCancelled) {
            throw java.io.InterruptedIOException("Sidecar request cancelled")
        }
        val stream = if (sidecarOpener is CancelableSidecarSubtitleStreamOpener) {
            sidecarOpener.openCancelable(videoUri, subtitleUrl, headers, cancelToken)
        } else {
            sidecarOpener.open(videoUri, subtitleUrl, headers)
        }
        if (cancelToken.isCancelled) {
            if (stream != null) runCatching { stream.close() }
            throw java.io.InterruptedIOException("Sidecar request cancelled")
        }
        return stream
    }

    private suspend fun <T> runInterruptibleWithDeadline(
        deadlineMs: Long,
        phase: String,
        cancelToken: SidecarCancelToken,
        block: suspend () -> T,
    ): T {
        val timedOut = AtomicBoolean(false)
        val parentJob = currentCoroutineContext().job
        val parentHandle = parentJob.invokeOnCompletion { cancelToken.cancel() }
        val deadlineTimer = ioScope.launch(Dispatchers.Default) {
            delay(deadlineMs.coerceAtLeast(1L))
            timedOut.set(true)
            cancelToken.cancel()
        }
        try {
            val result = withContext(SidecarCancelElement(cancelToken)) {
                block()
            }
            // F6: cancel the timer before returning; a normal return is never treated as timed out!
            deadlineTimer.cancel()
            if (!parentJob.isActive) {
                throw CancellationException("Sidecar $phase cancelled")
            }
            return result
        } catch (ce: CancellationException) {
            deadlineTimer.cancel()
            cancelToken.cancel()
            if (timedOut.get() && parentJob.isActive) {
                throw SidecarDeadlineException(phase, deadlineMs)
            }
            throw ce
        } catch (t: Throwable) {
            deadlineTimer.cancel()
            if (timedOut.get() && parentJob.isActive) {
                throw SidecarDeadlineException(phase, deadlineMs)
            }
            if (!parentJob.isActive) {
                throw CancellationException("Sidecar $phase cancelled", t)
            }
            throw t
        } finally {
            deadlineTimer.cancel()
            parentHandle.dispose()
        }
    }

    private suspend fun coroutineContextCheck() {
        currentCoroutineContext().ensureActive()
    }

    private fun readStreamCapped(
        stream: InputStream?,
        cancelToken: SidecarCancelToken,
        deadlineMs: Long,
    ): ByteArray {
        if (stream == null) throw IOException("Subtitle stream unavailable")
        val deadlineNs = System.nanoTime() + deadlineMs.coerceAtLeast(1L) * 1_000_000L
        val registerStreamDirectly = stream !is CancelTokenManagedStream
        if (registerStreamDirectly) {
            cancelToken.register(stream)
        }
        try {
            stream.use { input ->
                val bos = ByteArrayOutputStream(8192)
                val buf = ByteArray(8192)
                var total = 0
                while (true) {
                    if (cancelToken.isCancelled) {
                        throw java.io.InterruptedIOException("Subtitle read cancelled")
                    }
                    if (System.nanoTime() > deadlineNs) {
                        cancelToken.cancel()
                        throw SidecarDeadlineException("body", deadlineMs)
                    }
                    val n = input.read(buf)
                    if (n <= 0) break
                    total += n
                    if (total > SubtitleParsers.MAX_SUBTITLE_BYTES) {
                        throw IOException("Subtitle exceeds max byte limit")
                    }
                    bos.write(buf, 0, n)
                }
                return bos.toByteArray()
            }
        } finally {
            if (registerStreamDirectly) {
                cancelToken.unregister(stream)
            }
        }
    }

    private fun setActiveProbeJob(job: Job, token: SidecarCancelToken) {
        val prevJob: Job?
        val prevToken: SidecarCancelToken?
        synchronized(ioJobLock) {
            prevJob = activeProbeJob
            prevToken = activeProbeToken
            activeProbeJob = job
            activeProbeToken = token
        }
        prevToken?.cancel()
        prevJob?.cancel()
    }

    private fun setActiveFetchJob(job: Job, token: SidecarCancelToken) {
        val prevJob: Job?
        val prevToken: SidecarCancelToken?
        synchronized(ioJobLock) {
            prevJob = activeFetchJob
            prevToken = activeFetchToken
            activeFetchJob = job
            activeFetchToken = token
        }
        prevToken?.cancel()
        prevJob?.cancel()
    }

    private fun cancelActiveFetchJob() {
        val job: Job?
        val token: SidecarCancelToken?
        synchronized(ioJobLock) {
            job = activeFetchJob
            token = activeFetchToken
            activeFetchJob = null
            activeFetchToken = null
        }
        // T1: disconnect blocking HTTP sockets BEFORE cancelling the coroutine so reads abort immediately!
        token?.cancel()
        job?.cancel()
    }

    private fun cancelAllIoJobs() {
        val probe: Job?
        val probeTok: SidecarCancelToken?
        val fetch: Job?
        val fetchTok: SidecarCancelToken?
        synchronized(ioJobLock) {
            probe = activeProbeJob
            probeTok = activeProbeToken
            fetch = activeFetchJob
            fetchTok = activeFetchToken
            activeProbeJob = null
            activeProbeToken = null
            activeFetchJob = null
            activeFetchToken = null
        }
        probeTok?.cancel()
        fetchTok?.cancel()
        probe?.cancel()
        fetch?.cancel()
    }

    private fun post(block: () -> Unit) {
        if (!closed.get()) {
            handler.post(block)
        }
    }

    override fun close() {
        if (!closed.compareAndSet(false, true)) return
        rendererRef = null
        itemGen.incrementAndGet()
        cancelAllIoJobs()
        ioScope.cancel()
        handler.removeCallbacksAndMessages(null)
        handler.post {
            rendererRef = null
            controller.selectOff()
            parsedCache.clear()
            externalSpecs.clear()
            rasterizer?.release()
            rasterizer = null
        }
        thread.quitSafely()
    }

    companion object {
        private const val TICK_INTERVAL_MS = 40L // 25 Hz external cue check when active & playing
        const val DEFAULT_PROBE_CONNECT_DEADLINE_MS = 4_000L
        const val DEFAULT_BODY_READ_DEADLINE_MS = 30_000L
    }
}
