# Builds and runs the tests for the renderer modules that have no GL, OpenXR
# or Android in them, with whatever C compiler the machine has.
#
#     make -C app/src/test/cpp test

CC ?= cc
CFLAGS ?= -std=gnu11 -Wall -Werror -O1 -g
SRC := ../../main/jni/xr-renderer
AUDIO := ../../main/jni/xr-audio
INCLUDES := -Istubs -I$(SRC)
OUT := build

TESTS := $(OUT)/test_math $(OUT)/test_depthmap $(OUT)/test_depthalign $(OUT)/test_gated_replay \
         $(OUT)/test_atlas $(OUT)/test_roommesh $(OUT)/test_swapchain \
         $(OUT)/test_layout $(OUT)/test_audio $(OUT)/test_rate $(OUT)/test_gate \
         $(OUT)/test_pinch $(OUT)/test_notice $(OUT)/test_glow $(OUT)/test_grade \
         $(OUT)/test_keys $(OUT)/test_controller $(OUT)/test_headaim $(OUT)/test_gamepad \
         $(OUT)/test_screen_ctrl $(OUT)/test_palette $(OUT)/test_overlay \
         $(OUT)/test_passthrough_window $(OUT)/test_multiscreen \
         $(OUT)/test_immersive $(OUT)/test_hand $(OUT)/test_pointer

# The FFmpeg decoder's channel matrix against a real libswresample, where the
# machine has one (brew install ffmpeg, apt install libswresample-dev)
FFMPEG_AUDIO := ../../main/jni/ffmpeg-audio
SWR_FLAGS := $(shell pkg-config --cflags --libs libswresample libavutil 2>/dev/null)
ifneq ($(SWR_FLAGS),)
TESTS += $(OUT)/test_swr_matrix
endif

.PHONY: test clean hand-preview palette-hold-preview replay shaders

test: $(TESTS)
	@for t in $(TESTS); do ./$$t || exit 1; done
ifeq ($(SWR_FLAGS),)
	@echo "swr_matrix: skipped, no libswresample (pkg-config)"
endif
	@$(MAKE) --no-print-directory shaders

# Compiles every shader in xr_shaders.c with glslangValidator (brew install
# glslang), which refuses what the Adreno driver refuses, such as a reserved
# word used as a name
GLSLANG := $(shell command -v glslangValidator 2>/dev/null)
shaders: $(SRC)/xr_shaders.c $(SRC)/xr_shaders.h shader_dump.c
ifeq ($(GLSLANG),)
	@echo "shaders: skipped, no glslangValidator (brew install glslang)"
else
	@mkdir -p $(OUT)/shaders
	@grep -o 'extern const char\* const [A-Z0-9_]*' $(SRC)/xr_shaders.h \
		| awk '{n=$$NF; e=(n ~ /VERT/) ? "vert" : "frag"; \
		        printf "    bad |= dump(argv[1], \"%s.%s\", %s);\n", n, e, n}' \
		> $(OUT)/shader_list.inc
	@$(CC) $(CFLAGS) $(INCLUDES) -o $(OUT)/shader_dump shader_dump.c $(SRC)/xr_shaders.c
	@rm -f $(OUT)/shaders/*
	@./$(OUT)/shader_dump $(OUT)/shaders
	@n=0; for f in $(OUT)/shaders/*; do \
		$(GLSLANG) "$$f" > $(OUT)/shaders/.log 2>&1 || { echo "shader $$f:"; cat $(OUT)/shaders/.log; exit 1; }; \
		n=$$((n+1)); \
	done; echo "shaders: $$n compiled"
endif

$(OUT)/test_math: test_math.c check.h $(SRC)/xr_math.c $(SRC)/xr_math.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_math.c $(SRC)/xr_math.c -lm

$(OUT)/test_immersive: test_immersive.c check.h $(SRC)/xr_immersive_math.c \
                       $(SRC)/xr_immersive_math.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_immersive.c $(SRC)/xr_immersive_math.c -lm

$(OUT)/test_depthmap: test_depthmap.c check.h $(SRC)/xr_depthmap.c $(SRC)/xr_depthmap.h \
                      $(SRC)/xr_shaders.c $(SRC)/xr_shaders.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_depthmap.c $(SRC)/xr_depthmap.c $(SRC)/xr_shaders.c -lm

$(OUT)/test_depthalign: test_depthalign.c check.h $(SRC)/xr_depthalign.c $(SRC)/xr_depthalign.h \
                        $(SRC)/xr_depthmap.c $(SRC)/xr_depthmap.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_depthalign.c $(SRC)/xr_depthalign.c $(SRC)/xr_depthmap.c -lm

# Dreama Host's 逐帧 depth through the real gated ring, in the headset's start
# and loop order: synthetic arrivals and the ones recorded from a Mac (data/)
$(OUT)/test_gated_replay: test_gated_replay.c gated_replay.c check.h $(SRC)/xr_depthalign.c \
                          $(SRC)/xr_depthalign.h $(SRC)/xr_depthmap.c $(SRC)/xr_depthmap.h \
                          $(SRC)/xr_shared.h data/dreama_host_1080p60.trace
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_gated_replay.c $(SRC)/xr_depthalign.c $(SRC)/xr_depthmap.c -lm

# Replays any recorded trace (DreamaHostAppInteropTest, DREAMA_INTEROP_TRACE_OUT):
#     make -C app/src/test/cpp replay TRACE=/path/to/trace [HZ=72 DECODE_MS=6 READY=1]
HZ ?= 72
DECODE_MS ?= 6
READY ?= 1
$(OUT)/gated_replay: gated_replay.c $(SRC)/xr_depthalign.c $(SRC)/xr_depthalign.h $(SRC)/xr_depthmap.c \
                     $(SRC)/xr_depthmap.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ gated_replay.c $(SRC)/xr_depthalign.c $(SRC)/xr_depthmap.c -lm

replay: $(OUT)/gated_replay
	@test -n "$(TRACE)" || (echo "make replay TRACE=/path/to/trace" && exit 2)
	./$(OUT)/gated_replay "$(TRACE)" $(HZ) $(DECODE_MS) $(READY)

# Reads the atlases that ship as well, relative to this directory
$(OUT)/test_atlas: test_atlas.c check.h $(SRC)/xr_atlas.c $(SRC)/xr_atlas.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_atlas.c $(SRC)/xr_atlas.c -lm

# Reads the room meshes that ship as well, relative to this directory
$(OUT)/test_roommesh: test_roommesh.c check.h $(SRC)/xr_roommesh.c $(SRC)/xr_roommesh.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_roommesh.c $(SRC)/xr_roommesh.c -lm

# Swapchain session-kind gating, ledger accounting, and stereo-upgrade retry
$(OUT)/test_swapchain: test_swapchain.c check.h $(SRC)/xr_swapchain_budget.c \
                       $(SRC)/xr_swapchain_budget.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_swapchain.c $(SRC)/xr_swapchain_budget.c -lm

# The hover zones, the stand in, the Room tab's lanes and the 3D tab's track
# and presets, with the screen maths the stand in is hit tested through
$(OUT)/test_layout: test_layout.c check.h $(SRC)/xr_layout.c $(SRC)/xr_layout.h $(SRC)/xr_math.c \
                    $(SRC)/xr_math.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_layout.c $(SRC)/xr_layout.c $(SRC)/xr_math.c -lm

# The display refresh rate choice, the frame budget that steps it down, and
# the depth rate governor and capture gate spent before it
$(OUT)/test_rate: test_rate.c check.h $(SRC)/xr_rate.c $(SRC)/xr_rate.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_rate.c $(SRC)/xr_rate.c -lm

# Who may point, the controllers' own clocks and the gaze bridge
$(OUT)/test_gate: test_gate.c check.h $(SRC)/xr_gate.c $(SRC)/xr_gate.h $(SRC)/xr_math.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_gate.c $(SRC)/xr_gate.c -lm

# Where a hand's pinch comes from and when it presses, the triple pinch that
# locks the hands, and the drag the eyes start
$(OUT)/test_pinch: test_pinch.c check.h $(SRC)/xr_pinch.c $(SRC)/xr_pinch.h $(SRC)/xr_math.c \
                   $(SRC)/xr_math.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_pinch.c $(SRC)/xr_pinch.c $(SRC)/xr_math.c -lm

# The panels' fades and the splash's timing
$(OUT)/test_notice: test_notice.c check.h $(SRC)/xr_notice.c $(SRC)/xr_notice.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_notice.c $(SRC)/xr_notice.c -lm

# The glow's steady luma, its roll off along a dark edge and the edge pass
# built from them
$(OUT)/test_glow: test_glow.c check.h $(SRC)/xr_glow.c $(SRC)/xr_glow.h $(SRC)/xr_math.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_glow.c $(SRC)/xr_glow.c -lm

# The picture grade: its lanes, the identity at the ticks, the clamp and a
# pixel worked by hand
$(OUT)/test_grade: test_grade.c check.h $(SRC)/xr_grade.c $(SRC)/xr_grade.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_grade.c $(SRC)/xr_grade.c -lm

# The keyboard's sheets and the Ctrl, Alt and Win it holds
$(OUT)/test_keys: test_keys.c check.h $(SRC)/xr_keys.c $(SRC)/xr_keys.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_keys.c $(SRC)/xr_keys.c -lm

# When the ray's beam is drawn, when a controller's model is, and where the
# model goes
$(OUT)/test_controller: test_controller.c check.h $(SRC)/xr_controller.c $(SRC)/xr_controller.h \
                        $(SRC)/xr_math.c $(SRC)/xr_math.h $(SRC)/xr_gate.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_controller.c $(SRC)/xr_controller.c $(SRC)/xr_math.c -lm

# The head turning the mouse, the frames it drops, and the controller's
# pointer moving the mouse by how far its point moves
$(OUT)/test_headaim: test_headaim.c check.h $(SRC)/xr_headaim.c $(SRC)/xr_headaim.h $(SRC)/xr_shared.h \
                     $(SRC)/xr_math.c $(SRC)/xr_math.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_headaim.c $(SRC)/xr_headaim.c $(SRC)/xr_math.c -lm

# The controllers as one pad: the mapping, the dead zones, what is held back
# and the switch between the pad and the pointer
$(OUT)/test_gamepad: test_gamepad.c check.h $(SRC)/xr_gamepad.c $(SRC)/xr_gamepad.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_gamepad.c $(SRC)/xr_gamepad.c -lm

# Local-playback screen control state machine (§6.4), continuous curvature,
# coaxial curved strip geometry, and §6.5 layer budget checks
$(OUT)/test_screen_ctrl: test_screen_ctrl.c check.h $(SRC)/xr_screen_ctrl.c $(SRC)/xr_screen_ctrl.h \
                         $(SRC)/xr_math.c $(SRC)/xr_math.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_screen_ctrl.c $(SRC)/xr_screen_ctrl.c $(SRC)/xr_math.c -lm

# Controller-mounted & pinnable VR Quick Palette spatial math, pose filter,
# edge deadzone, hover hysteresis, grip/hand drag, and fade/dimming (§6.3-§6.5)
$(OUT)/test_palette: test_palette.c check.h hand_bounds.c hand_bounds.h \
                     $(SRC)/xr_palette.c $(SRC)/xr_palette.h \
                     $(SRC)/xr_hand.c $(SRC)/xr_hand.h $(SRC)/xr_roommesh.c $(SRC)/xr_roommesh.h \
                     $(SRC)/xr_math.c $(SRC)/xr_math.h $(SRC)/xr_shared.h \
                     $(SRC)/xr_screen_ctrl.c $(SRC)/xr_screen_ctrl.h $(SRC)/xr_immersive_math.h \
                     ../../main/assets/models/controller.room ../../main/assets/models/hand.mesh
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_palette.c hand_bounds.c $(SRC)/xr_palette.c $(SRC)/xr_hand.c \
		$(SRC)/xr_roommesh.c $(SRC)/xr_screen_ctrl.c $(SRC)/xr_math.c -lm

# Shared G4/G3 curved overlay surface geometry, layered-float depth math,
# 64-bin depth histogram 98th percentile, and §6.5 layer budget accounting
$(OUT)/test_overlay: test_overlay.c check.h $(SRC)/xr_overlay.c $(SRC)/xr_overlay.h \
                     $(SRC)/xr_palette.c $(SRC)/xr_palette.h \
                     $(SRC)/xr_pointer_geom.c $(SRC)/xr_pointer_geom.h \
                     $(SRC)/xr_screen_ctrl.c $(SRC)/xr_screen_ctrl.h \
                     $(SRC)/xr_math.c $(SRC)/xr_math.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_overlay.c $(SRC)/xr_overlay.c $(SRC)/xr_palette.c \
		$(SRC)/xr_pointer_geom.c $(SRC)/xr_screen_ctrl.c $(SRC)/xr_math.c -lm

# World-locked passthrough window geometry, feather alpha, STAGE/LOCAL recentre,
# blend-mode gating, post-commit button swallow, edit cancel semantics,
# controller bottom-offset bounds, 3D ray/box volume, head fade, and hand fade
$(OUT)/test_passthrough_window: test_passthrough_window.c check.h \
                                $(SRC)/xr_passthrough_window.c $(SRC)/xr_passthrough_window.h \
                                $(SRC)/xr_controller.c $(SRC)/xr_controller.h \
                                $(SRC)/xr_roommesh.c $(SRC)/xr_roommesh.h \
                                $(SRC)/xr_screen_ctrl.c $(SRC)/xr_screen_ctrl.h \
                                $(SRC)/xr_math.c $(SRC)/xr_math.h $(SRC)/xr_shared.h \
                                ../../main/assets/models/controller.room
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_passthrough_window.c \
		$(SRC)/xr_passthrough_window.c $(SRC)/xr_controller.c \
		$(SRC)/xr_roommesh.c $(SRC)/xr_screen_ctrl.c $(SRC)/xr_math.c -lm

# Dreama Host multi-screen arc/row layout (1..16 screens), per-screen placement overrides,
# recentre, ray hit picking with overlap/handles, back-to-front ordering, and 16-layer budget
$(OUT)/test_multiscreen: test_multiscreen.c check.h $(SRC)/xr_multiscreen.c $(SRC)/xr_multiscreen.h \
                         $(SRC)/xr_layout.c $(SRC)/xr_layout.h \
                         $(SRC)/xr_overlay.c $(SRC)/xr_overlay.h \
                         $(SRC)/xr_palette.c $(SRC)/xr_palette.h \
                         $(SRC)/xr_pointer_geom.c $(SRC)/xr_pointer_geom.h \
                         $(SRC)/xr_screen_ctrl.c $(SRC)/xr_screen_ctrl.h \
                         $(SRC)/xr_math.c $(SRC)/xr_math.h $(SRC)/xr_swapchain_budget.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_multiscreen.c $(SRC)/xr_multiscreen.c \
		$(SRC)/xr_layout.c $(SRC)/xr_overlay.c $(SRC)/xr_palette.c $(SRC)/xr_pointer_geom.c \
		$(SRC)/xr_screen_ctrl.c $(SRC)/xr_math.c -lm

# The audio module ships at -O2 and this test prints what its kernels cost, so
# it is built the way the app builds it
$(OUT)/test_audio: test_audio.c check.h $(AUDIO)/xr_audio.c $(AUDIO)/xr_audio.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -O2 $(INCLUDES) -I$(AUDIO) -o $@ test_audio.c $(AUDIO)/xr_audio.c -lm

$(OUT)/test_swr_matrix: test_swr_matrix.c check.h $(FFMPEG_AUDIO)/channel_matrix.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -I$(FFMPEG_AUDIO) -o $@ test_swr_matrix.c $(SWR_FLAGS) -lm

# The hands drawn for the controllers: the pose each input asks for, the
# smoothing, the skeleton and its skinning, the mesh, where the hand sits on
# the grip and how it fits round the bundled controller model, and the hand
# shader's depth cut
$(OUT)/test_hand: test_hand.c check.h hand_bounds.c hand_bounds.h $(SRC)/xr_hand.c $(SRC)/xr_hand.h $(SRC)/xr_math.c $(SRC)/xr_math.h \
                  $(SRC)/xr_palette.c $(SRC)/xr_palette.h $(SRC)/xr_screen_ctrl.c $(SRC)/xr_screen_ctrl.h \
                  $(SRC)/xr_roommesh.c $(SRC)/xr_roommesh.h $(SRC)/xr_shaders.c $(SRC)/xr_shaders.h \
                  ../../main/assets/models/controller.room ../../main/assets/models/hand.mesh
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_hand.c hand_bounds.c $(SRC)/xr_hand.c $(SRC)/xr_palette.c \
		$(SRC)/xr_screen_ctrl.c $(SRC)/xr_math.c $(SRC)/xr_roommesh.c \
		$(SRC)/xr_shaders.c -lm

# The ray and its dot drawn in the controller models' layer: how far the ray
# runs and how its light falls, where it ends round the viewer, its width far
# off, the ribbon, the dot, the near panels' cards, which layer draws the
# pointer, and the pass's shader
$(OUT)/test_pointer: test_pointer.c check.h $(SRC)/xr_pointer_geom.c $(SRC)/xr_pointer_geom.h \
                     $(SRC)/xr_palette.c $(SRC)/xr_palette.h $(SRC)/xr_screen_ctrl.c \
                     $(SRC)/xr_screen_ctrl.h $(SRC)/xr_math.c $(SRC)/xr_math.h $(SRC)/xr_shared.h \
                     $(SRC)/xr_shaders.c $(SRC)/xr_shaders.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ test_pointer.c $(SRC)/xr_pointer_geom.c $(SRC)/xr_palette.c \
		$(SRC)/xr_screen_ctrl.c $(SRC)/xr_math.c $(SRC)/xr_shaders.c -lm

# Pictures of the hands in each pose, drawn in software the way the headset
# draws them, with the bundled controller in hand for the fit. Not a test.
HAND_PREVIEW_DIR := ../../../build/hand-preview
PALETTE_HOLD_PREVIEW_DIR := ../../../build/palette-hold-preview
$(OUT)/hand_preview: hand_preview.c $(SRC)/xr_hand.c $(SRC)/xr_hand.h $(SRC)/xr_math.c $(SRC)/xr_math.h \
                     $(SRC)/xr_roommesh.c $(SRC)/xr_roommesh.h $(SRC)/xr_palette.c $(SRC)/xr_palette.h \
                     $(SRC)/xr_screen_ctrl.c $(SRC)/xr_screen_ctrl.h $(SRC)/xr_shared.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -O2 $(INCLUDES) -o $@ hand_preview.c $(SRC)/xr_hand.c $(SRC)/xr_math.c \
		$(SRC)/xr_roommesh.c $(SRC)/xr_palette.c $(SRC)/xr_screen_ctrl.c -lm

hand-preview: $(OUT)/hand_preview
	@mkdir -p $(HAND_PREVIEW_DIR)
	./$(OUT)/hand_preview $(HAND_PREVIEW_DIR) ../../main/assets/models/controller.room ../../main/assets/models/hand.mesh

palette-hold-preview: $(OUT)/hand_preview
	@mkdir -p $(PALETTE_HOLD_PREVIEW_DIR)
	./$(OUT)/hand_preview --palette-hold $(PALETTE_HOLD_PREVIEW_DIR) ../../main/assets/models/controller.room ../../main/assets/models/hand.mesh

clean:
	rm -rf $(OUT)
