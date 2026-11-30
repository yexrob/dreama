package com.limelight.binding.video;

import java.nio.ByteBuffer;
import java.util.function.LongSupplier;

/**
 * A baked room on its way to the GPU a piece at a time, on the frame loop
 * thread, outside the displayed frame: the model in one piece, then each atlas
 * begun and sent in bands of at most {@link #PART_BYTES}, then a last piece
 * that puts every atlas into its slot together and builds the geometry. The
 * room only reads as ready on the native side once that last piece has run, so
 * nothing is ever drawn on half an atlas.
 *
 * <p>The model and the last piece are the two whose cost does not scale with a
 * byte cap (a parse and copy of the mesh, and the geometry build), so each only
 * ever runs first in its window, never on the end of one that has already spent
 * some of its budget, and like every piece only when the {@link ArtDrainBudget}
 * expects it to fit, or it has waited long enough to be starved.
 *
 * <p>Render thread only, apart from {@link #clear()} once that thread is done.
 */
final class RoomUploadSteps {

    /**
     * The most of an atlas one piece sends. On the measured upload rate of an
     * ASTC atlas on the XR2 (2.4 MB in 1.3 to 2.4 ms, outliers to 11 ms), about
     * 0.6 to 1 ms a piece, 4.6 ms at the worst seen.
     */
    static final int PART_BYTES = 1 << 20;

    // What a part reports, as the native side defines them
    static final int PART_FAILED = -1;
    static final int PART_DONE = 0;
    static final int PART_MORE = 1;

    /** The native calls, behind an interface so the order is testable on the JVM. */
    interface Gl {
        void uploadModel(int cell, ByteBuffer mesh, int meshBytes);

        boolean beginAtlas(int cell, int slot, ByteBuffer atlas);

        int uploadAtlasPart(ByteBuffer atlas, int maxBytes);

        boolean finish(int cell);

        void abandon();

        /** Called when the room upload fails permanently (begin/part/finish refused). */
        default void onFailed(int cell) {
        }
    }

    private static final int PHASE_MODEL = 0;
    private static final int PHASE_BEGIN = 1;
    private static final int PHASE_PART = 2;
    private static final int PHASE_FINISH = 3;

    private final Gl gl;
    private int cell;
    private ByteBuffer mesh;
    private int meshBytes;
    private ByteBuffer[] atlases;
    private int phase;
    private int slot;
    private boolean active;

    RoomUploadSteps(Gl gl) {
        this.gl = gl;
    }

    /**
     * A newly read room. Whatever of an older one was still going up is
     * dropped first, so the native side never holds parts of two.
     */
    void offer(int cell, ByteBuffer mesh, int meshBytes, ByteBuffer[] atlases) {
        if (active && phase != PHASE_MODEL) {
            gl.abandon();
        }
        this.cell = cell;
        this.mesh = mesh;
        this.meshBytes = meshBytes;
        this.atlases = atlases;
        this.phase = PHASE_MODEL;
        this.slot = 0;
        this.active = true;
    }

    boolean isActive() {
        return active;
    }

    /** The room's buffers it still holds, for the leak audit. */
    long heldBytes() {
        long bytes = mesh != null ? mesh.capacity() : 0L;
        if (atlases != null) {
            for (ByteBuffer atlas : atlases) {
                if (atlas != null) {
                    bytes += atlas.capacity();
                }
            }
        }
        return bytes;
    }

    /**
     * Drops the buffers without touching GL, for the session ending: the
     * native side frees any atlas still pending with the rest of its context.
     */
    void clear() {
        active = false;
        mesh = null;
        atlases = null;
    }

    /**
     * Runs pieces until the room is up or the clock reaches {@code deadlineNs},
     * each piece expected to cost nothing. A piece is only started before the
     * deadline, so the most a window runs past it is one piece. {@code
     * windowFresh} says nothing else has run in this window: then the first
     * piece runs whatever the clock says, and it is the only place the model or
     * the finish runs. The plain deadline, for a caller with no measurements.
     *
     * @return how many pieces ran
     */
    int run(long deadlineNs, boolean windowFresh, LongSupplier clock) {
        ArtDrainBudget budget = ArtDrainBudget.plain(clock);
        budget.openWindowUntil(deadlineNs);
        if (!windowFresh) {
            budget.ranElsewhere();
        }
        return run(budget);
    }

    /**
     * Runs pieces while {@code budget} lets the next one start, timing each so
     * its expectation follows what they cost.
     *
     * @return how many pieces ran
     */
    int run(ArtDrainBudget budget) {
        int pieces = 0;
        while (active) {
            int kind = kind();
            long units = phase == PHASE_MODEL || phase == PHASE_FINISH ? meshBytes : 1L;
            if (!budget.tryStart(kind, units, phase == PHASE_MODEL || phase == PHASE_FINISH)) {
                break;
            }
            long start = budget.now();
            piece();
            budget.ran(kind, units, budget.now() - start);
            pieces++;
        }
        return pieces;
    }

    private int kind() {
        switch (phase) {
            case PHASE_MODEL:
                return ArtDrainBudget.ROOM_MODEL;
            case PHASE_BEGIN:
                return ArtDrainBudget.ROOM_BEGIN;
            case PHASE_PART:
                return ArtDrainBudget.ROOM_PART;
            default:
                return ArtDrainBudget.ROOM_FINISH;
        }
    }

    private void piece() {
        switch (phase) {
            case PHASE_MODEL:
                gl.uploadModel(cell, mesh, meshBytes);
                mesh = null;
                slot = 0;
                phase = atlases.length > 0 ? PHASE_BEGIN : PHASE_FINISH;
                break;
            case PHASE_BEGIN:
                if (gl.beginAtlas(cell, slot, atlases[slot])) {
                    phase = PHASE_PART;
                } else {
                    // Refused, and already logged: the room cannot come up
                    // without it, so nothing more of it goes
                    stop();
                }
                break;
            case PHASE_PART: {
                int result = gl.uploadAtlasPart(atlases[slot], PART_BYTES);
                if (result == PART_MORE) {
                    break;
                }
                if (result != PART_DONE) {
                    stop();
                    break;
                }
                // The atlas's buffer is not needed once it is all on the GPU
                atlases[slot] = null;
                slot++;
                phase = slot < atlases.length ? PHASE_BEGIN : PHASE_FINISH;
                break;
            }
            case PHASE_FINISH: {
                int finishCell = cell;
                boolean committed = gl.finish(finishCell);
                clear();
                if (!committed) {
                    gl.onFailed(finishCell);
                }
                break;
            }
            default:
                throw new IllegalStateException("room upload phase " + phase);
        }
    }

    private void stop() {
        int failedCell = cell;
        gl.abandon();
        clear();
        gl.onFailed(failedCell);
    }
}
