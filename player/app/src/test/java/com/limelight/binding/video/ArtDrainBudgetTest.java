package com.limelight.binding.video;

import org.junit.Test;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

/**
 * The window after a frame that startup art goes up in: how long it is from the display period
 * and the frame's own CPU time, that a piece whose expected cost does not fit is postponed rather
 * than started, that a kind postponed long enough is starved and runs first in a window whatever
 * it costs, and that the expectation follows what pieces are measured to cost.
 */
public class ArtDrainBudgetTest {

    private static final long MS = 1_000_000L;

    private static final class Clock {
        long nowNs = 1_000 * MS;
    }

    private static ArtDrainBudget budget(Clock clock, int starve) {
        return new ArtDrainBudget(() -> clock.nowNs, ArtDrainBudget.startupPriors(),
                ArtDrainBudget.startupFloors(), starve);
    }

    // ---- activeBudgetNs ----

    @Test
    public void theWindowIsWhatThePeriodLeavesLessTheMargin() {
        // 90 Hz, a 4 ms frame: 11.1 - 4 - 2
        assertEquals(11_111_111L - 4 * MS - ArtDrainBudget.MARGIN_NS,
                ArtDrainBudget.activeBudgetNs(11_111_111L, 4 * MS));
        // 72 Hz, a 7 ms frame
        assertEquals(13_888_889L - 7 * MS - ArtDrainBudget.MARGIN_NS,
                ArtDrainBudget.activeBudgetNs(13_888_889L, 7 * MS));
    }

    @Test
    public void theWindowIsClampedToItsMostAndToNothing() {
        // A light frame at 72 Hz would leave 10.9 ms; capped
        assertEquals(ArtDrainBudget.MAX_ACTIVE_NS, ArtDrainBudget.activeBudgetNs(13_888_889L, MS));
        assertEquals(ArtDrainBudget.MAX_ACTIVE_NS, ArtDrainBudget.activeBudgetNs(13_888_889L, 0L));
        // A frame that took the whole period, or more, leaves nothing
        assertEquals(0L, ArtDrainBudget.activeBudgetNs(11_111_111L, 11_111_111L));
        assertEquals(0L, ArtDrainBudget.activeBudgetNs(11_111_111L, 20 * MS));
        // Within the margin of the period is nothing as well
        assertEquals(0L, ArtDrainBudget.activeBudgetNs(11_111_111L, 10 * MS));
        // A clock that went backwards counts as no CPU time
        assertEquals(ArtDrainBudget.MAX_ACTIVE_NS, ArtDrainBudget.activeBudgetNs(11_111_111L, -5 * MS));
    }

    @Test
    public void noPeriodYetIsTheFixedWindow() {
        assertEquals(ArtDrainBudget.FALLBACK_ACTIVE_NS, ArtDrainBudget.activeBudgetNs(0L, 4 * MS));
        assertEquals(ArtDrainBudget.FALLBACK_ACTIVE_NS, ArtDrainBudget.activeBudgetNs(-1L, 0L));
    }

    // ---- tryStart ----

    @Test
    public void aPieceThatFitsStartsAndOneThatDoesNotIsPostponed() {
        Clock clock = new Clock();
        ArtDrainBudget b = budget(clock, ArtDrainBudget.STARVE_WINDOWS);
        b.openWindow(3 * MS);
        // A part is expected at 1 ms
        assertTrue(b.tryStart(ArtDrainBudget.ROOM_PART, 1, false));
        clock.nowNs += MS;
        b.ran(ArtDrainBudget.ROOM_PART, 1, MS);
        assertTrue(b.tryStart(ArtDrainBudget.ROOM_PART, 1, false));
        clock.nowNs += MS;
        b.ran(ArtDrainBudget.ROOM_PART, 1, MS);
        // 1 ms left, and a part expected at 1 ms does not fit strictly inside it
        assertFalse(b.tryStart(ArtDrainBudget.ROOM_PART, 1, false));
        assertEquals(1, b.postponedWindows(ArtDrainBudget.ROOM_PART));
        // Asked again in the same window: still one window postponed
        assertFalse(b.tryStart(ArtDrainBudget.ROOM_PART, 1, false));
        assertEquals(1, b.postponedWindows(ArtDrainBudget.ROOM_PART));
    }

    @Test
    public void anUnboundedPieceThatWouldOverrunIsNotStarted() {
        Clock clock = new Clock();
        ArtDrainBudget b = budget(clock, ArtDrainBudget.STARVE_WINDOWS);
        // A 2 MB mesh is expected at 1.5 ns a byte: 3 ms, in a 2 ms window
        b.openWindow(2 * MS);
        assertFalse(b.tryStart(ArtDrainBudget.ROOM_MODEL, 2_000_000L, true));
        // The same model in a window it fits
        b.openWindow(4 * MS);
        assertTrue(b.tryStart(ArtDrainBudget.ROOM_MODEL, 2_000_000L, true));
    }

    @Test
    public void aFirstOnlyPieceNeverStartsAfterSomethingRan() {
        Clock clock = new Clock();
        ArtDrainBudget b = budget(clock, 0);
        b.openWindow(6 * MS);
        b.ranElsewhere();
        // Even starved (starve 0), and with all the time in the world
        assertFalse(b.tryStart(ArtDrainBudget.ROOM_FINISH, 1000, true));
        b.openWindow(6 * MS);
        assertTrue(b.tryStart(ArtDrainBudget.ROOM_FINISH, 1000, true));
    }

    @Test
    public void aZeroWindowStartsNothingThatIsNotStarved() {
        Clock clock = new Clock();
        ArtDrainBudget b = budget(clock, ArtDrainBudget.STARVE_WINDOWS);
        b.openWindow(0L);
        assertFalse(b.tryStart(ArtDrainBudget.PANEL_SHEET, 1, false));
        assertFalse(b.tryStart(ArtDrainBudget.CONTROLLER, 1, false));
    }

    // ---- starvation ----

    @Test
    public void aKindPostponedLongEnoughRunsFirstInAWindowWhateverItCosts() {
        Clock clock = new Clock();
        int starve = ArtDrainBudget.STARVE_WINDOWS;
        ArtDrainBudget b = budget(clock, starve);
        // A finish over a 4 MB mesh is expected at 6 ms, in windows of 1 ms: never fits
        long units = 4_000_000L;
        for (int w = 0; w < starve; w++) {
            b.openWindow(MS);
            assertFalse("window " + w, b.tryStart(ArtDrainBudget.ROOM_FINISH, units, true));
            assertEquals(w + 1, b.postponedWindows(ArtDrainBudget.ROOM_FINISH));
        }
        // Starved now: the next window lets it start, first, even with nothing to spare
        b.openWindow(0L);
        assertTrue(b.tryStart(ArtDrainBudget.ROOM_FINISH, units, true));
        clock.nowNs += 6 * MS;
        b.ran(ArtDrainBudget.ROOM_FINISH, units, 6 * MS);
        assertEquals(0, b.postponedWindows(ArtDrainBudget.ROOM_FINISH));
        // And only that: nothing else in the overrun window
        assertFalse(b.tryStart(ArtDrainBudget.PANEL_SHEET, 1, false));
    }

    @Test
    public void aStarvedKindDoesNotStartAfterSomethingElseRan() {
        Clock clock = new Clock();
        int starve = 2;
        ArtDrainBudget b = budget(clock, starve);
        for (int w = 0; w < starve; w++) {
            b.openWindow(MS);
            assertFalse(b.tryStart(ArtDrainBudget.ROOM_MODEL, 4_000_000L, false));
        }
        b.openWindow(MS);
        b.ranElsewhere();
        assertFalse("something ran first, so the starved piece waits",
                b.tryStart(ArtDrainBudget.ROOM_MODEL, 4_000_000L, false));
    }

    @Test
    public void aStarvedKindHasTheWindowReservedAgainstSmallerPieces() {
        Clock clock = new Clock();
        int starve = 3;
        ArtDrainBudget b = budget(clock, starve);
        long units = 4_000_000L;
        // Each window the sheets go first and fill it, and the finish never fits after them
        for (int w = 0; w < starve; w++) {
            b.openWindow(4 * MS);
            assertTrue(b.tryStart(ArtDrainBudget.PANEL_SHEET, 1, false));
            clock.nowNs += 2 * MS;
            b.ran(ArtDrainBudget.PANEL_SHEET, 1, 2 * MS);
            assertFalse(b.tryStart(ArtDrainBudget.ROOM_FINISH, units, true));
        }
        assertEquals(starve, b.postponedWindows(ArtDrainBudget.ROOM_FINISH));
        // Now the window is the finish's: the sheet asked first is held back, uncounted
        b.openWindow(4 * MS);
        assertFalse(b.tryStart(ArtDrainBudget.PANEL_SHEET, 1, false));
        assertEquals(0, b.postponedWindows(ArtDrainBudget.PANEL_SHEET));
        assertTrue(b.tryStart(ArtDrainBudget.ROOM_FINISH, units, true));
        clock.nowNs += 6 * MS;
        b.ran(ArtDrainBudget.ROOM_FINISH, units, 6 * MS);
        // The next window is open to everything again
        b.openWindow(4 * MS);
        assertTrue(b.tryStart(ArtDrainBudget.PANEL_SHEET, 1, false));
    }

    @Test
    public void aKindNoLongerAskedForIsOwedNothing() {
        Clock clock = new Clock();
        ArtDrainBudget b = budget(clock, ArtDrainBudget.STARVE_WINDOWS);
        b.openWindow(0L);
        assertFalse(b.tryStart(ArtDrainBudget.CONTROLLER, 1, false));
        assertEquals(1, b.postponedWindows(ArtDrainBudget.CONTROLLER));
        // A window where it was not asked about, then the next one opens
        b.openWindow(0L);
        b.openWindow(0L);
        assertEquals(0, b.postponedWindows(ArtDrainBudget.CONTROLLER));
    }

    // ---- the expectation ----

    @Test
    public void theExpectationRisesAtOnceAndFallsAQuarterAtATime() {
        Clock clock = new Clock();
        ArtDrainBudget b = budget(clock, ArtDrainBudget.STARVE_WINDOWS);
        assertEquals(MS, b.expectedNs(ArtDrainBudget.ROOM_PART, 1));
        b.openWindow(6 * MS);
        b.ran(ArtDrainBudget.ROOM_PART, 1, 3 * MS);
        assertEquals(3 * MS, b.expectedNs(ArtDrainBudget.ROOM_PART, 1));
        b.ran(ArtDrainBudget.ROOM_PART, 1, MS);
        assertEquals(3 * MS - (2 * MS) / 4, b.expectedNs(ArtDrainBudget.ROOM_PART, 1));
        // Per unit for the model: a 1 MB mesh that took 4 ms is 4 ns a byte
        b.ran(ArtDrainBudget.ROOM_MODEL, 1_000_000L, 4 * MS);
        assertEquals(4 * MS, b.expectedNs(ArtDrainBudget.ROOM_MODEL, 1_000_000L));
        assertEquals(8 * MS, b.expectedNs(ArtDrainBudget.ROOM_MODEL, 2_000_000L));
    }

    @Test
    public void theFloorHoldsWhateverIsMeasured() {
        Clock clock = new Clock();
        ArtDrainBudget b = budget(clock, ArtDrainBudget.STARVE_WINDOWS);
        b.openWindow(6 * MS);
        for (int i = 0; i < 50; i++) {
            b.ran(ArtDrainBudget.ROOM_FINISH, 1000, 0L);
        }
        assertEquals(500_000L, b.expectedNs(ArtDrainBudget.ROOM_FINISH, 1000));
    }

    @Test
    public void aHugeExpectationCannotWrapPastTheDeadline() {
        Clock clock = new Clock();
        double[] priors = ArtDrainBudget.startupPriors();
        priors[ArtDrainBudget.ROOM_MODEL] = 1e30;
        ArtDrainBudget b = new ArtDrainBudget(() -> clock.nowNs, priors,
                ArtDrainBudget.startupFloors(), ArtDrainBudget.STARVE_WINDOWS);
        assertEquals(Long.MAX_VALUE, b.expectedNs(ArtDrainBudget.ROOM_MODEL, 10));
        b.openWindow(6 * MS);
        assertFalse(b.tryStart(ArtDrainBudget.ROOM_MODEL, 10, true));
    }

    @Test(expected = IllegalArgumentException.class)
    public void oneExpectationPerKind() {
        new ArtDrainBudget(() -> 0L, new double[2], new long[ArtDrainBudget.KINDS], 1);
    }

    // ---- the plain budget the deadline callers use ----

    @Test
    public void thePlainBudgetStartsTheFirstPieceWhateverAndThenWhileShortOfTheDeadline() {
        Clock clock = new Clock();
        ArtDrainBudget b = ArtDrainBudget.plain(() -> clock.nowNs);
        b.openWindow(0L);
        assertTrue(b.tryStart(ArtDrainBudget.PANEL_SHEET, 1, false));
        b.ran(ArtDrainBudget.PANEL_SHEET, 1, 5 * MS);
        assertFalse(b.tryStart(ArtDrainBudget.PANEL_SHEET, 1, false));
        b.openWindow(2 * MS);
        assertTrue(b.tryStart(ArtDrainBudget.PANEL_SHEET, 1, false));
        clock.nowNs += MS;
        b.ran(ArtDrainBudget.PANEL_SHEET, 1, MS);
        // The plain one expects nothing, so a piece starts while any time is left
        assertTrue(b.tryStart(ArtDrainBudget.PANEL_SHEET, 1, false));
    }

    // ---- with the room's steps ----

    /** The room's native calls, each advancing the clock by what it is set to cost. */
    private static final class TimedGl implements RoomUploadSteps.Gl {
        final Clock clock;
        final List<String> calls = new ArrayList<>();
        long modelCostNs = MS;
        long partCostNs = MS;
        long finishCostNs = MS;
        int partsLeft;

        TimedGl(Clock clock) {
            this.clock = clock;
        }

        @Override
        public void uploadModel(int cell, ByteBuffer mesh, int meshBytes) {
            calls.add("model");
            clock.nowNs += modelCostNs;
        }

        @Override
        public boolean beginAtlas(int cell, int slot, ByteBuffer atlas) {
            calls.add("begin");
            clock.nowNs += 100_000L;
            partsLeft = 2;
            return true;
        }

        @Override
        public int uploadAtlasPart(ByteBuffer atlas, int maxBytes) {
            calls.add("part");
            clock.nowNs += partCostNs;
            return --partsLeft > 0 ? RoomUploadSteps.PART_MORE : RoomUploadSteps.PART_DONE;
        }

        @Override
        public boolean finish(int cell) {
            calls.add("finish");
            clock.nowNs += finishCostNs;
            return true;
        }

        @Override
        public void abandon() {
            calls.add("abandon");
        }
    }

    @Test
    public void aHeavyModelWaitsForAWindowItFitsOrUntilItIsStarved() {
        Clock clock = new Clock();
        TimedGl gl = new TimedGl(clock);
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        // A 2 MB mesh is expected at 3 ms; the windows are 2 ms
        int meshBytes = 2_000_000;
        steps.offer(7, ByteBuffer.allocateDirect(16), meshBytes, new ByteBuffer[] {
                ByteBuffer.allocateDirect(16) });
        ArtDrainBudget b = budget(clock, ArtDrainBudget.STARVE_WINDOWS);
        for (int w = 0; w < ArtDrainBudget.STARVE_WINDOWS; w++) {
            b.openWindow(2 * MS);
            assertEquals("window " + w, 0, steps.run(b));
        }
        assertTrue(gl.calls.isEmpty());
        // Starved: it goes up first in the next window, and nothing more does in it
        b.openWindow(2 * MS);
        gl.modelCostNs = 3 * MS;
        assertEquals(1, steps.run(b));
        assertEquals(1, gl.calls.size());
        assertEquals("model", gl.calls.get(0));
    }

    @Test
    public void theRoomGoesUpWholeUnderTheBudget() {
        Clock clock = new Clock();
        TimedGl gl = new TimedGl(clock);
        RoomUploadSteps steps = new RoomUploadSteps(gl);
        steps.offer(7, ByteBuffer.allocateDirect(16), 100_000, new ByteBuffer[] {
                ByteBuffer.allocateDirect(16) });
        ArtDrainBudget b = budget(clock, ArtDrainBudget.STARVE_WINDOWS);
        int windows = 0;
        while (steps.isActive() && windows < 50) {
            b.openWindow(4 * MS);
            long opened = clock.nowNs;
            steps.run(b);
            // Every piece here is within its expectation, so no window overruns
            assertTrue("window " + windows + " overran", clock.nowNs - opened <= 4 * MS);
            windows++;
        }
        assertFalse(steps.isActive());
        assertEquals("model", gl.calls.get(0));
        assertEquals("finish", gl.calls.get(gl.calls.size() - 1));
        assertEquals(2, gl.calls.stream().filter("part"::equals).count());
    }

    @Test
    public void sheetsDrainWhileTheyFitAndStopWhenTheyDoNot() {
        Clock clock = new Clock();
        PanelArtStaging staging = new PanelArtStaging();
        List<String> delivered = new ArrayList<>();
        int queued = 0;
        // Two slots, so two sheets queue without the loader side blocking
        for (int i = 0; i < PanelArtStaging.DEFAULT_SLOT_COUNT; i++) {
            PanelArtStaging.Slot slot = staging.acquireSlot();
            staging.acquirePrimaryBuffer(slot);
            final int n = i;
            assertTrue(staging.submit(slot, (buf, btn) -> {
                delivered.add("sheet " + n);
                clock.nowNs += 2 * MS;
            }));
            queued++;
        }
        assertEquals(2, queued);
        assertTrue(staging.hasPending());
        ArtDrainBudget b = budget(clock, ArtDrainBudget.STARVE_WINDOWS);
        // A sheet is expected at 2 ms: a 3 ms window takes one, not two
        b.openWindow(3 * MS);
        assertEquals(1, staging.drain(b));
        assertEquals(1, delivered.size());
        // The second was refused in that window, which counts it postponed once
        assertEquals(1, b.postponedWindows(ArtDrainBudget.PANEL_SHEET));
        // Nothing fits in a zero window, and the sheet waiting is postponed again
        b.openWindow(0L);
        assertEquals(0, staging.drain(b));
        assertEquals(2, b.postponedWindows(ArtDrainBudget.PANEL_SHEET));
        assertTrue(staging.hasPending());
        staging.cancel();
    }
}
