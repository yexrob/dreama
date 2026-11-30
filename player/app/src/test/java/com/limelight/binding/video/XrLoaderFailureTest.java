package com.limelight.binding.video;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.AssetManager;

import com.limelight.LimeLog;

import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.annotation.Config;

import java.lang.reflect.Field;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;
import java.util.logging.Handler;
import java.util.logging.Level;
import java.util.logging.LogRecord;
import java.util.logging.Logger;

import static com.limelight.binding.video.XrShared.*;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

/**
 * A loader thread that throws: the environment loader (click track, panel art,
 * controller model) and the room loaders. What it throws stays off the default
 * handler, which would end the process, and is logged; the staging it fed is
 * cancelled, so nothing it queued is drawn after it and no buffer stays; and a
 * room is parked whole or not at all.
 */
@RunWith(RobolectricTestRunner.class)
@Config(sdk = 33)
public class XrLoaderFailureTest {

    private final List<LogRecord> severe = Collections.synchronizedList(new ArrayList<>());
    private Logger limeLogger;
    private Handler capture;

    @Before
    public void captureLimeLog() {
        limeLogger = Logger.getLogger(LimeLog.class.getName());
        capture = new Handler() {
            @Override
            public void publish(LogRecord record) {
                if (record != null && record.getLevel().intValue() >= Level.SEVERE.intValue()) {
                    severe.add(record);
                }
            }

            @Override
            public void flush() {
            }

            @Override
            public void close() {
            }
        };
        limeLogger.addHandler(capture);
    }

    @After
    public void releaseLimeLog() {
        limeLogger.removeHandler(capture);
    }

    private boolean loggedSevere(String... parts) {
        synchronized (severe) {
            for (LogRecord record : severe) {
                String message = record.getMessage();
                boolean all = message != null;
                for (String part : parts) {
                    all = all && message.contains(part);
                }
                if (all) {
                    return true;
                }
            }
        }
        return false;
    }

    /** Runs the body on its own thread the way a loader runs, and hands back what escaped it. */
    private static Throwable onLoaderThread(String name, Runnable body) throws InterruptedException {
        AtomicReference<Throwable> escaped = new AtomicReference<>();
        Thread thread = new Thread(body, name);
        thread.setUncaughtExceptionHandler((t, e) -> escaped.set(e));
        thread.start();
        thread.join(10_000L);
        assertFalse("loader thread must finish", thread.isAlive());
        return escaped.get();
    }

    @Test
    public void aThrowStaysOffTheDefaultHandlerAndIsLogged() throws Exception {
        AtomicInteger failures = new AtomicInteger();
        Throwable escaped = onLoaderThread("test loader", () -> XrRenderer.runLoader("test loader",
                () -> {
                    throw new IllegalStateException("sheet drawn wrong");
                },
                failures::incrementAndGet));
        assertNull("nothing reaches the default handler", escaped);
        assertEquals(1, failures.get());
        assertTrue(loggedSevere("test loader failed", "sheet drawn wrong",
                "XrLoaderFailureTest"));
    }

    @Test
    public void anErrorIsCaughtToo() throws Exception {
        AtomicInteger failures = new AtomicInteger();
        Throwable escaped = onLoaderThread("test loader", () -> XrRenderer.runLoader("test loader",
                () -> {
                    throw new OutOfMemoryError("bitmap too big");
                },
                failures::incrementAndGet));
        assertNull(escaped);
        assertEquals(1, failures.get());
        assertTrue(loggedSevere("test loader failed", "bitmap too big"));
    }

    @Test
    public void aCleanUpThatThrowsStaysOffTheDefaultHandlerAsWell() throws Exception {
        Throwable escaped = onLoaderThread("test loader", () -> XrRenderer.runLoader("test loader",
                () -> {
                    throw new IllegalStateException("first");
                },
                () -> {
                    throw new IllegalStateException("second");
                }));
        assertNull(escaped);
        assertTrue(loggedSevere("test loader failed", "first"));
        assertTrue(loggedSevere("clean up", "second"));
    }

    @Test
    public void aBodyThatReturnsIsLeftAlone() throws Exception {
        AtomicInteger ran = new AtomicInteger();
        AtomicInteger failures = new AtomicInteger();
        XrRenderer.runLoader("test loader", ran::incrementAndGet, failures::incrementAndGet);
        assertEquals(1, ran.get());
        assertEquals(0, failures.get());
        assertTrue(severe.isEmpty());
    }

    /** Queues one sheet into the staging the way the loader does, with a recorded upload. */
    private static void queueSheet(PanelArtStaging staging, List<String> delivered, String name) {
        PanelArtStaging.Slot slot = staging.acquireSlot();
        assertNotNull(slot);
        ByteBuffer primary = staging.acquirePrimaryBuffer(slot);
        assertNotNull(primary);
        assertTrue(staging.submit(slot, (buf, btn) -> delivered.add(name)));
    }

    @Test
    public void anEnvironmentLoaderThatThrowsCancelsItsStaging() throws Exception {
        XrRenderer renderer = new XrRenderer();
        PanelArtStaging staging = new PanelArtStaging();
        List<String> delivered = Collections.synchronizedList(new ArrayList<>());

        Throwable escaped = onLoaderThread(XrRenderer.ENVIRONMENT_LOADER,
                () -> renderer.runEnvironmentLoader(staging, () -> {
                    queueSheet(staging, delivered, "picker");
                    // The render thread takes the first one
                    assertTrue(staging.drainOne());
                    queueSheet(staging, delivered, "env button");
                    throw new IllegalArgumentException("cog sheet staging too small");
                }));
        assertNull(escaped);
        assertTrue(loggedSevere(XrRenderer.ENVIRONMENT_LOADER + " failed",
                "cog sheet staging too small"));

        // What went up went up whole; what was still queued never does
        assertTrue(staging.isCancelled());
        assertFalse(staging.hasPending());
        assertFalse(staging.drainOne());
        assertEquals(Collections.singletonList("picker"), delivered);
        assertEquals(1, staging.getCancelledCount());
        assertEquals("no staging buffer outlives the failed loader",
                0L, staging.getCurrentLiveBytes());
        assertTrue(XrLeakDiagnostics.auditRetainedFields(staging).isClean());
        renderer.cleanup();
    }

    @Test
    public void anEnvironmentLoaderThatFinishesLeavesItsQueueToDrain() throws Exception {
        XrRenderer renderer = new XrRenderer();
        PanelArtStaging staging = new PanelArtStaging();
        List<String> delivered = Collections.synchronizedList(new ArrayList<>());

        Throwable escaped = onLoaderThread(XrRenderer.ENVIRONMENT_LOADER,
                () -> renderer.runEnvironmentLoader(staging,
                        () -> queueSheet(staging, delivered, "picker")));
        assertNull(escaped);
        assertFalse(staging.isCancelled());
        assertTrue(staging.hasPending());
        assertTrue(staging.drainOne());
        assertEquals(Collections.singletonList("picker"), delivered);
        assertEquals(0L, staging.getCurrentLiveBytes());
        assertTrue(severe.isEmpty());
        renderer.cleanup();
    }

    @Test
    public void aRoomLoaderThatThrowsParksNothing() throws Exception {
        Context app = RuntimeEnvironment.getApplication();
        Context broken = new ContextWrapper(app) {
            @Override
            public AssetManager getAssets() {
                throw new IllegalStateException("assets gone");
            }
        };
        XrRenderer renderer = new XrRenderer();
        Throwable escaped = onLoaderThread(XrRenderer.ROOM_LOADER,
                () -> renderer.runRoomLoader(broken, ENV_CELL_HOME_THEATER, 0));
        assertNull(escaped);
        // Proves the room's read was reached and threw, rather than skipped
        assertTrue(loggedSevere(XrRenderer.ROOM_LOADER + " failed", "assets gone"));
        // Nothing parked for the frame loop to pick up, and no cell said to be
        assertNull("no room parked", ((AtomicReference<?>) field(renderer, "pendingRoom")).get());
        assertEquals(-1, field(renderer, "parkedRoomCell"));
        assertEquals(ENV_CELL_HOME_THEATER,
                ((java.util.concurrent.atomic.AtomicInteger) field(renderer, "pendingRoomFailedCell")).get());
        assertFalse(((RoomUploadSteps) field(renderer, "roomUpload")).isActive());
        assertEquals(0L, ((RoomUploadSteps) field(renderer, "roomUpload")).heldBytes());
        renderer.cleanup();
    }

    @Test
    public void roomFailureWithNoResidentRoomFallsBackToDimEnvironment() throws Exception {
        XrRenderer renderer = new XrRenderer();
        setField(renderer, "environmentChoice", ENV_CELL_HOME_THEATER);
        setField(renderer, "passthroughOn", false);
        AtomicInteger dimFallbacks = new AtomicInteger();
        renderer.setSessionListener(new XrRenderer.SessionListener() {
            @Override
            public void onVrUnavailable(XrStartFailure failure) {}

            @Override
            public void onVrSessionEnded(String reason) {}

            @Override
            public void onVrRoomFallbackToDim() {
                dimFallbacks.incrementAndGet();
            }
        });

        assertTrue(renderer.applyRoomFailureFallback(ENV_CELL_HOME_THEATER, -1, "GL error 0x502"));
        assertEquals(ENV_CELL_PASSTHROUGH, field(renderer, "environmentChoice"));
        assertEquals(Boolean.TRUE, field(renderer, "passthroughOn"));
        assertEquals(1, dimFallbacks.get());

        // Stale failure for a room no longer selected is ignored
        assertFalse(renderer.applyRoomFailureFallback(ENV_CELL_GRAND_CINEMA, -1, "stale"));
        assertEquals(1, dimFallbacks.get());
        renderer.cleanup();
    }

    @Test
    public void roomFailureWhileSwitchingKeepsResidentRoomInsteadOfVoid() throws Exception {
        XrRenderer renderer = new XrRenderer();
        setField(renderer, "environmentChoice", ENV_CELL_GRAND_CINEMA);
        setField(renderer, "passthroughOn", false);
        AtomicInteger dimFallbacks = new AtomicInteger();
        AtomicInteger residentCellNotified = new AtomicInteger(-1);
        renderer.setSessionListener(new XrRenderer.SessionListener() {
            @Override
            public void onVrUnavailable(XrStartFailure failure) {}

            @Override
            public void onVrSessionEnded(String reason) {}

            @Override
            public void onVrRoomFallbackToDim() {
                dimFallbacks.incrementAndGet();
            }

            @Override
            public void onVrRoomFallbackToResident(int residentCell) {
                residentCellNotified.set(residentCell);
            }
        });

        assertTrue(renderer.applyRoomFailureFallback(
                ENV_CELL_GRAND_CINEMA, ENV_CELL_HOME_THEATER, "atlas refused"));
        assertEquals(ENV_CELL_HOME_THEATER, field(renderer, "environmentChoice"));
        assertEquals(Boolean.FALSE, field(renderer, "passthroughOn"));
        assertEquals(0, dimFallbacks.get());
        assertEquals(ENV_CELL_HOME_THEATER, residentCellNotified.get());
        renderer.cleanup();
    }

    @Test
    public void roomFailureWhenRoomPassFailedSkipsResidentRoomAndFallsBackToDim() throws Exception {
        XrRenderer renderer = new XrRenderer();
        setField(renderer, "environmentChoice", ENV_CELL_GRAND_CINEMA);
        setField(renderer, "passthroughOn", false);
        AtomicInteger dimFallbacks = new AtomicInteger();
        AtomicInteger residentCellNotified = new AtomicInteger(-1);
        renderer.setSessionListener(new XrRenderer.SessionListener() {
            @Override
            public void onVrUnavailable(XrStartFailure failure) {}

            @Override
            public void onVrSessionEnded(String reason) {}

            @Override
            public void onVrRoomFallbackToDim() {
                dimFallbacks.incrementAndGet();
            }

            @Override
            public void onVrRoomFallbackToResident(int residentCell) {
                residentCellNotified.set(residentCell);
            }
        });

        assertTrue(renderer.applyRoomFailureFallback(
                ENV_CELL_GRAND_CINEMA, ENV_CELL_HOME_THEATER, true, "room pass init failed"));
        assertEquals(ENV_CELL_PASSTHROUGH, field(renderer, "environmentChoice"));
        assertEquals(Boolean.TRUE, field(renderer, "passthroughOn"));
        assertEquals(1, dimFallbacks.get());
        assertEquals(-1, residentCellNotified.get());
        renderer.cleanup();
    }

    @Test
    public void stereoFallbackUsesOwnNotifiedFlagIndependentOfDepthUnavailable() throws Exception {
        XrRenderer renderer = new XrRenderer();
        AtomicInteger depthUnavailCalls = new AtomicInteger();
        AtomicInteger stereoFallbackCalls = new AtomicInteger();
        renderer.setInputListener(new XrRenderer.InputListener() {
            @Override public void onVrPointerMove(float u, float v) {}
            @Override public void onVrMouseMove(int dx, int dy) {}
            @Override public void onVrButton(int button, boolean down) {}
            @Override public void onVrScroll(int clicks) {}
            @Override public void onVrGamepadPlugged(boolean plugged) {}
            @Override public void onVrGamepadState(int buttons, int lt, int rt, int lx, int ly, int rx, int ry) {}
            @Override public void onVrKey(int code, int modifiers) {}
            @Override public void onVrModifiers(int modifiers) {}
            @Override public void onVrExit() {}

            @Override
            public void onVrDepthModelUnavailable() {
                depthUnavailCalls.incrementAndGet();
            }

            @Override
            public void onVrStereoFallbackTo2D() {
                stereoFallbackCalls.incrementAndGet();
            }
        });

        java.lang.reflect.Method markStereo = XrRenderer.class.getDeclaredMethod("markStereoFallbackTo2D");
        markStereo.setAccessible(true);
        java.lang.reflect.Method markDepth = XrRenderer.class.getDeclaredMethod("markDepthModelUnavailable");
        markDepth.setAccessible(true);

        // Stereo fallback notifies once via its own flag and does NOT suppress depthUnavailableNotified.
        markStereo.invoke(renderer);
        markStereo.invoke(renderer);
        assertEquals(1, stereoFallbackCalls.get());
        assertEquals(0, depthUnavailCalls.get());

        markDepth.invoke(renderer);
        markDepth.invoke(renderer);
        assertEquals(1, depthUnavailCalls.get());
        assertEquals(1, stereoFallbackCalls.get());
        renderer.cleanup();
    }

    private static Object field(XrRenderer renderer, String name) throws Exception {
        Field f = XrRenderer.class.getDeclaredField(name);
        f.setAccessible(true);
        return f.get(renderer);
    }

    private static void setField(XrRenderer renderer, String name, Object value) throws Exception {
        Field f = XrRenderer.class.getDeclaredField(name);
        f.setAccessible(true);
        f.set(renderer, value);
    }
}
