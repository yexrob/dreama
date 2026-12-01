package com.limelight.binding.video;

import android.app.Activity;
import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.PorterDuff;
import android.graphics.SurfaceTexture;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Process;
import android.preference.PreferenceManager;
import android.text.TextUtils;
import android.view.Surface;

import com.limelight.BuildConfig;
import com.limelight.FileLog;
import com.limelight.LimeLog;
import com.limelight.R;
import com.limelight.binding.input.EyeTrackingPermission;
import com.limelight.binding.input.XrPad;
import com.limelight.preferences.PreferenceConfiguration;
import com.limelight.preferences.XrDisplayRates;
import com.limelight.utils.BugReport;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.text.SimpleDateFormat;
import java.util.Arrays;
import java.util.Date;
import java.util.Locale;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ThreadFactory;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;

import static com.limelight.binding.video.XrShared.*;

/**
 * Presents the decoded stream in an OpenXR session. Same input contract as
 * GlPassthroughRenderer: the decoder renders into our SurfaceTexture, and we
 * consume it from the frame loop thread. All OpenXR work happens in native
 * code, this class owns the thread and the SurfaceTexture plumbing.
 */
public class XrRenderer implements SurfaceTexture.OnFrameAvailableListener, DepthPlaybackSignals.Sink {

    private static volatile boolean nativeLibLoaded;

    private static void ensureNativeLibraryLoaded() {
        if (!nativeLibLoaded) {
            synchronized (XrRenderer.class) {
                if (!nativeLibLoaded) {
                    System.loadLibrary("xr-renderer");
                    nativeLibLoaded = true;
                }
            }
        }
    }

    // Averaged over this many inferences before hitting logcat
    private static final int DEPTH_STATS_INTERVAL = 30;
    // Far longer than any gap between two maps of a running stream, so a gap
    // this long is a stall or the headset off the head, and stays out of the
    // period
    private static final long DEPTH_PERIOD_GAP_NS = 1000000000L;
    private static final int DEPTH_AGE_INTERVAL = 300;

    private static final float OVERLAY_TEXT_SIZE = 22.0f;
    private static final float OVERLAY_LINE_HEIGHT = 28.0f;
    private static final long SESSION_GATE_WAIT_MS = 5000L;
    static final long DEPTH_STOP_WARN_MS = 2000L;
    static final long DEPTH_STOP_MAX_MS = 3000L;
    static final long DEPTH_STAGE_STOP_MAX_MS = 1000L;
    // How long each frame loop iteration spends handing startup art and the room to the GPU,
    // which it does outside any displayed frame (see drainStartupArt and ArtDrainBudget):
    // - after nativeEndFrame on a running frame, what is left of the display period once the
    //   frame's own CPU time and a 2 ms margin are taken out, up to 6 ms; this is the window's
    //   length while the runtime has not yet given a period. That time comes out of the next
    //   xrWaitFrame, which blocks for the rest of the period.
    // - 8 ms on a FRAME_IDLE iteration, where no frame is open and the native side has already
    //   slept 10 ms, so the room goes up before the first frame while session events are still
    //   polled every 10 to 18 ms.
    static final long ART_DRAIN_BUDGET_ACTIVE_NS = ArtDrainBudget.FALLBACK_ACTIVE_NS;
    static final long ART_DRAIN_BUDGET_IDLE_NS = ArtDrainBudget.IDLE_NS;

    /**
     * Process-wide serialization gate guaranteeing at most one active OpenXR instance across
     * all XR player activities (LocalPlayerXR, AirPlayPlayerXR, GameXR). Released ONLY after
     * {@code nativeDestroy} finishes on the render thread — never prematurely on a join timeout.
     */
    static final class SessionGate {
        private final Object lock = new Object();
        private XrRenderer active;

        boolean acquire(XrRenderer owner, long timeoutMs) {
            long deadlineNs = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(Math.max(0L, timeoutMs));
            synchronized (lock) {
                while (active != null && active != owner) {
                    long remNs = deadlineNs - System.nanoTime();
                    if (remNs <= 0L) {
                        return false;
                    }
                    long ms = remNs / 1_000_000L;
                    int ns = (int) (remNs % 1_000_000L);
                    try {
                        lock.wait(ms, ns);
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                        return false;
                    }
                }
                active = owner;
                return true;
            }
        }

        void release(XrRenderer owner) {
            synchronized (lock) {
                if (active == owner) {
                    active = null;
                    lock.notifyAll();
                }
            }
        }

        XrRenderer currentOwner() {
            synchronized (lock) {
                return active;
            }
        }
    }

    private static final SessionGate SESSION_GATE = new SessionGate();

    // Written by the frame loop thread and read by whichever thread reports the
    // stats, so the write has to be visible across them.
    //
    // The depth workers read this field for their calls too, rather than the
    // context their DepthCtxOrphan was made with, and that is on purpose: the
    // teardown sets it to 0 before it destroys the session's half, so a worker
    // that outlives the session finds 0, which every native entry point turns
    // away, and runs down to its exit instead of reaching a context half
    // destroyed. Only its bind and its last unbind or free go through the
    // owner's copy. That holds because the field goes from 0 to a context once
    // and back to 0 once in a renderer's life, never to a second context a
    // late worker could mistake for its own: start() refuses a second call,
    // and every caller makes a new XrRenderer for each session.
    private volatile long nativeCtx;
    // Set by the first start(), so a second one is refused before it can give
    // nativeCtx a second context
    private final AtomicBoolean startClaimed = new AtomicBoolean();
    // Held around every native call made off the frame loop, and by the frame
    // loop while it frees the context, so no thread can reach a context that
    // is halfway through being destroyed
    private final Object nativeLock = new Object();
    private Thread renderThread;
    private Thread depthThread;
    private Thread depthStageThread;
    // Where the depth workers' threads come from; a test hands in one that
    // throws to see the count a failed construction leaves
    ThreadFactory depthWorkerFactory = Thread::new;
    // Who frees the native context if a depth worker outlives the session.
    // Render thread only; the workers hold their own reference.
    private DepthCtxOrphan depthCtxOwner;
    private SurfaceTexture surfaceTexture;
    private Surface inputSurface;
    // The frame loop reads the SurfaceTexture every frame, so it cannot be
    // released out from under it. If cleanup arrives while the loop is still
    // running it leaves a note instead, and the loop releases both on its way
    // out.
    private final Object teardownLock = new Object();
    private boolean renderThreadDone;
    private boolean releaseOnExit;
    private boolean stopTimeoutLogged;
    private boolean retainedStateReleased;

    private final AtomicInteger pendingFrames = new AtomicInteger(0);
    private final float[] texMatrix = new float[16];
    private volatile boolean stopping;
    private volatile boolean alphaBlendSupported;
    private volatile int maxExtraScreens;

    // Dreama Host multi-screen virtual secondary displays (GL/OpenXR resources owned strictly
    // by the render thread; commands posted from activity/worker threads via extraScreenCmds).
    private static final class ExtraScreenSlot {
        final int slot;
        int screenIndex;
        SurfaceTexture surfaceTexture;
        Surface surface;
        final AtomicInteger pendingFrames = new AtomicInteger(0);
        final float[] texMatrix = new float[16];

        ExtraScreenSlot(int slot) {
            this.slot = slot;
        }
    }

    private static final class ExtraScreenCmd {
        static final int CREATE = 1;
        static final int RESIZE = 2;
        static final int DESTROY = 3;
        static final int DESTROY_ALL = 4;

        final int kind;
        final int screenIndex;
        final int width;
        final int height;
        /** Non-null on DESTROY/RESIZE to match only a specific Surface instance (M3). */
        final Surface expectedSurface;
        final CountDownLatch latch;
        final AtomicReference<Surface> surfaceOut;
        /** Set when acquireExtraScreenSurface times out so render thread skips allocation (LOW 4). */
        final AtomicBoolean cancelled = new AtomicBoolean(false);

        ExtraScreenCmd(int kind, int screenIndex, int width, int height,
                       Surface expectedSurface,
                       CountDownLatch latch, AtomicReference<Surface> surfaceOut) {
            this.kind = kind;
            this.screenIndex = screenIndex;
            this.width = width;
            this.height = height;
            this.expectedSurface = expectedSurface;
            this.latch = latch;
            this.surfaceOut = surfaceOut;
        }
    }

    private final ExtraScreenSlot[] extraSlots = new ExtraScreenSlot[XR_MAX_EXTRA_SCREENS];
    private final ConcurrentLinkedQueue<ExtraScreenCmd> extraScreenCmds = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<Runnable> extraPlacementCmds = new ConcurrentLinkedQueue<>();
    private int lastHostBarScreen = -1;
    private int lastHostBarState = -1;
    private float[] extraPlacementReadBuf;
    private float[] screenDirReadBuf;
    // L4: Render thread is the sole writer of ptWin* state; UI/worker threads only
    // enqueue native commands with monotonic ptWinCmdSeq, and handlePassthroughWindowInput()
    // ignores stale pre-command native echoes until IN_PT_WIN_APPLIED_SEQ catches up.
    private final AtomicInteger ptWinCmdSeq = new AtomicInteger(0);
    private volatile boolean ptWinEnabled;
    private boolean ptWinHasRegion;
    private volatile boolean ptWinEditing;
    private float ptWinCx;
    private float ptWinCy = -com.limelight.local.PassthroughWindowConfig.DEFAULT_DOWN_M;
    private float ptWinCz = -com.limelight.local.PassthroughWindowConfig.DEFAULT_FWD_M;
    private float ptWinW = com.limelight.local.PassthroughWindowConfig.DEFAULT_WIDTH_M;
    private float ptWinD = com.limelight.local.PassthroughWindowConfig.DEFAULT_DEPTH_M;
    private float ptWinH = com.limelight.local.PassthroughWindowConfig.DEFAULT_BOX_HEIGHT_M;
    private float ptWinYaw;
    private int ptWinFrameKind = PT_WIN_FRAME_LOCAL;
    private boolean ptWinPendingDirty;
    private boolean ptWinPendingCommitToast;
    private int ptWinPendingPickerAct = PT_WIN_PICKER_ACT_NONE;
    private volatile boolean pickerPtWinDrawnOn;
    private volatile boolean pickerPtWinDrawnEditing;
    // L4: Remember failed (on, editing) state so picker rebuild thread backs off
    // instead of retrying every frame while the target state is unchanged.
    private volatile boolean pickerPtWinFailed;
    private boolean pickerPtWinFailedOn;
    private boolean pickerPtWinFailedEditing;
    // L5: Off-render-thread Moonlight picker grid rebuild state (drained on render thread).
    private final AtomicReference<PickerGridDrawing> pendingPickerGrid = new AtomicReference<>();
    private boolean pickerPtWinDrawing;

    private static final class PickerGridDrawing {
        final boolean on;
        final boolean editing;
        final ByteBuffer pixels;

        PickerGridDrawing(boolean on, boolean editing, ByteBuffer pixels) {
            this.on = on;
            this.editing = editing;
            this.pixels = pixels;
        }
    }
    // Set once the session has been focused, which is when a launch is through
    private volatile boolean focusedOnce;
    // The session gone to stopping or idle after that, as the listener was
    // last told. Frame loop only.
    private boolean sessionAway;
    private long videoFrameIndex;

    // The depth pipeline. Each capture travels in one of DEPTH_PAIRS pairs of
    // native staging: the frame loop reads it back, the stage thread turns it
    // into model input, the depth thread runs the model, and the stage thread
    // uploads the map (DepthPairs). With two pairs the next frame is read
    // back while the model runs and the last map goes up while the next one
    // runs, so the model is the only stage a map waits on. The frame loop
    // never waits: with no pair free, or a capture already waiting, it skips
    // the frame, so depth runs at whatever rate the model manages. All of it
    // under depthLock, which only the two depth threads ever wait on.
    private final Object depthLock = new Object();
    private final DepthPairs pairs = new DepthPairs(DEPTH_PAIRS);
    // What each stage of a pair's trip cost, when the stage thread started on
    // it, and the frame it came from, each written by the thread doing that
    // stage before it hands the pair on under the lock
    private final long[] pairCaptureNs = new long[DEPTH_PAIRS];
    private final long[] pairFinishNs = new long[DEPTH_PAIRS];
    private final long[] pairStartNs = new long[DEPTH_PAIRS];
    private final long[] pairInferenceNs = new long[DEPTH_PAIRS];
    private final long[] pairFrameIndex = new long[DEPTH_PAIRS];
    private final long[] pairFrameNs = new long[DEPTH_PAIRS];
    // Presentation time of the frame each pair was captured from, for a
    // DepthSource that matches depth to frames (Dreama Host)
    private final long[] pairFramePtsUs = new long[DEPTH_PAIRS];
    // Whether the pair was handed out by the live depth gate (its frame's own depth is ready)
    private final boolean[] pairGated = new boolean[DEPTH_PAIRS];
    // Render thread only: the presentation time of the frame last latched
    private long latchedFramePtsUs;
    private boolean depthExit;
    private int skippedFrames;
    private volatile boolean depthReady;

    // How far behind the picture the depth map is. The map warping a frame was
    // computed from an earlier one, and then reused until the next inference
    // lands, so during camera motion it is spatially offset from the colour it
    // is warping. Measured rather than assumed: these are the frame index and
    // clock reading of the frame the live depth map came from.
    private volatile long publishedFrameIndex;
    private volatile long publishedFrameNs;

    // Stats overlay. Text is drawn to a bitmap on whichever thread reports the
    // stats, then handed to the frame loop, which owns the GL context. Two
    // buffers so the drawing side never writes one the renderer is reading.
    private final Object overlayLock = new Object();
    private boolean overlayReleased;
    private final AtomicReference<ByteBuffer> pendingOverlay = new AtomicReference<>();
    private ByteBuffer[] overlayBuffers;
    private int overlayBufferIndex;
    private Bitmap overlayBitmap;
    private Canvas overlayCanvas;
    private Paint overlayPaint;
    private volatile float lastInferenceMs;
    // Which model, at what size, on which runtime, for the overlay
    private volatile String depthLabel = "";
    private volatile float lastDepthAgeMs;
    private volatile int lastDepthSkips;
    // Maps a second as the last Depth stage line measured them
    private volatile float lastMapsPerSecond;
    // Whether the 3D is on, as the frame before said. The bar and the 3D tab
    // can switch it off for the rest of the session, and while it is off the
    // model is not fed, so it sits idle until it comes back on.
    private volatile boolean stereoLive = true;
    // The eye tracking permission is not refused, or not the platform's to
    // grant. Look to point only works with it.
    private volatile boolean gazeAllowed = true;
    // Where the start stopped, if it did
    private volatile XrStartFailure startFailure;

    // Controller pointer. The native side does the ray maths and hands back a
    // hit point and a button mask, this side turns that into host events. The
    // slots in that array and the ids the panel reports are the IN_ and
    // SETTING_ values in XrShared, so both sides read them off the same file.
    private final float[] inputState = new float[IN_SLOTS];
    private int heldButtons;
    // Gamepad mode's pad as the listener was last told it: plugged in or not,
    // then its buttons, triggers and sticks in the IN_PAD_ order. Frame loop
    // only.
    private boolean padPlugged;
    private final int[] padSent = new int[IN_PAD_RY - IN_PAD_BUTTONS + 1];
    // The host's rumble on that pad as the last word said it, written from
    // the connection's thread, and the word last handed down, frame loop only
    private final Object rumbleLock = new Object();
    private long rumbleCount;
    private volatile long rumbleWord;
    private long rumbleHanded;
    // The head's yaw against the screen, for the virtual surround. Written by
    // the frame loop and read by the audio thread once a block.
    private volatile float headYaw;
    private InputListener inputListener;
    private volatile SessionListener sessionListener;
    private Context prefsContext;
    private PreferenceConfiguration prefConfig;
    // How the controllers are drawn right now, for the palette's 「手模式」
    // row: CONTROLLER_LOOK_MODEL_ON and CONTROLLER_LOOK_HANDS bits, or -1
    // before the session hands them down. Written at the session's start, by
    // the 显示 panel's 手柄模型 row (frame loop) and by setControllerHandMode
    // (palette worker); read by the palette worker each drain.
    private final AtomicInteger controllerLook = new AtomicInteger(-1);
    public static final int CONTROLLER_LOOK_MODEL_ON = 1;
    public static final int CONTROLLER_LOOK_HANDS = 2;

    // The baked rooms that ship with the app, a mesh and its atlases each,
    // named by the picker cell that shows them in roomMeshFile and
    // roomAtlasFiles below
    private static final String ROOM_DIR = "rooms";
    // The controller drawn at each hand when the setting is on, baked the way
    // the rooms are and painted from its vertex colours
    private static final String CONTROLLER_MODEL = "models/controller.room";
    // The Blender-modelled skinned hand drawn in place of the controller in
    // hand mode; missing or invalid bytes fall back to the built-in mesh
    private static final String HAND_MODEL = "models/hand.mesh";

    // Panel art on its way to the GPU. XrPanels streams each sheet through one
    // reusable staging buffer so peak Java direct-buffer memory stays ~2 MB
    // instead of ~43 MB. The splash is drawn before the frame loop starts so it
    // is up from the first frame.
    private final AtomicReference<ByteBuffer> pendingSplash = new AtomicReference<>();
    private final PanelArtStaging panelArtStaging = new PanelArtStaging();
    // The modifiers each keyboard sheet was last drawn with lit, and those the
    // host has been told are held. Frame loop only, and the sheets are only
    // drawn again once the first set is up.
    private final int[] kbSheetMods = new int[KB_STATE_COUNT];
    private boolean kbArtUp;
    private int heldKbMods;
    // One sheet at a time is drawn again off the frame loop, and waits here
    private final AtomicReference<KbSheet> pendingKbSheet = new AtomicReference<>();
    private boolean kbSheetDrawing;

    // The report sheet: what its fields hold, which opening of it is up, and
    // what was last drawn and handed down, all frame loop only. It is drawn
    // again on a thread of its own whenever what it shows changes, one
    // drawing at a time, and goes up from the frame loop once done if it is
    // still for the opening that is up.
    private final Object reportLock = new Object();
    private final XrReportForm reportForm = new XrReportForm();
    private XrPanels.ReportSheet reportArt;
    private int reportOpening;
    private String reportDrawn;
    private boolean reportDrawing;
    private boolean reportSendHanded;
    private final AtomicReference<ReportDrawing> pendingReport = new AtomicReference<>();

    // The values beside the Room or Picture tab's tracks, drawn on the frame
    // loop when the frame says one has moved, and the values last drawn
    private XrPanels.Readout cogReadout;
    private final int[] readoutDrawn = new int[READOUT_VALUES];
    private final int[] readoutWanted = new int[READOUT_VALUES];
    // The toast's sheet, drawn on the frame loop when a notice goes up, and
    // the words of the notices this side raises, each a line and the one
    // under it: queued from any thread, then kept in slots the native side
    // names them by
    private XrPanels.Toast toast;
    private boolean screenAdjustActive;
    private float lastReportedContentPhi = -1.0f;
    private float lastReportedTransportYieldV = -1.0f;
    private final float[] lastReportedScreenGeom = new float[] { Float.NaN, Float.NaN, Float.NaN };
    private boolean lastDmZoneActive;
    private boolean lastDmZoneHover;
    private int lastDmZoneAxis = DMZONE_AXIS_NONE;
    private int lastDmZoneOvhTenths = Integer.MIN_VALUE;
    private int lastDmZoneGapTenths = Integer.MIN_VALUE;
    private int lastDmZoneRows = -1;
    private boolean lastDmSurroundManual;
    private int lastDmSurroundAzTenths = Integer.MIN_VALUE;
    private int lastDmSurroundElevTenths = Integer.MIN_VALUE;
    private int lastDmSurroundRadiusCm = Integer.MIN_VALUE;
    private String lastDmZoneReadoutKey;
    private volatile int lastDanmakuArea = 1;
    private final ScreenReadout.ReadoutCache screenReadoutCache = new ScreenReadout.ReadoutCache();
    private com.limelight.local.StickBadgeRenderer stickBadgeRenderer;
    private String[] screenPresetLabels;
    private String screenInchUnit;
    // The marks on the display tab's cells, drawn on the frame loop when one
    // moves, and the cells they were last drawn for
    private XrPanels.Marks cogMarks;
    // The time and the battery, for the first line of the stats and the strip
    // over the settings panel, and what the strip last said
    private volatile XrClock clock;
    private XrPanels.ClockStrip cogClock;
    private String cogClockDrawn;
    private final int[] marksDrawn = new int[MARK_VALUES];
    private final int[] marksWanted = new int[MARK_VALUES];
    // The tick a press on the panels makes, built once off the frame loop and
    // fed from it, whether one is on its way, and whether the session is over,
    // which a late one is let go for. Handed over under the lock.
    private final Object clickLock = new Object();
    private volatile XrClickSound clickSound;
    private boolean clickSoundStarting;
    private boolean clickSessionOver;
    private final ConcurrentLinkedQueue<NoticeWords> pendingNotices = new ConcurrentLinkedQueue<>();
    private final NoticeWords[] noticeTexts = new NoticeWords[TOAST_TEXT_SLOTS];
    private int noticeSlot;
    // A baked room on its way to the GPU, read off the frame loop like the art
    // above. The native side shows the void in its place until it has landed.
    // The mesh, the atlases and the cell they belong to travel as one, so a
    // room picked while another is being read can never leave the native side
    // with half of each.
    private static final class RoomAssets {
        final int cell;
        final ByteBuffer mesh;
        final int meshBytes;
        // Whole .atlas files, which go up as they were read, in the slot order
        // the mesh's parts name them by
        final ByteBuffer[] atlases;

        RoomAssets(int cell, ByteBuffer mesh, ByteBuffer[] atlases) {
            this.cell = cell;
            this.mesh = mesh;
            this.meshBytes = mesh.remaining();
            this.atlases = atlases;
        }
    }

    private final AtomicReference<RoomAssets> pendingRoom = new AtomicReference<>();
    // The room taken off pendingRoom, going up a piece at a time after each
    // frame. Frame loop thread only.
    // Which piece of startup art may start in a window, and what each kind
    // costs as measured (render thread only)
    private final ArtDrainBudget artBudget = new ArtDrainBudget(System::nanoTime,
            ArtDrainBudget.startupPriors(), ArtDrainBudget.startupFloors(),
            ArtDrainBudget.STARVE_WINDOWS);
    // The windows after frames that ran a piece, since the last summary line
    private long artDrainWindows;
    private long artDrainTotalNs;
    private long artDrainMaxNs;
    private long artDrainOver;
    private final RoomUploadSteps roomUpload = new RoomUploadSteps(new RoomUploadSteps.Gl() {
        @Override
        public void uploadModel(int cell, ByteBuffer mesh, int meshBytes) {
            nativeUploadRoomModel(nativeCtx, mesh, meshBytes, cell);
        }

        @Override
        public boolean beginAtlas(int cell, int slot, ByteBuffer atlas) {
            return nativeBeginRoomAtlas(nativeCtx, atlas, cell, slot);
        }

        @Override
        public int uploadAtlasPart(ByteBuffer atlas, int maxBytes) {
            return nativeUploadRoomAtlasPart(nativeCtx, atlas, maxBytes);
        }

        @Override
        public boolean finish(int cell) {
            return nativeFinishRoomAtlases(nativeCtx, cell);
        }

        @Override
        public void abandon() {
            nativeAbandonRoomAtlases(nativeCtx);
        }

        @Override
        public void onFailed(int cell) {
            handleRoomLoadFailure(cell, "atlas upload failed");
        }
    });
    // Set by the room loader when reading a room fails or throws, drained on the render thread
    private final AtomicInteger pendingRoomFailedCell = new AtomicInteger(-1);
    private volatile String pendingRoomFailedReason;
    private boolean roomInitFailureHandled;
    // The controller model, read once a session off the frame loop, small
    // enough to read whether or not it is shown so the Display tab's row can
    // bring it up at once
    private final AtomicReference<ByteBuffer> pendingControllerModel = new AtomicReference<>();
    // The hand mesh asset, read once a session off the frame loop; ready flag
    // also delivers a missing-asset read so the native side logs the fallback
    private final AtomicReference<ByteBuffer> pendingHandModel = new AtomicReference<>();
    private volatile boolean pendingHandModelReady;
    // Only the room on screen is resident. Every pick takes a new ticket, so a
    // room still being read for an earlier pick is never parked over the one
    // chosen since, and the cell last parked is not read again while it stands.
    // Both only under roomLock, which is what makes the check and the park one
    // step against a pick.
    private final Object roomLock = new Object();
    private int roomTicket;
    private int parkedRoomCell = -1;
    private XrPanels panels;
    private volatile int environmentChoice = ENV_CELL_VOID;
    private volatile boolean passthroughOn;

    /**
     * Pointer events out of the VR session. Called on the frame loop thread.
     * Buttons are 0 left, 1 right, 2 middle.
     */
    public interface InputListener {
        void onVrPointerMove(float u, float v);
        /**
         * Dreama Host multi-screen pointer hit on a virtual secondary display (screenIndex >= 1).
         * Primary screen hits (screenIndex == 0) continue to route through {@link #onVrPointerMove}.
         */
        default void onVrPointerMoveScreen(int screenIndex, float u, float v) {
            if (screenIndex == 0) {
                onVrPointerMove(u, v);
            }
        }
        // Relative mouse motion in host pixels, right and down positive: the
        // head's turn while head aim is on, with the pointer's nudges added,
        // since in that mode nothing moves the mouse to a position
        void onVrMouseMove(int dx, int dy);
        void onVrButton(int button, boolean down);
        void onVrScroll(int clicks);
        // Gamepad mode's pad, the two controllers as one Xbox pad: plugged in
        // or out on the host, then each time it changes what it reads, PAD_
        // button bits, triggers 0 to 255 and sticks -32766 to 32766, up
        // positive. Always plugged in before its first state and let go of
        // before it comes out.
        void onVrGamepadPlugged(boolean plugged);
        void onVrGamepadState(int buttons, int leftTrigger, int rightTrigger,
                              int leftX, int leftY, int rightX, int rightY);
        // A key from the in world keyboard. Unicode with the shift already
        // applied, backspace, tab, enter and space as their control codes, or
        // a virtual key code over KB_CODE_VK. The modifiers, KB_MOD_ bits, are
        // the ones held down on the host while it goes.
        void onVrKey(int code, int modifiers);
        // Ctrl, Alt and Win as lit on the keyboard now, KB_MOD_ bits, which
        // are to be held down on the host until they go out
        void onVrModifiers(int modifiers);
        // The exit prompt was confirmed, so the session is to end
        void onVrExit();
        // Local-playback discrete actions & screen-adjust state (G1)
        default void onVrLocalPlayPause() { }
        default void onVrLocalSeek(int deltaSec) { }
        default void onVrLocalBack(int action) { }
        default void onVrLocalToggleDanmaku() { }
        default void onVrLocalTogglePalette() { }
        // A VR180/360 picture is round the viewer with nothing up over it, so the ray was not
        // drawn, and a trigger or pinch asked for the controls instead of landing on the picture
        default void onVrLocalSummonControls() { }
        default void onVrScreenAdjustChanged(boolean active) { }
        // Local-playback VR Quick Palette frame state & events (G2)
        default void onVrPaletteFrame(boolean open, boolean pinned, boolean handTrackingMode,
                                      boolean dimFallback, float hoverX, float hoverY,
                                      int clickState, int rowStep, boolean rowReset,
                                      int tabStep, int pageStep) { }
        default void onVrPaletteRaiseToggled(boolean enabled, boolean showToast) { }
        default void onVrPaletteUntrackedToast() { }
        default void onVrPaletteLeftHandHint() { }
        default void onVrScreenCenterElevChanged(float elevDeg) { }
        default void onVrScreenGeometryChanged(float elevDeg, float pitchDeg,
                                               float belowSubtitleReserveDeg) { }
        default void onVrScreenDimensionsSaved(float fovDeg, float distM, float nominalWidthM) { }
        default void onVrDepthModelUnavailable() { }
        default void onVrStereoFallbackTo2D() { onVrDepthModelUnavailable(); }
        default void onVrDanmakuUnavailable() { }
        default void onVrSubtitleUnavailable() { }
        default void onVrSubtitleSwapchainReclaimed() { }
        default void onVrContentDepthPhi(float phiDeg) { }
        default void onVrTransportYieldChanged(float yieldVFrac) { }
        default void onVrDanmakuZoneDrag(boolean active, int axis, float overhangDeg, float gapDeg,
                                         int rows, boolean saved, boolean undone, boolean hover,
                                         int effectivePos, int clampMask) { }
        default void onVrSurroundDanmakuDrag(boolean active, int axis, boolean manual,
                                             float azOffsetDeg, float elevDeg, float radiusM,
                                             boolean saved, boolean undone, boolean hover,
                                             boolean resetToAuto) { }
        default void onVrPassthroughWindowChanged(boolean enabled, boolean hasRegion,
                                                  boolean editing, float cx, float cy, float cz,
                                                  float width, float depth, float boxHeight,
                                                  float yawRad, int frameKind, boolean dirty,
                                                  boolean commitToast) { }
        /**
         * Dreama Host per-screen placement overrides changed (screen moved, resized, recentred,
         * or undone). {@code rawEntries} holds the full placed set ({@code count * EXTRA_POSE_FLOATS}
         * floats in primary's reference frame); {@code activeScreenCount} is the total live screen
         * count ({@code 1 + maxActiveExtraScreenIndex}) so the store removes unplaced indices
         * {@code < activeScreenCount} while preserving hidden indices {@code >= activeScreenCount}.
         * Render thread.
         */
        default void onVrExtraScreenPlacementsDirty(float[] rawEntries, int count,
                                                    int activeScreenCount) { }
        /**
         * Dreama Host relative screen directions changed (for protocol v1.2 {@code SCREEN_ARRANGE}).
         * {@code rawDirections} holds {@code count * SCREEN_DIR_FLOATS} floats:
         * {@code [screenIndex, azCentiDeg, elCentiDeg]}. Render thread.
         */
        default void onVrScreenDirectionsDirty(float[] rawDirections, int count) { }
        /**
         * Dreama Host move bar target screen or visual state changed; caller should rasterize the
         * move bar label for {@code screenIndex} (0 = primary, >= 1 = extra) in {@code barState}
         * and post it via {@link #postHostMoveBar(ByteBuffer)}. Render thread.
         */
        default void onVrHostMoveBarChanged(int screenIndex, int barState) { }
    }

    public void setInputListener(InputListener listener) {
        this.inputListener = listener;
    }

    // Told when the runtime ends the session under the stream
    public void setSessionListener(SessionListener listener) {
        this.sessionListener = listener;
    }

    /**
     * Whether the eyes may point, which they may not while the eye tracking
     * permission is refused. Read fresh each frame, so an answer that arrives
     * mid session takes effect on the next. Any thread.
     */
    public void setGazeAllowed(boolean allowed) {
        gazeAllowed = allowed;
    }

    /**
     * How far the head has turned from the screen, in radians, positive to
     * the left, as of the last frame. 0 with the screen locked to the head.
     * Any thread.
     */
    public float getHeadYaw() {
        return headYaw;
    }

    /**
     * The host's rumble for gamepad mode's pad, the two motors as they came:
     * the low one on the left controller, the high one on the right, until
     * the host says otherwise or the pad comes out. Any thread; the frame
     * loop picks it up.
     */
    public void setRumble(short lowFreqMotor, short highFreqMotor) {
        synchronized (rumbleLock) {
            rumbleCount++;
            rumbleWord = XrPad.rumbleWord(rumbleCount, lowFreqMotor, highFreqMotor);
        }
    }

    /**
     * Whether the session has been focused yet. Until it has, the runtime may
     * still be holding the launch, behind a boundary prompt for one, and the
     * activity can be stopped meanwhile without the user having left. Any
     * thread.
     */
    public boolean hasBeenFocused() {
        return focusedOnce;
    }

    /**
     * Says something on the toast inside the session, where a 2d toast or
     * dialog is never seen: a line, and a quieter one under it or null. Any
     * thread; it goes up once the frame loop next comes round.
     */
    public void showNotice(String text, String more) {
        showNotice(text, more, false, null);
    }

    /** Same as {@link #showNotice(String, String)}, running {@code onShown} once the toast is actually uploaded & displayed. */
    public void showNotice(String text, String more, Runnable onShown) {
        showNotice(text, more, false, onShown);
    }

    // The same, where the second line is a path: cut from the middle when it
    // will not fit, so the folder it starts in and the file both stay in view
    private void showNotice(String text, String more, boolean path) {
        showNotice(text, more, path, null);
    }

    private void showNotice(String text, String more, boolean path, Runnable onShown) {
        if (text != null) {
            pendingNotices.add(new NoticeWords(text, more, path, onShown));
        }
    }

    // A notice of this side's own, as it waits for its turn
    private static final class NoticeWords {
        final String text;
        final String more;
        final boolean path;
        Runnable onShown;

        NoticeWords(String text, String more, boolean path, Runnable onShown) {
            this.text = text;
            this.more = more;
            this.path = path;
            this.onShown = onShown;
        }
    }

    /**
     * Told when a VR session could not be started at all, so the activity can
     * do something visible about it rather than stream into a window the
     * headset's shell never shows. Called off the main thread.
     */
    public interface SessionListener {
        // failure says where the start stopped, never null
        void onVrUnavailable(XrStartFailure failure);

        // The runtime ended a running session (quit from the system menu, the
        // session lost, a frame call failing), so nothing will show the
        // stream again. Once at most, from the render thread, and never for
        // a stop the activity asked for. reason is for the log.
        void onVrSessionEnded(String reason);

        // After the first focus the session went to stopping or idle, which
        // is what a removed headset does, and later came back to focused.
        // Once each way, in turn, from the render thread.
        default void onVrSessionAway() {
        }

        default void onVrSessionBack() {
        }

        /**
         * A baked cinema room failed to load (asset read, atlas upload, or room pass init) with
         * no resident room to stay on, so the renderer fell back to the dim passthrough environment
         * rather than leaving a silent black void. Render thread.
         */
        default void onVrRoomFallbackToDim() {
        }

        /**
         * Switching to a new baked cinema room failed while another room was already resident, so
         * the renderer kept {@code residentCell} drawn. Render thread.
         */
        default void onVrRoomFallbackToResident(int residentCell) {
        }
    }

    // How long a start is waited for before it counts as failed
    private static final int INIT_WAIT_SECONDS = 5;

    private volatile String streamHostName;

    /** Before start(): names the PC being streamed for the VR quick menu's Streaming tab. */
    public void setStreamHostName(String hostName) {
        streamHostName = hostName;
    }

    private static native void nativeSetFileLog(String path, int level);
    // Where the last start that failed stopped, as XrStartFailure reads it, or
    // null. Taken once.
    private static native String[] nativeTakeStartFailure();
    // envResTier is the EnvResTier the room renders at: 0 low, 1 standard,
    // 2 high, 3 ultra. fps is the stream's, which the display rate is matched to.
    private native long nativeInit(Activity activity, Context appContext,
                                   int width, int height, int fps,
                                   int stereoMode, int depthWidth, int depthHeight,
                                   boolean depthDebug, int convergence, int depthScale,
                                   boolean handTracking, int sharpenMode, int supersampleMode,
                                   boolean perfOverlay,
                                   boolean ambilight, int ambiLevel, boolean roomLight,
                                   int envResTier, int sessionKind,
                                   boolean startStereoLive, int initialSourceFormat,
                                   boolean depthAlignedEligible, boolean depthAlignedSetting,
                                   boolean liveDepthGated, float liveGateFps);
    private native void nativeSetCaptureDir(long ctx, String dir);
    private native int nativeGetTexId(long ctx);
    private native ByteBuffer nativeGetModelInput(long ctx, int pair);
    private native ByteBuffer nativeGetModelOutput(long ctx, int pair);
    private native long nativeCaptureDepthInput(long ctx, float[] texMatrix, int pair);
    private native long nativeCaptureDepthInputForSlot(long ctx, float[] texMatrix, int pair,
                                                       int alignSlot, long alignSeq);
    private native long nativeFinishDepthCapture(long ctx, int pair);
    private native long nativeUploadDepth(long ctx, int pair);
    private native void nativeDropDepth(long ctx, int pair);
    private native void nativeNotifyNewVideo(long ctx);
    private native void nativeSetDepthPlaybackPaused(long ctx, boolean paused);
    private native void nativeNotifyDepthSeek(long ctx);
    private native void nativeSetSourceVideoSize(long ctx, int width, int height);
    private native void nativeSetDepthAlignedPlayback(long ctx, boolean playing, float speed,
                                                      boolean isLive, float contentFps);
    private native void nativeResetDepthAlignment(long ctx);
    private native long nativeGetAppliedDepthDelayNs(long ctx);
    private native boolean nativeIsDepthAlignedActive(long ctx);
    private native void nativeNoteDepthInferenceNs(long ctx, long inferNs);
    private native long nativeAlignIngestFrame(long ctx, float[] texMatrix,
                                               long mediaPtsUs, long releaseTimeNs);
    private native void nativeAlignMarkDepthSkipped(long ctx, int slot, long frameSeq);
    private native void nativeAlignMarkGatedDepthGone(long ctx, int slot, long frameSeq);
    private native boolean nativeGetGatedRingStatus(long ctx, long[] out);
    private native void nativeSetDepthGating(long ctx, boolean on);
    private native void nativeSetDepthHoldBoundNs(long ctx, long holdNs);
    private native long nativeAlignIngestGated(long ctx, float[] texMatrix, long mediaPtsUs,
                                               boolean needsDepth);
    private native int nativeAlignTakeGatedLags(long ctx, long[] out);
    private native boolean nativeAlignTakeGatedStats(long ctx, long[] out);
    private native boolean nativeBindDepthContext(long ctx);
    private native void nativeUnbindDepthContext(long ctx);
    private native boolean nativeBindDepthStageContext(long ctx);
    private native void nativeUnbindDepthStageContext(long ctx);
    private native int nativeWaitBeginFrame(long ctx);
    private native void nativeRecordVideoLatchNs(long ctx, long latchNs);
    private native void nativeRecordArtDrain(long ctx, long drainNs, long leftNs);
    private native long nativeDisplayPeriodNs(long ctx);
    private native void nativeEndFrame(long ctx, boolean newFrame, float[] texMatrix,
                                       float distance, float quadWidth, float curvature,
                                       boolean headLocked, float separation, boolean eyeSwap,
                                       boolean passthrough);
    private native void nativeUpdateInput(long ctx, float distance, float quadWidth,
                                          float curvature, boolean headLocked,
                                          boolean pointerEnabled, boolean gazeEnabled,
                                          boolean pointerSleep, float[] out);
    private native void nativeSetScreenPose(long ctx, float[] pose, boolean hasExplicitPitch,
                                            float[] faceRef, float[] near);
    // The room's assets name the picker cell they belong to, which the native
    // side turns into its own room style
    private native void nativeUploadRoomModel(long ctx, ByteBuffer mesh, int length, int cell);
    private native boolean nativeBeginRoomAtlas(long ctx, ByteBuffer atlas, int cell, int slot);
    private native int nativeUploadRoomAtlasPart(long ctx, ByteBuffer atlas, int maxBytes);
    private native boolean nativeFinishRoomAtlases(long ctx, int cell);
    private native void nativeAbandonRoomAtlases(long ctx);
    private native int nativeGetResidentRoomCell(long ctx);
    private native boolean nativeHasRoomFailed(long ctx);
    // The controller model's .room file, whole
    private native void nativeUploadControllerModel(long ctx, ByteBuffer mesh, int length);
    // The skinned hand's .mesh file, whole (null/0 logs missing and uses fallback)
    private native void nativeUploadHandModel(long ctx, ByteBuffer mesh, int length);
    // Whether the controller model is drawn, which the Display tab's row
    // then writes back; also sent mid-session by the palette's 「手模式」
    private native void nativeSetControllerModel(long ctx, boolean on);
    // Whether that model is drawn as a hand at each grip rather than the
    // controller, from the settings, or mid-session from 「手模式」
    private native void nativeSetControllerLook(long ctx, boolean hands);
    private native void nativeUploadPicker(long ctx, ByteBuffer grid, ByteBuffer button, int cells);
    private native void nativeUploadCogSheet(long ctx, int art, ByteBuffer sheet);
    private native void nativeUploadCogButton(long ctx, ByteBuffer button);
    private native void nativeUploadCogReadout(long ctx, ByteBuffer strip, int[] values);
    // One room's own Room tab values, by the picker cell that shows it
    private native void nativeSetRoomLevels(long ctx, int cell, int brightness, boolean glow,
                                            int light, int screen);
    // The running model's own separation and convergence, in the preferences'
    // units, which the 3D tab's reset goes back to, and the separations its
    // presets write, in cell order
    private native void nativeSetDepthDefaults(long ctx, int separation, int convergence,
                                               int[] presets);
    // Brightness, contrast, gamma and saturation over the picture, in the
    // PICTURE_ order and units
    private native void nativeSetPicture(long ctx, int[] picture);
    // Keyboard button & layout; sheets stream individually via nativeUploadKeyboardSheet
    private native void nativeUploadKeyboardMeta(long ctx, ByteBuffer buttonIcon,
                                                 float[] keyRects, int[][] codes);
    private native void nativeUploadKeyboardSheet(long ctx, int state, ByteBuffer sheet);
    private native void nativeUploadReport(long ctx, ByteBuffer sheet);
    private native void nativeSetReportSend(long ctx, boolean ready);
    private native void nativeUploadExitSheet(long ctx, int sheet, ByteBuffer pixels);
    private native void nativeUploadExitButton(long ctx, ByteBuffer button, boolean markComplete);
    private native boolean nativeGetCylinderSupported(long ctx);
    private native boolean nativeHasBeenFocused(long ctx);
    // A PRESENCE_ value, for a removed headset's hold
    private native int nativeGetPresence(long ctx);
    // Why the runtime ended the frame loop, or null
    private native String nativeGetExitReason(long ctx);
    private native String nativeGetRuntime(long ctx);
    private native void nativeUploadHandHint(long ctx, ByteBuffer sheet);
    // Stream quick-menu selections on tab 4 (res, bitrate, mouse)
    private native void nativeSetStreamOptions(long ctx, int resCell, int bitrateCell, int mouseCell);
    // Whether this session may show the hand lock hint, before the first frame
    private native void nativeSetHandHint(long ctx, boolean wanted);
    // Whether holding trigger+stick enters screen adjustment in local playback (§3.8)
    private native void nativeSetTriggerScreenAdjust(long ctx, boolean enabled);
    // G2: Whether screen tilts in pitch+yaw to face viewer (default true; false = vertical)
    private native void nativeSetScreenFaceViewer(long ctx, boolean enabled);
    // G1: Upload 256x256 RGBA stick badge pixels (local playback only, lazy swapchain)
    private native void nativeUploadStickBadge(long ctx, ByteBuffer pixels);
    private native void nativeUploadStereoButton(long ctx, ByteBuffer off, ByteBuffer on);
    private native void nativeUploadRayButton(long ctx, ByteBuffer off, ByteBuffer on);
    private native void nativeUploadAimButton(long ctx, ByteBuffer off, ByteBuffer on);
    private native void nativeUploadPadButton(long ctx, ByteBuffer off, ByteBuffer on);
    private native void nativeUploadSplash(long ctx, ByteBuffer sheet);
    // The toast's words for a notice just gone up, and a notice of this
    // side's own to be queued, a TOAST_TEXT under its slot
    private native void nativeUploadToast(long ctx, ByteBuffer sheet, int kind, int arg);
    private native void nativePushNotice(long ctx, int kind, int arg);
    private native void nativeUploadCogMarks(long ctx, ByteBuffer strip);
    private native void nativeUploadCogClock(long ctx, ByteBuffer strip);
    // Whether a press ticks, which the display tab's row reads back
    private native void nativeSetClickSound(long ctx, boolean on);
    // Whether a session starts with the ray drawn, which the bar's ray button
    // and the Display tab's row then switch for the session
    private native void nativeSetShowRay(long ctx, boolean on);
    // Whether a session starts with head aim on, its pixels a degree and its
    // dead zone in degrees a second
    private native void nativeSetHeadAim(long ctx, boolean on, int sensitivity, int deadZone);
    // Whether a session starts in gamepad mode, and the sticks' dead zone in
    // the whole percent the settings keep for a real pad
    private native void nativeSetGamepad(long ctx, int shortcut, int deadzonePercent);
    // The host's rumble on the pad, each motor 0 to 65535
    private native void nativeSetRumble(long ctx, int lowMotor, int highMotor);
    // The depth model will make no map this session, so the splash stops
    // waiting for one. Any thread.
    private native void nativeDepthGaveUp(long ctx);
    private native int nativeTakeReclaimedSwapchains(long ctx);
    private native boolean nativeGetAlphaBlendSupported(long ctx);
    private native int nativeGetMaxExtraScreens(long ctx);
    private native int nativeCreateExtraScreen(long ctx, int slot, int screenIndex, int width, int height);
    private native void nativeSetExtraScreenSize(long ctx, int slot, int width, int height);
    private native void nativeDestroyExtraScreen(long ctx, int slot);
    private native void nativeBlitExtraScreen(long ctx, int slot, float[] texMatrix);
    private native void nativeUploadHostMoveBar(long ctx, ByteBuffer sheet);
    private native void nativeSetExtraScreenPlacement(long ctx, int screenIndex, float[] pose,
                                                      boolean hasExplicitPitch, float[] faceRef,
                                                      float nominalWidthM);
    private native void nativeResetExtraScreenPlacements(long ctx);
    private native int nativeGetActiveScreenCount(long ctx);
    private native void nativeRequestScreenDirectionsSync(long ctx);
    private native int nativeGetExtraScreenPlacements(long ctx, float[] out);
    private native int nativeGetScreenDirections(long ctx, float[] out);
    private native void nativeSetPassthroughWindow(long ctx, boolean enabled, boolean hasRegion,
                                                   float cx, float cy, float cz,
                                                   float width, float depth, float boxHeight,
                                                   float yaw, int frameKind, int cmdSeq);
    private native void nativeSetPassthroughWindowEnabled(long ctx, boolean enabled, int cmdSeq);
    private native void nativeSetPassthroughWindowEdit(long ctx, int cmd, int cmdSeq);
    private native void nativePanelArtGaveUp(long ctx);
    private native void nativeSetEnvironment(long ctx, int choice);
    private native void nativeUploadOverlay(long ctx, ByteBuffer pixels, int width, int height);
    // depth3d: the local player's transport strip, its visibility, and the
    // switch that takes the host-only buttons off the bar
    private native void nativeUploadTransport(long ctx, ByteBuffer pixels);
    private native void nativeSetTransport(long ctx, boolean visible);
    private native void nativeSetLocalMedia(long ctx, boolean on);
    private native void nativeSetSessionKind(long ctx, int sessionKind);
    private native void nativeSetPerfOverlayVisible(long ctx, boolean visible);
    // depth3d G2: VR Quick Palette & passthrough dimmer native controls
    private native void nativeUploadPalette(long ctx, ByteBuffer sheet);
    // Round the viewer the bar's controls drawn over the palette's top edge
    // (DOCK_TEX_W x DOCK_TEX_H, rows top down), and whether its track seeks
    private native void nativeUploadDock(long ctx, ByteBuffer sheet, boolean scrub);
    // Round the viewer the first trigger press: the palette up in front, never shut
    private native void nativeSummonPalette(long ctx);
    private native void nativeSetPaletteHand(long ctx, boolean rightHand);
    private native void nativeSetPaletteRowMask(long ctx, int mask);
    private native void nativeSetPaletteOptions(long ctx, boolean raiseToShow, boolean debugPoke,
                                                boolean debugHandRaise, boolean debugHandPoke);
    private native void nativeNotifyPalettePlaybackStart(long ctx);
    private native void nativeMarkPaletteEdited(long ctx);
    private native void nativeOpenPaletteFromBar(long ctx);
    private native void nativeTogglePalettePin(long ctx);
    private native void nativeClosePalette(long ctx);
    private native void nativeSetPassthroughDim(long ctx, boolean dim);
    private native void nativeSetStereoStrength(long ctx, boolean on, float separation,
                                                float convergence, float depthLocal);
    private native void nativeSetStereoSourceFormat(long ctx, int format);
    private native void nativeSetImmersiveMode(long ctx, int projection, int layout);
    private native void nativeSetPictureHold(long ctx, boolean on);
    private native void nativeSetImmersiveOwnPass(long ctx, boolean on);
    // What the viewer set round the viewer for their own eyes (the palette's 舒适 tab)
    private native void nativeSetImmersiveComfort(long ctx, float uiDistM, float parallaxDeg,
                                                  float verticalDeg, float pitchDeg,
                                                  float rollDeg, int dimPct);
    private native void nativeSetLocalScreenDimensions(long ctx, float fovDeg, float distM,
                                                       float curvature, float nominalW);
    private native void nativeSetLocalScreenGiant(long ctx, boolean on, float fovDeg, float distM,
                                                  float curvature, float nominalW);
    private native void nativeSetLocalScreenNominalWidth(long ctx, float nominalW);
    private native void nativeTriggerPaletteHaptic(long ctx, int kind);
    private native boolean nativeEnsureDepthModel(long ctx);
    // depth3d G4: GPU-accelerated instanced danmaku RGBA8 atlas, slot-generation & anchor-clock bridge
    private native int nativeGetDanmakuUploadQueueFree(long ctx);
    private native boolean nativeUploadDanmakuAtlasPatch(long ctx, int x, int y, int w, int h,
                                                         int slotIndex, int slotGen,
                                                         ByteBuffer rgbaPixels);
    private native void nativeClearDanmakuAtlas(long ctx);
    private native boolean nativeGetDanmakuResolvedLayout(long ctx, float[] out);
    private native void nativeSetDanmakuSnapshot(long ctx, boolean enabled, boolean paused,
                                                 long anchorTimelineMs, long anchorMonoNs,
                                                 boolean clockReset,
                                                 float areaBotFrac, float globalOpacity,
                                                 int curveMode, float customCurvePct,
                                                 boolean floatAuto, float floatPct,
                                                 float spreadPct,
                                                 int position, int area, float overhangDeg,
                                                 float gapDeg, int rows, float fontDeg,
                                                 int backingMode, boolean shadowOn,
                                                 boolean debugLiftInsideCap, int outlineMode,
                                                 boolean animateDepth,
                                                 boolean surroundManual, float surroundAzOffsetDeg,
                                                 float surroundElevDeg, float surroundRadiusM,
                                                 int snapEffectivePos,
                                                 float snapZoneWidthDeg, float snapZoneHeightDeg,
                                                 float snapTexMarginDeg,
                                                 float[] instances, int count);
    // depth3d G3: single-layer static subtitle surface (1440x400 RGBA8) & placement state
    private native void nativeUploadSubtitle(long ctx, ByteBuffer sheet, int cueId);
    private native void nativeSetSubtitleState(long ctx, boolean visible, int cueId,
                                               float posDeg, int curveMode, float customCurvePct,
                                               boolean floatAuto, int floatAutoOffset,
                                               int floatFixedSteps, boolean animateDepth,
                                               int posMode, boolean trackActive,
                                               float contentHeightFrac, float reserveHeightFrac,
                                               boolean authoredTop);

    private final TransportBufferQueue transportQueue =
            new TransportBufferQueue(TRANSPORT_WIDTH * TRANSPORT_HEIGHT * 4);
    private final TransportBufferQueue paletteQueue =
            new TransportBufferQueue(PALETTE_TEX_W * PALETTE_TEX_H * 4);
    private final TransportBufferQueue subtitleQueue =
            new TransportBufferQueue(SUBTITLE_TEX_W * SUBTITLE_TEX_H * 4);
    private final int[] polledSubtitleCueId = new int[1];
    // The dock's art, its tag whether the track seeks
    private final TransportBufferQueue dockQueue =
            new TransportBufferQueue(DOCK_TEX_W * DOCK_TEX_H * 4);
    private final int[] polledDockScrub = new int[1];
    // Dreama Host dynamic move-bar pill (512x96 RGBA8, shows screen name + hover/drag state).
    private final TransportBufferQueue hostMoveBarQueue =
            new TransportBufferQueue(HOST_BAR_TEX_W * HOST_BAR_TEX_H * 4);
    // IN_IMMERSIVE_DOCK / IN_PALETTE_DOCK of the last frame, written by the render thread on a change
    private volatile boolean immersiveDock;
    private volatile boolean paletteDock;
    private final Object localEnvLock = new Object();
    private int pendingLocalEnvCell = -1;
    private boolean pendingLocalEnvDim;
    private MidasDepthSource.Spec lazyDepthSpec;
    private MidasDepthSource.Route lazyDepthRoute;
    private boolean depthThreadStarted;
    private boolean firstDepthCapturePending;
    private volatile boolean localMedia;
    private volatile int sessionKind = SESSION_KIND_MOONLIGHT;
    private volatile int initialEnvCell = -1;
    private volatile boolean initialPassthroughDim;
    private volatile boolean depthAlignedEligible;
    // Zero-allocation timestamp matcher pairing ExoPlayer's video frame metadata
    // (ptsUs, releaseTimeNs) to SurfaceTexture.getTimestamp() on the render thread.
    private final com.limelight.local.AlignedDepthRenderersFactory.FrameMetadataMatcher frameMetaMatcher =
            new com.limelight.local.AlignedDepthRenderersFactory.FrameMetadataMatcher();
    private final long[] matchedFrameMeta = new long[2];
    private volatile boolean cylinderSupportedCached = true;
    private volatile boolean initialStereoLive = true;
    private volatile int initialSourceFormat = STEREO_SRC_AUTO;
    // The last immersive request, guarded by nativeLock (setImmersiveMode)
    private int immersiveProjection = IMMERSIVE_PROJ_FLAT;
    private int immersiveLayout = IMMERSIVE_LAYOUT_MONO;
    // The session has the request above
    private boolean immersiveSent;
    // A new file's picture held back until its shape is known, and the palette's 兼容 for a
    // picture round the viewer; guarded by nativeLock, sent again as a session starts
    private boolean pictureHold;
    private boolean immersiveOwnPass;
    // What the viewer set round the viewer for their own eyes, guarded by nativeLock and sent
    // again as a session starts; a distance of 0 and a dim under 0 are the defaults
    private float comfortUiDistM;
    private float comfortParallaxDeg;
    private float comfortVerticalDeg;
    private float comfortPitchDeg;
    private float comfortRollDeg;
    private int comfortDimPct = -1;
    private final java.util.concurrent.atomic.AtomicBoolean depthUnavailableNotified =
            new java.util.concurrent.atomic.AtomicBoolean(false);
    private final java.util.concurrent.atomic.AtomicBoolean stereoFallbackNotified =
            new java.util.concurrent.atomic.AtomicBoolean(false);
    private final java.util.concurrent.atomic.AtomicBoolean danmakuUnavailableNotified =
            new java.util.concurrent.atomic.AtomicBoolean(false);
    private final java.util.concurrent.atomic.AtomicBoolean subtitleUnavailableNotified =
            new java.util.concurrent.atomic.AtomicBoolean(false);
    private volatile boolean stereoRequestedThisSession;
    private volatile String lastOverlayText;

    /**
     * Builds the depth source for a session, on the depth thread, for maps of
     * mapSize (the staging buffers initialize() gets). localModel
     * builds the on-device model the default path would use, for a source
     * that falls back to it; it must only be called on that thread.
     */
    public interface DepthSourceFactory {
        DepthSource create(DepthSize mapSize, java.util.function.Supplier<DepthSource> localModel);
    }

    private volatile DepthSourceFactory depthSourceFactory;

    /**
     * Before start(): depth comes from this factory's source instead of the
     * on-device model (Dreama Host: depth from the Mac). Each estimate() is
     * preceded by DepthSource.onPairFrame with that frame's presentation time.
     */
    public void setDepthSourceFactory(DepthSourceFactory factory) {
        depthSourceFactory = factory;
    }

    /**
     * Per-frame depth for a live stream whose depth comes with the frames
     * (Dreama Host): which frames carry one and whether it is here yet. With
     * a gate set, the renderer can hold each such frame in the depth ring
     * until its own depth is ready, presenting the frame and its depth in the
     * same step (see xr_depthalign.h, live gated mode).
     */
    public interface LiveDepthGate {
        int READY = 0;
        int PENDING = 1;
        int GONE = 2;

        /** Whether the frame presented at ptsUs announced a depth of its own. Render thread. */
        boolean frameNeedsDepth(long ptsUs);

        /** READY, PENDING or GONE (it will not come) for that frame's own depth. Render thread. */
        int depthState(long ptsUs);

        /**
         * Whether the depth is coming from somewhere else for now (the source's own on-device model):
         * captures then run on the usual schedule, not per frame. Render thread.
         */
        default boolean wantsDeviceDepth() {
            return false;
        }
    }

    private volatile LiveDepthGate liveDepthGate;
    private volatile float liveDepthGateFps = 60.0f;
    private volatile boolean depthGatingOn;
    private volatile long depthHoldBoundNs = 33_000_000L;

    /**
     * Before start(): turns on the live depth-gated ring for this session, off
     * until setDepthGating(true). The ring's memory is planned from what
     * nativeInit is given, so a call after start() cannot take effect: it is
     * logged as an error and ignored (getGatedRingStatus then reads OFF, which
     * the player's GatedRingCheck reports as not in place).
     */
    public void setLiveDepthGate(LiveDepthGate gate, float contentFps) {
        if (startClaimed.get()) {
            LimeLog.severe("depth3d: setLiveDepthGate called after start(); ignored, the gated"
                    + " ring is planned at nativeInit (call it before start)");
            return;
        }
        liveDepthGate = gate;
        liveDepthGateFps = contentFps;
    }

    /** Any thread: hold frames for their own depth (true) or present them as they come (false, drains). */
    public void setDepthGating(boolean on) {
        synchronized (nativeLock) {
            boolean prev = depthGatingOn;
            depthGatingOn = on;
            if (nativeCtx != 0 && liveDepthGate != null) {
                LiveGatedFramePath.onSetDepthGating(prev, on, new LiveGatedFramePath.ToggleOps() {
                    @Override
                    public void resetRing() {
                        gatedPendingClear = true;
                        nativeResetDepthAlignment(nativeCtx);
                    }

                    @Override
                    public void setNativeDepthGating(boolean enable) {
                        nativeSetDepthGating(nativeCtx, enable);
                    }
                });
            }
        }
    }

    /** Any thread: the longest a frame waits for its depth past its arrival. */
    public void setDepthHoldBoundNs(long holdNs) {
        depthHoldBoundNs = holdNs;
        synchronized (nativeLock) {
            if (nativeCtx != 0 && liveDepthGate != null) {
                nativeSetDepthHoldBoundNs(nativeCtx, holdNs);
            }
        }
    }

    /** Any thread: depth-ready lags (ns, arrival to ready) since the last call; returns how many. */
    public int takeGatedDepthLags(long[] out) {
        synchronized (nativeLock) {
            return (nativeCtx != 0 && liveDepthGate != null) ? nativeAlignTakeGatedLags(nativeCtx, out) : 0;
        }
    }

    /**
     * Any thread: the last finished 5 s window of the gated ring, once (out
     * holds 11: presented, exact, held, fallback, between, forced, hold p50
     * ms, hold p95 ms, mean held us, smoothed hold us, bound us).
     */
    public boolean takeGatedDepthStats(long[] out) {
        synchronized (nativeLock) {
            return nativeCtx != 0 && liveDepthGate != null && nativeAlignTakeGatedStats(nativeCtx, out);
        }
    }

    /** Any thread: how long the gated ring is holding pictures now, smoothed (0 when not in use). */
    public long getGatedHoldNs() {
        synchronized (nativeLock) {
            return (nativeCtx != 0 && liveDepthGate != null) ? nativeGetAppliedDepthDelayNs(nativeCtx) : 0L;
        }
    }

    /**
     * Any thread: whether the live depth-gated ring is really in place in the
     * native renderer. out holds 4: state (GATED_RING_*), ring slots, ring in
     * use now (0/1), frames the ring has presented this session. Lets the
     * player check, on the device, that the start order gave the ring its memory.
     * Read whenever the renderer runs, so a session started without the gate
     * reads OFF rather than nothing.
     */
    public boolean getGatedRingStatus(long[] out) {
        synchronized (nativeLock) {
            return nativeCtx != 0 && nativeGetGatedRingStatus(nativeCtx, out);
        }
    }

    /** getGatedRingStatus states (xr_depthalign.h DEPTH_ALIGN_GATED_STATE_*). */
    public static final int GATED_RING_OFF = 0;
    public static final int GATED_RING_WAITING = 1;
    public static final int GATED_RING_READY = 2;
    public static final int GATED_RING_ACTIVE = 3;
    public static final int GATED_RING_MISSING = 4;
    public static final int GATED_RING_OVER_CAP = 5;
    public static final int GATED_RING_GL_FAILED = 6;

    /**
     * Any thread: a new stream on the same session (a reconnect). The gated
     * ring forgets the frames it holds and the depths it was waiting for, so
     * nothing from the last stream is shown or matched against the new one.
     */
    public void resetLiveDepthGate() {
        if (liveDepthGate == null) {
            return;
        }
        gatedPendingClear = true;
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeResetDepthAlignment(nativeCtx);
            }
        }
    }

    // Set by resetLiveDepthGate, taken by the render thread before it next looks at gatedCount
    private volatile boolean gatedPendingClear;

    // Render thread: gated frames waiting for their depth, oldest first
    private static final int GATED_PENDING_MAX = 16;
    private final int[] gatedSlot = new int[GATED_PENDING_MAX];
    private final long[] gatedSeq = new long[GATED_PENDING_MAX];
    private final long[] gatedPtsUs = new long[GATED_PENDING_MAX];
    private final long[] gatedIngestNs = new long[GATED_PENDING_MAX];
    private int gatedCount;

    private boolean hasPalette() {
        return sessionKind == SESSION_KIND_LOCAL_FILE || sessionKind == SESSION_KIND_DREAMA_HOST;
    }

    private boolean isDreamaHost() {
        return sessionKind == SESSION_KIND_DREAMA_HOST;
    }

    /** Before start(): this session plays a local file rather than a stream. */
    public void setLocalMedia(boolean on) {
        localMedia = on;
        sessionKind = on ? SESSION_KIND_LOCAL_FILE : SESSION_KIND_MOONLIGHT;
    }

    /**
     * Before start(): sets the session kind (SESSION_KIND_MOONLIGHT, SESSION_KIND_LOCAL_FILE,
     * or SESSION_KIND_DREAMA_HOST). Keeps {@code localMedia} strictly true only for local files
     * so file-only features (danmaku, subtitles, transport dock, local depth auto-convergence)
     * never activate in streaming sessions while Dreama Host still receives the VR palette,
     * cinema room, and screen controls.
     */
    public void setSessionKind(int kind) {
        sessionKind = (kind == SESSION_KIND_LOCAL_FILE || kind == SESSION_KIND_DREAMA_HOST)
                ? kind : SESSION_KIND_MOONLIGHT;
        localMedia = (sessionKind == SESSION_KIND_LOCAL_FILE);
    }

    /**
     * Before start(): overrides the starting environment cell (and optional passthrough dim)
     * without reading or modifying the global Moonlight {@code vr_environment_id} pref.
     */
    public void setInitialEnvironment(int envCell, boolean passthroughDim) {
        if (cellExists(envCell)) {
            initialEnvCell = envCell;
            initialPassthroughDim = passthroughDim && envCell == ENV_CELL_PASSTHROUGH;
        }
    }

    /** Updates picture grading (brightness, contrast, gamma, saturation) live on any thread. */
    public void setPicture(int[] picture) {
        if (picture == null || picture.length < PICTURE_VALUES) {
            return;
        }
        int[] copy = Arrays.copyOf(picture, PICTURE_VALUES);
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetPicture(nativeCtx, copy);
            }
        }
        PreferenceConfiguration p = prefConfig;
        if (p != null) {
            p.vrPicture = copy;
        }
    }

    /** Shows or hides the in-headset performance stats overlay live on any thread. */
    public void setPerfOverlayEnabled(boolean on) {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetPerfOverlayVisible(nativeCtx, on);
            }
        }
        PreferenceConfiguration p = prefConfig;
        if (p != null) {
            p.enablePerfOverlay = on;
        }
        if (on) {
            republishOverlayForShow();
        }
    }

    /**
     * Before start(): marks this session eligible for frame-exact delayed depth alignment
     * (only local / WebDAV / DLNA / plugin VOD playback; never PC streaming or AirPlay).
     */
    public void setDepthAlignedEligible(boolean eligible) {
        depthAlignedEligible = eligible;
    }

    /**
     * Debug builds only: reads {@code debug.dreama.depth.aligned} (0/1, or -1 if unset)
     * before constructing ExoPlayer so stock renderers stay in place when alignment is off.
     */
    public static int readDebugDepthAlignedOverride() {
        if (!com.limelight.BuildConfig.DEBUG) {
            return -1;
        }
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            String v = (String) sp.getMethod("get", String.class, String.class)
                    .invoke(null, "debug.dreama.depth.aligned", "");
            if (v != null && !v.isEmpty()) {
                return v.charAt(0) != '0' ? 1 : 0;
            }
        } catch (Throwable ignored) {
        }
        return -1;
    }

    /** Records decoded frame timing from ExoPlayer's VideoFrameMetadataListener (zero allocation). */
    public void onVideoFrameMetadata(long presentationTimeUs, long releaseTimeNs) {
        frameMetaMatcher.record(presentationTimeUs, releaseTimeNs);
    }

    private final DepthPlaybackSignals.NativeCallbacks depthSignalCallbacks =
            new DepthPlaybackSignals.NativeCallbacks() {
                @Override
                public void setDepthAlignedPlayback(long ctx, boolean playing, float speed,
                                                    boolean isLive, float contentFps) {
                    nativeSetDepthAlignedPlayback(ctx, playing, speed, isLive, contentFps);
                }

                @Override
                public void resetDepthAlignment(long ctx) {
                    nativeResetDepthAlignment(ctx);
                }

                @Override
                public void setDepthPlaybackPaused(long ctx, boolean paused) {
                    nativeSetDepthPlaybackPaused(ctx, paused);
                }

                @Override
                public void notifyDepthSeek(long ctx) {
                    nativeNotifyDepthSeek(ctx);
                }

                @Override
                public void setSourceVideoSize(long ctx, int width, int height) {
                    nativeSetSourceVideoSize(ctx, width, height);
                }
            };

    /** Updates playback state for frame-exact depth alignment (any thread). */
    public void setDepthAlignedPlayback(boolean playing, float speed, boolean isLive,
                                        float contentFps) {
        DepthPlaybackSignals.forwardAlignedPlayback(
                depthAlignedEligible, nativeCtx, playing, speed, isLive, contentFps,
                depthSignalCallbacks);
    }

    /** Flushes buffered frames in the alignment ring on seek / track switch / new item (any thread). */
    public void resetDepthAlignment() {
        frameMetaMatcher.clear();
        DepthPlaybackSignals.forwardResetAlignment(
                depthAlignedEligible, nativeCtx, depthSignalCallbacks);
    }

    /**
     * Updates playback pause state for depth post-processing (e.g. static overlay
     * detector), always reaching native state whether aligned depth is on or off.
     */
    @Override
    public void setDepthPlaybackPaused(boolean paused) {
        DepthPlaybackSignals.forwardPlaybackPaused(nativeCtx, paused, depthSignalCallbacks);
    }

    /**
     * Notifies depth post-processing of a playback seek / discontinuity, always
     * reaching native logo state whether aligned depth is on or off.
     */
    @Override
    public void notifyDepthSeek() {
        DepthPlaybackSignals.forwardDepthSeek(nativeCtx, depthSignalCallbacks);
    }

    /**
     * Updates the decoder's actual current video dimensions so OES Catmull-Rom
     * warp sampling hits true texel centres across adaptive HLS/DASH switches
     * and MediaCodec output format changes (any thread).
     */
    @Override
    public void setSourceVideoSize(int width, int height) {
        DepthPlaybackSignals.forwardSourceVideoSize(nativeCtx, width, height, depthSignalCallbacks);
    }

    /** Returns the active wall-clock presentation delay held in the depth ring (0 when inactive). */
    public long getAppliedDepthDelayNs() {
        if (!depthAlignedEligible) {
            return 0L;
        }
        long c = nativeCtx;
        return c != 0 ? nativeGetAppliedDepthDelayNs(c) : 0L;
    }

    /** Before start(): allows local playback to start with 3D off while keeping stereo ready to toggle on. */
    public void setInitialStereoLive(boolean on) {
        initialStereoLive = on;
    }

    /** Before start(): sets initial stereo source format (AUTO / SBS / OU) so swapchain & depth init match frame 0. */
    public void setInitialSourceFormat(int format) {
        initialSourceFormat = format;
    }

    private void markDepthModelUnavailable() {
        long ctx = nativeCtx;
        if (ctx != 0) {
            nativeDepthGaveUp(ctx);
        }
        if (depthUnavailableNotified.compareAndSet(false, true)) {
            InputListener listener = inputListener;
            if (listener != null) {
                listener.onVrDepthModelUnavailable();
            }
        }
    }

    private void markStereoFallbackTo2D() {
        long ctx = nativeCtx;
        if (ctx != 0) {
            nativeDepthGaveUp(ctx);
        }
        if (stereoFallbackNotified.compareAndSet(false, true)) {
            InputListener listener = inputListener;
            if (listener != null) {
                listener.onVrStereoFallbackTo2D();
            }
        }
    }

    public boolean isCylinderSupported() {
        return cylinderSupportedCached;
    }

    public boolean postPalette(ByteBuffer pixels) {
        return paletteQueue.post(pixels);
    }

    /**
     * Posts a rasterized {@code HOST_BAR_TEX_W x HOST_BAR_TEX_H} RGBA8 move bar texture for
     * Dreama Host's active screen name pill. Copied so caller may reuse {@code pixels} immediately.
     */
    public boolean postHostMoveBar(ByteBuffer pixels) {
        return hostMoveBarQueue.post(pixels);
    }

    /**
     * Round the viewer the bar's controls over the palette's top edge: DOCK_TEX_W x DOCK_TEX_H
     * RGBA, rows top down, and whether its track takes a press to scrub (there is something to
     * seek and no error). Copied, so the caller can reuse {@code pixels} at once.
     */
    public boolean postDock(ByteBuffer pixels, boolean scrub) {
        return dockQueue.post(pixels, scrub ? 1 : 0);
    }

    /**
     * Whether the picture is round the viewer with the bar's controls on the palette's dock, as
     * of the last frame: the screen-attached bar is not drawn then, so its presses are none of
     * the bar's. False on a flat screen, and round the viewer where the dock's chain could not be
     * made or the picture went back on the screen (the bar is up as before).
     */
    public boolean isImmersiveDock() {
        return immersiveDock;
    }

    /**
     * Whether local playback shows the transport dock strip above the palette (both flat and
     * immersive local playback whenever the dock swapchain is available; false for PC streaming
     * or if the dock swapchain failed).
     */
    public boolean isPaletteDock() {
        return paletteDock;
    }

    /** Posts a rasterized 1440x400 RGBA8 subtitle frame with atomic cueId from the worker thread (S2). */
    public boolean postSubtitle(ByteBuffer pixels, int cueId) {
        return subtitleQueue.post(pixels, cueId);
    }

    /** Updates subtitle visibility, position, curvature, and shared float depth without blocking render. */
    public void setSubtitleState(boolean visible, int cueId, float posDeg,
                                 int curveMode, float customCurvePct,
                                 boolean floatAuto, int floatAutoOffset,
                                 int floatFixedSteps, boolean animateDepth) {
        setSubtitleState(visible, cueId, posDeg, curveMode, customCurvePct,
                floatAuto, floatAutoOffset, floatFixedSteps, animateDepth,
                SUBTITLE_POS_BELOW, visible, 0.38f, visible ? 0.38f : 0.0f, false);
    }

    /** Updates subtitle visibility, placement mode (BELOW/INSIDE), content height fraction, and depth. */
    public void setSubtitleState(boolean visible, int cueId, float posDeg,
                                 int curveMode, float customCurvePct,
                                 boolean floatAuto, int floatAutoOffset,
                                 int floatFixedSteps, boolean animateDepth,
                                 int posMode, boolean trackActive,
                                 float contentHeightFrac, boolean authoredTop) {
        setSubtitleState(visible, cueId, posDeg, curveMode, customCurvePct,
                floatAuto, floatAutoOffset, floatFixedSteps, animateDepth,
                posMode, trackActive, contentHeightFrac,
                trackActive ? contentHeightFrac : 0.0f, authoredTop);
    }

    /** Updates subtitle visibility, placement mode (BELOW/INSIDE), content & stable reserve height fracs, and depth. */
    public void setSubtitleState(boolean visible, int cueId, float posDeg,
                                 int curveMode, float customCurvePct,
                                 boolean floatAuto, int floatAutoOffset,
                                 int floatFixedSteps, boolean animateDepth,
                                 int posMode, boolean trackActive,
                                 float contentHeightFrac, float reserveHeightFrac,
                                 boolean authoredTop) {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetSubtitleState(nativeCtx, visible, cueId, posDeg,
                        curveMode, customCurvePct, floatAuto, floatAutoOffset,
                        floatFixedSteps, animateDepth, posMode, trackActive,
                        contentHeightFrac, reserveHeightFrac, authoredTop);
            }
        }
    }

    public void setPaletteHand(boolean rightHand) {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetPaletteHand(nativeCtx, rightHand);
            }
        }
    }

    public void setPaletteRowMask(int mask) {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetPaletteRowMask(nativeCtx, mask);
            }
        }
    }

    public void setPaletteOptions(boolean raiseToShow, boolean debugPoke,
                                  boolean debugHandRaise, boolean debugHandPoke) {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetPaletteOptions(nativeCtx, raiseToShow,
                        BuildConfig.DEBUG && debugPoke,
                        BuildConfig.DEBUG && debugHandRaise,
                        BuildConfig.DEBUG && debugHandPoke);
            }
        }
    }

    public void notifyPalettePlaybackStart() {
        if (!hasPalette()) {
            return;
        }
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeNotifyPalettePlaybackStart(nativeCtx);
            }
        }
    }

    /**
     * The palette's 「手模式」: hands at each grip when on, the controller when
     * off, and the model drawn either way, so leaving hand mode shows the
     * controller rather than nothing. Applied at once; the caller saves it.
     */
    public void setControllerHandMode(boolean hands) {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetControllerModel(nativeCtx, true);
                nativeSetControllerLook(nativeCtx, hands);
            }
        }
        PreferenceConfiguration p = prefConfig;
        if (p != null) {
            p.vrControllerModel = true;
            p.vrControllerHands = hands;
        }
        controllerLook.set(CONTROLLER_LOOK_MODEL_ON | (hands ? CONTROLLER_LOOK_HANDS : 0));
    }

    /**
     * How the controllers are drawn right now as CONTROLLER_LOOK_* bits, or -1
     * while no session has handed them down.
     */
    public int getControllerLookState() {
        return controllerLook.get();
    }

    // Only the model's switch, from the 显示 panel's row: the look stays
    private void noteControllerModel(boolean on) {
        int cur;
        int next;
        do {
            cur = controllerLook.get();
            if (cur < 0) {
                return;
            }
            next = on ? (cur | CONTROLLER_LOOK_MODEL_ON) : (cur & ~CONTROLLER_LOOK_MODEL_ON);
        } while (!controllerLook.compareAndSet(cur, next));
    }

    public void markPaletteEdited() {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeMarkPaletteEdited(nativeCtx);
            }
        }
    }

    public void openPaletteFromBar() {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeOpenPaletteFromBar(nativeCtx);
            }
        }
    }

    /** Round the viewer: the palette up in front of the eyes, with the dock; never shuts it. */
    public void summonPalette() {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSummonPalette(nativeCtx);
            }
        }
    }

    public void togglePalettePin() {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeTogglePalettePin(nativeCtx);
            }
        }
    }

    public void closePalette() {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeClosePalette(nativeCtx);
            }
        }
    }

    public void setPassthroughDim(boolean dim) {
        if (!hasPalette()) {
            return;
        }
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetPassthroughDim(nativeCtx, dim);
            }
        }
    }

    public void setStereoStrength(boolean on, float separation, float convergence, float depthLocal) {
        if (on) {
            stereoRequestedThisSession = true;
        }
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetStereoStrength(nativeCtx, on, separation, convergence, depthLocal);
            }
        }
    }

    public void setStereoSourceFormat(int format) {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetStereoSourceFormat(nativeCtx, format);
            }
        }
    }

    /**
     * Puts the picture round the viewer (IMMERSIVE_PROJ_180 / _360, with an IMMERSIVE_LAYOUT_*
     * packing of the eyes) or back on the screen (IMMERSIVE_PROJ_FLAT). Kept, so a session
     * that starts later starts with it.
     */
    public void setImmersiveMode(int projection, int layout) {
        synchronized (nativeLock) {
            if (immersiveSent && projection == immersiveProjection && layout == immersiveLayout) {
                return;
            }
            immersiveProjection = projection;
            immersiveLayout = layout;
            if (nativeCtx != 0) {
                nativeSetImmersiveMode(nativeCtx, projection, layout);
                immersiveSent = true;
            }
        }
    }

    /**
     * Holds a new file's picture back (true) until its shape is known, so a picture round the
     * viewer never shows flat for a moment first; false lets it show. Native shows it anyway
     * 1.5 s after its first frame. Kept, so a session that starts later starts with it.
     */
    public void setPictureHold(boolean on) {
        synchronized (nativeLock) {
            pictureHold = on;
            if (nativeCtx != 0) {
                nativeSetPictureHold(nativeCtx, on);
            }
        }
    }

    /**
     * The palette's 兼容 for a picture round the viewer: our own sphere pass rather than the
     * compositor's equirect layer, for a runtime that takes the layer and shows nothing. Kept.
     */
    public void setImmersiveOwnPass(boolean on) {
        synchronized (nativeLock) {
            immersiveOwnPass = on;
            if (nativeCtx != 0) {
                nativeSetImmersiveOwnPass(nativeCtx, on);
            }
        }
    }

    /**
     * What the viewer set round the viewer for their own eyes, any thread, taken from the next
     * frame: the panel's distance (0 for the default), the two eyes' pictures apart and the
     * right one up, the picture raised and turned, in degrees, and the dim in percent (under 0
     * for the default).
     */
    public void setImmersiveComfort(float uiDistM, float parallaxDeg, float verticalDeg,
                                    float pitchDeg, float rollDeg, int dimPct) {
        synchronized (nativeLock) {
            comfortUiDistM = uiDistM;
            comfortParallaxDeg = parallaxDeg;
            comfortVerticalDeg = verticalDeg;
            comfortPitchDeg = pitchDeg;
            comfortRollDeg = rollDeg;
            comfortDimPct = dimPct;
            if (nativeCtx != 0) {
                nativeSetImmersiveComfort(nativeCtx, uiDistM, parallaxDeg, verticalDeg, pitchDeg,
                        rollDeg, dimPct);
            }
        }
    }

    /** Resets depth black-bar crop hysteresis when a new video starts in this session. */
    public void notifyNewVideo() {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeNotifyNewVideo(nativeCtx);
            }
        }
    }

    public void setLocalScreenDimensions(float fovDeg, float distM, float curvature) {
        setLocalScreenDimensions(fovDeg, distM, curvature, 0.0f);
    }

    /**
     * The palette's size, distance and curve, with the nominal width that goes with them
     * (ScreenReadout.keptNominalWidth; 0 for none, the width they make): what the stick's distance
     * keeps from here, so a screen the palette pushed out past 12 deg comes back as it was.
     */
    public void setLocalScreenDimensions(float fovDeg, float distM, float curvature,
                                         float nominalWidthM) {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetLocalScreenDimensions(nativeCtx, fovDeg, distM, curvature, nominalWidthM);
            }
            if (prefConfig != null) {
                setLocalPrefDimensions(prefConfig, fovDeg, distM, nominalWidthM);
            }
        }
    }

    /**
     * The palette's 巨幕 preset: on places the screen far, wide, a little above the eye and
     * facing the viewer at these dimensions; off puts back what it replaced, at these (the ones
     * it had before). The pose it lands on comes back through IN_POSE_DIRTY as any move does.
     */
    public void setLocalScreenGiant(boolean on, float fovDeg, float distM, float curvature) {
        setLocalScreenGiant(on, fovDeg, distM, curvature, 0.0f);
    }

    public void setLocalScreenGiant(boolean on, float fovDeg, float distM, float curvature,
                                    float nominalWidthM) {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetLocalScreenGiant(nativeCtx, on, fovDeg, distM, curvature, nominalWidthM);
            }
            if (prefConfig != null) {
                setLocalPrefDimensions(prefConfig, fovDeg, distM, nominalWidthM);
            }
        }
    }

    // What a later start places a local screen at, in decimetres and the centimetres it uses,
    // and the nominal width that goes with it (millimetres; 0 for none)
    private static void setLocalPrefDimensions(PreferenceConfiguration config, float fovDeg,
                                               float distM, float nominalWidthM) {
        float w = ScreenReadout.keptNominalWidth(nominalWidthM, fovDeg, distM);
        config.vrLocalNominalWidthMm = Math.round(w * 1000.0f);
        float flatW = ScreenReadout.flatWidthMeters(fovDeg, distM);
        config.vrLocalDistance = Math.max(ScreenReadout.MIN_SCREEN_DIST_DM,
                Math.min(ScreenReadout.MAX_SCREEN_DIST_DM, Math.round(distM * 10.0f)));
        config.vrLocalScreenSize = Math.max(ScreenReadout.MIN_SCREEN_SIZE_DM,
                Math.min(ScreenReadout.MAX_SCREEN_SIZE_DM, Math.round(flatW * 10.0f)));
        config.vrLocalDistanceCm = ScreenReadout.clampLocalDistCm(Math.round(distM * 100.0f));
        config.vrLocalScreenSizeCm = ScreenReadout.clampLocalSizeCm(Math.round(flatW * 100.0f));
    }

    public void setLocalEnvironment(int envCell, boolean passthroughDim) {
        if (!hasPalette() || !cellExists(envCell)) {
            return;
        }
        synchronized (localEnvLock) {
            pendingLocalEnvCell = envCell;
            pendingLocalEnvDim = passthroughDim;
        }
    }

    public void triggerPaletteHaptic(int kind) {
        synchronized (nativeLock) {
            if (nativeCtx != 0 && kind > PALETTE_HAPTIC_NONE) {
                nativeTriggerPaletteHaptic(nativeCtx, kind);
            }
        }
    }

    /** Returns remaining free slots in the native danmaku atlas upload ring (0 when full or inactive). */
    public int getDanmakuUploadQueueFree() {
        if (!localMedia) {
            return 0;
        }
        synchronized (nativeLock) {
            return nativeCtx != 0 ? nativeGetDanmakuUploadQueueFree(nativeCtx) : 0;
        }
    }

    /** Enqueues one premultiplied RGBA8 glyph/emoji patch tagged with (slotIndex, slotGen). */
    public boolean uploadDanmakuAtlasPatch(int x, int y, int w, int h,
                                           int slotIndex, int slotGen, ByteBuffer rgbaPixels) {
        if (!localMedia || rgbaPixels == null) {
            return false;
        }
        synchronized (nativeLock) {
            return nativeCtx != 0
                    && nativeUploadDanmakuAtlasPatch(nativeCtx, x, y, w, h, slotIndex, slotGen, rgbaPixels);
        }
    }

    /** Clears pending atlas uploads and schedules an instant GPU FBO clear of the danmaku atlas. */
    public void clearDanmakuAtlas() {
        if (!localMedia) {
            return;
        }
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeClearDanmakuAtlas(nativeCtx);
            }
        }
    }

    /** Formats §6.13 direct danmaku-zone drag readout strings via pure helper (B9c). */
    public static String formatDanmakuZoneReadout(Context ctx, int axis, int totalW,
                                                  int gapTenths, int rows, int effPos,
                                                  int areaOrd, int clampMask) {
        return ScreenReadout.formatDanmakuZoneReadout(
                ctx, axis, totalW, gapTenths, rows, effPos, areaOrd, clampMask);
    }

    /**
     * Copies native `xr_danmaku.c`'s authoritative resolved zone layout into a caller-owned buffer
     * (length >= NativeDanmakuResolvedLayout.NATIVE_FLOAT_COUNT) without allocating.
     */
    public boolean readDanmakuResolvedLayout(float[] outBuf) {
        if (!localMedia || outBuf == null
                || outBuf.length < com.limelight.local.danmaku.NativeDanmakuResolvedLayout.NATIVE_FLOAT_COUNT) {
            return false;
        }
        synchronized (nativeLock) {
            return nativeCtx != 0 && nativeGetDanmakuResolvedLayout(nativeCtx, outBuf);
        }
    }

    /** Reads native `xr_danmaku.c`'s authoritative resolved zone layout (single source of truth). */
    public com.limelight.local.danmaku.NativeDanmakuResolvedLayout getDanmakuResolvedLayout() {
        float[] buf = new float[com.limelight.local.danmaku.NativeDanmakuResolvedLayout.NATIVE_FLOAT_COUNT];
        if (!readDanmakuResolvedLayout(buf)) {
            return null;
        }
        return com.limelight.local.danmaku.NativeDanmakuResolvedLayout.fromNativeArray(buf);
    }

    /** Publishes the latest active danmaku instance snapshot & §6.13 zone parameters to native GL. */
    public void setDanmakuSnapshot(boolean enabled, boolean paused,
                                   long anchorTimelineMs, long anchorMonoNs, boolean clockReset,
                                   float areaBotFrac, float globalOpacity,
                                   int curveMode, float customCurvePct,
                                   boolean floatAuto, float floatPct, float spreadPct,
                                   int position, int area, float overhangDeg, float gapDeg,
                                   int rows, float fontDeg, int backingMode, boolean shadowOn,
                                   boolean debugLiftInsideCap, int outlineMode,
                                   boolean animateDepth,
                                   boolean surroundManual, float surroundAzOffsetDeg,
                                   float surroundElevDeg, float surroundRadiusM,
                                   int snapEffectivePos,
                                   float snapZoneWidthDeg, float snapZoneHeightDeg,
                                   float snapTexMarginDeg,
                                   float[] instances, int count) {
        if (!localMedia) {
            return;
        }
        lastDanmakuArea = area;
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                nativeSetDanmakuSnapshot(nativeCtx, enabled, paused,
                        anchorTimelineMs, anchorMonoNs, clockReset,
                        areaBotFrac, globalOpacity,
                        curveMode, customCurvePct, floatAuto, floatPct, spreadPct,
                        position, area, overhangDeg, gapDeg, rows, fontDeg,
                        backingMode, shadowOn, debugLiftInsideCap, outlineMode,
                        animateDepth,
                        surroundManual, surroundAzOffsetDeg, surroundElevDeg, surroundRadiusM,
                        snapEffectivePos, snapZoneWidthDeg, snapZoneHeightDeg,
                        snapTexMarginDeg,
                        instances, count);
            }
        }
    }

    public void playClickSound() {
        XrClickSound click = clickSound;
        PreferenceConfiguration cfg = prefConfig;
        if (click != null && (cfg == null || cfg.vrClickSound)) {
            click.click();
        }
    }

    /**
     * Queues a new transport strip (TRANSPORT_WIDTH x TRANSPORT_HEIGHT RGBA,
     * rows bottom up) for upload on the next GL frame. Copies into an internal
     * staging buffer under lock so the caller can immediately reuse {@code pixels}
     * and newer frames are never dropped.
     */
    public boolean postTransport(ByteBuffer pixels) {
        return transportQueue.post(pixels);
    }

    /**
     * The bar's visibility. Round the viewer the bar is not drawn whatever this says, its
     * controls being on the palette's dock (postDock), unless the dock could not be made.
     */
    public void setTransportVisible(boolean visible) {
        long c = nativeCtx;
        if (c != 0) {
            nativeSetTransport(c, visible);
        }
    }
    private native float nativeGetWarpGpuMs(long ctx);
    // The rate the display is on, and the one the session last asked for, 0
    // when it has not asked
    private native float nativeGetDisplayRate(long ctx);
    private native float nativeGetAskedRate(long ctx);
    // The most depth maps a second the model runs at, which the governor
    // starts at and cuts from when the frame budget is missed
    private native void nativeSetDepthRate(long ctx, int perSecond);
    // Frame loop, with a new frame in hand: whether it is the one to capture
    // for the depth model. force takes it whatever the timing says.
    private native boolean nativeDepthDue(long ctx, boolean force);
    // What the governor has the model running at now, maps a second
    private native int nativeGetDepthTarget(long ctx);
    // Every rate the display offers, empty where the runtime does not say
    private native float[] nativeGetOfferedRates(long ctx);
    private native void nativeDestroy(long ctx, boolean depthStillRunning);
    // What nativeDestroy left for a depth worker that outlived it: the
    // workers' contexts, the depth staging and the context itself. Exactly
    // once, from whichever thread is last (see DepthCtxOrphan).
    private static native void nativeFreeOrphanedCtx(long ctx);

    boolean acquireSessionGateOrFail(SessionGate gate, long waitMs, Context appContext) {
        if (gate.acquire(this, waitMs)) {
            return true;
        }
        XrRenderer prev = gate.currentOwner();
        String detail = "previous OpenXR session has not destroyed its instance after "
                + waitMs + " ms"
                + (prev != null ? " (" + prev.describeSessionStateForLog() + ")" : "");
        String gateMsg = "XR session gate timed out after " + waitMs + " ms: " + detail;
        LimeLog.severe(gateMsg);
        FileLog.event(gateMsg);
        XrStartFailure failure = XrStartFailure.sessionBusy(waitMs, detail);
        if (appContext != null) {
            keepStartFailure(appContext, failure);
        }
        startFailure = failure;
        cleanup();
        return false;
    }

    public boolean start(final Activity activity, final int videoWidth, final int videoHeight,
                         final PreferenceConfiguration prefs) {
        if (!startClaimed.compareAndSet(false, true)) {
            // See nativeCtx: the depth workers rely on one context per renderer
            throw new IllegalStateException("XrRenderer.start called twice; make a new renderer"
                    + " for each session");
        }
        ensureNativeLibraryLoaded();
        final Context appContext = activity.getApplicationContext();
        if (!acquireSessionGateOrFail(SESSION_GATE, SESSION_GATE_WAIT_MS, appContext)) {
            return false;
        }

        final CountDownLatch initLatch = new CountDownLatch(1);
        final boolean[] initOk = new boolean[1];
        // One-shot holder cleared immediately after nativeInit so the render
        // Thread instance never retains an Activity reference after startup.
        final Activity[] activityHolder = new Activity[] { activity };

        Thread rt = new Thread() {
            @Override
            public void run() {
                try {
                    runSession();
                } finally {
                    activityHolder[0] = null;
                    SESSION_GATE.release(XrRenderer.this);
                    finishRenderThread();
                }
            }

            private void runSession() {
                // Submission has to land inside the compositor's frame window,
                // so this thread cannot sit behind the decoder or the depth
                // worker the way an unprioritised thread would. Thread's own
                // setPriority only changes the JVM's bookkeeping, not the
                // Linux scheduler, so the real call goes through Process.
                Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY);

                // Before init, so everything the session setup finds ends up
                // in the log too
                nativeSetFileLog(FileLog.getLogPath(), FileLog.getLevel());

                // The depth staging is allocated at the input size of the
                // model asset this session loads, so the route (and any debug
                // backend/thread/model override) is settled here before any of
                // it is built. The test patterns run at the default model's size.
                MidasDepthSource.Spec depthSpec = MidasDepthSource.specFor(prefs.vrDepthModel);
                boolean gen1 = com.limelight.headset.Headsets.profile().xr2Gen1Depth;
                MidasDepthSource.ResolvedRoute resolvedDepth =
                        MidasDepthSource.resolveSessionRoute(
                                appContext, depthSpec, gen1, localMedia,
                                prefs.vrDepthBackend);
                for (String warning : resolvedDepth.warnings) {
                    LimeLog.warning("depth3d: " + warning);
                }
                MidasDepthSource.Route depthRoute = resolvedDepth.route;
                DepthSize mapSize = depthRoute.size;
                LimeLog.info("depth3d: depth route " + resolvedDepth.routeSummary()
                        + ", gen1 headset " + gen1 + ", local media " + localMedia
                        + ", session kind " + sessionKind
                        + ", map " + mapSize
                        + " (" + android.os.Build.MANUFACTURER + " " + android.os.Build.MODEL
                        + "/" + android.os.Build.DEVICE + ")");
                lazyDepthSpec = depthSpec;
                lazyDepthRoute = depthRoute;
                depthThreadStarted = false;
                firstDepthCapturePending = false;
                depthUnavailableNotified.set(false);
                stereoFallbackNotified.set(false);
                lastOverlayText = null;
                stereoRequestedThisSession = initialStereoLive;
                Activity initActivity = activityHolder[0];
                activityHolder[0] = null;
                nativeCtx = nativeInit(initActivity, appContext, videoWidth, videoHeight, prefs.fps,
                        prefs.vrDepthMode, mapSize.width, mapSize.height,
                        prefs.vrDepthDebug, prefs.vrConvergence, prefs.vrDepthScale,
                        prefs.vrHandTracking, prefs.vrSharpening, prefs.vrSupersampling,
                        prefs.enablePerfOverlay,
                        prefs.vrAmbilight, prefs.vrAmbilightLevel, prefs.vrRoomLight,
                        prefs.vrEnvResTier, sessionKind, initialStereoLive, initialSourceFormat,
                        depthAlignedEligible, prefs.vrDepthAligned,
                        // In nativeInit, before initGl plans the depth staging and the ring's memory
                        liveDepthGate != null, liveDepthGateFps);
                initActivity = null;
                if (nativeCtx == 0) {
                    initLatch.countDown();
                    return;
                }

                nativeSetSessionKind(nativeCtx, sessionKind);
                if (liveDepthGate != null) {
                    // What was asked before the session was up
                    nativeSetDepthGating(nativeCtx, depthGatingOn);
                    nativeSetDepthHoldBoundNs(nativeCtx, depthHoldBoundNs);
                }
                synchronized (nativeLock) {
                    // A request made before the session was up
                    nativeSetImmersiveComfort(nativeCtx, comfortUiDistM, comfortParallaxDeg,
                            comfortVerticalDeg, comfortPitchDeg, comfortRollDeg, comfortDimPct);
                    nativeSetImmersiveOwnPass(nativeCtx, immersiveOwnPass);
                    nativeSetPictureHold(nativeCtx, pictureHold);
                    nativeSetImmersiveMode(nativeCtx, immersiveProjection, immersiveLayout);
                    immersiveSent = true;
                }
                prefsContext = appContext;
                alphaBlendSupported = nativeGetAlphaBlendSupported(nativeCtx);
                maxExtraScreens = nativeGetMaxExtraScreens(nativeCtx);
                if (sessionKind == SESSION_KIND_MOONLIGHT) {
                    int[] streamCells = com.limelight.local.stream.StreamSettingsMapper
                            .readVrStreamCells(prefsContext);
                    nativeSetStreamOptions(nativeCtx, streamCells[0], streamCells[1], streamCells[2]);
                    if (alphaBlendSupported && prefsContext != null) {
                        com.limelight.local.PassthroughWindowConfig ptCfg =
                                com.limelight.local.PassthroughWindowStore.readFromPrefs(
                                        PreferenceManager.getDefaultSharedPreferences(prefsContext),
                                        SESSION_KIND_MOONLIGHT);
                        int ptFrame = com.limelight.local.PassthroughWindowConfig.FRAME_STAGE
                                .equals(ptCfg.getReferenceFrame())
                                ? PT_WIN_FRAME_STAGE : PT_WIN_FRAME_LOCAL;
                        ptWinEnabled = ptCfg.getEnabled();
                        ptWinHasRegion = ptCfg.getHasRegion();
                        ptWinCx = ptCfg.getCenterX();
                        ptWinCy = ptCfg.getCenterY();
                        ptWinCz = ptCfg.getCenterZ();
                        ptWinW = ptCfg.getWidth();
                        ptWinD = ptCfg.getDepth();
                        ptWinH = ptCfg.getBoxHeight();
                        ptWinYaw = ptCfg.getYawRad();
                        ptWinFrameKind = ptFrame;
                        int seq = ptWinCmdSeq.incrementAndGet();
                        nativeSetPassthroughWindow(nativeCtx, ptWinEnabled, ptWinHasRegion,
                                ptWinCx, ptWinCy, ptWinCz, ptWinW, ptWinD, ptWinH, ptWinYaw,
                                ptWinFrameKind, seq);
                    }
                }
                gazeAllowed = EyeTrackingPermission.gazeAllowed(prefsContext);
                // Kept for a report, which can be made long after this session,
                // and a failed start before it no longer says how VR stands
                SharedPreferences.Editor kept =
                        PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                                .remove(BugReport.START_FAILURE_PREF);
                String runtime = nativeGetRuntime(nativeCtx);
                if (runtime != null) {
                    kept.putString(BugReport.RUNTIME_PREF, runtime);
                    com.limelight.headset.Headsets.checkRuntime(runtime);
                }
                kept.apply();
                // For the frame rate list, which can only ask the Android
                // display otherwise
                XrDisplayRates.remember(prefsContext, nativeGetOfferedRates(nativeCtx));
                // Held on to rather than only read here: the stats toggle on
                // the panel writes back to this same instance, which is the one
                // the decoder's stats path checks
                prefConfig = prefs;
                nativeSetDepthDefaults(nativeCtx, depthSpec.defaultSeparation,
                        depthSpec.defaultConvergence,
                        DepthPresets.values(depthSpec.defaultSeparation));
                nativeSetPicture(nativeCtx, prefs.vrPicture);
                nativeSetDepthRate(nativeCtx, prefs.vrDepthRate);
                nativeSetScreenFaceViewer(nativeCtx, prefs.vrScreenFaceViewer);
                restoreScreenPose();
                if (sessionKind == SESSION_KIND_DREAMA_HOST) {
                    drainExtraPlacementCmds();
                }
                startEnvironment(prefs);
                // A few milliseconds here, and the first frame has it
                long splashStartNs = System.nanoTime();
                pendingSplash.set(panels.buildSplash());
                LimeLog.info("Splash sheet drawn in "
                        + msPer(System.nanoTime() - splashStartNs, 1) + " ms, "
                        + SPLASH_ROWS + " rows");

                File captureDir = appContext.getExternalFilesDir(null);
                if (captureDir != null) {
                    nativeSetCaptureDir(nativeCtx, captureDir.getAbsolutePath());
                }

                // The EGL context is current on this thread now, so the
                // SurfaceTexture attaches to it here
                surfaceTexture = new SurfaceTexture(nativeGetTexId(nativeCtx));
                surfaceTexture.setDefaultBufferSize(videoWidth, videoHeight);
                surfaceTexture.setOnFrameAvailableListener(XrRenderer.this);
                inputSurface = new Surface(surfaceTexture);

                if (prefs.vrDepthMode == DEPTH_MODE_MODEL
                        && (!hasPalette() || (initialStereoLive && initialSourceFormat == STEREO_SRC_AUTO))) {
                    if (!nativeEnsureDepthModel(nativeCtx)) {
                        LimeLog.warning("depth3d: depth GL pre-warm unavailable at session start");
                        depthThreadStarted = true;
                        markDepthModelUnavailable();
                    } else {
                        FileLog.event("depth model "+depthSpec.name+", "+depthRoute.label()
                                +", map "+mapSize);
                        depthThreadStarted = true;
                        startDepthThread(prefsContext, depthSpec, depthRoute);
                    }
                }

                initOk[0] = true;
                initLatch.countDown();

                // Read before the context goes, and only where the runtime
                // ended the loop rather than a stop asked for here
                String endedFor = null;
                if (runFrameLoop(prefs)) {
                    String reason = nativeGetExitReason(nativeCtx);
                    endedFor = reason != null ? reason : "unknown";
                }
                // Wake any panel-art loader before teardown so it drops its staging buffer
                stopping = true;
                panelArtStaging.cancel();
                cancelPendingExtraScreenCmds();
                // A room still going up stops here; its pending textures go with the context
                roomUpload.clear();
                // The session is over, so the pad comes out with it
                unplugPad();

                boolean depthStopped = stopDepthThread();
                XrClickSound click;
                synchronized (clickLock) {
                    clickSessionOver = true;
                    click = clickSound;
                    clickSound = null;
                }
                if (click != null) {
                    click.release();
                }

                // Tear down on the same thread that owns the GL context, and
                // under the lock so a stats report cannot land on a context
                // that is halfway through being freed. The SurfaceTexture
                // and Surface stay alive for the codec until cleanup().
                synchronized (nativeLock) {
                    long ctx = nativeCtx;
                    nativeCtx = 0;
                    destroyNativeCtx(ctx, depthStopped);
                }

                // With the session gone, so the activity's stop finds this
                // thread done rather than waiting on it
                if (endedFor != null) {
                    LimeLog.warning("VR session ended by the runtime: " + endedFor);
                    SessionListener listener = sessionListener;
                    if (listener != null) {
                        listener.onVrSessionEnded(endedFor);
                    }
                }
            }
        };
        rt.setName("Video - XR Renderer");
        renderThread = rt;
        try {
            rt.start();
        } catch (Throwable t) {
            renderThread = null;
            activityHolder[0] = null;
            SESSION_GATE.release(this);
            throw t;
        }

        boolean initFinished;
        try {
            // Session setup can take a moment on a cold runtime
            initFinished = initLatch.await(INIT_WAIT_SECONDS, TimeUnit.SECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            initFinished = false;
        }

        if (!initFinished || !initOk[0]) {
            LimeLog.severe("XR renderer init failed");
            XrStartFailure failure = initFinished
                    ? XrStartFailure.fromNative(nativeTakeStartFailure())
                    : XrStartFailure.timedOut(INIT_WAIT_SECONDS);
            keepStartFailure(appContext, failure);
            startFailure = failure;
            prepareForStop();
            cleanup();
            return false;
        }

        LimeLog.info("XR renderer initialized at "+videoWidth+"x"+videoHeight);
        return true;
    }

    /** Where the start stopped, once start has returned false; null before that. */
    public XrStartFailure getStartFailure() {
        return startFailure;
    }

    // The whole of a failed start in one block of the log, and kept for a
    // report, which on a headset with no session can only be made from the
    // 2d settings later
    private static void keepStartFailure(Context appContext, XrStartFailure failure) {
        LimeLog.severe(failure.block(null));
        String when = new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(new Date());
        PreferenceManager.getDefaultSharedPreferences(appContext).edit()
                .putString(BugReport.START_FAILURE_PREF, failure.block(when)).apply();
    }

    /**
     * Render thread, nativeCtx already cleared. Frees the context in full when no depth worker
     * holds it, which includes workers that ended after the stop cap but before this point.
     * Otherwise destroys the session and this thread's half and hands the rest to the workers:
     * the last one out frees it, and until then it is counted as a leak.
     */
    private void destroyNativeCtx(long ctx, boolean depthStopped) {
        DepthCtxOrphan owner = depthCtxOwner;
        depthCtxOwner = null;
        if (owner == null || owner.tryClose()) {
            if (!depthStopped) {
                String msg = "XR depth workers ended after the stop cap, before teardown;"
                        + " freeing the native context in full";
                LimeLog.warning(msg);
                FileLog.event(msg);
            }
            nativeDestroy(ctx, false);
            return;
        }
        nativeDestroy(ctx, true);
        DepthCtxOrphan.Teardown teardown = owner.orphan();
        String msg;
        if (teardown == DepthCtxOrphan.Teardown.FREED) {
            msg = "XR depth workers ended during the session teardown; freed the native context";
            LimeLog.warning(msg);
        } else {
            msg = "leak: XR depth worker still holds the native context after the session ended"
                    + " (depth=" + describeThreadForLog(depthThread)
                    + ", stage=" + describeThreadForLog(depthStageThread)
                    + "); the context and depth staging stay allocated until it ends"
                    + " (orphanedXrCtx=" + DepthCtxOrphan.outstanding() + ")";
            LimeLog.severe(msg);
        }
        FileLog.event(msg);
    }

    /** A depth worker's last act with the native context: unbind, or free it if it is last. */
    private static void leaveDepthCtx(DepthCtxOrphan owner, DepthCtxOrphan.Unbind unbind,
                                      String who) {
        if (owner.threadExit(unbind)) {
            String msg = "XR " + who + " thread ended after the session and freed the orphaned"
                    + " native context (orphanedXrCtx=" + DepthCtxOrphan.outstanding() + ")";
            LimeLog.warning(msg);
            FileLog.event(msg);
        }
    }

    /**
     * Inference is longer than a display frame, so it lives on its own
     * thread with its own context in the render context's share group. The
     * frame loop hands over a captured frame and carries on submitting. The
     * stage thread, started here once the model has loaded, turns captures
     * into model input and model output into maps around the model's runs.
     */
    private void startDepthThread(final Context context, final MidasDepthSource.Spec spec,
                                  final MidasDepthSource.Route route) {
        // Only touch libdepth-xnnpack / sample the render CPU when the opt-in
        // debug.dreama.depth.avoidrender=1 knob is set on CPU_FP16; default
        // and non-FP16 routes never load depth-xnnpack on the render thread.
        final int renderCpu = (route.backend == MidasDepthSource.Backend.CPU_FP16
                && route.avoidRenderCore)
                ? XnnpackDelegate.currentCpu() : -1;
        // The workers keep the context they were started on. The render
        // thread clears nativeCtx at teardown, and a worker that outlives it
        // still has to unbind, or free, the one it bound.
        final DepthCtxOrphan owner = depthCtxOwner != null ? depthCtxOwner
                : new DepthCtxOrphan(nativeCtx, XrRenderer::nativeFreeOrphanedCtx);
        depthCtxOwner = owner;
        if (!owner.register()) {
            markDepthModelUnavailable();
            return;
        }
        Runnable body = () -> {
            try {
                runDepthThread(owner, context, spec, route, renderCpu);
            } finally {
                leaveDepthCtx(owner, XrRenderer.this::nativeUnbindDepthContext, "depth");
            }
        };
        // Built inside the try as well as started there: the owner already
        // counts this worker, so a construction that throws has to give the
        // count back too, or the context is never freed in full
        try {
            Thread worker = depthWorkerFactory.newThread(body);
            worker.setName("Video - XR Depth");
            depthThread = worker;
            worker.start();
        } catch (Throwable t) {
            depthThread = null;
            owner.abandon();
            String msg = "XR depth thread would not start, stereo will be flat: " + t;
            LimeLog.severe(msg);
            FileLog.event(msg);
            markDepthModelUnavailable();
        }
    }

    private void runDepthThread(DepthCtxOrphan owner, Context context,
                                MidasDepthSource.Spec spec, MidasDepthSource.Route route,
                                int renderCpu) {
        if (route.backend == MidasDepthSource.Backend.CPU_FP16) {
            // CPU FP16 runs 2-4 compute-bound threads. Do not raise
            // priority above default (default nice +1, or debug.dreama.depth.nice
            // in -4..10) so URGENT_DISPLAY (-8) and decoder (0) preempt it.
            Process.setThreadPriority(route.nice);
        }
        else {
            // Unchanged default priority for GPU and int8dr CPU routes:
            // a little above default so a busy system does not starve
            // inference behind everything else, and deliberately not
            // BACKGROUND (little cores only on this SoC).
            Process.setThreadPriority(Process.THREAD_PRIORITY_MORE_FAVORABLE);
        }

        if (depthExit || stopping) {
            return;
        }
        if (!nativeBindDepthContext(owner.ctx())) {
            markDepthModelUnavailable();
            return;
        }

        DepthSource source = null;
        try {
            ByteBuffer[] inputs = new ByteBuffer[DEPTH_PAIRS];
            ByteBuffer[] outputs = new ByteBuffer[DEPTH_PAIRS];
            // nativeCtx, not owner.ctx(), from here on: 0 once the session is
            // torn down (see the field)
            for (int i = 0; i < DEPTH_PAIRS; i++) {
                inputs[i] = nativeGetModelInput(nativeCtx, i);
                outputs[i] = nativeGetModelOutput(nativeCtx, i);
                if (inputs[i] == null || outputs[i] == null) {
                    LimeLog.severe("Depth staging buffers missing");
                    markDepthModelUnavailable();
                    return;
                }
            }

            MidasDepthSource model = null;
            DepthSourceFactory factory = depthSourceFactory;
            if (factory != null) {
                // The factory's source may never need the on-device model;
                // it is built only when asked for
                source = factory.create(route.size, () -> {
                    MidasDepthSource m = new MidasDepthSource(route, renderCpu);
                    m.setCancelCheck(() -> depthExit || stopping);
                    return m;
                });
            }
            else {
                model = new MidasDepthSource(route, renderCpu);
                model.setCancelCheck(() -> depthExit || stopping);
                source = model;
            }
            if (depthExit || stopping) {
                return;
            }
            if (!source.initialize(context, inputs, outputs)) {
                if (!depthExit && !stopping) {
                    // The depth texture keeps the flat map it was
                    // initialized with, so zero disparity, and the
                    // stream stays watchable
                    LimeLog.severe("Depth source init failed, stereo will be flat");
                    markDepthModelUnavailable();
                }
                return;
            }
            if (depthExit || stopping) {
                return;
            }
            if (model != null && route.backend == MidasDepthSource.Backend.CPU_FP16
                    && !model.isCpuFp16Active()) {
                // CPU FP16 fell back on the depth thread (warning and
                // FileLog event already recorded in MidasDepthSource):
                // restore the historic depth thread priority.
                Process.setThreadPriority(Process.THREAD_PRIORITY_MORE_FAVORABLE);
            }
            depthLabel = model != null
                    ? spec.name+" "+model.activeSize()+" "+model.runtimeLabel()
                    : source.stageLabel();

            startDepthStage(owner, source, model != null && model.isCpuFp16Active());
            depthReady = true;
            runDepthModel(source);
        } finally {
            depthReady = false;
            // The stage thread uses the native context too, so it is
            // asked to end first. One that will not stays counted in the
            // owner, and whichever of the two ends last frees the context
            // if the session has gone by then.
            stopDepthStage();
            if (source != null) {
                source.release();
            }
        }
    }

    /**
     * The stage thread, on the third context in the share group: it reads
     * each capture back into its pair's model input and uploads each map,
     * both while the model runs on the other pair.
     */
    private void startDepthStage(final DepthCtxOrphan owner, final DepthSource source,
                                 final boolean cpuFp16Active) {
        // Counted by the depth thread, which still holds the context itself,
        // so this cannot find it gone
        if (!owner.register()) {
            return;
        }
        Runnable body = () -> {
            try {
                // Keep the historic MORE_FAVORABLE (-1) priority on GPU and
                // default int8dr CPU routes; only lower to DEFAULT (0) on
                // active CPU FP16 routes so it does not outrank the decoder.
                Process.setThreadPriority(cpuFp16Active
                        ? Process.THREAD_PRIORITY_DEFAULT
                        : Process.THREAD_PRIORITY_MORE_FAVORABLE);
                if (depthExit || stopping) {
                    return;
                }
                if (!nativeBindDepthStageContext(owner.ctx())) {
                    LimeLog.severe("Depth stage context would not bind, stereo will stay as it is");
                    markDepthModelUnavailable();
                    return;
                }
                runDepthStage(source);
            } finally {
                leaveDepthCtx(owner, XrRenderer.this::nativeUnbindDepthStageContext,
                        "depth stage");
            }
        };
        // Built inside the try for the same reason as the depth thread: the
        // owner counts it from the register above
        try {
            Thread stage = depthWorkerFactory.newThread(body);
            stage.setName("Video - XR Depth stage");
            depthStageThread = stage;
            stage.start();
        } catch (Throwable t) {
            depthStageThread = null;
            owner.abandon();
            String msg = "XR depth stage thread would not start, stereo will be flat: " + t;
            LimeLog.severe(msg);
            FileLog.event(msg);
            markDepthModelUnavailable();
        }
    }

    /**
     * Ends the stage thread and waits up to {@link #DEPTH_STAGE_STOP_MAX_MS} (2x the 500 ms
     * readback fence timeout). Returns true if the stage thread exited within the bound.
     */
    private boolean stopDepthStage() {
        Thread stage = depthStageThread;
        if (stage == null) {
            return true;
        }
        synchronized (depthLock) {
            depthExit = true;
            depthLock.notifyAll();
        }
        long deadlineNs = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(DEPTH_STAGE_STOP_MAX_MS);
        boolean interrupted = false;
        while (stage.isAlive()) {
            long remMs = (deadlineNs - System.nanoTime() + 999_999L) / 1_000_000L;
            if (remMs <= 0L) {
                break;
            }
            try {
                stage.join(remMs);
            } catch (InterruptedException e) {
                interrupted = true;
            }
        }
        if (interrupted) {
            Thread.currentThread().interrupt();
        }
        if (stage.isAlive()) {
            String diag = "XR depth stage thread did not stop after " + DEPTH_STAGE_STOP_MAX_MS
                    + " ms (" + describeThreadForLog(stage) + ")";
            LimeLog.warning(diag);
            FileLog.event(diag);
            return false;
        }
        depthStageThread = null;
        return true;
    }

    /** The depth thread's loop: the model, on whichever pair is staged. */
    private void runDepthModel(DepthSource source) {
        while (true) {
            int pair;
            long ptsUs = 0;
            boolean gated = false;
            synchronized (depthLock) {
                while (true) {
                    if (depthExit) {
                        return;
                    }
                    pair = pairs.takeToRun();
                    if (pair >= 0) {
                        ptsUs = pairFramePtsUs[pair];
                        gated = pairGated[pair];
                        break;
                    }
                    try {
                        depthLock.wait();
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                        return;
                    }
                }
            }

            source.onPairFrame(pair, ptsUs, gated);
            boolean ok = source.estimate(pair);
            long inferenceNs = (long)(source.getLastInferenceMs() * 1000000.0f);
            if (ok) {
                lastInferenceMs = source.getLastInferenceMs();
            }

            synchronized (depthLock) {
                pairInferenceNs[pair] = inferenceNs;
                pairs.ran(pair, ok);
                depthLock.notifyAll();
            }
        }
    }

    /**
     * The stage thread's loop. A capture waiting to be read back goes first,
     * since the model may be waiting on it; otherwise the oldest pair in
     * flight, once the model is done with it, is uploaded or dropped, so the
     * maps go up in the order their frames came.
     */
    private void runDepthStage(DepthSource source) {
        // Every call below reads nativeCtx, not owner.ctx(), so a stage that
        // outlives the session finds 0 and stops reaching it (see the field)
        long runs = 0, skipped = 0;
        long inferenceNs = 0, uploadNs = 0, captureNs = 0, worstNs = 0;
        long periodNs = 0, periods = 0, lastMapNs = 0;

        while (true) {
            int pair;
            boolean finish;
            boolean ok = false;
            synchronized (depthLock) {
                while (true) {
                    if (depthExit) {
                        return;
                    }
                    pair = pairs.takeToFinish();
                    if (pair >= 0) {
                        finish = true;
                        break;
                    }
                    pair = pairs.takeToUpload();
                    if (pair >= 0) {
                        ok = pairs.made(pair);
                        finish = false;
                        break;
                    }
                    try {
                        depthLock.wait();
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                        return;
                    }
                }
            }

            if (finish) {
                // The frame loop only queued the readback. This is where it
                // is waited on and turned into the model input, on a thread
                // with no frame to miss, while the model runs the other pair.
                long start = System.nanoTime();
                long finishNs = nativeFinishDepthCapture(nativeCtx, pair);
                synchronized (depthLock) {
                    pairStartNs[pair] = start;
                    pairFinishNs[pair] = finishNs;
                    pairInferenceNs[pair] = 0;
                    // With nothing to run the model on, it waits its turn
                    // among the maps to be dropped
                    pairs.finished(pair, finishNs >= 0);
                    depthLock.notifyAll();
                }
                continue;
            }

            long upload = 0;
            if (ok) {
                upload = nativeUploadDepth(nativeCtx, pair);
                publishedFrameIndex = pairFrameIndex[pair];
                publishedFrameNs = pairFrameNs[pair];
            }
            else {
                nativeDropDepth(nativeCtx, pair);
            }
            long end = System.nanoTime();
            long capture = pairCaptureNs[pair] + Math.max(0, pairFinishNs[pair]);
            long inference = pairInferenceNs[pair];
            // From the readback being finished to the map going up, the waits
            // for the model and for this thread included
            long total = end - pairStartNs[pair];

            synchronized (depthLock) {
                pairs.freed(pair);
                skipped += skippedFrames;
                skippedFrames = 0;
                depthLock.notifyAll();
            }

            if (!ok) {
                continue;
            }
            if (depthAlignedEligible) {
                nativeNoteDepthInferenceNs(nativeCtx, total);
            }

            long gap = lastMapNs == 0 ? 0 : end - lastMapNs;
            lastMapNs = end;
            captureNs += capture;
            inferenceNs += inference;
            uploadNs += upload;
            if (total > worstNs) {
                worstNs = total;
            }
            if (gap > 0 && gap < DEPTH_PERIOD_GAP_NS) {
                periodNs += gap;
                periods++;
            }
            if (++runs == DEPTH_STATS_INTERVAL) {
                LimeLog.info("Depth stage (" + source.stageLabel()
                        + "): capture " + msPer(captureNs, runs)
                        + " ms, inference " + msPer(inferenceNs, runs)
                        + " ms, upload " + msPer(uploadNs, runs)
                        + " ms, worst " + msPer(worstNs, 1)
                        + " ms, period " + (periods == 0 ? "0" : msPer(periodNs, periods))
                        + " ms, " + mapsPerSecond(periodNs, periods)
                        + " maps/s (target " + nativeGetDepthTarget(nativeCtx)
                        + "), frames skipped while busy " + skipped);
                lastDepthSkips = (int)skipped;
                lastMapsPerSecond = periodNs <= 0 ? 0.0f : (float)(periods * 1e9 / periodNs);
                runs = 0;
                skipped = 0;
                periods = 0;
                captureNs = inferenceNs = uploadNs = worstNs = periodNs = 0;
            }
        }
    }

    /** Maps a second over that many gaps between maps, one decimal, 0 for none. */
    private static String mapsPerSecond(long periodNs, long periods) {
        return periodNs <= 0 ? "0" : String.format("%.1f", periods * 1e9 / periodNs);
    }

    /**
     * Signals both depth threads to exit and waits up to {@link #DEPTH_STOP_MAX_MS} (logging a
     * diagnostic warning at {@link #DEPTH_STOP_WARN_MS}). Returns {@code true} if both threads
     * exited cleanly, {@code false} if a worker remained stuck past the cap. Which teardown runs
     * is {@link DepthCtxOrphan}'s call, not this: a worker that ends just after the cap still
     * gets the full one.
     */
    private boolean stopDepthThread() {
        Thread dt = depthThread;
        if (dt == null) {
            Thread st = depthStageThread;
            return st == null || !st.isAlive();
        }
        long stopStartNs = System.nanoTime();
        synchronized (depthLock) {
            depthExit = true;
            depthLock.notifyAll();
        }
        boolean interrupted = false;
        try {
            dt.join(DEPTH_STOP_WARN_MS);
        } catch (InterruptedException e) {
            interrupted = true;
        }
        if (dt.isAlive()) {
            Thread st = depthStageThread;
            String diag = "XR depth thread did not stop in time after " + DEPTH_STOP_WARN_MS
                    + " ms, waiting up to " + DEPTH_STOP_MAX_MS + " ms"
                    + " (depthReady=" + depthReady
                    + ", depth=" + describeThreadForLog(dt)
                    + ", stage=" + describeThreadForLog(st) + ")";
            LimeLog.warning(diag);
            FileLog.event(diag);
            long deadlineNs = stopStartNs + TimeUnit.MILLISECONDS.toNanos(DEPTH_STOP_MAX_MS);
            while (dt.isAlive()) {
                long remMs = (deadlineNs - System.nanoTime() + 999_999L) / 1_000_000L;
                if (remMs <= 0L) {
                    break;
                }
                try {
                    dt.join(remMs);
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
            long totalMs = (System.nanoTime() - stopStartNs) / 1_000_000L;
            if (!dt.isAlive()) {
                String doneMsg = "XR depth thread finally stopped after " + totalMs + " ms";
                LimeLog.warning(doneMsg);
                FileLog.event(doneMsg);
            } else {
                String giveUp = "XR depth thread still running after " + totalMs
                        + " ms; proceeding with OpenXR session teardown, the worker frees the native"
                        + " context when it ends"
                        + " (depth=" + describeThreadForLog(dt)
                        + ", stage=" + describeThreadForLog(depthStageThread) + ")";
                LimeLog.severe(giveUp);
                FileLog.event(giveUp);
            }
        }
        if (interrupted) {
            Thread.currentThread().interrupt();
        }
        Thread st = depthStageThread;
        boolean stoppedCleanly = !dt.isAlive() && (st == null || !st.isAlive());
        if (stoppedCleanly) {
            depthThread = null;
            depthStageThread = null;
        }
        return stoppedCleanly;
    }

    // True where the runtime ended the loop, false where a stop asked for here did
    private boolean runFrameLoop(PreferenceConfiguration prefs) {
        float distance;
        float quadWidth;
        if (hasPalette()) {
            distance = prefs.vrLocalDistanceCm / 100.0f;
            quadWidth = prefs.vrLocalScreenSizeCm / 100.0f;
            // The nominal width kept with the stored placement, for the stick's distance to keep.
            // Native checks it, once, against the screen as it was put back (the restored pose's
            // width at the distance it was placed at; with no pose, the size and distance it is
            // placed from): none, or one that does not fit it, is the width that screen makes.
            // Not against the size and distance keys, which a pose saved by a corner resize in
            // an older build does not match.
            float nominalW = Math.max(0, prefs.vrLocalNominalWidthMm) / 1000.0f;
            synchronized (nativeLock) {
                if (nativeCtx != 0) {
                    nativeSetLocalScreenNominalWidth(nativeCtx, nominalW);
                }
            }
        } else {
            int[] streamDims = PreferenceConfiguration.clampStreamingScreenDimensions(
                    prefs.vrDistance, prefs.vrScreenSize);
            distance = streamDims[0] / 10.0f;
            quadWidth = streamDims[1] / 10.0f;
        }
        float curvature = prefs.vrCurvature / 100.0f;
        // Stored as tenths of a percent of frame width
        float separation = prefs.vrStereoSeparation / 1000.0f;
        boolean eyeSwap = prefs.vrEyeSwap;
        boolean pointer = prefs.vrPointer;
        boolean gaze = prefs.vrGaze;

        final long[] ageStats = new long[5]; // [0]=ageFrames [1]=ageNs [2]=ageSamples [3]=worstAgeNs [4]=stereoBackNs
        final LiveGatedFramePath.Ops framePathOps = new LiveGatedFramePath.Ops() {
            @Override
            public boolean isDepthAlignedActive() {
                return nativeIsDepthAlignedActive(nativeCtx);
            }

            @Override
            public boolean frameNeedsDepth(long ptsUs) {
                LiveDepthGate g = liveDepthGate;
                return g != null && g.frameNeedsDepth(ptsUs);
            }

            @Override
            public long alignIngestGated(long ptsUs, boolean wantsDepth) {
                return nativeAlignIngestGated(nativeCtx, texMatrix, ptsUs, wantsDepth);
            }

            @Override
            public void queueGatedDepth(int slot, long seq, long ptsUs) {
                XrRenderer.this.queueGatedDepth(slot, seq, ptsUs);
            }

            @Override
            public boolean wantsDeviceDepth() {
                LiveDepthGate g = liveDepthGate;
                return g != null && g.wantsDeviceDepth();
            }

            @Override
            public long alignIngestVod(long ptsUs, long releaseNs) {
                return nativeAlignIngestFrame(nativeCtx, texMatrix, ptsUs, releaseNs);
            }

            @Override
            public void startDepthCaptureForSlot(int slot, long seq) {
                XrRenderer.this.startDepthCaptureForSlot(slot, seq);
            }

            @Override
            public void markDepthSkipped(int slot, long seq) {
                nativeAlignMarkDepthSkipped(nativeCtx, slot, seq);
            }

            @Override
            public boolean isDepthDue(boolean forceCapture) {
                return nativeDepthDue(nativeCtx, forceCapture);
            }

            @Override
            public void startDepthCapture() {
                XrRenderer.this.startDepthCapture();
            }

            @Override
            public void onAlignedFrameHandled() {
                firstDepthCapturePending = false;
                lastDepthAgeMs = 0.0f;
            }

            @Override
            public void onNonAlignedDepthTick() {
                firstDepthCapturePending = false;
                if (publishedFrameNs != 0 && publishedFrameNs >= ageStats[4]) {
                    long age = System.nanoTime() - publishedFrameNs;
                    // Smoothed for the overlay, the raw value swings a lot
                    // between one inference landing and the next
                    float ageMs = age / 1000000.0f;
                    lastDepthAgeMs = lastDepthAgeMs == 0.0f ? ageMs
                            : lastDepthAgeMs * 0.95f + ageMs * 0.05f;
                    ageStats[0] += videoFrameIndex - publishedFrameIndex;
                    ageStats[1] += age;
                    ageStats[2]++;
                    if (age > ageStats[3]) {
                        ageStats[3] = age;
                    }
                    if (ageStats[2] == DEPTH_AGE_INTERVAL) {
                        LimeLog.info("Depth age: " + String.format("%.1f", ageStats[0]
                                / (double) ageStats[2]) + " video frames, "
                                + msPer(ageStats[1], ageStats[2]) + " ms avg, "
                                + msPer(ageStats[3], 1) + " ms worst");
                        ageStats[0] = ageStats[1] = ageStats[2] = ageStats[3] = 0;
                    }
                }
            }
        };

        while (!stopping) {
            int r = nativeWaitBeginFrame(nativeCtx);
            if (r == FRAME_EXIT) {
                return !stopping;
            }
            long frameStartNs = System.nanoTime();
            trackPresence();
            if (r == FRAME_IDLE) {
                // Native side slept already while the session is not running.
                // No frame is open, so the room and the controller model go
                // on up meanwhile (the EGL context is current). The splash and
                // the panels' art wait for a running frame: they are written
                // into swapchain images, which the runtime only hands out with
                // the session running. Keep the click track fed as well.
                drainStartupArt(ART_DRAIN_BUDGET_IDLE_NS, false);
                if (sessionKind == SESSION_KIND_DREAMA_HOST) {
                    drainExtraScreenCmds();
                }
                XrClickSound click = clickSound;
                if (click != null) {
                    click.feed();
                }
                continue;
            }

            if (!focusedOnce && nativeHasBeenFocused(nativeCtx)) {
                focusedOnce = true;
            }

            // Read fresh each frame rather than once on the way in: the panel's
            // row writes it back to this same object, and the space is picked
            // from it on both sides of the frame, so a press takes effect on
            // the next one with no native state to keep in step.
            boolean headLocked = prefs.vrHeadLocked;

            // Each word from the host arms the controllers on this pass
            long rumble = rumbleWord;
            if (rumble != rumbleHanded) {
                rumbleHanded = rumble;
                nativeSetRumble(nativeCtx, XrPad.rumbleLow(rumble), XrPad.rumbleHigh(rumble));
            }

            // Apply any pending local-playback environment switch on the render thread
            int envReq = -1;
            boolean envDimReq = false;
            synchronized (localEnvLock) {
                if (pendingLocalEnvCell >= 0) {
                    envReq = pendingLocalEnvCell;
                    envDimReq = pendingLocalEnvDim;
                    pendingLocalEnvCell = -1;
                }
            }
            if (envReq >= 0 && hasPalette()) {
                environmentChoice = envReq;
                passthroughOn = envReq == ENV_CELL_PASSTHROUGH;
                if (EnvironmentIds.isRoomCell(envReq)) {
                    roomInitFailureHandled = false;
                }
                nativeSetPassthroughDim(nativeCtx, envDimReq && passthroughOn);
                requestRoom(envReq);
                nativeSetEnvironment(nativeCtx, envReq);
            }

            // The pointer sleep row on the panel writes back to this same
            // object, so it is read fresh each frame like head lock
            nativeUpdateInput(nativeCtx, distance, quadWidth, curvature, headLocked,
                    pointer, gaze && gazeAllowed, prefs.vrPointerSleep, inputState);
            headYaw = inputState[IN_HEAD_YAW];
            dispatchInput();
            handleReclaimedSwapchains();
            updateReport();
            updateCogReadout();
            updateCogMarks();
            updateCogClock();
            updateKeyboardSheet();
            updateToast();
            updateStickBadge();
            updateClickSound(prefs);

            // Switched off, the warp draws flat and the model is left idle.
            // Back on, it wants a map of what is showing now, so the frame in
            // hand is captured at once whatever the depth rate says.
            boolean stereoOn = inputState[IN_STEREO] != 0.0f;
            if (stereoOn && !depthThreadStarted && hasPalette()
                    && lazyDepthSpec != null && lazyDepthRoute != null && prefsContext != null) {
                depthThreadStarted = true;
                if (nativeEnsureDepthModel(nativeCtx)) {
                    LimeLog.info("depth3d: lazily loading depth model on first 3D enable ("
                            + lazyDepthSpec.name + ", " + lazyDepthRoute.label() + ")");
                    startDepthThread(prefsContext, lazyDepthSpec, lazyDepthRoute);
                    firstDepthCapturePending = true;
                } else {
                    LimeLog.warning("depth3d: lazy depth GL init failed");
                    markDepthModelUnavailable();
                }
            }
            boolean stereoBack = stereoOn && !stereoLive;
            stereoLive = stereoOn;
            if (stereoBack) {
                ageStats[4] = System.nanoTime();
            }

            boolean newFrame = pendingFrames.getAndSet(0) > 0;
            if (newFrame) {
                long latchStartNs = System.nanoTime();
                surfaceTexture.updateTexImage();
                surfaceTexture.getTransformMatrix(texMatrix);

                long surfaceTsNs = surfaceTexture.getTimestamp();
                frameMetaMatcher.match(surfaceTsNs, matchedFrameMeta);
                nativeRecordVideoLatchNs(nativeCtx, System.nanoTime() - latchStartNs);
                long framePtsUs = matchedFrameMeta[0];
                long frameReleaseNs = matchedFrameMeta[1];
                latchedFramePtsUs = framePtsUs;

                LiveGatedFramePath.dispatchNewFrame(
                        liveDepthGate != null,
                        depthGatingOn,
                        depthAlignedEligible,
                        depthReady,
                        stereoOn,
                        stereoBack,
                        firstDepthCapturePending,
                        framePtsUs,
                        frameReleaseNs,
                        framePathOps);
                videoFrameIndex++;
            }
            else if ((stereoBack || firstDepthCapturePending) && depthReady && stereoOn
                    && videoFrameIndex > 0) {
                // Nothing new from the decoder, so the frame still latched
                firstDepthCapturePending = false;
                if (depthAlignedEligible && nativeIsDepthAlignedActive(nativeCtx)) {
                    long ingest = nativeAlignIngestFrame(nativeCtx, texMatrix, 0L, 0L);
                    if (ingest >= 0L) {
                        int alignSlot = (int)((ingest >>> 1) & 0x3FL);
                        boolean needsDepth = (ingest & 1L) != 0L;
                        long frameSeq = ingest >>> 8;
                        if (needsDepth) {
                            startDepthCaptureForSlot(alignSlot, frameSeq);
                        } else {
                            nativeDepthDue(nativeCtx, true);
                            startDepthCapture();
                        }
                    } else {
                        nativeDepthDue(nativeCtx, true);
                        startDepthCapture();
                    }
                } else {
                    nativeDepthDue(nativeCtx, true);
                    startDepthCapture();
                }
            }
            drainGatedDepth(stereoOn);
            // Upload here rather than from the reporting thread, since this is
            // the thread that owns the GL context
            ByteBuffer overlay = pendingOverlay.getAndSet(null);
            if (overlay != null) {
                nativeUploadOverlay(nativeCtx, overlay, OVERLAY_WIDTH, OVERLAY_HEIGHT);
            }
            ByteBuffer transport = transportQueue.pollForUpload();
            if (transport != null) {
                nativeUploadTransport(nativeCtx, transport);
            }
            ByteBuffer paletteSheet = paletteQueue.pollForUpload();
            if (paletteSheet != null) {
                nativeUploadPalette(nativeCtx, paletteSheet);
            }
            ByteBuffer subtitleSheet = subtitleQueue.pollForUpload(polledSubtitleCueId);
            if (subtitleSheet != null) {
                nativeUploadSubtitle(nativeCtx, subtitleSheet, polledSubtitleCueId[0]);
            }
            ByteBuffer dockSheet = dockQueue.pollForUpload(polledDockScrub);
            if (dockSheet != null) {
                nativeUploadDock(nativeCtx, dockSheet, polledDockScrub[0] != 0);
            }
            if (sessionKind == SESSION_KIND_DREAMA_HOST) {
                ByteBuffer hostBarSheet = hostMoveBarQueue.pollForUpload();
                if (hostBarSheet != null) {
                    nativeUploadHostMoveBar(nativeCtx, hostBarSheet);
                }
                drainExtraScreenCmds();
                blitPendingExtraScreens();
            }

            nativeEndFrame(nativeCtx, newFrame, texMatrix, distance, quadWidth, curvature,
                    headLocked, separation, eyeSwap, passthroughOn);

            // After the frame has gone, so what this costs comes out of the
            // wait for the next one rather than out of this frame's deadline
            drainStartupArtAfterFrame(frameStartNs);
        }
        return false;
    }

    /**
     * Startup art and the room, handed to the GPU outside any displayed frame:
     * after {@code nativeEndFrame} on a running frame, and on a FRAME_IDLE
     * iteration, where no frame is open. A piece only starts when the budget
     * expects it to fit in what is left of the window, or when it has been
     * put off long enough to be starved, and then only as the first thing in a
     * window (see {@link ArtDrainBudget}). The splash and the panels' art are
     * written into swapchain images and only go with the session running; the
     * controller model and the room fill buffers and textures of our own, so
     * they go either way.
     *
     * @return how many pieces ran
     */
    private int drainStartupArt(long budgetNs, boolean sessionRunning) {
        ArtDrainBudget budget = artBudget;
        budget.openWindow(budgetNs);
        int pieces = 0;
        if (sessionRunning) {
            takeEnvironmentLoaderFailure();
            if (pendingSplash.get() != null
                    && budget.tryStart(ArtDrainBudget.SPLASH, 1L, false)) {
                ByteBuffer splash = pendingSplash.getAndSet(null);
                if (splash != null) {
                    long start = budget.now();
                    nativeUploadSplash(nativeCtx, splash);
                    budget.ran(ArtDrainBudget.SPLASH, 1L, budget.now() - start);
                    pieces++;
                }
            }
            pieces += panelArtStaging.drain(budget);
        }

        // The skinned hand mesh, validated and uploaded once (or fallback logged)
        if (pendingHandModelReady
                && budget.tryStart(ArtDrainBudget.CONTROLLER, 1L, false)) {
            pendingHandModelReady = false;
            ByteBuffer hand = pendingHandModel.getAndSet(null);
            long start = budget.now();
            nativeUploadHandModel(nativeCtx, hand, hand != null ? hand.remaining() : 0);
            budget.ran(ArtDrainBudget.CONTROLLER, 1L, budget.now() - start);
            pieces++;
        }

        // A few tens of kilobytes parsed into a buffer
        if (pendingControllerModel.get() != null
                && budget.tryStart(ArtDrainBudget.CONTROLLER, 1L, false)) {
            ByteBuffer controller = pendingControllerModel.getAndSet(null);
            if (controller != null) {
                long start = budget.now();
                nativeUploadControllerModel(nativeCtx, controller, controller.remaining());
                budget.ran(ArtDrainBudget.CONTROLLER, 1L, budget.now() - start);
                pieces++;
            }
        }

        // Room assets read off the assets since the last look. A newer pick
        // replaces whatever of an older one is still going up.
        RoomAssets room = pendingRoom.getAndSet(null);
        if (room != null) {
            roomUpload.offer(room.cell, room.mesh, room.meshBytes, room.atlases);
        }
        if (roomUpload.isActive()) {
            pieces += roomUpload.run(budget);
        }
        int failedRoomCell = pendingRoomFailedCell.getAndSet(-1);
        if (failedRoomCell >= 0) {
            String reason = pendingRoomFailedReason;
            pendingRoomFailedReason = null;
            handleRoomLoadFailure(failedRoomCell, reason != null ? reason : "asset load failed");
        }
        if (sessionRunning && !roomInitFailureHandled && nativeCtx != 0
                && EnvironmentIds.isRoomCell(environmentChoice)
                && nativeHasRoomFailed(nativeCtx)) {
            roomInitFailureHandled = true;
            handleRoomLoadFailure(environmentChoice, "room pass init failed");
        }
        return pieces;
    }

    /** Whether a drain window would find anything to do, read without allocating. */
    private boolean startupArtWaiting() {
        return pendingSplash.get() != null
                || pendingHandModelReady
                || pendingControllerModel.get() != null
                || pendingRoom.get() != null
                || pendingRoomFailedCell.get() >= 0
                || (!roomInitFailureHandled && nativeCtx != 0
                        && EnvironmentIds.isRoomCell(environmentChoice)
                        && nativeHasRoomFailed(nativeCtx))
                || roomUpload.isActive()
                || panelArtStaging.hasPending()
                || (environmentLoaderFailed && !environmentFailureTaken);
    }

    /**
     * The window after a frame, from {@code frameStartNs} (xrWaitFrame having
     * returned): its budget is what the frame left of the display period, and
     * what it took goes into the frame stages line and the burst's summary.
     */
    private void drainStartupArtAfterFrame(long frameStartNs) {
        if (!startupArtWaiting()) {
            if (artDrainWindows > 0) {
                logArtDrainBurst();
            }
            return;
        }
        long drainStartNs = System.nanoTime();
        long cpuNs = drainStartNs - frameStartNs;
        long periodNs = nativeDisplayPeriodNs(nativeCtx);
        long leftNs = (periodNs > 0 ? periodNs : ArtDrainBudget.FALLBACK_PERIOD_NS) - cpuNs;
        int pieces = drainStartupArt(ArtDrainBudget.activeBudgetNs(periodNs, cpuNs), true);
        if (pieces == 0) {
            return;
        }
        long drainNs = System.nanoTime() - drainStartNs;
        artDrainWindows++;
        artDrainTotalNs += drainNs;
        if (drainNs > artDrainMaxNs) {
            artDrainMaxNs = drainNs;
        }
        if (drainNs > leftNs) {
            artDrainOver++;
        }
        nativeRecordArtDrain(nativeCtx, drainNs, leftNs);
    }

    // One line once a run of drain windows is over, so a release build, which
    // has no frame stages line, still says what the startup art cost the frames
    private void logArtDrainBurst() {
        String msg = String.format(Locale.ROOT, "depth3d: startup art went up over %d windows"
                        + " after frames, %.1f ms in all, the longest %.2f ms, %d past what"
                        + " was left of the period",
                artDrainWindows, artDrainTotalNs / 1e6, artDrainMaxNs / 1e6, artDrainOver);
        LimeLog.info(msg);
        FileLog.event(msg);
        artDrainWindows = 0;
        artDrainTotalNs = 0;
        artDrainMaxNs = 0;
        artDrainOver = 0;
    }

    /**
     * Settles on a starting environment, then hands the slow half to another
     * thread: reading a room and drawing the panels take long enough that doing
     * it here would hold up the first frame and hang the shell on its loading
     * screen.
     */
    private void startEnvironment(PreferenceConfiguration prefs) {
        panels = new XrPanels(prefsContext, prefs.vrGamepadToggle,
                sessionKind == SESSION_KIND_MOONLIGHT, streamHostName, prefs);

        SharedPreferences saved = PreferenceManager.getDefaultSharedPreferences(prefsContext);
        int cell;
        boolean dimAtStart;
        if (initialEnvCell >= 0 && cellExists(initialEnvCell)) {
            cell = initialEnvCell;
            dimAtStart = initialPassthroughDim && cell == ENV_CELL_PASSTHROUGH;
        } else {
            int id = saved.getInt(PreferenceConfiguration.VR_ENVIRONMENT_ID_PREF_STRING, -1);
            if (id < 0) {
                // An install from before the ids has a cell instead, which only
                // means anything read against the layout it was written under. The
                // old key is left where it is, since nothing costs less than a
                // stale int and an older build can still start on it.
                int legacy = saved.getInt(PreferenceConfiguration.VR_ENVIRONMENT_PREF_STRING, -1);
                if (EnvironmentIds.idForLegacyCell(legacy) >= 0) {
                    id = EnvironmentIds.idForLegacyCell(legacy);
                    saved.edit()
                            .putInt(PreferenceConfiguration.VR_ENVIRONMENT_ID_PREF_STRING, id)
                            .apply();
                }
            }

            cell = EnvironmentIds.startCell(id, prefs.vrPassthrough);
            if (id >= 0 && EnvironmentIds.cellForId(id) < 0) {
                // A photo or a room this build no longer has. Saying so once and
                // writing the void back keeps it from being said every launch.
                FileLog.event("environment id " + id + " is no longer offered, starting in the void");
                saved.edit()
                        .putInt(PreferenceConfiguration.VR_ENVIRONMENT_ID_PREF_STRING,
                                EnvironmentIds.idForCell(cell))
                        .apply();
            }
            dimAtStart = prefs.vrPassthroughDim && cell == ENV_CELL_PASSTHROUGH;
        }
        environmentChoice = cell;
        passthroughOn = cell == ENV_CELL_PASSTHROUGH;
        pendingRoomFailedCell.set(-1);
        pendingRoomFailedReason = null;
        roomInitFailureHandled = false;
        nativeSetEnvironment(nativeCtx, cell);

        // Every room's own Room tab values at once, so the picker can move
        // between rooms without asking again
        for (int roomCell = 0; roomCell < ENV_CELL_COUNT; roomCell++) {
            if (!EnvironmentIds.isRoomCell(roomCell)) {
                continue;
            }
            PreferenceConfiguration.RoomLevels levels = PreferenceConfiguration.readRoomLevels(
                    saved, EnvironmentIds.idForCell(roomCell));
            nativeSetRoomLevels(nativeCtx, roomCell, levels.brightness, levels.glow,
                    levels.light, levels.screen);
        }
        cogReadout = new XrPanels.Readout();
        // Nothing drawn yet, so the first look at either tab draws it
        Arrays.fill(readoutDrawn, -2);
        toast = new XrPanels.Toast();
        screenPresetLabels = new String[] {
                prefsContext.getString(R.string.vr_screen_preset_small),
                prefsContext.getString(R.string.vr_screen_preset_medium),
                prefsContext.getString(R.string.vr_screen_preset_large),
                prefsContext.getString(R.string.vr_screen_preset_giant)
        };
        screenInchUnit = prefsContext.getString(R.string.vr_screen_unit_inch);
        screenReadoutCache.reset();
        if (hasPalette()) {
            stickBadgeRenderer = new com.limelight.local.StickBadgeRenderer(
                    prefsContext.getString(R.string.vr_badge_push_far),
                    prefsContext.getString(R.string.vr_badge_pull_near),
                    prefsContext.getString(R.string.vr_badge_shrink),
                    prefsContext.getString(R.string.vr_badge_enlarge));
        } else {
            stickBadgeRenderer = null;
        }
        screenAdjustActive = false;
        lastReportedContentPhi = -1.0f;
        lastReportedTransportYieldV = -1.0f;
        lastDmZoneActive = false;
        lastDmZoneHover = false;
        lastDmZoneAxis = DMZONE_AXIS_NONE;
        lastDmZoneOvhTenths = Integer.MIN_VALUE;
        lastDmZoneGapTenths = Integer.MIN_VALUE;
        lastDmZoneRows = -1;
        lastDmSurroundManual = false;
        lastDmSurroundAzTenths = Integer.MIN_VALUE;
        lastDmSurroundElevTenths = Integer.MIN_VALUE;
        lastDmSurroundRadiusCm = Integer.MIN_VALUE;
        lastDmZoneReadoutKey = null;
        cogMarks = new XrPanels.Marks();
        cogClock = new XrPanels.ClockStrip();
        clock = new XrClock(prefsContext);
        // Nothing drawn yet, so the first look at the tab draws them
        Arrays.fill(marksDrawn, -2);
        nativeSetClickSound(nativeCtx, prefs.vrClickSound);
        nativeSetShowRay(nativeCtx, prefs.vrShowRay);
        nativeSetHeadAim(nativeCtx, prefs.vrHeadAim, prefs.vrHeadAimSensitivity,
                prefs.vrHeadAimDeadZone);
        // Every session starts as the pointer, and the shortcut chosen is the
        // one way the controllers switch themselves
        nativeSetGamepad(nativeCtx, prefs.vrGamepadToggle, prefs.deadzonePercentage);
        nativeSetControllerModel(nativeCtx, prefs.vrControllerModel);
        nativeSetControllerLook(nativeCtx, prefs.vrControllerHands);
        controllerLook.set((prefs.vrControllerModel ? CONTROLLER_LOOK_MODEL_ON : 0)
                | (prefs.vrControllerHands ? CONTROLLER_LOOK_HANDS : 0));
        nativeSetTriggerScreenAdjust(nativeCtx, prefs.vrTriggerScreenAdjust);
        nativeSetScreenFaceViewer(nativeCtx, prefs.vrScreenFaceViewer);
        nativeSetPaletteHand(nativeCtx, prefs.vrPaletteOnRightHand);
        nativeSetPaletteOptions(nativeCtx, prefs.vrPaletteRaiseToShow,
                BuildConfig.DEBUG && prefs.vrPaletteDebugPoke,
                BuildConfig.DEBUG && prefs.vrPaletteDebugHandRaise,
                BuildConfig.DEBUG && prefs.vrPaletteDebugHandPoke);
        nativeSetPassthroughDim(nativeCtx, hasPalette() && dimAtStart);
        if (hasPalette() && !initialStereoLive) {
            stereoLive = false;
        }
        cylinderSupportedCached = nativeGetCylinderSupported(nativeCtx);
        final boolean handHint = prefs.vrHandTracking && !prefs.vrHandLockHintSeen;
        nativeSetHandHint(nativeCtx, handHint);

        final int startRoom = cell;
        final int roomTicketAtStart;
        synchronized (roomLock) {
            roomTicketAtStart = ++roomTicket;
        }
        final boolean click = prefs.vrClickSound;
        if (click) {
            synchronized (clickLock) {
                clickSoundStarting = true;
            }
        }
        final XrPanels artPanels = panels;
        final Context artContext = prefsContext;
        final PreferenceConfiguration artConfig = prefConfig;
        if (roomMeshFile(startRoom) != null) {
            Thread roomLoader = new Thread() {
                @Override
                public void run() {
                    runRoomLoader(artContext, startRoom, roomTicketAtStart);
                }
            };
            roomLoader.setName(ROOM_LOADER);
            roomLoader.start();
        }
        Thread loader = new Thread() {
            @Override
            public void run() {
                runEnvironmentLoader(panelArtStaging, () -> {
                    if (stopping) {
                        return;
                    }
                    if (click) {
                        startClickSound();
                    }
                    if (stopping) {
                        return;
                    }
                    ByteBuffer handModel = readAsset(artContext, HAND_MODEL);
                    if (!stopping) {
                        pendingHandModel.set(handModel);
                        pendingHandModelReady = true;
                        if (stopping) {
                            pendingHandModel.set(null);
                            pendingHandModelReady = false;
                        }
                    }
                    if (stopping) {
                        return;
                    }
                    buildPanelArt(artPanels, artContext, artConfig, handHint);
                    if (stopping) {
                        return;
                    }
                    ByteBuffer controllerModel = readAsset(artContext, CONTROLLER_MODEL);
                    if (controllerModel != null && !stopping) {
                        pendingControllerModel.set(controllerModel);
                        if (stopping) {
                            pendingControllerModel.set(null);
                        }
                    }
                });
            }
        };
        loader.setName(ENVIRONMENT_LOADER);
        loader.start();
    }

    // Set by the environment loader that failed, taken once by the frame loop
    private volatile boolean environmentLoaderFailed;
    private boolean environmentFailureTaken;

    /**
     * Frame loop, once a loader has failed: the splash is let go of the panels
     * and one line queued, which waits for the splash to be gone like any
     * other notice. True the one time it acts. A room loader that fails is
     * only logged, with no line: the picker still offers the room, and a pick
     * reads it again.
     */
    boolean takeEnvironmentLoaderFailure() {
        if (!environmentLoaderFailed || environmentFailureTaken) {
            return false;
        }
        environmentFailureTaken = true;
        long ctx = nativeCtx;
        if (ctx != 0) {
            nativePanelArtGaveUp(ctx);
        }
        Context context = prefsContext;
        if (context != null) {
            showNotice(context.getString(R.string.vr_toast_panels_failed), null);
        }
        FileLog.event("panel art incomplete after the environment loader failed, splash let go");
        return true;
    }

    static final String ENVIRONMENT_LOADER = "Video - XR Environment";
    static final String ROOM_LOADER = "Video - XR Room";
    // The threads one action each runs on, guarded the same way
    static final String REPORT_DRAWER = "Video - XR Report";
    static final String REPORT_SENDER = "Video - XR Report send";
    static final String KEYBOARD_DRAWER = "Video - XR Keyboard";
    static final String CLICK_STARTER = "Video - XR Click";

    /**
     * A loader thread's body, off the frame loop. Whatever it throws, an Error
     * included, is logged and handed to {@code onFailure} here instead of
     * reaching the default handler, which would take the process and the
     * session with it over a panel that did not draw or a room that did not
     * read. The frame loop never waits on a loader, so the session goes on.
     */
    static void runLoader(String name, Runnable body, Runnable onFailure) {
        try {
            body.run();
        } catch (Throwable t) {
            StringWriter trace = new StringWriter();
            t.printStackTrace(new PrintWriter(trace));
            LimeLog.severe(name + " failed: " + trace);
            FileLog.event(name + " failed (" + t + "), the session goes on without what it was "
                    + "loading");
            if (onFailure != null) {
                try {
                    onFailure.run();
                } catch (Throwable u) {
                    LimeLog.severe(name + " clean up after the failure failed too: " + u);
                }
            }
        }
    }

    /**
     * The environment loader around its body: the click track, the panels' art
     * and the controller model. One that throws part way cancels the staging,
     * so nothing it had queued is drawn after it and the buffers go. It never
     * sends the last panel that marks the art complete, so it says it failed
     * instead, and the frame loop takes that (takeEnvironmentLoaderFailure):
     * the splash stops waiting on the panels rather than holding to its
     * ceiling, and one line says to come back in. Whatever went
     * up before is whole: each sheet is drawn in full before it is queued, and
     * the controller model is only parked once it is read.
     */
    void runEnvironmentLoader(PanelArtStaging staging, Runnable body) {
        try {
            runLoader(ENVIRONMENT_LOADER, body, () -> {
                // Before the cancel, so a cancel that throws still has the
                // splash let go and the line shown
                environmentLoaderFailed = true;
                staging.cancel();
            });
        } finally {
            staging.finish();
            if (stopping) {
                clearPendingArt();
            }
        }
    }

    /**
     * A room loader around its body. A room is only parked whole, so one that
     * throws part way has parked nothing and records the failure so the render
     * thread logs it and falls back cleanly instead of leaving a black void.
     */
    void runRoomLoader(Context artContext, int cell, int ticket) {
        runLoader(ROOM_LOADER, () -> loadRoomAssets(artContext, cell, ticket),
                () -> noteRoomLoadFailure(cell, ticket, "room loader threw"));
    }

    private void noteRoomLoadFailure(int cell, int ticket, String reason) {
        if (stopping) {
            return;
        }
        synchronized (roomLock) {
            if (stopping || ticket != roomTicket) {
                return;
            }
            if (parkedRoomCell == cell) {
                parkedRoomCell = -1;
            }
        }
        pendingRoomFailedReason = reason;
        pendingRoomFailedCell.set(cell);
    }

    /**
     * Render thread: a baked cinema room failed to load (asset read, atlas upload, or room pass
     * init). Never leaves a silent black void: logs the failure, keeps any resident room when
     * switching between rooms, or falls back to the 调暗 (dim passthrough) environment and
     * notifies the user and palette.
     *
     * @return true if a fallback action was applied (false when the failure was stale).
     */
    boolean handleRoomLoadFailure(int failedCell, String reason) {
        if (stopping || failedCell != environmentChoice || !EnvironmentIds.isRoomCell(failedCell)) {
            return false;
        }
        synchronized (roomLock) {
            if (parkedRoomCell == failedCell) {
                parkedRoomCell = -1;
            }
        }
        boolean roomPassFailed = nativeCtx != 0 && nativeHasRoomFailed(nativeCtx);
        int residentCell = (!roomPassFailed && nativeCtx != 0)
                ? nativeGetResidentRoomCell(nativeCtx) : -1;
        return applyRoomFailureFallback(failedCell, residentCell, roomPassFailed, reason);
    }

    /** Package-private for unit tests: applies fallback assuming the room pass is still drawable. */
    boolean applyRoomFailureFallback(int failedCell, int residentCell, String reason) {
        return applyRoomFailureFallback(failedCell, residentCell, false, reason);
    }

    /**
     * Package-private for unit tests: applies fallback given the currently resident room cell and
     * whether native {@code roomFailed} is set. When {@code roomPassFailed} is true, {@code renderRoom}
     * draws nothing even if a room was previously built, so we must skip keeping any resident room
     * and fall back to the dim environment.
     */
    boolean applyRoomFailureFallback(int failedCell, int residentCell, boolean roomPassFailed,
                                     String reason) {
        if (failedCell != environmentChoice || !EnvironmentIds.isRoomCell(failedCell)) {
            return false;
        }
        String roomName = environmentName(failedCell);
        if (!roomPassFailed && residentCell >= 0 && residentCell != failedCell
                && EnvironmentIds.isRoomCell(residentCell)) {
            String msg = "depth3d: room " + roomName + " failed (" + reason
                    + "); keeping resident room " + environmentName(residentCell);
            LimeLog.warning(msg);
            FileLog.event(msg);
            environmentChoice = residentCell;
            passthroughOn = false;
            synchronized (roomLock) {
                parkedRoomCell = residentCell;
            }
            if (nativeCtx != 0) {
                nativeSetEnvironment(nativeCtx, residentCell);
            }
            Context ctx = prefsContext;
            if (ctx != null) {
                showNotice(ctx.getString(R.string.vr_toast_room_load_failed), null);
            }
            SessionListener listener = sessionListener;
            if (listener != null) {
                listener.onVrRoomFallbackToResident(residentCell);
            }
            return true;
        }
        String msg = "depth3d: room " + roomName + " failed (" + reason
                + "); falling back to dim environment";
        LimeLog.warning(msg);
        FileLog.event(msg);
        environmentChoice = ENV_CELL_PASSTHROUGH;
        passthroughOn = true;
        if (nativeCtx != 0) {
            nativeSetPassthroughDim(nativeCtx, true);
            nativeSetEnvironment(nativeCtx, ENV_CELL_PASSTHROUGH);
        }
        Context ctx = prefsContext;
        if (ctx != null) {
            showNotice(ctx.getString(R.string.vr_toast_room_fallback_dim), null);
        }
        SessionListener listener = sessionListener;
        if (listener != null) {
            listener.onVrRoomFallbackToDim();
        }
        return true;
    }

    /** Upload sink for streamed startup panel art; overridden in tests to verify full delivery. */
    interface PanelArtSink {
        void uploadPickerGrid(ByteBuffer grid, int cellCount);
        void uploadEnvButton(ByteBuffer button, int cellCount);
        void uploadHandHint(ByteBuffer pixels);
        void uploadCogSheet(int art, ByteBuffer sheet);
        void uploadCogButton(ByteBuffer button);
        void uploadStereoButtons(ByteBuffer off, ByteBuffer on);
        void uploadRayButtons(ByteBuffer off, ByteBuffer on);
        void uploadAimButtons(ByteBuffer off, ByteBuffer on);
        void uploadPadButtons(ByteBuffer off, ByteBuffer on);
        void uploadKeyboardSheet(int state, ByteBuffer sheet);
        void uploadKeyboardMeta(ByteBuffer button, float[] keyRects, int[][] keyCodes);
        void uploadExitSheet(int zone, ByteBuffer sheet);
        void uploadExitButton(ByteBuffer button, boolean markComplete);
    }

    private interface SingleBufferFill {
        void fill(ByteBuffer primary);
    }

    private interface ButtonPairFill {
        void fill(ByteBuffer off, ByteBuffer on);
    }

    private PanelArtSink nativePanelArtSink() {
        return new PanelArtSink() {
            @Override
            public void uploadPickerGrid(ByteBuffer grid, int cellCount) {
                nativeUploadPicker(nativeCtx, grid, null, cellCount);
            }

            @Override
            public void uploadEnvButton(ByteBuffer button, int cellCount) {
                nativeUploadPicker(nativeCtx, null, button, cellCount);
            }

            @Override
            public void uploadHandHint(ByteBuffer pixels) {
                nativeUploadHandHint(nativeCtx, pixels);
            }

            @Override
            public void uploadCogSheet(int art, ByteBuffer sheet) {
                nativeUploadCogSheet(nativeCtx, art, sheet);
            }

            @Override
            public void uploadCogButton(ByteBuffer button) {
                nativeUploadCogButton(nativeCtx, button);
            }

            @Override
            public void uploadStereoButtons(ByteBuffer off, ByteBuffer on) {
                nativeUploadStereoButton(nativeCtx, off, on);
            }

            @Override
            public void uploadRayButtons(ByteBuffer off, ByteBuffer on) {
                nativeUploadRayButton(nativeCtx, off, on);
            }

            @Override
            public void uploadAimButtons(ByteBuffer off, ByteBuffer on) {
                nativeUploadAimButton(nativeCtx, off, on);
            }

            @Override
            public void uploadPadButtons(ByteBuffer off, ByteBuffer on) {
                nativeUploadPadButton(nativeCtx, off, on);
            }

            @Override
            public void uploadKeyboardSheet(int state, ByteBuffer sheet) {
                nativeUploadKeyboardSheet(nativeCtx, state, sheet);
            }

            @Override
            public void uploadKeyboardMeta(ByteBuffer button, float[] keyRects, int[][] keyCodes) {
                nativeUploadKeyboardMeta(nativeCtx, button, keyRects, keyCodes);
                kbArtUp = true;
            }

            @Override
            public void uploadExitSheet(int zone, ByteBuffer sheet) {
                nativeUploadExitSheet(nativeCtx, zone, sheet);
            }

            @Override
            public void uploadExitButton(ByteBuffer button, boolean markComplete) {
                nativeUploadExitButton(nativeCtx, button, markComplete);
            }
        };
    }

    private boolean stageSheet(PanelArtStaging staging, SingleBufferFill filler,
                               PanelArtStaging.UploadAction upload) {
        if (stopping || staging.isCancelled()) {
            return false;
        }
        PanelArtStaging.Slot slot = staging.acquireSlot();
        if (slot == null) {
            return false;
        }
        boolean submitted = false;
        try {
            ByteBuffer primary = staging.acquirePrimaryBuffer(slot);
            if (stopping || primary == null) {
                return false;
            }
            filler.fill(primary);
            submitted = staging.submit(slot, upload);
            return submitted;
        } finally {
            if (!submitted) {
                staging.abortSlot(slot);
            }
        }
    }

    private boolean stageButtonPair(PanelArtStaging staging, ButtonPairFill filler,
                                    PanelArtStaging.UploadAction upload) {
        if (stopping || staging.isCancelled()) {
            return false;
        }
        PanelArtStaging.Slot slot = staging.acquireSlot();
        if (slot == null) {
            return false;
        }
        boolean submitted = false;
        try {
            ByteBuffer primary = staging.acquirePrimaryBuffer(slot);
            ByteBuffer secondary = staging.acquireSecondaryButtonBuffer(slot);
            if (stopping || primary == null || secondary == null) {
                return false;
            }
            filler.fill(primary, secondary);
            submitted = staging.submit(slot, upload);
            return submitted;
        } finally {
            if (!submitted) {
                staging.abortSlot(slot);
            }
        }
    }

    // Streams every panel sheet and button through panelArtStaging (reusing bounded
    // direct staging slots) and stops early if stopping is set.
    private void buildPanelArt(XrPanels artPanels, Context artContext,
                               PreferenceConfiguration artConfig, boolean handHint) {
        if (artPanels == null || stopping || panelArtStaging.isCancelled()) {
            return;
        }
        // Curvature needs a layer type the runtime may not offer, and a slider
        // that cannot do anything is better shown greyed than hidden
        boolean curveOk;
        synchronized (nativeLock) {
            curveOk = nativeCtx != 0 && nativeGetCylinderSupported(nativeCtx);
        }
        if (artContext != null && !stopping) {
            PreferenceConfiguration.saveCylinderSupported(
                    PreferenceManager.getDefaultSharedPreferences(artContext), curveOk);
        }
        // Same for the 3D rows with stereo turned off in settings. Their ticks
        // mark the running model's own pair.
        boolean stereoOk = artConfig != null && artConfig.vrDepthMode != DEPTH_MODE_OFF;
        buildPanelArt(artPanels, artConfig, handHint, curveOk, stereoOk,
                panelArtStaging, nativePanelArtSink());
    }

    void buildPanelArt(XrPanels artPanels, PreferenceConfiguration artConfig,
                       boolean handHint, boolean curveOk, boolean stereoOk,
                       PanelArtStaging staging, PanelArtSink sink) {
        if (artPanels == null || staging == null || sink == null
                || stopping || staging.isCancelled()) {
            return;
        }
        if (!stageSheet(staging,
                buf -> artPanels.buildPickerGridInto(buf, ptWinEnabled, ptWinEditing),
                (buf, btn) -> sink.uploadPickerGrid(buf, ENV_CELL_COUNT))) {
            return;
        }
        pickerPtWinDrawnOn = ptWinEnabled;
        pickerPtWinDrawnEditing = ptWinEditing;
        pickerPtWinFailed = false;
        if (!stageSheet(staging, artPanels::buildEnvButtonInto,
                (buf, btn) -> sink.uploadEnvButton(buf, ENV_CELL_COUNT))) {
            return;
        }
        if (handHint) {
            if (!stageSheet(staging, artPanels::buildHandHintInto,
                    (buf, btn) -> sink.uploadHandHint(buf))) {
                return;
            }
        }

        MidasDepthSource.Spec spec = MidasDepthSource.specFor(
                artConfig != null ? artConfig.vrDepthModel : null);

        for (int art = 0; art < COG_ART_COUNT; art++) {
            final int artIndex = art;
            if (!stageSheet(staging,
                    primary -> artPanels.buildCogSheetInto(artIndex, curveOk, stereoOk,
                            spec.defaultSeparation, spec.defaultConvergence, primary),
                    (buf, btn) -> sink.uploadCogSheet(artIndex, buf))) {
                return;
            }
        }
        if (!stageSheet(staging, artPanels::buildCogButtonInto,
                (buf, btn) -> sink.uploadCogButton(buf))) {
            return;
        }

        // The 3D switch on the bar is left out altogether without stereo:
        // there is nothing for it to switch, and the 3D tab already says why
        if (stereoOk) {
            if (!stageButtonPair(staging, artPanels::buildStereoButtonsInto,
                    sink::uploadStereoButtons)) {
                return;
            }
        }

        if (!stageButtonPair(staging, artPanels::buildRayButtonsInto,
                sink::uploadRayButtons)) {
            return;
        }
        if (!stageButtonPair(staging, artPanels::buildAimButtonsInto,
                sink::uploadAimButtons)) {
            return;
        }
        if (!stageButtonPair(staging, artPanels::buildPadButtonsInto,
                sink::uploadPadButtons)) {
            return;
        }

        // Keyboard sheets one at a time, followed by the button + key layout
        for (int state = 0; state < KB_STATE_COUNT; state++) {
            final int kbState = state;
            if (!stageSheet(staging,
                    primary -> artPanels.buildKeyboardSheetInto(kbState, 0, primary),
                    (buf, btn) -> sink.uploadKeyboardSheet(kbState, buf))) {
                return;
            }
        }
        final float[] keyRects = artPanels.buildKeyboardKeyRects();
        final int[][] keyCodes = artPanels.buildKeyboardCodes();
        if (!stageSheet(staging, artPanels::buildKeyboardButtonInto,
                (buf, btn) -> sink.uploadKeyboardMeta(buf, keyRects, keyCodes))) {
            return;
        }

        // Exit prompt sheets one at a time, then exit button + panelArtArrived completion flag
        for (int zone = 0; zone < EXIT_ART_COUNT; zone++) {
            final int exitZone = zone;
            if (!stageSheet(staging,
                    primary -> artPanels.buildExitPromptInto(exitZone, primary),
                    (buf, btn) -> sink.uploadExitSheet(exitZone, buf))) {
                return;
            }
        }
        stageSheet(staging, artPanels::buildExitButtonInto,
                (buf, btn) -> sink.uploadExitButton(buf, true));
    }

    // A cell is worth switching to if it is one of the grid's real ones. Past
    // those the grid is blank tiles, which the native side is told about so it
    // can leave them alone.
    private static boolean cellExists(int cell) {
        return cell >= 0 && cell < ENV_CELL_COUNT;
    }

    /**
     * A cell was picked in the grid. A room is read now and shows once it has
     * landed, with the void in its place until then.
     */
    private void chooseEnvironment(int cell) {
        if (!cellExists(cell)) {
            return;
        }
        environmentChoice = cell;
        passthroughOn = cell == ENV_CELL_PASSTHROUGH;
        if (EnvironmentIds.isRoomCell(cell)) {
            roomInitFailureHandled = false;
        }

        requestRoom(cell);
        nativeSetEnvironment(nativeCtx, cell);

        // The grid is a second way to reach the passthrough switch, so the
        // setting follows it rather than disagreeing with what is on screen.
        // The 2D settings' list keeps its choice the same way.
        EnvironmentIds.store(PreferenceManager.getDefaultSharedPreferences(prefsContext),
                EnvironmentIds.idForCell(cell));
    }

    // The mesh a baked room is built from, by the cell that shows it, or null
    // for a cell with no model behind it
    private static String roomMeshFile(int cell) {
        switch (cell) {
            case ENV_CELL_HOME_THEATER: return "home_theater.room";
            case ENV_CELL_GRAND_CINEMA: return "grand_cinema.room";
            case ENV_CELL_SYNTHWAVE: return "synthwave.room";
            default: return null;
        }
    }

    // And the atlases it is painted with, in the slot order its parts name
    // them by, already ASTC with their mip chains, so they go up as read. Each
    // room ships two sets from the same source: 4096, and 2048 for the XR2
    // Gen 1 headsets, whose rooms draw at half size and which have the least
    // memory to spare.
    private static String[] roomAtlasFiles(int cell) {
        String set = com.limelight.headset.Headsets.profile().roomAtlasSet;
        switch (cell) {
            case ENV_CELL_HOME_THEATER: return new String[] { "home_theater" + set + "_0.atlas" };
            case ENV_CELL_GRAND_CINEMA: return new String[] { "grand_cinema" + set + "_0.atlas" };
            case ENV_CELL_SYNTHWAVE: return new String[] { "synthwave" + set + "_0.atlas" };
            default: return null;
        }
    }

    /**
     * Every pick lands here, room or not, so a room still being read for an
     * earlier pick is dropped rather than put up over the one chosen now. The
     * room already resident is not read again.
     */
    private void requestRoom(final int cell) {
        final int ticket;
        synchronized (roomLock) {
            ticket = ++roomTicket;
            if (roomMeshFile(cell) == null || cell == parkedRoomCell) {
                return;
            }
        }
        final Context artContext = prefsContext;
        if (artContext == null || stopping) {
            return;
        }
        Thread loader = new Thread() {
            @Override
            public void run() {
                runRoomLoader(artContext, cell, ticket);
            }
        };
        loader.setName(ROOM_LOADER);
        loader.start();
    }

    /**
     * One baked room, its mesh and its atlases, read when it is picked and
     * parked for the frame loop to hand over, since that thread owns the GL
     * context and is the one that builds the geometry. Any of them failing
     * parks nothing, and the cell shows the void instead of anything broken.
     */
    private void loadRoomAssets(Context artContext, int cell, int ticket) {
        if (stopping || artContext == null) {
            return;
        }
        String meshFile = roomMeshFile(cell);
        String[] atlasFiles = roomAtlasFiles(cell);
        if (meshFile == null || atlasFiles == null) {
            return;
        }
        long started = System.nanoTime();
        ByteBuffer mesh = readAsset(artContext, ROOM_DIR + "/" + meshFile);
        if (stopping) {
            return;
        }
        if (mesh == null) {
            noteRoomLoadFailure(cell, ticket, "missing mesh " + meshFile);
            return;
        }

        ByteBuffer[] atlases = new ByteBuffer[atlasFiles.length];
        for (int slot = 0; slot < atlasFiles.length; slot++) {
            if (stopping) {
                return;
            }
            atlases[slot] = readAsset(artContext, ROOM_DIR + "/" + atlasFiles[slot]);
            if (stopping) {
                return;
            }
            if (atlases[slot] == null) {
                noteRoomLoadFailure(cell, ticket, "missing atlas " + atlasFiles[slot]);
                return;
            }
        }
        RoomAssets room = new RoomAssets(cell, mesh, atlases);

        synchronized (roomLock) {
            // Something else was picked while this was read, or the session is stopping
            if (stopping || ticket != roomTicket) {
                return;
            }
            pendingRoom.set(room);
            parkedRoomCell = cell;
        }
        if (stopping) {
            pendingRoom.set(null);
            return;
        }
        FileLog.event("room " + meshFile + " and " + TextUtils.join(", ", atlasFiles) + " read in "
                + (System.nanoTime() - started) / 1000000 + " ms");
    }

    // A whole asset in a direct buffer, which is the only kind the native side
    // can read without a copy
    private ByteBuffer readAsset(Context artContext, String path) {
        if (stopping || artContext == null) {
            return null;
        }
        InputStream in = null;
        try {
            in = artContext.getAssets().open(path);
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] chunk = new byte[16384];
            int read;
            while ((read = in.read(chunk)) > 0) {
                if (stopping) {
                    return null;
                }
                out.write(chunk, 0, read);
            }
            if (stopping) {
                return null;
            }
            byte[] all = out.toByteArray();
            ByteBuffer buffer = ByteBuffer.allocateDirect(all.length);
            buffer.put(all);
            buffer.rewind();
            return buffer;
        } catch (IOException | OutOfMemoryError e) {
            LimeLog.warning("Asset " + path + " failed: " + e);
            return null;
        } finally {
            XrPanels.closeQuietly(in);
        }
    }

    // A screen adjust came to rest (or was landed) this frame and is kept: outside a 3d room,
    // whose wall placement is not the user's
    private boolean adjustSavedThisFrame() {
        return inputState[IN_ADJUST_SAVED] != 0.0f && prefsContext != null
                && !EnvironmentIds.isRoomCell(environmentChoice);
    }

    // Moves the pointer before any press, so a click lands where the user is
    // pointing rather than where they pointed last frame
    private void dispatchInput() {
        // The screen placement and the environment grid are ours either way,
        // only the host events need somewhere to go
        if (inputListener != null) {
            if (inputState[IN_HIT] != 0.0f) {
                int hitScreen = Math.max(0, Math.round(inputState[IN_HIT_SCREEN]));
                if (hitScreen > 0) {
                    inputListener.onVrPointerMoveScreen(hitScreen, inputState[IN_U], inputState[IN_V]);
                } else {
                    inputListener.onVrPointerMove(inputState[IN_U], inputState[IN_V]);
                }
            }
            // Head aim's turn and the pointer's nudges while it is on, as one
            // relative move. The native side never sets a hit then.
            int dx = (int)inputState[IN_MOUSE_DX];
            int dy = (int)inputState[IN_MOUSE_DY];
            if (dx != 0 || dy != 0) {
                inputListener.onVrMouseMove(dx, dy);
            }

            int buttons = (int)inputState[IN_BUTTONS];
            int changed = buttons ^ heldButtons;
            if (changed != 0) {
                for (int i = 0; i < 3; i++) {
                    int mask = 1 << i;
                    if ((changed & mask) != 0) {
                        inputListener.onVrButton(i, (buttons & mask) != 0);
                    }
                }
                heldButtons = buttons;
            }

            int clicks = (int)inputState[IN_SCROLL];
            if (clicks != 0) {
                inputListener.onVrScroll(clicks);
            }

            dispatchPad();

            // Every real code is 8 or more, so anything at zero or above is a
            // key rather than the sentinel. It goes before the modifiers are
            // let go of, since it was typed with them held. While the report
            // sheet is up the keys are its own, below.
            int key = (int)inputState[IN_KEY];
            if (key >= 0 && inputState[IN_REPORT_ZONE] < 0.0f) {
                inputListener.onVrKey(key, (int)inputState[IN_KEY_MODS]);
            }
            int mods = (int)inputState[IN_KB_MODS];
            if (mods != heldKbMods) {
                heldKbMods = mods;
                inputListener.onVrModifiers(mods);
            }

            // Cleared here as well as being written once natively, so a frame
            // that lands while the activity is on its way out cannot ask twice
            if (inputState[IN_EXIT] != 0.0f) {
                inputState[IN_EXIT] = 0.0f;
                inputListener.onVrExit();
            }

            if (hasPalette()) {
                boolean adjusting = inputState[IN_ADJUST_ACTIVE] != 0.0f;
                if (adjusting != screenAdjustActive) {
                    screenAdjustActive = adjusting;
                    inputListener.onVrScreenAdjustChanged(adjusting);
                }
                if (localMedia) {
                    if (inputState[IN_LOCAL_PLAY_PAUSE] != 0.0f) {
                        inputListener.onVrLocalPlayPause();
                    }
                    int seekSec = (int)inputState[IN_LOCAL_SEEK_SEC];
                    if (seekSec != 0) {
                        inputListener.onVrLocalSeek(seekSec);
                    }
                }
                int bAct = (int)inputState[IN_LOCAL_B_ACTION];
                if (bAct != 0) {
                    inputListener.onVrLocalBack(bAct);
                }
                if (localMedia && inputState[IN_LOCAL_Y_DANMAKU] != 0.0f) {
                    inputListener.onVrLocalToggleDanmaku();
                }
                if (inputState[IN_LOCAL_MENU] != 0.0f) {
                    inputListener.onVrLocalTogglePalette();
                }
                if (localMedia) {
                    if (inputState[IN_LOCAL_SUMMON] != 0.0f) {
                        inputListener.onVrLocalSummonControls();
                    }
                    boolean dockNow = inputState[IN_IMMERSIVE_DOCK] != 0.0f;
                    if (dockNow != immersiveDock) {
                        immersiveDock = dockNow;
                    }
                }
                boolean paletteDockNow = inputState[IN_PALETTE_DOCK] != 0.0f;
                if (paletteDockNow != paletteDock) {
                    paletteDock = paletteDockNow;
                }
                if (adjustSavedThisFrame()) {
                    // Ahead of the palette input from the same frame: a palette press that
                    // landed a stick adjust's glide applies to where the screen came to rest
                    inputListener.onVrScreenDimensionsSaved(inputState[IN_ADJUST_FOV_TENTHS] / 10.0f,
                            inputState[IN_ADJUST_DIST_CM] / 100.0f,
                            inputState[IN_ADJUST_NOMINAL_W_MM] / 1000.0f);
                }
                inputListener.onVrPaletteFrame(
                        inputState[IN_PALETTE_OPEN] != 0.0f,
                        inputState[IN_PALETTE_PINNED] != 0.0f,
                        inputState[IN_PALETTE_HAND_MODE] != 0.0f,
                        inputState[IN_PALETTE_DIM_FALLBACK] != 0.0f,
                        inputState[IN_PALETTE_HOVER_X],
                        inputState[IN_PALETTE_HOVER_Y],
                        (int)inputState[IN_PALETTE_CLICK],
                        (int)inputState[IN_PALETTE_ROW_STEP],
                        inputState[IN_PALETTE_ROW_RESET] != 0.0f,
                        (int)inputState[IN_PALETTE_TAB_STEP],
                        (int)inputState[IN_PALETTE_PAGE_STEP]);
                int raiseToggled = (int)inputState[IN_PALETTE_RAISE_TOGGLED];
                if (raiseToggled != 0) {
                    inputListener.onVrPaletteRaiseToggled(
                            inputState[IN_PALETTE_RAISE_ENABLED] != 0.0f, raiseToggled == 1);
                }
                if (inputState[IN_PALETTE_UNTRACKED_TOAST] != 0.0f) {
                    inputListener.onVrPaletteUntrackedToast();
                }
                if (inputState[IN_PALETTE_LEFT_HAND_HINT] != 0.0f) {
                    inputListener.onVrPaletteLeftHandHint();
                }
                if (localMedia) {
                    com.limelight.local.danmaku.DanmakuLiveScreenGeometry.dispatchInputState(
                            inputState, lastReportedScreenGeom, inputListener);
                    float contentPhi = inputState[IN_CONTENT_PHI_CENTI] / 100.0f;
                    if (Math.abs(contentPhi - lastReportedContentPhi) >= 0.01f) {
                        lastReportedContentPhi = contentPhi;
                        inputListener.onVrContentDepthPhi(contentPhi);
                    }
                }
                if (localMedia) {
                    if (inputState[IN_DANMAKU_UNAVAILABLE] != 0.0f
                            && danmakuUnavailableNotified.compareAndSet(false, true)) {
                        inputListener.onVrDanmakuUnavailable();
                    }
                    if (inputState[IN_SUBTITLE_UNAVAILABLE] != 0.0f
                            && subtitleUnavailableNotified.compareAndSet(false, true)) {
                        inputListener.onVrSubtitleUnavailable();
                    }
                    float yieldV = inputState[IN_TRANSPORT_YIELD_V];
                    if (Math.abs(yieldV - lastReportedTransportYieldV) >= 0.002f) {
                        lastReportedTransportYieldV = yieldV;
                        inputListener.onVrTransportYieldChanged(yieldV);
                    }
                    boolean dmActive = inputState[IN_DMZONE_ACTIVE] != 0.0f;
                    boolean dmHover = inputState[IN_DMZONE_HOVER] != 0.0f;
                    boolean dmSaved = inputState[IN_DMZONE_SAVED] != 0.0f;
                    boolean dmUndone = inputState[IN_DMZONE_UNDONE] != 0.0f;
                    int dmAxis = (int)inputState[IN_DMZONE_AXIS];
                    int dmOvhTenths = (int)inputState[IN_DMZONE_OVERHANG_TENTHS];
                    int dmGapTenths = (int)inputState[IN_DMZONE_GAP_TENTHS];
                    int dmRows = (int)inputState[IN_DMZONE_ROWS];
                    int dmEffPos = (int)inputState[IN_DMZONE_EFFECTIVE_POS];
                    int dmClampMask = (int)inputState[IN_DMZONE_CLAMP_MASK];
                    boolean dmSurroundManual = inputState[IN_DMZONE_SURROUND_MANUAL] != 0.0f;
                    int dmSurroundAzTenths = (int)inputState[IN_DMZONE_SURROUND_AZ_TENTHS];
                    int dmSurroundElevTenths = (int)inputState[IN_DMZONE_SURROUND_ELEV_TENTHS];
                    int dmSurroundRadiusCm = (int)inputState[IN_DMZONE_SURROUND_RADIUS_CM];
                    boolean dmSurroundReset = inputState[IN_DMZONE_SURROUND_RESET] != 0.0f;
                    boolean isSurroundEvent = dmEffPos == DANMAKU_POS_SURROUND
                            || dmAxis == DMZONE_AXIS_SURROUND_POS
                            || dmAxis == DMZONE_AXIS_SURROUND_DIST
                            || dmSurroundReset;
                    if (isSurroundEvent) {
                        boolean surChanged = dmActive != lastDmZoneActive
                                || dmHover != lastDmZoneHover
                                || dmSaved || dmUndone || dmSurroundReset
                                || (dmActive && (dmAxis != lastDmZoneAxis
                                        || dmSurroundManual != lastDmSurroundManual
                                        || dmSurroundAzTenths != lastDmSurroundAzTenths
                                        || dmSurroundElevTenths != lastDmSurroundElevTenths
                                        || dmSurroundRadiusCm != lastDmSurroundRadiusCm));
                        if (surChanged) {
                            lastDmZoneActive = dmActive;
                            lastDmZoneHover = dmHover;
                            lastDmZoneAxis = dmAxis;
                            lastDmSurroundManual = dmSurroundManual;
                            lastDmSurroundAzTenths = dmSurroundAzTenths;
                            lastDmSurroundElevTenths = dmSurroundElevTenths;
                            lastDmSurroundRadiusCm = dmSurroundRadiusCm;
                            inputListener.onVrSurroundDanmakuDrag(
                                    dmActive, dmAxis, dmSurroundManual,
                                    dmSurroundAzTenths / 10.0f,
                                    dmSurroundElevTenths / 10.0f,
                                    dmSurroundRadiusCm / 100.0f,
                                    dmSaved, dmUndone, dmHover, dmSurroundReset);
                        }
                    } else {
                        boolean dmChanged = dmActive != lastDmZoneActive
                                || dmHover != lastDmZoneHover
                                || dmSaved || dmUndone
                                || (dmActive && (dmAxis != lastDmZoneAxis
                                        || dmOvhTenths != lastDmZoneOvhTenths
                                        || dmGapTenths != lastDmZoneGapTenths
                                        || dmRows != lastDmZoneRows));
                        if (dmChanged) {
                            lastDmZoneActive = dmActive;
                            lastDmZoneHover = dmHover;
                            lastDmZoneAxis = dmAxis;
                            lastDmZoneOvhTenths = dmOvhTenths;
                            lastDmZoneGapTenths = dmGapTenths;
                            lastDmZoneRows = dmRows;
                            inputListener.onVrDanmakuZoneDrag(
                                    dmActive, dmAxis,
                                    dmOvhTenths / 10.0f, dmGapTenths / 10.0f, dmRows,
                                    dmSaved, dmUndone, dmHover, dmEffPos, dmClampMask);
                        }
                    }
                }
            }
        }

        // Handle latched 2D swapchain fallback and depth-model unavailability in ALL
        // session kinds (Moonlight, local playback, Dreama Host) so depth work stops
        // immediately whenever stereo swapchain upgrade fails.
        int stereoUnavail = (int)inputState[IN_STEREO_UNAVAILABLE];
        if ((stereoUnavail & STEREO_UNAVAIL_SWAPCHAIN) != 0) {
            markStereoFallbackTo2D();
        } else if ((stereoUnavail & STEREO_UNAVAIL_DEPTH) != 0 && stereoRequestedThisSession) {
            markDepthModelUnavailable();
        }

        // The report sheet's fields take the keys while it is up, and nothing
        // typed there reaches the host. What was typed stays out of the log.
        int reportKey = (int)inputState[IN_KEY];
        if (reportKey >= 0 && inputState[IN_REPORT_ZONE] >= 0.0f && reportForm.type(reportKey)) {
            LimeLog.info("Report sheet: " + reportForm.note().length() + " characters in the note, "
                    + reportForm.address().length() + " in the address, the keys on the "
                    + (reportForm.focus() == REPORT_ZONE_NOTE ? "note" : "address")
                    + (reportForm.canSend() ? ", ready to send" : ""));
        }

        // A 3d room forces the picture onto its wall, so what comes back while
        // one is on is the wall's placement rather than the user's. Writing it
        // would lose where they had the screen in every other environment.
        if (inputState[IN_POSE_DIRTY] != 0.0f && !EnvironmentIds.isRoomCell(environmentChoice)) {
            saveScreenPose();
        }
        if (isDreamaHost() && inputListener != null) {
            if (inputState[IN_EXTRA_POSE_DIRTY] != 0.0f
                    && !EnvironmentIds.isRoomCell(environmentChoice) && nativeCtx != 0) {
                if (extraPlacementReadBuf == null) {
                    extraPlacementReadBuf = new float[XR_MAX_STORED_EXTRA_PLACEMENTS * EXTRA_POSE_FLOATS];
                }
                int count = nativeGetExtraScreenPlacements(nativeCtx, extraPlacementReadBuf);
                int activeScreenCount = nativeGetActiveScreenCount(nativeCtx);
                inputListener.onVrExtraScreenPlacementsDirty(
                        Arrays.copyOf(extraPlacementReadBuf, count * EXTRA_POSE_FLOATS),
                        count, activeScreenCount);
            }
            if (inputState[IN_ARRANGE_DIRTY] != 0.0f && nativeCtx != 0) {
                if (screenDirReadBuf == null) {
                    screenDirReadBuf = new float[XR_MAX_EXTRA_SCREENS * SCREEN_DIR_FLOATS];
                }
                int count = nativeGetScreenDirections(nativeCtx, screenDirReadBuf);
                inputListener.onVrScreenDirectionsDirty(
                        Arrays.copyOf(screenDirReadBuf, count * SCREEN_DIR_FLOATS), count);
            }
            int barScreen = Math.round(inputState[IN_BAR_SCREEN]);
            int barState = Math.round(inputState[IN_BAR_STATE]);
            if (barScreen >= 0 && (barScreen != lastHostBarScreen || barState != lastHostBarState)) {
                lastHostBarScreen = barScreen;
                lastHostBarState = barState;
                inputListener.onVrHostMoveBarChanged(barScreen, barState);
            }
        }
        if (adjustSavedThisFrame()) {
            float fovDeg = inputState[IN_ADJUST_FOV_TENTHS] / 10.0f;
            float distM = inputState[IN_ADJUST_DIST_CM] / 100.0f;
            if (localMedia) {
                float nominalW = inputState[IN_ADJUST_NOMINAL_W_MM] / 1000.0f;
                // R1: Write local adjust dimensions to dedicated local keys so PC streaming stays isolated.
                PreferenceConfiguration.saveLocalScreenDimensions(
                        PreferenceManager.getDefaultSharedPreferences(prefsContext), fovDeg, distM,
                        nominalW);
                if (prefConfig != null) {
                    setLocalPrefDimensions(prefConfig, fovDeg, distM, nominalW);
                }
            } else if (isDreamaHost()) {
                // Dreama Host persists its desktop screen dimensions through onVrScreenDimensionsSaved
                // into its own per-kind prefs, keeping both local films and Moonlight isolated.
                float nominalW = inputState[IN_ADJUST_NOMINAL_W_MM] / 1000.0f;
                if (prefConfig != null) {
                    setLocalPrefDimensions(prefConfig, fovDeg, distM, nominalW);
                }
            } else {
                PreferenceConfiguration.saveGlobalScreenDimensions(
                        PreferenceManager.getDefaultSharedPreferences(prefsContext), fovDeg, distM);
                if (prefConfig != null) {
                    int[] streamDims = PreferenceConfiguration.clampStreamingScreenDimensions(
                            Math.round(distM * 10.0f),
                            Math.round(ScreenReadout.flatWidthMeters(fovDeg, distM) * 10.0f));
                    prefConfig.vrDistance = streamDims[0];
                    prefConfig.vrScreenSize = streamDims[1];
                }
            }
            // The palette heard of it already, before this frame's palette input
        }

        int pick = (int)inputState[IN_PICKER_PICK];
        if (pick >= 0) {
            chooseEnvironment(pick);
        }

        // "Don't show this again" on the hand lock hint, kept for every
        // session after this one
        if (inputState[IN_HINT] != 0.0f && prefsContext != null) {
            PreferenceConfiguration.markHandLockHintSeen(
                    PreferenceManager.getDefaultSharedPreferences(prefsContext));
            FileLog.event("hand lock hint put away for good");
        }

        int setting = (int)inputState[IN_SETTING];
        if (setting >= 0) {
            applySetting(setting, (int)inputState[IN_SETTING_VALUE],
                    (int)inputState[IN_SETTING_ROOM]);
        }

        handlePassthroughWindowInput();
    }

    /** True once the OpenXR session reports XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND support. */
    public boolean isAlphaBlendSupported() {
        return alphaBlendSupported;
    }

    /** True while the passthrough keyboard window is actively being placed/edited. */
    public boolean isPassthroughWindowEditing() {
        return ptWinEditing;
    }

    /** Pushes a persisted passthrough window geometry to the native renderer. Any thread. */
    public void setPassthroughWindow(boolean enabled, boolean hasRegion,
                                     float cx, float cy, float cz,
                                     float width, float depth, float boxHeight, float yawRad,
                                     int frameKind) {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                int seq = ptWinCmdSeq.incrementAndGet();
                nativeSetPassthroughWindow(nativeCtx, enabled, hasRegion, cx, cy, cz,
                        width, depth, boxHeight, yawRad, frameKind, seq);
            }
        }
    }

    /**
     * Toggles the passthrough window ON/OFF without sending stale Java coordinates (L3).
     * Turning OFF mid-edit commits the live native edited rect and emits a dirty callback.
     * Any thread.
     */
    public void setPassthroughWindowEnabled(boolean enabled) {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                int seq = ptWinCmdSeq.incrementAndGet();
                nativeSetPassthroughWindowEnabled(nativeCtx, enabled, seq);
            }
        }
    }

    /** Enters passthrough window placement/edit mode (glowing outline + corners). Any thread. */
    public void beginPassthroughWindowEdit() {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                int seq = ptWinCmdSeq.incrementAndGet();
                nativeSetPassthroughWindowEdit(nativeCtx, PT_WIN_EDIT_CMD_BEGIN, seq);
            }
        }
    }

    /** Commits current passthrough window placement and hides the glowing outline. Any thread. */
    public void commitPassthroughWindowEdit() {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                int seq = ptWinCmdSeq.incrementAndGet();
                nativeSetPassthroughWindowEdit(nativeCtx, PT_WIN_EDIT_CMD_COMMIT, seq);
            }
        }
    }

    /** Cancels in-progress passthrough window edits and restores pre-edit rect. Any thread. */
    public void cancelPassthroughWindowEdit() {
        synchronized (nativeLock) {
            if (nativeCtx != 0) {
                int seq = ptWinCmdSeq.incrementAndGet();
                nativeSetPassthroughWindowEdit(nativeCtx, PT_WIN_EDIT_CMD_CANCEL, seq);
            }
        }
    }

    // L3: Gate native passthrough-window echoes behind appliedSeq >= sentSeq so
    // Java never adopts or persists a stale pre-command enabled state while a
    // toggle/edit command is still in flight.
    static boolean isPtWinNativeCaughtUp(int appliedSeq, int sentSeq) {
        return appliedSeq >= sentSeq;
    }

    // L4: Back off the picker rebuild thread on failure — remember the failed
    // (on, editing) pair and never retry every frame while target state matches.
    static boolean shouldSchedulePickerGridRebuild(
            boolean drawing, boolean wantOn, boolean wantEditing,
            boolean drawnOn, boolean drawnEditing,
            boolean failed, boolean failedOn, boolean failedEditing) {
        if (drawing) {
            return false;
        }
        if (wantOn == drawnOn && wantEditing == drawnEditing) {
            return false;
        }
        if (failed && wantOn == failedOn && wantEditing == failedEditing) {
            return false;
        }
        return true;
    }

    // L5/L4: Builds the Moonlight picker bitmap on a lightweight daemon thread so
    // toggling or editing the passthrough window never stalls the render thread,
    // and records failed (on, editing) pairs to back off on failure.
    private void schedulePickerGridRebuild(final boolean reqOn, final boolean reqEditing) {
        final XrPanels artPanels = panels;
        if (artPanels == null || stopping) {
            return;
        }
        pickerPtWinDrawing = true;
        Thread draw = new Thread("xr-picker-grid") {
            @Override
            public void run() {
                ByteBuffer pixels = null;
                try {
                    if (!stopping) {
                        pixels = artPanels.buildPickerGridInto(null, reqOn, reqEditing);
                    }
                } catch (RuntimeException | OutOfMemoryError e) {
                    LimeLog.warning("picker grid rebuild failed: " + e.getMessage());
                } finally {
                    pendingPickerGrid.set(new PickerGridDrawing(reqOn, reqEditing, pixels));
                }
            }
        };
        draw.setDaemon(true);
        try {
            draw.start();
        } catch (RuntimeException | OutOfMemoryError e) {
            pickerPtWinDrawing = false;
            pickerPtWinFailed = true;
            pickerPtWinFailedOn = reqOn;
            pickerPtWinFailedEditing = reqEditing;
            LimeLog.warning("picker grid thread start failed: " + e.getMessage());
        }
    }

    // Render thread (sole owner of ptWin* state): drains completed off-thread picker
    // builds with failure backoff (L4/L5), waits until native catches up to ptWinCmdSeq
    // before adopting or persisting any enabled/rect state (L3), persists Moonlight
    // updates in STAGE/LOCAL frame only after native applies them, and notifies palette
    // activities.
    private void handlePassthroughWindowInput() {
        if (!alphaBlendSupported) {
            return;
        }
        if (sessionKind == SESSION_KIND_MOONLIGHT) {
            PickerGridDrawing ready = pendingPickerGrid.getAndSet(null);
            if (ready != null) {
                pickerPtWinDrawing = false;
                if (ready.pixels != null && nativeCtx != 0) {
                    nativeUploadPicker(nativeCtx, ready.pixels, null, ENV_CELL_COUNT);
                    pickerPtWinDrawnOn = ready.on;
                    pickerPtWinDrawnEditing = ready.editing;
                    pickerPtWinFailed = false;
                } else {
                    pickerPtWinFailed = true;
                    pickerPtWinFailedOn = ready.on;
                    pickerPtWinFailedEditing = ready.editing;
                }
            }
        }

        int appliedSeq = (int)inputState[IN_PT_WIN_APPLIED_SEQ];
        int sentSeq = ptWinCmdSeq.get();
        boolean nativeCaughtUp = isPtWinNativeCaughtUp(appliedSeq, sentSeq);

        boolean enabled = inputState[IN_PT_WIN_ENABLED] != 0.0f;
        boolean hasRegion = inputState[IN_PT_WIN_HAS_REGION] != 0.0f;
        boolean editing = inputState[IN_PT_WIN_EDITING] != 0.0f;
        boolean dirty = inputState[IN_PT_WIN_DIRTY] != 0.0f;
        boolean commitToast = inputState[IN_PT_WIN_COMMIT_TOAST] != 0.0f;
        int pickerAct = (int)inputState[IN_PT_WIN_PICKER_ACTION];
        float cx = inputState[IN_PT_WIN_CX];
        float cy = inputState[IN_PT_WIN_CY];
        float cz = inputState[IN_PT_WIN_CZ];
        float w = inputState[IN_PT_WIN_W];
        float d = inputState[IN_PT_WIN_D];
        float h = inputState[IN_PT_WIN_H];
        float yaw = inputState[IN_PT_WIN_YAW];
        int frameKind = ((int)inputState[IN_PT_WIN_FRAME] == PT_WIN_FRAME_STAGE)
                ? PT_WIN_FRAME_STAGE : PT_WIN_FRAME_LOCAL;

        // L3: Latch one-shot pulses while a command is in flight and wait for
        // appliedSeq >= sentSeq so we never adopt or persist an unapplied enabled
        // value or a stale pre-toggle snapshot.
        if (dirty) {
            ptWinPendingDirty = true;
        }
        if (commitToast) {
            ptWinPendingCommitToast = true;
        }
        if (pickerAct != PT_WIN_PICKER_ACT_NONE) {
            ptWinPendingPickerAct = pickerAct;
        }
        if (!nativeCaughtUp) {
            return;
        }

        boolean effectiveDirty = ptWinPendingDirty;
        boolean effectiveCommitToast = ptWinPendingCommitToast;
        int effectivePickerAct = ptWinPendingPickerAct;
        ptWinPendingDirty = false;
        ptWinPendingCommitToast = false;
        ptWinPendingPickerAct = PT_WIN_PICKER_ACT_NONE;

        boolean stateChanged = (enabled != ptWinEnabled) || (hasRegion != ptWinHasRegion)
                || (editing != ptWinEditing) || (frameKind != ptWinFrameKind);
        ptWinEnabled = enabled;
        ptWinHasRegion = hasRegion;
        ptWinEditing = editing;
        ptWinFrameKind = frameKind;
        if (hasRegion) {
            ptWinCx = cx;
            ptWinCy = cy;
            ptWinCz = cz;
            ptWinW = w;
            ptWinD = d;
            ptWinH = h;
            ptWinYaw = yaw;
        }

        if (sessionKind == SESSION_KIND_MOONLIGHT) {
            if (effectiveDirty && prefsContext != null) {
                String frameStr = (ptWinFrameKind == PT_WIN_FRAME_STAGE)
                        ? com.limelight.local.PassthroughWindowConfig.FRAME_STAGE
                        : com.limelight.local.PassthroughWindowConfig.FRAME_LOCAL;
                com.limelight.local.PassthroughWindowStore.saveToPrefs(
                        PreferenceManager.getDefaultSharedPreferences(prefsContext),
                        SESSION_KIND_MOONLIGHT,
                        new com.limelight.local.PassthroughWindowConfig(
                                ptWinEnabled, ptWinHasRegion,
                                ptWinCx, ptWinCy, ptWinCz, ptWinW, ptWinD, ptWinH, ptWinYaw,
                                frameStr));
            }
            if (effectiveCommitToast && prefsContext != null) {
                showNotice(prefsContext.getString(R.string.vr_palette_pt_window_committed_toast), null);
            }
            // Dispatch any picker footer click AFTER handling the caught-up state;
            // persistence waits until native applies the queued command and echoes
            // appliedSeq >= sentSeq + dirty=true (L3, also respecting L1 temp-local).
            if (effectivePickerAct == PT_WIN_PICKER_ACT_TOGGLE) {
                boolean nextOn = !ptWinEnabled;
                if (nextOn && !ptWinHasRegion) {
                    if (prefsContext != null) {
                        showNotice(prefsContext.getString(R.string.vr_palette_pt_window_first_toast), null);
                    }
                    beginPassthroughWindowEdit();
                } else {
                    setPassthroughWindowEnabled(nextOn);
                }
            } else if (effectivePickerAct == PT_WIN_PICKER_ACT_EDIT) {
                if (ptWinEditing) {
                    commitPassthroughWindowEdit();
                } else {
                    if (prefsContext != null) {
                        int msgId = !ptWinHasRegion
                                ? R.string.vr_palette_pt_window_first_toast
                                : R.string.vr_palette_pt_window_edit_toast;
                        showNotice(prefsContext.getString(msgId), null);
                    }
                    beginPassthroughWindowEdit();
                }
            }
            if (panels != null && nativeCtx != 0
                    && shouldSchedulePickerGridRebuild(
                            pickerPtWinDrawing, ptWinEnabled, ptWinEditing,
                            pickerPtWinDrawnOn, pickerPtWinDrawnEditing,
                            pickerPtWinFailed, pickerPtWinFailedOn, pickerPtWinFailedEditing)) {
                schedulePickerGridRebuild(ptWinEnabled, ptWinEditing);
            }
        }

        InputListener listener = inputListener;
        if (listener != null && (effectiveDirty || effectiveCommitToast || stateChanged)) {
            listener.onVrPassthroughWindowChanged(ptWinEnabled, ptWinHasRegion, ptWinEditing,
                    ptWinCx, ptWinCy, ptWinCz, ptWinW, ptWinD, ptWinH, ptWinYaw,
                    ptWinFrameKind, effectiveDirty, effectiveCommitToast);
        }
    }

    // The session leaving after its first focus and coming back, told to the
    // activity once each way. Frame loop only.
    private void trackPresence() {
        int presence = nativeGetPresence(nativeCtx);
        SessionListener listener = sessionListener;
        if (presence == PRESENCE_AWAY && !sessionAway) {
            sessionAway = true;
            LimeLog.info("VR session stopped after its first focus");
            if (listener != null) {
                listener.onVrSessionAway();
            }
        }
        else if (presence == PRESENCE_FOCUSED && sessionAway) {
            sessionAway = false;
            LimeLog.info("VR session focused again");
            if (listener != null) {
                listener.onVrSessionBack();
            }
        }
    }

    // The pad plugged in, its state each time it changes, and the pad taken
    // out, in that order, and only on a change, since the native side fills
    // the slots every frame
    private void dispatchPad() {
        boolean plugged = inputState[IN_PAD] != 0.0f;
        if (plugged && !padPlugged) {
            padPlugged = true;
            inputListener.onVrGamepadPlugged(true);
            // Nothing sent yet, so the first state always goes
            Arrays.fill(padSent, Integer.MIN_VALUE);
        }
        if (!plugged) {
            unplugPad();
            return;
        }
        boolean changed = false;
        for (int i = 0; i < padSent.length; i++) {
            int value = (int)inputState[IN_PAD_BUTTONS + i];
            if (value != padSent[i]) {
                padSent[i] = value;
                changed = true;
            }
        }
        if (changed) {
            inputListener.onVrGamepadState(padSent[0], padSent[1], padSent[2], padSent[3],
                    padSent[4], padSent[5], padSent[6]);
        }
    }

    // The pad out, if it was in. Frame loop only.
    private void unplugPad() {
        if (padPlugged) {
            padPlugged = false;
            if (inputListener != null) {
                inputListener.onVrGamepadPlugged(false);
            }
        }
    }

    // The report sheet coming up, a field taking the keys and Send, then the
    // sheet drawn again when what it shows has changed, and Send's readiness
    // handed down when it has. Cancel needs nothing: the next opening starts
    // the note afresh.
    private void updateReport() {
        int event = (int)inputState[IN_REPORT];
        int zone = (int)inputState[IN_REPORT_ZONE];
        if (event == REPORT_OPENED) {
            reportOpening++;
            reportForm.open(prefsContext != null ? PreferenceManager
                    .getDefaultSharedPreferences(prefsContext).getString(BugReport.EMAIL_PREF, "")
                    : "");
            reportDrawn = null;
            // Each opening starts with Send held on the native side
            reportSendHanded = false;
        }
        else if (event == REPORT_ZONE_NOTE || event == REPORT_ZONE_EMAIL) {
            reportForm.focus(event);
        }
        else if (event == REPORT_ZONE_SEND) {
            sendReport();
        }

        ReportDrawing drawn = pendingReport.getAndSet(null);
        if (drawn != null) {
            reportDrawing = false;
            if (drawn.opening == reportOpening && zone >= 0 && drawn.pixels != null) {
                nativeUploadReport(nativeCtx, drawn.pixels);
                reportDrawn = drawn.key;
                LimeLog.info("Report sheet drawn in " + drawn.ms + " ms, off the frame loop");
            }
            else if (drawn.opening == reportOpening && drawn.pixels == null) {
                // A drawing that failed is not tried again for the same content,
                // or every frame would start another thread that fails the same way
                reportDrawn = drawn.key;
            }
        }
        if (zone < 0) {
            return;
        }

        boolean ready = reportForm.canSend();
        if (ready != reportSendHanded) {
            nativeSetReportSend(nativeCtx, ready);
            reportSendHanded = ready;
        }
        final int opening = reportOpening;
        final String note = reportForm.note();
        final String address = reportForm.address();
        final int focus = reportForm.focus();
        final boolean wrong = reportForm.addressWrong();
        final String key = opening + "|" + focus + "|" + zone + "|" + ready + "|" + wrong + "|"
                + note + "\u0000" + address;
        if (reportDrawing || key.equals(reportDrawn) || prefsContext == null) {
            return;
        }
        reportDrawing = true;
        final int hover = zone;
        final boolean sendable = ready;
        final Context context = prefsContext;
        Thread draw = new Thread() {
            @Override
            public void run() {
                // Anything else it throws fails this drawing alone: no sheet,
                // and the frame loop free to ask for the next one
                runLoader(REPORT_DRAWER, this::drawReport, () -> {
                    if (!stopping) {
                        pendingReport.set(new ReportDrawing(opening, key, null, "-"));
                    }
                });
            }

            private void drawReport() {
                if (stopping) {
                    return;
                }
                long start = System.nanoTime();
                ByteBuffer pixels = null;
                try {
                    synchronized (reportLock) {
                        if (stopping) {
                            return;
                        }
                        XrPanels.ReportSheet art = reportArt;
                        if (art == null) {
                            art = new XrPanels.ReportSheet(context);
                            reportArt = art;
                        }
                        pixels = art.draw(note, address, focus, hover, sendable, wrong);
                    }
                } catch (RuntimeException | OutOfMemoryError e) {
                    LimeLog.warning("Report sheet failed to draw: " + e);
                }
                if (!stopping) {
                    pendingReport.set(new ReportDrawing(opening, key, pixels,
                            msPer(System.nanoTime() - start, 1)));
                    if (stopping) {
                        pendingReport.set(null);
                    }
                }
            }
        };
        draw.setName(REPORT_DRAWER);
        draw.start();
    }

    // A drawing of the report sheet, waiting to go up
    private static final class ReportDrawing {
        final int opening;
        final String key;
        final ByteBuffer pixels;
        final String ms;

        ReportDrawing(int opening, String key, ByteBuffer pixels, String ms) {
            this.opening = opening;
            this.key = key;
            this.pixels = pixels;
            this.ms = ms;
        }
    }

    // Send was pressed with a note that will do: the address is remembered
    // for next time, and the report is put together and posted on a thread of
    // its own while the stream carries on, saved only where it could not go.
    // The toast says how it went, and where it was saved.
    private void sendReport() {
        final Context context = prefsContext;
        final String note = reportForm.note();
        final String address = reportForm.address().trim();
        if (context == null || !BugReport.canSend(note, address)) {
            return;
        }
        PreferenceManager.getDefaultSharedPreferences(context).edit()
                .putString(BugReport.EMAIL_PREF, address).apply();
        final String session = "environment " + environmentName(environmentChoice)
                + ", 3d " + (stereoLive ? "on" : "off")
                + ", display " + Math.round(nativeGetDisplayRate(nativeCtx)) + " Hz";
        FileLog.event("report from the session: " + note.length() + " characters, "
                + (address.isEmpty() ? "no address" : "an address") + ", "
                + (BugReport.collectorConfigured() ? "sending" : "no collector, saving"));
        if (BugReport.collectorConfigured()) {
            showNotice(context.getString(R.string.bug_report_sending), null);
        }
        Thread send = new Thread() {
            @Override
            public void run() {
                // A throw fails this report alone, and says so the way a
                // report that could not be written does
                runLoader(REPORT_SENDER, this::sendIt, () -> showNotice(
                        context.getString(R.string.vr_report_not_written), null));
            }

            private void sendIt() {
                BugReport.Outcome outcome = BugReport.send(context, note, address, session);
                FileLog.event("report " + outcome.result.name().toLowerCase(Locale.ROOT)
                        + (outcome.path != null ? " at " + outcome.path : "")
                        + (outcome.detail != null ? ": " + outcome.detail : ""));
                // The reason on the first line, the path it was saved at under it
                String where = BugReport.shortPath(outcome.path);
                switch (outcome.result) {
                    case SENT:
                        showNotice(context.getString(R.string.bug_report_sent), null);
                        break;
                    case NOT_SENT:
                        showNotice(context.getString(R.string.bug_report_not_sent_at), where, true);
                        break;
                    case BUSY:
                        showNotice(context.getString(R.string.bug_report_busy_at), where, true);
                        break;
                    case NO_COLLECTOR:
                        showNotice(context.getString(R.string.bug_report_no_collector_at), where,
                                true);
                        break;
                    default:
                        showNotice(context.getString(R.string.vr_report_not_written),
                                outcome.detail);
                        break;
                }
            }
        };
        send.setName(REPORT_SENDER);
        send.start();
    }

    // The environment showing, as the report's session line names it
    private static String environmentName(int cell) {
        switch (cell) {
            case ENV_CELL_PASSTHROUGH: return "passthrough";
            case ENV_CELL_VOID: return "void";
            case ENV_CELL_HOME_THEATER: return "home theater";
            case ENV_CELL_GRAND_CINEMA: return "grand cinema";
            case ENV_CELL_SYNTHWAVE: return "synthwave";
            default: return "cell " + cell;
        }
    }

    // Redraws the values beside the Room or Picture tab's tracks when the
    // frame says one has moved, and hands the strip straight up, since this is
    // the thread with the GL context. The native side only shows a strip drawn
    // from the values in force, so a stale one never reaches the panel.
    private void updateCogReadout() {
        if (inputState[IN_READOUT] < 0.0f || cogReadout == null) {
            return;
        }
        boolean changed = false;
        for (int i = 0; i < READOUT_VALUES; i++) {
            readoutWanted[i] = (int)inputState[IN_READOUT + i];
            changed |= readoutWanted[i] != readoutDrawn[i];
        }
        if (!changed) {
            return;
        }
        nativeUploadCogReadout(nativeCtx, cogReadout.draw(readoutWanted), readoutWanted);
        System.arraycopy(readoutWanted, 0, readoutDrawn, 0, READOUT_VALUES);
    }

    // Redraws the display tab's marks when the frame says one has moved, and
    // hands the strip straight up, since this is the thread with the GL context
    private void updateCogMarks() {
        if (inputState[IN_MARKS] < 0.0f || cogMarks == null) {
            return;
        }
        boolean changed = false;
        for (int i = 0; i < MARK_VALUES; i++) {
            marksWanted[i] = (int)inputState[IN_MARKS + i];
            changed |= marksWanted[i] != marksDrawn[i];
        }
        if (changed) {
            nativeUploadCogMarks(nativeCtx, cogMarks.draw(marksWanted));
            System.arraycopy(marksWanted, 0, marksDrawn, 0, MARK_VALUES);
        }
    }

    // Draws the keyboard sheet showing again when the modifiers lit on the
    // keyboard are not the ones it was drawn with. A sheet took up to 44 ms to
    // draw on a Quest 2 while the code was cold, a few frames, so it is drawn
    // on a thread of its own and goes up from here, the thread with the GL
    // context, once it is done. A press changes them, so this is once a press
    // at most.
    private void updateKeyboardSheet() {
        KbSheet drawn = pendingKbSheet.getAndSet(null);
        if (drawn != null) {
            nativeUploadKeyboardSheet(nativeCtx, drawn.state, drawn.pixels);
            kbSheetMods[drawn.state] = drawn.mods;
            kbSheetDrawing = false;
            LimeLog.info("Keyboard sheet " + drawn.state + " drawn with modifiers " + drawn.mods
                    + " in " + drawn.ms + " ms, off the frame loop");
        }
        final int sheet = (int)inputState[IN_KB_SHEET];
        final XrPanels art = panels;
        if (!kbArtUp || kbSheetDrawing || art == null || sheet < 0 || sheet >= KB_STATE_COUNT) {
            return;
        }
        final int mods = (int)inputState[IN_KB_MODS];
        if (mods == kbSheetMods[sheet]) {
            return;
        }
        kbSheetDrawing = true;
        Thread draw = new Thread() {
            @Override
            public void run() {
                // Anything else it throws fails this sheet alone, which stays
                // as it was, the same as a drawing that failed below
                runLoader(KEYBOARD_DRAWER, this::drawSheet, () -> {
                    if (!stopping) {
                        pendingKbSheet.set(new KbSheet(sheet, mods, null, "-"));
                    }
                });
            }

            private void drawSheet() {
                if (stopping) {
                    return;
                }
                long start = System.nanoTime();
                ByteBuffer pixels = null;
                try {
                    pixels = art.buildKeyboardSheet(sheet, mods);
                } catch (RuntimeException | OutOfMemoryError e) {
                    // The sheet stays as it was rather than the keyboard
                    // waiting on a drawing that will never come
                    LimeLog.warning("Keyboard sheet " + sheet + " failed to draw: " + e);
                }
                if (!stopping) {
                    pendingKbSheet.set(new KbSheet(sheet, mods, pixels,
                            msPer(System.nanoTime() - start, 1)));
                    if (stopping) {
                        pendingKbSheet.set(null);
                    }
                }
            }
        };
        draw.setName(KEYBOARD_DRAWER);
        draw.start();
    }

    // A keyboard sheet drawn off the frame loop, waiting to go up
    private static final class KbSheet {
        final int state;
        final int mods;
        final ByteBuffer pixels;
        final String ms;

        KbSheet(int state, int mods, ByteBuffer pixels, String ms) {
            this.state = state;
            this.mods = mods;
            this.pixels = pixels;
            this.ms = ms;
        }
    }

    // Keeps the clock line over the settings panel up to the minute while the
    // panel is up, and draws it as it comes up if the minute moved while it
    // was down
    private void updateCogClock() {
        XrClock now = clock;
        if (inputState[IN_COG_OPEN] == 0.0f || now == null || cogClock == null) {
            return;
        }
        String line = now.line(System.currentTimeMillis());
        if (!line.equals(cogClockDrawn)) {
            nativeUploadCogClock(nativeCtx, cogClock.draw(line));
            cogClockDrawn = line;
        }
    }

    // Keeps the click's track fed every frame and ticks for a press, while the
    // setting is on. Switched on part way, the track is built off the frame
    // loop and used from the frame it is ready.
    private void updateClickSound(PreferenceConfiguration prefs) {
        XrClickSound click = clickSound;
        if (click == null) {
            if (!prefs.vrClickSound) {
                return;
            }
            synchronized (clickLock) {
                if (clickSoundStarting) {
                    return;
                }
                clickSoundStarting = true;
            }
            Thread starter = new Thread() {
                @Override
                public void run() {
                    // A throw leaves the session without the click; it is not
                    // tried again, since clickSoundStarting stays set
                    runLoader(CLICK_STARTER, XrRenderer.this::startClickSound, null);
                }
            };
            starter.setName(CLICK_STARTER);
            starter.start();
            return;
        }
        click.feed();
        if (inputState[IN_CLICK] != 0.0f && prefs.vrClickSound) {
            click.click();
        }
    }

    // Off the frame loop, once: the track talks to the audio system as it is
    // built. A session already over by the time it is ready lets it go.
    private void startClickSound() {
        // The track's non blocking write arrived in M
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.M) {
            return;
        }
        XrClickSound click = XrClickSound.start();
        if (click == null) {
            return;
        }
        synchronized (clickLock) {
            if (!clickSessionOver) {
                clickSound = click;
                return;
            }
        }
        click.release();
    }

    // Render thread: clears Java-side "last uploaded" caches for any lazy swapchains
    // reclaimed during a stereo video swapchain retry so they re-upload on next show.
    private void handleReclaimedSwapchains() {
        if (nativeCtx == 0) {
            return;
        }
        int reclaimed = nativeTakeReclaimedSwapchains(nativeCtx);
        if (reclaimed == 0) {
            return;
        }
        if ((reclaimed & RECLAIM_SWAPCHAIN_STICK_BADGE) != 0 && stickBadgeRenderer != null) {
            stickBadgeRenderer.resetCache();
        }
        if ((reclaimed & RECLAIM_SWAPCHAIN_SUBTITLE) != 0) {
            InputListener listener = inputListener;
            if (listener != null) {
                listener.onVrSubtitleSwapchainReclaimed();
            }
        }
        if ((reclaimed & RECLAIM_SWAPCHAIN_OVERLAY) != 0
                && prefConfig != null && prefConfig.enablePerfOverlay) {
            republishOverlayForShow();
        }
    }

    // G1: Draws & uploads the 256x256 controller stick badge in palette sessions
    // and only when quantized stick deflection or limit mask changes (zero render-thread allocs).
    private void updateStickBadge() {
        if (!hasPalette() || stickBadgeRenderer == null
                || inputState[IN_STICK_BADGE_VISIBLE] == 0.0f) {
            return;
        }
        ByteBuffer sheet = stickBadgeRenderer.drawIfChanged(
                inputState[IN_STICK_BADGE_STICK_X],
                inputState[IN_STICK_BADGE_STICK_Y],
                (int)inputState[IN_STICK_BADGE_LIMITS]);
        if (sheet != null) {
            nativeUploadStickBadge(nativeCtx, sheet);
        }
    }

    // Queues the notices raised on this side since the last frame, then draws
    // whichever notice the frame says has just gone up and hands it straight
    // up, since this is the thread with the GL context
    private void updateToast() {
        NoticeWords notice;
        while ((notice = pendingNotices.poll()) != null) {
            int slot = noticeSlot;
            noticeSlot = (noticeSlot + 1) % TOAST_TEXT_SLOTS;
            noticeTexts[slot] = notice;
            nativePushNotice(nativeCtx, TOAST_TEXT, slot);
        }
        if (hasPalette() && inputState[IN_ADJUST_ACTIVE] != 0.0f
                && toast != null && prefsContext != null) {
            int axis = (int)inputState[IN_ADJUST_AXIS];
            int fovTenths = (int)inputState[IN_ADJUST_FOV_TENTHS];
            int distCm = (int)inputState[IN_ADJUST_DIST_CM];
            int inches = (int)inputState[IN_ADJUST_INCHES];
            int preset = (int)inputState[IN_ADJUST_PRESET];
            if (screenReadoutCache.update(axis, fovTenths, distCm, inches, preset,
                    screenPresetLabels, screenInchUnit)) {
                boolean isDist = axis == ADJUST_AXIS_DIST;
                float[] ticks = isDist
                        ? ScreenReadout.DIST_TICK_POSITIONS
                        : ScreenReadout.SIZE_TICK_POSITIONS;
                String[] tickLabels = isDist
                        ? ScreenReadout.DIST_TICK_LABELS
                        : ScreenReadout.SIZE_TICK_LABELS;
                nativeUploadToast(nativeCtx,
                        toast.drawScreenReadout(screenReadoutCache.getText(),
                                screenReadoutCache.getQuantizedProgress(), ticks, tickLabels),
                        TOAST_SCREEN_READOUT, 0);
            }
            return;
        }
        screenReadoutCache.reset();
        if (localMedia && inputState[IN_DMZONE_ACTIVE] != 0.0f
                && toast != null && prefsContext != null) {
            int axis = (int)inputState[IN_DMZONE_AXIS];
            if (axis == DMZONE_AXIS_SURROUND_POS || axis == DMZONE_AXIS_SURROUND_DIST) {
                int elevTenths = (int)inputState[IN_DMZONE_SURROUND_ELEV_TENTHS];
                int radiusCm = (int)inputState[IN_DMZONE_SURROUND_RADIUS_CM];
                ScreenReadout.DanmakuZoneReadoutBar bar = ScreenReadout.computeSurroundReadoutBar(
                        axis, elevTenths, radiusCm);
                int elevDisp = Math.round(elevTenths / 10.0f);
                int distDispTenths = Math.round(radiusCm / 10.0f);
                int bucket = ScreenReadout.quantizeProgressBucket(bar.progress);
                String key = "S|" + axis + "|" + elevDisp + "|" + distDispTenths + "|" + bucket;
                if (!key.equals(lastDmZoneReadoutKey)) {
                    lastDmZoneReadoutKey = key;
                    String readoutText = ScreenReadout.formatSurroundReadout(
                            prefsContext, axis, elevTenths, radiusCm);
                    nativeUploadToast(nativeCtx,
                            toast.drawScreenReadout(readoutText,
                                    ScreenReadout.quantizedProgress(bucket), bar.ticks, bar.tickLabels),
                            TOAST_DMZONE_READOUT, 0);
                }
                return;
            }
            int ovhTenths = (int)inputState[IN_DMZONE_EFF_OVERHANG_TENTHS];
            int gapTenths = (int)inputState[IN_DMZONE_EFF_GAP_TENTHS];
            int rows = (int)inputState[IN_DMZONE_EFF_ROWS];
            int effPos = (int)inputState[IN_DMZONE_EFFECTIVE_POS];
            int clampMask = (int)inputState[IN_DMZONE_CLAMP_MASK];
            int effWTenths = (int)inputState[IN_DMZONE_EFF_WIDTH_TENTHS];
            int minWTenths = (int)inputState[IN_DMZONE_MIN_WIDTH_TENTHS];
            int maxWTenths = (int)inputState[IN_DMZONE_MAX_WIDTH_TENTHS];
            float fallbackFov = prefConfig != null ? ScreenReadout.fovDegFromFlatWidth(
                    prefConfig.vrLocalScreenSizeCm / 100.0f, prefConfig.vrLocalDistanceCm / 100.0f) : 50.0f;
            // S5: Use drawn width and effective min/max exported directly from native lastLayout.
            float effW = effWTenths > 0 ? (effWTenths / 10.0f) : (fallbackFov + 2.0f * (ovhTenths / 10.0f));
            float minW = minWTenths > 0 ? (minWTenths / 10.0f) : (fallbackFov + 8.0f);
            float maxW = maxWTenths > 0 ? (maxWTenths / 10.0f) : Math.min(100.0f, fallbackFov + 50.0f);
            float screenFov = effW - 2.0f * (ovhTenths / 10.0f);
            if (screenFov < ScreenReadout.FOV_MIN_DEG) {
                screenFov = fallbackFov;
            }
            int curArea = lastDanmakuArea;
            ScreenReadout.DanmakuZoneReadoutBar bar = ScreenReadout.computeDanmakuZoneReadoutBar(
                    axis, effW, minW, maxW, screenFov, gapTenths, rows, effPos);
            int totalW = bar.displayWidthDeg;
            String key = axis + "|" + totalW + "|" + minWTenths + "|" + maxWTenths + "|"
                    + gapTenths + "|" + rows + "|" + effPos + "|" + clampMask + "|" + curArea;
            if (!key.equals(lastDmZoneReadoutKey)) {
                lastDmZoneReadoutKey = key;
                String readoutText = formatDanmakuZoneReadout(
                        prefsContext, axis, totalW, gapTenths, rows, effPos, curArea, clampMask);
                nativeUploadToast(nativeCtx,
                        toast.drawScreenReadout(readoutText, bar.progress, bar.ticks, bar.tickLabels),
                        TOAST_DMZONE_READOUT, 0);
            }
            return;
        }
        lastDmZoneReadoutKey = null;
        int kind = (int)inputState[IN_TOAST];
        if (kind < 0 || toast == null || prefsContext == null) {
            return;
        }
        int arg = (int)inputState[IN_TOAST_ARG];
        String text;
        String more = null;
        boolean path = false;
        switch (kind) {
            case TOAST_RATE:
                text = prefsContext.getString(R.string.vr_toast_rate, arg);
                break;
            case TOAST_HANDS_LOCKED:
                text = prefsContext.getString(R.string.vr_toast_hands_locked);
                break;
            case TOAST_HANDS_UNLOCKED:
                text = prefsContext.getString(R.string.vr_toast_hands_unlocked);
                break;
            case TOAST_3D_OFF:
                text = prefsContext.getString(R.string.vr_toast_3d_off);
                break;
            case TOAST_3D_ON:
                text = prefsContext.getString(R.string.vr_toast_3d_on);
                break;
            case TOAST_HEAD_AIM_OFF:
                text = prefsContext.getString(R.string.vr_toast_head_aim_off);
                break;
            case TOAST_HEAD_AIM_ON:
                text = prefsContext.getString(R.string.vr_toast_head_aim_on);
                more = prefsContext.getString(R.string.vr_toast_head_aim_on_more);
                break;
            case TOAST_GAMEPAD_MODE:
                // With the way back, which is the shortcut chosen
                text = prefsContext.getString(R.string.vr_toast_gamepad_mode);
                more = prefsContext.getString(XrPanels.gamepadBackText(
                        prefConfig != null ? prefConfig.vrGamepadToggle : PAD_SHORTCUT_MENU_GRIP));
                break;
            case TOAST_POINTER_MODE:
                text = prefsContext.getString(R.string.vr_toast_pointer_mode);
                break;
            case TOAST_SCREEN_HINT:
                text = prefsContext.getString(R.string.vr_toast_screen_hint);
                break;
            case TOAST_EXIT_AGAIN:
                text = prefsContext.getString(R.string.vr_toast_exit_again);
                break;
            case TOAST_STEREO_FALLBACK_2D:
                text = prefsContext.getString(R.string.vr_toast_stereo_fallback_2d);
                break;
            case TOAST_TEXT: {
                NoticeWords words = arg >= 0 && arg < TOAST_TEXT_SLOTS ? noticeTexts[arg] : null;
                if (words == null) {
                    return;
                }
                text = words.text;
                more = words.more;
                path = words.path;
                nativeUploadToast(nativeCtx, toast.draw(text, more, path), kind, arg);
                Runnable cb = words.onShown;
                if (cb != null) {
                    words.onShown = null;
                    cb.run();
                }
                return;
            }
            default:
                return;
        }
        nativeUploadToast(nativeCtx, toast.draw(text, more, path), kind, arg);
    }

    /**
     * A row on one of the panel's tabs was pressed or let go of. The native
     * side has already applied it to the running session, this end only has
     * to make it stick and tell whatever else in the app cares. A room's own
     * values go under the id of the room they were set in, which roomCell
     * names.
     */
    private void applySetting(int setting, int value, int roomCell) {
        if (prefsContext == null) {
            return;
        }

        if (setting == SETTING_ROOM_BRIGHTNESS || setting == SETTING_ROOM_GLOW
                || setting == SETTING_ROOM_LIGHT_LEVEL || setting == SETTING_ROOM_SCREEN) {
            applyRoomSetting(setting, value, EnvironmentIds.idForCell(roomCell));
        }
        else if (setting == SETTING_SHARPEN) {
            String choice = value == 2 ? "quality" : (value == 1 ? "normal" : "off");
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putString(PreferenceConfiguration.VR_SHARPENING_PREF_STRING, choice)
                    .apply();
        }
        else if (setting == SETTING_SUPERSAMPLE) {
            String choice = value == 2 ? "quality" : (value == 1 ? "normal" : "off");
            if (prefConfig != null) {
                prefConfig.vrSupersampling = value;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putString(PreferenceConfiguration.VR_SUPERSAMPLING_PREF_STRING, choice)
                    .apply();
        }
        else if (setting == SETTING_STATS) {
            boolean on = value != 0;
            // The decoder reads this off the same configuration object every
            // time it is about to report, so stats stop or resume at the next
            // one second window with nothing to restart. Push the current text
            // immediately so the lazy overlay swapchain draws on this frame.
            if (prefConfig != null) {
                prefConfig.enablePerfOverlay = on;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putBoolean(PreferenceConfiguration.ENABLE_PERF_OVERLAY_STRING, on)
                    .apply();
            if (on) {
                republishOverlayForShow();
            }
        }
        else if (setting == SETTING_AMBILIGHT) {
            boolean on = value != 0;
            if (prefConfig != null) {
                prefConfig.vrAmbilight = on;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putBoolean(PreferenceConfiguration.VR_AMBILIGHT_PREF_STRING, on)
                    .apply();
        }
        else if (setting == SETTING_ROOM_LIGHT) {
            boolean on = value != 0;
            if (prefConfig != null) {
                prefConfig.vrRoomLight = on;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putBoolean(PreferenceConfiguration.VR_ROOM_LIGHT_PREF_STRING, on)
                    .apply();
        }
        else if (setting == SETTING_HEAD_LOCK) {
            boolean on = value != 0;
            // The frame loop reads this off the same configuration object every
            // frame and passes it down, so the screen follows the head, or
            // stops following it, on the next one. A room ignores it either
            // way, which is why the row stays live in one rather than greying.
            if (prefConfig != null) {
                prefConfig.vrHeadLocked = on;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putBoolean(PreferenceConfiguration.VR_HEAD_LOCKED_PREF_STRING, on)
                    .apply();
        }
        else if (setting == SETTING_POINTER_SLEEP) {
            boolean on = value != 0;
            if (prefConfig != null) {
                prefConfig.vrPointerSleep = on;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putBoolean(PreferenceConfiguration.VR_POINTER_SLEEP_PREF_STRING, on)
                    .apply();
            FileLog.event("pointer sleep " + (on ? "on" : "off") + " saved");
        }
        else if (setting == SETTING_CLICK_SOUND) {
            boolean on = value != 0;
            // The frame loop reads this off the same configuration object
            if (prefConfig != null) {
                prefConfig.vrClickSound = on;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putBoolean(PreferenceConfiguration.VR_CLICK_SOUND_PREF_STRING, on)
                    .apply();
            FileLog.event("click sound " + (on ? "on" : "off") + " saved");
        }
        else if (setting == SETTING_CONTROLLER_MODEL) {
            boolean on = value != 0;
            if (prefConfig != null) {
                prefConfig.vrControllerModel = on;
            }
            // The palette's 「手模式」 reads it on its next drain
            noteControllerModel(on);
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putBoolean(PreferenceConfiguration.VR_CONTROLLER_MODEL_PREF_STRING, on)
                    .apply();
            FileLog.event("controller model " + (on ? "on" : "off") + " saved");
        }
        else if (setting == SETTING_HEAD_AIM_SENSITIVITY) {
            // The native side already turns at it; this is for next time
            if (prefConfig != null) {
                prefConfig.vrHeadAimSensitivity = value;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putInt(PreferenceConfiguration.VR_HEAD_AIM_SENSITIVITY_PREF_STRING, value)
                    .apply();
            FileLog.event("head aim sensitivity " + value + " saved");
        }
        else if (setting == SETTING_HEAD_AIM_DEADZONE) {
            if (prefConfig != null) {
                prefConfig.vrHeadAimDeadZone = value;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putInt(PreferenceConfiguration.VR_HEAD_AIM_DEADZONE_PREF_STRING, value)
                    .apply();
            FileLog.event("head aim dead zone " + value + " saved");
        }
        else if (setting == SETTING_STREAM_RES) {
            com.limelight.local.stream.StreamSettingsMapper.applyVrStreamResolutionCell(
                    prefsContext, value);
            FileLog.event("stream resolution cell " + value + " saved for next connect");
        }
        else if (setting == SETTING_STREAM_BITRATE) {
            com.limelight.local.stream.StreamSettingsMapper.applyVrStreamBitrateCell(
                    prefsContext, value);
            FileLog.event("stream bitrate cell " + value + " saved for next connect");
        }
        else if (setting == SETTING_STREAM_MOUSE) {
            com.limelight.local.stream.StreamSettingsMapper.applyVrStreamMouseCell(
                    prefsContext, value);
            FileLog.event("stream mouse cell " + value + " saved for next connect");
        }
        else if (setting == SETTING_CURVATURE) {
            int pct = PreferenceConfiguration.clampCurvature(value);
            if (prefConfig != null) {
                prefConfig.vrCurvature = pct;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putInt(PreferenceConfiguration.VR_CURVATURE_PREF_STRING, pct)
                    .apply();
            FileLog.event("screen curvature " + pct + "% saved");
        }
        else if (setting == SETTING_AMBI_LEVEL) {
            if (prefConfig != null) {
                prefConfig.vrAmbilightLevel = value;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putInt(PreferenceConfiguration.VR_AMBILIGHT_LEVEL_PREF_STRING, value)
                    .apply();
        }
        else if (setting == SETTING_SEPARATION) {
            // The frame loop read its copy once and keeps passing that stale
            // one down, but the native panel value overrides it for the rest of
            // the session, so this write is only for next time
            if (prefConfig != null) {
                prefConfig.vrStereoSeparation = value;
            }
            SharedPreferences saved = PreferenceManager.getDefaultSharedPreferences(prefsContext);
            saved.edit().putInt(PreferenceConfiguration.VR_SEPARATION_PREF_STRING, value).apply();
            FileLog.event("separation " + value + " saved, the preference holds "
                    + saved.getInt(PreferenceConfiguration.VR_SEPARATION_PREF_STRING, -1)
                    + ", preset " + PreferenceConfiguration.presetLabel(value,
                            prefConfig != null ? prefConfig.vrDepthModel : null));
        }
        else if (setting == SETTING_CONVERGENCE) {
            if (prefConfig != null) {
                prefConfig.vrConvergence = value;
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putInt(PreferenceConfiguration.VR_CONVERGENCE_PREF_STRING, value)
                    .apply();
        }
        else if (setting == SETTING_RESET_3D) {
            // Both at once, since the reset button moved both, and back to
            // nothing stored rather than to numbers: nothing stored is the
            // running model's own pair, so a later change of model moves it
            // along with the model the way it would have had it never been
            // touched
            String model = prefConfig != null ? prefConfig.vrDepthModel : null;
            if (prefConfig != null) {
                prefConfig.vrStereoSeparation = PreferenceConfiguration.defaultSeparation(model);
                prefConfig.vrConvergence = PreferenceConfiguration.defaultConvergence(model);
            }
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .remove(PreferenceConfiguration.VR_SEPARATION_PREF_STRING)
                    .remove(PreferenceConfiguration.VR_CONVERGENCE_PREF_STRING)
                    .apply();
            FileLog.event("3d pair back to the model's own "
                    + PreferenceConfiguration.defaultPairLabel(model));
        }
        else if (pictureRow(setting) >= 0) {
            // The grade is already live on the native side, and this is the
            // same configuration object the session started from, so only the
            // preference has to be written
            int row = pictureRow(setting);
            int units = PreferenceConfiguration.clampPicture(row, value);
            if (prefConfig != null) {
                prefConfig.vrPicture[row] = units;
            }
            String key = PreferenceConfiguration.pictureKey(row);
            PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                    .putInt(key, units)
                    .apply();
            FileLog.event("picture setting " + key + " = " + units + " saved");
        }
        else if (setting == SETTING_RESET_PICTURE) {
            // Back to nothing stored, which reads as the picture as streamed,
            // and which the 2d seekbars show as their defaults
            SharedPreferences.Editor editor =
                    PreferenceManager.getDefaultSharedPreferences(prefsContext).edit();
            for (int row = 0; row < PICTURE_VALUES; row++) {
                if (prefConfig != null) {
                    prefConfig.vrPicture[row] = PreferenceConfiguration.pictureDefault(row);
                }
                editor.remove(PreferenceConfiguration.pictureKey(row));
            }
            editor.apply();
            FileLog.event("picture back to the picture as streamed");
        }
    }

    // Which picture row a setting id writes, or -1 for any other setting
    private static int pictureRow(int setting) {
        switch (setting) {
            case SETTING_PICTURE_BRIGHTNESS: return PICTURE_BRIGHTNESS;
            case SETTING_PICTURE_CONTRAST: return PICTURE_CONTRAST;
            case SETTING_PICTURE_GAMMA: return PICTURE_GAMMA;
            case SETTING_PICTURE_SATURATION: return PICTURE_SATURATION;
            default: return -1;
        }
    }

    // One room's own value, under that room's key, with a line in the log so
    // a report says what each room was left at
    private void applyRoomSetting(int setting, int value, int roomId) {
        if (!PreferenceConfiguration.isRoomEnvironment(roomId)) {
            return;
        }
        SharedPreferences.Editor editor =
                PreferenceManager.getDefaultSharedPreferences(prefsContext).edit();
        String key;
        if (setting == SETTING_ROOM_GLOW) {
            key = PreferenceConfiguration.roomGlowKey(roomId);
            editor.putBoolean(key, value != 0);
        }
        else {
            if (setting == SETTING_ROOM_BRIGHTNESS) {
                key = PreferenceConfiguration.roomBrightnessKey(roomId);
            }
            else if (setting == SETTING_ROOM_LIGHT_LEVEL) {
                key = PreferenceConfiguration.roomLightKey(roomId);
            }
            else {
                key = PreferenceConfiguration.roomScreenKey(roomId);
                value = PreferenceConfiguration.clampRoomScreen(roomId, value);
            }
            editor.putInt(key, value);
        }
        editor.apply();
        FileLog.event("room setting " + key + " = "
                + (setting == SETTING_ROOM_GLOW ? String.valueOf(value != 0) : value) + " saved");
    }

    /**
     * R8: Serializes a 10-float screen pose plus an explicit pitch flag token (11th field: 1/0)
     * so restore distinguishes deliberate savedPitch == 0 from legacy vertical poses.
     */
    static String formatSavedPose(float[] src, int offset, boolean hasExplicitPitch) {
        return ScreenReadout.formatSavedPose(src, offset, hasExplicitPitch);
    }

    /**
     * R8: Parses a serialized screen pose (legacy 9/10-field strings yield hasExplicitPitch = false;
     * 11-field strings decode the explicit pitch flag).
     */
    static boolean parseSavedPose(String saved, float[] outPose, boolean[] outHasExplicitPitch) {
        return ScreenReadout.parseSavedPose(saved, outPose, outHasExplicitPitch);
    }

    // Written once when a grab ends, so the screen is where it was left next
    // time. Cleared by the reset in settings.
    // R1: Local playback and PC streaming use separate pose keys so wide local poses never
    // contaminate PC streaming.
    private void saveScreenPose() {
        if (prefsContext == null) {
            return;
        }

        boolean hasExplicitPitch = hasPalette() && prefConfig != null && prefConfig.vrScreenFaceViewer
                && !EnvironmentIds.isRoomCell(environmentChoice);
        String encoded = ScreenReadout.formatSavedPose(inputState, IN_POSE, hasExplicitPitch,
                inputState, IN_POSE_FACE_REF, inputState, IN_POSE_NEAR);
        String key;
        if (localMedia) {
            key = PreferenceConfiguration.VR_LOCAL_SCREEN_POSE_PREF_STRING;
        } else if (isDreamaHost()) {
            key = PreferenceConfiguration.VR_DREAMA_HOST_SCREEN_POSE_PREF_STRING;
        } else {
            key = PreferenceConfiguration.VR_SCREEN_POSE_PREF_STRING;
        }

        android.content.SharedPreferences.Editor editor =
                PreferenceManager.getDefaultSharedPreferences(prefsContext).edit()
                        .putString(key, encoded);
        // The nominal width the screen has goes with it (a corner resize sets a new one); none
        // yet (0, before the stored one reached native) leaves the stored one
        float nominalW = inputState[IN_ADJUST_NOMINAL_W_MM] / 1000.0f;
        if (localMedia && nominalW > 0.0f) {
            com.limelight.local.stream.LocalScreenDims.putNominalWidthM(editor, nominalW);
            if (prefConfig != null) {
                prefConfig.vrLocalNominalWidthMm = Math.round(
                        ScreenReadout.keptNominalWidth(nominalW, 50.0f, 3.0f) * 1000.0f);
            }
        }
        editor.apply();
    }

    private void restoreScreenPose() {
        android.content.SharedPreferences prefs =
                PreferenceManager.getDefaultSharedPreferences(prefsContext);
        String saved;
        if (localMedia) {
            saved = prefs.getString(PreferenceConfiguration.VR_LOCAL_SCREEN_POSE_PREF_STRING, null);
            if (saved == null) {
                saved = prefs.getString(PreferenceConfiguration.VR_SCREEN_POSE_PREF_STRING, null);
            }
        } else if (isDreamaHost()) {
            saved = prefs.getString(PreferenceConfiguration.VR_DREAMA_HOST_SCREEN_POSE_PREF_STRING, null);
        } else {
            saved = prefs.getString(PreferenceConfiguration.VR_SCREEN_POSE_PREF_STRING, null);
        }
        if (saved == null) {
            return;
        }

        float[] pose = new float[POSE_VALUES];
        boolean[] hasExplicitPitch = new boolean[1];
        float[] faceRef = new float[FACE_REF_VALUES + 1];
        float[] near = new float[NEAR_VALUES + 1];
        if (!ScreenReadout.parseSavedPose(saved, pose, hasExplicitPitch, faceRef, near)) {
            return;
        }

        // Without a saved reference (a pose saved by an earlier build) native restores it
        // exactly as those builds did: re-aimed at the origin, the cog Tilt read against it.
        // Without the near-screen state (a pose saved before it was) the latch starts unseeded,
        // on the band's side
        nativeSetScreenPose(nativeCtx, pose, hasExplicitPitch[0],
                faceRef[FACE_REF_VALUES] != 0.0f
                        ? java.util.Arrays.copyOf(faceRef, FACE_REF_VALUES) : null,
                near[NEAR_VALUES] != 0.0f ? java.util.Arrays.copyOf(near, NEAR_VALUES) : null);
    }

    /**
     * Asks the GPU for a downscaled copy of the frame just latched, into a
     * free pair, and wakes the stage thread. Only this stays on the frame
     * loop, since it has to sample the video texture this context owns, and
     * it only queues work: the stage thread waits for the pixels itself, in
     * nativeFinishDepthCapture.
     */
    private void startDepthCapture() {
        int pair;
        synchronized (depthLock) {
            pair = pairs.forCapture();
            if (pair < 0) {
                skippedFrames++;
                return;
            }
        }

        // Still free as far as the lock knows, but only this thread hands out
        // free pairs, so it is this capture's until it is marked below
        pairCaptureNs[pair] = nativeCaptureDepthInput(nativeCtx, texMatrix, pair);
        pairFrameIndex[pair] = videoFrameIndex;
        pairFrameNs[pair] = System.nanoTime();
        pairFramePtsUs[pair] = latchedFramePtsUs;
        pairGated[pair] = false;

        synchronized (depthLock) {
            pairs.captured(pair);
            depthLock.notifyAll();
        }
    }

    /** Render thread: a gated frame that waits for its own depth. */
    private void queueGatedDepth(int slot, long seq, long ptsUs) {
        if (gatedCount == GATED_PENDING_MAX) {
            // Older than the ring holds by now: its slot is someone else's
            nativeAlignMarkDepthSkipped(nativeCtx, gatedSlot[0], gatedSeq[0]);
            removeGated(0);
        }
        gatedSlot[gatedCount] = slot;
        gatedSeq[gatedCount] = seq;
        gatedPtsUs[gatedCount] = ptsUs;
        gatedIngestNs[gatedCount] = System.nanoTime();
        gatedCount++;
    }

    private void removeGated(int i) {
        int tail = gatedCount - i - 1;
        if (tail > 0) {
            System.arraycopy(gatedSlot, i + 1, gatedSlot, i, tail);
            System.arraycopy(gatedSeq, i + 1, gatedSeq, i, tail);
            System.arraycopy(gatedPtsUs, i + 1, gatedPtsUs, i, tail);
            System.arraycopy(gatedIngestNs, i + 1, gatedIngestNs, i, tail);
        }
        gatedCount--;
    }

    /**
     * Render thread, every loop: each gated frame whose depth has come goes
     * to a pair (the depth source builds exactly that frame's map, and the
     * map lands in its ring slot); one whose depth will not come, or that has
     * waited well past the hold bound, is marked skipped so the ring stops
     * waiting for it. A depth that comes a little after its frame was shown
     * still lands in the slot, as the newest earlier depth for the next ones.
     */
    private void drainGatedDepth(boolean stereoOn) {
        if (gatedPendingClear) {
            // The ring was reset: these slots and sequence numbers are gone with it
            gatedPendingClear = false;
            gatedCount = 0;
        }
        if (gatedCount == 0) {
            return;
        }
        LiveDepthGate gate = liveDepthGate;
        boolean usable = LiveGatedFramePath.shouldDrainGated(
                gate != null, depthGatingOn, depthReady, stereoOn,
                nativeIsDepthAlignedActive(nativeCtx));
        long now = System.nanoTime();
        long giveUpNs = depthHoldBoundNs + GATED_LATE_GRACE_NS;
        int i = 0;
        while (i < gatedCount) {
            int state = usable ? gate.depthState(gatedPtsUs[i]) : LiveDepthGate.GONE;
            if (state == LiveDepthGate.PENDING && now - gatedIngestNs[i] <= giveUpNs) {
                i++;
                continue;
            }
            if (state == LiveDepthGate.READY) {
                if (!startGatedDepthCapture(gatedSlot[i], gatedSeq[i], gatedPtsUs[i])) {
                    // Both pairs busy: this one and the rest try again next loop
                    return;
                }
            } else if (state == LiveDepthGate.GONE) {
                // Will not come at all: not a sample of how late depths are
                nativeAlignMarkGatedDepthGone(nativeCtx, gatedSlot[i], gatedSeq[i]);
            } else {
                // Waited for well past the bound: late, counted as such
                nativeAlignMarkDepthSkipped(nativeCtx, gatedSlot[i], gatedSeq[i]);
            }
            removeGated(i);
        }
    }

    // How long past the hold bound a gated frame's depth is still taken (as
    // the newest earlier depth for the frames after it)
    private static final long GATED_LATE_GRACE_NS = 50_000_000L;

    /** Hands a free pair to a gated frame whose own depth is ready; false when none is free. */
    private boolean startGatedDepthCapture(int alignSlot, long alignSeq, long ptsUs) {
        int pair;
        synchronized (depthLock) {
            pair = pairs.forCapture();
            if (pair < 0) {
                return false;
            }
        }
        // The pixels are the frame latched now, not necessarily this one: the
        // gate's source builds the map from the depth that came with the frame
        pairCaptureNs[pair] = nativeCaptureDepthInputForSlot(
                nativeCtx, texMatrix, pair, alignSlot, alignSeq);
        pairFrameIndex[pair] = videoFrameIndex;
        pairFrameNs[pair] = System.nanoTime();
        pairFramePtsUs[pair] = ptsUs;
        pairGated[pair] = true;

        synchronized (depthLock) {
            pairs.captured(pair);
            depthLock.notifyAll();
        }
        return true;
    }

    /** Same as {@link #startDepthCapture()}, binding the output map to an aligned ring slot. */
    private void startDepthCaptureForSlot(int alignSlot, long alignSeq) {
        int pair;
        synchronized (depthLock) {
            pair = pairs.forCapture();
            if (pair < 0) {
                skippedFrames++;
                nativeAlignMarkDepthSkipped(nativeCtx, alignSlot, alignSeq);
                return;
            }
        }

        pairCaptureNs[pair] = nativeCaptureDepthInputForSlot(
                nativeCtx, texMatrix, pair, alignSlot, alignSeq);
        pairFrameIndex[pair] = videoFrameIndex;
        pairFrameNs[pair] = System.nanoTime();
        pairFramePtsUs[pair] = latchedFramePtsUs;
        pairGated[pair] = false;

        synchronized (depthLock) {
            pairs.captured(pair);
            depthLock.notifyAll();
        }
    }

    /**
     * Draws the stats into the overlay layer. Called about once a second from
     * whichever thread produced them, never from the frame loop, so the
     * bitmap work cannot stall frame submission.
     *
     * The renderer appends its own numbers, since decode and network stats
     * come from the decoder but warp, inference and depth age only exist here.
     */
    public void setOverlayText(String text) {
        if (stopping || nativeCtx == 0) {
            return;
        }
        lastOverlayText = text;
        // The previous one has not been picked up yet, so skip this update
        // rather than write a buffer the frame loop may be reading
        if (pendingOverlay.get() != null) {
            return;
        }
        renderOverlayText(text);
    }

    /**
     * Pushes the current stats overlay text immediately when the overlay is enabled
     * after lazy swapchain creation (or after swapchain reclaim), so Moonlight's
     * stats layer draws on the very first enabled frame.
     */
    private void republishOverlayForShow() {
        if (stopping || nativeCtx == 0 || pendingOverlay.get() != null) {
            return;
        }
        String text = lastOverlayText;
        renderOverlayText(text != null ? text : "");
    }

    private void renderOverlayText(String text) {
        synchronized (overlayLock) {
            if (stopping || overlayReleased || nativeCtx == 0) {
                return;
            }
            if (overlayBitmap == null) {
                overlayBitmap = Bitmap.createBitmap(OVERLAY_WIDTH, OVERLAY_HEIGHT,
                        Bitmap.Config.ARGB_8888);
                overlayCanvas = new Canvas(overlayBitmap);
                overlayPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
                overlayPaint.setTypeface(Typeface.MONOSPACE);
                overlayPaint.setTextSize(OVERLAY_TEXT_SIZE);
                overlayPaint.setColor(Color.WHITE);
                overlayBuffers = new ByteBuffer[2];
                for (int i = 0; i < overlayBuffers.length; i++) {
                    overlayBuffers[i] = ByteBuffer.allocateDirect(OVERLAY_WIDTH * OVERLAY_HEIGHT * 4);
                    overlayBuffers[i].order(ByteOrder.nativeOrder());
                }
            }

            // Dark backing so the text stays readable over any content
            overlayCanvas.drawColor(0xB0000000, PorterDuff.Mode.SRC);
            // Texture rows run bottom up, so draw mirrored and let the upload put
            // it back the right way round
            overlayCanvas.save();
            overlayCanvas.translate(0.0f, OVERLAY_HEIGHT);
            overlayCanvas.scale(1.0f, -1.0f);
            float y = OVERLAY_LINE_HEIGHT;
            // The time and the battery first, so a long session has both in view
            XrClock now = clock;
            String first = now != null ? now.line(System.currentTimeMillis()) + '\n' : "";
            for (String line : (first + text + '\n' + rendererStats()).split("\n")) {
                overlayCanvas.drawText(line, 8.0f, y, overlayPaint);
                y += OVERLAY_LINE_HEIGHT;
                if (y > OVERLAY_HEIGHT) {
                    break;
                }
            }
            overlayCanvas.restore();

            ByteBuffer buf = overlayBuffers[overlayBufferIndex];
            overlayBufferIndex = (overlayBufferIndex + 1) % overlayBuffers.length;
            buf.rewind();
            overlayBitmap.copyPixelsToBuffer(buf);
            buf.rewind();
            pendingOverlay.set(buf);
            if (stopping) {
                pendingOverlay.set(null);
            }
        }
    }

    private String rendererStats() {
        float warpMs, displayHz, askedHz;
        int depthTarget;
        synchronized (nativeLock) {
            if (nativeCtx == 0) {
                return "";
            }
            warpMs = nativeGetWarpGpuMs(nativeCtx);
            displayHz = nativeGetDisplayRate(nativeCtx);
            askedHz = nativeGetAskedRate(nativeCtx);
            depthTarget = nativeGetDepthTarget(nativeCtx);
        }
        StringBuilder sb = new StringBuilder();
        if (displayHz > 0.0f) {
            sb.append("Display: ").append(Math.round(displayHz)).append(" Hz");
            // Still on its way, or the runtime would not move
            if (askedHz > 0.0f && Math.abs(askedHz - displayHz) > 0.5f) {
                sb.append(", ").append(Math.round(askedHz)).append(" asked");
            }
            sb.append('\n');
        }
        sb.append(String.format("Warp GPU: %.2f ms", warpMs));
        // Switched off from the bar or the 3D tab, the model's numbers are
        // the last ones it had and mean nothing, so they make way for saying so
        boolean switchedOff = !stereoLive && prefConfig != null
                && prefConfig.vrDepthMode != DEPTH_MODE_OFF;
        if (depthReady) {
            sb.append('\n').append("Depth model: ").append(depthLabel);
        }
        if (switchedOff) {
            sb.append('\n').append(depthReady ? "3D: off, depth model idle" : "3D: off");
        }
        else if (depthReady) {
            sb.append('\n').append(depthRateLine(lastMapsPerSecond, depthTarget));
            sb.append('\n').append(String.format("Depth inference: %.1f ms", lastInferenceMs));
            sb.append('\n').append(String.format("Depth age: %.0f ms", lastDepthAgeMs));
            sb.append('\n').append("Depth frames skipped: ").append(lastDepthSkips);
        }
        return sb.toString();
    }

    /** The overlay's depth rate line: maps a second as measured, and the governor's target. */
    static String depthRateLine(float mapsPerSecond, int target) {
        return String.format(Locale.US, "Depth %.1f/s (target %d)", mapsPerSecond, target);
    }

    private static String msPer(long totalNs, long count) {
        return String.format("%.2f", totalNs / (double)count / 1000000.0);
    }

    public Surface getInputSurface() {
        return inputSurface;
    }

    // May run on any thread, the frame loop picks the counter up on its own
    @Override
    public void onFrameAvailable(SurfaceTexture st) {
        pendingFrames.incrementAndGet();
    }

    /**
     * Stops the frame loop and destroys the OpenXR session. The codec-facing
     * surface stays valid until cleanup(). The join is bounded by one
     * xrWaitFrame period plus teardown.
     */
    public void prepareForStop() {
        stopping = true;
        panelArtStaging.cancel();
        cancelPendingExtraScreenCmds();

        Thread t = renderThread;
        if (t != null) {
            try {
                t.join(2000);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            if (t.isAlive()) {
                boolean shouldLog;
                synchronized (teardownLock) {
                    shouldLog = !stopTimeoutLogged;
                    stopTimeoutLogged = true;
                }
                if (shouldLog) {
                    String diag = "XR render thread did not stop in time after 2000 ms ("
                            + describeSessionStateForLog() + ")";
                    LimeLog.warning(diag);
                    FileLog.event(diag);
                }
            }
        }
    }

    /**
     * Releases the surface handed to MediaCodec. Only call after the codec
     * has been released. A frame loop that has not stopped yet is still
     * reading the SurfaceTexture, so in that case the release is left for it
     * to do on its way out.
     */
    public void cleanup() {
        stopping = true;
        panelArtStaging.cancel();
        boolean releaseNow;
        synchronized (teardownLock) {
            releaseNow = renderThread == null || renderThreadDone;
            if (!releaseNow) {
                releaseOnExit = true;
            }
        }
        if (releaseNow) {
            releaseSurfaces();
            releaseRetainedState();
        }
    }

    // The last thing the frame loop thread does, whichever way it ended
    private void finishRenderThread() {
        boolean release;
        synchronized (teardownLock) {
            renderThreadDone = true;
            renderThread = null;
            release = releaseOnExit;
        }
        if (release) {
            releaseSurfaces();
        }
        releaseRetainedState();
    }

    private void releaseSurfaces() {
        cancelPendingExtraScreenCmds();
        for (int i = 0; i < extraSlots.length; i++) {
            ExtraScreenSlot s = extraSlots[i];
            extraSlots[i] = null;
            if (s != null) {
                if (s.surface != null) {
                    s.surface.release();
                    s.surface = null;
                }
                if (s.surfaceTexture != null) {
                    s.surfaceTexture.release();
                    s.surfaceTexture = null;
                }
            }
        }
        if (inputSurface != null) {
            inputSurface.release();
            inputSurface = null;
        }
        if (surfaceTexture != null) {
            surfaceTexture.release();
            surfaceTexture = null;
        }
    }

    // ---- Dreama Host multi-screen virtual secondary displays ----

    /**
     * Maximum extra virtual screens permitted by this headset's swapchain budget (derived from
     * {@code xr_swapchain_budget}, preserving headroom for 3D stereo upgrade and passthrough
     * backdrop). Returns 0 for Moonlight / local playback or before {@link #start}.
     */
    public int getMaxExtraScreens() {
        return maxExtraScreens;
    }

    private static final int MAX_EXTRA_SCREEN_DIM = 4096;

    /**
     * Allocates an OpenXR swapchain + SurfaceTexture + Surface for a Dreama Host secondary
     * screen on the render thread and returns the decoder target {@link Surface}, or {@code null}
     * if the session is stopping, non-Dreama Host, or the swapchain budget is exhausted.
     * Callable from any non-render thread.
     */
    public Surface acquireExtraScreenSurface(int screenIndex, int width, int height) {
        if (stopping || nativeCtx == 0 || sessionKind != SESSION_KIND_DREAMA_HOST
                || screenIndex <= 0 || width <= 0 || height <= 0) {
            return null;
        }
        int clampedW = Math.min(width, MAX_EXTRA_SCREEN_DIM);
        int clampedH = Math.min(height, MAX_EXTRA_SCREEN_DIM);
        CountDownLatch latch = new CountDownLatch(1);
        AtomicReference<Surface> out = new AtomicReference<>();
        ExtraScreenCmd cmd = new ExtraScreenCmd(
                ExtraScreenCmd.CREATE, screenIndex, clampedW, clampedH, null, latch, out);
        extraScreenCmds.add(cmd);
        try {
            if (!latch.await(3, TimeUnit.SECONDS)) {
                cmd.cancelled.set(true);
                LimeLog.warning("depth3d: timed out acquiring extra screen surface index=" + screenIndex);
                // If the render thread raced and created a surface right at timeout, release that exact surface.
                Surface raced = out.get();
                if (raced != null) {
                    releaseExtraScreenSurface(screenIndex, raced);
                }
                return null;
            }
        } catch (InterruptedException e) {
            cmd.cancelled.set(true);
            Thread.currentThread().interrupt();
            Surface raced = out.get();
            if (raced != null) {
                releaseExtraScreenSurface(screenIndex, raced);
            }
            return null;
        }
        return out.get();
    }

    /** Updates the decoded picture size for an active secondary screen. Any thread. */
    public void updateExtraScreenSize(int screenIndex, int width, int height) {
        updateExtraScreenSize(screenIndex, width, height, null);
    }

    /** Updates the decoded picture size only if the slot still holds [expectedSurface] (M3). */
    public void updateExtraScreenSize(int screenIndex, int width, int height, Surface expectedSurface) {
        if (stopping || nativeCtx == 0 || sessionKind != SESSION_KIND_DREAMA_HOST
                || screenIndex <= 0 || width <= 0 || height <= 0) {
            return;
        }
        int clampedW = Math.min(width, MAX_EXTRA_SCREEN_DIM);
        int clampedH = Math.min(height, MAX_EXTRA_SCREEN_DIM);
        extraScreenCmds.add(new ExtraScreenCmd(
                ExtraScreenCmd.RESIZE, screenIndex, clampedW, clampedH, expectedSurface, null, null));
    }

    /**
     * Destroys one secondary screen's swapchain and releases its SurfaceTexture/Surface on the
     * render thread. Caller MUST release the screen's MediaCodec decoder first.
     */
    public void releaseExtraScreenSurface(int screenIndex) {
        releaseExtraScreenSurface(screenIndex, null);
    }

    /**
     * Destroys the secondary screen slot only when its current Surface matches [expectedSurface]
     * (identity check), preventing a delayed drop from tearing down a restarted stream's new surface (M3).
     */
    public void releaseExtraScreenSurface(int screenIndex, Surface expectedSurface) {
        if (screenIndex <= 0 || sessionKind != SESSION_KIND_DREAMA_HOST) {
            return;
        }
        if (stopping || nativeCtx == 0) {
            return;
        }
        extraScreenCmds.add(new ExtraScreenCmd(
                ExtraScreenCmd.DESTROY, screenIndex, 0, 0, expectedSurface, null, null));
    }

    /**
     * Destroys every secondary screen's swapchain and releases its SurfaceTexture/Surface on the
     * render thread, waiting briefly so old swapchains are freed before a restarted stream
     * allocates new ones. Caller MUST release all secondary MediaCodec decoders first.
     */
    public void releaseAllExtraScreenSurfaces() {
        if (sessionKind != SESSION_KIND_DREAMA_HOST || stopping || nativeCtx == 0) {
            return;
        }
        CountDownLatch latch = new CountDownLatch(1);
        extraScreenCmds.add(new ExtraScreenCmd(
                ExtraScreenCmd.DESTROY_ALL, 0, 0, 0, null, latch, null));
        try {
            latch.await(500, TimeUnit.MILLISECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    /**
     * Restores or updates a world-locked placement override for a Dreama Host extra screen
     * ({@code screenIndex >= 1}) in the same reference frame as primary's saved pose. Any thread;
     * applied on the render thread.
     */
    public void setExtraScreenPlacement(int screenIndex, float[] pose, boolean hasExplicitPitch,
                                        float[] faceRef, float nominalWidthM) {
        if (screenIndex <= 0 || screenIndex > 255 || pose == null || pose.length < POSE_VALUES) {
            return;
        }
        final float[] poseCopy = Arrays.copyOf(pose, POSE_VALUES);
        final float[] faceRefCopy = (faceRef != null && faceRef.length >= FACE_REF_VALUES)
                ? Arrays.copyOf(faceRef, FACE_REF_VALUES) : null;
        extraPlacementCmds.add(() -> {
            if (!stopping && nativeCtx != 0 && sessionKind == SESSION_KIND_DREAMA_HOST) {
                nativeSetExtraScreenPlacement(nativeCtx, screenIndex, poseCopy, hasExplicitPitch,
                        faceRefCopy, nominalWidthM);
            }
        });
    }

    /**
     * Returns all Dreama Host extra screens to the automatic arc layout (「重新排列」).
     * Any thread; applied on the render thread.
     */
    public void resetAllExtraScreenPlacements() {
        extraPlacementCmds.add(() -> {
            if (!stopping && nativeCtx != 0 && sessionKind == SESSION_KIND_DREAMA_HOST) {
                nativeResetExtraScreenPlacements(nativeCtx);
            }
        });
    }

    /**
     * Requests the render thread to emit fresh relative screen directions on the next frame
     * (e.g. after reconnecting or recreating extra screens so {@code SCREEN_ARRANGE} is resent).
     * Any thread; applied on the render thread.
     */
    public void requestScreenDirectionsSync() {
        extraPlacementCmds.add(() -> {
            if (!stopping && nativeCtx != 0 && sessionKind == SESSION_KIND_DREAMA_HOST) {
                nativeRequestScreenDirectionsSync(nativeCtx);
            }
        });
    }

    // Render thread only.
    private void drainExtraPlacementCmds() {
        Runnable cmd;
        while ((cmd = extraPlacementCmds.poll()) != null) {
            cmd.run();
        }
    }

    private void cancelPendingExtraScreenCmds() {
        extraPlacementCmds.clear();
        ExtraScreenCmd cmd;
        while ((cmd = extraScreenCmds.poll()) != null) {
            cmd.cancelled.set(true);
            if (cmd.latch != null) {
                cmd.latch.countDown();
            }
        }
    }

    // Render thread only.
    private void releaseExtraSlotOnRenderThread(int slotIdx) {
        if (slotIdx < 0 || slotIdx >= extraSlots.length) {
            return;
        }
        ExtraScreenSlot s = extraSlots[slotIdx];
        extraSlots[slotIdx] = null;
        if (nativeCtx != 0) {
            nativeDestroyExtraScreen(nativeCtx, slotIdx);
        }
        if (s != null) {
            if (s.surface != null) {
                s.surface.release();
                s.surface = null;
            }
            if (s.surfaceTexture != null) {
                s.surfaceTexture.release();
                s.surfaceTexture = null;
            }
        }
    }

    // Render thread only.
    private void drainExtraScreenCmds() {
        drainExtraPlacementCmds();
        ExtraScreenCmd cmd;
        while ((cmd = extraScreenCmds.poll()) != null) {
            switch (cmd.kind) {
                case ExtraScreenCmd.CREATE: {
                    Surface created = null;
                    if (!cmd.cancelled.get() && !stopping && nativeCtx != 0) {
                        for (int i = 0; i < extraSlots.length; i++) {
                            if (extraSlots[i] != null && extraSlots[i].screenIndex == cmd.screenIndex) {
                                releaseExtraSlotOnRenderThread(i);
                            }
                        }
                        int freeSlot = -1;
                        for (int i = 0; i < extraSlots.length; i++) {
                            if (extraSlots[i] == null) {
                                freeSlot = i;
                                break;
                            }
                        }
                        if (freeSlot >= 0) {
                            int texId = nativeCreateExtraScreen(
                                    nativeCtx, freeSlot, cmd.screenIndex, cmd.width, cmd.height);
                            if (texId != 0) {
                                final ExtraScreenSlot slot = new ExtraScreenSlot(freeSlot);
                                slot.screenIndex = cmd.screenIndex;
                                SurfaceTexture st = new SurfaceTexture(texId);
                                st.setDefaultBufferSize(cmd.width, cmd.height);
                                st.setOnFrameAvailableListener(t -> slot.pendingFrames.incrementAndGet());
                                Surface surf = new Surface(st);
                                slot.surfaceTexture = st;
                                slot.surface = surf;
                                extraSlots[freeSlot] = slot;
                                if (cmd.cancelled.get() || stopping) {
                                    // Cancelled while allocating: release immediately so swapchain never leaks.
                                    releaseExtraSlotOnRenderThread(freeSlot);
                                } else {
                                    created = surf;
                                }
                            }
                        }
                    }
                    if (cmd.surfaceOut != null) {
                        cmd.surfaceOut.set(created);
                    }
                    if (cmd.latch != null) {
                        cmd.latch.countDown();
                    }
                    break;
                }
                case ExtraScreenCmd.RESIZE: {
                    if (!stopping && nativeCtx != 0) {
                        for (int i = 0; i < extraSlots.length; i++) {
                            ExtraScreenSlot s = extraSlots[i];
                            if (s != null && s.screenIndex == cmd.screenIndex
                                    && (cmd.expectedSurface == null || s.surface == cmd.expectedSurface)) {
                                nativeSetExtraScreenSize(nativeCtx, i, cmd.width, cmd.height);
                                if (s.surfaceTexture != null) {
                                    s.surfaceTexture.setDefaultBufferSize(cmd.width, cmd.height);
                                }
                                break;
                            }
                        }
                    }
                    break;
                }
                case ExtraScreenCmd.DESTROY: {
                    for (int i = 0; i < extraSlots.length; i++) {
                        ExtraScreenSlot s = extraSlots[i];
                        if (s != null && s.screenIndex == cmd.screenIndex
                                && (cmd.expectedSurface == null || s.surface == cmd.expectedSurface)) {
                            releaseExtraSlotOnRenderThread(i);
                            break;
                        }
                    }
                    break;
                }
                case ExtraScreenCmd.DESTROY_ALL: {
                    for (int i = 0; i < extraSlots.length; i++) {
                        if (extraSlots[i] != null) {
                            releaseExtraSlotOnRenderThread(i);
                        }
                    }
                    if (cmd.latch != null) {
                        cmd.latch.countDown();
                    }
                    break;
                }
            }
        }
    }

    // Render thread only: blits only secondary screens that actually received a new frame.
    private void blitPendingExtraScreens() {
        if (stopping || nativeCtx == 0) {
            return;
        }
        for (int i = 0; i < extraSlots.length; i++) {
            ExtraScreenSlot s = extraSlots[i];
            if (s != null && s.surfaceTexture != null && s.pendingFrames.getAndSet(0) > 0) {
                s.surfaceTexture.updateTexImage();
                s.surfaceTexture.getTransformMatrix(s.texMatrix);
                nativeBlitExtraScreen(nativeCtx, s.slot, s.texMatrix);
            }
        }
    }

    private void clearPendingArt() {
        pendingSplash.set(null);
        pendingOverlay.set(null);
        pendingKbSheet.set(null);
        pendingReport.set(null);
        pendingRoom.set(null);
        pendingRoomFailedCell.set(-1);
        pendingRoomFailedReason = null;
        pendingControllerModel.set(null);
        pendingHandModel.set(null);
        pendingHandModelReady = false;
    }

    /**
     * Drops every large buffer, bitmap, panel helper, and listener back-reference once the
     * render thread has finished (or if it never started), so even a lingering reference to
     * this renderer retains no heavy objects or Activities. Idempotent.
     */
    private void releaseRetainedState() {
        stopping = true;
        panelArtStaging.cancel();
        clearPendingArt();
        // The frame loop is done or never ran, so nothing else is using it
        roomUpload.clear();

        transportQueue.release();
        paletteQueue.release();
        subtitleQueue.release();
        dockQueue.release();
        hostMoveBarQueue.release();
        lastHostBarScreen = -1;
        lastHostBarState = -1;
        extraPlacementCmds.clear();
        immersiveDock = false;
        paletteDock = false;

        synchronized (overlayLock) {
            overlayReleased = true;
            Bitmap b = overlayBitmap;
            overlayBitmap = null;
            overlayCanvas = null;
            overlayPaint = null;
            overlayBuffers = null;
            if (b != null && !b.isRecycled()) {
                b.recycle();
            }
        }

        synchronized (reportLock) {
            XrPanels.ReportSheet rs = reportArt;
            reportArt = null;
            if (rs != null) {
                rs.release();
            }
        }

        XrPanels.Readout ro = cogReadout;
        cogReadout = null;
        if (ro != null) {
            ro.release();
        }
        XrPanels.Marks cm = cogMarks;
        cogMarks = null;
        if (cm != null) {
            cm.release();
        }
        XrPanels.ClockStrip cc = cogClock;
        cogClock = null;
        if (cc != null) {
            cc.release();
        }
        XrPanels.Toast t = toast;
        toast = null;
        if (t != null) {
            t.release();
        }
        com.limelight.local.StickBadgeRenderer sbr = stickBadgeRenderer;
        stickBadgeRenderer = null;
        if (sbr != null) {
            sbr.release();
        }

        panels = null;
        clock = null;
        prefConfig = null;
        prefsContext = null;
        controllerLook.set(-1);
        inputListener = null;
        sessionListener = null;
        screenPresetLabels = null;
        lazyDepthSpec = null;
        lazyDepthRoute = null;
        streamHostName = null;
        pendingNotices.clear();
        Arrays.fill(noticeTexts, null);
        frameMetaMatcher.clear();

        boolean firstRelease;
        synchronized (teardownLock) {
            firstRelease = !retainedStateReleased;
            retainedStateReleased = true;
        }
        if (firstRelease) {
            XrLeakDiagnostics.onRendererReleased(this);
        }
    }

    private String describeSessionStateForLog() {
        return "nativeCtx=" + (nativeCtx != 0 ? "alive" : "0")
                + ", stopping=" + stopping
                + ", render=" + describeThreadForLog(renderThread)
                + ", depth=" + describeThreadForLog(depthThread)
                + ", stage=" + describeThreadForLog(depthStageThread);
    }

    private static String describeThreadForLog(Thread t) {
        if (t == null) {
            return "null";
        }
        StackTraceElement[] stack = t.getStackTrace();
        String top = stack.length > 0 ? ("@" + stack[0]) : "";
        return t.getState() + "(alive=" + t.isAlive() + top + ")";
    }
}
