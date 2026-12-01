package com.limelight.local;

import android.app.Activity;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import android.media.MediaMetadataRetriever;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.provider.OpenableColumns;
import android.view.WindowManager;
import android.widget.Toast;

import androidx.annotation.OptIn;
import androidx.media3.common.AudioAttributes;
import androidx.media3.common.C;
import androidx.media3.common.Format;
import androidx.media3.common.MediaItem;
import androidx.media3.common.PlaybackException;
import androidx.media3.common.Player;
import androidx.media3.common.Timeline;
import androidx.media3.common.TrackSelectionOverride;
import androidx.media3.common.Tracks;
import androidx.media3.common.VideoSize;
import androidx.media3.common.text.CueGroup;
import androidx.media3.common.util.UnstableApi;
import androidx.media3.datasource.DefaultDataSource;
import androidx.media3.datasource.DefaultHttpDataSource;
import androidx.media3.exoplayer.ExoPlayer;
import androidx.media3.exoplayer.source.DefaultMediaSourceFactory;
import androidx.media3.exoplayer.trackselection.DefaultTrackSelector;

import com.limelight.LimeLog;
import com.limelight.R;
import com.limelight.binding.video.DepthPlaybackSignals;
import com.limelight.binding.video.ScreenReadout;
import com.limelight.binding.video.XrLeakDiagnostics;
import com.limelight.binding.video.XrRenderer;
import com.limelight.binding.video.XrShared;
import com.limelight.binding.video.XrStartFailure;
import com.limelight.local.danmaku.DanmakuPreviewStrings;
import com.limelight.local.danmaku.DanmakuSessionManager;
import com.limelight.local.danmaku.DanmakuXmlParser;
import com.limelight.local.danmaku.LocalDanmakuPlaybackBridge;
import com.limelight.local.dlna.CastReceiver;
import com.limelight.local.dlna.PlayerLink;
import com.limelight.local.dlna.PlayerState;
import com.limelight.local.library.LibraryScanner;
import com.limelight.local.media.QualityOption;
import com.limelight.local.media.SourceKind;
import com.limelight.local.media.SourceUnsupportedException;
import com.limelight.local.media.StereoHint;
import com.limelight.local.media.WatchHistory;
import com.limelight.local.plugin.PluginHostGuards;
import com.limelight.local.privacy.PrivacyLaunchGate;
import com.limelight.local.smb.SmbClientPool;
import com.limelight.local.smb.SmbDataSource;
import com.limelight.local.smb.SmbFs;
import com.limelight.local.smb.SmbMediaDataSource;
import com.limelight.local.smb.SmbRoutingDataSource;
import com.limelight.local.smb.SmbSidecars;
import com.limelight.local.smb.SmbStore;
import com.limelight.local.stream.DepthStrength;
import com.limelight.local.stream.PrefsStore;
import com.limelight.local.subtitle.CancelableSidecarSubtitleStreamOpener;
import com.limelight.local.subtitle.ExternalSubtitleDescriptor;
import com.limelight.local.subtitle.LocalSubtitlePlaybackBridge;
import com.limelight.local.subtitle.SubtitleDefaultLang;
import com.limelight.local.subtitle.SubtitleSessionManager;
import com.limelight.preferences.PreferenceConfiguration;

import java.io.Closeable;
import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

import javax.net.ssl.HostnameVerifier;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLSocketFactory;

/**
 * Plays a video on MoonlightXR's virtual screen. The renderer hands out the
 * Surface its SurfaceTexture is fed from; here ExoPlayer decodes into it
 * instead of the stream decoder, and everything after that — the depth model,
 * the warp per eye, the screen, the pointer — is the renderer's own.
 *
 * The video is a local file, one on the WebDAV share, or what a phone casts
 * over DLNA (MP4, FLV, HLS, DASH). A cast is driven from the phone as well,
 * through PlayerLink, and a new cast while this is up replaces what plays.
 *
 * Controls: trigger on the screen plays and pauses, the thumbstick seeks ten
 * seconds a click, and the bar's exit button leaves.
 */
@OptIn(markerClass = UnstableApi.class)
public class LocalPlayerXR extends Activity
        implements XrRenderer.InputListener, XrRenderer.SessionListener, PlayerLink.CastPlayer {
    /** Library-scan pause token; a plain object so no static set ever holds this Activity. */
    private final Object libraryPlaybackToken = new Object();

    private static final int SEEK_STEP_MS = 10_000;
    // An Authorization header for an http source (the WebDAV share)
    public static final String EXTRA_AUTH = "auth";
    public static final String EXTRA_TITLE = "title";
    // Where to start, and what the wall files the watch progress under
    public static final String EXTRA_START_MS = "start_ms";
    public static final String EXTRA_SOURCE_ID = "source_id";
    public static final String EXTRA_ITEM_ID = "item_id";
    public static final String EXTRA_PARENT_ID = "parent_id";
    // What the library or plugin knows of the picture's shape: a StereoHint's name (VR180, SBS ...)
    public static final String EXTRA_STEREO_HINT = "stereo_hint";
    // Plugin playback: opaque instance ID + optional known duration (never raw URL or headers)
    public static final String EXTRA_PLUGIN_INSTANCE_ID = "plugin_instance_id";
    public static final String EXTRA_DURATION_MS = "duration_ms";
    // A DLNA cast: which one, so the phone's commands reach only the player
    // showing it, and the stream type where the url does not say
    public static final String EXTRA_CAST_ID = "cast_id";
    public static final String EXTRA_MIME = "mime";
    // Started again by itself for a picture of another shape, so it does not do so twice
    public static final String EXTRA_RELAUNCHED = "relaunched";

    // How long a cast's own stream gets to say how big its picture is
    private static final long PROBE_WAIT_MS = 8000;
    // The session's screen keeps its shape; a picture further off than this starts it again
    private static final float SHAPE_SLACK = 0.03f;
    // A flat picture this many times the session's pixels starts it again, or the screen would
    // show it at the size the session started with
    private static final float SIZE_GROWTH_SLACK = 1.5f;
    // How long a local file's tracks get to say what the container knows of its shape (a round
    // film tagged only in its sv3d box) before the session starts without them
    private static final long SHAPE_WAIT_MS = 1500;

    private Map<String, String> headers = Collections.emptyMap();

    private final Handler main = new Handler(Looper.getMainLooper());
    private final Object life = new Object();
    private volatile XrRenderer renderer;
    // Under life
    private boolean destroyed;

    // Main thread
    private ExoPlayer player;
    private AlignedDepthRenderersFactory alignRenderersFactory;
    private DefaultTrackSelector trackSelector;
    private DefaultHttpDataSource.Factory http;
    private SourceKind sourceKind = SourceKind.LOCAL;
    private PluginPlayerSession pluginSession;

    // G2 VR Quick Palette state, renderer & stores (confined exclusively to paletteThread;
    // render thread communicates via lock-free zero-allocation paletteMailbox)
    private HandlerThread paletteThread;
    private Handler paletteHandler;
    private volatile boolean paletteWorkerClosed;
    private final PaletteInputMailbox paletteMailbox = new PaletteInputMailbox();
    private final PaletteDrainedInput paletteDrained = new PaletteDrainedInput();
    private final PaletteSaveDebouncer paletteSaveDebouncer = new PaletteSaveDebouncer();
    private final PalettePendingSaveBuffer palettePendingSaves = new PalettePendingSaveBuffer();
    private final Runnable paletteDrainTask = this::drainPaletteOnWorker;
    private final Runnable paletteFlushSaveTask = this::flushPaletteSavesOnWorker;
    private volatile boolean paletteOnRightHandUi;
    private volatile boolean handTrackingModeUi;
    private PaletteController palette;
    private PaletteRenderer paletteRenderer;
    private PrefsStore globalPaletteStore;
    private PrefsStore videoPaletteStore;
    private TrackLabelStrings trackLabelStrings;
    private String currentVideoKey = "anonymous";
    private boolean savedSubOverrideApplied;
    private boolean savedAudOverrideApplied;
    private boolean screenGestureHintQueued;
    private volatile String activeDepthModel;
    private volatile boolean initialStereoLiveForSession = true;
    private volatile boolean initialVideoHasExplicitStereoOn;
    private volatile StereoSourceFormat savedVideoSourceOverride;
    private volatile StereoSourceFormat activeSourceFormatUi = StereoSourceFormat.AUTO;
    // What is known of the picture's shape, for 自动 to pick flat, 左右 / 上下 or round (ImmersiveFormat.kt)
    private final SourceShapeTracker sourceShape = new SourceShapeTracker();
    private volatile ImmersiveLayout savedVideoImmersiveLayout;
    // The names the shape is read from: the file's (not a content:// id) and the title
    private volatile String shapeFileName;
    private volatile String shapeTitle;
    // Said once a video, as 自动 puts it round the viewer
    private volatile boolean immersiveNoticePending;
    private volatile boolean depthModelUnavailableUi;
    private volatile boolean roomFallbackToDimUi;
    private volatile int roomFallbackResidentEnvIdUi = -1;
    private volatile boolean danmakuGlUnavailableUi;
    private volatile boolean subtitleGlUnavailableUi;
    private volatile boolean localSidecarPermissionNeededUi;
    private volatile boolean canOpenAllFilesSettingsUi;
    private boolean awaitingAllFilesSettingsReturn;
    private volatile boolean paletteOpenUi;
    private volatile boolean danmakuSupportedUi;
    private volatile boolean danmakuOnUi = true;
    private volatile boolean danmakuMergeDuplicatesUi = true;
    private DanmakuSessionManager danmakuManager;
    private LocalDanmakuPlaybackBridge danmakuBridge;
    private SubtitleSessionManager subtitleManager;
    private LocalSubtitlePlaybackBridge subtitleBridge;
    private List<ExternalSubtitleDescriptor> latestExternalSubtitles = Collections.emptyList();
    private String activeSubtitleTrackIdOnWorker;
    private boolean activeSubtitleIsExternalOnWorker;
    private boolean activeSubtitleIsUnsupportedOnWorker;
    private volatile PassthroughWindowConfig ptWindowConfigOnWorker = new PassthroughWindowConfig();
    private final TransportScrubCoordinator scrubCoordinator = new TransportScrubCoordinator();
    private final TransportScrubCoordinator.Listener scrubListener =
            new TransportScrubCoordinator.Listener() {
                @Override
                public void onScrubStart() {
                    if (danmakuBridge != null) {
                        danmakuBridge.onScrubStart();
                    }
                    if (subtitleBridge != null) {
                        subtitleBridge.onScrubStart();
                    }
                }

                @Override
                public void onScrubCommitSeek(long targetMs) {
                    ExoPlayer p = player;
                    if (p != null) {
                        lastKnownPositionMs = targetMs;
                        p.seekTo(targetMs);
                    }
                }

                @Override
                public void onScrubEnd(Long commitTargetMs) {
                    if (danmakuBridge != null) {
                        danmakuBridge.onScrubEnd(commitTargetMs);
                    }
                    if (subtitleBridge != null) {
                        subtitleBridge.onScrubEnd(commitTargetMs);
                    }
                }
            };
    // ---- transport dock on the palette's top edge (flat & immersive local playback) ----
    // Main thread: the art and what was last posted
    private TransportDock dock;
    private boolean dockPrimed;
    private boolean dockForce;
    private long dockDrawKey;
    private boolean dockLastOpen;
    private boolean dockErrorSummoned;
    private boolean dockLastPlayWhenReady;
    // The pointer on the dock in its own texels (NaN off it), written by the render thread:
    // x and y in one word (TransportDock.packPoint), so the main thread never draws the x of
    // one point with the y of the next
    private volatile long dockHover = TransportDock.NO_POINT;
    // Render thread only: the last point published, and a track press held
    private float rtDockHoverX = Float.NaN;
    private float rtDockHoverY = Float.NaN;
    private boolean rtDockScrub;
    private float rtDockLastX = Float.NaN;
    private final AtomicBoolean dockRedrawPending = new AtomicBoolean();
    private final Runnable dockRedrawTask = () -> {
        dockRedrawPending.set(false);
        drawDock();
    };
    private int lastPaletteRowMask = -1;
    private int lastPaletteTabOnWorker = -1;
    private Tracks latestTracks = Tracks.EMPTY;
    private long fallbackDurationMs;
    private PluginRefreshCoordinator refreshCoordinator;
    private PluginQualitySwitcher<PreparedQualitySwitch> qualitySwitcher;
    // The error strip's primary pill opens the 清晰度 row instead of retrying the same quality
    private boolean errorSwitchQuality;
    // The next READY lands a quality swap (or its rollback), not a new item
    private boolean qualitySwapPending;
    private boolean held;
    private long castId;
    private long startMs;
    private long lastKnownPositionMs;
    // The current item has been ready once; the session's surface is on the player
    private boolean ready;
    // A headset audio decoder that fails hands its track to FFmpeg, quietly
    private final com.limelight.local.audio.PlatformAudioRetry audioRetry =
            new com.limelight.local.audio.PlatformAudioRetry(androidx.media3.decoder.ffmpeg.FfmpegLibrary::supportsFormat);
    private boolean surfaceSet;
    private boolean wantPlay = true;
    /** A plugin load is running: the player holds only the stopped stream of what it replaces. */
    private boolean pluginLoadPending;
    private boolean errored;
    // The item the 「音频无法解码」 notice was shown for, so it shows once
    private MediaItem undecodableAudioNoticed;
    private String errorReason;
    private boolean errorCanRetry = true;
    private boolean checkShape;
    private int sessionW, sessionH;
    private Intent relaunch;
    private String pendingNotice, pendingMore;

    // What a cast's stream says its picture is, for the session's size
    private final CountDownLatch probed = new CountDownLatch(1);
    // The current file's tracks are in, so how its picture goes up is known: until then the
    // session holds it back, so a round film never shows flat for a moment first
    private volatile boolean pictureShapeKnown;
    private volatile int probeW, probeH;
    private volatile float probeFps;

    // The transport strip and where the pointer is on the picture. The
    // pointer fields are written on the frame loop thread.
    private TransportBar bar;
    private volatile float pointerU = -1f, pointerV = -1f;
    private volatile long pointerMovedMs;
    private volatile boolean screenAdjusting;
    private volatile boolean dmZoneDragging;
    private volatile float latestContentPhiUi;
    private final com.limelight.local.danmaku.DanmakuLiveScreenGeometry liveScreenGeometry =
            new com.limelight.local.danmaku.DanmakuLiveScreenGeometry();
    // Worker-thread-only scratch buffers for zero-alloc native layout reads
    private final float[] paletteNativeLayoutScratch =
            new float[com.limelight.local.danmaku.NativeDanmakuResolvedLayout.NATIVE_FLOAT_COUNT];
    private final float[] paletteLastNativeLayoutRaw =
            new float[com.limelight.local.danmaku.NativeDanmakuResolvedLayout.NATIVE_FLOAT_COUNT];
    private boolean paletteHasLastNativeLayout;
    private com.limelight.local.danmaku.NativeDanmakuResolvedLayout paletteCachedNativeLayout;
    private boolean lastDmZoneHoverOnWorker;
    private boolean migrationToastChecked;
    private float lastU, lastV;
    private static final long BAR_LINGER_MS = 3000;
    private static final long BAR_TICK_MS = 200;
    private final Runnable barTick = this::tickBar;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        XrLeakDiagnostics.onLocalPlayerCreated();
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        // An intent from outside the app that plays a locked source goes to the wall's PIN first
        if (PrivacyLaunchGate.interceptIfLocked(this, getIntent())) {
            finish();
            return;
        }

        final PluginLaunchArgs pluginArgs;
        try {
            pluginArgs = resolvePluginIntentOrThrow(getIntent());
        } catch (UnsupportedOperationException e) {
            LimeLog.warning("depth3d: rejected cast attachment on plugin playback intent");
            Toast.makeText(this, getString(com.limelight.R.string.plugin_cast_unsupported), Toast.LENGTH_LONG).show();
            finish();
            return;
        }
        final Uri uri = getIntent().getData();
        sourceKind = pluginArgs != null
                ? SourceKind.PLUGIN
                : (isHttp(uri) ? SourceKind.WEBDAV : (SmbDataSource.Companion.isSmb(uri) ? SourceKind.SMB : SourceKind.LOCAL));
        final boolean pluginMode = PluginHostGuards.isPluginSource(sourceKind);

        if (!pluginMode && uri == null) {
            finish();
            return;
        }
        final Context appContext = getApplicationContext();
        // The cast receiver stays up while a film plays, for a phone to cast to
        CastReceiver.hold(appContext);
        held = true;
        LibraryScanner.acquirePlaybackHold(libraryPlaybackToken);

        globalPaletteStore = PaletteStore.defaultGlobalStore(appContext);
        videoPaletteStore = PaletteStore.defaultVideoStore(appContext);
        trackLabelStrings = buildTrackLabelStrings();
        paletteThread = new HandlerThread("depth3d-palette");
        paletteThread.start();
        paletteHandler = new Handler(paletteThread.getLooper());
        danmakuManager = new DanmakuSessionManager(
                appContext,
                buildDanmakuPreviewStrings(),
                this::openNonPluginSidecarXml,
                supported -> {
                    danmakuSupportedUi = supported;
                    postToPaletteWorker(() -> {
                        if (palette != null) {
                            palette.setDanmakuSupported(supported);
                            syncDanmakuPreviewOnWorker();
                            XrRenderer xr = renderer;
                            if (xr != null) {
                                redrawPaletteOnWorker(xr);
                            }
                        }
                    });
                    main.post(this::tickBar);
                    return kotlin.Unit.INSTANCE;
                },
                failed -> {
                    postToPaletteWorker(() -> {
                        if (palette != null) {
                            palette.setDanmakuLoadFailed(failed);
                            syncDanmakuPreviewOnWorker();
                            XrRenderer xr = renderer;
                            if (xr != null) {
                                redrawPaletteOnWorker(xr);
                            }
                        }
                    });
                    return kotlin.Unit.INSTANCE;
                },
                empty -> {
                    postToPaletteWorker(() -> {
                        if (palette != null) {
                            palette.setDanmakuWindowEmpty(empty);
                            XrRenderer xr = renderer;
                            if (xr != null) {
                                redrawPaletteOnWorker(xr);
                            }
                        }
                    });
                    return kotlin.Unit.INSTANCE;
                });
        danmakuBridge = new LocalDanmakuPlaybackBridge(danmakuManager);
        subtitleManager = new SubtitleSessionManager(
                (CancelableSidecarSubtitleStreamOpener) this::openNonPluginSidecarSubtitle,
                descriptors -> {
                    main.post(() -> {
                        latestExternalSubtitles = descriptors;
                        updatePaletteTracksFromExo(latestTracks);
                    });
                    return kotlin.Unit.INSTANCE;
                },
                (trackId, failed) -> {
                    postToPaletteWorker(() -> {
                        if (palette != null) {
                            PaletteSubtitleTrack sel = palette.getSelectedSubtitleTrack();
                            boolean matches = !failed || (sel != null && sel.getId().equals(trackId));
                            if (matches) {
                                palette.setSubtitleLoadFailed(failed);
                                XrRenderer xr = renderer;
                                if (xr != null) {
                                    redrawPaletteOnWorker(xr);
                                }
                            }
                        }
                    });
                    return kotlin.Unit.INSTANCE;
                },
                videoUri -> SmbDataSource.Companion.isSmb(videoUri)
                        ? SmbSidecars.discoverSubtitles(SmbStore.Companion.of(appContext), videoUri.toString())
                        : LocalSidecarResolver.discoverSiblingSubtitles(appContext, videoUri));
        subtitleBridge = new LocalSubtitlePlaybackBridge(subtitleManager);
        refreshCoordinator = createPluginRefreshCoordinator();
        qualitySwitcher = createQualitySwitcher();
        initPaletteForIntent(getIntent(), false);

        SubtitleDefaultLang prefSubLang = PaletteStore.readGlobal(
                globalPaletteStore, com.limelight.headset.Headsets.profile()).getSubtitleDefaultLang();
        trackSelector = createTrackSelector(appContext, prefSubLang);

        boolean alignEligibleAtLaunch = AlignedDepthRenderersFactory.isEligibleAtLaunch(
                uri != null ? uri.getScheme() : null,
                PreferenceConfiguration.readPreferences(appContext).vrDepthAligned,
                XrRenderer.readDebugDepthAlignedOverride());
        alignRenderersFactory = alignEligibleAtLaunch ? new AlignedDepthRenderersFactory(appContext) : null;
        // Either way audio the headset cannot decode falls back to FFmpeg
        ExoPlayer.Builder playerBuilder = new ExoPlayer.Builder(appContext, alignRenderersFactory != null
                ? alignRenderersFactory
                : new com.limelight.local.audio.LocalRenderersFactory(appContext));
        if (pluginMode) {
            // Plugin sources NEVER use DefaultHttpDataSource: every manifest, segment,
            // backup URL, and subtitle goes strictly through PluginPlayback + NetworkPolicy.
            player = playerBuilder
                    .setTrackSelector(trackSelector)
                    .build();
            pluginSession = PluginPlayerSession.create(appContext);
        } else {
            // The user agent Android's own MediaPlayer sends, which the WebDAV
            // share always got and which the phones' CDNs take from TV boxes
            http = new DefaultHttpDataSource.Factory()
                    .setUserAgent("stagefright/1.2 (Linux;Android " + Build.VERSION.RELEASE + ")")
                    .setAllowCrossProtocolRedirects(true);
            player = playerBuilder
                    .setTrackSelector(trackSelector)
                    // smb:// goes to the share's own data source, everything else as before; the
                    // extractors (M2TS, HDMV, MLP) pick by sniffing the bytes, whichever source they came from
                    .setMediaSourceFactory(new DefaultMediaSourceFactory(new SmbRoutingDataSource.Factory(
                            new DefaultDataSource.Factory(appContext, http), new SmbDataSource.Factory(appContext)),
                            com.limelight.local.audio.LocalExtractorsFactory.create()))
                    .build();
        }
        player.setAudioAttributes(new AudioAttributes.Builder()
                .setUsage(C.USAGE_MEDIA)
                .setContentType(C.AUDIO_CONTENT_TYPE_MOVIE)
                .build(), false);
        // The display rate is the session's to pick, from the probe below
        player.setVideoChangeFrameRateStrategy(C.VIDEO_CHANGE_FRAME_RATE_STRATEGY_OFF);
        player.addListener(events);
        // Buffers while the session starts
        if (pluginMode) {
            loadPlugin(pluginArgs);
        } else {
            load(getIntent());
        }
        guardCastAttachment(sourceKind, castId);
        PlayerLink.attach(this, castId);
        main.post(barTick);

        final boolean cast = castId != 0;
        final String logLabel = pluginMode ? ("plugin:" + pluginArgs.getItemId()) : String.valueOf(uri);
        new Thread(() -> startSession(uri, cast, pluginMode, logLabel), "depth3d-start").start();
    }

    /** Creates the shared track selector preferring Chinese subtitle tracks across all sources. */
    static DefaultTrackSelector createTrackSelector(Context context) {
        return createTrackSelector(context, SubtitleDefaultLang.ZH_HANS);
    }

    /**
     * Creates the shared track selector honoring the user's preferred subtitle language (§3.8),
     * with the app's own rule for the starting audio track (LocalTrackSelector).
     */
    static DefaultTrackSelector createTrackSelector(Context context, SubtitleDefaultLang prefLang) {
        DefaultTrackSelector trackSelector = new com.limelight.local.audio.LocalTrackSelector(context);
        applyPreferredSubtitleLanguage(trackSelector, prefLang);
        return trackSelector;
    }

    private static void applyPreferredSubtitleLanguage(DefaultTrackSelector ts, SubtitleDefaultLang prefLang) {
        DefaultTrackSelector.Parameters.Builder b = ts.buildUponParameters();
        if (prefLang == SubtitleDefaultLang.OFF) {
            b.setTrackTypeDisabled(C.TRACK_TYPE_TEXT, true)
                    .setPreferredTextLanguage(null);
        } else {
            String lang = prefLang != null ? prefLang.resolvedExoLanguage() : "zh";
            b.setTrackTypeDisabled(C.TRACK_TYPE_TEXT, false)
                    .setPreferredTextLanguage(lang)
                    .setSelectUndeterminedTextLanguage(true);
        }
        ts.setParameters(b);
    }

    /**
     * Parses a plugin launch [Intent] and rejects any non-zero [EXTRA_CAST_ID] BEFORE [loadPlugin]
     * clears `castId` (§1.4/§2.4), throwing [UnsupportedOperationException] via [PluginHostGuards].
     */
    static PluginLaunchArgs resolvePluginIntentOrThrow(Intent intent) {
        PluginLaunchArgs args = PluginPlayerLaunch.parseIntent(intent);
        if (args != null && intent != null) {
            long incomingCastId = intent.getLongExtra(EXTRA_CAST_ID, 0L);
            guardCastAttachment(SourceKind.PLUGIN, incomingCastId);
        }
        return args;
    }

    /** Enforces §1.4/§2.4: plugin playback may never attach to an active DLNA cast session. */
    static void guardCastAttachment(SourceKind kind, long activeCastId) {
        if (activeCastId != 0) {
            PluginHostGuards.requireNonPluginCast(kind, null, null);
        }
    }

    private void loadPlugin(PluginLaunchArgs args) {
        loadPlugin(args, null);
    }

    /**
     * @param keepQuality the 清晰度 to ask for: the one kept for this item on retry, or the
     *                    one chosen on the error screen; null lets the plugin pick (new
     *                    item, next episode, an item that never loaded)
     */
    private void loadPlugin(PluginLaunchArgs args, String keepQuality) {
        if (args == null || pluginSession == null || player == null) {
            finish();
            return;
        }
        if (qualitySwitcher != null) {
            qualitySwitcher.onLoading(args.getItemId());
        }
        audioRetry.startItem(args.getSourceId() + "\n" + args.getItemId());
        qualitySwapPending = false;
        castId = 0;
        startMs = args.getStartMs();
        lastKnownPositionMs = startMs;
        fallbackDurationMs = args.getDurationMs() != null ? args.getDurationMs() : 0L;
        ready = false;
        errored = false;
        errorReason = null;
        errorCanRetry = true;
        if (refreshCoordinator != null) {
            refreshCoordinator.resetForNewItem();
        }
        localSidecarPermissionNeededUi = false;
        canOpenAllFilesSettingsUi = false;
        postToPaletteWorker(() -> {
            if (palette != null) {
                palette.setLocalSidecarPermissionNeeded(false);
                palette.setCanOpenAllFilesSettings(false);
            }
        });
        wantPlay = true;
        resetTrackSelectorForNewItem();
        latestExternalSubtitles = Collections.emptyList();
        if (danmakuBridge != null) {
            danmakuBridge.onNewItemLoading();
        }
        if (subtitleBridge != null) {
            subtitleBridge.onNewItemLoading();
        }
        player.setRepeatMode(Player.REPEAT_MODE_OFF);
        player.setWakeMode(C.WAKE_MODE_NETWORK);
        player.setPlayWhenReady(false);
        // The stream being replaced stops here, so a late error of it (an expired URL, say)
        // cannot start a URL refresh or put an error over the item that is loading.
        player.stop();
        pluginLoadPending = true;
        notice(getString(com.limelight.R.string.plugin_player_opening), title());

        pluginSession.loadAsync(
                args.getInstanceId(),
                args.getItemId(),
                startMs,
                args.getDurationMs(),
                keepQuality,
                new PluginPlayerSession.LoadCallback() {
                    @Override
                    public void onLoaded(LoadedPluginMedia media) {
                        pluginLoadPending = false;
                        ExoPlayer p = player;
                        if (p == null || isDestroyedOrFinishing()) {
                            return;
                        }
                        if (media.getDurationMs() != null && media.getDurationMs() > 0L) {
                            fallbackDurationMs = media.getDurationMs();
                        }
                        final boolean supportsDm = pluginSession != null && pluginSession.getSupportsDanmaku();
                        // The plugin's own say on the picture, over the one the wall launched with;
                        // its 2D says nothing (the title or the container may still)
                        final StereoHint mediaHint = media.getStereoHint();
                        noteSourceShape(in -> mediaHint != null && mediaHint != StereoHint.MONO
                                ? in.withHint(mediaHint) : in);
                        // Resolve synchronously BEFORE prepare() so onTracksChanged -> startSession
                        // sees the plugin SBS/OU/180/360 hint and skips unnecessary depth-model startup.
                        activeSourceFormatUi = PaletteTrackManager.resolveInitialSourceFormat(
                                savedVideoSourceOverride, sourceShape.current().getFormat());
                        danmakuSupportedUi = supportsDm;
                        DanmakuSessionManager dm = danmakuManager;
                        if (dm != null) {
                            dm.bindPluginSource(
                                    pluginSession,
                                    supportsDm,
                                    media.getResumePositionMs(),
                                    danmakuMergeDuplicatesUi,
                                    args.getSourceId());
                        }
                        SubtitleSessionManager sm = subtitleManager;
                        if (sm != null) {
                            sm.bindPluginExternalSubtitles(media.getExternalSubtitles(), false);
                        }
                        postToPaletteWorker(() -> {
                            if (palette != null) {
                                palette.setDanmakuSupported(supportsDm);
                                palette.seedSourceShape(sourceShape.current());
                                activeSourceFormatUi = palette.getEffectiveSourceFormat();
                                updateTransportBarAspect();
                                syncDanmakuContextOnWorker();
                                XrRenderer xr = renderer;
                                if (xr != null) {
                                    applyPaletteStereoOnWorker(xr);
                                    redrawPaletteOnWorker(xr);
                                }
                            }
                        });
                        if (qualitySwitcher != null) {
                            qualitySwitcher.onLoaded(
                                    media.getQualities(), media.getSelectedQualityId(), keepQuality);
                        }
                        startMs = media.getResumePositionMs();
                        p.setMediaSource(media.getMediaSource());
                        p.prepare();
                        tickBar();
                    }

                    @Override
                    public void onFailed(Throwable error) {
                        pluginLoadPending = false;
                        if (isDestroyedOrFinishing()) {
                            return;
                        }
                        LimeLog.warning("depth3d: plugin load failed: " + error.getClass().getSimpleName());
                        if (qualitySwitcher != null) {
                            qualitySwitcher.onLoadFailed();
                        }
                        handlePlaybackFailure(error);
                    }

                    @Override
                    public void onDiscarded() {
                        // A newer load owns the player now (or the player is closing).
                    }
                });
    }

    private boolean isDestroyedOrFinishing() {
        synchronized (life) {
            return destroyed || isFinishing();
        }
    }

    private void load(Intent in) {
        Uri uri = in.getData();
        castId = in.getLongExtra(EXTRA_CAST_ID, 0);
        startMs = in.getLongExtra(EXTRA_START_MS, 0);
        lastKnownPositionMs = startMs;
        fallbackDurationMs = in.getLongExtra(EXTRA_DURATION_MS, 0);
        String auth = in.getStringExtra(EXTRA_AUTH);
        Map<String, String> h = Collections.emptyMap();
        if (auth != null) {
            h = new HashMap<>();
            h.put("Authorization", auth);
        }
        headers = h;
        http.setDefaultRequestProperties(h);

        MediaItem.Builder item = new MediaItem.Builder().setUri(uri);
        String mime = in.getStringExtra(EXTRA_MIME);
        if (mime != null) {
            item.setMimeType(mime);
        }
        ready = false;
        errored = false;
        errorReason = null;
        errorCanRetry = true;
        wantPlay = true;
        final boolean needStoragePerm = (castId == 0)
                && LocalSidecarResolver.needsAllFilesAccessForLocalSidecars(this, uri);
        final boolean canOpenAllFiles = LocalSidecarResolver.isManageExternalStorageDeclared(this);
        localSidecarPermissionNeededUi = needStoragePerm;
        canOpenAllFilesSettingsUi = canOpenAllFiles;
        postToPaletteWorker(() -> {
            if (palette != null) {
                palette.setLocalSidecarPermissionNeeded(needStoragePerm);
                palette.setCanOpenAllFilesSettings(canOpenAllFiles);
                XrRenderer xr = renderer;
                if (xr != null) {
                    redrawPaletteOnWorker(xr);
                }
            }
        });
        resetTrackSelectorForNewItem();
        latestExternalSubtitles = Collections.emptyList();
        if (danmakuBridge != null) {
            danmakuBridge.onNewItemLoading();
        }
        if (subtitleBridge != null) {
            subtitleBridge.onNewItemLoading();
        }
        // A film of its own loops as it always did; a cast ends, for the phone to send the next
        player.setRepeatMode(castId != 0 ? Player.REPEAT_MODE_OFF : Player.REPEAT_MODE_ONE);
        player.setWakeMode(isHttp(uri) || SmbDataSource.Companion.isSmb(uri) ? C.WAKE_MODE_NETWORK : C.WAKE_MODE_NONE);
        player.setPlayWhenReady(false);
        audioRetry.startItem(uri != null ? uri.toString() : null);
        player.setMediaItem(item.build());
        player.prepare();
        DanmakuSessionManager dm = danmakuManager;
        if (dm != null) {
            if (castId != 0) {
                dm.bindPluginSource(null, false, startMs, danmakuMergeDuplicatesUi, "cast");
            } else {
                String nonPluginSrcId = in.getStringExtra(EXTRA_SOURCE_ID);
                if (nonPluginSrcId == null || nonPluginSrcId.isEmpty()) {
                    nonPluginSrcId = sourceKind != null ? sourceKind.name().toLowerCase(Locale.US) : "local";
                }
                dm.bindSidecarXmlSource(uri, h, startMs, danmakuMergeDuplicatesUi, nonPluginSrcId);
            }
        }
        SubtitleSessionManager sm = subtitleManager;
        if (sm != null) {
            if (castId != 0) {
                sm.bindPluginExternalSubtitles(Collections.emptyList(), false);
            } else {
                sm.probeNonPluginSidecars(uri, h);
            }
        }
    }

    // Off the main thread: start() waits on the OpenXR session's init
    private void startSession(Uri uri, boolean cast, boolean pluginMode, String logLabel) {
        final int shapeVideo = sourceShape.getVideo();
        int[] size;
        float fps;
        boolean guessed = false;
        if (cast || pluginMode) {
            // A phone's stream or plugin stream may be HLS/DASH/proxied, and plugin URLs
            // must NEVER be probed with MediaMetadataRetriever / MediaExtractor (§1.3).
            try {
                probed.await(PROBE_WAIT_MS, TimeUnit.MILLISECONDS);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            if (probeW > 0 && probeH > 0) {
                size = new int[]{probeW, probeH};
            } else {
                size = new int[]{1920, 1080};
                guessed = true;
            }
            fps = probeFps > 0 ? probeFps : 30f;
        } else {
            size = videoSize(uri);
            fps = frameRate(uri);
            if (!pictureShapeKnown) {
                // A film only its container says is round starts round, without the depth
                // model or the screen's double-wide picture
                try {
                    probed.await(SHAPE_WAIT_MS, TimeUnit.MILLISECONDS);
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                }
            }
        }

        if (!guessed) {
            // The frame's shape, and for a picked file its own name: a round picture is known
            // before the session starts, so it starts round and without the depth model
            final int fw = size[0], fh = size[1];
            final String displayName = cast || pluginMode ? null : displayNameOf(uri);
            noteSourceShape(shapeVideo, in -> {
                SourceShapeInputs next = in.withFrame(fw, fh);
                return displayName != null ? next.withName(shapeNameClue(displayName)) : next;
            });
        }

        PreferenceConfiguration prefs = PreferenceConfiguration.readPreferences(getApplicationContext());
        prefs.enableVrMode = true;
        prefs.width = size[0];
        prefs.height = size[1];
        // The display rate is picked from the content's rate: 24 and 30 land
        // on 72 and 90 Hz rather than a rate that judders against the video
        prefs.fps = Math.max(1, Math.round(fps));
        // The Gen 1 profile's 12 maps a second is a stream's budget; a film
        // held 20 on a Pico 4 with no missed refreshes
        prefs.vrDepthRate = Math.max(prefs.vrDepthRate, com.limelight.binding.video.XrShared.DEPTH_RATE_DEFAULT);
        // Respect the user's 3D OFF preference at startup (do NOT load the depth model until
        // first enabled in AUTO mode). Only promote DEPTH_MODE_OFF -> MODEL immediately if this
        // specific video already has a saved per-video 3D override != OFF in AUTO mode.
        if (prefs.vrDepthMode == XrShared.DEPTH_MODE_OFF && initialVideoHasExplicitStereoOn
                && activeSourceFormatUi == StereoSourceFormat.AUTO) {
            prefs.vrDepthMode = XrShared.DEPTH_MODE_MODEL;
            prefs.vrDepthModel = PreferenceConfiguration.VR_DEPTH_SOURCE_ZIPDEPTH;
        }
        activeDepthModel = prefs.vrDepthModel;
        boolean startStereoLive = prefs.vrDepthMode != XrShared.DEPTH_MODE_OFF
                && initialStereoLiveForSession
                && activeSourceFormatUi == StereoSourceFormat.AUTO;
        LimeLog.info(String.format(Locale.US, "depth3d: %s %dx%d @ %.2f%s", logLabel, size[0], size[1], fps,
                guessed ? " (guessed)" : ""));

        synchronized (life) {
            if (destroyed) {
                return;
            }
        }

        XrRenderer r = new XrRenderer();
        r.setLocalMedia(true);
        r.setDepthAlignedEligible(alignRenderersFactory != null);
        r.setInitialStereoLive(startStereoLive);
        // A round picture is not on the screen: the screen's stereo pass starts as for 2D
        r.setInitialSourceFormat(activeSourceFormatUi.getFlatNativeCode());
        ImmersiveMode startMode = startImmersiveMode();
        r.setImmersiveMode(startMode.getProjection(), startMode.getLayout().getNativeCode());
        if (startMode.isImmersive()) {
            LimeLog.info("depth3d: starts round the viewer, " + activeSourceFormatUi
                    + " " + startMode.getLayout());
        }
        // Still no tracks: the picture waits for them (applyPaletteStereoOnWorker lets it go)
        r.setPictureHold(!pictureShapeKnown);
        r.setInputListener(this);
        r.setSessionListener(this);
        if (!r.start(this, size[0], size[1], prefs)) {
            XrStartFailure failure = r.getStartFailure();
            onVrUnavailable(failure != null ? failure : XrStartFailure.unknown());
            return;
        }
        boolean kept;
        synchronized (life) {
            kept = !destroyed;
            if (kept) {
                renderer = r;
            }
        }
        if (!kept) {
            // Gone while the session started: nothing else would stop it
            r.prepareForStop();
            r.cleanup();
            return;
        }
        final TransportBar b = new TransportBar(size[0], size[1]);
        final int w = size[0], h = size[1];
        final boolean check = guessed || cast || pluginMode;
        main.post(() -> sessionUp(r, b, w, h, check));
    }

    private void sessionUp(XrRenderer r, TransportBar b, int w, int h, boolean check) {
        ExoPlayer p = player;
        if (renderer != r || p == null) {
            b.release();
            return;
        }
        bar = b;
        sessionW = w;
        sessionH = h;
        checkShape = check;
        updateTransportBarAspect();
        final boolean cylOk = r.isCylinderSupported();
        final boolean alphaBlendOk = r.isAlphaBlendSupported();
        DanmakuSessionManager dm = danmakuManager;
        if (dm != null) {
            dm.attachRenderer(r);
        }
        SubtitleSessionManager sm = subtitleManager;
        if (sm != null) {
            sm.attachRenderer(r);
        }
        postToPaletteWorker(() -> {
            if (paletteRenderer == null) {
                paletteRenderer = new PaletteRenderer();
            } else {
                paletteRenderer.invalidate();
            }
            if (palette != null) {
                palette.setCylinderSupported(cylOk);
                palette.setAlphaBlendSupported(alphaBlendOk);
            }
            if (globalPaletteStore != null) {
                PassthroughWindowConfig ptCfg = PaletteStore.readPassthroughWindow(globalPaletteStore);
                ptWindowConfigOnWorker = ptCfg;
                if (palette != null) {
                    palette.syncPassthroughWindow(ptCfg.getEnabled(), ptCfg.getHasRegion(), false);
                }
                if (alphaBlendOk) {
                    int frameKind = PassthroughWindowConfig.FRAME_STAGE
                            .equals(ptCfg.getReferenceFrame())
                            ? XrShared.PT_WIN_FRAME_STAGE : XrShared.PT_WIN_FRAME_LOCAL;
                    r.setPassthroughWindow(ptCfg.getEnabled(), ptCfg.getHasRegion(),
                            ptCfg.getCenterX(), ptCfg.getCenterY(), ptCfg.getCenterZ(),
                            ptCfg.getWidth(), ptCfg.getDepth(), ptCfg.getYawRad(),
                            frameKind);
                }
            }
            lastPaletteRowMask = -1;
            applyPaletteStereoOnWorker(r);
            syncDanmakuContextOnWorker();
            syncSubtitleContextOnWorker();
            redrawPaletteOnWorker(r);
        });
        p.setVideoSurface(r.getInputSurface());
        DepthPlaybackSignals.dispatchPlayingChanged(r, p.isPlaying());
        VideoSize curSize = p.getVideoSize();
        DepthPlaybackSignals.dispatchVideoSizeChanged(r, curSize.width, curSize.height);
        final AlignedDepthRenderersFactory alignFactory = alignRenderersFactory;
        if (alignFactory != null) {
            p.setVideoFrameMetadataListener((ptsUs, releaseTimeNs, format, mediaFormat) -> {
                r.onVideoFrameMetadata(ptsUs, releaseTimeNs);
                if (format != null && format.frameRate > 0f) {
                    alignFactory.setContentFps(format.frameRate);
                }
            });
            alignFactory.setLiveStream(p.isCurrentMediaItemLive());
            alignFactory.attachRenderer(r);
        }
        surfaceSet = true;
        if (pendingNotice != null) {
            r.showNotice(pendingNotice, pendingMore);
            pendingNotice = null;
            pendingMore = null;
        } else if (!ready) {
            if (castId != 0) {
                r.showNotice(getString(com.limelight.R.string.player_opening_cast), title());
            } else if (PluginHostGuards.isPluginSource(sourceKind)) {
                r.showNotice(getString(com.limelight.R.string.plugin_player_opening), title());
            } else if (isHttp(getIntent().getData())) {
                r.showNotice(getString(com.limelight.R.string.player_buffering_webdav), title());
            } else if (SmbDataSource.Companion.isSmb(getIntent().getData())) {
                r.showNotice(getString(com.limelight.R.string.player_buffering_smb), title());
            }
        }
        if (ready && !errored) {
            r.notifyPalettePlaybackStart();
            tryShowFirstTimeGestureHint(r);
            p.setPlayWhenReady(wantPlay);
            if (wantPlay && PluginHostGuards.isPluginSource(sourceKind) && pluginSession != null) {
                pluginSession.reportStartAsync(position(), duration());
            }
            if (danmakuBridge != null) {
                danmakuBridge.onPlaybackUpdate(
                        position(), p.getPlaybackState(), p.getPlayWhenReady(), errored,
                        p.getPlaybackParameters().speed);
            }
            if (subtitleBridge != null) {
                subtitleBridge.onPlaybackUpdate(
                        position(), p.getPlaybackState(), p.getPlayWhenReady(), errored,
                        p.getPlaybackParameters().speed);
            }
        }
        tickBar();
    }

    /**
     * Shows the proactive first-time screen gesture hint once playback is actually ready and
     * visible on the VR surface, marking it seen ONLY inside the post-upload callback when the
     * toast is genuinely rendered on screen (G2 follow-up #7).
     */
    private void tryShowFirstTimeGestureHint(XrRenderer r) {
        if (screenGestureHintQueued || r == null || globalPaletteStore == null) {
            return;
        }
        screenGestureHintQueued = true;
        final PrefsStore store = globalPaletteStore;
        if (!PaletteStore.isScreenGestureHintSeen(store)) {
            String[] lines = PaletteTrackManager.splitGestureHintForToast(
                    getString(R.string.vr_hint_screen_gesture));
            // Write SharedPreferences off the XR render thread on the palette worker (G2 residual)
            r.showNotice(lines[0], lines[1],
                    () -> postToPaletteWorker(() -> PaletteStore.markScreenGestureHintSeen(store)));
        }
    }

    /**
     * A file whose video nothing here decodes would otherwise play its sound over a black
     * screen: that is an error, named after the codec. Audio nothing decodes only gets a
     * notice, once per item, since the picture still plays. True when playback was stopped.
     */
    private boolean checkUndecodableTracks(Tracks tracks) {
        if (tracks.isEmpty() || errored) {
            return false;
        }
        List<kotlin.Pair<String, Boolean>> video = new ArrayList<>();
        List<kotlin.Pair<String, Boolean>> audio = new ArrayList<>();
        Format firstVideo = null;
        for (Tracks.Group g : tracks.getGroups()) {
            int type = g.getType();
            if (type != C.TRACK_TYPE_VIDEO && type != C.TRACK_TYPE_AUDIO) {
                continue;
            }
            for (int i = 0; i < g.length; i++) {
                Format f = g.getTrackFormat(i);
                kotlin.Pair<String, Boolean> t = new kotlin.Pair<>(f.sampleMimeType, playable(g, i));
                if (type == C.TRACK_TYPE_VIDEO) {
                    video.add(t);
                    if (firstVideo == null) {
                        firstVideo = f;
                    }
                } else {
                    audio.add(t);
                }
            }
        }
        ExoPlayer p = player;
        if (com.limelight.local.media.PlaybackFormatErrors.undecodableVideo(video) != null && p != null) {
            LimeLog.warning("depth3d: no decoder for the video (" + firstVideo.sampleMimeType + ")");
            p.setPlayWhenReady(false);
            handlePlaybackFailure(androidx.media3.exoplayer.ExoPlaybackException.createForRenderer(
                    new IllegalStateException("no decoder for " + firstVideo.sampleMimeType),
                    "video", 0, firstVideo, C.FORMAT_UNSUPPORTED_SUBTYPE, false,
                    PlaybackException.ERROR_CODE_DECODING_FORMAT_UNSUPPORTED));
            return true;
        }
        String silent = com.limelight.local.media.PlaybackFormatErrors.undecodableAudio(audio);
        MediaItem item = p != null ? p.getCurrentMediaItem() : null;
        if (silent != null && item != null && item != undecodableAudioNoticed) {
            undecodableAudioNoticed = item;
            LimeLog.warning("depth3d: no decoder for any audio track (" + silent + ")");
            notice(silent.isEmpty()
                    ? getString(R.string.player_notice_audio_silent)
                    : getString(R.string.player_notice_audio_silent_named, silent), null);
        }
        return false;
    }

    private void handlePlaybackFailure(Throwable error) {
        String srcName = pluginSession != null ? pluginSession.getSourceName() : "";
        boolean needsPermReconfirm = pluginSession != null && pluginSession.getNeedsPermissionReconfirm();
        Uri data = getIntent().getData();
        PlayerErrorUi ui = PluginPlayerSession.formatPlayerError(
                this, error, sourceKind, srcName, needsPermReconfirm, data != null ? data.toString() : null);
        errored = true;
        errorReason = ui.getReason();
        errorCanRetry = ui.getCanRetry();
        // Retrying a quality the source refuses is pointless when another one is on offer
        errorSwitchQuality = ui.getSwitchQuality() && qualitySwitcher != null && qualitySwitcher.hasOtherChoice();
        notice(errorReason, null);
        releasePictureHold();
        probed.countDown();
        tickBar();
    }

    /**
     * The current file's tracks are in (or it failed): the picture may show. Queued on the
     * palette's worker behind the reseed the tracks asked for, so the session has heard how the
     * picture goes up before it is let go.
     */
    private void releasePictureHold() {
        pictureShapeKnown = true;
        postToPaletteWorker(() -> {
            XrRenderer r = renderer;
            if (r != null && pictureShapeKnown) {
                r.setPictureHold(false);
            }
        });
    }

    private boolean isRefreshInFlight() {
        return refreshCoordinator != null && refreshCoordinator.isRefreshInFlight();
    }

    private PluginRefreshCoordinator createPluginRefreshCoordinator() {
        return new PluginRefreshCoordinator(new PluginRefreshCoordinator.Host() {
            @Override
            public boolean isDestroyedOrFinishing() {
                return LocalPlayerXR.this.isDestroyedOrFinishing();
            }

            @Override
            public boolean isReady() {
                return ready;
            }

            @Override
            public boolean isErrored() {
                return errored;
            }

            @Override
            public long currentPositionMs() {
                return position();
            }

            @Override
            public long computeResumePositionMs() {
                return PluginPlayerLaunch.computeRetryPositionMs(position(), lastKnownPositionMs, startMs);
            }

            @Override
            public boolean shouldProactiveRefresh() {
                // A quality switch replaces the stream anyway; refresh once it has settled.
                return pluginSession != null && pluginSession.shouldProactiveRefresh()
                        && (qualitySwitcher == null || !qualitySwitcher.isBusy());
            }

            @Override
            public boolean canAttemptReactiveRefresh(Integer httpCode) {
                return pluginSession != null && pluginSession.canAttemptAutoRefresh(httpCode);
            }

            @Override
            public void requestRefreshAsync(
                    long resumePosMs, Integer httpCode, PluginPlayerSession.RefreshCallback callback) {
                if (pluginSession != null) {
                    pluginSession.refreshAsync(resumePosMs, httpCode, wantPlay, callback);
                } else {
                    callback.onNoRefreshNeeded();
                }
            }

            @Override
            public void onBridgesRefreshStarted() {
                if (danmakuBridge != null) {
                    danmakuBridge.onPluginRefreshStarted();
                }
                if (subtitleBridge != null) {
                    subtitleBridge.onPluginRefreshStarted();
                }
            }

            @Override
            public void showRefreshingNotice() {
                notice(getString(com.limelight.R.string.plugin_player_refreshing), null);
            }

            @Override
            public void onRefreshedMediaReady(LoadedPluginMedia media, long effectiveStartMs) {
                ExoPlayer p = player;
                if (p == null || LocalPlayerXR.this.isDestroyedOrFinishing()) {
                    return;
                }
                if (media.getDurationMs() != null && media.getDurationMs() > 0L) {
                    fallbackDurationMs = media.getDurationMs();
                }
                errored = false;
                errorReason = null;
                ready = false;
                startMs = effectiveStartMs;
                SubtitleSessionManager sm = subtitleManager;
                if (sm != null) {
                    sm.bindPluginExternalSubtitles(media.getExternalSubtitles(), true);
                }
                if (qualitySwitcher != null) {
                    qualitySwitcher.onRefreshed(media.getQualities(), media.getSelectedQualityId());
                }
                p.setMediaSource(media.getMediaSource());
                p.prepare();
                tickBar();
            }

            @Override
            public void onReactiveFailure(Throwable error) {
                handlePlaybackFailure(error);
            }
        });
    }

    /** Drives the palette's 清晰度 row during plugin playback; see {@link PluginQualitySwitcher}. */
    private PluginQualitySwitcher<PreparedQualitySwitch> createQualitySwitcher() {
        return new PluginQualitySwitcher<>(new PluginQualitySwitcher.Host<PreparedQualitySwitch>() {
            @Override
            public boolean isGone() {
                return LocalPlayerXR.this.isDestroyedOrFinishing() || pluginSession == null || player == null;
            }

            @Override
            public boolean isPlaybackErrored() {
                return errored;
            }

            @Override
            public boolean canSwapNow() {
                return ready && !errored && !isRefreshInFlight();
            }

            @Override
            public long positionMs() {
                return position();
            }

            @Override
            public void prepare(String qualityId, long positionMs,
                                PluginQualitySwitcher.Prepared<PreparedQualitySwitch> done) {
                PluginPlayerSession s = pluginSession;
                if (s == null) {
                    done.onResult(null, null);
                    return;
                }
                s.prepareQualitySwitchAsync(qualityId, positionMs, new PluginPlayerSession.QualitySwitchCallback() {
                    @Override
                    public void onPrepared(PreparedQualitySwitch prepared) {
                        done.onResult(prepared, null);
                    }

                    @Override
                    public void onFailed(Throwable error) {
                        done.onResult(null, error);
                    }

                    @Override
                    public void onDiscarded() {
                        // A newer load reset the switcher; the session released the stream.
                    }
                });
            }

            @Override
            public String qualityIdOf(PreparedQualitySwitch prepared) {
                return prepared.getQualityId();
            }

            @Override
            public List<QualityOption> qualitiesOf(PreparedQualitySwitch prepared) {
                return prepared.getMedia().getQualities();
            }

            @Override
            public long swapTo(PreparedQualitySwitch prepared) {
                long pos = position();
                swapPluginMedia(prepared.getMedia(), pos);
                return pos;
            }

            @Override
            public boolean commit(PreparedQualitySwitch prepared) {
                PluginPlayerSession s = pluginSession;
                return s != null && s.commitQualitySwitch(prepared, position(), duration(), playing());
            }

            @Override
            public void abandon(PreparedQualitySwitch prepared, long positionMs) {
                PluginPlayerSession s = pluginSession;
                if (s != null) {
                    s.abandonQualitySwitch(prepared, positionMs);
                }
            }

            @Override
            public void reloadWith(String qualityId) {
                reloadPlugin(qualityId);
            }

            @Override
            public void rollBack(long positionMs, PluginQualitySwitcher.RollbackCallback callback) {
                PluginPlayerSession s = pluginSession;
                if (s == null) {
                    callback.onFailed(new SourceUnsupportedException("当前没有正在播放的内容。"));
                    return;
                }
                s.rebuildCommittedAsync(positionMs, wantPlay, new PluginPlayerSession.LoadCallback() {
                    @Override
                    public void onLoaded(LoadedPluginMedia media) {
                        if (callback.isCurrent()) {
                            swapPluginMedia(media, positionMs);
                        }
                    }

                    @Override
                    public void onFailed(Throwable error) {
                        callback.onFailed(error);
                    }

                    @Override
                    public void onDiscarded() {
                        // A newer load replaced the item; the rollback is no longer current.
                    }
                });
            }

            @Override
            public void failPlayback(Throwable error) {
                handlePlaybackFailure(error);
            }

            @Override
            public String describeError(Throwable error) {
                String srcName = pluginSession != null ? pluginSession.getSourceName() : "";
                return PluginPlayerSession.formatPlayerError(
                        LocalPlayerXR.this, error, sourceKind, srcName, false).getReason();
            }

            @Override
            public void showNotice(String text, String more) {
                notice(text, more);
            }

            @Override
            public void publishLoading() {
                postToPaletteWorker(() -> {
                    if (palette != null) {
                        palette.clearQualityOptions();
                        redrawPaletteIfAttachedOnWorker();
                    }
                });
            }

            @Override
            public void publishUnavailable() {
                postToPaletteWorker(() -> {
                    if (palette != null) {
                        palette.setQualityUnavailable();
                        redrawPaletteIfAttachedOnWorker();
                    }
                });
            }

            @Override
            public void publishApplying(String qualityId) {
                postToPaletteWorker(() -> {
                    if (palette != null) {
                        palette.onQualityApplying(qualityId);
                        redrawPaletteIfAttachedOnWorker();
                    }
                });
            }

            @Override
            public void publishOptions(List<PaletteQualityOption> options, String activeId, String defaultId) {
                postToPaletteWorker(() -> {
                    if (palette != null) {
                        palette.setQualityOptions(options, activeId, defaultId);
                        redrawPaletteIfAttachedOnWorker();
                    }
                });
            }

            @Override
            public void publishSettled(String requestedId, String activeId, List<PaletteQualityOption> options) {
                postToPaletteWorker(() -> {
                    if (palette != null) {
                        palette.onQualitySettled(requestedId, activeId, options);
                        redrawPaletteIfAttachedOnWorker();
                    }
                });
            }

            @Override
            public void postDelayed(Runnable task, long delayMs) {
                main.postDelayed(task, delayMs);
            }

            @Override
            public void removeCallbacks(Runnable task) {
                main.removeCallbacks(task);
            }
        }, buildPaletteStrings());
    }

    private void redrawPaletteIfAttachedOnWorker() {
        XrRenderer xr = renderer;
        if (xr != null) {
            redrawPaletteOnWorker(xr);
        }
    }

    /**
     * Replaces the playing plugin stream with another quality of the same item (or the
     * previous quality after a failed switch). Position, play/pause, subtitles, danmaku
     * and 3D settings carry over; the saved subtitle/audio choice is applied again once
     * the new stream's tracks are known.
     */
    private void swapPluginMedia(LoadedPluginMedia media, long positionMs) {
        ExoPlayer p = player;
        if (p == null || isDestroyedOrFinishing()) {
            return;
        }
        if (media.getDurationMs() != null && media.getDurationMs() > 0L) {
            fallbackDurationMs = media.getDurationMs();
        }
        if (danmakuBridge != null) {
            danmakuBridge.onPluginRefreshStarted();
        }
        if (subtitleBridge != null) {
            subtitleBridge.onPluginRefreshStarted();
        }
        errored = false;
        errorReason = null;
        ready = false;
        // Not a new item: READY skips the start-of-playback cues, and the session keeps
        // its shape (a relaunch would lose the in-memory choice)
        qualitySwapPending = true;
        checkShape = false;
        startMs = 0;
        if (positionMs > 0) {
            lastKnownPositionMs = positionMs;
        }
        SubtitleSessionManager sm = subtitleManager;
        if (sm != null) {
            sm.bindPluginExternalSubtitles(media.getExternalSubtitles(), true);
        }
        postToPaletteWorker(() -> {
            savedSubOverrideApplied = false;
            savedAudOverrideApplied = false;
        });
        if (media.isLive()) {
            p.setMediaSource(media.getMediaSource());
        } else {
            p.setMediaSource(media.getMediaSource(), positionMs);
        }
        p.prepare();
        tickBar();
    }

    private void retryCurrentPlayback() {
        ExoPlayer p = player;
        if (p == null) {
            return;
        }
        long resumePos = PluginPlayerLaunch.computeRetryPositionMs(position(), lastKnownPositionMs, startMs);
        if (PluginHostGuards.isPluginSource(sourceKind)) {
            // The quality kept for the item being retried: none when that item never loaded
            PluginLaunchArgs parsed = PluginPlayerLaunch.parseIntent(getIntent());
            reloadPlugin(qualitySwitcher != null && parsed != null
                    ? qualitySwitcher.qualityForRetry(parsed.getItemId()) : null);
        } else {
            if (sourceKind == SourceKind.SMB) {
                SmbClientPool.onUserRetry(); // the user asked again: a refused login may be tried once more
            }
            startMs = resumePos;
            lastKnownPositionMs = resumePos;
            errored = false;
            errorReason = null;
            wantPlay = true;
            if (resumePos > 0) {
                p.seekTo(resumePos);
            }
            p.prepare();
            if (ready && surfaceSet) {
                p.setPlayWhenReady(true);
            }
        }
        tickBar();
    }

    /** Loads the plugin item of the current intent again at the live position, asking for [quality] (null: the plugin's choice). */
    private void reloadPlugin(String quality) {
        long resumePos = PluginPlayerLaunch.computeRetryPositionMs(position(), lastKnownPositionMs, startMs);
        PluginLaunchArgs parsed = PluginPlayerLaunch.parseIntent(getIntent());
        loadPlugin(parsed != null ? PluginPlayerLaunch.withResumePosition(parsed, resumePos) : null, quality);
    }

    /** Error strip, source refused this quality: open the palette on the 清晰度 row (a choice there reloads). */
    private void openQualityRow() {
        XrRenderer xr = renderer;
        if (xr == null) {
            // No palette to choose in: load the item again with the next quality on offer.
            String next = qualitySwitcher != null ? qualitySwitcher.nextChoice() : null;
            if (next != null) {
                qualitySwitcher.request(next);
            } else {
                retryCurrentPlayback();
            }
            return;
        }
        postToPaletteWorker(() -> {
            if (palette != null && palette.showQualityRow().getChanged()) {
                redrawPaletteIfAttachedOnWorker();
            }
        });
        if (!paletteOpenUi) {
            // Opens only: the bar's own palette button toggles a palette pinned in front
            xr.openPaletteFromBar();
        }
        xr.playClickSound();
    }

    private final Player.Listener events = new Player.Listener() {
        @Override
        public void onTimelineChanged(Timeline timeline, int reason) {
            ExoPlayer p = player;
            if (p != null && alignRenderersFactory != null) {
                alignRenderersFactory.setLiveStream(p.isCurrentMediaItemLive());
            }
        }

        @Override
        public void onPlaybackStateChanged(int state) {
            ExoPlayer p = player;
            if (p == null) {
                return;
            }
            if (alignRenderersFactory != null) {
                alignRenderersFactory.setLiveStream(p.isCurrentMediaItemLive());
            }
            audioRetry.onPlaybackStateChanged(state);
            if (state == Player.STATE_READY && !ready) {
                ready = true;
                final boolean afterSwap = qualitySwapPending;
                qualitySwapPending = false;
                if (pluginSession != null) {
                    pluginSession.markPlaybackReady();
                }
                long d = duration();
                // A resume point in the last seconds would only loop round to the start
                boolean nearEnd = castId == 0 && d > 0 && startMs >= d - 5000;
                long resolvedStartMs = (startMs > 0 && !nearEnd) ? startMs : position();
                if (startMs > 0 && !nearEnd) {
                    p.seekTo(startMs);
                }
                if (surfaceSet) {
                    XrRenderer xrReady = renderer;
                    if (xrReady != null && !afterSwap) {
                        xrReady.notifyPalettePlaybackStart();
                    }
                    if (!afterSwap && !showImmersiveNotice(renderer)) {
                        // The screen's gesture hint is for a screen, which a round picture has not
                        tryShowFirstTimeGestureHint(renderer);
                    }
                    p.setPlayWhenReady(wantPlay);
                    if (wantPlay && PluginHostGuards.isPluginSource(sourceKind) && pluginSession != null) {
                        pluginSession.reportStartAsync(position(), duration());
                    }
                }
                if (danmakuBridge != null) {
                    float spd = p.getPlaybackParameters().speed;
                    boolean actuallyPlaying = surfaceSet && wantPlay && !errored;
                    danmakuBridge.onPlayerReady(resolvedStartMs, actuallyPlaying, spd);
                }
                if (subtitleBridge != null) {
                    float spd = p.getPlaybackParameters().speed;
                    boolean actuallyPlaying = surfaceSet && wantPlay && !errored;
                    subtitleBridge.onPlayerReady(resolvedStartMs, actuallyPlaying, spd);
                }
                if (qualitySwitcher != null) {
                    qualitySwitcher.onPlayerReady();
                }
            } else if (state == Player.STATE_BUFFERING && ready && !audioRetry.isQuiet()
                    && (PluginHostGuards.isPluginSource(sourceKind) || isHttp(getIntent().getData())
                            || SmbDataSource.Companion.isSmb(getIntent().getData()))) {
                notice(getString(com.limelight.R.string.player_buffering), null);
            } else if (state == Player.STATE_ENDED) {
                saveProgress();
                qualitySwapPending = false;
                if (qualitySwitcher != null) {
                    qualitySwitcher.onPlaybackEnded();
                }
                if (PluginHostGuards.isPluginSource(sourceKind) && pluginSession != null) {
                    long d = duration();
                    pluginSession.reportFinishAsync(d > 0 ? d : position(), d);
                }
            }
            if (danmakuBridge != null && ready) {
                danmakuBridge.onPlaybackUpdate(
                        position(), state, p.getPlayWhenReady(), errored, p.getPlaybackParameters().speed);
            }
            if (subtitleBridge != null && ready) {
                subtitleBridge.onPlaybackUpdate(
                        position(), state, p.getPlayWhenReady(), errored, p.getPlaybackParameters().speed);
            }
            tickBar();
        }

        @Override
        public void onIsPlayingChanged(boolean isPlaying) {
            ExoPlayer p = player;
            // Always forward playback pause state to depth post-processing (static-overlay
            // detector) regardless of whether per-frame depth alignment is enabled.
            DepthPlaybackSignals.dispatchPlayingChanged(renderer, isPlaying);
            if (danmakuBridge != null && p != null) {
                danmakuBridge.onPlaybackUpdate(
                        position(), p.getPlaybackState(), p.getPlayWhenReady(), errored,
                        p.getPlaybackParameters().speed);
            }
            if (subtitleBridge != null && p != null) {
                subtitleBridge.onPlaybackUpdate(
                        position(), p.getPlaybackState(), p.getPlayWhenReady(), errored,
                        p.getPlaybackParameters().speed);
            }
            if (!PluginHostGuards.isPluginSource(sourceKind) || pluginSession == null || !ready) {
                return;
            }
            if (p == null) {
                return;
            }
            if (isPlaying) {
                pluginSession.reportStartAsync(position(), duration());
            } else if (p.getPlaybackState() != Player.STATE_ENDED && !errored && !isRefreshInFlight()) {
                pluginSession.reportPauseAsync(position(), duration());
            }
        }

        @Override
        public void onPositionDiscontinuity(Player.PositionInfo oldPosition,
                                            Player.PositionInfo newPosition,
                                            int reason) {
            boolean isSeekOrTransition = reason == Player.DISCONTINUITY_REASON_SEEK
                    || reason == Player.DISCONTINUITY_REASON_SEEK_ADJUSTMENT
                    || reason == Player.DISCONTINUITY_REASON_AUTO_TRANSITION;
            // Always notify depth post-processing of seeks/transitions regardless of
            // whether per-frame depth alignment is enabled.
            DepthPlaybackSignals.dispatchDiscontinuity(renderer, isSeekOrTransition);
        }

        @Override
        public void onCues(CueGroup cueGroup) {
            SubtitleSessionManager sm = subtitleManager;
            if (sm != null) {
                sm.onEmbeddedCues(cueGroup);
            }
        }

        @Override
        public void onTracksChanged(Tracks tracks) {
            latestTracks = tracks;
            updatePaletteTracksFromExo(tracks);
            if (checkUndecodableTracks(tracks)) {
                releasePictureHold();
                return;
            }
            Format shapeFormat = videoFormat(tracks);
            if (shapeFormat != null) {
                noteContainerShape(shapeFormat);
            }
            if (!tracks.isEmpty()) {
                releasePictureHold();
            }
            if (tracks.isEmpty() || probed.getCount() == 0) {
                return;
            }
            Format f = videoFormat(tracks);
            if (f != null && f.width > 0 && f.height > 0) {
                boolean turned = f.rotationDegrees == 90 || f.rotationDegrees == 270;
                probeW = turned ? f.height : f.width;
                probeH = turned ? f.width : f.height;
                probeFps = f.frameRate;
            }
            probed.countDown();
        }

        @Override
        public void onVideoSizeChanged(VideoSize size) {
            if (size.width > 0 && size.height > 0) {
                DepthPlaybackSignals.dispatchVideoSizeChanged(renderer, size.width, size.height);
                if (sessionW <= 0 || sessionH <= 0) {
                    sessionW = size.width;
                    sessionH = size.height;
                }
                postToPaletteWorker(() -> syncSubtitleContextOnWorker());
            }
            if (!checkShape || size.width <= 0 || size.height <= 0 || sessionW <= 0 || sessionH <= 0) {
                return;
            }
            checkShape = false;
            // Round the viewer the session sizes its picture to the film itself
            StereoSourceFormat known = PaletteTrackManager.resolveInitialSourceFormat(
                    savedVideoSourceOverride, sourceShape.current().getFormat());
            boolean round = activeSourceFormatUi.isImmersive() || known.isImmersive();
            if (relaunchForSize(size.width, size.height, sessionW, sessionH, round,
                    getIntent().getBooleanExtra(EXTRA_RELAUNCHED, false))) {
                relaunch();
            }
        }

        @Override
        public void onPlayerError(PlaybackException e) {
            if (pluginLoadPending) {
                // The stopped stream of the item being replaced: nothing of it is shown any more.
                LimeLog.info("depth3d: ignored a player error of the stream a plugin load replaces");
                return;
            }
            long curPos = position();
            if (curPos > 0) {
                lastKnownPositionMs = curPos;
            }
            if (retryAudioWithFfmpeg(e)) {
                return;
            }
            if (PluginHostGuards.isPluginSource(sourceKind) && pluginSession != null) {
                if (qualitySwitcher != null && qualitySwitcher.onPlayerError(e)) {
                    return;
                }
                Integer httpCode = PluginPlayerSession.extractHttpStatusCode(e);
                if (refreshCoordinator != null && refreshCoordinator.tryTriggerReactiveRefresh(httpCode, e)) {
                    return;
                }
                LimeLog.warning("depth3d: plugin playback error: " + e.getErrorCodeName());
                handlePlaybackFailure(e);
                return;
            }
            LimeLog.warning("depth3d: cannot play " + getIntent().getData() + ": " + e);
            handlePlaybackFailure(e);
        }
    };

    // A headset audio decoder that failed on a format FFmpeg decodes: FFmpeg gets the track, at
    // the same place, with no error shown and no 「缓冲中」 (once per format and item, see
    // PlatformAudioDecoders and PlatformAudioRetry)
    private boolean retryAudioWithFfmpeg(PlaybackException e) {
        ExoPlayer p = player;
        Format format = p != null ? audioRetry.onPlayerError(e) : null;
        if (format == null) {
            return false;
        }
        LimeLog.warning("depth3d: the headset's " + format.sampleMimeType + " decoder failed ("
                + e.getErrorCodeName() + ": " + e.getCause() + "), playing that audio with FFmpeg");
        p.seekTo(position());
        p.prepare();
        return true;
    }

    private static Format videoFormat(Tracks tracks) {
        Format any = null;
        for (Tracks.Group g : tracks.getGroups()) {
            if (g.getType() != C.TRACK_TYPE_VIDEO) {
                continue;
            }
            for (int i = 0; i < g.length; i++) {
                if (g.isTrackSelected(i)) {
                    return g.getTrackFormat(i);
                }
                if (any == null) {
                    any = g.getTrackFormat(i);
                }
            }
        }
        return any;
    }

    // ---- The picture's shape: flat, 左右 / 上下, or round the viewer (ImmersiveFormat.kt) ----

    /**
     * Takes in more of what is known about the picture. When that changes what 自动 picks the
     * palette is seeded again, on its worker, from the latest of it.
     */
    private void noteSourceShape(kotlin.jvm.functions.Function1<SourceShapeInputs, SourceShapeInputs> change) {
        noteSourceShape(sourceShape.getVideo(), change);
    }

    // As above, for what was looked up for one video (SourceShapeTracker.video): dropped when
    // another has started since
    private void noteSourceShape(int forVideo,
                                 kotlin.jvm.functions.Function1<SourceShapeInputs, SourceShapeInputs> change) {
        SourceShapeDefaults d = sourceShape.update(forVideo, change);
        if (d == null) {
            return;
        }
        if (renderer == null) {
            // What the session about to start starts with; once it is up the palette, which
            // also has the viewer's choices made since, says (on its worker)
            activeSourceFormatUi = PaletteTrackManager.resolveInitialSourceFormat(
                    savedVideoSourceOverride, d.getFormat());
        }
        postToPaletteWorker(this::reseedSourceShapeOnWorker);
    }

    // The container's own spatial metadata (MP4 sv3d / st3d, Matroska Projection / StereoMode)
    private void noteContainerShape(Format f) {
        final SourceShapeClue clue = SourceShape.fromContainer(f.projectionData, f.stereoMode);
        boolean turned = f.rotationDegrees == 90 || f.rotationDegrees == 270;
        final int w = turned ? f.height : f.width;
        final int h = turned ? f.width : f.height;
        noteSourceShape(in -> in.withContainer(clue).withFrame(w, h));
    }

    private void reseedSourceShapeOnWorker() {
        if (palette == null) {
            return;
        }
        StereoSourceFormat beforeFormat = palette.getEffectiveSourceFormat();
        ImmersiveMode beforeMode = palette.immersiveMode();
        palette.seedSourceShape(sourceShape.current());
        activeSourceFormatUi = palette.getEffectiveSourceFormat();
        ImmersiveMode mode = palette.immersiveMode();
        boolean changed = beforeFormat != activeSourceFormatUi || !beforeMode.equals(mode);
        if (changed) {
            LimeLog.info("depth3d: the picture's shape is now " + activeSourceFormatUi
                    + (mode.isImmersive() ? " " + mode.getLayout() : ""));
            updateTransportBarAspect();
            syncDanmakuContextOnWorker();
            syncSubtitleContextOnWorker();
        }
        XrRenderer xr = renderer;
        if (xr != null) {
            if (changed) {
                applyPaletteStereoOnWorker(xr);
            }
            redrawPaletteOnWorker(xr);
        }
    }

    // What the session starts with, before the palette's worker has said
    private ImmersiveMode startImmersiveMode() {
        StereoSourceFormat f = activeSourceFormatUi;
        ImmersiveLayout saved = savedVideoImmersiveLayout;
        return ImmersiveMode.of(f, saved != null ? saved : sourceShape.current().layoutFor(f));
    }

    private SourceShapeClue shapeNameClue(String displayName) {
        return SourceShape.fromNames(displayName, shapeFileName, shapeTitle);
    }

    // A picked file's own name: a content:// address says only its id
    private String displayNameOf(Uri uri) {
        if (uri == null || !ContentResolver.SCHEME_CONTENT.equals(uri.getScheme())) {
            return null;
        }
        try (android.database.Cursor c = getContentResolver().query(
                uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int i = c.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                return i >= 0 ? c.getString(i) : null;
            }
        } catch (RuntimeException e) {
            LimeLog.info("depth3d: no display name for the picked file: " + e.getClass().getSimpleName());
        }
        return null;
    }

    /**
     * As a video is ready: says 自动 put it round the viewer, and how to bring its middle to the
     * front, the first time a run of the app does that with each projection
     * ({@link ImmersiveNoticePolicy}). True while the picture is round, so the screen's own hint
     * stays back.
     */
    private boolean showImmersiveNotice(XrRenderer r) {
        StereoSourceFormat f = activeSourceFormatUi;
        if (!f.isImmersive()) {
            return false;
        }
        if (immersiveNoticePending && savedVideoSourceOverride == null && r != null) {
            immersiveNoticePending = false;
            if (ImmersiveNoticePolicy.PROCESS.take(f)) {
                r.showNotice(getString(f == StereoSourceFormat.VR360
                                ? R.string.imm_notice_title_360 : R.string.imm_notice_title_180),
                        getString(R.string.imm_notice_sub));
            } else {
                LimeLog.info("depth3d: immersive notice already said this run for " + f);
            }
        }
        return true;
    }

    private ImmersiveStrings buildImmersiveStrings() {
        return new ImmersiveStrings(
                getString(R.string.imm_palette_source_180),
                getString(R.string.imm_palette_source_360),
                getString(R.string.imm_palette_row_layout),
                getString(R.string.imm_palette_layout_mono),
                getString(R.string.imm_palette_layout_sbs),
                getString(R.string.imm_palette_layout_ou),
                getString(R.string.imm_palette_strength_reason),
                getString(R.string.imm_palette_row_display),
                getString(R.string.imm_palette_display_standard),
                getString(R.string.imm_palette_display_compat),
                getString(R.string.imm_palette_display_hint),
                getString(R.string.imm_palette_screen_reason),
                getString(R.string.imm_palette_environment_reason),
                getString(R.string.imm_palette_danmaku_hidden),
                getString(R.string.imm_toast_danmaku_hidden),
                buildComfortStrings());
    }

    private ImmersiveComfortStrings buildComfortStrings() {
        return new ImmersiveComfortStrings(
                getString(R.string.imm_comfort_tab),
                getString(R.string.imm_comfort_row_ui_dist),
                getString(R.string.imm_comfort_row_parallax),
                getString(R.string.imm_comfort_row_vertical),
                getString(R.string.imm_comfort_row_pitch),
                getString(R.string.imm_comfort_row_roll),
                getString(R.string.imm_comfort_row_dim),
                getString(R.string.imm_comfort_more),
                getString(R.string.imm_comfort_back),
                getString(R.string.imm_comfort_mono_reason),
                getString(R.string.imm_comfort_none),
                getString(R.string.imm_comfort_parallax_near),
                getString(R.string.imm_comfort_parallax_far),
                getString(R.string.imm_comfort_vertical_up),
                getString(R.string.imm_comfort_vertical_down),
                getString(R.string.imm_comfort_pitch_up),
                getString(R.string.imm_comfort_pitch_down),
                getString(R.string.imm_comfort_roll_cw),
                getString(R.string.imm_comfort_roll_ccw),
                getString(R.string.imm_comfort_dim_off));
    }

    // A notice now, or once the session is up to show it
    private void notice(String text, String more) {
        XrRenderer r = renderer;
        if (r != null && surfaceSet) {
            r.showNotice(text, more);
        } else {
            pendingNotice = text;
            pendingMore = more;
        }
    }

    /**
     * Whether a new picture starts the session again: another shape than the session's screen,
     * or a flat one much bigger than the session's (shown at the session's size it would be
     * soft). Round the viewer the session sizes its picture to the film itself. Once a launch.
     */
    static boolean relaunchForSize(int newW, int newH, int sessW, int sessH,
                                   boolean round, boolean relaunched) {
        if (relaunched || newW <= 0 || newH <= 0 || sessW <= 0 || sessH <= 0) {
            return false;
        }
        float off = (newW / (float) newH) / (sessW / (float) sessH);
        if (Math.abs(off - 1f) > SHAPE_SLACK) {
            return true;
        }
        return !round && (long) newW * newH > SIZE_GROWTH_SLACK * ((long) sessW * sessH);
    }

    // The session's screen has the shape it started with: a cast or plugin stream of another
    // shape gets a session of its own, at the same place in the video
    // (or a flat one much bigger than it)
    private void relaunch() {
        LimeLog.info("depth3d: the picture is another shape or much bigger, starting the session again");
        Intent nextIntent = new Intent(this, LocalPlayerXR.class)
                .putExtras(getIntent())
                .putExtra(EXTRA_RELAUNCHED, true)
                .putExtra(EXTRA_START_MS, position())
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        if (getIntent().getData() != null) {
            nextIntent.setData(getIntent().getData());
        }
        relaunch = nextIntent;
        finish();
    }

    enum NewIntentAction {
        REJECT,
        RELAUNCH,
        ACCEPT
    }

    // S8: Pure classification for onNewIntent so awaitingAllFilesSettingsReturn is cleared ONLY
    // when the incoming playback item is actually accepted (never on early returns / rejections).
    static NewIntentAction classifyNewIntent(boolean hasPlayer, boolean hasRelaunch,
                                             boolean castRejected, boolean incomingIsPlugin,
                                             boolean hasDataUri, boolean currentIsPlugin) {
        if (!hasPlayer || hasRelaunch || castRejected) {
            return NewIntentAction.REJECT;
        }
        if (!incomingIsPlugin && !hasDataUri) {
            return NewIntentAction.REJECT;
        }
        if (incomingIsPlugin != currentIsPlugin) {
            return NewIntentAction.RELAUNCH;
        }
        return NewIntentAction.ACCEPT;
    }

    static boolean nextAwaitingAllFilesAfterNewIntent(boolean currentAwaiting,
                                                      NewIntentAction action) {
        return action == NewIntentAction.ACCEPT ? false : currentAwaiting;
    }

    // A new film or cast while this is up plays here, in place of the last
    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        ExoPlayer p = player;
        if (p == null || relaunch != null) {
            return;
        }
        if (PrivacyLaunchGate.interceptIfLocked(this, intent)) {
            return;
        }
        final PluginLaunchArgs incomingPlugin;
        try {
            incomingPlugin = resolvePluginIntentOrThrow(intent);
        } catch (UnsupportedOperationException e) {
            LimeLog.warning("depth3d: rejected cast attachment on incoming plugin intent");
            notice(getString(com.limelight.R.string.plugin_cast_unsupported), null);
            Toast.makeText(this, getString(com.limelight.R.string.plugin_cast_unsupported), Toast.LENGTH_LONG).show();
            return;
        }
        boolean incomingIsPlugin = incomingPlugin != null;
        boolean currentIsPlugin = PluginHostGuards.isPluginSource(sourceKind);
        NewIntentAction action = classifyNewIntent(
                true, false, false, incomingIsPlugin,
                intent != null && intent.getData() != null, currentIsPlugin);
        if (action == NewIntentAction.REJECT) {
            return;
        }
        saveProgress();
        if (currentIsPlugin && pluginSession != null) {
            pluginSession.reportStopFireAndForget(position(), duration());
        }
        // Switching between plugin and non-plugin mode requires rebuilding ExoPlayer's data source
        if (action == NewIntentAction.RELAUNCH) {
            relaunch = new Intent(intent).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            finish();
            return;
        }
        // S8: Clear All-Files-Access settings return latch ONLY after the new item is accepted.
        awaitingAllFilesSettingsReturn = nextAwaitingAllFilesAfterNewIntent(
                awaitingAllFilesSettingsReturn, action);
        long old = castId;
        long next = intent.getLongExtra(EXTRA_CAST_ID, 0);
        if (old != next) {
            PlayerLink.detach(this, old, position(), duration(), true);
        }
        setIntent(intent);
        initPaletteForIntent(intent, false);
        latestTracks = Tracks.EMPTY;
        final Uri pickedUri = intent.getData();
        if (!incomingIsPlugin && next == 0 && pickedUri != null
                && ContentResolver.SCHEME_CONTENT.equals(pickedUri.getScheme())) {
            // A picked file's own name, as startSession reads it for the first: off the main thread
            final int shapeVideo = sourceShape.getVideo();
            postToPaletteWorker(() -> {
                String displayName = displayNameOf(pickedUri);
                if (displayName != null) {
                    noteSourceShape(shapeVideo, in -> in.withName(shapeNameClue(displayName)));
                }
            });
        }
        // The next file's picture waits for its tracks too, so a round one never shows flat
        pictureShapeKnown = false;
        XrRenderer holdXr = renderer;
        if (holdXr != null) {
            holdXr.setPictureHold(true);
        }
        if (incomingIsPlugin) {
            loadPlugin(incomingPlugin);
        } else {
            load(intent);
        }
        XrRenderer curXr = renderer;
        if (curXr != null) {
            // Q4 (§6.3): Apply 1 s raise-to-show startup cooldown on every new item / next episode
            curXr.notifyPalettePlaybackStart();
            curXr.notifyNewVideo();
            postToPaletteWorker(() -> {
                applyPaletteStereoOnWorker(curXr);
                redrawPaletteOnWorker(curXr);
            });
        }
        if (old != next) {
            guardCastAttachment(sourceKind, castId);
            PlayerLink.attach(this, castId);
        }
        checkShape = surfaceSet;
        XrRenderer r = renderer;
        if (r != null && surfaceSet) {
            r.showNotice(getString(castId != 0
                    ? com.limelight.R.string.player_opening_cast
                    : com.limelight.R.string.player_opening), title());
        }
        tickBar();
    }

    private int[] videoSize(Uri uri) {
        PluginHostGuards.requireNonPluginFrameProbe(sourceKind, null, null);
        MediaMetadataRetriever mmr = new MediaMetadataRetriever();
        android.media.MediaDataSource smbProbe = null;
        try {
            if (isHttp(uri)) {
                mmr.setDataSource(uri.toString(), headers);
            } else if (SmbDataSource.Companion.isSmb(uri)) {
                smbProbe = SmbMediaDataSource.Companion.open(getApplicationContext(), uri.toString());
                mmr.setDataSource(smbProbe);
            } else {
                mmr.setDataSource(this, uri);
            }
            int w = parse(mmr.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_WIDTH), 1920);
            int h = parse(mmr.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_HEIGHT), 1080);
            int rot = parse(mmr.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_ROTATION), 0);
            return (rot == 90 || rot == 270) ? new int[]{h, w} : new int[]{w, h};
        } catch (RuntimeException | java.io.IOException e) {
            return new int[]{1920, 1080};
        } finally {
            try {
                mmr.release();
            } catch (Exception ignored) {
            }
            closeQuietly(smbProbe);
        }
    }

    private float frameRate(Uri uri) {
        PluginHostGuards.requireNonPluginFrameProbe(sourceKind, null, null);
        MediaExtractor ex = new MediaExtractor();
        android.media.MediaDataSource smbProbe = null;
        try {
            if (SmbDataSource.Companion.isSmb(uri)) {
                smbProbe = SmbMediaDataSource.Companion.open(getApplicationContext(), uri.toString());
                ex.setDataSource(smbProbe);
            } else {
                ex.setDataSource(this, uri, headers);
            }
            for (int i = 0; i < ex.getTrackCount(); i++) {
                MediaFormat f = ex.getTrackFormat(i);
                String mime = f.getString(MediaFormat.KEY_MIME);
                if (mime != null && mime.startsWith("video/") && f.containsKey(MediaFormat.KEY_FRAME_RATE)) {
                    // Read as float first (MediaFormat may store 29.97 / 23.976 as FLOAT on API 29+,
                    // where getInteger() would throw or truncate 29.97 -> 29).
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                        Number n = f.getNumber(MediaFormat.KEY_FRAME_RATE);
                        if (n != null && n.floatValue() > 0f) {
                            return n.floatValue();
                        }
                    }
                    try {
                        float ff = f.getFloat(MediaFormat.KEY_FRAME_RATE);
                        if (ff > 0f) return ff;
                    } catch (ClassCastException ignored) {
                    }
                    return f.getInteger(MediaFormat.KEY_FRAME_RATE);
                }
            }
        } catch (Exception ignored) {
        } finally {
            ex.release();
            closeQuietly(smbProbe);
        }
        return 30f;
    }

    private static void closeQuietly(java.io.Closeable c) {
        if (c == null) return;
        try {
            c.close();
        } catch (Exception ignored) {
        }
    }

    private static boolean isHttp(Uri uri) {
        String s = uri != null ? uri.getScheme() : null;
        return "http".equals(s) || "https".equals(s);
    }

    private static int parse(String s, int fallback) {
        try {
            return s != null ? Integer.parseInt(s) : fallback;
        } catch (NumberFormatException e) {
            return fallback;
        }
    }

    private String title() {
        return getIntent().getStringExtra(EXTRA_TITLE);
    }

    private long position() {
        ExoPlayer p = player;
        return p != null ? Math.max(0, p.getCurrentPosition()) : 0;
    }

    // 0 while not known, as for a live stream
    private long duration() {
        ExoPlayer p = player;
        long d = p != null ? p.getDuration() : C.TIME_UNSET;
        if (d != C.TIME_UNSET && d > 0) {
            return d;
        }
        return Math.max(0, fallbackDurationMs);
    }

    private boolean playing() {
        ExoPlayer p = player;
        return p != null && p.getPlayWhenReady() && p.getPlaybackState() != Player.STATE_ENDED;
    }

    /**
     * The error strip's white pill, also what the play key does while it shows: switch
     * quality, else retry; nothing when the strip offers only 返回.
     */
    private void onErrorPrimary() {
        if (errorSwitchQuality) {
            openQualityRow();
        } else if (errorCanRetry) {
            retryCurrentPlayback();
        }
    }

    private void setPlaying(boolean on) {
        ExoPlayer p = player;
        if (p == null) {
            return;
        }
        wantPlay = on;
        if (on && errored) {
            onErrorPrimary();
            return;
        }
        if (on && p.getPlaybackState() == Player.STATE_ENDED) {
            p.seekTo(0);
            if (danmakuBridge != null) {
                danmakuBridge.onUserSeek(0L);
            }
            if (subtitleBridge != null) {
                subtitleBridge.onUserSeek(0L);
            }
        }
        if (ready && surfaceSet) {
            p.setPlayWhenReady(on);
        }
        if (!on) {
            saveProgress();
        }
    }

    // What the phone sees through GetPositionInfo and its events
    private void report() {
        ExoPlayer p = player;
        if (p == null || castId == 0) {
            return;
        }
        PlayerState st;
        if (errored) {
            st = PlayerState.ERROR;
        } else if (!ready || !surfaceSet) {
            st = PlayerState.LOADING;
        } else if (p.getPlaybackState() == Player.STATE_ENDED) {
            st = PlayerState.ENDED;
        } else {
            st = p.getPlayWhenReady() ? PlayerState.PLAYING : PlayerState.PAUSED;
        }
        PlayerLink.report(castId, st, position(), duration());
    }

    // ---- the phone, through PlayerLink, on the main thread ----

    @Override
    public void castPlay() {
        setPlaying(true);
        tickBar();
    }

    @Override
    public void castPause() {
        setPlaying(false);
        tickBar();
    }

    @Override
    public void castSeek(long ms) {
        ExoPlayer p = player;
        if (p == null) {
            return;
        }
        long clamped = Math.max(0, ms);
        lastKnownPositionMs = clamped;
        if (!ready) {
            startMs = clamped;
        } else {
            p.seekTo(clamped);
        }
        if (danmakuBridge != null) {
            danmakuBridge.onUserSeek(clamped);
        }
        if (subtitleBridge != null) {
            subtitleBridge.onUserSeek(clamped);
        }
        tickBar();
    }

    @Override
    public void castClose() {
        finish();
    }

    // ---- input from the session, on the frame loop thread ----

    @Override
    public void onVrButton(int button, boolean down) {
        if (button != 0) {
            return;
        }
        final float u = pointerU, v = pointerV;
        if (down) {
            main.post(() -> {
                scrubCoordinator.onBarPressStart();
                ExoPlayer p = player;
                TransportBar b = bar;
                if (p == null || b == null || errored || !p.isCurrentMediaItemSeekable()
                        || docked()) {
                    return;
                }
                float x = b.texX(u, v);
                boolean showAdj = handTrackingModeUi;
                if (!Float.isNaN(x)
                        && !TransportBar.onButton(x)
                        && !TransportBar.onAdjustButton(x, showAdj)
                        && !TransportBar.onDanmakuButton(x, showAdj, danmakuSupportedUi)) {
                    float f = TransportBar.trackFraction(x, showAdj, danmakuSupportedUi);
                    if (!Float.isNaN(f)) {
                        scrubCoordinator.startBarScrub(f, scrubListener);
                        tickBar();
                    }
                }
            });
            return;
        }
        main.post(() -> {
            ExoPlayer p = player;
            TransportBar b = bar;
            if (p == null || b == null) {
                scrubCoordinator.releaseBar(Float.NaN, 0L, false, scrubListener);
                return;
            }
            pointerMovedMs = System.currentTimeMillis();
            float x = b.texX(u, v);
            boolean showAdj = handTrackingModeUi;
            float releaseFrac = Float.isNaN(x)
                    ? Float.NaN : TransportBar.trackFraction(x, showAdj, danmakuSupportedUi);
            TransportScrubCoordinator.ReleaseAction action = scrubCoordinator.releaseBar(
                    releaseFrac, duration(), !errored && p.isCurrentMediaItemSeekable(),
                    scrubListener);
            if (action == TransportScrubCoordinator.ReleaseAction.SWALLOW_CANCELLED) {
                return;
            }
            if (action == TransportScrubCoordinator.ReleaseAction.END_SCRUB) {
                tickBar();
                return;
            }
            if (docked()) {
                // Round the viewer the bar is not drawn, its controls being on the palette's
                // dock: a press into the picture is none of the bar's
                return;
            }
            if (errored) {
                if ((errorSwitchQuality || errorCanRetry) && TransportBar.onErrorRetry(x)) {
                    onErrorPrimary();
                } else if (TransportBar.onErrorBack(x)) {
                    finish();
                }
                return;
            }
            XrRenderer xr = renderer;
            if (!Float.isNaN(x) && TransportBar.onAdjustButton(x, showAdj)) {
                if (xr != null) {
                    xr.openPaletteFromBar();
                    xr.playClickSound();
                }
                tickBar();
                return;
            }
            if (!Float.isNaN(x) && TransportBar.onDanmakuButton(x, showAdj, danmakuSupportedUi)) {
                toggleDanmakuFromUi();
                if (xr != null) {
                    xr.playClickSound();
                }
                tickBar();
                return;
            }
            float f = Float.isNaN(x) || TransportBar.onButton(x)
                    ? Float.NaN : TransportBar.trackFraction(x, showAdj, danmakuSupportedUi);
            if (!Float.isNaN(f)) {
                long d = duration();
                if (d > 0 && p.isCurrentMediaItemSeekable()) {
                    long targetMs = (long) (f * d);
                    lastKnownPositionMs = targetMs;
                    p.seekTo(targetMs);
                    if (danmakuBridge != null) {
                        danmakuBridge.onUserSeek(targetMs);
                    }
                    if (subtitleBridge != null) {
                        subtitleBridge.onUserSeek(targetMs);
                    }
                }
            } else {
                setPlaying(!playing());
            }
            tickBar();
        });
    }

    // Shown while paused, or for a while after the pointer moves; redrawn a
    // few times a second while it shows. Each round also tells a casting
    // phone where the player is, and ticks plugin expiry refresh / progress reports.
    private void tickBar() {
        if (audioRetry.quietRanOut()) events.onPlaybackStateChanged(Player.STATE_BUFFERING); // a stall after all
        main.removeCallbacks(barTick);
        ExoPlayer p = player;
        if (p == null) {
            return;
        }
        report();
        boolean on = playing();
        if (ready && !errored && !isRefreshInFlight()) {
            long curPos = position();
            if (curPos > 0) {
                lastKnownPositionMs = curPos;
            }
        }
        if (danmakuBridge != null) {
            danmakuBridge.onPlaybackUpdate(
                    position(), p.getPlaybackState(), p.getPlayWhenReady(), errored,
                    p.getPlaybackParameters().speed);
        }
        if (subtitleBridge != null) {
            subtitleBridge.onPlaybackUpdate(
                    position(), p.getPlaybackState(), p.getPlayWhenReady(), errored,
                    p.getPlaybackParameters().speed);
        }
        if (PluginHostGuards.isPluginSource(sourceKind) && pluginSession != null && ready && !errored) {
            if (refreshCoordinator != null) {
                refreshCoordinator.maybeTriggerProactiveRefresh();
            }
            if (on) {
                pluginSession.reportPeriodicIfDueAsync(position(), duration());
            }
        }
        XrRenderer r = renderer;
        TransportBar b = bar;
        // Round the viewer the bar's controls are only on the palette's dock (bar suppressed);
        // in flat local playback both the screen-attached bar and the palette dock are active.
        boolean immersiveDock = r != null && r.isImmersiveDock();
        boolean paletteDock = r != null && r.isPaletteDock();
        if (r != null && b != null && scrubCoordinator.isBarScrubbing()) {
            boolean showAdj = handTrackingModeUi;
            float sx = b.texX(pointerU, pointerV);
            if (!Float.isNaN(sx)) {
                scrubCoordinator.updateBarScrub(
                        TransportBar.trackFraction(sx, showAdj, danmakuSupportedUi));
            }
        }
        if (r != null) {
            tickDock(r, p, paletteDock, immersiveDock);
        }
        if (r != null && b != null) {
            long since = System.currentTimeMillis() - pointerMovedMs;
            boolean showAdj = handTrackingModeUi;
            if (errored) {
                // Held up: its retry and back are the way out (round the viewer the dock's)
                r.setTransportVisible(true);
                if (!immersiveDock) {
                    float x = since < BAR_LINGER_MS ? b.texX(pointerU, pointerV) : Float.NaN;
                    boolean primary = errorSwitchQuality || errorCanRetry;
                    boolean retryHot = primary && TransportBar.onErrorRetry(x);
                    boolean backHot = TransportBar.onErrorBack(x);
                    r.postTransport(b.drawError(
                            errorMessage(),
                            errorPrimaryLabel(),
                            getString(com.limelight.R.string.player_action_back),
                            primary,
                            retryHot,
                            backHot));
                }
            } else if (screenAdjusting || dmZoneDragging) {
                r.setTransportVisible(false);
            } else {
                boolean show = !on || since < BAR_LINGER_MS;
                r.setTransportVisible(show);
                if (show && !immersiveDock) {
                    float x = since < BAR_LINGER_MS ? b.texX(pointerU, pointerV) : Float.NaN;
                    boolean onBtn = !Float.isNaN(x) && TransportBar.onButton(x);
                    boolean onAdj = !Float.isNaN(x) && TransportBar.onAdjustButton(x, showAdj);
                    boolean onDm = !Float.isNaN(x) && TransportBar.onDanmakuButton(x, showAdj, danmakuSupportedUi);
                    float hover = Float.isNaN(x) || onBtn || onAdj || onDm
                            ? Float.NaN : TransportBar.trackFraction(x, showAdj, danmakuSupportedUi);
                    long dur = duration();
                    long barPosMs = scrubCoordinator.effectivePositionMs(position(), dur);
                    r.postTransport(b.draw(
                            on, (int) barPosMs, (int) dur, hover, onBtn, title(),
                            getString(R.string.vr_bar_adjust),
                            getString(R.string.vr_bar_danmaku),
                            showAdj, danmakuSupportedUi, danmakuOnUi, paletteOpenUi, onAdj, onDm));
                }
            }
        }
        main.postDelayed(barTick, BAR_TICK_MS);
    }

    private String errorMessage() {
        return errorReason != null
                ? errorReason
                : getString(com.limelight.R.string.plugin_player_error_generic);
    }

    private String errorPrimaryLabel() {
        return getString(errorSwitchQuality
                ? com.limelight.R.string.plugin_action_switch_quality
                : com.limelight.R.string.action_retry);
    }

    // Whether the bar's controls are on the palette's dock round the viewer (main thread)
    private boolean docked() {
        XrRenderer r = renderer;
        return r != null && r.isImmersiveDock();
    }

    /**
     * Each tick in local playback (both flat and immersive): draws the palette transport dock
     * ({@link #drawDock}), and in immersive mode (where the screen-attached bar is suppressed)
     * summons the palette on error and shows a pause notice when paused with the palette hidden.
     */
    private void tickDock(XrRenderer r, ExoPlayer p, boolean paletteDock, boolean immersiveDock) {
        boolean pwr = p.getPlayWhenReady();
        if (!errored) {
            dockErrorSummoned = false;
        }
        if (!paletteDock) {
            // A new dock (a new session, or swapchain unavailable) is drawn afresh
            dockPrimed = false;
            dockLastPlayWhenReady = pwr;
            if (scrubCoordinator.isDockScrubbing()) {
                endDockScrub(Float.NaN);
            }
            return;
        }
        if (immersiveDock) {
            if (errored && !dockErrorSummoned) {
                dockErrorSummoned = true;
                r.summonPalette();
            }
            if (dockLastPlayWhenReady && !pwr && !errored && ready && !paletteOpenUi
                    && p.getPlaybackState() != Player.STATE_ENDED) {
                r.showNotice(getString(R.string.imm_notice_paused),
                        getString(R.string.imm_notice_paused_sub));
            }
        }
        dockLastPlayWhenReady = pwr;
        drawDock();
    }

    /**
     * Draws the dock and posts it, on the main thread: while the palette is up, once ahead so it
     * is there the moment the palette comes, and afresh each time it opens. A sheet the same as
     * the last one posted is not drawn again.
     */
    private void drawDock() {
        // Main thread, which is the one that sets it (under life), so it reads it as it stands:
        // a redraw the render thread posted on its way out finds the dock gone
        if (destroyed) {
            return;
        }
        XrRenderer r = renderer;
        ExoPlayer p = player;
        if (r == null || p == null || !r.isPaletteDock()) {
            return;
        }
        boolean open = paletteOpenUi;
        if (open && !dockLastOpen) {
            dockForce = true;
        }
        dockLastOpen = open;
        if (dockPrimed && !open && !scrubCoordinator.isAnyScrubbing() && !dockForce) {
            return;
        }
        TransportDock d = dock;
        if (d == null) {
            d = new TransportDock();
            dock = d;
        }
        long point = dockHover;
        float hx = TransportDock.pointX(point);
        float hy = TransportDock.pointY(point);
        boolean primary = errorSwitchQuality || errorCanRetry;
        int hot = TransportDock.hotAt(hx, hy, errored, primary);
        long dur = duration();
        boolean seekable = !errored && p.isCurrentMediaItemSeekable() && dur > 0;
        if (scrubCoordinator.isDockScrubbing() && !Float.isNaN(hx)) {
            scrubCoordinator.updateDockScrub(TransportDock.scrubFraction(hx));
        }
        float scrub = scrubCoordinator.effectiveFraction();
        float hover = !scrubCoordinator.isAnyScrubbing() && seekable && hot == TransportDock.HOT_TRACK
                ? TransportDock.scrubFraction(hx) : Float.NaN;
        boolean on = playing();
        long pos = position();
        String t = errored ? null : title();
        long key = errored ? 1 : 2;
        key = key * 31 + (on ? 1 : 0);
        key = key * 31 + pos / 1000;
        key = key * 31 + (dur > 0 ? pos * 896 / dur : 0);
        key = key * 31 + dur / 1000;
        key = key * 31 + (seekable ? 1 : 0);
        key = key * 31 + hot;
        key = key * 31 + (Float.isNaN(hover) ? -1 : Math.round(hover * 2000f));
        key = key * 31 + (Float.isNaN(scrub) ? -1 : Math.round(scrub * 2000f));
        key = key * 31 + (t != null ? t.hashCode() : 0);
        key = key * 31 + (errored && errorReason != null ? errorReason.hashCode() : 0);
        key = key * 31 + (primary ? 1 : 0) + (errorSwitchQuality ? 2 : 0);
        if (dockPrimed && !dockForce && key == dockDrawKey) {
            return;
        }
        ByteBuffer buf = errored
                ? d.drawError(errorMessage(), errorPrimaryLabel(),
                        getString(com.limelight.R.string.player_action_back), primary, hot)
                : d.draw(on, pos, dur, seekable, hot, hover, scrub, t);
        if (buf != null && r.postDock(buf, seekable)) {
            dockPrimed = true;
            dockForce = false;
            dockDrawKey = key;
        }
    }

    /**
     * Render thread, each palette frame: a press on the dock (its points the palette's above
     * the top edge) to the main thread, a track press held as a drag until it lets go, and the
     * pointer on it for the highlight. A frame with nothing new compares and returns: no
     * allocation, no post, no volatile write.
     */
    private void trackDockOnRenderThread(boolean open, float hoverX, float hoverY, int clickState) {
        XrRenderer rr = renderer;
        boolean on = open && rr != null && rr.isPaletteDock()
                && TransportDock.isPalettePoint(hoverX, hoverY);
        float x = on ? hoverX : Float.NaN;
        float y = on ? TransportDock.dockY(hoverY) : Float.NaN;
        if (rtDockScrub && clickState != 2) {
            // Let go (or a pinch, a tap, which is never held): it lands where it was
            rtDockScrub = false;
            final float endX = rtDockLastX;
            main.post(() -> endDockScrub(endX));
        }
        if (clickState == 1 && on) {
            final float px = x;
            final float py = y;
            if (TransportDock.onTrackBand(px, py)) {
                rtDockScrub = true;
                rtDockLastX = px;
            }
            main.post(() -> onDockPress(px, py));
        } else if (rtDockScrub && on) {
            rtDockLastX = x;
        }
        float step = rtDockScrub ? 2f : 6f;
        boolean was = !Float.isNaN(rtDockHoverX);
        if (on != was || (on && (Math.abs(x - rtDockHoverX) >= step
                || Math.abs(y - rtDockHoverY) >= step))) {
            rtDockHoverX = x;
            rtDockHoverY = y;
            dockHover = TransportDock.packPoint(x, y);
            if (dockRedrawPending.compareAndSet(false, true)) {
                main.post(dockRedrawTask);
            }
        }
    }

    // A press on the dock, in its texels (main thread)
    private void onDockPress(float x, float y) {
        scrubCoordinator.onDockPressStart();
        ExoPlayer p = player;
        XrRenderer r = renderer;
        if (p == null || r == null || !r.isPaletteDock()) {
            return;
        }
        pointerMovedMs = System.currentTimeMillis();
        if (errored) {
            boolean primary = errorSwitchQuality || errorCanRetry;
            if (primary && TransportDock.onErrorRetry(x, y)) {
                dockFeedback(r, true);
                onErrorPrimary();
            } else if (TransportDock.onErrorBack(x, y, primary)) {
                dockFeedback(r, true);
                finish();
                return;
            }
            tickBar();
            return;
        }
        int button = TransportDock.buttonAt(x, y);
        if (button == TransportDock.HOT_PLAY) {
            dockFeedback(r, true);
            setPlaying(!playing());
        } else if (button == TransportDock.HOT_BACK || button == TransportDock.HOT_FWD) {
            boolean moved = seekBy(button == TransportDock.HOT_BACK ? -SEEK_STEP_MS : SEEK_STEP_MS);
            dockFeedback(r, moved);
        } else if (TransportDock.onTrackBand(x, y) && p.isCurrentMediaItemSeekable() && duration() > 0) {
            // Held, it follows the pointer (drawDock); let go, it lands (endDockScrub)
            scrubCoordinator.startDockScrub(TransportDock.scrubFraction(x), scrubListener);
            r.triggerPaletteHaptic(XrShared.PALETTE_HAPTIC_TICK);
        }
        tickBar();
    }

    // A drag of the dock's track let go at dock x (NaN: where it last was), or called off
    private void endDockScrub(float x) {
        ExoPlayer p = player;
        float releaseFrac = Float.isNaN(x) ? Float.NaN : TransportDock.scrubFraction(x);
        boolean canCommit = p != null && !errored && p.isCurrentMediaItemSeekable();
        TransportScrubCoordinator.ReleaseAction action = scrubCoordinator.releaseDock(
                releaseFrac, duration(), canCommit, scrubListener);
        if (action != TransportScrubCoordinator.ReleaseAction.END_SCRUB) {
            return;
        }
        if (p != null) {
            tickBar();
        }
    }

    private static void dockFeedback(XrRenderer r, boolean done) {
        r.triggerPaletteHaptic(done ? XrShared.PALETTE_HAPTIC_TICK : XrShared.PALETTE_HAPTIC_LIMIT);
        if (done) {
            r.playClickSound();
        }
    }

    /**
     * Back or on by deltaMs, held a second short of the end, the danmaku and subtitles told;
     * false where there is nothing to seek.
     */
    private boolean seekBy(long deltaMs) {
        ExoPlayer p = player;
        if (p == null || errored || !p.isCurrentMediaItemSeekable()) {
            return false;
        }
        long to = position() + deltaMs;
        long d = duration();
        if (d > 1000) {
            to = Math.min(d - 1000, to);
        }
        long clamped = Math.max(0, to);
        lastKnownPositionMs = clamped;
        p.seekTo(clamped);
        if (danmakuBridge != null) {
            danmakuBridge.onUserSeek(clamped);
        }
        if (subtitleBridge != null) {
            subtitleBridge.onUserSeek(clamped);
        }
        pointerMovedMs = System.currentTimeMillis();
        tickBar();
        return true;
    }

    @Override
    public void onVrScroll(int clicks) {
        main.post(() -> {
            ExoPlayer p = player;
            XrRenderer r = renderer;
            if (p == null || r == null || !p.isCurrentMediaItemSeekable()) {
                return;
            }
            long to = position() - (long) clicks * SEEK_STEP_MS;
            long d = duration();
            if (d > 0) {
                to = Math.min(d - 1000, to);
            }
            long clamped = Math.max(0, to);
            lastKnownPositionMs = clamped;
            p.seekTo(clamped);
            if (danmakuBridge != null) {
                danmakuBridge.onUserSeek(clamped);
            }
            if (subtitleBridge != null) {
                subtitleBridge.onUserSeek(clamped);
            }
            pointerMovedMs = System.currentTimeMillis();
            tickBar();
        });
    }

    @Override
    public void onVrExit() {
        main.post(this::finish);
    }

    // A trigger or pinch with a round picture and nothing up over it: the bar comes up for its
    // linger, as a move of the pointer would bring it over a flat screen, and the ray with it
    @Override
    public void onVrLocalSummonControls() {
        main.post(() -> {
            if (player == null) {
                return;
            }
            pointerMovedMs = System.currentTimeMillis();
            tickBar();
        });
    }

    @Override
    public void onVrLocalPlayPause() {
        main.post(() -> {
            ExoPlayer p = player;
            if (p == null || errored) {
                return;
            }
            pointerMovedMs = System.currentTimeMillis();
            setPlaying(!playing());
            tickBar();
        });
    }

    @Override
    public void onVrLocalSeek(int deltaSec) {
        if (deltaSec == 0) {
            return;
        }
        main.post(() -> {
            if (renderer != null) {
                seekBy((long) deltaSec * 1000L);
            }
        });
    }

    @Override
    public void onVrScreenAdjustChanged(boolean active) {
        screenAdjusting = active;
        XrRenderer r = renderer;
        if (active && r != null) {
            r.setTransportVisible(false);
        }
        main.post(this::tickBar);
    }

    @Override
    public void onVrLocalToggleDanmaku() {
        toggleDanmakuFromUi();
    }

    @Override
    public void onVrScreenDimensionsSaved(float fovDeg, float distM, float nominalWidthM) {
        // Through the palette mailbox, ahead of this frame's palette input: a press that landed
        // a glide edits the screen where it came to rest
        if (paletteWorkerClosed) {
            return;
        }
        if (paletteMailbox.offerSavedScreenDims(fovDeg, distM, nominalWidthM)) {
            Handler h = paletteHandler;
            if (h != null && !paletteWorkerClosed) {
                h.post(paletteDrainTask);
            }
        }
    }

    @Override
    public void onVrDepthModelUnavailable() {
        depthModelUnavailableUi = true;
        final XrRenderer r = renderer;
        if (r != null) {
            r.showNotice(getString(R.string.vr_depth_unavailable_toast), null);
        }
        postToPaletteWorker(() -> {
            if (palette != null) {
                palette.setDepthModelUnavailable(true);
                syncDanmakuContextOnWorker();
                if (r != null) {
                    applyPaletteStereoOnWorker(r);
                    redrawPaletteOnWorker(r);
                }
            }
        });
    }

    @Override
    public void onVrStereoFallbackTo2D() {
        // Native already displayed TOAST_STEREO_FALLBACK_2D; sync palette state to 2D
        // without overwriting the swapchain-fallback toast with a model-unavailable toast.
        depthModelUnavailableUi = true;
        final XrRenderer r = renderer;
        postToPaletteWorker(() -> {
            if (palette != null) {
                palette.setDepthModelUnavailable(true);
                syncDanmakuContextOnWorker();
                if (r != null) {
                    applyPaletteStereoOnWorker(r);
                    redrawPaletteOnWorker(r);
                }
            }
        });
    }

    @Override
    public void onVrDanmakuUnavailable() {
        danmakuGlUnavailableUi = true;
        DanmakuSessionManager dm = danmakuManager;
        if (dm != null) {
            dm.markGlUnavailable();
        }
        final XrRenderer r = renderer;
        if (r != null) {
            r.showNotice(getString(R.string.vr_danmaku_unavailable_toast), null);
        }
        postToPaletteWorker(() -> {
            if (palette != null) {
                palette.setDanmakuGlUnavailable(true);
                syncDanmakuPreviewOnWorker();
                if (r != null) {
                    redrawPaletteOnWorker(r);
                }
            }
        });
    }

    @Override
    public void onVrSubtitleUnavailable() {
        subtitleGlUnavailableUi = true;
        SubtitleSessionManager sm = subtitleManager;
        if (sm != null) {
            sm.markGlUnavailable();
        }
        final XrRenderer r = renderer;
        if (r != null) {
            r.showNotice(getString(R.string.vr_subtitle_unavailable_toast), null);
        }
        postToPaletteWorker(() -> {
            if (palette != null) {
                palette.setSubtitleGlUnavailable(true);
                if (r != null) {
                    redrawPaletteOnWorker(r);
                }
            }
        });
    }

    @Override
    public void onVrSubtitleSwapchainReclaimed() {
        SubtitleSessionManager sm = subtitleManager;
        if (sm != null) {
            sm.forceReuploadCurrentCue();
        }
    }

    @Override
    public void onVrContentDepthPhi(float phiDeg) {
        latestContentPhiUi = phiDeg;
        DanmakuSessionManager dm = danmakuManager;
        if (dm != null) {
            dm.offerContentPhiFromRenderThread(phiDeg);
        }
    }

    @Override
    public void onVrTransportYieldChanged(float yieldVFrac) {
        TransportBar b = bar;
        if (b != null) {
            b.setYieldVFrac(yieldVFrac);
        }
    }

    /**
     * Selects the §6.13 / F3 per-position hover hint string resource:
     * CROSS (or either ABOVE↔BELOW fallback where gap/rows are locked) shows width-only hint;
     * non-fallback ABOVE/BELOW strip shows grip + stick hint.
     */
    public static int selectDanmakuHoverHintRes(int effectivePos, int clampMask) {
        if (effectivePos == XrShared.DANMAKU_POS_SURROUND) {
            return R.string.vr_toast_dmzone_hover_hint_surround;
        }
        boolean fallback = (clampMask & (XrShared.DANMAKU_CLAMP_FALLBACK_ABOVE
                | XrShared.DANMAKU_CLAMP_FALLBACK_BELOW)) != 0;
        if (effectivePos == XrShared.DANMAKU_POS_CROSS || fallback) {
            return R.string.vr_toast_dmzone_hover_hint_cross;
        }
        return R.string.vr_toast_dmzone_hover_hint_strip;
    }

    @Override
    public void onVrDanmakuZoneDrag(boolean active, int axis, float overhangDeg, float gapDeg,
                                    int rows, boolean saved, boolean undone, boolean hover,
                                    int effectivePos, int clampMask) {
        boolean wasDragging = dmZoneDragging;
        dmZoneDragging = active;
        final XrRenderer r = renderer;
        if (active && !wasDragging && r != null) {
            r.setTransportVisible(false);
            main.post(this::tickBar);
        } else if (!active && wasDragging) {
            main.post(this::tickBar);
        }
        postToPaletteWorker(() -> {
            if (palette == null) {
                return;
            }
            if (hover && !lastDmZoneHoverOnWorker && !active
                    && globalPaletteStore != null
                    && PaletteStore.consumeDanmakuHoverHintAllowed(globalPaletteStore)
                    && r != null) {
                r.showNotice(getString(selectDanmakuHoverHintRes(effectivePos, clampMask)), null);
            }
            lastDmZoneHoverOnWorker = hover;
            if (saved) {
                palette.applyDirectZoneResult(overhangDeg, gapDeg, rows, clampMask);
                if (globalPaletteStore != null) {
                    PaletteStore.saveGlobal(globalPaletteStore, palette);
                }
                syncDanmakuContextOnWorker();
                if (r != null) {
                    redrawPaletteOnWorker(r);
                }
            } else if (undone) {
                palette.applyDirectZoneResult(overhangDeg, gapDeg, rows, clampMask);
                syncDanmakuContextOnWorker();
                if (r != null) {
                    r.showNotice(getString(R.string.vr_toast_dmzone_undone), null);
                    redrawPaletteOnWorker(r);
                }
            } else {
                palette.syncDirectZoneDrag(active, axis, overhangDeg, gapDeg, rows, clampMask);
                if (active) {
                    syncDanmakuContextOnWorker();
                }
                if (r != null) {
                    redrawPaletteOnWorker(r);
                }
            }
        });
    }

    @Override
    public void onVrSurroundDanmakuDrag(boolean active, int axis, boolean manual,
                                        float azOffsetDeg, float elevDeg, float radiusM,
                                        boolean saved, boolean undone, boolean hover,
                                        boolean resetToAuto) {
        boolean wasDragging = dmZoneDragging;
        if (active || wasDragging) {
            dmZoneDragging = active;
        }
        final XrRenderer r = renderer;
        if (active && !wasDragging && r != null) {
            r.setTransportVisible(false);
            main.post(this::tickBar);
        } else if (!active && wasDragging) {
            main.post(this::tickBar);
        }
        postToPaletteWorker(() -> {
            if (palette == null) {
                return;
            }
            if (resetToAuto) {
                palette.resetSurroundToAuto();
                if (globalPaletteStore != null) {
                    PaletteStore.saveGlobal(globalPaletteStore, palette);
                }
                syncDanmakuContextOnWorker();
                if (r != null) {
                    redrawPaletteOnWorker(r);
                }
                return;
            }
            if (hover && !lastDmZoneHoverOnWorker && !active
                    && globalPaletteStore != null
                    && PaletteStore.consumeDanmakuHoverHintAllowed(globalPaletteStore)
                    && r != null) {
                r.showNotice(getString(selectDanmakuHoverHintRes(XrShared.DANMAKU_POS_SURROUND, 0)), null);
            }
            lastDmZoneHoverOnWorker = hover;
            if (saved) {
                palette.applySurroundSphereResult(manual, azOffsetDeg, elevDeg, radiusM);
                if (globalPaletteStore != null) {
                    PaletteStore.saveGlobal(globalPaletteStore, palette);
                }
                syncDanmakuContextOnWorker();
                if (r != null) {
                    redrawPaletteOnWorker(r);
                }
            } else if (undone) {
                palette.applySurroundSphereResult(manual, azOffsetDeg, elevDeg, radiusM);
                syncDanmakuContextOnWorker();
                if (r != null) {
                    r.showNotice(getString(R.string.vr_toast_dmzone_undone), null);
                    redrawPaletteOnWorker(r);
                }
            } else {
                palette.syncSurroundSphereDrag(active, axis, manual, azOffsetDeg, elevDeg, radiusM);
                if (active) {
                    syncDanmakuContextOnWorker();
                }
                if (r != null) {
                    redrawPaletteOnWorker(r);
                }
            }
        });
    }

    /**
     * Runs on the XR render thread every frame: strictly lock-free and zero-allocation.
     * Offers raw input into [paletteMailbox] and wakes the dedicated palette worker only when
     * visual/hover state changed or a discrete input event arrived.
     */
    @Override
    public void onVrPaletteFrame(boolean open, boolean pinned, boolean handTrackingMode,
                                 boolean dimFallback, float hoverX, float hoverY,
                                 int clickState, int rowStep, boolean rowReset,
                                 int tabStep, int pageStep) {
        if (handTrackingMode != handTrackingModeUi) {
            handTrackingModeUi = handTrackingMode;
            main.post(this::tickBar);
        }
        trackDockOnRenderThread(open, hoverX, hoverY, clickState);
        if (paletteWorkerClosed) {
            return;
        }
        if (paletteMailbox.offerFromRenderThread(
                open, pinned, handTrackingMode, dimFallback,
                hoverX, hoverY, clickState, rowStep, rowReset, tabStep, pageStep)) {
            Handler h = paletteHandler;
            if (h != null && !paletteWorkerClosed) {
                h.post(paletteDrainTask);
            }
        }
    }

    @Override
    public void onVrPaletteRaiseToggled(boolean enabled, boolean showToast) {
        final XrRenderer r = renderer;
        if (showToast && r != null) {
            r.showNotice(getString(enabled ? R.string.vr_toast_raise_on : R.string.vr_toast_raise_off), null);
        }
        postToPaletteWorker(() -> {
            if (globalPaletteStore != null) {
                PaletteStore.setRaiseToShowEnabled(globalPaletteStore, enabled);
            }
        });
    }

    @Override
    public void onVrPassthroughWindowChanged(boolean enabled, boolean hasRegion, boolean editing,
                                             float cx, float cy, float cz,
                                             float width, float depth, float yawRad,
                                             int frameKind, boolean dirty, boolean commitToast) {
        final XrRenderer r = renderer;
        if (commitToast && r != null) {
            r.showNotice(getString(R.string.vr_palette_pt_window_committed_toast), null);
        }
        final String refFrame = (frameKind == XrShared.PT_WIN_FRAME_STAGE)
                ? PassthroughWindowConfig.FRAME_STAGE : PassthroughWindowConfig.FRAME_LOCAL;
        postToPaletteWorker(() -> {
            PassthroughWindowConfig cfg = new PassthroughWindowConfig(
                    enabled, hasRegion, cx, cy, cz, width, depth, yawRad, refFrame);
            ptWindowConfigOnWorker = cfg;
            if (dirty && globalPaletteStore != null) {
                PaletteStore.savePassthroughWindow(globalPaletteStore, cfg);
            }
            if (palette != null) {
                palette.syncPassthroughWindow(enabled, hasRegion, editing);
                XrRenderer cur = renderer;
                if (cur != null) {
                    redrawPaletteOnWorker(cur);
                }
            }
        });
    }

    @Override
    public void onVrPaletteUntrackedToast() {
        final XrRenderer r = renderer;
        if (r != null) {
            r.showNotice(getString(paletteOnRightHandUi
                    ? R.string.vr_toast_palette_untracked_right
                    : R.string.vr_toast_palette_untracked_left), null);
        }
    }

    @Override
    public void onVrScreenGeometryChanged(float elevDeg, float pitchDeg,
                                          float belowSubtitleReserveDeg) {
        liveScreenGeometry.updateFromRenderer(elevDeg, pitchDeg, belowSubtitleReserveDeg);
        final XrRenderer r = renderer;
        postToPaletteWorker(() -> {
            if (palette != null) {
                liveScreenGeometry.applyToPalette(palette);
                syncDanmakuContextOnWorker();
                // A9: Only attempt redraw while palette is open; PaletteRenderer.drawIfChanged
                // hashes displayed layout values (not raw elevation) so dragging stays 0-redraw
                // unless displayed fallback/rows/gap/width actually changes.
                if (r != null && palette.isOpen()) {
                    redrawPaletteOnWorker(r);
                }
            }
        });
    }

    @Override
    public void onVrPaletteLeftHandHint() {
        final XrRenderer r = renderer;
        postToPaletteWorker(() -> {
            if (globalPaletteStore != null
                    && PaletteStore.consumeLeftHandDiscoveryHint(globalPaletteStore)
                    && r != null) {
                r.showNotice(getString(paletteOnRightHandUi
                        ? R.string.vr_toast_right_hand_discovery
                        : R.string.vr_toast_left_hand_discovery), null);
            }
        });
    }

    // ---- G2 VR Quick Palette worker (single-thread confined: zero render-thread contention) ----

    private void postToPaletteWorker(Runnable r) {
        Handler h = paletteHandler;
        if (h != null && !paletteWorkerClosed) {
            h.post(r);
        }
    }

    private void drainPaletteOnWorker() {
        if (paletteWorkerClosed || palette == null) {
            return;
        }
        XrRenderer r = renderer;
        if (r == null) {
            return;
        }
        if (!paletteMailbox.drainOnWorker(paletteDrained)) {
            return;
        }
        boolean wasOpen = paletteOpenUi;
        // The 显示 panel may have switched the controller model since: the 「手模式」 row reads
        // what is drawn now, before this drain's input acts on it
        syncControllerLookOnWorker(r);
        // The screen adjust's save goes in before the input it came with (see the mailbox)
        PaletteActionResult res = PaletteMailboxKt.applyDrainedPaletteInput(palette, paletteDrained);
        if (paletteDrained.screenDimsSaved) {
            syncDanmakuContextOnWorker();
            syncSubtitleContextOnWorker();
        }
        if (res == null) {
            redrawPaletteOnWorker(r);
            return;
        }

        paletteOpenUi = palette.isOpen();
        danmakuOnUi = palette.getGlobal().getDanmakuOn();
        activeSourceFormatUi = palette.getEffectiveSourceFormat();

        if (res.getHandModeChanged()) {
            applyHandModeOnWorker(r);
        }

        redrawPaletteOnWorker(r);

        boolean editedNow = res.getStereoChanged() || res.getSourceFormatChanged()
                || res.getScreenChanged() || res.getEnvironmentChanged()
                || res.getDanmakuChanged() || res.getSubtitleStyleChanged()
                || res.getSubtitleTrackChanged() || res.getAudioTrackChanged()
                || res.getImmersiveComfortChanged() || res.getHandModeChanged()
                || res.getPtWindowToggleChanged()
                || res.getPtWindowEditCommand() != XrShared.PT_WIN_EDIT_CMD_NONE;
        if (editedNow) {
            r.markPaletteEdited();
        }
        if (res.getImmersiveComfortChanged()) {
            // Under the slider: the picture moves as it does
            applyImmersiveComfortOnWorker(r);
        }

        if (res.getStereoChanged() || res.getSourceFormatChanged()) {
            applyPaletteStereoOnWorker(r);
            if (res.getSourceFormatChanged()) {
                updateTransportBarAspect();
            }
        }
        if (res.getScreenGiantChanged()) {
            // The 巨幕 preset moves the screen as well as sizing it
            GlobalPaletteSettings g = palette.getGlobal();
            r.setLocalScreenGiant(g.getScreenGiant(),
                    g.getScreenFovDeg(), g.getScreenDistM(), g.getScreenCurvaturePct() / 100f,
                    palette.getScreenNominalWidthM());
        } else if (res.getScreenChanged()) {
            GlobalPaletteSettings g = palette.getGlobal();
            r.setLocalScreenDimensions(
                    g.getScreenFovDeg(), g.getScreenDistM(), g.getScreenCurvaturePct() / 100f,
                    palette.getScreenNominalWidthM());
        }
        if (res.getEnvironmentChanged()) {
            roomFallbackToDimUi = false;
            roomFallbackResidentEnvIdUi = -1;
            if (globalPaletteStore != null) {
                PaletteEnvironment env = palette.getGlobal().getEnvironment();
                int envCell = PaletteStore.envCellFor(globalPaletteStore, env);
                r.setLocalEnvironment(envCell, env == PaletteEnvironment.DIM);
            }
        }
        if (res.getPtWindowToggleChanged()
                || res.getPtWindowEditCommand() != XrShared.PT_WIN_EDIT_CMD_NONE) {
            int editCmd = res.getPtWindowEditCommand();
            boolean wantOn = palette.getPtWindowEnabled();
            if (editCmd == XrShared.PT_WIN_EDIT_CMD_BEGIN) {
                // First enable or 「重新划定」: let native snapshot pre-edit startRect before
                // enabling/seeding so cancel restores the exact starting state (L3).
                r.beginPassthroughWindowEdit();
            } else if (res.getPtWindowToggleChanged() && !wantOn
                    && editCmd == XrShared.PT_WIN_EDIT_CMD_COMMIT) {
                // L3: Turning the toggle OFF mid-edit commits the live native edited rect
                // (never clobbers with stale ptWindowConfigOnWorker); native responds with
                // dirty=true so onVrPassthroughWindowChanged persists the live rect.
                r.setPassthroughWindowEnabled(false);
            } else {
                if (res.getPtWindowToggleChanged()) {
                    r.setPassthroughWindowEnabled(wantOn);
                    PassthroughWindowConfig prev = ptWindowConfigOnWorker;
                    PassthroughWindowConfig next = new PassthroughWindowConfig(
                            wantOn, prev.getHasRegion(),
                            prev.getCenterX(), prev.getCenterY(), prev.getCenterZ(),
                            prev.getWidth(), prev.getDepth(), prev.getYawRad(),
                            prev.getReferenceFrame());
                    ptWindowConfigOnWorker = next;
                    if (globalPaletteStore != null) {
                        PaletteStore.savePassthroughWindow(globalPaletteStore, next);
                    }
                }
                if (editCmd == XrShared.PT_WIN_EDIT_CMD_COMMIT) {
                    r.commitPassthroughWindowEdit();
                } else if (editCmd == XrShared.PT_WIN_EDIT_CMD_CANCEL) {
                    r.cancelPassthroughWindowEdit();
                }
            }
        }
        if (res.getDanmakuRetryRequested()) {
            DanmakuSessionManager dm = danmakuManager;
            if (dm != null) {
                dm.retryFetch();
            }
        }
        if (res.getSubtitleRetryRequested()) {
            SubtitleSessionManager sm = subtitleManager;
            if (sm != null) {
                sm.retryActiveExternalTrack();
            }
        }
        final String qualityRequest = res.getQualityRequestId();
        if (qualityRequest != null) {
            main.post(() -> {
                if (qualitySwitcher != null) {
                    qualitySwitcher.request(qualityRequest);
                }
            });
        }
        if (res.getOpenAllFilesSettingsRequested()) {
            main.post(() -> {
                try {
                    awaitingAllFilesSettingsReturn = true;
                    startActivity(LocalSidecarResolver.createAllFilesAccessIntent(this));
                } catch (Exception e) {
                    awaitingAllFilesSettingsReturn = false;
                    LimeLog.warning("depth3d: unable to open all-files access settings: " + e.getClass().getSimpleName());
                }
            });
        }
        int curTab = palette.getActiveTab();
        boolean tabOrOpenChanged = (wasOpen != paletteOpenUi) || (curTab != lastPaletteTabOnWorker);
        lastPaletteTabOnWorker = curTab;
        if (tabOrOpenChanged || res.getDanmakuChanged() || res.getStereoChanged()
                || res.getSourceFormatChanged() || res.getScreenChanged() || res.getEnvironmentChanged()) {
            syncDanmakuContextOnWorker();
        }
        if (res.getFloatOrLayerChanged() && !palette.getDanmakuGlUnavailable()
                && palette.getGlobal().getDanmakuOn()) {
            DanmakuSessionManager dm = danmakuManager;
            if (dm != null) {
                dm.pulseDepthPreview(3000L);
            }
        }
        if (res.getSubtitleTrackChanged()) {
            syncActiveSubtitleSelectionOnWorker();
        }
        if (res.getSubtitleStyleChanged() || res.getStereoChanged()
                || res.getSourceFormatChanged() || res.getScreenChanged() || res.getSubtitleTrackChanged()) {
            syncSubtitleContextOnWorker();
        }
        if (res.getHapticKind() > XrShared.PALETTE_HAPTIC_NONE) {
            r.triggerPaletteHaptic(res.getHapticKind());
        }
        if (res.getClickSound()) {
            r.playClickSound();
        }
        if (res.getToastMessage() != null) {
            r.showNotice(res.getToastMessage(), null);
        }

        int saveFlags = paletteSaveDebouncer.onFrameResult(
                palette.isOpen(),
                paletteDrained.clickState,
                res.getSaveGlobalSettings(),
                res.getSaveVideoOverrides());
        handleSaveDirectiveOnWorker(saveFlags);
        palettePendingSaves.publish(
                paletteSaveDebouncer.getGlobalDirty(),
                palette.persistedGlobal(),
                paletteSaveDebouncer.getVideoDirty(),
                currentVideoKey,
                palette.getVideo());

        final boolean applySub = res.getSubtitleTrackChanged();
        final boolean applyAud = res.getAudioTrackChanged();
        final boolean barRefresh = (wasOpen != paletteOpenUi) || res.getDanmakuChanged();
        if (applySub || applyAud) {
            // Never an unsupported track: the palette steps past those, saying so
            PaletteAudioTrack selAud = palette.getSelectedAudioTrack();
            final TrackSelectorPlan plan = PaletteTrackManager.planSelection(
                    !palette.getSubtitleTracks().isEmpty(),
                    palette.getSelectedSubtitleTrack(),
                    selAud);
            main.post(() -> {
                applyExoTrackSelectionPlan(latestTracks, plan);
                if (barRefresh) {
                    tickBar();
                }
            });
        } else if (barRefresh) {
            main.post(this::tickBar);
        }
    }

    private void handleSaveDirectiveOnWorker(int flags) {
        if (flags == 0 || palette == null) {
            return;
        }
        Handler h = paletteHandler;
        if ((flags & PaletteSaveDebouncer.FLAG_FLUSH_GLOBAL) != 0 && globalPaletteStore != null) {
            if (h != null) {
                h.removeCallbacks(paletteFlushSaveTask);
            }
            PaletteStore.saveGlobal(globalPaletteStore, palette);
        }
        if ((flags & PaletteSaveDebouncer.FLAG_FLUSH_VIDEO) != 0
                && videoPaletteStore != null && currentVideoKey != null) {
            PaletteStore.saveVideoOverrides(videoPaletteStore, currentVideoKey, palette.getVideo());
        }
        if ((flags & PaletteSaveDebouncer.FLAG_SCHEDULE_DEBOUNCE) != 0 && h != null) {
            h.removeCallbacks(paletteFlushSaveTask);
            h.postDelayed(paletteFlushSaveTask, PaletteSaveDebouncer.DEBOUNCE_MS);
        }
    }

    private void flushPaletteSavesOnWorker() {
        int flags = paletteSaveDebouncer.onDebounceTimeout();
        handleSaveDirectiveOnWorker(flags);
        if (palette != null) {
            palettePendingSaves.publish(
                    paletteSaveDebouncer.getGlobalDirty(),
                    palette.persistedGlobal(),
                    paletteSaveDebouncer.getVideoDirty(),
                    currentVideoKey,
                    palette.getVideo());
        }
    }

    /**
     * Non-blocking (0 ms wait) flush for onDestroy: drains the latest lock-free dirty snapshot
     * and commits via SharedPreferences.Editor.apply() without blocking the main thread.
     */
    private void flushPendingPaletteSavesOnDestroy() {
        PendingPaletteSaveSnapshot snap = palettePendingSaves.drainForDestroy();
        if (snap == null) {
            return;
        }
        if (snap.getGlobal() != null && globalPaletteStore != null) {
            PaletteStore.saveGlobal(globalPaletteStore, snap.getGlobal());
        }
        if (snap.getVideo() != null && snap.getVideoKey() != null && videoPaletteStore != null) {
            PaletteStore.saveVideoOverrides(videoPaletteStore, snap.getVideoKey(), snap.getVideo());
        }
    }

    private void updateTransportBarAspect() {
        TransportBar b = bar;
        int w = sessionW, h = sessionH;
        if (b != null && w > 0 && h > 0) {
            b.setDisplayAspect(PaletteController.effectiveVideoAspect(w, h, activeSourceFormatUi));
        }
    }

    /** Takes how the renderer draws the controllers into the palette's 「手模式」 row. */
    private void syncControllerLookOnWorker(XrRenderer r) {
        int look = r.getControllerLookState();
        if (look >= 0 && palette != null) {
            palette.syncControllerLook((look & XrRenderer.CONTROLLER_LOOK_MODEL_ON) != 0,
                    (look & XrRenderer.CONTROLLER_LOOK_HANDS) != 0);
        }
    }

    /**
     * 「手模式」 was switched: hands or the controller, the model on either way, drawn at once and
     * kept for the next session and the settings' 手柄外观.
     */
    private void applyHandModeOnWorker(XrRenderer r) {
        boolean hands = palette.getControllerHands();
        r.setControllerHandMode(hands);
        if (globalPaletteStore != null) {
            com.limelight.local.stream.StreamSettingsMapper.setControllerHandMode(globalPaletteStore, hands);
        }
        com.limelight.FileLog.event("hand mode " + (hands ? "on" : "off")
                + " saved: controller model on, drawn as " + (hands ? "hands" : "the controller"));
    }

    private PaletteStrings buildPaletteStrings() {
        return new PaletteStrings(
                getString(R.string.vr_palette_tab_3d),
                getString(R.string.vr_palette_tab_screen),
                getString(R.string.vr_palette_tab_danmaku),
                getString(R.string.vr_palette_tab_sub_audio),
                getString(R.string.vr_palette_row_strength),
                getString(R.string.vr_palette_row_source),
                getString(R.string.vr_palette_row_float),
                getString(R.string.vr_palette_row_layer),
                getString(R.string.settings_depth_off),
                getString(R.string.settings_depth_soft),
                getString(R.string.settings_depth_standard),
                getString(R.string.settings_depth_strong),
                getString(R.string.vr_palette_source_auto),
                getString(R.string.vr_palette_source_sbs),
                getString(R.string.vr_palette_source_ou),
                getString(R.string.vr_palette_float_auto),
                getString(R.string.vr_palette_float_flat),
                getString(R.string.vr_palette_layer_off),
                getString(R.string.vr_palette_layer_shallow),
                getString(R.string.vr_palette_layer_medium),
                getString(R.string.vr_palette_layer_deep),
                getString(R.string.vr_palette_row_size),
                getString(R.string.vr_palette_row_dist),
                getString(R.string.vr_palette_row_curve),
                getString(R.string.vr_palette_row_env),
                getString(R.string.vr_screen_preset_small),
                getString(R.string.vr_screen_preset_medium),
                getString(R.string.vr_screen_preset_large),
                getString(R.string.vr_screen_preset_giant),
                getString(R.string.settings_curved_flat_label),
                getString(R.string.vr_curve_disabled_in_room),
                getString(R.string.vr_curve_unsupported_headset),
                getString(R.string.vr_palette_env_passthrough),
                getString(R.string.vr_palette_env_dim),
                getString(R.string.vr_palette_env_theater),
                getString(R.string.vr_palette_env_void),
                getString(R.string.vr_palette_row_danmaku),
                getString(R.string.vr_palette_row_area),
                getString(R.string.vr_palette_row_opacity),
                getString(R.string.vr_palette_danmaku_more),
                getString(R.string.vr_palette_danmaku_back),
                getString(R.string.vr_palette_toggle_on),
                getString(R.string.vr_palette_toggle_off),
                getString(R.string.vr_palette_area_full),
                getString(R.string.vr_palette_area_half),
                getString(R.string.vr_palette_area_quarter),
                getString(R.string.vr_palette_row_font_size),
                getString(R.string.vr_palette_row_speed),
                getString(R.string.vr_palette_row_block),
                getString(R.string.vr_palette_speed_slow),
                getString(R.string.vr_palette_speed_normal),
                getString(R.string.vr_palette_speed_fast),
                getString(R.string.vr_palette_block_scroll),
                getString(R.string.vr_palette_block_top),
                getString(R.string.vr_palette_block_bottom),
                getString(R.string.vr_palette_block_color),
                getString(R.string.vr_palette_danmaku_unsupported_title),
                getString(R.string.vr_palette_danmaku_unsupported_sub),
                getString(R.string.vr_palette_danmaku_failed_title),
                getString(R.string.action_retry),
                getString(R.string.vr_palette_row_subtitle),
                getString(R.string.vr_palette_row_audio),
                getString(R.string.vr_palette_row_font_size),
                getString(R.string.vr_palette_row_sub_scale),
                getString(R.string.vr_palette_row_sub_pos),
                getString(R.string.vr_palette_subtitle_off),
                getString(R.string.vr_palette_subtitle_none),
                getString(R.string.vr_palette_audio_single),
                getString(R.string.vr_toast_video_only),
                getString(R.string.vr_toast_no_danmaku),
                getString(R.string.vr_toast_danmaku_on),
                getString(R.string.vr_toast_danmaku_off),
                getString(R.string.vr_screen_size_disabled_in_room),
                getString(R.string.vr_screen_dist_disabled_in_room),
                getString(R.string.vr_hint_screen_gesture),
                getString(R.string.vr_depth_unavailable_reason),
                getString(R.string.vr_palette_danmaku_gl_unavailable_title),
                getString(R.string.vr_palette_danmaku_gl_unavailable_sub),
                getString(R.string.vr_danmaku_unavailable_toast),
                getString(R.string.vr_palette_sub_more),
                getString(R.string.vr_palette_row_sub_bg),
                getString(R.string.vr_palette_row_sub_offset),
                getString(R.string.vr_palette_row_sub_depth),
                getString(R.string.vr_palette_sub_bg_none),
                getString(R.string.vr_palette_sub_bg_semi),
                getString(R.string.vr_palette_sub_bg_bitmap_disabled),
                getString(R.string.vr_palette_sub_failed_title),
                getString(R.string.vr_palette_sub_unsupported_reason),
                getString(R.string.vr_palette_sub_unsupported_generic_reason),
                getString(R.string.vr_palette_sub_gl_unavailable_reason),
                getString(R.string.vr_subtitle_unavailable_toast),
                getString(R.string.vr_palette_danmaku_empty_notice),
                getString(R.string.vr_palette_sub_storage_perm_hint),
                getString(R.string.vr_palette_danmaku_storage_perm_hint),
                getString(R.string.vr_palette_action_open_storage_perm),
                getString(R.string.vr_palette_row_dm_pos),
                getString(R.string.vr_palette_dm_pos_cross),
                getString(R.string.vr_palette_dm_pos_above),
                getString(R.string.vr_palette_dm_pos_below),
                getString(R.string.vr_palette_dm_pos_surround),
                getString(R.string.vr_palette_dm_pos_inside),
                getString(R.string.vr_palette_danmaku_more_zone),
                getString(R.string.vr_palette_danmaku_more_look),
                getString(R.string.vr_palette_row_dm_width),
                getString(R.string.vr_palette_row_dm_gap),
                getString(R.string.vr_palette_row_dm_rows),
                getString(R.string.vr_palette_row_dm_depth),
                getString(R.string.vr_palette_dm_rows_fmt),
                getString(R.string.vr_palette_dm_gap_overlap_fmt),
                getString(R.string.vr_palette_dm_width_inside_disabled),
                getString(R.string.vr_palette_dm_width_surround_disabled),
                getString(R.string.vr_palette_dm_gap_surround_disabled),
                getString(R.string.vr_palette_dm_depth_cross_hint),
                getString(R.string.vr_palette_dm_depth_inside_hint),
                getString(R.string.vr_palette_dm_unsupported_banner),
                getString(R.string.vr_palette_dm_clamp_no_cyl),
                getString(R.string.vr_palette_dm_clamp_room),
                getString(R.string.vr_palette_dm_clamp_screen_big),
                getString(R.string.vr_palette_dm_below_fallback_banner),
                getString(R.string.vr_palette_dm_above_fallback_banner),
                getString(R.string.vr_palette_sub_depth_decoupled),
                getString(R.string.vr_palette_sub_pos_below),
                getString(R.string.vr_palette_sub_pos_inside),
                getString(R.string.vr_palette_sub_depth_below),
                getString(R.string.vr_toast_float_readout),
                getString(R.string.vr_toast_float_readout_inside),
                getString(R.string.vr_toast_float_readout_close),
                getString(R.string.vr_toast_float_flat),
                getString(R.string.vr_toast_layer_readout),
                getString(R.string.vr_palette_row_sub_height),
                getString(R.string.vr_palette_sub_more_inside),
                getString(R.string.vr_palette_row_quality),
                getString(R.string.vr_palette_quality_single),
                getString(R.string.vr_palette_quality_none),
                getString(R.string.vr_palette_quality_loading),
                getString(R.string.vr_palette_quality_default),
                getString(R.string.vr_palette_quality_switching),
                getString(R.string.vr_palette_quality_locked_fallback),
                getString(R.string.vr_palette_sub_more_style),
                getString(R.string.vr_palette_sub_more_offset_depth),
                getString(R.string.vr_palette_sub_more_offset_height),
                getString(R.string.vr_toast_quality_switching),
                getString(R.string.vr_toast_quality_switched),
                getString(R.string.vr_toast_quality_failed),
                getString(R.string.vr_toast_quality_rolled_back),
                getString(R.string.vr_toast_quality_failed_generic),
                getString(R.string.vr_quality_not_offered_reason),
                getString(R.string.vr_toast_quality_unavailable_now),
                getString(R.string.vr_palette_quality_pending),
                getString(R.string.vr_palette_audio_unsupported_notice),
                getString(R.string.vr_palette_audio_unsupported_skipped),
                getString(R.string.vr_palette_screen_giant),
                getString(R.string.vr_palette_screen_more_hand_mode),
                getString(R.string.vr_palette_row_hand_mode),
                getString(R.string.vr_palette_hand_mode_hint),
                getString(R.string.vr_palette_hand_mode_model_off_hint),
                getString(R.string.vr_palette_row_pt_window),
                getString(R.string.vr_palette_pt_window_mark),
                getString(R.string.vr_palette_pt_window_remark),
                getString(R.string.vr_palette_pt_window_done),
                getString(R.string.vr_palette_pt_window_hint),
                getString(R.string.vr_palette_pt_window_editing_hint),
                getString(R.string.vr_palette_pt_window_first_toast),
                getString(R.string.vr_palette_pt_window_edit_toast));
    }

    private TrackLabelStrings buildTrackLabelStrings() {
        return new TrackLabelStrings(
                getString(R.string.vr_track_subtitle_ordinal),
                getString(R.string.vr_track_audio_ordinal),
                getString(R.string.vr_lang_zh_hant),
                getString(R.string.vr_lang_zh_hans),
                getString(R.string.vr_lang_en),
                getString(R.string.vr_lang_ja),
                getString(R.string.vr_lang_ko),
                getString(R.string.vr_lang_fr),
                getString(R.string.vr_lang_de),
                getString(R.string.vr_lang_es),
                getString(R.string.vr_lang_ru),
                getString(R.string.vr_track_unsupported_suffix));
    }

    private void initPaletteForIntent(Intent intent, boolean danmakuSupported) {
        String srcId = intent != null ? intent.getStringExtra(EXTRA_SOURCE_ID) : null;
        String itemId = intent != null ? intent.getStringExtra(EXTRA_ITEM_ID) : null;
        String uriStr = intent != null && intent.getData() != null ? intent.getData().toString() : null;
        final String key = PaletteStore.videoKey(srcId, itemId, uriStr);
        final GlobalPaletteSettings global = PaletteStore.readGlobal(
                globalPaletteStore, com.limelight.headset.Headsets.profile());
        final VideoPaletteOverrides video = PaletteStore.readVideoOverrides(videoPaletteStore, key);
        final PaletteStrings strings = buildPaletteStrings();
        final boolean qualityRow = PluginHostGuards.isPluginSource(sourceKind);

        DepthStrength effStrength = video.getStrength() != null
                ? video.getStrength() : global.getDefaultStrength();
        savedVideoSourceOverride = video.getSourceFormat();
        savedVideoImmersiveLayout = video.getImmersiveLayout();
        // What the launch says of the picture: the wall's hint (a library badge, a plugin item's
        // stereo tag) and the names. The session's probe, the plugin and the tracks add to it.
        Uri shapeUri = intent != null ? intent.getData() : null;
        shapeFileName = shapeUri != null && !ContentResolver.SCHEME_CONTENT.equals(shapeUri.getScheme())
                ? shapeUri.getLastPathSegment() : null;
        shapeTitle = intent != null ? intent.getStringExtra(EXTRA_TITLE) : null;
        immersiveNoticePending = true;
        final SourceShapeDefaults shapeAtLaunch = sourceShape.reset(SourceShapeInputs.EMPTY
                .withHint(SourceShape.hintFromName(intent != null ? intent.getStringExtra(EXTRA_STEREO_HINT) : null))
                .withName(SourceShape.fromNames(shapeFileName, shapeTitle)));
        final ImmersiveStrings immersiveStrings = buildImmersiveStrings();
        StereoSourceFormat effSource = PaletteTrackManager.resolveInitialSourceFormat(
                savedVideoSourceOverride, shapeAtLaunch.getFormat());
        initialStereoLiveForSession = effStrength != DepthStrength.OFF;
        initialVideoHasExplicitStereoOn = video.getStrength() != null
                && video.getStrength() != DepthStrength.OFF;
        activeSourceFormatUi = effSource;
        danmakuSupportedUi = danmakuSupported;
        danmakuOnUi = global.getDanmakuOn();
        paletteOnRightHandUi = global.getPaletteOnRightHand();
        danmakuMergeDuplicatesUi = global.getDanmakuMergeDuplicates();
        DanmakuSessionManager dm = danmakuManager;
        if (dm != null) {
            dm.updateSettings(global);
        }

        postToPaletteWorker(() -> {
            handleSaveDirectiveOnWorker(paletteSaveDebouncer.onForceFlush());
            palettePendingSaves.clear();
            paletteSaveDebouncer.reset();
            paletteMailbox.reset();
            currentVideoKey = key;
            savedSubOverrideApplied = false;
            savedAudOverrideApplied = false;
            activeSubtitleTrackIdOnWorker = null;
            activeSubtitleIsExternalOnWorker = false;
            activeSubtitleIsUnsupportedOnWorker = false;
            boolean cylOk = palette == null || palette.getCylinderSupported();
            XrRenderer curRenderer = renderer;
            boolean alphaOk = curRenderer != null
                    ? curRenderer.isAlphaBlendSupported()
                    : (palette == null || palette.getAlphaBlendSupported());
            palette = new PaletteController(
                    global, video, strings, cylOk, danmakuSupported, false,
                    depthModelUnavailableUi, danmakuGlUnavailableUi,
                    PaletteSessionKind.LOCAL_FILE, alphaOk);
            if (globalPaletteStore != null) {
                PassthroughWindowConfig ptCfg = PaletteStore.readPassthroughWindow(globalPaletteStore);
                ptWindowConfigOnWorker = ptCfg;
                palette.syncPassthroughWindow(ptCfg.getEnabled(), ptCfg.getHasRegion(),
                        curRenderer != null && curRenderer.isPassthroughWindowEditing());
            }
            palette.setImmersiveStrings(immersiveStrings);
            palette.seedSourceShape(sourceShape.current());
            // 「手模式」 starts from the saved look, then follows the renderer each drain
            if (globalPaletteStore != null) {
                android.content.SharedPreferences sp = globalPaletteStore.asSharedPreferences();
                palette.syncControllerLook(PreferenceConfiguration.controllerModelOn(sp),
                        PreferenceConfiguration.controllerHands(sp));
            }
            XrRenderer lookFrom = renderer;
            if (lookFrom != null) {
                syncControllerLookOnWorker(lookFrom);
            }
            activeSourceFormatUi = palette.getEffectiveSourceFormat();
            liveScreenGeometry.applyToPalette(palette);
            paletteHasLastNativeLayout = false;
            paletteCachedNativeLayout = null;
            palette.setSubtitleGlUnavailable(subtitleGlUnavailableUi);
            palette.setLocalSidecarPermissionNeeded(localSidecarPermissionNeededUi);
            if (roomFallbackToDimUi) {
                palette.applyFallbackEnvironment(PaletteEnvironment.DIM);
            } else if (roomFallbackResidentEnvIdUi >= 0) {
                palette.applyFallbackRoom(roomFallbackResidentEnvIdUi);
            }
            palette.setCanOpenAllFilesSettings(canOpenAllFilesSettingsUi);
            palette.setQualityRowEnabled(qualityRow);
            if (paletteRenderer != null) {
                paletteRenderer.invalidate();
            }
            lastPaletteRowMask = -1;
            lastPaletteTabOnWorker = -1;
            updateTransportBarAspect();
            syncDanmakuContextOnWorker();
            syncSubtitleContextOnWorker();
        });
    }

    private DanmakuPreviewStrings buildDanmakuPreviewStrings() {
        return new DanmakuPreviewStrings(
                getString(R.string.vr_danmaku_preview_line1),
                getString(R.string.vr_danmaku_preview_line2),
                getString(R.string.vr_danmaku_preview_line3),
                getString(R.string.vr_danmaku_preview_line4),
                getString(R.string.vr_danmaku_preview_line5),
                getString(R.string.vr_danmaku_preview_top));
    }

    /**
     * Opens a local or WebDAV sidecar `.xml` stream strictly for non-plugin sources
     * (guarded via [PluginHostGuards.isPluginSource] so plugin sources always stay inside
     * [PluginPlayerSession.fetchDanmaku]).
     */
    private static final int SIDECAR_MAX_REDIRECTS = 5;

    private static String httpOriginKey(URL url) {
        if (url == null) return null;
        String scheme = url.getProtocol() != null ? url.getProtocol().toLowerCase(Locale.US) : "";
        if (!"http".equals(scheme) && !"https".equals(scheme)) return null;
        String host = url.getHost() != null ? url.getHost().toLowerCase(Locale.US) : "";
        if (host.isEmpty()) return null;
        int port = url.getPort() > 0 ? url.getPort() : ("https".equals(scheme) ? 443 : 80);
        return scheme + "://" + host + ":" + port;
    }

    private static boolean isSameHostHttpToHttpsUpgrade(URL from, URL to) {
        if (from == null || to == null) return false;
        String s1 = from.getProtocol() != null ? from.getProtocol().toLowerCase(Locale.US) : "";
        String s2 = to.getProtocol() != null ? to.getProtocol().toLowerCase(Locale.US) : "";
        if (!"http".equals(s1) || !"https".equals(s2)) return false;
        String h1 = from.getHost() != null ? from.getHost().toLowerCase(Locale.US) : "";
        String h2 = to.getHost() != null ? to.getHost().toLowerCase(Locale.US) : "";
        return !h1.isEmpty() && h1.equals(h2);
    }

    /**
     * Manual HTTP redirect fetcher strictly for audited non-plugin WebDAV sidecars (S9 / T1 / T2):
     * - Follows up to 5 `http`/`https` redirects.
     * - Preserves request headers on same-origin redirects AND same-host `http -> https` upgrades.
     * - Follows cross-origin redirects (e.g. Alist WebDAV 302 -> cloud direct link) with a fresh
     *   request carrying NONE of the original headers (and never re-attaches them on later hops).
     * - Registers `conn::disconnect` on `cancelToken` so coroutine cancellation or total deadline
     *   immediately tears down blocked connect, header, and body socket reads.
     */
    public static InputStream openSidecarHttpStream(
            String rawUrl,
            Map<String, String> reqHeaders,
            int connectTimeoutMs,
            int readTimeoutMs,
            SidecarCancelToken cancelToken) throws java.io.IOException {
        return openSidecarHttpStream(
                rawUrl, reqHeaders, connectTimeoutMs, readTimeoutMs, cancelToken, null, null);
    }

    public static InputStream openSidecarHttpStream(
            String rawUrl,
            Map<String, String> reqHeaders,
            int connectTimeoutMs,
            int readTimeoutMs,
            SidecarCancelToken cancelToken,
            SSLSocketFactory testSslFactory,
            HostnameVerifier testHostnameVerifier) throws java.io.IOException {
        if (rawUrl == null || rawUrl.isEmpty()) {
            return null;
        }
        URL currentUrl;
        try {
            currentUrl = new URL(rawUrl);
        } catch (Exception e) {
            return null;
        }
        if (httpOriginKey(currentUrl) == null) {
            return null;
        }
        boolean forwardHeaders = reqHeaders != null && !reqHeaders.isEmpty();
        for (int hop = 0; hop <= SIDECAR_MAX_REDIRECTS; hop++) {
            if (cancelToken != null && cancelToken.isCancelled()) {
                throw new InterruptedIOException("Sidecar request cancelled");
            }
            if (httpOriginKey(currentUrl) == null) {
                return null;
            }
            HttpURLConnection conn = (HttpURLConnection) currentUrl.openConnection();
            if (conn instanceof HttpsURLConnection) {
                if (testSslFactory != null) {
                    ((HttpsURLConnection) conn).setSSLSocketFactory(testSslFactory);
                }
                if (testHostnameVerifier != null) {
                    ((HttpsURLConnection) conn).setHostnameVerifier(testHostnameVerifier);
                }
            }
            conn.setConnectTimeout(connectTimeoutMs);
            conn.setReadTimeout(readTimeoutMs);
            conn.setInstanceFollowRedirects(false);
            if (forwardHeaders) {
                for (Map.Entry<String, String> e : reqHeaders.entrySet()) {
                    conn.setRequestProperty(e.getKey(), e.getValue());
                }
            }
            // F4/T1: disable HTTP keep-alive on sidecar fetches so JDK HttpURLConnection never
            // wraps the body in KeepAliveStream (whose close() drains remaining slow-drip bytes
            // during disconnect() instead of immediately closing the socket).
            conn.setRequestProperty("Connection", "close");
            final Closeable disconnectHandle = conn::disconnect;
            if (cancelToken != null) {
                cancelToken.register(disconnectHandle);
            }
            int code;
            try {
                code = conn.getResponseCode();
            } catch (java.io.IOException ioe) {
                if (cancelToken != null) {
                    cancelToken.unregister(disconnectHandle);
                }
                conn.disconnect();
                throw ioe;
            }
            if (code >= 200 && code < 300) {
                final InputStream rawStream;
                try {
                    rawStream = conn.getInputStream();
                } catch (java.io.IOException ioe) {
                    if (cancelToken != null) {
                        cancelToken.unregister(disconnectHandle);
                    }
                    conn.disconnect();
                    throw ioe;
                }
                final class CancelableSidecarInputStream extends java.io.FilterInputStream
                        implements CancelTokenManagedStream {
                    CancelableSidecarInputStream(InputStream in) {
                        super(in);
                    }

                    @Override
                    public int read() throws java.io.IOException {
                        if (cancelToken != null && cancelToken.isCancelled()) {
                            throw new InterruptedIOException("Sidecar stream cancelled");
                        }
                        int b = super.read();
                        if (cancelToken != null && cancelToken.isCancelled()) {
                            throw new InterruptedIOException("Sidecar stream cancelled");
                        }
                        return b;
                    }

                    @Override
                    public int read(byte[] b, int off, int len) throws java.io.IOException {
                        if (cancelToken != null && cancelToken.isCancelled()) {
                            throw new InterruptedIOException("Sidecar stream cancelled");
                        }
                        int n = super.read(b, off, len);
                        if (cancelToken != null && cancelToken.isCancelled()) {
                            throw new InterruptedIOException("Sidecar stream cancelled");
                        }
                        return n;
                    }

                    @Override
                    public void close() throws java.io.IOException {
                        if (cancelToken != null) {
                            cancelToken.unregister(disconnectHandle);
                        }
                        // T1: disconnect BEFORE super.close() so HttpURLConnection's KeepAliveStream
                        // NEVER blocks draining remaining slow-drip/oversized body bytes on abort!
                        conn.disconnect();
                        try {
                            super.close();
                        } catch (java.io.IOException ignored) {
                            // Underlying socket was already disconnected above
                        }
                    }
                }
                return new CancelableSidecarInputStream(rawStream);
            }
            if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
                String location = conn.getHeaderField("Location");
                if (cancelToken != null) {
                    cancelToken.unregister(disconnectHandle);
                }
                conn.disconnect();
                if (location == null || location.isEmpty()) {
                    return null;
                }
                URL nextUrl;
                try {
                    nextUrl = new URL(currentUrl, location);
                } catch (Exception e) {
                    return null;
                }
                String nextOrigin = httpOriginKey(nextUrl);
                if (nextOrigin == null) {
                    LimeLog.warning("depth3d: blocked non-http sidecar redirect (HTTP " + code + ")");
                    return null;
                }
                boolean keepHeaders = nextOrigin.equals(httpOriginKey(currentUrl))
                        || isSameHostHttpToHttpsUpgrade(currentUrl, nextUrl);
                if (forwardHeaders && !keepHeaders) {
                    // T2: cross-origin redirect (or HTTPS->HTTP downgrade) continues with a fresh
                    // request carrying NONE of the original headers.
                    forwardHeaders = false;
                }
                currentUrl = nextUrl;
                continue;
            }
            if (cancelToken != null) {
                cancelToken.unregister(disconnectHandle);
            }
            conn.disconnect();
            return null;
        }
        LimeLog.warning("depth3d: sidecar fetch exceeded max redirects (" + SIDECAR_MAX_REDIRECTS + ")");
        return null;
    }

    private InputStream openNonPluginSidecarXml(Uri videoUri, String xmlUrl, Map<String, String> reqHeaders) {
        if (PluginHostGuards.isPluginSource(sourceKind) || videoUri == null || xmlUrl == null) {
            return null;
        }
        try {
            Uri parsed = Uri.parse(xmlUrl);
            String targetScheme = parsed.getScheme() != null ? parsed.getScheme().toLowerCase(Locale.US) : "";
            if ("file".equals(targetScheme)) {
                String path = parsed.getPath();
                if (path == null) return null;
                File xmlFile = new File(path);
                return (xmlFile.isFile() && xmlFile.canRead()) ? new FileInputStream(xmlFile) : null;
            }
            if ("content".equals(targetScheme)) {
                return getContentResolver().openInputStream(parsed);
            }
            if ("http".equals(targetScheme) || "https".equals(targetScheme)) {
                return openSidecarHttpStream(xmlUrl, reqHeaders, 3000, 4000, null);
            }
            if (SmbDataSource.Companion.isSmb(parsed)) {
                return SmbFs.INSTANCE.openStream(SmbStore.Companion.of(getApplicationContext()), xmlUrl,
                        () -> isDestroyedOrFinishing());
            }
        } catch (Exception e) {
            LimeLog.info("depth3d: sidecar danmaku XML unavailable (" + e.getClass().getSimpleName() + ")");
        }
        return null;
    }

    /**
     * Opens a local or WebDAV sidecar subtitle stream strictly for non-plugin sources
     * (guarded via [PluginHostGuards.isPluginSource] so plugin subtitles ALWAYS stay inside
     * [PlaybackMediaSourceFactory.fetchSubtitleBytes] + [NetworkPolicy], and enforcing
     * origin-scoped header stripping + cancelable sockets via [openSidecarHttpStream] per T1/T2).
     */
    private InputStream openNonPluginSidecarSubtitle(
            Uri videoUri, String subUrl, Map<String, String> reqHeaders, SidecarCancelToken cancelToken) {
        if (PluginHostGuards.isPluginSource(sourceKind) || videoUri == null || subUrl == null) {
            return null;
        }
        try {
            Uri parsed = Uri.parse(subUrl);
            String targetScheme = parsed.getScheme() != null ? parsed.getScheme().toLowerCase(Locale.US) : "";
            if ("file".equals(targetScheme)) {
                String path = parsed.getPath();
                if (path == null) return null;
                File subFile = new File(path);
                return (subFile.isFile() && subFile.canRead()) ? new FileInputStream(subFile) : null;
            }
            if ("content".equals(targetScheme)) {
                return getContentResolver().openInputStream(parsed);
            }
            if ("http".equals(targetScheme) || "https".equals(targetScheme)) {
                return openSidecarHttpStream(subUrl, reqHeaders, 3000, 5000, cancelToken);
            }
            if (SmbDataSource.Companion.isSmb(parsed)) {
                InputStream in = SmbFs.INSTANCE.openStream(SmbStore.Companion.of(getApplicationContext()), subUrl,
                        () -> cancelToken != null && cancelToken.isCancelled());
                // The token closes the stream on cancel, which wakes a read blocked on the share
                if (cancelToken != null) cancelToken.register(in);
                return in;
            }
        } catch (Exception e) {
            if (cancelToken == null || !cancelToken.isCancelled()) {
                LimeLog.info("depth3d: sidecar subtitle unavailable (" + e.getClass().getSimpleName() + ")");
            }
        }
        return null;
    }

    private void syncSubtitleContextOnWorker() {
        SubtitleSessionManager sm = subtitleManager;
        if (palette == null) {
            return;
        }
        GlobalPaletteSettings g = palette.getGlobal();
        TransportBar b = bar;
        if (b != null) {
            b.setScreenScaleFor(g.getScreenFovDeg(), g.getScreenDistM());
        }
        if (sm == null) {
            return;
        }
        VideoPaletteOverrides v = palette.getVideo();
        int w = sessionW > 0 ? sessionW : 1920;
        int h = sessionH > 0 ? sessionH : 1080;
        StereoSourceFormat fmt = palette.getEffectiveSourceFormat();
        float aspect = PaletteController.effectiveVideoAspect(w, h, fmt);
        // C4/R9: Pass both physicalRefFovDeg and actual FOV/distance so below-screen subtitles
        // keep width <= screen width while honoring the >= 0.6x chosen angular size floor beyond ~6 m.
        float subRefFov = ScreenReadout.physicalRefFovDeg(g.getScreenFovDeg(), g.getScreenDistM());
        sm.updateSettings(g, v.getSubtitleOffsetMs(), subRefFov, aspect,
                g.getScreenFovDeg(), g.getScreenDistM());
    }

    private void syncActiveSubtitleSelectionOnWorker() {
        SubtitleSessionManager sm = subtitleManager;
        if (sm == null || palette == null) {
            return;
        }
        PaletteSubtitleTrack sel = palette.getSelectedSubtitleTrack();
        String id = sel != null ? sel.getId() : null;
        boolean ext = sel != null && sel.isExternal();
        boolean unsup = sel != null && sel.isUnsupported();
        boolean changed = (id == null ? activeSubtitleTrackIdOnWorker != null : !id.equals(activeSubtitleTrackIdOnWorker))
                || ext != activeSubtitleIsExternalOnWorker
                || unsup != activeSubtitleIsUnsupportedOnWorker;
        if (changed) {
            activeSubtitleTrackIdOnWorker = id;
            activeSubtitleIsExternalOnWorker = ext;
            activeSubtitleIsUnsupportedOnWorker = unsup;
            sm.selectTrack(id, ext, unsup);
        }
    }

    private com.limelight.local.danmaku.NativeDanmakuResolvedLayout readPaletteNativeLayoutOnWorker(XrRenderer r) {
        if (r == null) {
            return null;
        }
        if (r.readDanmakuResolvedLayout(paletteNativeLayoutScratch)) {
            if (!paletteHasLastNativeLayout
                    || !java.util.Arrays.equals(paletteNativeLayoutScratch, paletteLastNativeLayoutRaw)) {
                System.arraycopy(paletteNativeLayoutScratch, 0,
                        paletteLastNativeLayoutRaw, 0, paletteNativeLayoutScratch.length);
                paletteHasLastNativeLayout = true;
                paletteCachedNativeLayout = com.limelight.local.danmaku.NativeDanmakuResolvedLayout
                        .fromNativeArray(paletteNativeLayoutScratch);
            }
            return paletteCachedNativeLayout;
        }
        paletteHasLastNativeLayout = false;
        paletteCachedNativeLayout = null;
        return null;
    }

    private void syncDanmakuContextOnWorker() {
        DanmakuSessionManager dm = danmakuManager;
        if (dm == null || palette == null) {
            return;
        }
        GlobalPaletteSettings g = palette.getGlobal();
        danmakuMergeDuplicatesUi = g.getDanmakuMergeDuplicates();
        liveScreenGeometry.syncDanmakuContext(
                palette,
                dm,
                sessionW,
                sessionH,
                latestContentPhiUi,
                readPaletteNativeLayoutOnWorker(renderer));
        syncDanmakuPreviewOnWorker();

        if (!migrationToastChecked && globalPaletteStore != null) {
            XrRenderer xr = renderer;
            if (xr != null && palette.getDanmakuSupported() && g.getDanmakuOn()) {
                migrationToastChecked = true;
                if (PaletteStore.consumeDanmakuMigrationToastPending(globalPaletteStore)) {
                    xr.showNotice(getString(R.string.vr_toast_dmzone_migrated), null);
                }
            }
        }
    }

    private void syncDanmakuPreviewOnWorker() {
        DanmakuSessionManager dm = danmakuManager;
        if (dm == null || palette == null) {
            return;
        }
        boolean onDanmakuTab = palette.isOpen()
                && palette.getActiveTab() == XrShared.PALETTE_TAB_DANMAKU
                && palette.getGlobal().getDanmakuOn()
                && palette.getDanmakuControlsEnabled();
        int outlineMode = onDanmakuTab
                ? XrShared.DANMAKU_OUTLINE_IDLE
                : XrShared.DANMAKU_OUTLINE_NONE;
        dm.setOutlineAndPreview(outlineMode, onDanmakuTab);
    }

    private void applyPaletteStereoOnWorker(XrRenderer r) {
        if (palette == null) {
            return;
        }
        StereoRenderParams params = palette.computeStereoParams(activeDepthModel);
        // A round 片源 leaves the screen's stereo pass as for 2D, with the depth off
        r.setStereoSourceFormat(params.getSourceFormat().getFlatNativeCode());
        r.setStereoStrength(params.getOn(), params.getSeparation(),
                params.getConvergence(), params.getDepthLocal());
        ImmersiveMode mode = palette.immersiveMode();
        // 显示方式: the headset's sphere or ours, before the mode it is for
        r.setImmersiveOwnPass(palette.getGlobal().getImmersiveOwnPass());
        applyImmersiveComfortOnWorker(r);
        r.setImmersiveMode(mode.getProjection(), mode.getLayout().getNativeCode());
        if (pictureShapeKnown) {
            // After the mode, so the picture never shows the old way first
            r.setPictureHold(false);
        }
        // No danmaku round the viewer: none fetched, parsed or laid out either
        DanmakuSessionManager dm = danmakuManager;
        if (dm != null) {
            dm.setImmersiveSuspended(mode.isImmersive());
        }
    }

    /**
     * The 舒适 tab's values (ImmersiveComfort.kt) to the renderer, taken from its next frame and
     * kept there for a session that starts later.
     */
    private void applyImmersiveComfortOnWorker(XrRenderer r) {
        if (palette == null) {
            return;
        }
        ImmersiveComfortSettings k = palette.getGlobal().getImmersiveComfort();
        r.setImmersiveComfort(k.getUiDistM(), k.getParallaxDeg(), k.getVerticalDeg(),
                k.getPitchDeg(), k.getRollDeg(), k.getDimPct());
    }

    private void redrawPaletteOnWorker(XrRenderer r) {
        if (palette == null || paletteRenderer == null) {
            return;
        }
        palette.setNativeDanmakuLayout(readPaletteNativeLayoutOnWorker(r));
        int mask = palette.nativeRowMask();
        ByteBuffer sheet = paletteRenderer.drawIfChanged(palette);
        if (mask != lastPaletteRowMask) {
            lastPaletteRowMask = mask;
            r.setPaletteRowMask(mask);
        }
        if (sheet != null) {
            r.postPalette(sheet);
        }
    }

    private void toggleDanmakuFromUi() {
        postToPaletteWorker(() -> {
            if (palette == null) {
                return;
            }
            PaletteActionResult res = palette.toggleDanmakuQuick();
            danmakuOnUi = palette.getGlobal().getDanmakuOn();
            syncDanmakuContextOnWorker();
            if (res.getSaveGlobalSettings() && globalPaletteStore != null) {
                PaletteStore.saveGlobal(globalPaletteStore, palette);
            }
            XrRenderer r = renderer;
            if (r != null) {
                if (res.getHapticKind() > XrShared.PALETTE_HAPTIC_NONE) {
                    r.triggerPaletteHaptic(res.getHapticKind());
                }
                if (res.getToastMessage() != null) {
                    r.showNotice(res.getToastMessage(), null);
                }
                redrawPaletteOnWorker(r);
            }
            main.post(this::tickBar);
        });
    }

    private void resetTrackSelectorForNewItem() {
        applyExoTrackSelectionPlan(Tracks.EMPTY, PaletteTrackManager.planNewItemReset());
        DefaultTrackSelector ts = trackSelector;
        if (ts != null && globalPaletteStore != null) {
            SubtitleDefaultLang prefLang = PaletteStore.readGlobal(
                    globalPaletteStore, com.limelight.headset.Headsets.profile()).getSubtitleDefaultLang();
            applyPreferredSubtitleLanguage(ts, prefLang);
        }
    }

    // The one rule for whether a track plays, for the silent-audio check and the palette alike:
    // a track only beyond the decoder's stated limits is still tried (the track selector does)
    static boolean playable(Tracks.Group g, int track) {
        return g.isTrackSupported(track, true);
    }

    private void updatePaletteTracksFromExo(Tracks tracks) {
        List<RawTrackInfo> rawSubs = new ArrayList<>();
        List<RawTrackInfo> rawAuds = new ArrayList<>();
        List<Tracks.Group> groups = tracks.getGroups();
        for (int gIdx = 0; gIdx < groups.size(); gIdx++) {
            Tracks.Group g = groups.get(gIdx);
            int type = g.getType();
            if (type != C.TRACK_TYPE_TEXT && type != C.TRACK_TYPE_AUDIO) {
                continue;
            }
            for (int tIdx = 0; tIdx < g.length; tIdx++) {
                // Unsupported audio is listed too, marked, so the palette says what
                // the file has; PaletteTrackManager never defaults to it
                boolean supported = playable(g, tIdx);
                Format fmt = g.getTrackFormat(tIdx);
                RawTrackInfo info = new RawTrackInfo(
                        gIdx,
                        tIdx,
                        fmt.id,
                        fmt.language,
                        fmt.label,
                        fmt.sampleMimeType,
                        fmt.channelCount,
                        g.isTrackSelected(tIdx),
                        (fmt.selectionFlags & C.SELECTION_FLAG_DEFAULT) != 0,
                        supported);
                if (type == C.TRACK_TYPE_TEXT) {
                    rawSubs.add(info);
                } else {
                    rawAuds.add(info);
                }
            }
        }
        final TrackLabelStrings labels = trackLabelStrings != null ? trackLabelStrings : buildTrackLabelStrings();
        final BuiltTrackSnapshot embeddedSnap = PaletteTrackManager.buildTracks(rawSubs, rawAuds, labels);
        final List<ExternalSubtitleDescriptor> extSnap = new ArrayList<>(latestExternalSubtitles);
        postToPaletteWorker(() -> {
            if (palette == null) {
                return;
            }
            BuiltTrackSnapshot merged = PaletteTrackManager.mergeWithExternalSubtitles(
                    embeddedSnap, extSnap, palette.getGlobal().getSubtitleDefaultLang(), labels);
            palette.setTracks(
                    merged.getSubtitles(),
                    merged.getAudios(),
                    merged.getNaturalDefaultSubId(),
                    merged.getNaturalDefaultAudId(),
                    false);
            VideoPaletteOverrides v = palette.getVideo();
            PaletteSubtitleTrack selSub = palette.getSelectedSubtitleTrack();
            boolean applySubNow = !savedSubOverrideApplied && v.getSubtitleId() != null
                    && !merged.getSubtitles().isEmpty();
            boolean applyAudNow = !savedAudOverrideApplied && v.getAudioId() != null
                    && !merged.getAudios().isEmpty();
            boolean disableExoForExternalOrUnsupported = selSub != null
                    && (selSub.isExternal() || selSub.isUnsupported());
            if (applySubNow || applyAudNow || disableExoForExternalOrUnsupported) {
                if (applySubNow) savedSubOverrideApplied = true;
                if (applyAudNow) savedAudOverrideApplied = true;
                final TrackSelectorPlan plan = PaletteTrackManager.planSelection(
                        !palette.getSubtitleTracks().isEmpty(),
                        selSub,
                        palette.getSelectedAudioTrack());
                main.post(() -> applyExoTrackSelectionPlan(latestTracks, plan));
            }
            syncActiveSubtitleSelectionOnWorker();
            syncSubtitleContextOnWorker();
            XrRenderer r = renderer;
            if (r != null) {
                redrawPaletteOnWorker(r);
            }
        });
    }

    private void applyExoTrackSelectionPlan(Tracks tracks, TrackSelectorPlan plan) {
        DefaultTrackSelector ts = trackSelector;
        if (ts == null || plan == null) {
            return;
        }
        DefaultTrackSelector.Parameters.Builder builder = ts.buildUponParameters();
        if (plan.getResetAll()) {
            builder.setTrackTypeDisabled(C.TRACK_TYPE_TEXT, false)
                    .clearOverridesOfType(C.TRACK_TYPE_TEXT)
                    .clearOverridesOfType(C.TRACK_TYPE_AUDIO);
            ts.setParameters(builder);
            return;
        }
        List<Tracks.Group> groups = tracks.getGroups();
        if (plan.getDisableText()) {
            builder.setTrackTypeDisabled(C.TRACK_TYPE_TEXT, true)
                    .clearOverridesOfType(C.TRACK_TYPE_TEXT);
        } else if (plan.getTextOverrideGroup() >= 0 && plan.getTextOverrideGroup() < groups.size()) {
            Tracks.Group g = groups.get(plan.getTextOverrideGroup());
            if (plan.getTextOverrideTrack() >= 0 && plan.getTextOverrideTrack() < g.length) {
                builder.setTrackTypeDisabled(C.TRACK_TYPE_TEXT, false)
                        .setOverrideForType(new TrackSelectionOverride(
                                g.getMediaTrackGroup(), plan.getTextOverrideTrack()));
            }
        }
        if (plan.getAudioOverrideGroup() >= 0 && plan.getAudioOverrideGroup() < groups.size()) {
            Tracks.Group g = groups.get(plan.getAudioOverrideGroup());
            if (plan.getAudioOverrideTrack() >= 0 && plan.getAudioOverrideTrack() < g.length) {
                builder.setOverrideForType(new TrackSelectionOverride(
                        g.getMediaTrackGroup(), plan.getAudioOverrideTrack()));
            }
        }
        ts.setParameters(builder);
    }

    @Override
    public void onVrPointerMove(float u, float v) {
        // Every frame while the ray is on the picture; only a real move
        // brings the strip up, not the hand's own tremor
        if (Math.abs(u - lastU) > 0.004f || Math.abs(v - lastV) > 0.004f) {
            lastU = u;
            lastV = v;
            pointerMovedMs = System.currentTimeMillis();
        }
        pointerU = u;
        pointerV = v;
    }

    @Override public void onVrMouseMove(int dx, int dy) { }
    @Override public void onVrGamepadPlugged(boolean plugged) { }
    @Override public void onVrGamepadState(int buttons, int lt, int rt, int lx, int ly, int rx, int ry) { }
    @Override public void onVrKey(int code, int modifiers) { }
    @Override public void onVrModifiers(int modifiers) { }

    // ---- session ----

    @Override
    public void onVrUnavailable(XrStartFailure failure) {
        LimeLog.warning("depth3d: VR unavailable: " + failure);
        final int msgRes = (failure != null && failure.isSessionBusy())
                ? com.limelight.R.string.vr_fail_session_busy
                : com.limelight.R.string.player_vr_unavailable;
        main.post(() -> {
            Toast.makeText(this, getString(msgRes), Toast.LENGTH_LONG).show();
            finish();
        });
    }

    @Override
    public void onVrSessionEnded(String reason) {
        LimeLog.info("depth3d: session ended: " + reason);
        main.post(this::finish);
    }

    @Override
    public void onVrSessionAway() {
        main.post(() -> {
            if (playing()) {
                setPlaying(false);
                tickBar();
            }
        });
    }

    @Override
    public void onVrRoomFallbackToDim() {
        roomFallbackToDimUi = true;
        roomFallbackResidentEnvIdUi = -1;
        final XrRenderer r = renderer;
        postToPaletteWorker(() -> {
            if (palette != null) {
                palette.applyFallbackEnvironment(PaletteEnvironment.DIM);
                if (r != null) {
                    redrawPaletteOnWorker(r);
                }
            }
        });
    }

    @Override
    public void onVrRoomFallbackToResident(int residentCell) {
        final int envId = com.limelight.binding.video.EnvironmentIds.idForCell(residentCell);
        roomFallbackToDimUi = false;
        roomFallbackResidentEnvIdUi = envId;
        final XrRenderer r = renderer;
        postToPaletteWorker(() -> {
            if (palette != null) {
                palette.applyFallbackRoom(envId);
                if (r != null) {
                    redrawPaletteOnWorker(r);
                }
            }
        });
    }

    // For 继续观看. Only when the wall said which item this is: an adb launch
    // with a bare uri, or a cast, has nothing to file it under.
    private void saveProgress() {
        ExoPlayer p = player;
        Intent in = getIntent();
        String source = in.getStringExtra(EXTRA_SOURCE_ID);
        String item = in.getStringExtra(EXTRA_ITEM_ID);
        if (p == null || !ready || source == null || item == null) {
            return;
        }
        int videoHeight = p.getVideoFormat() != null ? Math.max(0, p.getVideoFormat().height) : 0;
        WatchHistory.save(
                this,
                source,
                item,
                in.getStringExtra(EXTRA_TITLE),
                position(),
                duration(),
                in.getStringExtra(EXTRA_PARENT_ID),
                videoHeight);
    }

    // ---- lifecycle ----

    @Override
    protected void onResume() {
        super.onResume();
        if (awaitingAllFilesSettingsReturn) {
            awaitingAllFilesSettingsReturn = false;
            reprobeLocalSidecarsIfAllFilesGranted();
        }
    }

    /**
     * F3: When returning from the system All Files Access grant screen, re-probe local sidecar
     * subtitles and danmaku XML for the current video without restarting ExoPlayer playback.
     */
    private void reprobeLocalSidecarsIfAllFilesGranted() {
        if (PluginHostGuards.isPluginSource(sourceKind) || castId != 0 || !localSidecarPermissionNeededUi) {
            return;
        }
        Intent in = getIntent();
        Uri uri = in != null ? in.getData() : null;
        if (uri == null || LocalSidecarResolver.needsAllFilesAccessForLocalSidecars(this, uri)) {
            return;
        }
        localSidecarPermissionNeededUi = false;
        postToPaletteWorker(() -> {
            if (palette != null) {
                palette.setLocalSidecarPermissionNeeded(false);
                XrRenderer xr = renderer;
                if (xr != null) {
                    redrawPaletteOnWorker(xr);
                }
            }
        });
        SubtitleSessionManager sm = subtitleManager;
        if (sm != null) {
            sm.probeNonPluginSidecars(uri, headers);
        }
        DanmakuSessionManager dm = danmakuManager;
        if (dm != null) {
            String nonPluginSrcId = in.getStringExtra(EXTRA_SOURCE_ID);
            if (nonPluginSrcId == null || nonPluginSrcId.isEmpty()) {
                nonPluginSrcId = sourceKind != null ? sourceKind.name().toLowerCase(Locale.US) : "local";
            }
            dm.bindSidecarXmlSource(uri, headers, position(), danmakuMergeDuplicatesUi, nonPluginSrcId);
        }
    }

    @Override
    protected void onStop() {
        super.onStop();
        // Before the first focus a boundary prompt can stop us without the
        // user having left; after it, a stop means they did (unless returning from All Files Access settings, F3)
        saveProgress();
        postToPaletteWorker(() -> handleSaveDirectiveOnWorker(paletteSaveDebouncer.onForceFlush()));
        XrRenderer r = renderer;
        if (!awaitingAllFilesSettingsReturn && r != null && r.hasBeenFocused()) {
            finish();
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        LibraryScanner.releasePlaybackHold(libraryPlaybackToken);
        XrRenderer r;
        synchronized (life) {
            if (destroyed) {
                return;
            }
            destroyed = true;
            r = renderer;
            renderer = null;
        }
        // Non-blocking flush of any deferred palette writes before shutting down the palette worker
        paletteWorkerClosed = true;
        flushPendingPaletteSavesOnDestroy();

        // A start still waiting on the probe goes on, to find it is gone
        probed.countDown();
        final Intent again = relaunch;
        relaunch = null;
        main.removeCallbacksAndMessages(null);

        ExoPlayer p = player;
        long pos = position(), dur = duration();
        if (qualitySwitcher != null) {
            qualitySwitcher.release();
            qualitySwitcher = null;
        }
        if (pluginSession != null) {
            if (again == null) {
                pluginSession.reportStopFireAndForget(pos, dur);
            }
            pluginSession.close();
            pluginSession = null;
        }
        refreshCoordinator = null;
        AlignedDepthRenderersFactory alignFactory = alignRenderersFactory;
        alignRenderersFactory = null;
        if (p != null) {
            saveProgress();
            // Stop ExoPlayer completely (including its playback thread & frame-metadata
            // callbacks) before detaching alignFactory or releasing the XR surface.
            p.removeListener(events);
            p.setVideoSurface(null);
            p.release();
            player = null;
        }
        if (alignFactory != null) {
            alignFactory.attachRenderer(null);
        }
        trackSelector = null;
        http = null;

        // Started again for the same cast: the phone is not told it ended
        PlayerLink.detach(this, castId, pos, dur, again == null);

        // Stop the render thread before releasing buffers/managers it could signal
        if (r != null) {
            r.prepareForStop();
            r.cleanup();
        }
        // A dock redraw the render thread posted after the queue was emptied above, before it
        // stopped (drawDock would find the activity destroyed and do nothing in any case)
        main.removeCallbacks(dockRedrawTask);

        // Close and clear danmaku & subtitle managers and their bridges so nothing holds XrRenderer
        DanmakuSessionManager dm = danmakuManager;
        danmakuManager = null;
        danmakuBridge = null;
        if (dm != null) {
            dm.close();
        }
        SubtitleSessionManager sm = subtitleManager;
        subtitleManager = null;
        subtitleBridge = null;
        if (sm != null) {
            sm.close();
        }

        // Release paletteRenderer & palette on the palette worker thread, then join briefly
        HandlerThread pt = paletteThread;
        Handler ph = paletteHandler;
        paletteThread = null;
        paletteHandler = null;
        if (ph != null) {
            ph.removeCallbacksAndMessages(null);
            ph.post(() -> {
                PaletteRenderer pr = paletteRenderer;
                paletteRenderer = null;
                if (pr != null) {
                    pr.release();
                }
                palette = null;
            });
        }
        if (pt != null) {
            pt.quitSafely();
            try {
                pt.join(500);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        if (pt == null || !pt.isAlive()) {
            PaletteRenderer pr = paletteRenderer;
            paletteRenderer = null;
            if (pr != null) {
                pr.release();
            }
            palette = null;
        }

        // Now renderThread and paletteThread are stopped; safe to release & drop TransportBar
        TransportBar b = bar;
        bar = null;
        if (b != null) {
            b.release();
        }
        TransportDock dk = dock;
        dock = null;
        if (dk != null) {
            dk.release();
        }

        globalPaletteStore = null;
        videoPaletteStore = null;
        trackLabelStrings = null;
        latestExternalSubtitles = Collections.emptyList();
        latestTracks = Tracks.EMPTY;
        headers = Collections.emptyMap();
        activeSubtitleTrackIdOnWorker = null;
        pendingNotice = null;
        pendingMore = null;
        errorReason = null;
        activeDepthModel = null;

        if (held) {
            held = false;
            CastReceiver.release(getApplicationContext());
        }
        if (again != null) {
            postRelaunch(main, getApplicationContext(), again);
        }
        XrLeakDiagnostics.onLocalPlayerDestroyed(this);
    }

    // Static so the posted Runnable never captures LocalPlayerXR.this
    private static void postRelaunch(Handler handler, final Context app, final Intent again) {
        again.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        handler.post(() -> {
            try {
                app.startActivity(again);
            } catch (RuntimeException e) {
                LimeLog.warning("depth3d: could not start the player again: " + e);
            }
        });
    }
}
