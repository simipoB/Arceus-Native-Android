# The NVN replay layer (dm/gfx/nvn: nvn_vk.c and what it needs) built for x86-64 Linux, so PC tools can run the game's real Vulkan replay headless (Mesa lavapipe in WSL,
# or any Vulkan driver the loader finds; VK_INSTANCE_LAYERS / VK_LOADER_* / VK_ICD_FILENAMES apply as for any Vulkan program, DM_VK_DEVICE picks the device).
#   make GAME=<engine title ID> VULKAN_INC=<folder holding vulkan/vulkan.h> [GLSLC=<glslc>]        (run from dm/pc; build.sh finds both)
# Outputs in out/pc-<GAME>/: libnvnvk.a (the replay layer + compat + host stand-ins, pc_host.c), golden_play (the golden-frame player), golden_synth (a frame made
# on the PC through the replay with the recorder on: the player's round-trip test). The Android build's compat header is arm64-only; this one is compat/pc_compat.h.
GAME ?= 01008DB008C2C000
CC ?= gcc
GLSLC ?= glslc
OUT ?= out/pc-$(GAME)
GAME_DIRS := $(shell python3 ../games/game.py dirs $(GAME))
GEN = $(OUT)/gen/game_profile.h
NVN = ../gfx/nvn
CFLAGS = -O2 -g -fPIC -MMD -MP -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-format -Wno-misleading-indentation -fno-omit-frame-pointer \
         -include compat/pc_compat.h -Icompat $(if $(VULKAN_INC),-I$(VULKAN_INC)) -I$(NVN) -I$(NVN)/include -I$(OUT)/gen $(addprefix -I,$(GAME_DIRS))
LIBSRC = $(NVN)/nvn_vk.c $(NVN)/gfx_state.c $(NVN)/nvn_spv.c $(NVN)/nvn_tex.c $(NVN)/nvn_dirty.c $(NVN)/framecap_zip.c $(NVN)/golden_rec.c \
         $(filter-out ../gfx/tex/nvn_fmt_mtl.c ../gfx/tex/tex_prefill.c,$(wildcard ../gfx/tex/*.c)) pc_host.c zfg_none.c
LIBOBJ = $(patsubst %.c,$(OUT)/obj/%.o,$(notdir $(LIBSRC)))
LIBS = -lz -lm -ldl -lpthread -lstdc++
CXX ?= g++
MO = ../third_party/meshoptimizer
MOOBJ = $(OUT)/obj/mo_vcacheoptimizer.o $(OUT)/obj/mo_allocator.o
$(OUT)/obj/mo_%.o: $(MO)/%.cpp $(MO)/meshoptimizer.h
	@mkdir -p $(dir $@); $(CXX) -std=c++17 -O2 -fPIC -fno-exceptions -fno-rtti -c $< -o $@
vpath %.c $(NVN) ../gfx/tex . ../gfx/golden

all: $(OUT)/libnvnvk.a $(OUT)/golden_play $(OUT)/golden_synth
$(GEN): $(wildcard ../games/*/game.tsv) ../games/game.py
	@mkdir -p $(dir $@); python3 ../games/game.py header $(GAME) $@
$(OUT)/obj/%.o: %.c $(GEN)
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) -c $< -o $@
$(OUT)/obj/nvn_vk.o: $(NVN)/golden_vk.inc
$(OUT)/libnvnvk.a: $(LIBOBJ) $(MOOBJ)
	rm -f $@; ar rcs $@ $^
$(OUT)/golden_play: $(OUT)/obj/golden_play.o $(OUT)/libnvnvk.a
	$(CC) -o $@ $^ $(LIBS)
# The synthetic frame's shaders: GLSL compiled at build time (SPIR-V 1.0, Vulkan 1.0 environment); their reflection (.vkr) is written by golden_synth itself
SYNTH_SH = $(patsubst ../gfx/golden/synth/%,$(OUT)/synth/%.spv,$(wildcard ../gfx/golden/synth/*.vert ../gfx/golden/synth/*.frag ../gfx/golden/synth/*.comp))
$(OUT)/synth/%.spv: ../gfx/golden/synth/%
	@mkdir -p $(dir $@); $(GLSLC) --target-env=vulkan1.0 -o $@ $<
$(OUT)/golden_synth: $(OUT)/obj/golden_synth.o $(OUT)/libnvnvk.a $(SYNTH_SH)
	$(CC) -o $@ $(OUT)/obj/golden_synth.o $(OUT)/libnvnvk.a $(LIBS)
# The native renderer (dm/gfx/native, a separate backend over the same mtl_* API): libnr.a and golden_play_native, the same player drawing through it.
#   bash build.sh native        (not part of 'all': the old engine's tools build whatever state dm/gfx/native is in)
# Until dm/gfx/native/nr_api.c exists, nr_stub.c stands in for it (builds, draws nothing).
NR = ../gfx/native
NRSRC = $(wildcard $(NR)/*.c) $(if $(wildcard $(NR)/nr_api.c),,nr_stub.c)
NROBJ = $(patsubst %.c,$(OUT)/nobj/%.o,$(notdir $(NRSRC)))
NRHELP = $(filter-out $(OUT)/obj/nvn_vk.o $(OUT)/obj/golden_rec.o,$(LIBOBJ))
# (NRHELP: nvn_spv, nvn_tex, nvn_dirty, framecap_zip, tex/, pc_host; nothing in them needs the old engine)
$(OUT)/nobj/%.o: $(NR)/%.c $(GEN)
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) -I$(NR) -c $< -o $@
$(OUT)/nobj/nr_stub.o: nr_stub.c $(GEN)
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) -c $< -o $@
$(OUT)/libnr.a: $(NROBJ) $(NRHELP) $(MOOBJ)
	rm -f $@; ar rcs $@ $^
$(OUT)/golden_play_native: $(OUT)/obj/golden_play.o $(OUT)/libnr.a
	$(CC) -o $@ -Wl,-u,nr_sgsr_up $^ $(LIBS)   # (-u: nr.h declares nr_sgsr_* weak, and a weak reference alone does not take nr_sgsr.o out of the archive)
native: $(OUT)/golden_play_native
# golden_play_gr: the same player through the game renderer's executor (dm/gfx/gr: gr_exec.c, gr_vk.c) on the native renderer (gr_shim.c in place of nr_shim.c)
#   bash build.sh gr
GR = ../gfx/gr
GRSRC = $(GR)/gr_exec.c $(GR)/gr_vk.c
GROBJ = $(patsubst %.c,$(OUT)/grobj/%.o,$(notdir $(GRSRC))) $(OUT)/grobj/gr_shim.o
NRNOSHIM = $(filter-out $(OUT)/nobj/nr_shim.o,$(NROBJ))
$(OUT)/grobj/%.o: $(GR)/%.c $(GEN) $(wildcard $(GR)/*.h) $(NR)/nr.h
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) -I$(NR) -I$(GR) -c $< -o $@
$(OUT)/grobj/gr_shim.o: gr_shim.c $(GEN) $(NR)/nr.h
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) -I$(NR) -c $< -o $@
$(OUT)/golden_play_gr: $(OUT)/obj/golden_play.o $(GROBJ) $(NRNOSHIM) $(NRHELP) $(MOOBJ)
	$(CC) -o $@ $^ $(LIBS)
gr: $(OUT)/golden_play_gr
# gr_frames: many live frames shaped like the game's through gr (dm/gfx/golden/gr_frames.c): what gr leaves out between frames, and its time a frame
#   bash build.sh frames
$(OUT)/gr_frames: $(OUT)/obj/gr_frames.o $(GROBJ) $(NRNOSHIM) $(NRHELP) $(MOOBJ) $(SYNTH_SH)
	$(CC) -o $@ $(filter-out %.spv,$^) $(LIBS)
frames: $(OUT)/gr_frames
clean:
	rm -rf $(OUT)
-include $(wildcard $(OUT)/obj/*.d $(OUT)/nobj/*.d)
.PHONY: all clean native gr frames
