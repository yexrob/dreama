package com.limelight.binding.video;

import org.junit.Test;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

/**
 * The order a room goes up in, a piece at a time after each frame: the model, each atlas begun
 * and sent in parts, then the finish that puts them in and builds the geometry. Also that a
 * window never starts a piece past its deadline (bar the one it may start late), that the two
 * heavy pieces only run first in a window, and that a newer pick or a refusal drops what was
 * going up.
 */
public class RoomUploadStepsTest {

    private static final int CELL = 7;

    /** Records every call, advances a fake clock by a set cost each, and answers parts as told. */
    private static final class FakeGl implements RoomUploadSteps.Gl {
        final List<String> calls = new ArrayList<>();
        long nowNs;
        long modelCostNs = 1_500_000L;
        long beginCostNs = 200_000L;
        long partCostNs = 1_000_000L;
        long finishCostNs = 3_000_000L;
        // Parts each atlas takes before it reports done
        int partsPerAtlas = 3;
        int partsSent;
        boolean refuseBegin;
        boolean failPart;
        boolean failFinish;
        final List<Integer> failedCells = new ArrayList<>();
        // Every piece's start time, to check none starts past a deadline
        final List<Long> startedAt = new ArrayList<>();

        @Override
        public void uploadModel(int cell, ByteBuffer mesh, int meshBytes) {
            startedAt.add(nowNs);
            calls.add("model " + cell + " " + meshBytes);
            nowNs += modelCostNs;
        }

        @Override
        public boolean beginAtlas(int cell, int slot, ByteBuffer atlas) {
            startedAt.add(nowNs);
            calls.add("begin " + cell + " " + slot);
            nowNs += beginCostNs;
            partsSent = 0;
            return !refuseBegin;
        }

        @Override
        public int uploadAtlasPart(ByteBuffer atlas, int maxBytes) {
            startedAt.add(nowNs);
            assertEquals(RoomUploadSteps.PART_BYTES, maxBytes);
            calls.add("part");
            nowNs += partCostNs;
            if (failPart) {
                return RoomUploadSteps.PART_FAILED;
            }
            partsSent++;
            return partsSent < partsPerAtlas ? RoomUploadSteps.PART_MORE : RoomUploadSteps.PART_DONE;
        }

        @Override
        public boolean finish(int cell) {
            startedAt.add(nowNs);
            calls.add("finish " + cell);
            nowNs += finishCostNs;
            return !failFinish;
        }

        @Override
        public void abandon() {
            calls.add("abandon");
        }

        @Override
        public void onFailed(int cell) {
            failedCells.add(cell);
        }

        int count(String prefix) {
            int n = 0;
            for (String c : calls) {
                if (c.startsWith(prefix)) {
                    n++;
                }
            }
            return n;
        }
    }

    private static ByteBuffer[] atlases(int n) {
        ByteBuffer[] a = new ByteBuffer[n];
        for (int i = 0; i < n; i++) {
            a[i] = ByteBuffer.allocateDirect(16);
        }
        return a;
    }

    /** One window with nothing else run in it first, the way an idle frame loop runs it. */
    private static int window(RoomUploadSteps steps, FakeGl gl, long budgetNs) {
        return steps.run(gl.nowNs + budgetNs, true, () -> gl.nowNs);
    }

    @Test
    public void roomGoesUpModelThenEachAtlasInPartsThenFinishes() {
        FakeGl gl = new FakeGl();
        gl.partsPerAtlas = 2;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        ByteBuffer[] atlasBuffers = atlases(2);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlasBuffers);
        assertTrue(steps.isActive());

        int windows = 0;
        while (steps.isActive() && windows < 100) {
            window(steps, gl, Long.MAX_VALUE / 4);
            windows++;
        }
        assertFalse(steps.isActive());
        assertEquals(Arrays.asList(
                "model 7 64",
                "begin 7 0", "part", "part",
                "begin 7 1", "part", "part",
                "finish 7"), gl.calls);
        // The finish is heavy, so it waits for a window of its own
        assertEquals(2, windows);
        // Each atlas's buffer is let go once it is all on the GPU
        assertNull(atlasBuffers[0]);
        assertNull(atlasBuffers[1]);
    }

    @Test
    public void noPieceStartsPastTheDeadline() {
        FakeGl gl = new FakeGl();
        gl.partsPerAtlas = 20;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(1));
        long budget = 3_000_000L;
        int windows = 0;
        while (steps.isActive() && windows < 100) {
            long start = gl.nowNs;
            long deadline = start + budget;
            int before = gl.startedAt.size();
            int pieces = steps.run(deadline, true, () -> gl.nowNs);
            assertTrue("every window moves the room on", pieces >= 1);
            for (int i = before + 1; i < gl.startedAt.size(); i++) {
                assertTrue("piece " + i + " started past the deadline",
                        gl.startedAt.get(i) < deadline);
            }
            // So a window ends no later than the budget plus the one piece that crossed it
            assertTrue(gl.nowNs - start <= budget + gl.finishCostNs);
            windows++;
        }
        assertFalse(steps.isActive());
        assertEquals(20, gl.count("part"));
        assertEquals(1, gl.count("finish"));
    }

    @Test
    public void aWindowSomethingElseRanInStartsNothingPastItsDeadline() {
        FakeGl gl = new FakeGl();
        gl.partsPerAtlas = 10;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(1));
        // The model alone (it runs past the 1 ms), so what is next is the light begin
        window(steps, gl, 1_000_000L);
        assertEquals(Arrays.asList("model 7 64"), gl.calls);
        int before = gl.calls.size();
        assertEquals(0, steps.run(gl.nowNs, false, () -> gl.nowNs));
        assertEquals(0, steps.run(gl.nowNs - 1, false, () -> gl.nowNs));
        assertEquals(before, gl.calls.size());
        // With time left it goes on
        assertEquals(1, steps.run(gl.nowNs + 1, false, () -> gl.nowNs));
        assertEquals("begin 7 0", gl.calls.get(before));
    }

    @Test
    public void theModelAndTheFinishOnlyRunFirstInAWindow() {
        FakeGl gl = new FakeGl();
        gl.partsPerAtlas = 1;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(1));
        // Panel art already ran in this window: the model waits, however much time is left
        assertEquals(0, steps.run(Long.MAX_VALUE / 4, false, () -> gl.nowNs));
        assertTrue(gl.calls.isEmpty());
        // A fresh window takes the model, then the light pieces, then stops at the finish
        window(steps, gl, Long.MAX_VALUE / 4);
        assertEquals(Arrays.asList("model 7 64", "begin 7 0", "part"), gl.calls);
        assertEquals(0, steps.run(Long.MAX_VALUE / 4, false, () -> gl.nowNs));
        assertEquals(1, window(steps, gl, Long.MAX_VALUE / 4));
        assertEquals("finish 7", gl.calls.get(3));
        assertFalse(steps.isActive());
    }

    @Test
    public void aNewerPickAfterTheModelDropsTheOlderRoom() {
        FakeGl gl = new FakeGl();
        gl.partsPerAtlas = 1;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(1));
        window(steps, gl, Long.MAX_VALUE / 4);
        // Its one atlas is up but not in yet when the next room arrives
        steps.offer(CELL + 1, ByteBuffer.allocateDirect(32), 32, atlases(1));
        assertEquals("abandon", gl.calls.get(3));
        window(steps, gl, Long.MAX_VALUE / 4);
        assertEquals("model 8 32", gl.calls.get(4));
        assertEquals(0, gl.count("finish 7"));
    }

    @Test
    public void aNewerPickBeforeAnythingWentUpAbandonsNothing() {
        FakeGl gl = new FakeGl();
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(1));
        steps.offer(CELL + 1, ByteBuffer.allocateDirect(32), 32, atlases(1));
        assertTrue(gl.calls.isEmpty());
        while (steps.isActive()) {
            window(steps, gl, Long.MAX_VALUE / 4);
        }
        assertEquals(0, gl.count("abandon"));
        assertEquals(0, gl.count("model 7"));
        assertEquals(1, gl.count("model 8"));
        assertEquals(1, gl.count("finish 8"));
    }

    @Test
    public void aNewerPickMidAtlasDropsTheOlderRoom() {
        FakeGl gl = new FakeGl();
        gl.partsPerAtlas = 10;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(1));
        window(steps, gl, 3_000_000L);
        assertTrue(gl.count("part") > 0);
        steps.offer(CELL + 1, ByteBuffer.allocateDirect(32), 32, atlases(1));
        while (steps.isActive()) {
            window(steps, gl, Long.MAX_VALUE / 4);
        }
        assertEquals(1, gl.count("abandon"));
        assertEquals(0, gl.count("finish 7"));
        assertEquals(1, gl.count("finish 8"));
        int abandonAt = gl.calls.indexOf("abandon");
        assertEquals("model 8 32", gl.calls.get(abandonAt + 1));
    }

    @Test
    public void aRefusedAtlasStopsTheRoomWithoutFinishing() {
        FakeGl gl = new FakeGl();
        gl.refuseBegin = true;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(2));
        window(steps, gl, Long.MAX_VALUE / 4);
        assertFalse(steps.isActive());
        assertEquals(Arrays.asList("model 7 64", "begin 7 0", "abandon"), gl.calls);
        assertEquals(Arrays.asList(CELL), gl.failedCells);
    }

    @Test
    public void aFailedPartStopsTheRoomWithoutFinishing() {
        FakeGl gl = new FakeGl();
        gl.failPart = true;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(1));
        window(steps, gl, Long.MAX_VALUE / 4);
        assertFalse(steps.isActive());
        assertEquals(Arrays.asList("model 7 64", "begin 7 0", "part", "abandon"), gl.calls);
        assertEquals(Arrays.asList(CELL), gl.failedCells);
        // Nothing more happens on later windows
        assertEquals(0, window(steps, gl, Long.MAX_VALUE / 4));
    }

    @Test
    public void aFailedFinishReportsFailureWithoutSpuriousAbandon() {
        FakeGl gl = new FakeGl();
        gl.partsPerAtlas = 1;
        gl.failFinish = true;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(1));
        while (steps.isActive()) {
            window(steps, gl, Long.MAX_VALUE / 4);
        }
        assertEquals(Arrays.asList(CELL), gl.failedCells);
    }

    @Test
    public void replacingOrClearingDoesNotReportFailure() {
        FakeGl gl = new FakeGl();
        gl.partsPerAtlas = 10;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(1));
        window(steps, gl, 3_000_000L);
        steps.offer(CELL + 1, ByteBuffer.allocateDirect(32), 32, atlases(1));
        steps.clear();
        assertTrue(gl.failedCells.isEmpty());
    }

    @Test
    public void aRoomWithNoAtlasesIsModelThenFinish() {
        FakeGl gl = new FakeGl();
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, new ByteBuffer[0]);
        window(steps, gl, Long.MAX_VALUE / 4);
        window(steps, gl, Long.MAX_VALUE / 4);
        assertFalse(steps.isActive());
        assertEquals(Arrays.asList("model 7 64", "finish 7"), gl.calls);
    }

    @Test
    public void buffersAreLetGoAsTheyGoUpAndWhenTheRoomStops() {
        FakeGl gl = new FakeGl();
        gl.partsPerAtlas = 1;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(2));
        assertEquals(64 + 2 * 16, steps.heldBytes());
        // The model, then the first atlas whole, then the second, then the finish
        window(steps, gl, Long.MAX_VALUE / 4);
        assertEquals(0, steps.heldBytes());
        window(steps, gl, Long.MAX_VALUE / 4);
        assertFalse(steps.isActive());
        assertEquals(0, steps.heldBytes());

        // A refusal lets the rest go too
        gl.refuseBegin = true;
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(2));
        window(steps, gl, Long.MAX_VALUE / 4);
        assertFalse(steps.isActive());
        assertEquals(0, steps.heldBytes());

        // And so does the session ending part way
        gl.refuseBegin = false;
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(2));
        steps.clear();
        assertEquals(0, steps.heldBytes());
        assertTrue(XrLeakDiagnostics.auditRetainedFields(steps).isClean());
    }

    @Test
    public void clearDropsTheRoomWithoutTouchingGl() {
        FakeGl gl = new FakeGl();
        gl.partsPerAtlas = 10;
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(CELL, ByteBuffer.allocateDirect(64), 64, atlases(1));
        window(steps, gl, 2_000_000L);
        int before = gl.calls.size();
        steps.clear();
        assertFalse(steps.isActive());
        assertEquals(before, gl.calls.size());
        assertEquals(0, window(steps, gl, Long.MAX_VALUE / 4));
        assertEquals(before, gl.calls.size());
    }
}
