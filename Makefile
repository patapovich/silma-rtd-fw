# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
#
# make BOARD=pcb800869 [DEBUG=1]                     the image of the board (only if every gate passes): every input its file names and
#                                                    the updater (build/pcb800869-dp-l1b/)
# make PARTS=-usb-c                                  an image with other parts than the file of the board names, to compare with or for the
#                                                    emulator: + or - and usb-c, vga, infrared, cec, dac, dout, linein (tools/target.py changed())
# make LAYOUT=l0                                     without the updater (spec/update/layout.md)
# make BOARD=pcb800869 [DEBUG=1] SILMA_CLK_RUN=0     on the crystal clock (HDMI alone)
# make BOARD=<board> PANEL=<panel>                   the image for another panel of hw/panels/ than the board's own (the first line of
#                                                    the board in hw/tested.conf), in build/<board>-<panel>/ (tools/target.py)
# make BOARD=pcb800869 ACCEPT_ID=XMP0133             the image also lights a panel that says it is XMP 0133, an id the panel's file
#                                                    does not have: build/<board>-id-XMP0133/ (spec/edp/panel_id.md)
# make BOARD=pcb800869 DEBUG=1 LAB=1                LAB image (SILMA_LAB=1, spec/edp/lab.md): DEBUG only, own folder
# make FORCE_FULL=1 [variant]                        clean full build: no stored build, no cached object, every
#                                                    gate (before every review and every bench flash: CONTRIBUTING.md)
# make host-test                                     host unit tests of lib/ (gcc + UBSan/ASan), the register model
#                                                    generator and its access helpers on SDCC
# make host-core                                     lib/ and the ready services on the host against tests/host/fake_ip/
# make host-cov                                      host-test with gcc --coverage (no sanitizers) in build/host-cov:
#                                                    coverage.tsv (lines / functions per file), uncovered.tsv
# make first BOARD=rtd2556t_97                       the first image for a new board (spec/first.md): build/first-<board>/
#                                                    CORE=1: with the core test, build/first-core-<board>/
#                                                    LEARN=1: the learner (spec/learn/README.md), build/first-learn-<board>/
# make link|trial BOARD=rtd2556t_97 [DEBUG=1]        the full firmware for such a board: compiled and linked; trial: also
#                                                    the gates and one file for the emulator, build/<variant>/trial/
# make trial-board BOARD=rtd2556t_97 [DEBUG=1]       the same image for the board itself, build/<variant>/trial-board/, if
#                                                    spec/chip/<chip>/trial.tsv allows every stand-in
# make regs                                          chip/<chip>/fields.h and sfr.h from spec/chip/<chip>/regs.tsv,
#                                                    every chip, and the register book docs/regbook/
# make compile-rl6432 [DEBUG=1 [LAB=1]]             svc/ and lib/ against chip/rl6432/ (compile check, gate chipcompile)
# make seq                                           chip/<chip>/seq_tables.c and .h from spec/chip/rl6492/seq/tables*.tsv, every chip
# make rxphy                                         chip/$(CHIP)/rxphy_bands.c and .h from spec/chip/rl6492/band_rows.tsv, chip/rl6432/rxphy_rows.c and .h
# make coef                                          chip/<chip>/scaler_coef.c and .h from spec/video/scaler_coef.tsv, every chip
# make dither                                        ip/colour/dither_tables.c and .h from spec/colour/dither_tables.tsv
# make curves                                        ip/colour/colour_curves.c and .h (+ host-test vectors) from spec/colour/curves.tsv
# make matrices                                      ip/colour/colour_matrices.c and .h (+ host-test vectors) from spec/colour/matrices.tsv
# make clean
# make edid                                          spec/edid_*.hex: the bytes of the board EDID, from spec/edid.tsv and the panel
# make audiocfg                                      tests/host/boards/audio_*/audio_cfg.h, the audio of the boards that are only compiled
# make boardgen                                     hw/README.md, the tables of what a file in hw/ can say. The C files of the boards need no command: every
#                                                    make makes them in build/board/<board>/ (tools/board_files.py)
# make audio-configs                                 compile check: DEBUG links with digital audio outputs, with a line-in and with no output,
#                                                    the images with the backlight on a PWM of the chip (BACKLIGHT=hw-pwm) and with infrared and CEC
# make modules                                       mk/modules.mk (the module lists) from spec/build/modules.tsv
#
# make gates [FORCE_GATES=1]                         gates only (FORCE_GATES=1: run them even if nothing changed)
# make sim-test [DEBUG=1] [LAB=1] [SILMA_CLK_RUN=0] the image in ucsim (smoke test, tick reads, sequencer POLL bounds)
# make gate-selftest                                 every gate must fail on an injected fault
# make cache-verify [CACHE_VERIFY_PCT=10]            recompile a random 10 % of the cached modules, compare bytes
# make tree-id                                       the source tree id that build reuse is keyed by
# make cache-clean                                   empty the build cache store
# make cache-test                                    the object cache's key against the real compiler, and plain make
#                                                    against builds from scratch (flags, toolchain, build id changes)
# make format [FILES=...]                            the pinned clang-format and the assembler layout in place (coding
#                                                    style; without the pinned version here: through the build host)
# make format-check [FILES=...]                      the same as a check: nothing changes, exit 1 on a finding
# make style                                         the style gate alone (gate style of make gates)
#
# Build cache (tools/build_cache/README.md): C modules come from a content-addressed object cache when the same
# preprocessed source, flags, source files and toolchain were compiled before (SILMA_CACHE=0: off), and 'make'
# restores a whole stored build of the same source tree, toolchain and variant (SILMA_REUSE=0: off). The store is
# SILMA_CACHE_DIR ($HOME/.cache/silma-build). make runs one job per core (SILMA_JOBS; a -jN given wins).
# The style gate keeps checkpatch's findings per file in the same store (tools/style/run_checkpatch.py; off with
# SILMA_CACHE=0, run and compared with FORCE_FULL=1).
#
# Outputs: build/<variant>/out/ (bank-0 binary, 1 MB image, sector list, manifest, and the linker's .noi, .map and
# .rst listings for the emulator and the bench tools). Variants: pcb800869 (release), pcb800869-debug,
# pcb800869-debug-lab, pcb800869-xtal (and their combinations). The toolchain is pinned in toolchain.lock; SDCC_BIN selects
# the SDCC installation.

# the compiler's programs: of the build host, else the ones ./silma build has fetched (tools/silmalib/compiler.py)
ifeq ($(origin SDCC_BIN),undefined)
SDCC_BIN := $(firstword $(wildcard /opt/sdcc/snap17339/sdcc/bin $(HOME)/.cache/silma-compiler/sdcc-4.6.5-17339/sdcc/bin) \
	/opt/sdcc/snap17339/sdcc/bin)
endif

DEBUG          ?= 0
LAB            ?= 0
SILMA_LAB      ?= $(LAB)
PARTS          ?=
SILMA_CLK_RUN  ?= 1
PYTHON         ?= python3
HOSTCC         ?= gcc
SILMA_CACHE     ?= 1
SILMA_REUSE     ?= 1
SILMA_CACHE_DIR ?= $(HOME)/.cache/silma-build
FORCE_FULL      ?= 0
SILMA_JOBS      ?= $(shell nproc 2>/dev/null || echo 1)

# the style gate is skipped only by ./silma build and in the gate self-test's cases of other gates (SILMA_STYLE_GATE=0); never in a
# FORCE_FULL build
ifeq ($(FORCE_FULL)$(SILMA_STYLE_GATE),10)
$(error FORCE_FULL=1 runs every gate: unset SILMA_STYLE_GATE (only ./silma build and the gate self-test set it to 0))
endif

# dry run (make -n): the wrappers below only print
DRYRUN := $(findstring n,$(firstword -$(MAKEFLAGS)))
# parallel make, one job per core, output grouped per target (unless -j is given, 'clean' runs among other goals, or
# the goal is the gate self-test, which runs its cases in parallel itself and prints as it goes)
ifeq ($(filter -j%,$(MAKEFLAGS))$(filter clean gate-selftest,$(MAKECMDGOALS)),)
MAKEFLAGS += -j$(SILMA_JOBS) --output-sync=target
endif

# What this build is for. The board: BOARD=, else the first one of hw/tested.conf. What it is stands in its file
# hw/boards/<board>.conf and nowhere else: chip (every chip path below is chip/$(CHIP)/), sound, way of dimming, first image only.
# Board and panel are a pair, and nothing of the board names the panel (design:panel-limits): PANEL= does, by the name of its file
# hw/panels/<panel>.conf; without it the build takes the panel of the board's first line in hw/tested.conf. Every C file and tool
# gets the pair from here: the C files by the folder PAIR_DIR of the files made for the pair (below), the tools by SILMA_BOARD and
# SILMA_PANEL (tools/target.py), the second one set for another pair than the board's own
TARGET := $(shell $(PYTHON) tools/target.py make '$(BOARD)' '$(PANEL)' '$(PARTS)')
ifeq ($(word 10,$(TARGET)),)
$(error no build for the board [$(BOARD)] with the panel [$(PANEL)]$(if $(PARTS), and PARTS=$(PARTS)) (tools/target.py says why, above))
endif
override BOARD := $(word 1,$(TARGET))
export SILMA_BOARD := $(BOARD)
CHIP       := $(word 2,$(TARGET))
BACKLIGHT  := $(word 4,$(TARGET))
FIRST_ONLY := $(if $(filter first,$(word 5,$(TARGET))),1)
override PANEL := $(word 6,$(TARGET))
PANEL_TRY := $(if $(filter other,$(word 7,$(TARGET))),$(PANEL))
# the board and chip whose never-write tables lie under those of every other one (tools/gen_never_write.py)
BASE_BOARD := $(word 8,$(TARGET))
BASE_CHIP  := $(word 9,$(TARGET))
# the parts that the board's file names (tools/target.py has(): hdmi, hdmi2, usb-c, vga, displayport, framemem): an image has
# the code of what its board has, and of nothing else (DEC-083). PARTS= asks for one with other parts, to compare with or for the emulator
BOARD_HAS  := $(wordlist 11,$(words $(TARGET)),$(TARGET))
export SILMA_PANEL := $(PANEL_TRY)
# What `make` makes when it is told nothing: the one image of the board, with every part of its file and the updater (LAYOUT=l1b,
# spec/update/layout.md). The images for a measurement have no room for the USB-C input and the updater, or never had them: LAB=1, the
# crystal clock, a board with a first image only. SILMA_DP = 1: the USB-C input (spec/dp/README.md); SILMA_VGA = 1: the analog one
NARROW := $(filter 1,$(SILMA_LAB) $(FIRST_ONLY))$(filter 0,$(SILMA_CLK_RUN))
# what these were until 2027-01-02 says the file of the board now: a command line that still has one is taken when it names what the image
# has anyway, and stops when it does not, for it asks for another image
comma := ,
was_switch = $(if $(filter-out undefined default file,$(origin $(1))),$(if $(filter-out $(2),$(or $($(1)),empty)),$(error $(1)=$($(1)) is \
	no choice of the build: hw/boards/$(BOARD).conf says what the image has. PARTS= makes one with other parts: $(3))))
$(foreach v,DP SILMA_DP,$(call was_switch,$v,$(if $(NARROW),0,$(if $(filter usb-c,$(BOARD_HAS)),1,0)),$(if $(filter usb-c,$(BOARD_HAS)),$(if \
	$(NARROW),none with LAB=1 or the crystal clock has the USB-C input,PARTS=-usb-c),none has it where that file names no USB-C input)))
$(foreach v,VGA SILMA_VGA,$(call was_switch,$v,$(if $(filter vga,$(BOARD_HAS)),1,0),PARTS=$(if $(filter usb-c,$(BOARD_HAS)),-usb-c$(comma))+vga))
$(call was_switch,AUDIO,$(word 3,$(TARGET)),PARTS=-dac$(comma)+dout or PARTS=+linein or PARTS=-dac)
override SILMA_DP  := $(if $(NARROW),0,$(if $(filter usb-c,$(BOARD_HAS)),1,0))
override SILMA_VGA := $(if $(filter vga,$(BOARD_HAS)),1,0)
# The files made for the boards, in build/board/<board>/ (tools/board_files.py: pins, wiring, keys, menu, flash places, EDID, panel
# profile), before make looks at its sources; BOARDS = the boards of the firmware. The goals named here need none of them, and make
# regs and make consts write headers that their generators read
MADE := build/board
BDIR := $(MADE)/$(BOARD)
NO_BOARD_FILES := $(if $(filter-out clean cache-clean tree-id format format-check modules regs consts,$(or $(MAKECMDGOALS),all)),,1)
ifeq ($(NO_BOARD_FILES),)
BOARDS := $(shell $(PYTHON) tools/board_files.py)
ifeq ($(BOARDS),)
$(error the files of the boards could not be made (tools/board_files.py says why, above))
endif
endif
# one more panel id for this image, the line "accept panel id" of the owner's silma.conf (design:panel-id). Not from the environment:
# an image that takes another panel is asked for by name
ACCEPT_ID :=
ifneq ($(ACCEPT_ID),)
ACCEPT_NUMBER := $(shell $(PYTHON) tools/target.py accept $(PANEL) $(ACCEPT_ID))
ifneq ($(words $(ACCEPT_NUMBER)),1)
$(error no image for the panel $(PANEL) that also takes the id [$(ACCEPT_ID)] (tools/target.py says why, above))
endif
endif
PAIR_FILES := hw/tested.conf spec/panel/panels.tsv hw/panels/$(PANEL).conf hw/boards/$(BOARD).conf tools/target.py \
	tools/silmalib/conf.py tools/silmalib/values.py hw/schema.conf
# a board with only a first image yet (FIRST_ONLY = 1: the status in its file is not "works"): no DP or HDCP files and no driver for every block, so
# there is no normal image of the full firmware for it. Three goals build that firmware: link compiles and links the full
# module list and stops there, trial also runs the gates and makes one file for the emulator, with nothing in it that a
# writer takes, and trial-board makes the writer's files from that one, if the board's trial table allows every stand-in. A
# file the board does not have yet comes from the board of STANDIN=, if make is given one (without it a missing file
# stops the compile), and the blocks of a die without a driver yet are stand-ins that report a fault (docs/porting-guide.md,
# "The trial image")
ifeq ($(FIRST_ONLY),1)
ifneq ($(filter-out first loader link trial trial-board,$(if $(MAKECMDGOALS),$(MAKECMDGOALS),all)),)
$(error board $(BOARD) has a first image only: make first BOARD=$(BOARD) (spec/first.md); the full firmware for the emulator: make trial BOARD=$(BOARD))
endif
else ifneq ($(filter trial trial-board,$(MAKECMDGOALS)),$(if $(filter 1,$(SILMA_VGA)),$(filter trial,$(MAKECMDGOALS))))
$(error make trial is for a board whose file does not say status = works: board $(BOARD) has real images)
endif
# the kind of audio output (the line audio of the board's file: dac, dout, none; design:audio). With another sound by PARTS= (-dac, +dout,
# +linein) the image gets the compile-only description tests/host/boards/audio_<kind>/ in place of the board's own (own build folder,
# `make audio-configs`): a check that the audio modules do not depend on this board's DAC, never an image for a board
override AUDIO := $(word 3,$(TARGET))
AUDIO_TRY := $(if $(filter other,$(word 10,$(TARGET))),$(AUDIO))
AUDIO_DIR := $(if $(AUDIO_TRY),tests/host/boards/audio_$(AUDIO_TRY),$(BDIR))
# how the backlight dims (hw-pwm: the board's file has a pin "backlight dimming" that no option goes with, else soft-pwm; spec/backlight.md BLD.METHOD). BACKLIGHT= on the command line
# builds the board with the other method in a build folder of its own: for a board changed for it
ifneq ($(filter-out soft-pwm hw-pwm,$(BACKLIGHT))$(words $(BACKLIGHT)),1)
$(error BACKLIGHT must be soft-pwm or hw-pwm)
endif
BL_TRY := $(if $(filter command%,$(origin BACKLIGHT)),$(filter-out soft-pwm,$(BACKLIGHT)))
POLICY_HDRS  = lib/mode_policy.h lib/policy_limits.h $(PAIR_DIR)/panel_policy.h

# a LAB image is never a release image (spec/edp/lab.md, build rules)
ifeq ($(SILMA_LAB),1)
ifneq ($(DEBUG),1)
$(error LAB=1 (SILMA_LAB=1) needs DEBUG=1: a LAB image is never a release image (spec/edp/lab.md))
endif
ifeq ($(wildcard spec/chip/$(CHIP)/debug/edp/debug_poke_allow_lab.tsv),)
$(error LAB=1: the chip $(CHIP) has no table of what a LAB image may write (spec/edp/lab.md))
endif
endif

# the analog input (spec/vga/README.md "Builds") is in the images of a board whose file names the port (hw/boards/<board>.conf: vga_cfg.h
# is then among the files made for it). For any other board PARTS=+vga builds with the description of a port that does not exist
# (tests/host/boards/vga_emu/) and only for the emulator, `make trial PARTS=-usb-c,+vga`
VGA_OWN := $(wildcard $(BDIR)/vga_cfg.h)
ifeq ($(SILMA_VGA),1)
ifneq ($(NARROW),)
$(error the analog input goes with no LAB=1 or crystal clock, and with no board that has a first image only: PARTS=-vga (spec/vga/README.md))
endif
ifeq ($(VGA_OWN),)
ifneq ($(filter-out link gates trial stand-ins,$(if $(MAKECMDGOALS),$(MAKECMDGOALS),all)),)
$(error the file of the board $(BOARD) names no analog input, so an image with one is for the emulator alone: make trial PARTS=$(PARTS) (spec/vga/README.md "Builds"))
endif
endif
endif
# the frame memory in the chip's package (spec/board/rtd2556t_97.md "Frame memory"): in the images of a board whose file says
# frame memory = used, and in no other; a board of which that is not known has a file without the line. Its registers open by a second table of
# the board, on purpose: a wrong line in the file alone opens nothing. When no memory answers, the image goes on without. The parts of
# an image that it was never made to work with go without it
ifneq ($(origin FRAMEMEM)$(origin SILMA_FRAMEMEM),undefinedundefined)
$(error FRAMEMEM= is no choice of the build: the line frame memory of hw/boards/$(BOARD).conf says it)
endif
MEM_NEVER := $(filter 1,$(SILMA_VGA) $(SILMA_DP) $(SILMA_LAB))$(filter 0,$(SILMA_CLK_RUN))
MEM_ON    := $(if $(MEM_NEVER),,$(filter framemem,$(BOARD_HAS)))
MEM_NW    := $(if $(MEM_ON),$(wildcard spec/board/$(BOARD)_mem_never_write.tsv))
ifneq ($(if $(MEM_ON),$(or $(MEM_NW),none)),$(MEM_NW))
$(error hw/boards/$(BOARD).conf says frame memory = used, and there is no table spec/board/$(BOARD)_mem_never_write.tsv)
endif
VGA_DIR := $(if $(filter 1,$(SILMA_VGA)),$(if $(VGA_OWN),$(BDIR),tests/host/boards/vga_emu))
# 1: the image can receive the second HDMI connector of its board (lib/hdmi2_image.h HDMI2_IMAGE; its files: the condition `hdmi2` of
# spec/build/modules.tsv)
HDMI2_ON := $(if $(MEM_NW),$(if $(filter hdmi2,$(BOARD_HAS)),1))

# flash layout (spec/update/layout.md): l0 = the image's home bank is bank 0; l1b = home
# bank 1 behind the fixed loader of bank 0, the HDCP key sector at 0xBF000 (decision D16). Own folder (-l1b); an
# l1b image is written to a board only after the key move (spec/update/keys.md, UP.L1B.ORDER)
LAYOUT ?= $(if $(NARROW)$(filter 01,$(SILMA_DP)$(SILMA_VGA)),l0,l1b)
ifneq ($(filter-out l0 l1b,$(LAYOUT))$(words $(LAYOUT)),1)
$(error LAYOUT must be l0 or l1b (spec/update/layout.md))
endif
# LOADER_BIN=FILE (LAYOUT=l1b only): the loader bank of `make loader` (tools/ldr_pack.py); the packer adds it as bank 0
# (UP.R.PACK). Without it an l1b build packs banks 1-7 only (a board with the loader keeps its bank 0)
LOADER_BIN ?=
ifneq ($(LOADER_BIN),)
ifneq ($(LAYOUT),l1b)
$(error LOADER_BIN belongs to LAYOUT=l1b (bank 0 is the image in layout l0))
endif
endif
# The frames of the functions at shared places (tools/frame_overlay.py, docs/banking.md "Frames at shared places"): a chip
# fact, row frames_shared of its boot.tsv. FRAMES=0 or 1 the other way than the chip's: an image to compare with, own folder
FRAMES_OWN := $(if $(filter yes,$(shell $(PYTHON) tools/board_spec.py frames $(CHIP))),1,0)
FRAMES ?= $(FRAMES_OWN)
ifneq ($(filter-out 0 1,$(FRAMES))$(words $(FRAMES)),1)
$(error FRAMES must be 0 or 1)
endif
ifeq ($(SILMA_DP)-$(SILMA_VGA),1-1)
ifneq ($(DEBUG)$(LAYOUT)$(FRAMES),0l1b1)
$(error three inputs in one image, USB-C and the analog one beside HDMI, is a release image of the layout L1b with FRAMES=1: no other has the room, PARTS=-usb-c or PARTS=-vga (spec/vga/README.md "Builds"))
endif
endif
PARTS_TRY := $(subst -cec,-no-cec,$(subst -infrared,-no-infrared,$(filter %infrared %cec,$(subst $(comma), ,$(PARTS)))))
VARIANT := $(BOARD)$(if $(filter 1,$(DEBUG)),-debug)$(if $(filter 1,$(SILMA_LAB)),-lab)$(if $(filter 1,$(SILMA_DP)),-dp)$(if $(filter 1,$(SILMA_VGA)),-vga)$(if $(filter 0,$(SILMA_CLK_RUN)),-xtal)$(if $(filter l1b,$(LAYOUT)),-l1b)$(if $(filter $(FRAMES_OWN),$(FRAMES)),,$(if $(filter 1,$(FRAMES)),-frames,-noframes))$(addprefix -audio-,$(AUDIO_TRY))$(if $(PARTS_TRY),$(subst +,-,$(subst $() $(),,$(PARTS_TRY))))$(addprefix -,$(BL_TRY))$(addprefix -,$(PANEL_TRY))$(addprefix -id-,$(ACCEPT_ID))
export VARIANT
B       := build/$(VARIANT)
GEN     := $(B)/gen
# the files made for the pair (panel_profile.c, panel_policy.h, edid_*.c): with the others of the board for its own panel; for another
# one in a folder of the pair, made here, before the lists of sources and the build id are worked out. Not under $(B): that folder is removed when the build
# has other settings (tools/build_cache/reuse.py), and every variant of the pair has the same files
PAIR_DIR := $(if $(PANEL_TRY),build/pair/$(BOARD)-$(PANEL),$(BDIR))
# the sum of the panel's block with the accepted id in it (tools/gen_panel.py)
ifneq ($(ACCEPT_ID),)
ACCEPT_SUM := $(shell SILMA_BOARD=$(BOARD) SILMA_PANEL=$(PANEL_TRY) SILMA_PAIR_DIR=$(PAIR_DIR) $(PYTHON) tools/gen_panel.py --accept-sum $(ACCEPT_NUMBER))
endif
ifneq ($(PANEL_TRY),)
export SILMA_PAIR_DIR := $(PAIR_DIR)
PAIR_MADE := $(shell $(PYTHON) tools/gen_pair.py && echo made)
ifneq ($(PAIR_MADE),made)
$(error the files for $(BOARD) with $(PANEL) could not be made (tools/gen_pair.py says why, above))
endif
endif
# (OBJ: what is linked, and what the gates read. With the frames at shared places the compiler writes into CCO and
# tools/frame_overlay.py makes the files of OBJ from it)
OBJ     := $(B)/obj
CCO     := $(if $(filter 1,$(FRAMES)),$(B)/cc,$(OBJ))
LNK     := $(B)/link
AST     := $(B)/ast
GATES   := $(B)/gates
OUT     := $(B)/out
ASTC    := $(B)/astc
CREC    := $(B)/cache

CC      := $(SDCC_BIN)/sdcc
AS      := $(SDCC_BIN)/sdas8051

# module lists (CSRCS, ASRCS, HICODE_SRCS, HICONST_SRCS, BANK1_SRCS ... BANK7_SRCS) of this image: made from the module
# table spec/build/modules.tsv (one row per source file; docs/banking.md "Module table"), whose conditions are words of the
# board and of the build. MODULES_BASE names them (tools/gen_modules.py): no list of the kinds of image there are, so a
# board with other parts needs its file alone.
# A missing mk/modules.mk (a check that deletes the generated files, a fresh export) is made first (rule below), and
# make starts again with it; a present one is never rewritten by a build, only by `make modules` (the gates check it
# equals a fresh generation)
MODULES_MK := $(wildcard mk/modules.mk)
MODULES_BASE := $(CHIP) $(if $(MEM_NW),framemem) $(if $(HDMI2_ON),hdmi2) $(filter infrared cec,$(BOARD_HAS)) $(patsubst linein,dac linein,$(filter-out none,$(AUDIO))) \
	$(if $(filter hw-pwm,$(BACKLIGHT)),hwdim) $(if $(filter 1,$(DEBUG)),debug) $(if $(filter 1,$(SILMA_LAB)),lab) $(if $(filter 1,$(SILMA_DP)),dp) \
	$(if $(filter 1,$(SILMA_VGA)),vga) $(if $(filter 0,$(SILMA_CLK_RUN)),xtal) $(filter l1b,$(LAYOUT))
include mk/modules.mk
# backlight PWM (spec/backlight.md "Release slice"): release and DEBUG images without LAB and with
# the RUN clock; no code of it in LAB and crystal-clock images
SILMA_BL_PWM := $(if $(filter blpwm,$(MODULES_HAS)),1,0)
# goals link and trial of a FIRST_ONLY board with STANDIN=<another board>: the sources and headers of the board that do not
# exist yet are those of that one
ifneq ($(and $(filter 1,$(FIRST_ONLY)),$(STANDIN)),)
standin = $(foreach s,$(1),$(if $(wildcard $(s)),$(s),$(patsubst $(BDIR)/%,$(MADE)/$(STANDIN)/%,$(s))))
$(foreach l,CSRCS HICODE_SRCS HICONST_SRCS $(foreach n,1 2 3 4 5 6 7,BANK$(n)_SRCS),$(eval $(l) := $$(call standin,$$($(l)))))
STANDIN_HDRS := $(foreach h,$(wildcard $(MADE)/$(STANDIN)/*.h),$(if $(wildcard $(BDIR)/$(notdir $(h))),,$(h)))
endif
# The OSD page stream and the firmware menu of the build's input variant (spec/osd/README.md "Input rows in DP
# builds"): DP builds compile the generated files of variant/dp/ (tools/gen_osd_page.py --tiles --inputs dp,
# tools/gen_keys.py) in place of those of ip/osd/ and $(BDIR)/, and CFLAGS puts -Ivariant/dp and
# -I$(BDIR)/dp first, so "ip/osd/osd_tiles.h" and "menu_cfg.h" name the variant's headers in every module.
# Both streams' tile pools end in bank 7: ip/osd/osd_pool7.c (variant/dp/ip/osd/osd_pool7.c in DP builds) and its one
# reader ip/osd/osd_pool7_read.c (BANK7_SRCS).
# The images with the page Audio (lib/audio_image.h SILMA_AUDIO_OUT) with one input (the condition `audio` of
# spec/build/modules.tsv) compile those of variant/audio/ in the same way: the menu with the page Audio
# (spec/osd/menu_audio.tsv, spec/osd/README.md "Audio page").
# what the tools read that ask tools/board_spec.py about the flash of a board: its file, the places and the parts Silma knows, the numbers
FLASH_SPEC := hw/boards/$(BOARD).conf hw/schema.conf $(wildcard hw/chips/*.conf spec/flash/places_*.tsv) spec/flash/write.tsv spec/flash/parts.tsv spec/flash/protect.tsv \
	spec/hdcp/block.tsv spec/update/ids.tsv tools/board_spec.py tools/target.py tools/silmalib/conf.py tools/silmalib/values.py
# Every board but the first has its stream in
# variant/<board>/ip/osd/ (spec/osd/README.md "Page stream of a second board")
OSD_VARIANT    := $(if $(filter 1,$(SILMA_DP)),dp,$(if $(filter 1,$(SILMA_LAB)),,$(if $(filter-out none,$(AUDIO)),audio)))
# the images with the analog input have a menu of their own, without a committed stream (spec/osd/README.md "Rows of the analog input"):
# OSD_MENU = its name, for them and for the variants above; the lists of sources keep the names of OSD_VDIR, which the made files replace
OSD_VGA        := $(if $(filter 1,$(SILMA_VGA)),$(if $(filter 1,$(SILMA_DP)),dp_vga,$(if $(filter-out none,$(AUDIO)),vga,vga_mute)))
OSD_MENU       := $(or $(OSD_VGA),$(OSD_VARIANT))
OSD_SECOND     := $(filter-out $(BASE_BOARD),$(BOARDS))
OSD_BDIR       := $(if $(filter $(BOARD),$(OSD_SECOND)),variant/$(BOARD)/)
OSD_VDIR       := $(if $(OSD_VARIANT),variant/$(OSD_VARIANT)/,$(OSD_BDIR))
OSD_STREAM     := $(addprefix ip/osd/,osd_tiles.c osd_letters.c osd_linetab.c osd_pool.c osd_pool4.c osd_pool7.c)
ifneq ($(OSD_BDIR),)
own_osd = $(foreach s,$(1),$(if $(filter $(OSD_STREAM),$(s)),$(OSD_BDIR))$(s))
$(foreach l,CSRCS HICODE_SRCS HICONST_SRCS $(foreach n,1 2 3 4 5 6 7,BANK$(n)_SRCS),$(eval $(l) := $$(call own_osd,$$($(l)))))
endif
# Another panel than the board's own: its stream is made in the pair's folder (tools/gen_pair.py osd) and
# takes the place of the committed one, in the source lists and first on the include path (spec/osd/README.md "Page stream of
# another panel"). So does the stream of an image with the analog input, for every panel. OSD_PDIR is empty for the others
ifneq ($(PANEL_TRY)$(if $(NO_BOARD_FILES),,$(OSD_VGA)),)
OSD_MADE := $(shell SILMA_PAIR_DIR=$(if $(PANEL_TRY),$(PAIR_DIR),build/pair/$(BOARD)-$(PANEL)) $(PYTHON) tools/gen_pair.py osd $(or $(OSD_MENU),one))
ifeq ($(OSD_MADE),)
$(error the menu for $(BOARD) with $(PANEL) could not be made (tools/gen_pair.py says why, above))
endif
OSD_PDIR := $(OSD_MADE)/
endif
# and its table of the menu, one of the files made for the board
ifneq ($(OSD_VGA),)
OSD_CFG := $(BDIR)/$(if $(OSD_VARIANT),$(OSD_VARIANT)/)menu_cfg.c
$(foreach l,CSRCS HICODE_SRCS HICONST_SRCS $(foreach n,1 2 3 4 5 6 7,BANK$(n)_SRCS),$(eval $(l) := $$(patsubst $(OSD_CFG),$(BDIR)/$(OSD_VGA)/menu_cfg.c,$$($(l)))))
# the header comes by the include path, the table by the lists: one without the other links and shows a wrong menu
ifneq ($(if $(MODULES_MK),$(filter %/menu_cfg.c,$(CSRCS)),$(BDIR)/$(OSD_VGA)/menu_cfg.c),$(BDIR)/$(OSD_VGA)/menu_cfg.c)
$(error the menu table of this image is $(filter %/menu_cfg.c,$(CSRCS)), not the one of $(OSD_VGA))
endif
endif
ifneq ($(OSD_PDIR),)
pair_osd = $(foreach s,$(1),$(if $(filter $(OSD_STREAM:%=$(OSD_VDIR)%),$(s)),$(patsubst $(OSD_VDIR)%,$(OSD_PDIR)%,$(s)),$(s)))
$(foreach l,CSRCS HICODE_SRCS HICONST_SRCS $(foreach n,1 2 3 4 5 6 7,BANK$(n)_SRCS),$(eval $(l) := $$(call pair_osd,$$($(l)))))
endif
HDRS  := $(wildcard $(if $(OSD_PDIR),$(OSD_PDIR)ip/osd/*.h) port/*.h chip/*.h chip/$(CHIP)/*.h hal/*.h kernel/*.h lib/*.h svc/*.h ip/*/*.h $(if $(PANEL_TRY),$(PAIR_DIR)/*.h) $(BDIR)/*.h \
	$(if $(OSD_VDIR),$(OSD_VDIR)ip/osd/*.h) $(if $(OSD_MENU),$(BDIR)/$(OSD_MENU)/*.h) $(if $(VGA_OWN),,$(addsuffix /*.h,$(VGA_DIR)))) $(STANDIN_HDRS)
# every file of the repository (the clean-room gate reads all of them, the spec gates read spec/): the gate stamp
# depends on these, so a change anywhere re-runs the gates
REPO_FILES := $(wildcard $(shell ({ test -e .git && git ls-files -co --exclude-standard 2>/dev/null; } || \
	find . -type f ! -path './build/*' ! -path './.git/*' | sed 's|^\./||') | grep -v -e '^build/' -e '__pycache__' -e '\.pyc$$'))

# object names: path with '/' -> '_' (unique), vectors first (link order)
objname = $(CCO)/$(subst /,_,$(basename $(1))).rel
AOBJS := $(foreach s,$(ASRCS),$(call objname,$(s)))
COBJS := $(foreach s,$(CSRCS),$(call objname,$(s)))
OBJS  := $(AOBJS) $(COBJS)
LOBJS := $(if $(filter 1,$(FRAMES)),$(OBJS:$(CCO)/%=$(OBJ)/%) $(OBJ)/frame_bits.rel,$(OBJS))

# (the rows of another chip and board stand over those of the first ones, tools/gen_never_write.py; the rules of the pins come from
# the file of the board, read by tools/gen_board.py: NW_PINS, which is not in the build id, a note there changes no image)
NW_PINS  := $(sort hw/boards/$(BASE_BOARD).conf hw/boards/$(BOARD).conf) $(foreach t,regs pins boot,spec/chip/$(CHIP)/$(t).tsv) $(wildcard hw/chips/*.conf) \
	hw/schema.conf hw/tested.conf tools/gen_board.py tools/board_spec.py tools/target.py tools/silmalib/conf.py tools/silmalib/values.py
NW_SPEC  := $(wildcard $(sort $(foreach c,$(BASE_CHIP) $(CHIP),spec/chip/$(c)/never_write.tsv) $(foreach b,$(BASE_BOARD) $(BOARD),spec/board/$(b)_never_write.tsv))) \
	$(if $(VGA_DIR),spec/chip/$(CHIP)/never_write_vga.tsv) $(MEM_NW)
# the images with the infrared decoder (spec/ir/README.md) and with HDMI CEC (spec/cec/README.md): the DEBUG images, but LAB, of a board that
# has the receiver, the wire (spec/build/modules.tsv, conditions infrared and cec)
IR_IMAGE  := $(if $(filter svc/svc_ir.c,$(CSRCS)),1)
CEC_IMAGE := $(if $(filter svc/svc_cec.c,$(CSRCS)),1)
# the debug slave's allowlists are a chip's; its folder may have lists for LAB, DP and infrared images too
DBG_DIR  := spec/chip/$(CHIP)/debug
DBG_SPEC := $(DBG_DIR)/debug_peek_allow.tsv $(DBG_DIR)/debug_poke_allow.tsv $(wildcard $(DBG_DIR)/edp/debug_p*_allow_panel.tsv) \
	$(if $(filter 1,$(SILMA_LAB)),$(DBG_DIR)/edp/debug_poke_allow_lab.tsv $(DBG_DIR)/edp/debug_lab_write_allow.tsv \
	$(DBG_DIR)/video/lab_write_cdr.tsv) $(if $(filter 1-1,$(DEBUG)-$(SILMA_DP)),$(DBG_DIR)/dp/debug_peek_allow_dp.tsv) \
	$(if $(IR_IMAGE),$(DBG_DIR)/ir/debug_peek_allow_ir.tsv) $(if $(filter 1-1,$(DEBUG)-$(SILMA_VGA)),$(wildcard $(DBG_DIR)/vga/*.tsv))
# (a first image has an id of its own, FIRST_BUILD_ID)
BUILD_ID := $(if $(NO_BOARD_FILES)$(filter 1-,$(FIRST_ONLY)-$(filter link trial trial-board,$(MAKECMDGOALS))),0,$(shell $(PYTHON) tools/gen_build_id.py --tag board=$(BOARD) --tag debug=$(DEBUG) \
	--tag clk_run=$(SILMA_CLK_RUN) $(if $(filter 1,$(SILMA_LAB)),--tag lab=1) $(if $(filter 1,$(SILMA_DP)),--tag dp=1) $(if $(VGA_DIR),--tag vga=1) $(if $(MEM_NW),--tag mem=1) $(if $(filter 1,$(FRAMES)),--tag frames=1) \
	$(if $(filter 1,$(DARK)),--tag dark=1) $(if $(PANEL_TRY),--tag panel=$(PANEL)) $(if $(ACCEPT_ID),--tag accept=$(ACCEPT_ID)) $(CSRCS) $(ASRCS) $(HDRS) $(NW_SPEC) \
	$(DBG_SPEC) tools/gen_never_write.py tools/gen_debug_tables.py))

# IDATA (the area ISEG, cold variables) from 0xE8 to 0xFF, above the stack 0x80-0xE7: budget.toml [idata] start
# (gate_memory checks the linked start against it); the C code sees it as SILMA_IDATA_LOC (svc/svc_status.c)
IDATA_LOC := 0xE8
CFLAGS := -mmcs51 --model-large --std-c11 --opt-code-size --fverbose-asm \
	$(if $(MEM_NW),-DSILMA_FRAMEMEM=1 -DPOLICY_BOB=1UL) $(if $(VGA_DIR),-DSILMA_VGA=1 $(if $(VGA_OWN),,-I$(VGA_DIR))) $(if $(AUDIO_TRY),-I$(AUDIO_DIR)) $(if $(OSD_PDIR),-I$(OSD_PDIR:/=)) $(if $(OSD_VDIR),-I$(OSD_VDIR:/=)) $(if $(OSD_MENU),-I$(BDIR)/$(OSD_MENU)) -I. -I$(GEN) -Ichip/$(CHIP) $(if $(PANEL_TRY),-I$(PAIR_DIR)) -I$(BDIR) -DSILMA_DEBUG=$(DEBUG) -DSILMA_LAB=$(SILMA_LAB) -DSILMA_CLK_RUN=$(SILMA_CLK_RUN) \
	-DSILMA_BL_PWM=$(SILMA_BL_PWM) -DSILMA_DP=$(SILMA_DP) -DSILMA_BUILD_ID=$(BUILD_ID) \
	-DSILMA_BOARD_$(BOARD)=1 -DSILMA_IDATA_LOC=$(IDATA_LOC)u $(if $(filter l1b,$(LAYOUT)),-DSILMA_LAYOUT_L1B=1) \
	$(if $(filter svc/svc_upd.c,$(CSRCS)),-DSILMA_UPD=1) \
	$(if $(IR_IMAGE),-DSILMA_IR=1) $(if $(CEC_IMAGE),-DSILMA_CEC=1) $(if $(filter 1-0,$(DEBUG)-$(MODULES_EXTRAS)),-DSILMA_NO_EXTRAS=1) $(if $(filter hal/led_soft.c,$(CSRCS)),,-DSILMA_NO_LEDS=1) \
	$(if $(filter hal/bl_hw.c,$(CSRCS)),-DSILMA_BL_HW=1 $(if $(filter hal/led_soft.c,$(CSRCS)),-DSILMA_LED1_SOFT=1)) $(if $(filter 1,$(DARK)),-DBOARD_LIGHT_DARK=1) $(if $(ACCEPT_ID),-DSILMA_ACCEPT_ID=$(ACCEPT_NUMBER) -DSILMA_ACCEPT_SUM=$(ACCEPT_SUM)) \
	$(if $(filter 1,$(FIRST_ONLY)),$(if $(STANDIN),-DSILMA_STANDIN=1 -I$(MADE)/$(STANDIN)))
# SILMA_NO_EXTRAS: a DEBUG build whose module list has no bench studies (condition extras of spec/build/modules.tsv);
# SILMA_BL_HW: the backlight by a PWM of the chip (condition hwpwm, spec/backlight.md BLD.METHOD); BOARD_LIGHT_DARK: make
# trial DARK=1, everything but the backlight's enable (board_pins.h); SILMA_LED1_SOFT: the backlight has the PWM of the red LED
# SILMA_NO_LEDS: a module list without the LED drivers; SILMA_STANDIN: a build with files of the board STANDIN
# SILMA_UPD: the build links the image's updater (svc/svc_upd.c: module table rows l1b, spec/update/protocol.md
# UP.T.IMAGE); without it the DDC/CI service and the flash engine compile no part of it
# The build id changes with every source change. Only the modules of BUILD_ID_SRCS get it: the others' compile
# commands stay the same, so the object cache keeps them (tools/build_cache/README.md). A module that uses the macro
# without being listed would not compile; this check names it first.
BUILD_ID_SRCS := kernel/bootrec.c
BUILD_ID_USERS := $(shell grep -l -w SILMA_BUILD_ID $(CSRCS) $(HDRS) /dev/null 2>/dev/null)
ifneq ($(MODULES_MK),)   # (no module lists before mk/modules.mk exists)
ifneq ($(sort $(BUILD_ID_USERS)),$(sort $(BUILD_ID_SRCS)))
$(error SILMA_BUILD_ID is used in [$(BUILD_ID_USERS)] but passed only to BUILD_ID_SRCS [$(BUILD_ID_SRCS)]: list the module there)
endif
endif
# IRAM relief (design:memory-map; AUTO buildinfra IRAM 2026-12-17): the compiler keeps a temporary that
# outlives a call or a register shortage in a direct-IRAM spill location (<function>_slocN; one set per function,
# never shared between functions). An optimisation that keeps values in temporaries makes these modules need more of
# them; turned off here (measured per module, direct IRAM / code bytes: seq -8 / +9, measure -3 / -25 (its other temporaries went with the C form of 2026-12-23), glitch watch
# -2 / +39, scaler -4 / +121 (0 in DP builds), display plan -8 / +300, video timing -4 / +326; all main
# context, none in the main area). Same C, same results; only the generated code differs
NOINVARIANT_SRCS := lib/seq.c ip/scaler/scaler.c
NOINDUCTION_SRCS := ip/measure/measure.c
NOGCSE_SRCS      := lib/seq.c svc/svc_hdmi_glitch.c ip/scaler/scaler.c lib/disp_plan.c lib/video_timing.c
# compile flags of one module: CFLAGS (the build id only for BUILD_ID_SRCS, an accepted panel id only for ACCEPT_ID_SRCS), the HICODE area for the code of
# HICODE_SRCS and for the constant data of HICONST_SRCS, the BANK1 area for code and constants of BANK1_SRCS, the
# optimisations turned off for IRAM relief (above)
ACCEPT_ID_SRCS = $(PAIR_DIR)/panel_profile.c
mflags = $(filter-out $(if $(filter $(1),$(BUILD_ID_SRCS)),,-DSILMA_BUILD_ID=%) $(if $(filter $(1),$(ACCEPT_ID_SRCS)),,-DSILMA_ACCEPT_ID=% -DSILMA_ACCEPT_SUM=%),$(CFLAGS)) \
	$(if $(filter $(1),$(NOINVARIANT_SRCS)),--noinvariant) $(if $(filter $(1),$(NOINDUCTION_SRCS)),--noinduction) \
	$(if $(filter $(1),$(NOGCSE_SRCS)),--nogcse) \
	$(if $(filter $(1),$(HICODE_SRCS)),--codeseg HICODE) $(if $(filter $(1),$(HICONST_SRCS)),--constseg HICODE) \
	$(if $(filter $(1),$(BANK1_SRCS)),--codeseg BANK1 --constseg BANK1) \
	$(if $(filter $(1),$(BANK2_SRCS)),--codeseg BANK2 --constseg BANK2) \
	$(if $(filter $(1),$(BANK3_SRCS)),--codeseg BANK3 --constseg BANK3) \
	$(if $(filter $(1),$(BANK4_SRCS)),--codeseg BANK4 --constseg BANK4) \
	$(if $(filter $(1),$(BANK5_SRCS)),--codeseg BANK5 --constseg BANK5) \
	$(if $(filter $(1),$(BANK6_SRCS)),--codeseg BANK6 --constseg BANK6) \
	$(if $(filter $(1),$(BANK7_SRCS)),--codeseg BANK7 --constseg BANK7)
modname = $(subst /,_,$(basename $(1)))
# boot marker (spec/image.md, BM1-BM3): kernel/bootmark.s reserves bank 0 0x7000-0x7001 at link time, tools/pack.py
# writes the bytes, gate_image.py checks the reserve and gate_bootmark.py the packed outputs. The address and the
# bytes are chip facts: spec/chip/$(CHIP)/boot.tsv (read by tools/board_spec.py)
BOOT_MARKER := $(shell $(PYTHON) tools/board_spec.py marker $(CHIP))
ifeq ($(BOOT_MARKER),)
$(error spec/chip/$(CHIP)/boot.tsv gives no boot marker (tools/board_spec.py marker $(CHIP)))
endif
export BOOT_MARKER
# the linker's XRAM window, a chip fact too (rows xram_link_first, xram_link_last of the same file); the gates take it
# from XRAM_WINDOW (FIRST:LAST)
XRAM_LINK := $(shell $(PYTHON) tools/board_spec.py xram $(CHIP))
ifeq ($(XRAM_LINK),)
$(error spec/chip/$(CHIP)/boot.tsv gives no XRAM window (tools/board_spec.py xram $(CHIP)))
endif
XRAM_LOC  := $(word 1,$(XRAM_LINK))
XRAM_SIZE := $(word 2,$(XRAM_LINK))
export XRAM_WINDOW := $(word 3,$(XRAM_LINK))
# memory map (design:memory-map): code 0x0000-0xFDFF in bank 0, linker XRAM (RL6492: E800-FCFF), IRAM 256 (stack 0x80-0xFF)
# Sector 0x07000-0x07FFF holds only the boot marker (decision 2026-12-06, spec/image.md BM1): the modules of
# HICODE_SRCS are compiled into the code area HICODE, which the linker places at 0x8000 above that sector, so the main
# area (HOME, CSEG, CONST from 0x0080) stays below 0x7000.
# Which module goes to which area: the module table spec/build/modules.tsv (mk/modules.mk, included above; its
# placement notes, moved from here, in docs/banking.md "Module table").
# Code bank 1 (design:banking phase 2, USER decision 2026-12-10 23:59; docs/banking.md): the modules of BANK1_SRCS are
# compiled into area BANK1 with their code and their constants, which the linker places at BANK1_LOC = flash 0x18000
# (bank 1, address 0x8000). Every function another bank calls is declared BANKED (port/compiler.h) and reached
# through kernel/bankcall.s.
BANK1_LOC   := 0x18000
BANK1_END   := 0x1FDFF
# Code bank 2 = the OSD data bank (AUTO osd tile data bank 2026-12-14, docs/banking.md "Bank 2"): the packed OSD
# tiles (generated ip/osd/osd_tiles.c) and their one reader ip/osd/osd_tile_read.c (BANKED), area BANK2 at flash
# 0x28000 (bank 2, address 0x8000); bank 2 holds the common-area copy like bank 1 (tools/pack.py, gate_bootmark B9).
BANK2_LOC   := 0x28000
BANK2_END   := 0x2FDFF
# Code bank 3 = the second OSD data bank (AUTO osd bank 3 2026-12-14, docs/banking.md "Bank 3"): the OSD tile pool
# (generated ip/osd/osd_pool.c, the packed tile pixel stream) and its one reader ip/osd/osd_pool_read.c (BANKED), area
# BANK3 at flash 0x38000 (bank 3, address 0x8000); bank 3 holds the common-area copy like banks 1 and 2.
BANK3_LOC   := 0x38000
BANK3_END   := 0x3FDFF
# Code bank 4 = the third OSD data bank (AUTO osd bank 4 2026-12-14, docs/banking.md "Bank 4"): the tile pool part past
# bank 3 (generated ip/osd/osd_pool4.c; tools/osd_design.py POOL_BANKS fills the pool bank after bank) and its one reader
# ip/osd/osd_pool4_read.c (BANKED), area BANK4 at flash 0x48000 (bank 4, address 0x8000); common-area copy like bank 3.
BANK4_LOC   := 0x48000
BANK4_END   := 0x4FDFF
# Code bank 5 (docs/banking.md "Bank 5"): area BANK5 at flash 0x58000 (bank 5, address 0x8000), built
# like banks 1 to 4 (common-area copy, sector 0x57000 0xFF), but it ends at 0x5EFFF: the last sector of bank 5,
# 0x5F000, holds the board's HDCP key data and is never part of an image (hw/boards/pcb800869.conf, [protected flash];
# tools/pack.py makes a 60 KB bank-5 file and lists the sectors 0x50000-0x5E000 only).
BANK5_LOC   := 0x58000
BANK5_END   := 0x5EFFF
# Code bank 6 = the M3 bank (docs/banking.md "Bank 6"): the settings store and log, DDC/CI and the
# flash engine (spec/build/modules.tsv rows in area bank6), area BANK6 at flash 0x68000 (bank 6, address 0x8000);
# common-area copy like banks 1-4. Calls between M3 modules stay inside bank 6; every entry another bank calls is
# BANKED (svc.h, ip/flash/flash.h, ip/dbgslave/dbgslave_ci.h).
BANK6_LOC   := 0x68000
BANK6_END   := 0x6FDFF
# Code bank 7 = the growth bank (docs/banking.md "Bank 7", BL-277): the audio code and, in layout L1b, the updater
# (spec/build/modules.tsv rows in area bank7), area BANK7 at flash 0x78000 (bank 7, address 0x8000), built like bank 6.
# An image without such a row links no BANK7 area and writes nothing there.
BANK7_LOC   := 0x78000
BANK7_END   := 0x7FDFF
HICODE_LOC  := 0x8000
HICODE_END  := 0xFDFF
HOME_BANK   := 0
# Layout L1b (spec/update/layout.md, UP.L1B.MAP; LAYOUT=l1b): the image moves up one bank. Bank 0 is the loader's,
# the home bank 1 holds the main area (linked at 0x0080 as before: the common area is the same in every bank) and
# HICODE at 0x18000, so a banked call into HICODE carries bank 1; code bank N is linked at bank N + 1. Every bank
# is whole, bank 5 included: in L1b the HDCP key sector is 0xBF000 (spec/flash/places_1mb.tsv). Code bank 7 is
# flash bank 8, the last bank of the live slot.
ifeq ($(LAYOUT),l1b)
HOME_BANK   := 1
HICODE_LOC  := 0x18000
HICODE_END  := 0x1FDFF
BANK1_LOC   := 0x28000
BANK1_END   := 0x2FDFF
BANK2_LOC   := 0x38000
BANK2_END   := 0x3FDFF
BANK3_LOC   := 0x48000
BANK3_END   := 0x4FDFF
BANK4_LOC   := 0x58000
BANK4_END   := 0x5FDFF
BANK5_LOC   := 0x68000
BANK5_END   := 0x6FDFF
BANK6_LOC   := 0x78000
BANK6_END   := 0x7FDFF
BANK7_LOC   := 0x88000
BANK7_END   := 0x8FDFF
# The images with the USB-C input have no code bank with room for the updater: their code banks begin at 0x7000, a sector
# that holds nothing in the other images (the image header is in the home bank's); rule UP.R.LOW, package.md UP.P.LOW
ifeq ($(SILMA_DP),1)
BANK1_LOC   := 0x27000
BANK2_LOC   := 0x37000
BANK3_LOC   := 0x47000
BANK4_LOC   := 0x57000
BANK5_LOC   := 0x67000
BANK6_LOC   := 0x77000
BANK7_LOC   := 0x87000
endif
endif
# B1 (spec/image.md BM1): the main area ends at 0x6FFF; a link that places a byte of a relocatable code area
# (HOME, CSEG, CONST, GSINIT, ...) at 0x7000 or above, outside HICODE, fails (tools/linkcheck.py)
MAIN_END    := 0x6FFF
export MAIN_END
# the last 256 bytes of the common area are the block with the data of the panel (PANEL_BLOCK_AT of lib/panel.h, spec/edp/
# panel_block.md): the relocatable code ends below them
CODE_END    := 0x6EFF
LDFLAGS := -mmcs51 --model-large --code-loc 0x0080 --code-size 0xFD80 --xram-loc $(XRAM_LOC) --xram-size $(XRAM_SIZE) \
	--iram-size 256 --idata-loc $(IDATA_LOC) -Wl-u -Wl-j $(if $(HICODE_SRCS),'-Wl-a HICODE=$(HICODE_LOC)') $(if $(BANK1_SRCS),'-Wl-a BANK1=$(BANK1_LOC)') \
	$(if $(BANK2_SRCS),'-Wl-a BANK2=$(BANK2_LOC)') \
	$(if $(BANK3_SRCS),'-Wl-a BANK3=$(BANK3_LOC)') \
	$(if $(BANK4_SRCS),'-Wl-a BANK4=$(BANK4_LOC)') \
	$(if $(BANK5_SRCS),'-Wl-a BANK5=$(BANK5_LOC)') \
	$(if $(BANK6_SRCS),'-Wl-a BANK6=$(BANK6_LOC)') \
	$(if $(BANK7_SRCS),'-Wl-a BANK7=$(BANK7_LOC)')

.PHONY: all seq rxphy coef dither curves matrices edid audiocfg boardgen audio-configs osd consts dbgcmds keys ir settings vgamodes vgaedid modules firmware firmware-build gates gates-build host-test host-test-arena sim-test gate-selftest clean cache-verify cache-clean \
	cache-test tree-id format style regs
.SECONDARY:

all: firmware

# ---- build cache and build reuse (tools/build_cache/README.md)
# toolchain id (tools/build_cache/toolchain.py), computed once per run and handed to the sub-make
# (asked only by a rule that builds: 'make format', 'make format-check' and the other targets that compile nothing
# for the 8051 run on a machine without SDCC; a build there stops with one line)
TOOLCHAIN_ID = $(eval TOOLCHAIN_ID := $(or $(shell $(PYTHON) tools/build_cache/toolchain.py $(SDCC_BIN) \
	--store $(SILMA_CACHE_DIR) $(if $(filter 1,$(FORCE_FULL)),--fresh)),$(error no SDCC toolchain in \
	SDCC_BIN=$(SDCC_BIN) (toolchain.lock): this target needs it)))$(TOOLCHAIN_ID)
CACHE_MODE := $(if $(filter 1,$(FORCE_FULL)),force,$(if $(filter 1,$(SILMA_CACHE)),on,off))
# the source gates' result cache (tools/build_cache/gate_cache.py): FORCE_GATES=1 runs them again too
GATE_CACHE_MODE := $(if $(filter 1,$(FORCE_GATES)),force,$(CACHE_MODE))
REUSE_ON   := $(if $(filter 1,$(SILMA_REUSE)),$(if $(filter 1,$(FORCE_GATES) $(FORCE_FULL)),0,1),0)
# The build configuration (tools/build_cache/README.md, Build configuration): the effective values of everything
# that decides what the build directory holds besides the source tree, exported for reuse.py (SILMA_CFG_*). They are
# part of the build reuse key, and a build directory made with other values is removed before anything is built in
# it (the stamp rule below). SILMA_CFG_OVERRIDES holds every variable given on the make command line except the ones
# that only choose how the same build is made.
CFG_NEUTRAL := FORCE_FULL FORCE_GATES SILMA_JOBS SILMA_CACHE SILMA_REUSE SILMA_CACHE_DIR TOOLCHAIN_ID \
	CACHE_VERIFY_PCT CACHE_VERIFY_SEED CACHE_TEST_SDCC2
export SILMA_CFG_CFLAGS    := $(filter-out -DSILMA_BUILD_ID=%,$(CFLAGS))
export SILMA_CFG_BUILD_ID  := $(BUILD_ID_SRCS) $(filter -DSILMA_BUILD_ID=%,$(subst $(BUILD_ID),ID,$(CFLAGS)))
export SILMA_CFG_LDFLAGS   := $(LDFLAGS)
export SILMA_CFG_TOOLS     := $(CC) $(AS)
export SILMA_CFG_SRCS      := $(CSRCS) : $(ASRCS)
export SILMA_CFG_FRAMES    := $(FRAMES)
export SILMA_CFG_LAYOUT    := $(LAYOUT) $(HOME_BANK) : $(HICODE_SRCS) : $(HICODE_LOC) $(HICODE_END) $(MAIN_END) $(BOOT_MARKER) : $(BANK1_SRCS) : \
	$(BANK1_LOC) $(BANK1_END) : $(BANK2_SRCS) : $(BANK2_LOC) $(BANK2_END) : $(BANK3_SRCS) : $(BANK3_LOC) $(BANK3_END) : $(BANK4_SRCS) : $(BANK4_LOC) $(BANK4_END) \
	: $(BANK5_SRCS) : $(BANK5_LOC) $(BANK5_END) : $(BANK6_SRCS) : $(BANK6_LOC) $(BANK6_END) \
	$(if $(BANK7_SRCS),: $(BANK7_SRCS) : $(BANK7_LOC) $(BANK7_END))
export SILMA_CFG_OVERRIDES := $(filter-out $(addsuffix =%,$(CFG_NEUTRAL)),$(MAKEOVERRIDES))
REUSE = $(PYTHON) tools/build_cache/reuse.py --store $(SILMA_CACHE_DIR) --root $(CURDIR) --build $(B) \
	--toolchain-id $(TOOLCHAIN_ID) --var board=$(BOARD) --var panel=$(PANEL) --var debug=$(DEBUG) --var lab=$(SILMA_LAB) \
	--var clk_run=$(SILMA_CLK_RUN) --var sdcc_bin=$(SDCC_BIN) --var python=$(PYTHON) --var make=$(MAKE_VERSION)
SUBMAKE = $(MAKE) --no-print-directory TOOLCHAIN_ID=$(TOOLCHAIN_ID)

# firmware: the stored build of this source tree, toolchain and variant when there is one (nothing compiled,
# nothing gated: reuse.py says so), otherwise the build (firmware-build), stored afterwards. FORCE_FULL=1: the
# variant's build directory removed, every module compiled (cache entries compared, not used), every gate run.
firmware:
ifneq ($(DRYRUN),)
	$(SUBMAKE) firmware-build
else ifeq ($(FORCE_FULL),1)
	@echo "FORCE_FULL=1: clean full build of $(B): no stored build, no cached object, every gate"
	rm -rf $(CURDIR)/$(B)
	@k=$$($(REUSE) key) && $(SUBMAKE) firmware-build && { [ "$(SILMA_REUSE)" != 1 ] || $(REUSE) save --key $$k; }
else ifeq ($(REUSE_ON),1)
	@k=$$($(REUSE) key) || exit 1; \
	if [ "$$(cat $(B)/.reuse-key 2>/dev/null)" = "$$k" ]; then $(SUBMAKE) firmware-build; \
	elif $(REUSE) restore --key $$k; then :; \
	else rm -f $(B)/.reuse-key; $(SUBMAKE) firmware-build && $(REUSE) save --key $$k; fi
else
	@rm -f $(B)/.reuse-key; $(SUBMAKE) firmware-build
endif

firmware-build: $(OUT)/manifest.json

# The stamps of the build directory, checked in every run (reuse.py prepare): .config is the build configuration
# (a directory built with another one is removed here, before any other rule of this run touches it), .tree the
# source tree id. Every rule that writes into the build directory depends on .config. The C modules and the gates
# depend on .tree: after any change of the tree every module goes through the object cache, so the cache key (the
# command, the preprocessed text, every included file) decides what is compiled, never a file time alone. That
# also gives kernel/bootrec.c its new build id.
.PHONY: FORCE
FORCE:
CFG   := $(B)/.config
TREE  := $(B)/.tree
$(CFG) $(TREE) &: FORCE
	@$(REUSE) prepare

cache-verify: firmware
	$(PYTHON) tools/build_cache/verify.py --build $(B) --pct $(or $(CACHE_VERIFY_PCT),10) \
		$(if $(CACHE_VERIFY_SEED),--seed $(CACHE_VERIFY_SEED))

tree-id:
	@$(PYTHON) tools/build_cache/reuse.py tree-id --root $(CURDIR)

cache-clean:
	$(PYTHON) tools/build_cache/reuse.py clean --store $(SILMA_CACHE_DIR)

# the checkpatch result cache of the style gate (tests/cache/test_checkpatch_cache.py, seconds),
# the object cache against the real compiler in a scratch tree with its own store (tests/cache/test_build_cache.py)
# and plain 'make' against builds from scratch after the changes that once gave stale builds (flags, toolchain, a
# toolchain header, the build id: tests/cache/test_stale_build.py; CACHE_TEST_SDCC2 = a second SDCC installation)
cache-test:
	$(PYTHON) tests/cache/test_checkpatch_cache.py
	$(PYTHON) tests/cache/test_build_cache.py $(SDCC_BIN)
	$(PYTHON) tests/cache/test_stale_build.py $(SDCC_BIN) $(CACHE_TEST_SDCC2)

$(GEN)/nw_rules.json: $(NW_SPEC) $(NW_PINS) tools/gen_never_write.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_never_write.py spec $(GEN) $(if $(VGA_DIR),--with vga)$(if $(MEM_NW),--with mem)

# the register model (spec/chip/README.md): the rows as JSON for the gates (gate access); the committed headers
# chip/$(CHIP)/fields.h and sfr.h are checked against a fresh generation by gate gen
REGS_SPEC := spec/chip/$(CHIP)/regs.tsv
REGS_CHIPS := $(patsubst spec/chip/%/regs.tsv,%,$(wildcard spec/chip/*/regs.tsv))
$(GEN)/fields.json: $(REGS_SPEC) tools/gen_regs.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_regs.py --out $(GEN)/regs --json $@

regs:
	$(foreach c,$(REGS_CHIPS),$(PYTHON) tools/gen_regs.py --chip $(c) &&) true
	$(if $(wildcard docs/architecture.md),$(PYTHON) tools/gen_regbook.py)

# the loader of bank 0 (spec/update/boot.md, layout L1b of spec/update/layout.md): a link of its own, no code banking,
# no interrupts, the board's pins by its crt0_pins.s and the chip's flash_pin.h; lib/upd decides and installs, loader/ hands over to
# the live slot's home bank. Release flags and SILMA_LAYOUT_L1B (the key place of the L1b map); the common area ends below
# the boot marker sector (tools/ldr_pack.py checks it and writes the marker). LDR_B may name another folder
# (tests/host/test_loader.py builds in its own; two builds at once need one each).
LDR_B     ?= build/loader-$(BOARD)
LDR_CSRCS := loader/ldr_main.c loader/ldr_flash.c loader/ldr_flport.c lib/upd_boot.c lib/upd_rec.c lib/upd_log.c \
	lib/upd_pkg.c lib/upd_inst.c lib/upd_inflate.c lib/upd_flash.c lib/upd_keys.c lib/crc32.c lib/xcopy.c hal/clk.c hal/clk_pll.c
LDR_ASRCS := loader/ldr_vectors.s loader/ldr_crt0.s
LDR_CFLAGS := -mmcs51 --model-large --std-c11 --opt-code-size -I. -Ichip/$(CHIP) -I$(BDIR) \
	-DSILMA_DEBUG=0 -DSILMA_LAB=0 -DSILMA_CLK_RUN=1 -DSILMA_BL_PWM=0 -DSILMA_DP=0 -DSILMA_BOARD_$(BOARD)=1 -DSILMA_LAYOUT_L1B=1
LDR_RELS  := $(patsubst %.s,$(LDR_B)/%.rel,$(LDR_ASRCS)) $(patsubst %.c,$(LDR_B)/%.rel,$(LDR_CSRCS))
.PHONY: loader
loader: $(LDR_B)/loader.bin
$(LDR_B)/%.rel: %.c $(HDRS) Makefile
	@mkdir -p $(dir $@)
	$(CC) -c $(LDR_CFLAGS) -o $@ $<
$(LDR_B)/%.rel: %.s Makefile $(BDIR)/crt0_pins.s tools/asm_flatten.py
	@mkdir -p $(dir $@)
	$(PYTHON) tools/asm_flatten.py $< $(@:.rel=.asm) $(BDIR)/crt0_pins.s
	$(AS) -plosgff $@ $(@:.rel=.asm)
$(LDR_B)/loader.ihx: $(LDR_RELS)
	$(CC) -mmcs51 --model-large --code-loc 0x0090 --code-size 0x6F70 --xram-loc $(XRAM_LOC) --xram-size $(XRAM_SIZE) \
		--iram-size 256 -Wl-u -o $@ $(LDR_RELS)
$(LDR_B)/loader.bin: $(LDR_B)/loader.ihx tools/ldr_pack.py
	$(PYTHON) tools/ldr_pack.py $< $@

# the key move tool (spec/update/keys.md): bank 0 alone, the loader's vectors, crt0 and flash primitives with its own
# ldr_main() (loader/km_main.c), built for one direction each: km-up.bin (0x5F000 -> 0xBF000) and km-down.bin (the way
# back). The same link and packer as the loader (marker, hand-over bytes, free areas); KM_B may name another folder
KM_B      ?= build/keymove-$(BOARD)
KM_CSRCS  := loader/ldr_flport.c lib/crc32.c hal/clk.c
KM_RELS   := $(patsubst %.s,$(KM_B)/%.rel,$(LDR_ASRCS)) $(patsubst %.c,$(KM_B)/%.rel,$(KM_CSRCS))
.PHONY: keymove keymove-block
keymove: $(KM_B)/km-up.bin $(KM_B)/km-down.bin
# the key block alone, between the firmware a board came with and a key place (keys.md KM.BLOCK): KM_BLOCK = where that
# firmware has the block, KM_PLACE = the key place; ./silma names both, and a folder of its own for each pair
KM_BLOCK  ?=
KM_PLACE  ?=
keymove-block: $(KM_B)/km-in.bin $(KM_B)/km-out.bin
$(KM_B)/%.rel: %.c $(HDRS) Makefile
	@mkdir -p $(dir $@)
	$(CC) -c $(LDR_CFLAGS) -DSILMA_KEYMOVE=1 -o $@ $<
$(KM_B)/%.rel: %.s Makefile $(BDIR)/crt0_pins.s tools/asm_flatten.py
	@mkdir -p $(dir $@)
	$(PYTHON) tools/asm_flatten.py $< $(@:.rel=.asm) $(BDIR)/crt0_pins.s
	$(AS) -plosgff $@ $(@:.rel=.asm)
$(KM_B)/up/km_main.rel $(KM_B)/down/km_main.rel: $(KM_B)/%/km_main.rel: loader/km_main.c $(HDRS) Makefile
	@mkdir -p $(dir $@)
	$(CC) -c $(LDR_CFLAGS) -DSILMA_KEYMOVE=1 -DSILMA_KM_$(if $(filter up,$*),UP,DOWN)=1 -o $@ $<
$(KM_B)/in/km_main.rel $(KM_B)/out/km_main.rel: $(KM_B)/%/km_main.rel: loader/km_main.c $(HDRS) Makefile
	@test -n "$(KM_BLOCK)" -a -n "$(KM_PLACE)" || { echo "make keymove-block KM_BLOCK=0x..... KM_PLACE=0x....."; exit 1; }
	@mkdir -p $(dir $@)
	$(CC) -c $(LDR_CFLAGS) -DSILMA_KEYMOVE=1 -DSILMA_KM_$(if $(filter in,$*),IN,OUT)=1 -DKM_BLOCK=$(KM_BLOCK)UL -DKM_PLACE=$(KM_PLACE)UL -o $@ $<
$(KM_B)/km-%.ihx: $(KM_RELS) $(KM_B)/%/km_main.rel
	$(CC) -mmcs51 --model-large --code-loc 0x0090 --code-size 0x6F70 --xram-loc $(XRAM_LOC) --xram-size $(XRAM_SIZE) \
		--iram-size 256 -Wl-u -o $@ $(KM_RELS) $(KM_B)/$*/km_main.rel
$(KM_B)/km-%.bin: $(KM_B)/km-%.ihx tools/ldr_pack.py
	$(PYTHON) tools/ldr_pack.py $< $@

# the first image for a new board (spec/first.md; BOARD=rtd2556t_97): start-up, watchdog, EDID and the debug slave 0x35, on
# the crystal clock. A link of its own like the loader's: bank 0 alone, layout L0, no event kernel, no services, no
# flash writes. The modules are the ones of every image, compiled with SILMA_FIRST. tools/gates/gate_first.py checks
# every write against spec/first/writes.tsv before tools/first_pack.py makes the files to write. FIRST_B may name
# another folder
# CORE=1: the core image (spec/first.md "The core image"): the first image with the core test, the code banks and the RUN
# clock, which it tests by itself at the start. For a board with a first image only: its copies in banks 1 to 7 would lie
# on what another board keeps there
# LOOK=1: the panel look (spec/first.md "The panel look"): the core image that also switches the panel's supply on for a
# moment and reads who the panel is
# LINK=1: the link look (spec/first.md "The link look"): the panel look that also trains the main link, backlight off
# COLOUR=1: the colour look (spec/first.md "The colour look"): the link look that also sends plain colours, backlight off
# LIGHT=1: the colour look that then lights the backlight and shows five colours in turn for 10 minutes, once a start; with
# SHOW=1 the show look with the backlight on for 10 minutes from every new picture on
LIGHT       ?= 0
ifeq ($(LIGHT),1)
ifneq ($(filter 1,$(SHOW)),1)
override COLOUR := 1
endif
WHITE_SECONDS ?= 600
endif
# HOLD=1: the colour look that then keeps white on for 15 minutes and counts what goes wrong, once a start
HOLD        ?= 0
# its seconds; the emulator takes a short one
WHITE_SECONDS      ?= 900
ifeq ($(HOLD),1)
override COLOUR := 1
endif
COLOUR      ?= 0
ifeq ($(COLOUR),1)
override LINK := 1
endif
# SHOW=1: the show look (spec/first.md "The show look"): the input look whose picture also goes to the panel, on the link
# of the link look; panel supply on, backlight off without LIGHT=1. Its code goes up to FIRST_END, in every bank
SHOW        ?= 0
ifeq ($(SHOW),1)
ifneq ($(filter 1,$(COLOUR)),)
$(error SHOW=1: not together with COLOUR=1 (spec/first.md))
endif
override LINK := 1
override INPUT := 1
endif
LINK        ?= 0
ifeq ($(LINK),1)
override LOOK := 1
endif
# INPUT=1: the input look (spec/first.md "The input look"): the core image that also terminates the HDMI input, counts
# the clock of the source, locks the PHY and measures the picture, panel off. Not together with LOOK=1 and what is built on it
INPUT       ?= 0
ifeq ($(INPUT),1)
override CORE := 1
endif
LOOK        ?= 0
ifeq ($(LOOK),1)
ifeq ($(INPUT)$(SHOW),10)
$(error INPUT=1: not together with LOOK=1 (spec/first.md))
endif
override CORE := 1
endif
CORE        ?= 0
ifeq ($(CORE),1)
ifneq ($(FIRST_ONLY),1)
$(error CORE=1: only for a board that has a first image only (spec/first.md))
endif
# the kind of the image for tools/first_pack.py: the last switch that is on
FIRST_KIND  := $(if $(filter 1,$(SHOW)),show$(if $(filter 1,$(LIGHT)),-light),$(if $(filter 1,$(LIGHT)),light,$(if $(filter 1,$(HOLD)),hold,$(if $(filter 1,$(COLOUR)),colour,$(if $(filter 1,$(LINK)),link,$(if $(filter 1,$(LOOK)),look,$(if $(filter 1,$(INPUT)),input,core)))))))
FIRST_NAME  := first-$(FIRST_KIND)
else
FIRST_KIND  := 0
FIRST_NAME  := first
endif
# LEARN=1: the learner (spec/learn/README.md): the first image that gets the pins of the board from a host. It takes nothing
# from $(BDIR): the board only names the chip
LEARN       ?= 0
ifeq ($(LEARN),1)
ifeq ($(CORE),1)
$(error LEARN=1: not together with CORE=1 and what is built on it (spec/learn/README.md))
endif
ifneq ($(CHIP),rl6492)
$(error LEARN=1: only the RTD2556VD so far (spec/learn/README.md))
endif
FIRST_KIND  := learn
FIRST_NAME  := first-learn
FIRST_BDIR  := loader/learn
else
FIRST_BDIR  := $(BDIR)
endif
FIRST_B     ?= build/$(FIRST_NAME)-$(BOARD)
FIRST_CSRCS := loader/first_main.c loader/first_ddc.c loader/first_int1.c kernel/bootrec.c lib/bootrec_calc.c kernel/wdt.c \
	kernel/xram_abs.c kernel/isr_timer2.c kernel/isr_exint1.c kernel/isr_int2_wdt.c hal/clk.c hal/delay.c ip/ddc/ddc.c \
	ip/dbgslave/dbgslave.c
FIRST_ASRCS := kernel/vectors.s kernel/vec_timer1_off.s kernel/crt0.s kernel/tick.s hal/spin.s
FIRST_WRITES := spec/first/writes.tsv $(if $(filter 1,$(LEARN)),spec/learn/writes.tsv,$(BDIR)/first_writes.tsv)
# where the code has to end: tools/first_pack.py code_end()
FIRST_END   := 0x7000
ifeq ($(CORE),1)
FIRST_CSRCS += loader/first_core.c hal/clk_pll.c
FIRST_ASRCS += kernel/bankcall.s loader/first_bank.s
FIRST_WRITES += spec/first/writes_core.tsv
ifeq ($(INPUT),1)
FIRST_ASRCS += kernel/vec_core_off.s
FIRST_CSRCS += loader/first_input.c loader/first_rxphy.c loader/first_rxmac.c loader/first_rxirq.c \
	loader/first_rxcap.c loader/first_dplan.c loader/first_display.c loader/first_scale.c loader/first_stages.c \
	chip/$(CHIP)/scaler_coef.c
FIRST_WRITES += spec/first/writes_input.tsv
ifeq ($(SHOW),1)
FIRST_CSRCS += loader/first_show.c loader/first_dstream.c loader/first_stream.c
FIRST_WRITES += spec/first/writes_stream.tsv spec/first/writes_show.tsv
FIRST_END   := 0xA000
else
FIRST_CSRCS += loader/first_rxdrop.c
FIRST_WRITES += spec/first/writes_drop.tsv
endif
else
FIRST_CSRCS += ip/core/core_test_dbg.c kernel/isr_core_test_dbg.c
FIRST_ASRCS += kernel/vec_core_test.s
FIRST_WRITES += spec/first/writes_ctest.tsv
endif
ifeq ($(LOOK),1)
FIRST_CSRCS += loader/first_look.c loader/first_aux.c
FIRST_WRITES += spec/first/writes_look.tsv
ifeq ($(LINK),1)
FIRST_CSRCS += loader/first_link.c
FIRST_WRITES += spec/first/writes_link.tsv
ifeq ($(COLOUR),1)
FIRST_CSRCS += loader/first_colour.c loader/first_stream.c
FIRST_WRITES += spec/first/writes_stream.tsv spec/first/writes_colour.tsv
endif
ifeq ($(LIGHT),1)
FIRST_CSRCS += loader/first_light.c
FIRST_WRITES += spec/first/writes_light.tsv
endif
endif
endif
else
FIRST_ASRCS += kernel/vec_core_off.s
ifeq ($(LEARN),1)
FIRST_ASRCS += kernel/bankcall.s
FIRST_CSRCS += loader/learn.c loader/learn_pins.c loader/learn_panel.c loader/learn_link.c loader/learn_keys.c loader/first_aux.c hal/clk_pll.c \
	ip/pwr/pwr_group.c ip/edp/edp_phy.c ip/edp/edp_clk.c ip/edp/edp_lt.c ip/edp/edp_video.c lib/dp_link.c lib/seq.c chip/$(CHIP)/seq_tables.c \
	ip/sar_adc/sar_adc.c
endif
endif
FIRST_HDRS  := $(HDRS) loader/first_block.h loader/first_core.h loader/first_ddc.h loader/first_int1.h \
	loader/first_look.h loader/first_link.h loader/first_colour.h loader/first_input.h loader/first_dplan.h \
	loader/first_stream.h loader/first_show.h loader/first_light.h loader/first_aux.h \
	loader/learn.h loader/learn_prot.h $(wildcard loader/learn/*.h)
FIRST_SPEC  := spec/first/debug_peek_allow.tsv spec/first/debug_poke_allow.tsv
FIRST_BUILD_ID = $(shell $(PYTHON) tools/gen_build_id.py --tag board=$(BOARD) --tag first=1 --tag core=$(CORE) --tag look=$(LOOK) \
	$(if $(filter 1,$(LINK)),--tag link=1) $(if $(filter 1,$(COLOUR)),--tag colour=1) $(if $(filter 1,$(HOLD)),--tag hold=$(WHITE_SECONDS)) \
	$(if $(filter 1,$(LIGHT)),--tag light=$(WHITE_SECONDS)) $(if $(filter 1,$(INPUT)),--tag input=1) \
	$(if $(filter 1,$(SHOW)),--tag show=1) $(if $(filter 1,$(LEARN)),--tag learn=1) \
	$(FIRST_CSRCS) $(FIRST_ASRCS) \
	$(FIRST_HDRS) $(FIRST_SPEC) $(FIRST_BDIR)/crt0_pins.s tools/gen_debug_tables.py tools/first_edid.py spec/edid_m0.hex)
FIRST_CFLAGS := -mmcs51 --model-large --std-c11 --opt-code-size --fverbose-asm -I. -I$(FIRST_B)/gen -I$(FIRST_BDIR) \
	-Ichip/$(CHIP) -DSILMA_DEBUG=0 -DSILMA_LAB=0 -DSILMA_CLK_RUN=$(if $(filter 1,$(CORE) $(LEARN)),1,0) -DSILMA_BL_PWM=0 -DSILMA_DP=0 -DSILMA_FIRST=1 \
	$(if $(filter 1,$(CORE)),-DSILMA_FIRST_CORE=1) $(if $(filter 1,$(LOOK)),-DSILMA_FIRST_LOOK=1) \
	$(if $(filter 1,$(LINK)),-DSILMA_FIRST_LINK=1) $(if $(filter 1,$(COLOUR)),-DSILMA_FIRST_COLOUR=1) \
	$(if $(filter 1,$(HOLD)),-DSILMA_FIRST_HOLD=$(WHITE_SECONDS)u) $(if $(filter 1,$(LIGHT)),-DSILMA_FIRST_LIGHT=$(WHITE_SECONDS)u) \
	$(if $(filter 1,$(INPUT)),-DSILMA_FIRST_INPUT=1) $(if $(filter 1,$(SHOW)),-DSILMA_FIRST_SHOW=1) \
	$(if $(filter 1,$(LEARN)),-DSILMA_LEARN=1) \
	-DSILMA_BOARD_$(BOARD)=1 -DSILMA_IDATA_LOC=$(IDATA_LOC)u
firstobj     = $(FIRST_B)/obj/$(call modname,$(1)).rel
FIRST_RELS  := $(foreach s,$(FIRST_ASRCS) $(FIRST_CSRCS),$(call firstobj,$(s))) $(FIRST_B)/obj/first_edid.rel
FIRST_GEN   := $(FIRST_B)/gen/dbg_tables.h $(FIRST_B)/gen/layout.inc
.PHONY: first first_id
first: $(FIRST_B)/manifest.json
# the build id as last compiled: a new id (an assembler source changed too) compiles the module that holds it again
$(FIRST_B)/gen/build_id: first_id
	@mkdir -p $(dir $@)
	@echo $(FIRST_BUILD_ID) | cmp -s - $@ || echo $(FIRST_BUILD_ID) > $@
$(foreach s,$(BUILD_ID_SRCS),$(call firstobj,$(s))): $(FIRST_B)/gen/build_id
$(FIRST_B)/gen/dbg_tables.h: $(FIRST_SPEC) tools/gen_debug_tables.py tools/board_spec.py spec/chip/$(CHIP)/boot.tsv
	@mkdir -p $(dir $@)
	$(PYTHON) tools/gen_debug_tables.py spec/first $(dir $@)
$(FIRST_B)/gen/layout.inc: Makefile
	@mkdir -p $(dir $@)
	printf '; made by the Makefile: a first image is bank 0 (spec/first.md)\nHOME_BANK = 0\n' > $@
$(FIRST_B)/gen/first_edid.c: tools/first_edid.py spec/edid_m0.hex
	@mkdir -p $(dir $@)
	$(PYTHON) tools/first_edid.py $@ $(FIRST_B)/edid.hex
$(FIRST_B)/obj/first_edid.rel: $(FIRST_B)/gen/first_edid.c $(FIRST_HDRS) Makefile
	@mkdir -p $(dir $@)
	$(CC) -c $(FIRST_CFLAGS) -o $@ $<
define FIRST_CRULE
$(call firstobj,$(1)): $(1) $(FIRST_HDRS) $(FIRST_GEN) Makefile
	@mkdir -p $$(dir $$@)
	$(CC) -c $(FIRST_CFLAGS) $(if $(filter $(1),$(BUILD_ID_SRCS)),-DSILMA_BUILD_ID=$$(FIRST_BUILD_ID)) -o $$@ $$<
endef
define FIRST_ARULE
$(call firstobj,$(1)): $(1) $(FIRST_GEN) $(FIRST_BDIR)/crt0_pins.s tools/asm_flatten.py Makefile
	@mkdir -p $$(dir $$@)
	$(PYTHON) tools/asm_flatten.py $(1) $$(@:.rel=.asm) $(FIRST_BDIR)/crt0_pins.s
	$(AS) -plosgffw -I$(FIRST_B)/gen $$@ $$(@:.rel=.asm)
endef
$(foreach s,$(FIRST_CSRCS),$(eval $(call FIRST_CRULE,$(s))))
$(foreach s,$(FIRST_ASRCS),$(eval $(call FIRST_ARULE,$(s))))
$(FIRST_B)/first.ihx: $(FIRST_RELS)
	$(CC) -mmcs51 --model-large --code-loc 0x0080 --code-size $$(( $(FIRST_END) - 0x80 )) --xram-loc $(XRAM_LOC) \
		--xram-size $(XRAM_SIZE) --iram-size 256 --idata-loc $(IDATA_LOC) -Wl-u -Wl-j -o $@ $(FIRST_RELS)
# the list of the pins is made from the file of the board, as the code is: what a person wrote about them is the never-write table, and
# this holds the file against it, and the made files against the file, before there is an image (the learner has no pin of any board)
$(FIRST_B)/nw_rules.json: $(NW_SPEC) $(NW_PINS) $(FIRST_BDIR)/crt0_pins.s $(FIRST_BDIR)/board_gen.h $(FIRST_BDIR)/first_writes.tsv tools/gen_never_write.py
	@mkdir -p $(FIRST_B)
	$(PYTHON) tools/gen_board.py --check
	$(PYTHON) tools/gen_never_write.py spec $(FIRST_B)
$(FIRST_B)/manifest.json: $(FIRST_B)/first.ihx $(FIRST_WRITES) $(if $(filter 1,$(LEARN)),,$(FIRST_B)/nw_rules.json) tools/gates/gate_first.py tools/first_pack.py
	$(PYTHON) tools/gates/gate_first.py $(FIRST_B) $(CHIP) $(FIRST_WRITES)
	$(PYTHON) tools/first_pack.py $(FIRST_B) $(BOARD) $(CHIP) $(FIRST_BUILD_ID) $(FIRST_KIND:core=1)

# compile check of the chip-neutral layers against a second chip (spec/chip/README.md, "Second chip"): no link, no
# image; 'make gates' runs the same script as gate chipcompile. CHIP2 = the first chip of spec/chip/ that is not the
# board's: rl6432 for a board with an RL6492
CHIP2 := $(firstword $(filter-out $(CHIP),$(sort $(REGS_CHIPS))))
export CHIP2
.PHONY: compile-rl6432 compile-rl6492
compile-rl6432 compile-rl6492: compile-%: $(GEN)/dbg_tables.h $(CFG)
	SDCC_BIN=$(SDCC_BIN) CFLAGS='$(CFLAGS)' PYTHON=$(PYTHON) SILMA_JOBS=$(SILMA_JOBS) SILMA_CACHE_MODE=$(CACHE_MODE) \
		SILMA_CACHE_DIR=$(SILMA_CACHE_DIR) tools/gates/gate_chipcompile.sh $(CHIP) $* $(B)/chipcc '$(CSRCS)'

# step tables (spec/chip/seq.md, "Step tables"): every row as JSON for the gates and the spec player; a step
# without a table form stops the build (gen_seq.py names the row and the rule); the committed chip/$(CHIP)/seq_tables.c
# and .h must equal a fresh generation (--check). The sequencer lib/seq.c is linked (appended after the kernel, HAL
# and interrupt modules), the tables right after it (linked whole since their first caller, dptx_init)
SEQ_SPEC := $(wildcard spec/chip/*/seq/*.tsv spec/chip/*/field_*.tsv) $(REGS_SPEC) $(NW_SPEC) $(NW_PINS) chip/$(CHIP)/fields.h $(wildcard kernel/isr_*.c) \
	kernel/tick.s chip/$(CHIP)/seq_tables.c chip/$(CHIP)/seq_tables.h $(wildcard $(foreach s,dp vga mem hdmi2,chip/$(CHIP)/seq_tables_$(s).[ch]))
$(GEN)/seq_tables.json: $(SEQ_SPEC) tools/gen_seq.py tools/gen_never_write.py tools/gen_regs.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_seq.py --check --json $@ $(if $(filter 1,$(SILMA_DP)),--with dp) $(if $(VGA_DIR),--with vga) $(if $(MEM_NW),--with mem) $(if $(HDMI2_ON),--with hdmi2)

seq:
	$(foreach b,$(BOARDS),SILMA_BOARD=$(b) $(PYTHON) tools/gen_seq.py &&) true

# band rows of the receiver PHY lock (chip table, INTERFACES L8): the committed chip/$(CHIP)/rxphy_bands.c and .h must
# equal a fresh generation from spec/chip/rl6492/band_rows.tsv, band_cols.tsv, band_derive.tsv and regs.tsv (--check,
# whitespace ignored)
RXPHY_SPEC := spec/chip/rl6492/band_rows.tsv spec/chip/rl6492/band_cols.tsv spec/chip/rl6492/band_derive.tsv $(REGS_SPEC) chip/$(CHIP)/rxphy_bands.c \
	chip/$(CHIP)/rxphy_bands.h chip/$(CHIP)/rxphy_rows.h
$(GEN)/rxphy_bands.ok: $(RXPHY_SPEC) tools/gen_rxphy.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_rxphy.py --check
	@touch $@

# the rows of the lock of the RL6432, whose lock is step tables with slots (tools/gen_rxrows.py)
RXROWS_SPEC := $(wildcard spec/chip/$(CHIP)/rxphy_rows.tsv) $(wildcard chip/$(CHIP)/rxphy_rows.[ch] chip/$(CHIP)/rxphy_port3_rows.[ch]) $(REGS_SPEC) \
	chip/$(CHIP)/chip_cfg.h chip/$(CHIP)/seq_tables.h
$(GEN)/rxphy_rows.ok: $(RXROWS_SPEC) tools/gen_rxrows.py tools/style/cfmt.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_rxrows.py --check
	@touch $@

rxphy:
	$(PYTHON) tools/gen_rxphy.py
	$(foreach b,$(BOARDS),SILMA_BOARD=$(b) $(PYTHON) tools/gen_rxrows.py &&) true

# Silma's own scale-up filter coefficients (design:scaler-coef): the committed chip/$(CHIP)/scaler_coef.c and .h must equal a
# fresh generation from the filter definition spec/video/scaler_coef.tsv (tools/gen_coef.py: windowed sinc, phase 0 =
# unit tap, checked there)
COEF_SPEC := spec/video/scaler_coef.tsv chip/$(CHIP)/scaler_coef.c chip/$(CHIP)/scaler_coef.h
$(GEN)/scaler_coef.ok: $(COEF_SPEC) tools/gen_coef.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_coef.py --check
	@touch $@

# for the chip of every board
coef:
	$(foreach b,$(BOARDS),SILMA_BOARD=$(b) $(PYTHON) tools/gen_coef.py &&) true

# the D-domain dither tables (design:dither): the committed ip/colour/dither_tables.c and .h must equal a fresh
# generation from spec/colour/dither_tables.tsv (tools/gen_dither.py --check, whitespace ignored)
DITHER_SPEC := spec/colour/dither_tables.tsv ip/colour/dither_tables.c ip/colour/dither_tables.h
$(GEN)/dither_tables.ok: $(DITHER_SPEC) tools/gen_dither.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_dither.py --check
	@touch $@

dither:
	$(PYTHON) tools/gen_dither.py

# the computed tone-map curves of the output gamma table (design:hdr): the committed ip/colour/colour_curves.c and .h
# and the host-test vectors tests/host/colour_curve_vectors.h must equal a fresh computation from
# spec/colour/curves.tsv and the table format of spec/colour/pipe.tsv (tools/gen_colour_curves.py --check)
CURVES_SPEC := spec/colour/curves.tsv spec/colour/pipe.tsv ip/colour/colour_curves.c ip/colour/colour_curves.h \
	tests/host/colour_curve_vectors.h ip/colour/colour_srgb.c ip/colour/colour_srgb.h tests/host/colour_srgb_vectors.h
$(GEN)/colour_curves.ok: $(CURVES_SPEC) tools/gen_colour_curves.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_colour_curves.py --check
	@touch $@

curves:
	$(PYTHON) tools/gen_colour_curves.py

# the computed preset matrices of the colour matrix stage (design:colour "Preset matrices"): the committed
# ip/colour/colour_matrices.c and .h, ip/colour/colour_presets.h and the host-test vectors tests/host/colour_matrix_vectors.h must equal a fresh
# computation from spec/colour/matrices.tsv and the matrix format of spec/colour/pipe.tsv
# (tools/gen_colour_matrices.py --check)
MATRICES_SPEC := spec/colour/matrices.tsv spec/colour/luma.tsv spec/colour/pipe.tsv ip/colour/colour_matrices.c ip/colour/colour_matrices.h \
	ip/colour/colour_presets.h tests/host/colour_matrix_vectors.h
$(GEN)/colour_matrices.ok: $(MATRICES_SPEC) tools/gen_colour_matrices.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_colour_matrices.py --check
	@touch $@

matrices:
	$(PYTHON) tools/gen_colour_matrices.py

# the board's EDID description ($(BDIR)/edid_cfg.c), its bytes (spec/edid_m0.hex, spec/edid_bob.hex) and the
# image's EDID table ($(BDIR)/edid_bytes.c) are generated from spec/edid.tsv, spec/monitors.tsv and the panel's
# file (design:edid-caps): the files must equal a fresh generation (--check, whitespace
# ignored); test_edid_gen checks that lib/edid_gen.c makes the same bytes from the description. The image links the table only, not the generator (beta-2 space work: about 3 KB in every variant).
# the byte image of the build: spec/edid_bob.hex in a bob image (POLICY_BOB 1, design:interlace), else edid_m0.hex
HEX_DIR  := $(if $(PANEL_TRY),$(PAIR_DIR),spec)
EDID_HEX := $(HEX_DIR)/$(if $(shell grep -q '^\#define POLICY_BOB 1' lib/policy_limits.h && echo y),edid_bob.hex,edid_m0.hex)
EDID_SPEC := spec/edid.tsv spec/monitors.tsv $(HEX_DIR)/edid_m0.hex $(HEX_DIR)/edid_bob.hex $(PAIR_DIR)/edid_cfg.c $(PAIR_DIR)/edid_bytes.c \
	$(PAIR_DIR)/edid_feat.c spec/audio/offer.tsv lib/edid_feat.h lib/edid_gen.h spec/edid_m0.md spec/video/panel_limits.tsv $(PAIR_FILES)
# what tools/edid_fit.py reads for a panel of another size than the list was drawn up for (spec/edid_m0.md)
EDID_FIT := tools/edid_fit.py spec/video/policy_limits.tsv spec/video/cta_vics.tsv spec/video/dmt_timings.tsv
$(GEN)/edid_cfg.ok: $(EDID_SPEC) $(EDID_FIT) tools/gen_edid.py tools/edid_values.py tools/gen_consts.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_edid.py --check
	@touch $@

edid:
	$(PYTHON) tools/gen_edid.py

# the audio description as a header, of the compile-only descriptions tests/host/boards/audio_*/: committed files = fresh generation
AUDIO_CFGS := $(wildcard tests/host/boards/audio_*)
$(GEN)/audio_cfg.ok: $(BOARDS:%=hw/boards/%.conf) hw/schema.conf spec/audio/offer.tsv $(wildcard spec/chip/*/audio.tsv) tools/target.py tools/silmalib/conf.py \
		$(wildcard tests/host/boards/audio_*/audio.tsv) $(AUDIO_CFGS:%=%/audio_cfg.h) tools/gen_audio_cfg.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_audio_cfg.py --check
	@touch $@

audiocfg:
	$(PYTHON) tools/gen_audio_cfg.py

# what the files in hw/ can say, as the tables of hw/README.md
boardgen:
	$(PYTHON) tools/gen_hw_readme.py

# compile check of the audio modules (design:audio): a DEBUG image links with the audio description tests/host/boards/audio_dout
# (digital outputs, no DAC code), audio_linein (the DAC and the line-in converter) and audio_none (no audio code at all). Links only: no gates, no image files.
# Then the other parts that no board of hw/boards/ has: a backlight dimmed by the chip (links), an infrared receiver and the HDMI CEC wire (with the gates)
audio-configs:
	for k in 'dout -dac,+dout' 'linein +linein' 'none -dac'; do $(MAKE) BOARD=$(BOARD) DEBUG=1 LAB=0 LAYOUT=l0 PARTS=-usb-c,$${k#* } \
		build/$(BOARD)-debug-audio-$${k%% *}/link/silma.ihx || exit 1; done
	$(PYTHON) tools/gates/audio_configs.py build/$(BOARD)-debug-audio-dout/link/silma.map build/$(BOARD)-debug-audio-none/link/silma.map \
		build/$(BOARD)-debug-audio-linein/link/silma.map
	$(MAKE) BOARD=$(BOARD) DEBUG=0 LAB=0 PARTS=-usb-c LAYOUT=l0 BACKLIGHT=hw-pwm build/$(BOARD)-hw-pwm/link/silma.ihx
	$(MAKE) BOARD=$(BOARD) DEBUG=1 LAB=0 PARTS=-usb-c LAYOUT=l0 BACKLIGHT=hw-pwm build/$(BOARD)-debug-hw-pwm/link/silma.ihx
	$(MAKE) BOARD=$(BOARD) DEBUG=1 LAB=0 PARTS=-usb-c$(comma)+infrared$(comma)+cec LAYOUT=l1b gates

# the OSD font source spec/osd/font_12x18.txt (glyph bitmaps from the public-domain 9x18 console font) must equal a
# fresh generation (tools/gen_osd_font_src.py --check)
$(GEN)/osd_glyphs.ok: spec/osd/font_12x18.txt tools/gen_osd_font_src.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_osd_font_src.py --check >/dev/null
	@touch $@

# the OSD constants ip/osd/osd_tables.h (chip-format values, driver values of spec/osd/driver.tsv, the board's
# orientation) and the code bank 2 page programs ip/osd/osd_tiles.[ch] must equal a fresh generation (--check); a
# build for another panel than the board's own has made its own stream before (OSD_PDIR) and checks the constants only; a
# build of an input variant (OSD_VARIANT: dp, audio) checks the files of variant/<name>/ip/osd/ too (spec/osd/menu_dp.tsv,
# menu_audio.tsv, spec/osd/README.md "Input rows in DP builds", "Audio page"; tests/host/test_gen_osd_page.py builds
# those streams in every host test run). The first board's builds check the streams of the second boards too, a second
# board's builds their own
OSD_FILES       := ip/osd/osd_tiles.h $(OSD_STREAM)
OSD_CHECK_ALSO  := $(if $(OSD_BDIR),,$(OSD_SECOND))
OSD_SPEC := spec/osd/font_12x18.txt spec/osd/palette.tsv spec/osd/pages.tsv spec/osd/layout.tsv spec/osd/limits.tsv \
	spec/osd/driver.tsv $(PAIR_FILES) ip/osd/osd_tables.h \
	spec/osd/style.tsv spec/osd/style_palette.tsv spec/osd/menu.tsv spec/osd/lines.tsv spec/menu/consumers.tsv \
	spec/osd/panel_profiles.tsv lib/osd_menu.h \
	$(wildcard spec/osd/tiles_*.txt) $(wildcard spec/osd/glyphs_*.txt) spec/osd/letters_inter.txt $(OSD_FILES:%=$(OSD_BDIR)%) \
	$(foreach b,$(OSD_CHECK_ALSO),$(OSD_FILES:%=variant/$(b)/%) hw/boards/$(b).conf) \
	$(if $(OSD_VARIANT),spec/osd/menu_$(OSD_VARIANT).tsv spec/osd/menu_audio.tsv spec/osd/menu_hdmi.tsv $(OSD_FILES:%=$(OSD_VDIR)%))
# The page check (a minute or more) goes through the check result cache (tools/build_cache/check_cache.py
# --python): a pass is kept by the files the generator reads (this rule's inputs, OSD_PAGE_READS, .clang-format for
# the pinned formatter); every run is traced, and a read outside them fails the build (CHECK-CACHE), so the lists
# stay complete. The variants and the gate self-test's cases share one run per tree.
OSD_VGA_SPEC := spec/osd/menu_vga.tsv spec/osd/menu_hdmi_vga.tsv spec/osd/menu_dp_vga.tsv
OSD_PAGE_READS := budget.toml toolchain.lock $(REGS_SPEC) $(BOARDS:%=hw/boards/%.conf) hw/tested.conf spec/keys/hints.tsv \
	spec/menu/values.tsv spec/osd/char_cmd.tsv spec/osd/font_inter_metrics.tsv spec/osd/row_cmd.tsv \
	spec/osd/menu_audio.tsv spec/osd/menu_hdmi.tsv spec/osd/menu_mem.tsv spec/osd/menu_hdmi2.tsv $(OSD_VGA_SPEC) spec/osd/window_fields.tsv $(wildcard hw/panels/*.conf)
# a second board ($(3)): its chip's register table instead of this board's
OSD_PAGE_CHECK = $(if $(3),SILMA_BOARD=$(3) SILMA_PANEL=) SILMA_CACHE_MODE=$(CACHE_MODE) SILMA_CACHE_DIR=$(SILMA_CACHE_DIR) $(PYTHON) \
	tools/build_cache/check_cache.py --python --name osd-page$(1) --input '$(filter-out $(CFG),$^) \
	$(OSD_PAGE_READS) $(if $(3),$(REGS_CHIPS:%=spec/chip/%/regs.tsv)) hw/chips hw/boards .clang-format' --exists '.git' --env 'SILMA_BOARD SILMA_PANEL SILMA_CLANG_FORMAT SILMA_FORMAT_HOST SILMA_FORMAT_SCRATCH' \
	--allow-exec 'clang-format clang-format-19 git ssh' -- $(PYTHON) tools/gen_osd_page.py --tiles $(2) --check
$(GEN)/osd_tables.ok: $(OSD_SPEC) tools/gen_osd.py tools/gen_osd_page.py tools/osd_design.py tools/osd_layout.py \
		tools/osd_preview.py tools/style/cfmt.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_osd.py --check
	$(if $(OSD_PDIR),,$(call OSD_PAGE_CHECK))
	$(if $(OSD_PDIR),,$(if $(OSD_VARIANT),$(call OSD_PAGE_CHECK,-$(OSD_VARIANT),--inputs $(OSD_VARIANT))))
	$(if $(OSD_PDIR),,$(foreach b,$(OSD_CHECK_ALSO),$(call OSD_PAGE_CHECK,-$(b),,$(b)) &&) true)
	@touch $@

osd:
	$(PYTHON) tools/gen_osd.py
	$(PYTHON) tools/gen_osd_page.py --tiles
	$(PYTHON) tools/gen_osd_page.py --tiles --inputs dp
	$(PYTHON) tools/gen_osd_page.py --tiles --inputs audio
	$(foreach b,$(OSD_SECOND),SILMA_BOARD=$(b) SILMA_PANEL= $(PYTHON) tools/gen_osd_page.py --tiles &&) true

# named constants of spec rows (tools/gen_consts.py JOBS): the committed headers must equal a fresh generation
CONSTS_SPEC := spec/chip/$(CHIP)/dpll_fit.tsv spec/chip/$(CHIP)/learn_grid.tsv spec/video/disp_timing.tsv spec/video/hr_disp.tsv spec/video/hr_lq.tsv spec/video/hr_lab.tsv spec/video/hr2.tsv spec/video/lab_tcrc.tsv spec/video/lab_ring.tsv spec/video/rx_timing.tsv spec/video/lq_limits.tsv spec/video/learn_limits.tsv spec/video/policy_limits.tsv spec/video/avi_fields.tsv spec/colour/range.tsv spec/colour/luma.tsv spec/colour/ycc.tsv spec/colour/sharp.tsv spec/colour/contrast.tsv spec/colour/dither.tsv spec/colour/pipe.tsv spec/power/pwr_timing.tsv spec/power/hr_pwr.tsv spec/core_test.tsv spec/cec/timing.tsv spec/cec/messages.tsv \
	$(PAIR_FILES) spec/video/panel_limits.tsv spec/update/format.tsv spec/update/protocol.tsv \
	chip/$(CHIP)/chip_dpll_fit.h chip/$(CHIP)/chip_learn_grid.h svc/disp_timing.h svc/hr_disp.h svc/hr_lq.h svc/hr_lab.h svc/hr2.h svc/lab_tcrc.h svc/lab_ring.h svc/rx_timing.h lib/lq_limits.h lib/learn_limits.h lib/policy_limits.h svc/avi_fields.h ip/colour/colour_range.h ip/colour/colour_luma.h ip/colour/colour_ycc.h ip/colour/colour_sharp.h ip/colour/colour_contrast.h ip/colour/colour_dither.h ip/colour/colour_pipe.h svc/pwr_timing.h svc/hr_pwr.h ip/core/core_test_blk.h hal/cec_timing.h lib/cec_words.h \
	$(PAIR_DIR)/panel_policy.h lib/upd_fmt.h lib/upd_proto.h
$(GEN)/consts.ok: $(CONSTS_SPEC) tools/gen_consts.py tools/style/cfmt.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_consts.py --check
	@touch $@

consts:
	$(PYTHON) tools/gen_consts.py

# the module lists: mk/modules.mk (included above) equals a fresh generation from the module table
$(GEN)/modules.ok: spec/build/modules.tsv mk/modules.mk tools/gen_modules.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_modules.py --check
	@touch $@

modules:
	$(PYTHON) tools/gen_modules.py

mk/modules.mk:
	$(PYTHON) tools/gen_modules.py

# debug slave command codes (spec/debug_cmds.tsv, the one protocol source): kernel/dbg_cmd.h and the host module
# tools/dbg_cmds.py must equal a fresh generation (--check)
$(GEN)/dbgcmds.ok: spec/debug_cmds.tsv tools/gen_dbg_cmds.py tools/style/cfmt.py kernel/dbg_cmd.h tools/dbg_cmds.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_dbg_cmds.py --check
	@touch $@

dbgcmds:
	$(PYTHON) tools/gen_dbg_cmds.py

# key sets, key timing and the menu pages of the host tests (spec/keys/README.md): the committed
# files must equal a fresh generation (tools/gen_keys.py --check); the generated files in KEYS_SPEC are the committed
# outputs, listed so that an edit of one re-runs the check
KEYS_SPEC := spec/keys/keysets.tsv spec/keys/timing.tsv spec/keys/hints.tsv $(BOARDS:%=hw/boards/%.conf) hw/tested.conf spec/osd/menu.tsv \
	spec/menu/values.tsv spec/menu/consumers.tsv lib/key_event.h lib/key_timing.h tests/host/key_sets.h \
	tests/host/menu_pages.h spec/osd/menu_dp.tsv spec/osd/menu_audio.tsv spec/osd/menu_hdmi.tsv spec/osd/menu_mem.tsv spec/osd/menu_hdmi2.tsv $(OSD_VGA_SPEC) \
	hw/schema.conf $(wildcard hw/chips/*.conf spec/chip/*/boot.tsv)
$(GEN)/keys.ok: $(KEYS_SPEC) tools/gen_keys.py tools/target.py tools/board_spec.py tools/silmalib/conf.py tools/silmalib/values.py tools/osd_design.py tools/style/cfmt.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_keys.py --check
	@touch $@

# every key set: the rocker's here, the infrared remote's in ir
keys: ir
	$(PYTHON) tools/gen_keys.py

# the timings an analog input is looked up in (spec/vga/README.md): the committed header equals a fresh generation
$(GEN)/vgamodes.ok: spec/vga/modes.tsv lib/vga_rows.h tools/gen_vga_modes.py tools/style/cfmt.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_vga_modes.py --check
	@touch $@

vgamodes:
	$(PYTHON) tools/gen_vga_modes.py

# the EDID of the analog input (spec/vga/README.md "DDC and EDID"), of its table, the mode table and the HDMI input's EDID
VGA_EDID_FILES := $(if $(VGA_OWN),spec/board/$(BOARD)_vga_edid.hex $(BDIR)/vga_edid.h,spec/vga/edid.hex tests/host/boards/vga_emu/vga_edid.h)
$(GEN)/vgaedid.ok: spec/vga/edid.tsv spec/vga/modes.tsv $(VGA_EDID_FILES) hw/boards/$(BOARD).conf $(EDID_SPEC) $(EDID_FIT) \
		tools/gen_vga_edid.py tools/gen_board.py tools/gen_vga_modes.py tools/gen_edid.py tools/edid_values.py tools/style/cfmt.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_vga_edid.py --check $(if $(VGA_DIR),--with vga)
	@touch $@

vgaedid:
	$(PYTHON) tools/gen_vga_edid.py

# the infrared remote (spec/ir/README.md): the committed files must equal a fresh generation
IR_SPEC := spec/ir/decoder.tsv spec/ir/nec.tsv spec/ir/remotes.tsv $(BOARDS:%=hw/boards/%.conf) lib/key_event.h chip/$(CHIP)/chip_cfg.h ip/ir/ir_nec.h
$(GEN)/ir.ok: $(IR_SPEC) tools/gen_ir.py tools/style/cfmt.py $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_ir.py --check
	@touch $@

ir:
	$(PYTHON) tools/gen_ir.py

# saved settings and the VCP list (spec/settings/, spec/ddcci/)
settings:
	$(PYTHON) tools/gen_settings.py

# modules compiled but not linked yet (no caller in the image): SDCC compiles them with the flags of the build, so the
# 8051 target is proven before they are linked; unlinked.txt lists their areas in bytes (XSEG = the XDATA they will
# take, large-model parameters included). The colour stage verbs are linked only in DEBUG builds with the proof
# command (design:colour) until a user setting calls them; so are the computed tone-map curves (design:hdr). The LVDS
# output waits for a board with such a panel (spec/lvds/README.md); its driver is the RL6492's alone. The numbers and the
# timing search of the analog input (spec/vga/README.md) are linked only in an image with that input.
UNLINKED_SRCS := $(filter-out $(CSRCS),ip/colour/colour.c ip/colour/colour_curves.c ip/colour/colour_matrices.c \
	lib/lvds_plan.c $(if $(filter rl6492,$(CHIP)),ip/lvds/lvds_tx.c) \
	lib/vga_adj.c lib/vga_clk.c lib/vga_mode.c lib/vga_store.c $(if $(filter rl6432,$(CHIP)),lib/phase_window.c))
$(B)/unlinked/unlinked.txt: $(UNLINKED_SRCS) $(HDRS) $(CFG) tools/unlinked_areas.awk
	@mkdir -p $(@D)
	$(foreach s,$(UNLINKED_SRCS),$(CC) -c $(CFLAGS) -o $(@D)/$(subst /,_,$(basename $(s))).rel $(s) &&) true
	($(foreach s,$(UNLINKED_SRCS),awk -v src=$(s) -f tools/unlinked_areas.awk $(@D)/$(subst /,_,$(basename $(s))).rel &&) \
		true) > $@
	@cat $@

# the debug slave's peek and poke allowlists (kernel/isr_exint1.c); LAB builds also the LAB write table (svc/svc_lab.c),
# DEBUG DP builds also the peek rows of the USB-C / DP receiver pages behind the gate TC (spec/chip/rl6492/debug/dp/debug_peek_allow_dp.tsv),
# the images with the infrared decoder the peek row of its page. One run makes both files (grouped target), before the modules that include the header
$(GEN)/dbg_tables.h $(GEN)/dbg_tables.json &: $(DBG_SPEC) tools/gen_debug_tables.py tools/board_spec.py spec/chip/$(CHIP)/boot.tsv $(CFG)
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_debug_tables.py $(DBG_DIR) $(GEN) $(if $(filter 1,$(SILMA_LAB)),--lab) \
		$(if $(filter 1-1,$(DEBUG)-$(SILMA_DP)),--dp) $(if $(IR_IMAGE),--ir) $(if $(filter 1-1,$(DEBUG)-$(SILMA_VGA)),--vga)

$(CCO)/%.rel: | $(GEN)/dbg_tables.h
	@mkdir -p $(CCO)

# one compile per module makes the object and the typed AST the gates read (--dump-ast, into ASTC), through the
# object cache (tools/build_cache/sdcc_cache.py prints the compile command and 'cache hit' or 'cache miss')
# ($$(TOOLCHAIN_ID): expanded when the recipe runs, not when the rules are made, so reading this Makefile never
# asks for the toolchain)
define CRULE
$(call objname,$(1)): $(1) $(HDRS) $(GEN)/dbg_tables.h Makefile $(CFG) $(TREE)
	@mkdir -p $(CCO) $(ASTC) $(CREC)
	@$(PYTHON) tools/build_cache/sdcc_cache.py --store $(SILMA_CACHE_DIR) --mode $(CACHE_MODE) \
		--toolchain-id $$(TOOLCHAIN_ID) --ast $(ASTC)/$(call modname,$(1)).ast --record $(CREC)/$(call modname,$(1)).json \
		-- $(CC) -c $(strip $(call mflags,$(1))) --dump-ast -o $$@ $(1)
endef
$(foreach s,$(CSRCS),$(eval $(call CRULE,$(s))))

# the flash layout as the assembler sees it (kernel/crt0.s and kernel/vectors.s include it): HOME_BANK
$(GEN)/layout.inc: Makefile $(CFG)
	@mkdir -p $(GEN)
	printf '; made by the Makefile from LAYOUT=$(LAYOUT) (spec/update/layout.md)\nHOME_BANK = $(HOME_BANK)\n' > $@

# the assembler and the gates get the text with the board's macros written out (kernel/crt0.s includes the pins of the
# reset entry, $(BDIR)/crt0_pins.s, kernel/isr_timer1.s the backlight pin, bl_pin.s)
ASM_PINS := $(BDIR)/crt0_pins.s $(BDIR)/bl_pin.s
define ARULE
$(call objname,$(1)): $(1) Makefile $(CFG) $(GEN)/layout.inc $(ASM_PINS) tools/asm_flatten.py
	@mkdir -p $(CCO)
	$(PYTHON) tools/asm_flatten.py $(1) $(CCO)/$(subst /,_,$(basename $(1))).asm $(ASM_PINS)
	$(AS) -plosgffw -I$(GEN) $$@ $(CCO)/$(subst /,_,$(basename $(1))).asm
endef
$(foreach s,$(ASRCS),$(eval $(call ARULE,$(s))))

# the frames of the functions at shared places: the files of OBJ from the compiler's. It refuses an image whose call graph is
# not whole
ifeq ($(FRAMES),1)
LINK_DEPS := $(OBJ)/frames.txt
$(OBJ)/frames.txt: $(OBJS) tools/frame_overlay.py tools/frame_overlay.allow tools/gates/asmscan.py $(CFG)
	rm -rf $(CURDIR)/$(OBJ)
	$(PYTHON) tools/frame_overlay.py --in $(CCO) --out $(OBJ) --allow tools/frame_overlay.allow --as $(AS) --inc $(GEN) \
		--lib $(SDCC_BIN)/../share/sdcc/lib/mcs51-large/libsdcc.lib --jobs $(SILMA_JOBS) $(notdir $(basename $(OBJS)))
else
LINK_DEPS := $(OBJS)
endif

# Banked link (docs/banking.md, link note; M1b gamma): SDCC 4.6.5 sdld's ROM checks (memory summary -M and
# code size -C, both added by the driver) report 'Insufficient ROM' for any area above 0xFFFF, and the driver then
# writes no image. With banking the driver link is run for its linker script silma.lk; only that message is
# tolerated, -M and -C are removed and sdld links again. Any other link error stops the build; tools/linkcheck.py
# checks the range of every code area (main area, HICODE, BANK1) after the link instead. The linker knows no size of an
# object at a fixed XDATA address: tools/fixed_map.py refuses an image with two of them on the same bytes.
define BANKED_LINK
	$(CC) $(LDFLAGS) -o $@ $(LOBJS) > $(LNK)/link-driver.log 2>&1 || grep -q 'Insufficient ROM' $(LNK)/link-driver.log || \
		{ cat $(LNK)/link-driver.log; exit 1; }
	sed -i -e '/^-M$$/d' -e '/^-C /d' $(LNK)/silma.lk
	$(SDCC_BIN)/sdld -nf $(LNK)/silma.lk
endef
$(LNK)/silma.ihx: $(LINK_DEPS) tools/linkcheck.py tools/fixed_map.py tools/fixed_map.allow $(CFG)
	@mkdir -p $(LNK)
	$(if $(BANK1_SRCS)$(BANK2_SRCS)$(BANK3_SRCS)$(BANK4_SRCS)$(BANK5_SRCS)$(BANK6_SRCS)$(BANK7_SRCS),$(BANKED_LINK),$(CC) $(LDFLAGS) -o $@ $(LOBJS))
	$(PYTHON) tools/linkcheck.py $(LNK)/silma.map --main-end $(CODE_END) --xram $(XRAM_WINDOW) --hicode $(HICODE_LOC):$(HICODE_END) \
		--bank1 $(BANK1_LOC):$(BANK1_END) --bank2 $(BANK2_LOC):$(BANK2_END) \
		--bank3 $(BANK3_LOC):$(BANK3_END) --bank4 $(BANK4_LOC):$(BANK4_END) --bank5 $(BANK5_LOC):$(BANK5_END) \
		--bank6 $(BANK6_LOC):$(BANK6_END) $(if $(BANK7_SRCS),--bank7 $(BANK7_LOC):$(BANK7_END)) || \
		{ rm -f $@; exit 1; }
	$(PYTHON) tools/fixed_map.py --asm $(CCO) --records $(CREC) --window $(XRAM_WINDOW) --allow tools/fixed_map.allow \
		--jobs $(SILMA_JOBS) --out $(LNK)/fixed_xdata.txt $(notdir $(basename $(OBJS))) || { rm -f $@; exit 1; }

# compile and link only: no gate runs and nothing is packed, so no file a board takes comes out of it
.PHONY: link
link: $(LNK)/silma.ihx

# gates (tools/gates/run_gates.sh) must pass before the image is packed
ifeq ($(FORCE_GATES),1)
.PHONY: $(GATES)/PASS
endif
# the checks that a committed generated file equals a fresh generation; BOARD_OK: those whose files a FIRST_ONLY board or its
# chip does not have yet (the build of the board it borrows them from checks them, and the keys of every board); its own page
# stream it checks itself
BOARD_OK := rxphy_bands edid_cfg vgaedid osd_tables consts keys ir
GEN_OK   := scaler_coef dither_tables colour_curves colour_matrices audio_cfg osd_glyphs dbgcmds vgamodes modules \
	$(if $(filter 1,$(FIRST_ONLY)),rxphy_rows $(if $(OSD_BDIR),osd_tables),$(BOARD_OK))
$(GATES)/PASS: $(LNK)/silma.ihx $(GEN)/nw_rules.json $(GEN)/dbg_tables.json $(GEN)/fields.json $(GEN)/seq_tables.json \
		$(GEN_OK:%=$(GEN)/%.ok) $(B)/unlinked/unlinked.txt $(REPO_FILES) $(CFG) $(TREE)
	@mkdir -p $(GATES)
	rm -f $@
	SDCC_BIN=$(SDCC_BIN) CHIP=$(CHIP) BOARD=$(BOARD) PAIR_DIR=$(PAIR_DIR) LAYOUT=$(LAYOUT) CFLAGS='$(CFLAGS)' PYTHON=$(PYTHON) SILMA_JOBS=$(SILMA_JOBS) \
		TRIAL=$(filter 1,$(FIRST_ONLY)) \
		SILMA_CACHE_MODE=$(CACHE_MODE) SILMA_GATE_CACHE_MODE=$(GATE_CACHE_MODE) SILMA_CACHE_DIR=$(SILMA_CACHE_DIR) \
		tools/gates/run_gates.sh $(B) \
		'$(CSRCS)' '$(ASRCS)'
	@touch $@

ifeq ($(FORCE_FULL),1)
gates:
	rm -rf $(CURDIR)/$(B)
	@$(SUBMAKE) gates-build
else
gates: gates-build
endif
gates-build: $(GATES)/PASS

# what of a build is borrowed or a stand-in; the packer takes such a build only as a trial image (tools/pack.py)
STANDIN_FILES = $(shell grep -lE 'STAND-IN|SILMA_STANDIN' $(CSRCS) $(ASRCS) $(HDRS)) $(STANDIN_HDRS) \
	$(if $(STANDIN),$(filter $(MADE)/$(STANDIN)/%,$(CSRCS) $(ASRCS)))
# prints them: what an image of this build may not be packed for a flash for
.PHONY: stand-ins
stand-ins:
	@echo $(sort $(STANDIN_FILES))

# the full firmware of a FIRST_ONLY board after its gates, as one file for the emulator (docs/porting-guide.md, "The trial
# image"): no bank file, no sector list and no manifest, so no writer takes it
.PHONY: trial
trial: $(B)/trial/trial.json
# layout l1b: with the loader of this board as bank 0 (LOADER_BIN=FILE: another one) and the image as an update package
TRIAL_LDR = $(if $(filter l1b,$(LAYOUT)),$(or $(LOADER_BIN),$(LDR_B)/loader.bin))
$(B)/trial/trial.json: $(GATES)/PASS tools/pack.py tools/board_spec.py tools/gates/gate_hdcpguard.py \
		spec/chip/$(CHIP)/boot.tsv $(FLASH_SPEC) \
		$(if $(TRIAL_LDR),$(TRIAL_LDR) tools/fwpkg.py spec/update/format.tsv)
	rm -rf $(CURDIR)/$(B)/trial
	@mkdir -p $(@D)
	$(PYTHON) tools/pack.py --trial --ihx $(LNK)/silma.ihx --out $(@D) --name silma-$(VARIANT) --build-id $(BUILD_ID) \
		--variant board=$(BOARD) --variant debug=$(DEBUG) --variant clk_run=$(SILMA_CLK_RUN) \
		$(if $(filter 1,$(DARK)),--variant dark=1) $(if $(VGA_DIR),--variant vga=1) $(if $(MEM_NW),--variant mem=1) --chip $(CHIP) --board $(BOARD) --panel $(PANEL) \
		--common-end $(MAIN_END) --lock toolchain.lock --stand-in $(sort $(STANDIN_FILES)) --skipped $(GATES)/skipped.tsv \
		--extra $(LNK)/silma.noi --extra $(LNK)/silma.map $(if $(TRIAL_LDR),--layout l1b --loader $(TRIAL_LDR))
	$(PYTHON) tools/gates/gate_hdcpguard.py . --board $(BOARD) --out $(@D) --report $(GATES)/hdcpguard_out.txt \
		$(if $(TRIAL_LDR),--layout l1b) \
		|| { rm -rf $(CURDIR)/$(B)/trial; exit 1; }

# the same image for the board itself, in the files of a first image: only what spec/chip/$(CHIP)/trial.tsv allows
.PHONY: trial-board
trial-board: $(B)/trial-board/manifest.json
$(B)/trial-board/manifest.json: $(B)/trial/trial.json tools/trial_board.py tools/first_pack.py tools/first_edid.py \
		tools/board_spec.py tools/edid_values.py spec/edid.tsv spec/monitors.tsv $(PAIR_FILES) $(wildcard spec/chip/$(CHIP)/trial.tsv)
	rm -rf $(CURDIR)/$(B)/trial-board
	$(PYTHON) tools/trial_board.py $(B)/trial $(@D)

# the packed outputs pass gate_bootmark.py (marker bytes, sector list, write-order stage image) or are all removed
$(OUT)/manifest.json: $(GATES)/PASS tools/pack.py tools/dbg_cmds.py tools/gates/gate_bootmark.py tools/gates/gate_hdcpguard.py tools/board_spec.py \
		spec/chip/$(CHIP)/boot.tsv $(FLASH_SPEC) \
		$(if $(filter l1b,$(LAYOUT)),tools/fwpkg.py spec/update/format.tsv $(LOADER_BIN))
	rm -rf $(CURDIR)/$(OUT)
	@mkdir -p $(OUT)
	$(PYTHON) tools/pack.py --ihx $(LNK)/silma.ihx --out $(OUT) --name silma-$(VARIANT) --build-id $(BUILD_ID) \
		--variant board=$(BOARD) --variant debug=$(DEBUG) --variant lab=$(SILMA_LAB) --variant clk_run=$(SILMA_CLK_RUN) \
		$(if $(filter 1,$(SILMA_DP)),--variant dp=1) $(if $(VGA_DIR),--variant vga=1) $(if $(MEM_NW),--variant mem=1) $(if $(BL_TRY),--variant backlight=$(BL_TRY)) --stand-in $(sort $(STANDIN_FILES)) \
		--chip $(CHIP) --board $(BOARD) --panel $(PANEL) --marker $(BOOT_MARKER) --common-end $(MAIN_END) --lock toolchain.lock \
		--extra $(LNK)/silma.noi --extra $(LNK)/silma.map --extra-dir rst $(OBJ)/*.rst \
		$(if $(filter l1b,$(LAYOUT)),--layout l1b $(if $(LOADER_BIN),--loader $(LOADER_BIN)))
	$(PYTHON) tools/gates/gate_bootmark.py $(OUT) silma-$(VARIANT) --marker $(BOOT_MARKER) --board $(BOARD) --chip $(CHIP) \
		--common-end $(MAIN_END) --report $(GATES)/bootmark.txt $(if $(filter l1b,$(LAYOUT)),--layout l1b) \
		|| { rm -rf $(CURDIR)/$(OUT); exit 1; }
	$(PYTHON) tools/gates/gate_hdcpguard.py . --board $(BOARD) --out $(OUT) --report $(GATES)/hdcpguard_out.txt \
		$(if $(filter l1b,$(LAYOUT)),--layout l1b) \
		|| { rm -rf $(CURDIR)/$(OUT); exit 1; }

# ---- host tests of lib/ (no target code)
HT := build/host
HOSTCFLAGS := -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=undefined,address -fno-sanitize-recover=all -I. -Ichip/$(CHIP) \
	$(if $(PANEL_TRY),-I$(PAIR_DIR)) -I$(BDIR)

HTHDRS := tests/host/expect.h port/compiler.h

# coverage of the same tests: gcov counts and the sanitizers do not mix, so a build of its own without them
HTC := build/host-cov
.PHONY: host-cov
host-cov:
	rm -rf $(CURDIR)/$(HTC)
	@$(SUBMAKE) HT=$(HTC) HOSTCFLAGS='$(filter-out -fsanitize=% -fno-sanitize-recover=%,$(HOSTCFLAGS)) --coverage' \
		host-test
	$(PYTHON) tools/host_cov.py $(HTC) . $(HTC)/coverage.tsv $(HTC)/uncovered.tsv

# the work arena proof (lib/work_arena.h): the host tests of the arena's users rebuilt with every public
# verb wrapped (ld --wrap) so that a call from outside the user's file poisons the arena first; they must
# pass with the poison bytes 00, A5 and FF (no value kept in the arena from one call to the next)
ARENA_VERBS_MP := mode_policy_decide mode_policy_start
ARENA_VERBS_DP := disp_dpll_nf disp_plan_1to1 disp_plan_scaled disp_sync_bob disp_scale_bob disp_scale_plan \
	disp_fsync_ok disp_sync_delay disp_stream
# the image updater (lib/upd_int.h struct upd_work): the entries its glue svc/svc_upd.c calls (the test includes
# the glue's source, so its own verbs cannot be wrapped; not upd_log_scan, which lib/upd_ci.c calls mid-COMMIT)
ARENA_VERBS_UPD := upd_ci_start upd_ci_ready upd_ci_serve upd_ci_open upd_ci_abort upd_confirm
ARENA_VERBS_CLK := dp_clk_plan
ARENA_VERBS_MSA := dp_msa_pixel_khz dp_msa_check dp_msa_refusal
ARENA_TESTS := test_dp_clk test_dp_msa test_mode_policy test_edid_caps test_disp_plan test_dpll_nf test_disp_plan_ref test_svc_upd
ARENA_DEPS := lib/work_arena.c lib/work_arena.h lib/long_div.c lib/long_div.h tests/host/work_arena_poison.c tests/host/work_arena_poison.h \
	tests/host/work_arena_wrap_mp.c tests/host/work_arena_wrap_dp.c tests/host/work_arena_wrap_upd.c tests/host/work_arena_wrap_clk.c \
	tests/host/work_arena_wrap_msa.c
ARENA_ON :=
ARENA_MP :=
ARENA_DP :=
ARENA_UPD :=
ARENA_CLK :=
ARENA_MSA :=
host-test-arena:
	@$(SUBMAKE) HT=$(HT)/arena ARENA_ON='tests/host/work_arena_poison.c' \
		ARENA_MP='tests/host/work_arena_wrap_mp.c $(foreach v,$(ARENA_VERBS_MP),-Wl,--wrap=$(v))' \
		ARENA_DP='tests/host/work_arena_wrap_dp.c $(foreach v,$(ARENA_VERBS_DP),-Wl,--wrap=$(v))' \
		ARENA_UPD='tests/host/work_arena_wrap_upd.c $(foreach v,$(ARENA_VERBS_UPD),-Wl,--wrap=$(v))' \
		ARENA_CLK='tests/host/work_arena_wrap_clk.c $(foreach v,$(ARENA_VERBS_CLK),-Wl,--wrap=$(v))' \
		ARENA_MSA='tests/host/work_arena_wrap_msa.c $(foreach v,$(ARENA_VERBS_MSA),-Wl,--wrap=$(v))' \
		$(foreach t,$(ARENA_TESTS),$(HT)/arena/$(t))
	@set -e; for p in 00 A5 FF; do for t in $(ARENA_TESTS); do \
		a=; if [ $$t = test_svc_upd ]; then a=$(HT)/arena/upd; fi; \
		SILMA_ARENA_POISON=$$p $(HT)/arena/$$t $$a > $(HT)/arena/$$t-$$p.log 2>&1 || \
			{ echo "host-test-arena: $$t FAIL with poison $$p ($(HT)/arena/$$t-$$p.log)"; exit 1; }; \
	done; done; echo "PASS: host-test-arena ($(words $(ARENA_TESTS)) tests x poison 00 A5 FF)"

host-test: $(HT)/test_vga_clk $(HT)/test_vga_mode $(HT)/test_in_vga $(HT)/test_svc_vga $(HT)/test_vga_adj $(HT)/test_vga_store $(HT)/test_vga_auto $(HT)/test_vga_edid \
	$(HT)/test_settings_log_vga $(HT)/test_svc_set_vga $(HT)/test_svc_ddcci_vga
host-test: $(HT)/test_phase_window $(HT)/test_svc_mem $(HT)/test_svc_fields $(HT)/test_fields_plan $(HT)/test_fields_sense $(HT)/test_own_rate
host-test: $(HT)/test_first_dplan $(HT)/test_chip_pwr $(HT)/test_chip_pwr_rl6492 $(HT)/test_disp_sleep_t $(HT)/test_dpll_mn $(HT)/test_disp_tune_mn
host-test: host-test-arena $(HT)/test_sched $(HT)/test_dp_link $(HT)/test_dp_sink $(HT)/test_dp_msa $(HT)/test_dp_clk $(HT)/test_deep_clk $(HT)/test_pd $(HT)/test_typec_pd $(HT)/test_typec_trim $(HT)/test_dp_lane $(HT)/test_dp_lane_dbg $(HT)/test_typec $(HT)/test_tmds_rate $(HT)/test_link_quality $(HT)/test_rate_window $(HT)/test_disp_plan $(HT)/test_disp_plan_ref $(HT)/test_disp_tune $(HT)/test_measure_region $(HT)/test_csc $(HT)/test_sharp $(HT)/test_scaler_blank $(HT)/test_scaler_trip $(HT)/test_scaler_sdcoef $(HT)/test_contrast $(HT)/test_dpll_nf $(HT)/test_tmds_crc $(HT)/test_lab_ring $(HT)/test_edid_gen $(HT)/test_edid_caps $(HT)/test_bootrec $(HT)/test_panel_profile $(HT)/test_panel_block $(HT)/test_panel_block_2 $(HT)/test_seq $(HT)/test_seq_dp $(HT)/test_mode_policy $(HT)/test_cdr_learn $(HT)/test_reg_split $(HT)/test_key_event $(HT)/test_key_scan $(HT)/test_osd_menu $(HT)/test_osd_player $(HT)/test_info_calc $(HT)/test_panel_facts $(HT)/test_svc_panel_id $(HT)/test_svc_panel_id_size $(HT)/test_svc_panel_id_accept $(HT)/test_svc_led $(HT)/test_svc_led_red $(HT)/test_led_pwm $(HT)/test_bl_hw $(HT)/test_bl_hw_pin80 $(HT)/test_led_soft $(HT)/test_led_soft_red $(HT)/test_led_soft_t $(HT)/test_svc_input $(HT)/test_svc_dp $(HT)/test_svc_dp_dbg $(HT)/test_dp_path $(HT)/test_edid_feat $(HT)/test_audio $(HT)/test_svc_audio $(HT)/test_svc_audio_amp $(HT)/test_svc_audio_run host-core $(HT)/test_hdcp_rx $(HT)/test_svc_keys $(HT)/test_svc_menu $(HT)/test_svc_menu_dp $(HT)/test_svc_menu_dp_dbg $(HT)/test_svc_menu_audio $(HT)/test_dither $(HT)/test_disp_sleep $(HT)/test_clk_sleep $(HT)/test_colour $(HT)/test_svc_colour_dbg $(HT)/test_shp $(HT)/test_bl_pwm $(HT)/test_svc_bl $(HT)/test_svc_bl_sync $(HT)/test_settings_log $(HT)/test_mccs $(HT)/test_svc_ddcci $(HT)/test_svc_ddcci_audio $(HT)/test_svc_set $(HT)/test_svc_set_dbg $(HT)/test_upd $(HT)/test_upd_t $(HT)/libupd_sim.so $(HT)/test_svc_upd
	$(HT)/test_sched
	$(HT)/test_dp_link
	$(HT)/test_dp_sink
	$(HT)/test_dp_msa
	$(HT)/test_dp_clk
	$(HT)/test_deep_clk
	$(HT)/test_vga_clk
	$(HT)/test_vga_mode
	$(HT)/test_vga_edid
	$(HT)/test_in_vga
	$(HT)/test_svc_vga
	$(HT)/test_vga_adj
	$(HT)/test_vga_store
	$(HT)/test_phase_window
	$(HT)/test_svc_mem
	$(HT)/test_svc_fields
	$(HT)/test_fields_plan
	$(HT)/test_fields_sense
	$(HT)/test_own_rate
	$(HT)/test_vga_auto
	$(HT)/test_settings_log_vga
	$(HT)/test_svc_set_vga
	$(HT)/test_svc_ddcci_vga
	$(HT)/test_pd
	$(HT)/test_typec_pd
	$(HT)/test_typec_trim
	$(HT)/test_dp_lane
	$(HT)/test_dp_lane_dbg
	$(HT)/test_typec
	$(HT)/test_tmds_rate
	$(HT)/test_link_quality
	$(HT)/test_rate_window
	$(HT)/test_disp_plan
	$(HT)/test_disp_plan_ref
	$(HT)/test_first_dplan
	$(HT)/test_disp_tune
	$(HT)/test_disp_tune_mn
	$(HT)/test_measure_region
	$(HT)/test_csc
	$(HT)/test_sharp
	$(HT)/test_scaler_blank
	$(HT)/test_scaler_trip
	$(HT)/test_scaler_sdcoef
	$(HT)/test_contrast
	$(HT)/test_dither
	$(HT)/test_disp_sleep
	$(HT)/test_disp_sleep_t
	$(HT)/test_chip_pwr
	$(HT)/test_chip_pwr_rl6492
	$(HT)/test_clk_sleep
	$(HT)/test_colour
	$(HT)/test_svc_colour_dbg
	$(HT)/test_shp
	$(HT)/test_dpll_nf
	$(HT)/test_dpll_mn
	$(HT)/test_tmds_crc
	$(HT)/test_lab_ring
	$(HT)/test_edid_gen $(EDID_HEX) $(HT)/edid_generated.bin
	$(HT)/test_edid_caps
	$(HT)/test_bootrec
	$(HT)/test_upd $(HT)/upd
	$(HT)/test_upd_t $(HT)/upd-t
	$(HT)/test_svc_upd $(HT)/upd
	$(HT)/test_panel_profile
	$(HT)/test_panel_block
	$(HT)/test_panel_block_2
	$(HT)/test_seq
	$(HT)/test_seq_dp
	$(HT)/test_mode_policy
	$(HT)/test_cdr_learn
	$(HT)/test_reg_split
	$(HT)/test_key_event
	$(HT)/test_key_scan
	$(HT)/test_osd_menu
	$(HT)/test_osd_player
	$(HT)/test_info_calc
	$(HT)/test_panel_facts
	$(HT)/test_svc_panel_id
	$(HT)/test_svc_panel_id_size
	$(HT)/test_svc_panel_id_accept
	$(HT)/test_settings_log
	$(HT)/test_mccs
	$(HT)/test_svc_ddcci
	$(HT)/test_svc_ddcci_audio
	$(HT)/test_svc_ddcci_dp
	$(HT)/test_svc_ddcci_hdmi2
	$(HT)/test_svc_ddcci_three
	$(HT)/test_svc_input_three
	$(HT)/test_svc_calib
	$(HT)/test_svc_start
	$(HT)/test_svc_start_second
	$(HT)/test_svc_led
	$(HT)/test_svc_led_red
	$(HT)/test_led_pwm
	$(HT)/test_bl_hw
	$(HT)/test_bl_hw_pin80
	$(HT)/test_led_soft
	$(HT)/test_led_soft_red
	$(HT)/test_led_soft_t
	$(HT)/test_edid_feat
	$(HT)/test_edid_feat_mem
	$(HT)/test_ddc_second
	$(HT)/test_dbgslave_ci
	$(HT)/test_dbgslave_ci_hdmi2
	$(HT)/test_dbgslave_ci_dp
	$(HT)/test_port3
	$(HT)/test_phy_feed
	$(HT)/test_edid_caps_mem
	$(HT)/test_audio
	$(HT)/test_svc_audio
	$(HT)/test_svc_audio_amp
	$(HT)/test_svc_audio_run
	$(HT)/test_svc_audio_run_dp
	$(HT)/test_svc_audio_run_linein
	$(HT)/test_audio_linein
	$(HT)/test_lvds
	$(HT)/test_dp_audio
	$(HT)/test_mac_vary
	$(HT)/test_mac_avi
	$(HT)/test_mac_audio
	$(HT)/test_svc_keys
	$(HT)/test_svc_keys_lines
	$(HT)/test_sar_adc
	$(HT)/test_sar_adc_t
	$(HT)/test_ir
	$(HT)/test_ir_poll
	$(HT)/test_cec
	$(HT)/test_cec_tv
	$(HT)/test_svc_menu
	$(HT)/test_svc_menu_dp
	$(HT)/test_svc_menu_dp_dbg
	$(HT)/test_svc_menu_audio
	$(HT)/test_svc_menu_second
	$(HT)/test_svc_menu_mem
	$(HT)/test_svc_menu_vga
	$(HT)/test_svc_menu_dp_vga
	$(HT)/test_bl_pwm
	$(HT)/test_svc_bl
	$(HT)/test_svc_bl_sync
	$(HT)/test_svc_input
	$(HT)/test_svc_dp
	$(HT)/test_svc_dp_dbg
	$(HT)/test_svc_mon
	$(HT)/test_dp_path
	$(HT)/test_hdcp_rx
	$(PYTHON) tests/host/test_gate_hdcpguard.py
	$(HT)/test_svc_set
	$(HT)/test_svc_set_dbg
	$(HT)/test_svc_set_mem
	$(HT)/test_svc_set_dp
	$(PYTHON) tests/host/test_gen_never_write.py
	$(PYTHON) tests/host/test_gate_neverwrite.py
	$(PYTHON) tests/host/test_gen_debug_tables.py
	$(PYTHON) tests/host/test_pack_bootmark.py
	$(PYTHON) tests/host/test_pack_l1b.py
	$(PYTHON) tests/host/test_pack_trial.py
	$(PYTHON) tests/host/test_trial_board.py
	$(PYTHON) tests/host/test_loader.py $(SDCC_BIN)
	$(PYTHON) tests/host/test_keymove.py $(SDCC_BIN)
	$(PYTHON) tests/host/test_flash_map.py
	$(PYTHON) tests/host/test_flash_parts.py
	$(PYTHON) tests/host/test_target_id.py
	$(PYTHON) tests/host/test_device_read.py
	$(PYTHON) tests/host/test_flash_tool.py
	$(PYTHON) tests/host/test_device_cmds.py
	$(PYTHON) tests/host/test_device_keys.py
	$(PYTHON) tests/host/test_learner.py
	$(PYTHON) tests/host/test_learn_files.py
	$(PYTHON) tests/host/test_learn_walk.py
	$(PYTHON) tests/host/test_fwpkg.py
	$(PYTHON) tests/host/test_update_layout.py
	$(MAKE) -s $(HT)/libupd_sim.so $(HT)/upd/new.slmp && $(PYTHON) tests/host/test_silma_update.py $(HT)/libupd_sim.so $(HT)/upd
	$(PYTHON) tests/host/test_ddc_host.py $(HT)/libupd_sim.so $(HT)/upd
	$(PYTHON) tests/host/test_silma_calib.py
	$(PYTHON) tests/host/test_silma_link.py
	$(PYTHON) tests/host/test_target.py
	$(PYTHON) tests/host/test_panel_sizes.py
	$(PYTHON) tests/host/test_panel_data.py
	$(PYTHON) tests/host/test_asm_flatten.py
	$(PYTHON) tests/host/test_frame_overlay.py
	$(PYTHON) tests/host/test_fixed_map.py $(SDCC_BIN)
	$(PYTHON) tests/host/test_first.py $(SDCC_BIN)
	$(PYTHON) tests/host/test_gen_regs.py
	$(PYTHON) tests/host/test_gen_ir.py
	$(PYTHON) tests/host/test_gen_seq.py
	$(PYTHON) tests/host/test_gen_dpcd.py
	$(PYTHON) tests/host/test_gen_pd_cfg.py
	$(PYTHON) tests/host/test_gen_audio_cfg.py
	$(PYTHON) tests/host/test_gen_board.py
	$(PYTHON) tests/host/test_schema.py
	$(PYTHON) tests/host/test_board_files.py
	$(PYTHON) tests/host/test_gate_hwdata.py
	$(PYTHON) tests/host/test_silma.py
	$(PYTHON) tests/host/test_silma_compiler.py
	$(PYTHON) tests/host/test_cfmt.py
	$(PYTHON) tests/host/test_osd_font_src.py
	$(PYTHON) tests/host/test_osd_preview.py
	$(PYTHON) tests/host/test_osd_font_aa.py
	$(PYTHON) tests/host/test_gen_osd.py
	$(PYTHON) tests/host/test_osd_design.py
	$(PYTHON) tests/host/test_gen_osd_page.py
	$(PYTHON) tests/host/test_gen_keys.py
	$(PYTHON) tests/host/test_linkcheck.py
	$(PYTHON) tests/host/test_ucsim_smoke.py
	$(PYTHON) tests/host/test_gate_xbank.py
	$(PYTHON) tests/host/test_gate_image.py
	$(PYTHON) tests/host/test_gate_memory.py
	$(PYTHON) tests/host/test_gate_docs.py
	$(PYTHON) tests/host/test_gate_cleanroom.py
	$(PYTHON) tests/host/test_check_cache.py
	$(PYTHON) tests/host/test_gate_cache.py
	$(PYTHON) tests/host/test_gen_modules.py
	$(PYTHON) tests/host/test_state_docs.py
	$(PYTHON) tests/host/test_refresh_caps.py
	$(PYTHON) tests/regmodel/test_regmodel.py $(SDCC_BIN)

$(HT)/test_edid_gen: tests/host/test_edid_gen.c lib/edid_gen.c lib/edid_gen.h $(PAIR_DIR)/edid_cfg.c $(BDIR)/board.h $(POLICY_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_edid_gen.c lib/edid_gen.c $(PAIR_DIR)/edid_cfg.c

# REG_VFROM of hal/reg.h on the OSD field widths of chip_fields.h (values cut over several fields)
# settings log: power cut at every byte of every program and erase (spec/settings/README.md, E3.1 host half)
$(HT)/test_settings_log: tests/host/test_settings_log.c lib/settings_log.c lib/settings_log.h lib/settings_values.h lib/calib_image.h lib/settings_values.c \
		$(BDIR)/flash_layout.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_settings_log.c lib/settings_log.c lib/settings_values.c

# the same with the slots of the analog input before each save (SL.VGA)
$(HT)/test_settings_log_vga: $(HT)/test_settings_log
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_VGA=1 -o $@ tests/host/test_settings_log.c lib/settings_log.c lib/settings_values.c

# DDC/CI request checks and reply bytes against ddcutil-style transcripts (spec/ddcci/README.md)
$(HT)/test_mccs: tests/host/test_mccs.c lib/mccs.c lib/mccs_caps.c lib/mccs.h lib/records.h lib/settings_values.h lib/calib_image.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_mccs.c lib/mccs.c lib/mccs_caps.c

# the 0x35 / 0x37 share of the DDC/CI service over a fake slave (spec/ddcci/README.md "Silma's share rule"), in an
# image without the audio output (LAB)
$(HT)/test_svc_ddcci: tests/host/test_svc_ddcci.c svc/svc_ddcci.c svc/svc_mon.h svc/svc_vcp.c svc/svc_vcp.h svc/svc_calib.h $(BDIR)/flash_layout.h svc/svc.h svc/svc_upd.h ip/dbgslave/dbgslave_ci.h kernel/k.h \
		ip/colour/contrast.h ip/colour/colour_contrast.h ip/colour/colour_presets.h lib/mccs.c lib/mccs_caps.c lib/mccs.h lib/colour_image.h lib/input_image.h lib/records.h lib/settings_values.h lib/calib_image.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_LAB=1 -o $@ tests/host/test_svc_ddcci.c lib/mccs.c lib/mccs_caps.c lib/settings_values.c

# the same in an image with the audio output: its VCP codes (spec/ddcci/vcp.tsv image = audio)
$(HT)/test_svc_ddcci_audio: tests/host/test_svc_ddcci.c svc/svc_ddcci.c svc/svc_mon.h svc/svc_vcp.c svc/svc_vcp.h svc/svc_calib.h $(BDIR)/flash_layout.h svc/svc.h svc/svc_upd.h ip/dbgslave/dbgslave_ci.h kernel/k.h \
		ip/colour/contrast.h ip/colour/colour_contrast.h ip/colour/colour_presets.h lib/mccs.c lib/mccs_caps.c lib/mccs.h lib/colour_image.h lib/input_image.h lib/records.h lib/settings_values.h lib/calib_image.h lib/audio_image.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_svc_ddcci.c lib/mccs.c lib/mccs_caps.c lib/settings_values.c

# the same in a DEBUG DP image: the audio codes without those of the user colours (lib/colour_image.h); listed here, not
# in the long line of host-test
host-test: $(HT)/test_svc_ddcci_dp
$(HT)/test_svc_ddcci_dp: $(HT)/test_svc_ddcci_audio
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_DP=1 -o $@ tests/host/test_svc_ddcci.c lib/mccs.c lib/mccs_caps.c lib/settings_values.c

# with the select and the host of a second HDMI connector (lib/hdmi2_image.h), and the updater's calls
host-test: $(HT)/test_svc_ddcci_hdmi2
$(HT)/test_svc_ddcci_hdmi2: $(HT)/test_svc_ddcci_audio
	$(HOSTCC) $(HOSTCFLAGS) -DHDMI2_IMAGE=1 -DSILMA_UPD=1 -o $@ tests/host/test_svc_ddcci.c lib/mccs.c lib/mccs_caps.c lib/settings_values.c

# with the DP receiver and the analog input
host-test: $(HT)/test_svc_ddcci_three
$(HT)/test_svc_ddcci_three: $(HT)/test_svc_ddcci_audio
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -DSILMA_VGA=1 -o $@ tests/host/test_svc_ddcci.c lib/mccs.c lib/mccs_caps.c lib/settings_values.c

# with the codes of the analog input
$(HT)/test_svc_ddcci_vga: $(HT)/test_svc_ddcci_audio
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_VGA=1 -o $@ tests/host/test_svc_ddcci.c lib/mccs.c lib/mccs_caps.c lib/settings_values.c

# the stored calibration table: power cut at every byte of every program and at every erase step, the messages
# the cards of the first start, on a board with a rocker and on one without
host-test: $(HT)/test_svc_start $(HT)/test_svc_start_second
$(HT)/test_svc_start: tests/host/test_svc_start.c svc/svc_start.c svc/svc_start.h svc/svc.h kernel/k.h lib/key_event.h \
		lib/settings_values.h $(BDIR)/keys_cfg.h ip/osd/osd_tiles.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_BL_PWM=1 -o $@ tests/host/test_svc_start.c
$(HT)/test_svc_start_second: $(HT)/test_svc_start $(MADE)/rtd2556t_97/keys_cfg.h variant/rtd2556t_97/ip/osd/osd_tiles.h
	$(HOSTCC) -Ivariant/rtd2556t_97 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_BL_PWM=1 -o $@ tests/host/test_svc_start.c

host-test: $(HT)/test_svc_calib
$(HT)/test_svc_calib: tests/host/test_svc_calib.c svc/svc_calib.c svc/svc_calib.h svc/svc.h svc/svc_upd.h svc/svc_cec.h ip/cec/cec.h ip/flash/flash.h \
		ip/dbgslave/dbgslave_ci.h hal/bl_pwm.h hal/led_soft.h kernel/k.h lib/mccs.h lib/colour_image.h lib/extras_image.h lib/records.h \
		lib/settings_values.h lib/calib_image.h $(BDIR)/flash_layout.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_svc_calib.c

$(HT)/test_reg_split: tests/host/test_reg_split.c hal/reg.h chip/$(CHIP)/chip_fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_reg_split.c

# AD key debounce on the board's generated windows, and the chain into the key events ([button readings] of its file)
$(HT)/test_key_scan: tests/host/test_key_scan.c lib/key_scan.c lib/key_scan.h lib/key_event.c lib/key_event.h \
		lib/key_timing.h $(BDIR)/keys_cfg.c $(BDIR)/keys_cfg.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_key_scan.c lib/key_scan.c lib/key_event.c $(BDIR)/keys_cfg.c

# logical key events (every press kind) and the board's generated key table (spec/keys/)
$(HT)/test_key_event: tests/host/test_key_event.c lib/key_event.c lib/key_event.h lib/key_timing.h tests/host/key_sets.h \
		$(BDIR)/keys_cfg.c $(BDIR)/keys_cfg.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_key_event.c lib/key_event.c $(BDIR)/keys_cfg.c

# the menu state machine driven through the key events with every key set over the pages of spec/osd/menu.tsv
$(HT)/test_osd_menu: tests/host/test_osd_menu.c lib/osd_menu.c lib/osd_menu.h lib/key_event.c lib/key_event.h \
		lib/key_timing.h tests/host/key_sets.h tests/host/menu_pages.h tests/host/osd_menu_check.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_osd_menu.c lib/osd_menu.c lib/key_event.c

# the OSD page program player against the generator's sections (zero runs, sinks, 180 turn, value changes)
$(HT)/osd_player_expect.h: tests/host/gen_osd_player_expect.py tools/gen_osd_page.py tools/osd_design.py \
		$(wildcard spec/osd/*.tsv) $(wildcard spec/osd/tiles_*.txt) $(wildcard spec/osd/glyphs_*.txt)
	@mkdir -p $(HT)
	$(PYTHON) tests/host/gen_osd_player_expect.py $@
$(HT)/test_osd_player: tests/host/test_osd_player.c $(HT)/osd_player_expect.h ip/osd/osd.c ip/osd/osd.h \
		ip/osd/osd_tiles.c ip/osd/osd_tiles.h ip/osd/osd_tile_read.c ip/osd/osd_bar.c ip/osd/osd_bar.h ip/osd/osd_port.h ip/osd/osd_letters.c ip/osd/osd_linetab.c ip/osd/osd_line.c ip/osd/osd_line.h ip/osd/osd_text.c ip/osd/osd_text_run.c ip/osd/osd_text.h ip/osd/osd_pool.c ip/osd/osd_pool_read.c ip/osd/osd_pool4.c ip/osd/osd_pool4_read.c ip/osd/osd_pool7.c \
		ip/osd/osd_pool7_read.c ip/osd/osd_tables.h hal/reg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -I$(HT) -o $@ tests/host/test_osd_player.c

$(HT)/test_bootrec: tests/host/test_bootrec.c lib/bootrec_calc.c lib/bootrec_calc.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_bootrec.c lib/bootrec_calc.c

# the firmware update core (spec/update/) on a fake NOR part with power cuts, against packages and live slot bytes of
# tools/fwpkg.py (UPD_FULL=1 cuts every program and erase instead of a sample)
UPD_SRCS := lib/upd_flash.c lib/upd_keys.c lib/upd_pkg.c lib/upd_inst.c lib/upd_inflate.c lib/upd_log.c lib/upd_boot.c lib/upd_rec.c \
	lib/crc32.c lib/xcopy.c
$(HT)/upd/new.slmp: tests/host/gen_upd_vectors.py tools/fwpkg.py spec/update/format.tsv $(FLASH_SPEC)
	@mkdir -p $(HT)/upd
	$(PYTHON) tests/host/gen_upd_vectors.py $(HT)/upd
$(HT)/test_upd: tests/host/test_upd.c $(UPD_SRCS) lib/upd.h lib/upd_int.h lib/crc32.h lib/upd_fmt.h lib/records.h \
		$(BDIR)/upd_layout.h $(HTHDRS) $(HT)/upd/new.slmp
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_upd.c $(UPD_SRCS)

# the same test on the layout of the board without a key in its flash and with the log behind staging A (UP.L.TLOG)
$(HT)/upd-t/new.slmp: tests/host/gen_upd_vectors.py tools/fwpkg.py spec/update/format.tsv $(FLASH_SPEC) hw/boards/rtd2556t_97.conf
	@mkdir -p $(HT)/upd-t
	SILMA_BOARD=rtd2556t_97 $(PYTHON) tests/host/gen_upd_vectors.py $(HT)/upd-t
$(HT)/test_upd_t: tests/host/test_upd.c $(UPD_SRCS) lib/upd.h lib/upd_int.h lib/crc32.h lib/upd_fmt.h lib/records.h \
		$(MADE)/rtd2556t_97/upd_layout.h $(HTHDRS) $(HT)/upd-t/new.slmp
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -o $@ tests/host/test_upd.c $(UPD_SRCS)

# the image's updater glue (svc/svc_upd.c, layout L1b) over a fake flash engine with the update core and lib/upd_ci.c
SVC_UPD_SRCS := lib/upd_flash.c lib/upd_pkg.c lib/upd_log.c lib/upd_rec.c lib/upd_ci.c lib/mccs.c lib/crc32.c lib/xcopy.c \
	lib/work_arena.c
$(HT)/test_svc_upd: $(ARENA_DEPS) tests/host/test_svc_upd.c tests/host/upd_log_ldr.c tests/host/upd_log_ldr.h svc/svc_upd.c svc/svc_upd.h $(SVC_UPD_SRCS) lib/upd.h lib/upd_int.h \
		lib/upd_ci.h lib/mccs.h lib/upd_proto.h lib/upd_fmt.h ip/flash/flash.h $(BDIR)/upd_layout.h \
		$(BDIR)/flash_layout.h $(HTHDRS) $(HT)/upd/new.slmp
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_LAYOUT_L1B=1 -DSILMA_UPD=1 -o $@ tests/host/test_svc_upd.c tests/host/upd_log_ldr.c $(SVC_UPD_SRCS) \
		$(ARENA_ON) $(ARENA_UPD)

# the same core as a shared library for the update host tool's fake board (tools/fwupd_target.py), with the image's
# updater (lib/upd_ci.c) behind lib/mccs's framing check; no sanitizers: Python loads it
$(HT)/libupd_sim.so: tests/host/upd_sim.c $(UPD_SRCS) lib/upd_ci.c lib/mccs.c lib/upd.h lib/upd_int.h lib/upd_ci.h lib/mccs.h \
		lib/upd_proto.h lib/crc32.h lib/upd_fmt.h lib/records.h $(BDIR)/upd_layout.h
	@mkdir -p $(HT)
	$(HOSTCC) $(filter-out -fsanitize=% -fno-sanitize-recover=%,$(HOSTCFLAGS)) -fPIC -shared -o $@ \
		tests/host/upd_sim.c $(UPD_SRCS) lib/upd_ci.c lib/mccs.c

# link training decisions against a scripted panel and the pre-move form (tests/host/ref/dp_link_ref.c)
$(HT)/test_dp_link: tests/host/test_dp_link.c tests/host/ref/dp_link_ref.c tests/host/ref/dp_link_ref.h lib/dp_link.c \
		lib/dp_link.h lib/dpcd.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_dp_link.c tests/host/ref/dp_link_ref.c lib/dp_link.c

# the DP input's training answer against a scripted DP 1.2 source (the link-training matrix of spec/dp/README.md, adjust loops, fallback)
$(HT)/test_dp_sink: tests/host/test_dp_sink.c lib/dp_sink.c lib/dp_sink.h lib/dpcd.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_dp_sink.c lib/dp_sink.c

# the USB PD sink and DP Alt Mode UFP_D answers against a laptop's message sequence (contract, discovery, Attention, resets, timers)
$(HT)/test_pd: tests/host/test_pd.c lib/pd.c lib/pd.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_pd.c lib/pd.c

# the USB-C port driver with fake neighbours: set-up writes against spec/chip/rl6492/seq/typec_setup.tsv, attach / detach on
# VBUS and the state machine, one transmit at a time, Soft_Reset id restarts, may-start levels, hard reset waits
$(HT)/test_typec: tests/host/test_typec.c ip/typec/typec.c ip/typec/typec.h ip/typec/typec_pd.h lib/pd.h \
		hal/reg.h chip/chip.h chip/$(CHIP)/fields.h spec/chip/rl6492/seq/typec_setup.tsv spec/chip/rl6492/seq/tables_dp.tsv $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -o $@ tests/host/test_typec.c

# the USB PD message layer of the USB-C port on a fake PD block: FIFOs, header bytes, id resets, results
$(HT)/test_typec_pd: tests/host/test_typec_pd.c ip/typec/typec_pd.c ip/typec/typec_pd.h lib/pd.h hal/reg.h \
		chip/$(CHIP)/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_typec_pd.c

# the USB-C port's trims from a fake efuse: every trim register, the spec's efuse accesses in order, no trims, stuck reads
$(HT)/test_typec_trim: tests/host/test_typec_trim.c ip/typec/typec_trim.c ip/typec/typec_trim.h hal/reg.h hal/delay.h \
		chip/$(CHIP)/fields.h spec/chip/rl6492/seq/typec_trim.tsv $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -o $@ tests/host/test_typec_trim.c

# the DP input's lane receivers with the chip's step tables on a register model: values per link rate, lane maps, band
# correction, pattern CRC, deskew
$(HT)/test_dp_lane: tests/host/test_dp_lane.c ip/dp_rx/dp_lane.c ip/dp_rx/dp_lane.h lib/dpcd.h lib/seq.h hal/reg.h hal/delay.h \
		chip/$(CHIP)/seq_tables_dp.c chip/$(CHIP)/seq_tables_dp.h chip/$(CHIP)/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -o $@ tests/host/test_dp_lane.c chip/$(CHIP)/seq_tables_dp.c

# the same as a DEBUG build: with the P / N swap test of lanes that fail pattern 2 / 3
$(HT)/test_dp_lane_dbg: $(HT)/test_dp_lane
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -DSILMA_DEBUG=1 -o $@ tests/host/test_dp_lane.c chip/$(CHIP)/seq_tables_dp.c

# the DP input's stream attribute check: pixel clock from M / N against a 64-bit reference, format codes, refusals, link capacity edge
$(HT)/test_dp_msa: $(ARENA_DEPS) tests/host/test_dp_msa.c lib/dp_msa.c lib/dp_msa.h lib/dp_clk.h lib/xcopy.c lib/video_timing.h lib/dpcd.h lib/mode_policy.h lib/policy_limits.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_dp_msa.c lib/dp_msa.c lib/xcopy.c lib/work_arena.c $(ARENA_ON) $(ARENA_MSA)

# the deep colour pixel clock's numbers against the factory firmware's register values
$(HT)/test_deep_clk: tests/host/test_deep_clk.c lib/deep_clk.c lib/deep_clk.h lib/sclk_pll.c lib/sclk_pll.h lib/deep_image.h lib/long_div.c \
		lib/long_div.h lib/work_arena.c lib/work_arena.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_deep_clk.c lib/deep_clk.c lib/sclk_pll.c lib/long_div.c lib/work_arena.c

# the DP stream clock's numbers against the factory firmware's register values
$(HT)/test_dp_clk: tests/host/test_dp_clk.c lib/dp_clk.c lib/dp_clk.h lib/sclk_pll.c lib/sclk_pll.h lib/long_div.c lib/long_div.h lib/work_arena.c lib/work_arena.h \
		lib/video_timing.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_dp_clk.c lib/dp_clk.c lib/sclk_pll.c lib/long_div.c lib/work_arena.c $(ARENA_ON) $(ARENA_CLK) -lm

# the sampling clock of an analog input: worked numbers, every timing of the table, the H edge at every phase
$(HT)/test_vga_clk: tests/host/test_vga_clk.c lib/vga_clk.c lib/vga_clk.h lib/records.h spec/vga/modes.tsv chip/chip.h \
		chip/$(CHIP)/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_vga_clk.c lib/vga_clk.c -lm

# the sums of its automatic adjustment, and the modes it keeps
$(HT)/test_vga_adj: tests/host/test_vga_adj.c lib/vga_adj.c lib/vga_adj.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_vga_adj.c lib/vga_adj.c

$(HT)/test_vga_store: tests/host/test_vga_store.c lib/vga_store.c lib/vga_store.h lib/vga_mode.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_vga_store.c lib/vga_store.c

# the frame memory of the RTD2556T: the choice of a delay, and the start of the memory on a made-up one
$(HT)/test_phase_window: tests/host/test_phase_window.c lib/phase_window.c lib/phase_window.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_phase_window.c lib/phase_window.c
$(HT)/test_svc_mem: tests/host/test_svc_mem.c svc/svc_mem.c svc/svc.h ip/mem/frame_mem.h lib/phase_window.c lib/phase_window.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_FRAMEMEM=1 -DSVC_RX_REPLUG=1 -DHDMI2_IMAGE=1 -o $@ tests/host/test_svc_mem.c lib/phase_window.c
$(HT)/test_svc_fields: tests/host/test_svc_fields.c svc/svc_fields.c svc/svc.h svc/svc_disp_int.h svc/svc_vrr.h ip/scaler/scaler.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_FRAMEMEM=1 -o $@ tests/host/test_svc_fields.c

# which timing an analog input sends: the table by its own syncs and with measuring errors, the formulas CVT and GTF
$(HT)/test_vga_mode: tests/host/test_vga_mode.c lib/vga_mode.c lib/vga_mode.h lib/vga_rows.h lib/video_timing.h lib/records.h \
		spec/vga/modes.tsv tests/host/vga_formula.tsv $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_vga_mode.c lib/vga_mode.c lib/xcopy.c

# the analog input's step machine and its two services, with fakes for what is below them (spec/vga/README.md)
HT_VGA := -DSILMA_VGA=1 -Itests/host/boards/vga_emu
# the names of the menu with that input, without its page stream (tools/gen_osd_page.py --names): its rows and pages
HT_VGA_OSD := $(foreach n,vga dp_vga,$(HT)/osd_$(n)/ip/osd/osd_tiles.h)
$(HT_VGA_OSD): $(HT)/osd_%/ip/osd/osd_tiles.h: tools/gen_osd_page.py tools/osd_design.py $(OSD_SPEC) $(OSD_PAGE_READS) \
		variant/audio/ip/osd/osd_tiles.h variant/dp/ip/osd/osd_tiles.h
	SILMA_BOARD= SILMA_PANEL= $(PYTHON) tools/gen_osd_page.py --names --inputs $* --out $(@D)
$(HT)/test_in_vga: tests/host/test_in_vga.c ip/vga/in_vga.c ip/vga/vga.h ip/in/in.h ip/measure/measure.h lib/vga_clk.c lib/vga_mode.c \
		lib/vga_clk.h lib/vga_mode.h lib/vga_rows.h lib/vga_store.c lib/vga_store.h lib/input_image.h \
		tests/host/boards/vga_emu/vga_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) $(HT_VGA) -o $@ tests/host/test_in_vga.c lib/vga_clk.c lib/vga_mode.c lib/vga_store.c lib/long_div.c \
		lib/work_arena.c \
		lib/xcopy.c

# the EDID of its port: what it lists is what the input finds and the mode policy shows
$(HT)/test_vga_edid: tests/host/test_vga_edid.c ip/ddc/ddc_vga.c ip/ddc/ddc.h tests/host/boards/vga_emu/vga_edid.h lib/vga_mode.c \
		lib/vga_mode.h lib/vga_rows.h lib/mode_policy.c lib/mode_policy.h $(PAIR_DIR)/panel_profile.c lib/panel.h spec/vga/modes.tsv \
		$(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) $(HT_VGA) -o $@ tests/host/test_vga_edid.c lib/vga_mode.c lib/mode_policy.c lib/long_div.c \
		lib/work_arena.c lib/xcopy.c $(PAIR_DIR)/panel_profile.c -lm

$(HT)/test_vga_auto: tests/host/test_vga_auto.c ip/vga/vga_auto.c ip/vga/vga.h ip/in/in.h lib/vga_adj.c lib/vga_adj.h lib/vga_clk.c \
		lib/vga_clk.h lib/vga_store.c lib/vga_store.h lib/vga_mode.h lib/input_image.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) $(HT_VGA) -o $@ tests/host/test_vga_auto.c lib/vga_adj.c lib/vga_clk.c lib/vga_store.c lib/xcopy.c

$(HT)/test_svc_vga: tests/host/test_svc_vga.c svc/svc_vga.c svc/svc_input.c svc/svc.h ip/in/in.h lib/mode_policy.c lib/mode_policy.h \
		lib/input_image.h $(PAIR_DIR)/panel_profile.c lib/panel.h $(BDIR)/vga/menu_cfg.h $(HT)/osd_vga/ip/osd/osd_tiles.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -I$(BDIR)/vga -I$(HT)/osd_vga $(HOSTCFLAGS) $(HT_VGA) -o $@ tests/host/test_svc_vga.c lib/mode_policy.c lib/long_div.c lib/work_arena.c \
		lib/xcopy.c lib/tmds_rate.c $(PAIR_DIR)/panel_profile.c -lm

# the input service of an image with HDMI, the DP receiver and the analog input
host-test: $(HT)/test_svc_input_three
$(HT)/test_svc_input_three: tests/host/test_svc_input_three.c svc/svc_input.c lib/xcopy.c lib/tmds_rate.c svc/svc.h kernel/k.h ip/in/in.h \
		lib/input_image.h $(BDIR)/dp_vga/menu_cfg.h $(HT)/osd_dp_vga/ip/osd/osd_tiles.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -I$(BDIR)/dp_vga -I$(HT)/osd_dp_vga $(HOSTCFLAGS) $(HT_VGA) -DSILMA_DP=1 -o $@ tests/host/test_svc_input_three.c lib/xcopy.c \
		lib/tmds_rate.c lib/long_div.c lib/work_arena.c

# the panel's data as a block and their check at start (spec/edp/panel_block.md), for the board of the build and for the RTD2556T's
PANEL_BLOCK_TEST = tests/host/test_panel_block.c svc/svc_panel_data.c svc/svc_panel_int.h lib/work_arena.c lib/long_div.h lib/panel.h lib/records.h \
	lib/dpcd.h chip/chip.h $(wildcard chip/*/chip_cfg.h) $(HTHDRS)
$(HT)/test_panel_block: $(PANEL_BLOCK_TEST) $(PAIR_DIR)/panel_profile.c
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_panel_block.c $(PAIR_DIR)/panel_profile.c lib/work_arena.c

$(HT)/test_panel_block_2: $(PANEL_BLOCK_TEST) $(MADE)/rtd2556t_97/panel_profile.c
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -o $@ tests/host/test_panel_block.c $(MADE)/rtd2556t_97/panel_profile.c lib/work_arena.c

$(HT)/test_panel_profile: tests/host/test_panel_profile.c $(PAIR_DIR)/panel_profile.c lib/panel.h ip/scaler/dport_idx.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_panel_profile.c $(PAIR_DIR)/panel_profile.c -lm

$(HT)/test_link_quality: tests/host/test_link_quality.c lib/link_quality.c lib/link_quality.h \
		lib/lq_limits.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_link_quality.c lib/link_quality.c

$(HT)/test_info_calc: tests/host/test_info_calc.c lib/info_calc.c lib/info_calc.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_info_calc.c lib/info_calc.c -lm

$(HT)/test_panel_facts: tests/host/test_panel_facts.c lib/panel_facts.c lib/panel_facts.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_panel_facts.c lib/panel_facts.c

# is it the panel of this image (design:panel-id), with ids in the panel file, with none, and with one more of the owner
PANEL_ID_TEST = tests/host/test_svc_panel_id.c svc/svc_panel_id.c svc/svc_panel_int.h ip/edp/aux.h lib/panel_facts.h lib/records.h \
	$(PAIR_DIR)/panel_profile.c lib/panel.h $(HTHDRS)
$(HT)/test_svc_panel_id: $(PANEL_ID_TEST)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DTEST_IDS=1 -o $@ tests/host/test_svc_panel_id.c $(PAIR_DIR)/panel_profile.c

$(HT)/test_svc_panel_id_size: $(PANEL_ID_TEST)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DTEST_IDS=0 -o $@ tests/host/test_svc_panel_id.c $(PAIR_DIR)/panel_profile.c

$(HT)/test_svc_panel_id_accept: $(PANEL_ID_TEST)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DTEST_IDS=1 -DTEST_ACCEPT=1 -o $@ tests/host/test_svc_panel_id.c $(PAIR_DIR)/panel_profile.c

$(HT)/test_rate_window: tests/host/test_rate_window.c lib/rate_window.c lib/rate_window.h \
		lib/lq_limits.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_rate_window.c lib/rate_window.c

$(HT)/test_tmds_rate: tests/host/test_tmds_rate.c lib/tmds_rate.c lib/tmds_rate.h lib/video_timing.c \
		lib/video_timing.h lib/long_div.c lib/long_div.h chip/chip.h chip/$(CHIP)/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_tmds_rate.c lib/tmds_rate.c lib/video_timing.c lib/xcopy.c \
		lib/long_div.c lib/work_arena.c

$(HT)/test_measure_region: tests/host/test_measure_region.c ip/measure/measure.c ip/measure/measure.h \
		lib/video_timing.c lib/video_timing.h lib/long_div.c lib/long_div.h lib/seq.h hal/reg.h chip/chip.h \
		chip/$(CHIP)/chip_cfg.h chip/$(CHIP)/seq_tables.c $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_measure_region.c lib/video_timing.c lib/tmds_rate.c lib/xcopy.c \
		lib/long_div.c lib/work_arena.c chip/$(CHIP)/seq_tables.c

# the range expansion verb on a register array: the codes and the write order (design:range)
$(HT)/test_csc: tests/host/test_csc.c ip/colour/csc.c ip/colour/csc.h ip/colour/colour_range.h ip/colour/colour_luma.h ip/colour/colour_ycc.h hal/reg.h \
		chip/chip.h chip/$(CHIP)/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_csc.c

# the Sharpness steps on a register array: gains, control bytes, the enable last (design:colour "Sharpness")
$(HT)/test_sharp: tests/host/test_sharp.c ip/colour/sharp.c ip/colour/sharp.h ip/colour/colour_sharp.h hal/reg.h \
		chip/chip.h chip/$(CHIP)/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_sharp.c

# the event kernel against a plain model of its timers and events (docs/event_path.md section 17)
$(HT)/test_sched: tests/host/test_sched.c kernel/sched.c kernel/k.h kernel/kshared.h svc/svc.h hal/reg.h hal/gpio.h lib/records.h \
		chip/chip.h chip/$(CHIP)/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_AUDIO_OUT=1 -o $@ tests/host/test_sched.c

# the search for the vertical blank on a model of time (design:colour "Frame-synced writes")
$(HT)/test_scaler_blank: tests/host/test_scaler_blank.c ip/scaler/scaler.c ip/scaler/scaler.h hal/reg.h hal/clk.h lib/disp_plan.h lib/work_arena.h \
		chip/chip.h chip/$(CHIP)/chip_cfg.h chip/$(CHIP)/scaler_coef.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -o $@ tests/host/test_scaler_blank.c

# a trip of the display watchdog in an image without the frame memory (with it: test_fields_sense)
$(HT)/test_scaler_trip: tests/host/test_scaler_trip.c ip/scaler/scaler.c ip/scaler/scaler.h hal/reg.h hal/clk.h lib/disp_plan.h lib/work_arena.h \
		chip/chip.h chip/$(CHIP)/chip_cfg.h chip/$(CHIP)/scaler_coef.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -o $@ tests/host/test_scaler_trip.c

# the scale-down of a chip that comes up in any state (RL6432, whatever board is built): its filter tables, the start phases
$(HT)/test_scaler_sdcoef: tests/host/test_scaler_sdcoef.c ip/scaler/scaler.c ip/scaler/scaler.h hal/reg.h hal/clk.h lib/disp_plan.h lib/work_arena.h \
		chip/chip.h chip/rl6432/chip_cfg.h chip/rl6432/scaler_coef.h chip/rl6432/scaler_coef.c $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 $(HOSTCFLAGS) -DSILMA_DEBUG=1 -o $@ tests/host/test_scaler_sdcoef.c chip/rl6432/scaler_coef.c

# the Contrast setting on a model of the gain port: every code, the stage bit last (design:colour "Contrast")
$(HT)/test_contrast: tests/host/test_contrast.c ip/colour/contrast.c ip/colour/contrast.h lib/colour_image.h ip/colour/colour_presets.h ip/colour/colour_contrast.h ip/colour/colour_pipe.h \
		hal/reg.h chip/chip.h chip/$(CHIP)/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_contrast.c

# the D-dither verb on a register array: the write stream against reference build's load order (design:dither)
$(HT)/test_dither: tests/host/test_dither.c ip/colour/dither.c ip/colour/dither.h ip/colour/dither_tables.c \
		ip/colour/dither_tables.h hal/reg.h chip/chip.h chip/$(CHIP)/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_dither.c
# the display clock stop of the power saving: its conditions and the DCLK_UP gate
$(HT)/test_disp_sleep: tests/host/test_disp_sleep.c svc/svc_disp_sleep.c svc/svc.h svc/svc_panel_psave.h ip/dpll/dpll.h kernel/kshared.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_disp_sleep.c
# the same where the sleep takes the display's power group and the frame memory
$(HT)/test_disp_sleep_t: tests/host/test_disp_sleep.c svc/svc_disp_sleep.c svc/svc.h svc/svc_panel_psave.h ip/dpll/dpll.h kernel/kshared.h \
		chip/rl6432/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_FRAMEMEM=1 -o $@ tests/host/test_disp_sleep.c
# the clock part of the power saving: block clocks, M2PLL and delay loops, in order
$(HT)/test_clk_sleep: tests/host/test_clk_sleep.c svc/svc_clk_sleep.c svc/svc.h svc/svc_cec.h svc/svc_upd.h ip/cec/cec.h hal/clk.h hal/delay.h ip/edp/edp.h kernel/k.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_clk_sleep.c
# the display colour stage verbs on a register model of the gamma table port and the gain / offset port
$(HT)/test_colour: tests/host/test_colour.c ip/colour/colour.c ip/colour/colour.h ip/colour/colour_pipe.h hal/reg.h \
		ip/colour/srgb.c ip/colour/sathue.c ip/colour/sathue.h ip/colour/contrast.h lib/work_arena.c lib/work_arena.h ip/colour/srgb.h ip/colour/colour_srgb.c ip/colour/colour_srgb.h ip/colour/colour_presets.h tests/host/colour_srgb_vectors.h \
		ip/colour/colour_curves.c ip/colour/colour_curves.h tests/host/colour_curve_vectors.h tests/host/colour_ig_vectors.h \
		ip/colour/colour_matrices.c ip/colour/colour_matrices.h tests/host/colour_matrix_vectors.h tests/host/colour_pg_vectors.h chip/chip.h chip/$(CHIP)/chip_cfg.h lib/calib_image.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_colour.c -lm
# the C5 49 colour proof command: frame-synced matrix and input gamma enables (BL-255), fakes log the calls
$(HT)/test_svc_colour_dbg: tests/host/test_svc_colour_dbg.c svc/svc_colour_dbg.c ip/colour/colour.h ip/colour/colour_pipe.h ip/colour/colour_matrices.h \
		ip/colour/colour_curves.h ip/colour/shp.h ip/scaler/scaler.h kernel/k.h kernel/dbg_cmd.h svc/svc.h lib/settings_values.h lib/calib_image.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -o $@ tests/host/test_svc_colour_dbg.c
# the display sharpness block settings on a register array that logs the access order (OF-COLOUR-SHP)
$(HT)/test_shp: tests/host/test_shp.c ip/colour/shp_dbg.c ip/colour/shp.h ip/colour/csc.c ip/colour/csc.h ip/colour/colour_range.h ip/colour/colour_luma.h ip/colour/colour_ycc.h hal/reg.h chip/chip.h chip/$(CHIP)/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_shp.c

# the display PLL verbs on a fake register space with the real code math, analog fit and panel profile
$(HT)/test_dpll_nf: $(ARENA_DEPS) tests/host/test_dpll_nf.c ip/dpll/dpll_nf.c ip/dpll/dpll.h ip/dpll/dpll_fit.c ip/dpll/dpll_fit.h \
		chip/$(CHIP)/chip_dpll_fit.h lib/disp_plan.c lib/disp_plan.h lib/mode_policy.c lib/xcopy.c $(PAIR_DIR)/panel_profile.c \
		lib/panel.h lib/panel_expr.h hal/reg.h hal/delay.h chip/chip.h chip/$(CHIP)/chip_cfg.h lib/records.h \
		lib/scale.h lib/video_timing.h lib/dpcd.h lib/xcopy.h $(POLICY_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_dpll_nf.c lib/disp_plan.c lib/mode_policy.c lib/xcopy.c lib/work_arena.c lib/long_div.c \
		ip/dpll/dpll_fit.c $(PAIR_DIR)/panel_profile.c -lm $(ARENA_ON) $(ARENA_MP) $(ARENA_DP)

# the display PLL verbs of the RL6432, with that chip's registers whatever board is built
# the power groups of the RL6432 into the sleep and out of it, write by write
$(HT)/test_chip_pwr: tests/host/test_chip_pwr.c chip/rl6432/chip.c chip/chip.h ip/pwr/pwr_group_rl6432.c ip/pwr/pwr_group.h chip/rl6432/board_pins.h \
		chip/rl6432/chip_cfg.h chip/rl6432/seq_tables.c chip/rl6432/seq_tables.h lib/seq.h hal/reg.h $(MADE)/rtd2556t_97/board_gen.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DHDMI2_IMAGE=1 -o $@ tests/host/test_chip_pwr.c
$(HT)/test_chip_pwr_rl6492: tests/host/test_chip_pwr_rl6492.c chip/rl6492/chip.c chip/chip.h chip/rl6492/board_pins.h \
		chip/rl6492/chip_cfg.h chip/rl6492/seq_tables.c chip/rl6492/seq_tables.h lib/seq.h hal/reg.h $(MADE)/pcb800869/board_gen.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6492 -I$(MADE)/pcb800869 $(HOSTCFLAGS) -o $@ tests/host/test_chip_pwr_rl6492.c
$(HT)/test_dpll_mn: tests/host/test_dpll_mn.c ip/dpll/dpll_mn.c ip/dpll/dpll.h loader/first_dplan.c loader/first_dplan.h \
		hal/reg.h chip/rl6432/fields.h chip/rl6432/chip_fields.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 $(HOSTCFLAGS) -o $@ tests/host/test_dpll_mn.c -lm

$(HT)/test_tmds_crc: tests/host/test_tmds_crc.c ip/hdmi_rx/tmds_crc_lab.c ip/hdmi_rx/tmds_crc.h \
		svc/svc_hdmi_tcrc_lab.c svc/lab_tcrc.h svc/svc_hdmi_lab.h kernel/dbg_cmd.h kernel/kshared.h kernel/k.h hal/reg.h \
		chip/$(CHIP)/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_tmds_crc.c

$(HT)/test_lab_ring: tests/host/test_lab_ring.c svc/svc_hdmi_ring_lab.c svc/lab_ring.h svc/hr2.h \
		svc/svc_hdmi_lab.h svc/svc_hdmi_hr.h kernel/k.h lib/video_timing.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_lab_ring.c

$(HT)/test_disp_tune: tests/host/test_disp_tune.c lib/disp_tune.c lib/disp_tune.h lib/records.h lib/long_div.c \
		lib/long_div.h lib/work_arena.c lib/work_arena.h chip/chip.h chip/$(CHIP)/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_disp_tune.c lib/disp_tune.c lib/long_div.c lib/work_arena.c -lm

# the same with the 15-bit display PLL code of the RL6432, whatever board is built
$(HT)/test_disp_tune_mn: tests/host/test_disp_tune.c lib/disp_tune.c lib/disp_tune.h lib/records.h lib/long_div.c \
		lib/long_div.h lib/work_arena.c lib/work_arena.h chip/chip.h chip/rl6432/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 $(HOSTCFLAGS) -o $@ tests/host/test_disp_tune.c lib/disp_tune.c lib/long_div.c lib/work_arena.c -lm

# disp_scale_plan() vectors: tools/gen_scale_vectors.py (policy decisions + scaling formulas)
$(HT)/test_disp_plan: $(ARENA_DEPS) tests/host/test_disp_plan.c tests/host/scale_vectors.h lib/mode_policy.c lib/disp_plan.c lib/disp_plan.h lib/video_timing.h ip/dpll/dpll_fit.c \
		ip/dpll/dpll_fit.h chip/$(CHIP)/chip_dpll_fit.h lib/xcopy.c lib/xcopy.h \
		chip/chip.h chip/$(CHIP)/chip_cfg.h $(POLICY_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_disp_plan.c lib/disp_plan.c lib/xcopy.c lib/work_arena.c lib/long_div.c ip/dpll/dpll_fit.c \
		lib/mode_policy.c $(PAIR_DIR)/panel_profile.c $(ARENA_ON) $(ARENA_MP) $(ARENA_DP)

# the line-buffer policy core against vectors of the reference model (tools/gen_policy_vectors.py)
$(HT)/test_mode_policy: $(ARENA_DEPS) tests/host/test_mode_policy.c tests/host/policy_vectors.h lib/mode_policy.c \
		$(PAIR_DIR)/panel_profile.c lib/panel.h $(POLICY_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_mode_policy.c lib/mode_policy.c lib/xcopy.c lib/work_arena.c lib/long_div.c \
		$(PAIR_DIR)/panel_profile.c $(ARENA_ON) $(ARENA_MP)

# gate edid_caps (design:edid-caps): every VIC and DTD of the generated EDID gets a plan from the policy, with the
# limits of the board's panel description (design:panel-limits)
$(HT)/test_edid_caps: $(ARENA_DEPS) tests/host/test_edid_caps.c lib/edid_gen.c lib/edid_gen.h $(PAIR_DIR)/edid_cfg.c \
		$(BDIR)/board.h lib/mode_policy.c $(POLICY_HDRS) $(PAIR_DIR)/panel_profile.c \
		lib/panel.h lib/xcopy.c lib/xcopy.h spec/video/cta_vics.tsv spec/video/dmt_timings.tsv $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_edid_caps.c lib/edid_gen.c $(PAIR_DIR)/edid_cfg.c \
		lib/mode_policy.c lib/xcopy.c lib/work_arena.c lib/long_div.c $(PAIR_DIR)/panel_profile.c -lm $(ARENA_ON) $(ARENA_MP)

# the same for the images that use the frame memory: the bytes of the board that has one, the policy with the memory; then
# the bytes it serves when no memory answers, the policy without it
host-test: $(HT)/test_edid_caps_mem
$(HT)/test_edid_caps_mem: $(HT)/test_edid_caps $(MADE)/rtd2556t_97/edid_bytes.c $(MADE)/rtd2556t_97/panel_profile.c \
		$(MADE)/rtd2556t_97/edid_feat.c $(MADE)/rtd2556t_97/board.h $(MADE)/rtd2556t_97/panel_policy.h
	$(HOSTCC) -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_FRAMEMEM=1 -DPOLICY_BOB=1UL -o $@ tests/host/test_edid_caps.c \
		$(MADE)/rtd2556t_97/edid_bytes.c $(MADE)/rtd2556t_97/edid_feat.c lib/mode_policy.c lib/xcopy.c lib/work_arena.c lib/long_div.c \
		$(MADE)/rtd2556t_97/panel_profile.c -lm

# the CDR / EQ learning math against vectors of the reference model (tools/gen_learn_vectors.py)
$(HT)/test_cdr_learn: tests/host/test_cdr_learn.c tests/host/learn_vectors.h lib/cdr_learn.c lib/cdr_learn.h \
		lib/learn_limits.h lib/xcopy.c lib/xcopy.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_cdr_learn.c lib/cdr_learn.c lib/xcopy.c

# the readable bench-proven plan math (0ffc447) as the host reference of the image form (assessment A 32)
$(HT)/test_disp_plan_ref: $(ARENA_DEPS) tests/host/test_disp_plan_ref.c tests/host/ref/disp_plan_ref.c tests/host/ref/disp_plan_ref.h \
		tests/host/ref/disp_plan_0ffc447.c lib/disp_plan.c lib/disp_plan.h lib/video_timing.h ip/dpll/dpll_fit.c \
		ip/dpll/dpll_fit.h chip/$(CHIP)/chip_dpll_fit.h lib/xcopy.c lib/xcopy.h chip/chip.h chip/$(CHIP)/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_disp_plan_ref.c tests/host/ref/disp_plan_ref.c lib/disp_plan.c \
		lib/xcopy.c lib/work_arena.c lib/long_div.c ip/dpll/dpll_fit.c $(ARENA_ON) $(ARENA_DP)

# the display plan of the first image's input look against the policy and plan of the services
$(HT)/test_first_dplan: $(ARENA_DEPS) tests/host/test_first_dplan.c loader/first_dplan.c loader/first_dplan.h lib/mode_policy.c \
		loader/first_dstream.c loader/first_stream.h $(POLICY_HDRS) lib/disp_plan.c lib/disp_plan.h lib/video_timing.h lib/xcopy.c lib/xcopy.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_first_dplan.c lib/mode_policy.c lib/disp_plan.c lib/xcopy.c lib/work_arena.c \
		lib/long_div.c $(PAIR_DIR)/panel_profile.c $(ARENA_ON) $(ARENA_MP) $(ARENA_DP) -lm

$(HT)/test_seq: tests/host/test_seq.c lib/seq.c lib/seq.h chip/$(CHIP)/seq_tables.c chip/$(CHIP)/seq_tables.h \
		hal/reg.h hal/delay.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_seq.c chip/$(CHIP)/seq_tables.c

# the same test on the DP build's player (its short path for plain writes)
$(HT)/test_seq_dp: tests/host/test_seq.c lib/seq.c lib/seq.h chip/$(CHIP)/seq_tables.c chip/$(CHIP)/seq_tables.h \
		hal/reg.h hal/delay.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -o $@ tests/host/test_seq.c chip/$(CHIP)/seq_tables.c

# host build of the core (docs/architecture.md, "Checks"): every lib/ module and the services of HOST_CORE_SVC compile
# on the host and link against the fake block drivers and the fake kernel of tests/host/fake_ip/ (every verb records
# its call); the services reach only verb headers and chip/chip.h (constants), no register header. lib/seq.c is the
# step player (it writes registers from the step tables) and is tested by test_seq with a register array instead. A
# service joins HOST_CORE_SVC once it uses only verbs; test_svc_hdmi scripts the receiver's normal path. The update
# core lib/upd_*.c takes its flash primitives from the loader or the image that links it, and is tested by test_upd
# and test_silma_update with a fake NOR part instead.
HOST_CORE_SVC := svc/svc_hdmi.c svc/svc_hdmi_glitch.c svc/svc_hdmi_learn.c svc/svc_hdmi_lq.c svc/svc_hdmi_pwr.c svc/svc_vrr.c svc/svc_disp.c svc/svc_disp_mem.c svc/svc_disp_pic.c svc/svc_osd.c svc/svc_osd_live.c svc/svc_start.c
HOST_CORE_SRCS := $(filter-out lib/seq.c lib/panel.c lib/upd_%.c,$(sort $(wildcard lib/*.c))) $(BDIR)/ir_cfg.c $(PAIR_DIR)/edid_feat.c $(HOST_CORE_SVC)
FAKE_IP := tests/host/fake_ip/fake_ip.c tests/host/fake_ip/fake_ip.h

.PHONY: host-core
host-core: $(HT)/test_fake_ip $(HT)/test_svc_hdmi $(HT)/test_svc_hdmi_cec $(HT)/test_svc_hdmi_key $(HT)/test_svc_hdmi_deep $(HT)/test_svc_hdmi_plug $(HT)/test_svc_hdmi_dp $(HT)/test_svc_disp $(HT)/test_svc_disp_dp $(HT)/test_svc_osd $(HT)/test_svc_osd_dbg \
		$(HT)/test_svc_osd_dp $(HT)/test_svc_osd_audio \
		$(HT)/test_int1_dbg $(HT)/test_int1_dbg_dp $(HT)/test_int1_peek \
		$(HT)/test_int1_dbg_upd $(HT)/test_int1_dbg_linein
	$(HT)/test_fake_ip
	$(HT)/test_svc_hdmi
	$(HT)/test_svc_hdmi_cec
	$(HT)/test_svc_hdmi_key
	$(HT)/test_svc_hdmi_deep
	$(HT)/test_svc_hdmi_plug
	$(HT)/test_svc_hdmi_dp
	$(HT)/test_svc_disp
	$(HT)/test_svc_disp_dp
	$(HT)/test_svc_osd
	$(HT)/test_svc_osd_dbg
	$(HT)/test_svc_osd_dp
	$(HT)/test_svc_osd_audio
	$(HT)/test_int1_dbg
	$(HT)/test_int1_dbg_dp
	$(HT)/test_int1_dbg_upd
	$(HT)/test_int1_dbg_linein
	$(HT)/test_int1_peek

HOST_CORE_HDRS := $(wildcard lib/*.h svc/*.h ip/*/*.h kernel/k.h chip/chip.h chip/$(CHIP)/chip_cfg.h $(MADE)/*/board.h) \
	$(POLICY_HDRS)

$(HT)/test_fake_ip: tests/host/test_fake_ip.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -o $@ tests/host/test_fake_ip.c tests/host/fake_ip/fake_ip.c \
		$(HOST_CORE_SRCS)

$(HT)/test_svc_hdmi: tests/host/test_svc_hdmi.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -o $@ tests/host/test_svc_hdmi.c tests/host/fake_ip/fake_ip.c \
		$(HOST_CORE_SRCS)

# the receiver with the HDMI CEC service of the DEBUG images (spec/power/power.md "Standby and wake over CEC")
$(HT)/test_svc_hdmi_cec: tests/host/test_svc_hdmi.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSVC_CEC_IMAGE=1 -Wmissing-prototypes -o $@ tests/host/test_svc_hdmi.c \
		tests/host/fake_ip/fake_ip.c $(HOST_CORE_SRCS)

# an image with a second HDMI connector; the chip of the host tests has none, so the source of the measure behind it gets its
# number of the RL6432 here
HDMI2_HOST := -DHDMI2_IMAGE=1 -D__bit=uint8_t -DMEAS_OFFLINE_SOURCE_SOURCE_HDMI_D3=3u

# the receiver of an image that makes the hot-plug pulse of variable refresh itself (SVC_RX_REPLUG, design:vrr), on a board with a
# second HDMI connector (lib/hdmi2_image.h)
$(HT)/test_svc_hdmi_plug: tests/host/test_svc_hdmi.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) ip/hdmi_rx/port3.h $(HTHDRS)
	@mkdir -p $(HT)
	# the frame memory for the receiver alone: the display service here is the one without
	$(HOSTCC) $(HOSTCFLAGS) -DSVC_RX_REPLUG=1 -DSILMA_FRAMEMEM=1 $(HDMI2_HOST) -Wmissing-prototypes -c -o $@.o tests/host/test_svc_hdmi.c
	$(HOSTCC) $(HOSTCFLAGS) -DSVC_RX_REPLUG=1 -DSILMA_FRAMEMEM=1 $(HDMI2_HOST) -Wmissing-prototypes -c -o $@_rx.o svc/svc_hdmi.c
	$(HOSTCC) $(HOSTCFLAGS) -DSVC_RX_REPLUG=1 $(HDMI2_HOST) -Wmissing-prototypes -o $@ $@.o $@_rx.o tests/host/fake_ip/fake_ip.c \
		$(filter-out svc/svc_hdmi.c,$(HOST_CORE_SRCS))

# the receiver with the deep colour path of the DEBUG images (design:hdmi-deep) and its look for the source's word on
# variable refresh (design:vrr), on a chip that misses the first line of a frame with another V total
$(HT)/test_svc_hdmi_deep: tests/host/test_svc_hdmi.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DHDMIRX_DEEP_IMAGE=1 -DHDMIRX_VARY_IMAGE=1 -DSVC_VRR_LOST_LINE=1 -Wmissing-prototypes -o $@ tests/host/test_svc_hdmi.c \
		tests/host/fake_ip/fake_ip.c $(HOST_CORE_SRCS)

# the receiver on a board with a POWER key (spec/power/power.md "Off and on by the POWER key"), on a chip without the deep colour path
$(HT)/test_svc_hdmi_key: tests/host/test_svc_hdmi.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSVC_POWER_KEY=1 -DHDMIRX_DEEP_IMAGE=0 -Wmissing-prototypes -o $@ tests/host/test_svc_hdmi.c \
		tests/host/fake_ip/fake_ip.c $(HOST_CORE_SRCS)

# the receiver as the DP build has it (svc_hdmi.c, svc_hdmi_glitch.c and svc_hdmi_pwr.c with SILMA_DP, the input service as stubs in
# the test): the look held while the DP input holds the receive path (spec/dp/README.md "Input select")
$(HT)/test_svc_hdmi_dp: tests/host/test_svc_hdmi.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -Wmissing-prototypes -c -o $(HT)/svc_hdmi_dp.o svc/svc_hdmi.c
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -Wmissing-prototypes -c -o $(HT)/svc_hdmi_glitch_dp.o \
		svc/svc_hdmi_glitch.c
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -Wmissing-prototypes -c -o $(HT)/svc_hdmi_pwr_dp.o svc/svc_hdmi_pwr.c
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -Wmissing-prototypes -c -o $(HT)/test_svc_hdmi_dp.o \
		tests/host/test_svc_hdmi.c
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -o $@ $(HT)/test_svc_hdmi_dp.o $(HT)/svc_hdmi_dp.o \
		$(HT)/svc_hdmi_glitch_dp.o $(HT)/svc_hdmi_pwr_dp.o tests/host/fake_ip/fake_ip.c \
		$(filter-out svc/svc_hdmi.c svc/svc_hdmi_glitch.c svc/svc_hdmi_pwr.c,$(HOST_CORE_SRCS))

$(HT)/test_svc_disp: tests/host/test_svc_disp.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -o $@ tests/host/test_svc_disp.c tests/host/fake_ip/fake_ip.c \
		$(HOST_CORE_SRCS)

# a display with a frame rate of its own out of the frame memory: the policy and the display service on the fake verbs
$(HT)/test_fields_plan: tests/host/test_fields_plan.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_FRAMEMEM=1 -DPOLICY_BOB=1UL -Wmissing-prototypes -o $@ tests/host/test_fields_plan.c tests/host/fake_ip/fake_ip.c \
		$(HOST_CORE_SRCS)
$(HT)/test_fields_sense: tests/host/test_fields_sense.c ip/scaler/scaler.c ip/scaler/scaler.h hal/reg.h hal/clk.h lib/disp_plan.h lib/work_arena.h \
		chip/chip.h chip/rl6432/chip_cfg.h chip/rl6432/scaler_coef.h chip/rl6432/scaler_coef.c $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_FRAMEMEM=1 -DPOLICY_BOB=1UL -o $@ tests/host/test_fields_sense.c chip/rl6432/scaler_coef.c
$(HT)/test_own_rate: tests/host/test_own_rate.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_FRAMEMEM=1 -DDISP_COLD_TRIES=1 -DPOLICY_BOB=1UL -DHDMIRX_DEEP_IMAGE=1 -Wmissing-prototypes -o $@ tests/host/test_own_rate.c tests/host/fake_ip/fake_ip.c \
		$(HOST_CORE_SRCS)

# the display service as the DP build has it, the input service as stubs in the test: a timing its receiver refused
# (svc_vrr.c twice: the DP form for the display, the HDMI form for the HDMI service, its two shared names renamed)
$(HT)/test_svc_disp_dp: tests/host/test_svc_disp.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -Wmissing-prototypes -c -o $(HT)/svc_disp_dp.o svc/svc_disp.c
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -Wmissing-prototypes -c -o $(HT)/svc_vrr_dp.o svc/svc_vrr.c
	$(HOSTCC) $(HOSTCFLAGS) -Dsvc_vrr_open=hdmi_vrr_open -Dsvc_vrr_plan=hdmi_vrr_plan -Wmissing-prototypes -c \
		-o $(HT)/svc_vrr_hdmi.o svc/svc_vrr.c
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -Wmissing-prototypes -c -o $(HT)/test_svc_disp_dp.o \
		tests/host/test_svc_disp.c
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -o $@ $(HT)/test_svc_disp_dp.o $(HT)/svc_disp_dp.o \
		$(HT)/svc_vrr_dp.o $(HT)/svc_vrr_hdmi.o \
		tests/host/fake_ip/fake_ip.c $(filter-out svc/svc_disp.c svc/svc_vrr.c,$(HOST_CORE_SRCS))

# the tests of the OSD service say themselves whether a picture shows (svc/svc_disp.c is linked for its other facts)
OSD_WRAP := -Wl,--wrap=svc_disp_shown -Wl,--wrap=svc_hdmi_varies

# the OSD service with the backlight PWM (SILMA_BL_PWM=1, every image but LAB): the steps of a brightness ramp at its
# frame edges (spec/backlight.md BLD.RAMP); only svc_osd.c and the test see it, svc_bl_frame() is a stub in the test
$(HT)/test_svc_osd: tests/host/test_svc_osd.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_BL_PWM=1 -Wmissing-prototypes -c -o $(HT)/svc_osd_rel.o svc/svc_osd.c
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_BL_PWM=1 -Wmissing-prototypes -c -o $(HT)/test_svc_osd_rel.o \
		tests/host/test_svc_osd.c
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes $(OSD_WRAP) -o $@ $(HT)/test_svc_osd_rel.o $(HT)/svc_osd_rel.o \
		tests/host/fake_ip/fake_ip.c $(filter-out svc/svc_osd.c svc/svc_start.c,$(HOST_CORE_SRCS))

# the OSD service as a DEBUG build has it (OSD_CARD_DEFAULT = spec/osd/driver.tsv card_default_debug); only svc_osd.c
# and the test see SILMA_DEBUG=1, the other services keep their host (release) form
$(HT)/test_svc_osd_dbg: tests/host/test_svc_osd.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_BL_PWM=1 -Wmissing-prototypes -c -o $(HT)/svc_osd_dbg.o \
		svc/svc_osd.c
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_BL_PWM=1 -Wmissing-prototypes -c -o $(HT)/test_svc_osd_dbg.o \
		tests/host/test_svc_osd.c
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes $(OSD_WRAP) -o $@ $(HT)/test_svc_osd_dbg.o $(HT)/svc_osd_dbg.o \
		tests/host/fake_ip/fake_ip.c $(filter-out svc/svc_osd.c svc/svc_start.c,$(HOST_CORE_SRCS))

# the OSD service as the DP build has it (DEBUG, SILMA_DP, the DP stream's header variant/dp/ip/osd/osd_tiles.h first
# as in the firmware's DP CFLAGS): the input rows of the info / details pages and the signal card's label (spec/osd/
# README.md "Input rows in DP builds"); only svc_osd.c, svc_osd_live.c and the test see the variant (no other host-core
# module includes an OSD header), svc_input_named() is a stub in the test
OSD_DP_HOSTFLAGS := -I$(BDIR)/dp -Ivariant/dp $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_DP=1 \
	-DSILMA_BL_PWM=1 -Wmissing-prototypes
$(HT)/test_svc_osd_dp: tests/host/test_svc_osd.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS) \
		variant/dp/ip/osd/osd_tiles.h $(BDIR)/dp/menu_cfg.h
	@mkdir -p $(HT)
	$(HOSTCC) $(OSD_DP_HOSTFLAGS) -c -o $(HT)/svc_osd_dp.o svc/svc_osd.c
	$(HOSTCC) $(OSD_DP_HOSTFLAGS) -c -o $(HT)/svc_osd_live_dp.o svc/svc_osd_live.c
	$(HOSTCC) $(OSD_DP_HOSTFLAGS) -c -o $(HT)/test_svc_osd_dp.o tests/host/test_svc_osd.c
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes $(OSD_WRAP) -o $@ $(HT)/test_svc_osd_dp.o $(HT)/svc_osd_dp.o \
		$(HT)/svc_osd_live_dp.o tests/host/fake_ip/fake_ip.c \
		$(filter-out svc/svc_osd.c svc/svc_osd_live.c svc/svc_start.c,$(HOST_CORE_SRCS))

# the OSD service with the page stream of the one-input images with the audio output: the row VRR of the page Signal
# (spec/osd/README.md "Row VRR of the page Signal")
OSD_AUDIO_HOSTFLAGS := -I$(BDIR)/audio -Ivariant/audio $(HOSTCFLAGS) -DSILMA_BL_PWM=1 -Wmissing-prototypes
$(HT)/test_svc_osd_audio: tests/host/test_svc_osd.c $(FAKE_IP) $(HOST_CORE_SRCS) $(HOST_CORE_HDRS) $(HTHDRS) \
		variant/audio/ip/osd/osd_tiles.h $(BDIR)/audio/menu_cfg.h
	@mkdir -p $(HT)
	$(HOSTCC) $(OSD_AUDIO_HOSTFLAGS) -c -o $(HT)/svc_osd_audio.o svc/svc_osd.c
	$(HOSTCC) $(OSD_AUDIO_HOSTFLAGS) -c -o $(HT)/svc_osd_live_audio.o svc/svc_osd_live.c
	$(HOSTCC) $(OSD_AUDIO_HOSTFLAGS) -c -o $(HT)/test_svc_osd_audio.o tests/host/test_svc_osd.c
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes $(OSD_WRAP) -o $@ $(HT)/test_svc_osd_audio.o $(HT)/svc_osd_audio.o \
		$(HT)/svc_osd_live_audio.o tests/host/fake_ip/fake_ip.c \
		$(filter-out svc/svc_osd.c svc/svc_osd_live.c svc/svc_start.c,$(HOST_CORE_SRCS))

# the DEBUG part of the INT1 handler (kernel/int1_dbg.h): C5 argument ranges, its shared state as host variables
# the DP build's input service with a stub kernel: one shown input, held HDMI events, DP loss -> HDMI / LOST
$(HT)/test_svc_input: tests/host/test_svc_input.c svc/svc_input.c lib/xcopy.c lib/tmds_rate.c svc/svc.h kernel/k.h ip/in/in.h \
		$(BDIR)/dp/menu_cfg.h variant/dp/ip/osd/osd_tiles.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -I$(BDIR)/dp -Ivariant/dp $(HOSTCFLAGS) -DSILMA_DP=1 -o $@ tests/host/test_svc_input.c \
		lib/xcopy.c lib/tmds_rate.c lib/long_div.c lib/work_arena.c

# the EDID with its optional features (lib/edid_feat): the board's table and audio blocks as a sink reads them
$(HT)/test_edid_feat: tests/host/test_edid_feat.c lib/edid_feat.c lib/edid_feat.h $(PAIR_DIR)/edid_bytes.c \
		$(PAIR_DIR)/edid_feat.c $(BDIR)/board.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_edid_feat.c lib/edid_feat.c $(PAIR_DIR)/edid_bytes.c \
		$(PAIR_DIR)/edid_feat.c

# the receiver's drivers compiled for the second HDMI connector against the ones of the first, access by access
PORT3_SRCS := ip/hdmi_rx/mac.c ip/hdmi_rx/clkdet.c ip/hdmi_rx/port3.c lib/seq.c chip/rl6432/seq_tables.c chip/rl6432/seq_tables_hdmi2.c
PORT3_COPIES := ip/hdmi_rx/mac_port3.c ip/hdmi_rx/clkdet_port3.c
host-test: $(HT)/test_port3
$(HT)/test_port3: tests/host/test_port3.c tests/host/port3_host.h $(PORT3_SRCS) $(PORT3_COPIES) ip/hdmi_rx/port3.h ip/hdmi_rx/port3_copy.h \
		ip/hdmi_rx/mac.h ip/hdmi_rx/mac_port.h ip/hdmi_rx/clkdet.h ip/hdmi_rx/clkdet_irq.h lib/hdmi2_image.h lib/seq.h hal/reg.h \
		chip/rl6432/chip_fields.h chip/rl6432/fields.h $(MADE)/rtd2556t_97/board.h $(MADE)/rtd2556t_97/board_wiring.h $(HTHDRS)
	@mkdir -p $@.o
	set -e; for f in $(PORT3_COPIES); do $(HOSTCC) -Ichip/rl6432 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_FRAMEMEM=1 \
		-include tests/host/port3_host.h -DPORT3_COPY_FILE -c -o $@.o/$$(basename $$f .c).o $$f; done
	$(HOSTCC) -Ichip/rl6432 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_FRAMEMEM=1 -include tests/host/port3_host.h \
		-o $@ tests/host/test_port3.c $(PORT3_SRCS) $(foreach f,$(PORT3_COPIES),$@.o/$(notdir $(f:.c=.o)))

# the start values of the receiver's equaliser from what its first start found, on both HDMI connectors
host-test: $(HT)/test_phy_feed
$(HT)/test_phy_feed: tests/host/test_phy_feed.c tests/host/port3_host.h ip/hdmi_rx/phy_feed.c ip/hdmi_rx/phy_feed.h ip/hdmi_rx/port3.h \
		lib/hdmi2_image.h hal/reg.h chip/rl6432/chip_fields.h chip/rl6432/fields.h $(HTHDRS)
	$(HOSTCC) -Ichip/rl6432 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_FRAMEMEM=1 -include tests/host/port3_host.h \
		-o $@ tests/host/test_phy_feed.c

# the DDC/CI driver against a slave in bus time, messages as fast as a host can send them; also with the host of a second
# HDMI connector, and with the one behind the AUX channel of the DP receiver
host-test: $(HT)/test_dbgslave_ci $(HT)/test_dbgslave_ci_hdmi2 $(HT)/test_dbgslave_ci_dp
$(HT)/test_dbgslave_ci: tests/host/test_dbgslave_ci.c ip/dbgslave/dbgslave_ci.c ip/dbgslave/dbgslave_ci.h hal/reg.h lib/hdmi2_image.h \
		lib/input_image.h lib/mccs.h lib/records.h chip/$(CHIP)/chip_fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_dbgslave_ci.c

$(HT)/test_dbgslave_ci_hdmi2: $(HT)/test_dbgslave_ci
	$(HOSTCC) $(HOSTCFLAGS) -DHDMI2_IMAGE=1 -o $@ tests/host/test_dbgslave_ci.c

$(HT)/test_dbgslave_ci_dp: $(HT)/test_dbgslave_ci
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -o $@ tests/host/test_dbgslave_ci.c

# the EDID of a second HDMI connector, with the bytes of the board that has one
host-test: $(HT)/test_ddc_second
$(HT)/test_ddc_second: tests/host/test_ddc_second.c ip/ddc/ddc_second.c ip/ddc/ddc.h lib/hdmi2_image.h lib/edid_feat.h hal/reg.h \
		chip/rl6432/chip_fields.h chip/rl6432/fields.h $(MADE)/rtd2556t_97/edid_bytes.c $(MADE)/rtd2556t_97/edid_feat.c \
		lib/edid_feat.c $(MADE)/rtd2556t_97/board.h $(MADE)/rtd2556t_97/board_wiring.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_FRAMEMEM=1 -o $@ tests/host/test_ddc_second.c \
		$(MADE)/rtd2556t_97/edid_bytes.c $(MADE)/rtd2556t_97/edid_feat.c

# the images with the frame memory of a board without audio: what the rows VRR and AMD VRR of its menu do to the EDID
host-test: $(HT)/test_edid_feat_mem
$(HT)/test_edid_feat_mem: $(HT)/test_edid_feat $(MADE)/rtd2556t_97/edid_bytes.c $(MADE)/rtd2556t_97/edid_feat.c \
		$(MADE)/rtd2556t_97/board.h $(MADE)/rtd2556t_97/panel_policy.h
	$(HOSTCC) -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_FRAMEMEM=1 -o $@ tests/host/test_edid_feat.c lib/edid_feat.c \
		$(MADE)/rtd2556t_97/edid_bytes.c $(MADE)/rtd2556t_97/edid_feat.c

# the audio math (design:audio): rate codes, 2 ms count, CTS against the TMDS clock, the math of a playing image
$(HT)/test_audio: tests/host/test_audio.c lib/audio.c lib/audio.h lib/audio_play.c lib/audio_play.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_audio.c lib/audio.c lib/audio_play.c

# the audio service with fake verbs: DAC start, play gate, mute / unmute order; built with the board
# default (amp never released) and with the amp release allowed
$(HT)/test_svc_audio: tests/host/test_svc_audio.c svc/svc_audio.c svc/svc_audio.h lib/audio_play.c lib/audio_play.h ip/audio/audio.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_svc_audio.c

$(HT)/test_svc_audio_amp: tests/host/test_svc_audio.c svc/svc_audio.c svc/svc_audio.h lib/audio_play.c lib/audio_play.h ip/audio/audio.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DBOARD_AUDIO_AMP_RELEASE=1 -o $@ tests/host/test_svc_audio.c

# the audio output: its step with the real service and math over a fake receiver, volume block and DAC
$(HT)/test_svc_audio_run: tests/host/test_svc_audio_run.c svc/svc_audio_run.c svc/svc_audio_set.c svc/svc_audio.c svc/svc_audio.h \
		svc/svc.h lib/edid_feat.h lib/settings_values.h lib/calib_image.h \
		lib/audio_play.c lib/audio_play.h ip/audio/audio.h ip/hdmi_rx/mac_audio.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_LAB=0 -DSILMA_DP=0 -DSILMA_BL_PWM=1 -o $@ tests/host/test_svc_audio_run.c

# listed here, not in the long line of host-test: two branches that add a test each do not meet there
host-test: $(HT)/test_svc_audio_run_dp $(HT)/test_dp_audio

# the same as a DP image: each receiver on the receive path, and the path changing
$(HT)/test_svc_audio_run_dp: $(HT)/test_svc_audio_run ip/dp_rx/dp_audio.h ip/ddc/ddc.h
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_LAB=0 -DSILMA_DP=1 -DSILMA_BL_PWM=1 -o $@ tests/host/test_svc_audio_run.c

# the same for a board with a line-in, and the verb of its converter on a register model (spec/chip/rl6492/seq/audio_linein.tsv)
host-test: $(HT)/test_svc_audio_run_linein $(HT)/test_audio_linein

$(HT)/test_svc_audio_run_linein: $(HT)/test_svc_audio_run
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_LAB=0 -DSILMA_DP=0 -DSILMA_BL_PWM=1 -DBOARD_AUDIO_LINE_IN=1 -o $@ \
		tests/host/test_svc_audio_run.c

$(HT)/test_audio_linein: tests/host/test_audio_linein.c ip/audio/audio_linein.c ip/audio/audio_dvc.c \
		tests/host/boards/audio_linein/audio_linein_pins.c ip/audio/audio.h hal/reg.h chip/$(CHIP)/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_LAB=0 -o $@ tests/host/test_audio_linein.c

# the LVDS output: its numbers and its driver on a register model, a pixel read back the panel's way (spec/lvds/README.md)
host-test: $(HT)/test_lvds
$(HT)/test_lvds: tests/host/test_lvds.c lib/lvds_plan.c lib/lvds_plan.h ip/lvds/lvds_tx.c ip/lvds/lvds.h hal/reg.h lib/records.h \
		chip/rl6492/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_LAB=0 -o $@ tests/host/test_lvds.c lib/lvds_plan.c

# the variable refresh packets of an HDMI source, the driver on a model of the packet slot (spec/chip/rl6492/seq/rx_pkt_watch.tsv)
host-test: $(HT)/test_mac_vary
$(HT)/test_mac_vary: tests/host/test_mac_vary.c ip/hdmi_rx/mac_vary.c ip/hdmi_rx/mac_vary.h ip/hdmi_rx/mac_audio_port.h \
		ip/hdmi_rx/mac_port.h hal/reg.h chip/$(CHIP)/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_mac_vary.c

# an input without an AVI InfoFrame after one that had it, on a model of the receiver's port (spec/chip/rl6492/seq/rx_mac_verify.tsv)
host-test: $(HT)/test_mac_avi
$(HT)/test_mac_avi: tests/host/test_mac_avi.c ip/hdmi_rx/mac.c ip/hdmi_rx/mac.h ip/hdmi_rx/mac_port.h ip/hdmi_rx/port3.h lib/seq.h \
		hal/reg.h chip/$(CHIP)/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_mac_avi.c

# the audio look of the HDMI receiver on a model of its result strobes (spec/chip/rl6492/seq/rx_audio.tsv)
host-test: $(HT)/test_mac_audio
$(HT)/test_mac_audio: tests/host/test_mac_audio.c ip/hdmi_rx/mac_audio.c ip/hdmi_rx/mac_audio.h ip/hdmi_rx/mac_audio_port.h \
		ip/hdmi_rx/mac_port.h hal/reg.h chip/$(CHIP)/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_mac_audio.c

# the audio side of the DP receiver on a register model (spec/chip/rl6492/seq/dprx_audio.tsv)
$(HT)/test_dp_audio: tests/host/test_dp_audio.c ip/dp_rx/dp_audio.c ip/dp_rx/dp_audio.h ip/hdmi_rx/mac_audio.h hal/reg.h \
		chip/$(CHIP)/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_LAB=0 -o $@ tests/host/test_dp_audio.c

# the LED service with stub GPIO and timer (power-save pulse, SAFE blink, the store's LED values)
$(HT)/test_svc_led: tests/host/test_svc_led.c svc/svc_led.c svc/svc.h kernel/k.h kernel/kshared.h hal/led_pwm.h hal/led_soft.h \
		$(BDIR)/board.h lib/settings_values.h lib/calib_image.h lib/settings_values.c $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -o $@ tests/host/test_svc_led.c

# the same with the backlight on the red LED's PWM (BACKLIGHT=hw-pwm): the red LED by the slots too
$(HT)/test_svc_led_red: tests/host/test_svc_led.c svc/svc_led.c svc/svc.h kernel/k.h kernel/kshared.h hal/led_pwm.h hal/led_soft.h \
		$(BDIR)/board.h lib/settings_values.h lib/calib_image.h lib/settings_values.c $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -DSILMA_LED1_SOFT=1 -o $@ tests/host/test_svc_led.c

# the red LED's PWM0 driver against a register fake: duty per level, write order, other bits kept
$(HT)/test_led_pwm: tests/host/test_led_pwm.c hal/led_pwm.c hal/led_pwm.h hal/pwm.h hal/reg.h chip/$(CHIP)/chip_fields.h \
		$(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_led_pwm.c

# the backlight by a PWM of the chip against a register fake, with the chip and the pins of the board that has it
$(HT)/test_bl_hw: tests/host/test_bl_hw.c hal/bl_hw.c hal/bl_pwm.h hal/pwm.h hal/gpio.h hal/reg.h lib/bl_duty.h \
		chip/rl6432/board_pins.h $(MADE)/rtd2556t_97/board_gen.h $(MADE)/rtd2556t_97/bl_pwm_cfg.h chip/rl6432/chip_fields.h chip/rl6432/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_BL_PWM=1 -DSILMA_BL_HW=1 -o $@ tests/host/test_bl_hw.c

# the same with the pins of this board and BACKLIGHT=hw-pwm: PWM0 on pin 80, open drain
$(HT)/test_bl_hw_pin80: tests/host/test_bl_hw.c hal/bl_hw.c hal/bl_pwm.h hal/pwm.h hal/gpio.h hal/reg.h lib/bl_duty.h \
		chip/rl6492/board_pins.h $(MADE)/pcb800869/board_gen.h $(MADE)/pcb800869/bl_pwm_cfg.h chip/rl6492/chip_fields.h chip/rl6492/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6492 -I$(MADE)/pcb800869 $(HOSTCFLAGS) -DSILMA_BOARD_pcb800869=1 -DSILMA_BL_PWM=1 -DSILMA_BL_HW=1 -o $@ tests/host/test_bl_hw.c

# the green LED's software PWM against a register fake: slot work per level, driver order, erase hook
$(HT)/test_led_soft: tests/host/test_led_soft.c hal/led_soft.c hal/led_soft.h chip/$(CHIP)/gpio.c chip/$(CHIP)/board_pins.h $(BDIR)/board_gen.h hal/gpio.h hal/reg.h \
		chip/$(CHIP)/chip_fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -o $@ tests/host/test_led_soft.c

$(HT)/test_led_soft_red: tests/host/test_led_soft.c hal/led_soft.c hal/led_soft.h chip/$(CHIP)/gpio.c chip/$(CHIP)/board_pins.h $(BDIR)/board_gen.h hal/gpio.h hal/reg.h \
		chip/$(CHIP)/chip_fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_LED1_SOFT=1 -o $@ tests/host/test_led_soft.c

# the same with the pins of the RTD2556T board, whose LEDs both take the slots
$(HT)/test_led_soft_t: tests/host/test_led_soft.c hal/led_soft.c hal/led_soft.h chip/rl6432/gpio.c $(MADE)/rtd2556t_97/board_gen.h \
		$(MADE)/rtd2556t_97/board_gen.h hal/gpio.h hal/reg.h chip/rl6432/chip_fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_LED1_SOFT=1 -DTEST_RTD2556T_97=1 -o $@ tests/host/test_led_soft.c

# the settings service over a fake flash engine: release (load at boot) and DEBUG (SL.ARM, B3.2 hook)
SVC_SET_DEPS := tests/host/test_svc_set.c svc/svc_set.c svc/svc_vcp.c svc/svc_vcp.h svc/svc.h kernel/k.h ip/flash/flash.h \
	hal/bl_pwm.h ip/colour/colour_presets.h $(BDIR)/flash_layout.h lib/settings_log.c lib/settings_log.h \
	lib/settings_values.c lib/settings_values.h lib/records.h $(HTHDRS)
SVC_SET_SRCS := tests/host/test_svc_set.c lib/settings_log.c lib/settings_values.c
$(HT)/test_svc_set: $(SVC_SET_DEPS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -o $@ $(SVC_SET_SRCS)

$(HT)/test_svc_set_dbg: $(SVC_SET_DEPS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_CEC=1 -Wmissing-prototypes -o $@ $(SVC_SET_SRCS)

# the frame memory without audio: variable refresh switched asks the receiver service for the hot-plug pulse
host-test: $(HT)/test_svc_set_mem
$(HT)/test_svc_set_mem: $(SVC_SET_DEPS)
	@mkdir -p $(HT)
	$(HOSTCC) -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_FRAMEMEM=1 -Wmissing-prototypes -o $@ $(SVC_SET_SRCS)

# with the USB-C input: an erase waits while USB PD messages go
host-test: $(HT)/test_svc_set_dp
$(HT)/test_svc_set_dp: $(SVC_SET_DEPS) ip/typec/typec.h
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -Wmissing-prototypes -o $@ $(SVC_SET_SRCS)

# with the analog input: what it keeps is saved and loaded with the values (SL.VGA)
$(HT)/test_svc_set_vga: $(SVC_SET_DEPS) lib/vga_store.c lib/vga_store.h
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) $(HT_VGA) -Wmissing-prototypes -o $@ $(SVC_SET_SRCS)

# the duty arithmetic of the backlight PWM: limits, light and frequency of every level
$(HT)/test_bl_pwm: tests/host/test_bl_pwm.c hal/bl_pwm.c hal/bl_pwm.h lib/bl_duty.c lib/bl_duty.h kernel/k.h kernel/kshared.h \
		$(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_BL_PWM=1 -DSILMA_DEBUG=1 -o $@ tests/host/test_bl_pwm.c -lm

# the firmware menu over the board's menu table with stub OSD and LED verbs (key paths, drawing, consumers)
$(HT)/test_svc_bl: tests/host/test_svc_bl.c svc/svc_bl.c hal/bl_pwm.h lib/bl_duty.h svc/svc.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_BL_PWM=1 -o $@ tests/host/test_svc_bl.c

# the DEBUG lock of the backlight PWM to the display frames against a simulated PWM and display
$(HT)/test_svc_bl_sync: tests/host/test_svc_bl_sync.c svc/svc_bl_sync_dbg.c svc/svc_bl_sync.h hal/bl_pwm.h lib/bl_duty.h ip/scaler/scaler.h kernel/k.h svc/svc.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_BL_PWM=1 -o $@ tests/host/test_svc_bl_sync.c -lm

# the keys service with the real debounce and press kinds: no event from a dark display (spec/power/power.md)
$(HT)/test_svc_keys: tests/host/test_svc_keys.c svc/svc_keys.c lib/key_scan.c lib/key_scan.h lib/key_event.c lib/key_event.h \
		lib/key_timing.h lib/osd_menu.h ip/sar_adc/sar_adc.h $(BDIR)/keys_cfg.c $(BDIR)/keys_cfg.h \
		svc/svc.h kernel/k.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -o $@ tests/host/test_svc_keys.c lib/key_scan.c lib/key_event.c \
		$(BDIR)/keys_cfg.c

# the same on the board with its keys on two ADC lines (spec/keys/README.md "Keys on two lines")
host-test: $(HT)/test_svc_keys_lines
$(HT)/test_svc_keys_lines: tests/host/test_svc_keys_lines.c $(MADE)/rtd2556t_97/keys_cfg.c $(MADE)/rtd2556t_97/keys_cfg.h $(HT)/test_svc_keys
	$(HOSTCC) -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -Wmissing-prototypes -o $@ tests/host/test_svc_keys_lines.c lib/key_scan.c \
		lib/key_event.c $(MADE)/rtd2556t_97/keys_cfg.c

# the start of the key converter on a model of it, for each chip: no result may stop it
host-test: $(HT)/test_sar_adc $(HT)/test_sar_adc_t
$(HT)/test_sar_adc: tests/host/test_sar_adc.c ip/sar_adc/sar_adc.c ip/sar_adc/sar_adc.h hal/reg.h chip/rl6492/chip_cfg.h \
		chip/rl6492/chip_fields.h chip/rl6492/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6492 $(HOSTCFLAGS) -o $@ tests/host/test_sar_adc.c
$(HT)/test_sar_adc_t: tests/host/test_sar_adc.c ip/sar_adc/sar_adc.c ip/sar_adc/sar_adc.h hal/reg.h chip/rl6432/chip_cfg.h \
		chip/rl6432/chip_fields.h chip/rl6432/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ichip/rl6432 $(HOSTCFLAGS) -o $@ tests/host/test_sar_adc.c

# the infrared remote with a fake decoder (spec/ir/README.md)
host-test: $(HT)/test_ir
$(HT)/test_ir: tests/host/test_ir.c svc/svc_ir.c svc/svc_ir.h lib/ir_key.c lib/ir_key.h lib/key_event.h ip/ir/ir.h \
		$(BDIR)/ir_cfg.c $(BDIR)/ir_cfg.h kernel/dbg_cmd.h svc/svc.h kernel/k.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_IR=1 -o $@ tests/host/test_ir.c svc/svc_ir.c lib/ir_key.c $(BDIR)/ir_cfg.c

# the decoder's store of two codes (spec/ir/README.md)
host-test: $(HT)/test_ir_poll
$(HT)/test_ir_poll: tests/host/test_ir_poll.c ip/ir/ir.c ip/ir/ir.h ip/ir/ir_nec.h lib/ir_key.h hal/reg.h $(BDIR)/board.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -o $@ tests/host/test_ir_poll.c

# the CEC driver on a simulated line (spec/cec/README.md)
host-test: $(HT)/test_cec
$(HT)/test_cec: tests/host/test_cec.c tests/host/cec_isr_host.h hal/cec_bit.h hal/cec_isr.h hal/cec_timing.h hal/clk.h ip/cec/cec.h ip/cec/cec_soft.c svc/svc_cec.c svc/svc_cec.h svc/svc_hdmi_pwr.h lib/cec_tv.c lib/cec_tv.h lib/cec_words.h lib/xcopy.c lib/xcopy.h \
		$(BDIR)/cec_pin.h kernel/dbg_cmd.h kernel/k.h chip/$(CHIP)/chip_cfg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_CEC=1 -o $@ tests/host/test_cec.c svc/svc_cec.c lib/cec_tv.c lib/xcopy.c

# the display's answers as a TV on the CEC bus (spec/cec/README.md)
host-test: $(HT)/test_cec_tv
$(HT)/test_cec_tv: tests/host/test_cec_tv.c lib/cec_tv.c lib/cec_tv.h lib/cec_words.h hal/cec_timing.h $(PAIR_DIR)/edid_bytes.c \
		$(BDIR)/board.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_cec_tv.c lib/cec_tv.c $(PAIR_DIR)/edid_bytes.c

$(HT)/test_svc_menu: tests/host/test_svc_menu.c tests/host/osd_menu_check.h svc/svc_menu.c lib/osd_menu.c lib/osd_menu.h lib/key_event.h \
		lib/settings_values.c lib/settings_values.h lib/calib_image.h \
		lib/key_timing.h $(BDIR)/menu_cfg.c $(BDIR)/menu_cfg.h ip/osd/osd_tiles.h ip/osd/osd_tables.h \
		svc/svc.h kernel/k.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -o $@ tests/host/test_svc_menu.c lib/osd_menu.c \
		$(BDIR)/menu_cfg.c

# the same over the DP build's menu table and OSD header (variant/dp/: picture / Input -> input_sel)
$(HT)/test_svc_menu_dp: tests/host/test_svc_menu.c tests/host/osd_menu_check.h svc/svc_menu.c lib/osd_menu.c lib/osd_menu.h lib/key_event.h \
		lib/settings_values.c lib/settings_values.h lib/calib_image.h \
		lib/key_timing.h $(BDIR)/dp/menu_cfg.c $(BDIR)/dp/menu_cfg.h \
		variant/dp/ip/osd/osd_tiles.h ip/osd/osd_tables.h svc/svc.h kernel/k.h lib/records.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) -Ivariant/dp -I$(BDIR)/dp $(HOSTCFLAGS) -DSILMA_DP=1 -Wmissing-prototypes -o $@ \
		tests/host/test_svc_menu.c lib/osd_menu.c $(BDIR)/dp/menu_cfg.c

# the DEBUG DP build of it: an image without the preset sRGB (ip/colour/srgb.h) refuses that choice
$(HT)/test_svc_menu_dp_dbg: $(HT)/test_svc_menu_dp
	$(HOSTCC) -Ivariant/dp -I$(BDIR)/dp $(HOSTCFLAGS) -DSILMA_DP=1 -DSILMA_DEBUG=1 \
		-Wmissing-prototypes -o $@ tests/host/test_svc_menu.c lib/osd_menu.c \
		$(BDIR)/dp/menu_cfg.c

# the images with the audio output and one input: the menu with the page Audio (variant/audio/)
$(HT)/test_svc_menu_audio: $(HT)/test_svc_menu $(BDIR)/audio/menu_cfg.c \
		$(BDIR)/audio/menu_cfg.h variant/audio/ip/osd/osd_tiles.h svc/svc_audio.h lib/audio_image.h
	$(HOSTCC) -Ivariant/audio -I$(BDIR)/audio $(HOSTCFLAGS) -DSILMA_DEBUG=1 -DSILMA_LAB=0 -DSILMA_DP=0 \
		-Wmissing-prototypes -o $@ tests/host/test_svc_menu.c lib/osd_menu.c \
		$(BDIR)/audio/menu_cfg.c

# the menu with the page of the analog input, beside HDMI alone and beside HDMI and USB-C
host-test: $(HT)/test_svc_menu_vga $(HT)/test_svc_menu_dp_vga
$(HT)/test_svc_menu_vga $(HT)/test_svc_menu_dp_vga: $(HT)/test_svc_menu_%: $(HT)/test_svc_menu $(BDIR)/%/menu_cfg.c $(BDIR)/%/menu_cfg.h \
		$(HT)/osd_%/ip/osd/osd_tiles.h lib/input_image.h
	$(HOSTCC) -I$(HT)/osd_$* -I$(BDIR)/$* $(HOSTCFLAGS) $(HT_VGA) $(if $(filter dp_%,$*),-DSILMA_DP=1) -Wmissing-prototypes -o $@ \
		tests/host/test_svc_menu.c lib/osd_menu.c $(BDIR)/$*/menu_cfg.c

# the menu and the page numbers of a second board (spec/osd/README.md "Page stream of a second board"), which has no LED page
host-test: $(HT)/test_svc_menu_second
$(HT)/test_svc_menu_second: $(HT)/test_svc_menu $(MADE)/rtd2556t_97/menu_cfg.c $(MADE)/rtd2556t_97/menu_cfg.h \
		variant/rtd2556t_97/ip/osd/osd_tiles.h
	$(HOSTCC) -Ivariant/rtd2556t_97 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -Wmissing-prototypes -o $@ tests/host/test_svc_menu.c \
		lib/osd_menu.c $(MADE)/rtd2556t_97/menu_cfg.c

# the same menu in an image with the frame memory: the page Source of an interlaced input
host-test: $(HT)/test_svc_menu_mem
$(HT)/test_svc_menu_mem: $(HT)/test_svc_menu_second
	$(HOSTCC) -Ivariant/rtd2556t_97 -I$(MADE)/rtd2556t_97 $(HOSTCFLAGS) -DSILMA_FRAMEMEM=1 -Wmissing-prototypes -o $@ tests/host/test_svc_menu.c \
		lib/osd_menu.c $(MADE)/rtd2556t_97/menu_cfg.c

$(HT)/test_int1_dbg: tests/host/test_int1_dbg.c tests/host/int1_dbg_host.h kernel/int1.h kernel/int1_dbg.h kernel/dbg_cmd.h svc/svc.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -o $@ tests/host/test_int1_dbg.c

# the same with the DP build's part (kernel/int1_dp.h): the input select C5 40 s
$(HT)/test_int1_dbg_dp: tests/host/test_int1_dbg.c tests/host/int1_dbg_host.h kernel/int1.h kernel/int1_dbg.h kernel/int1_dp.h kernel/dbg_cmd.h svc/svc.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -DSILMA_DP=1 -o $@ tests/host/test_int1_dbg.c

# the same for an image with the updater (layout L1b): no bench studies, C5 41 and C5 49 refused
$(HT)/test_int1_dbg_upd: tests/host/test_int1_dbg.c tests/host/int1_dbg_host.h kernel/int1.h kernel/int1_dbg.h kernel/dbg_cmd.h lib/study_image.h svc/svc.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -DSILMA_UPD=1 -o $@ tests/host/test_int1_dbg.c

# the same for a board with a line-in: C5 48 05 02 picks it (spec/audio/README.md S13)
$(HT)/test_int1_dbg_linein: tests/host/test_int1_dbg.c tests/host/int1_dbg_host.h kernel/int1.h kernel/int1_dbg.h kernel/dbg_cmd.h svc/svc.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -DBOARD_AUDIO_LINE_IN=1 -o $@ tests/host/test_int1_dbg.c

# the INT1 handler's peek allowlist check (kernel/int1_peek.h, BL-157): the last-hit entry first accepts exactly what
# a full scan accepts (every entry boundary, burst length, step, gate set, last hit; a random command sequence)
$(HT)/test_int1_peek: tests/host/test_int1_peek.c tests/host/int1_peek_host.h kernel/int1_peek.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -Wmissing-prototypes -o $@ tests/host/test_int1_peek.c

# the status codes of DDC/CI (spec/ddcci/README.md "Status codes"); listed here, not in the long line of host-test
host-test: $(HT)/test_svc_mon
$(HT)/test_svc_mon: tests/host/test_svc_mon.c svc/svc_mon.c svc/svc_mon.h svc/svc.h ip/ddc/ddc.h ip/in/in.h ip/typec/typec.h lib/pd.h lib/dp_sink.h lib/info_calc.c lib/info_calc.h lib/mccs.h lib/settings_values.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_svc_mon.c lib/info_calc.c lib/long_div.c lib/work_arena.c

# the DP build's DP receiver service with stub verbs, port, PD sink and input service: run-mode rule, replies after the
# HDMI receiver's init, plug edge, HPD pulse of a new training (high once the low was told), path release, verdicts
$(HT)/test_svc_dp: tests/host/test_svc_dp.c svc/svc_dp.c lib/xcopy.c svc/svc.h svc/svc_mon.h kernel/k.h ip/in/in.h ip/typec/typec.h lib/pd.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -o $@ tests/host/test_svc_dp.c lib/xcopy.c
# the same in the DEBUG DP build: the debug slave's peek gate TC opens with the run phase, never before
$(HT)/test_svc_dp_dbg: tests/host/test_svc_dp.c svc/svc_dp.c lib/xcopy.c svc/svc.h svc/svc_mon.h kernel/k.h ip/in/in.h ip/typec/typec.h lib/pd.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -DSILMA_DEBUG=1 -o $@ tests/host/test_svc_dp.c lib/xcopy.c

# the shared receive path under a silent DP source: the DP receiver service, its verbs, the receiver driver and the
# training answer on a register model; a link setting alone or a source gone in a training gives the path back
$(HT)/test_dp_path: tests/host/test_dp_path.c svc/svc_dp.c svc/svc_dp_hdr.c ip/dp_rx/dp_sdp.c ip/dp_rx/dp_sdp.h ip/dp_rx/in_dp.c ip/dp_rx/dp_rx.c ip/dp_rx/dp_rx.h ip/dp_rx/dp_caps.c ip/dp_rx/dp_caps.h ip/dp_rx/dp_lane.h lib/dp_sink.c \
		ip/dp_rx/dp_stream.c ip/dp_rx/dp_stream.h ip/dp_rx/sclk_pll.c ip/dp_rx/sclk_pll.h lib/sclk_pll.c lib/sclk_pll.h ip/ddc/ddc_dp.c ip/ddc/ddc.h $(PAIR_DIR)/edid_bytes.c $(PAIR_DIR)/edid_feat.c lib/edid_feat.c lib/edid_feat.h $(BDIR)/board.h ip/measure/measure.h lib/dp_clk.c lib/dp_clk.h lib/long_div.c \
		lib/dp_sink.h lib/dp_msa.c lib/dp_msa.h lib/dpcd.h lib/xcopy.c svc/svc.h kernel/k.h ip/in/in.h ip/typec/typec.h lib/pd.h \
		lib/seq.h hal/reg.h chip/$(CHIP)/fields.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -DSILMA_DP=1 -o $@ tests/host/test_dp_path.c lib/dp_sink.c lib/dp_msa.c lib/dp_clk.c lib/sclk_pll.c lib/xcopy.c lib/long_div.c lib/work_arena.c $(PAIR_DIR)/edid_bytes.c \
		$(PAIR_DIR)/edid_feat.c lib/edid_feat.c

# the HDCP 1.4 key loader on a register model with a synthetic block (no device key, no facsimile key): KSV rule,
# reference order, 320 bytes in flash order, reads only inside the block, Aksv acknowledge, loss, status poll
$(HT)/test_hdcp_rx: tests/host/test_hdcp_rx.c ip/hdcp/hdcp_rx.c ip/hdcp/hdcp_rx.h ip/hdcp/hdcp_irq.h $(BDIR)/hdcp_cfg.h \
		chip/$(CHIP)/fields.h hal/reg.h $(HTHDRS)
	@mkdir -p $(HT)
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tests/host/test_hdcp_rx.c

# functional smoke test of the linked image in ucsim (SDCC's 8051 simulator; no RL6492 peripherals, no timing), and
# the tick reads against a tick that advances at every instruction
sim-test: firmware
	$(PYTHON) tests/sim/ucsim_smoke.py $(SDCC_BIN)/ucsim_51 $(LNK)/silma.ihx spec --noi $(LNK)/silma.noi \
		$(if $(filter 1,$(DEBUG)),--debug) $(if $(filter 1,$(SILMA_LAB)),--lab) $(if $(filter 0,$(SILMA_CLK_RUN)),--xtal)
	$(PYTHON) tests/sim/ucsim_tick.py $(SDCC_BIN)/ucsim_51 $(LNK)/silma.ihx --noi $(LNK)/silma.noi
	$(PYTHON) tests/sim/ucsim_idle.py $(SDCC_BIN)/ucsim_51 $(LNK)/silma.ihx --noi $(LNK)/silma.noi
	$(PYTHON) tests/sim/ucsim_seq.py $(SDCC_BIN)/ucsim_51 $(LNK)/silma.ihx --noi $(LNK)/silma.noi

# ---- coding style (CONTRIBUTING.md): the hand-written C and assembler files of the firmware and the host tests
# tools/silma-format uses the pinned clang-format (toolchain.lock): a local one of that version, else the one of the
# build host (git config silma.formatHost user@host), so the layout is the gate's on every machine. FILES= limits it;
# format-check changes nothing and fails on a file that is not in the layout (the pre-commit hook of
# tools/install-hooks.sh runs it on the staged files)
.PHONY: format-check
format:
	$(PYTHON) tools/silma-format $(FILES)

format-check:
	$(PYTHON) tools/silma-format --check $(FILES)

# the style gate alone, with this variant's flags and generated headers
style: $(GEN)/dbg_tables.h $(CFG)
	BOARD=$(BOARD) PAIR_DIR=$(PAIR_DIR) CFLAGS='$(CFLAGS)' tools/gates/gate_style.sh . $(GEN) '$(CSRCS)'

# each gate must fail on a fault injected into a scratch copy of the tree
gate-selftest:
	tests/gates/selftest.sh

clean:
	rm -rf $(CURDIR)/build
