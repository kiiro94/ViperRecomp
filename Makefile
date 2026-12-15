# make            -> build/viper (lifted game + shims); on Windows (MSYS2 UCRT64 shell): the Windows build below
# make gen        -> disassemble and translate the game: every folder in GAMES that exists, one translation per
#                    version (build/v10, build/v11, build/v11c); the program then runs any of those versions
# make OPT=-O2    -> optimized build
# make appimage   -> dist/ViperRecomp-x86_64.AppImage (compiled in an Ubuntu 22.04 container: tools/appimage.sh)
# make windows    -> build/win/viper.exe + dist/ViperRecomp-win64.zip: cross-compiled with MinGW-w64 on Linux, or
#                    natively in MSYS2 on Windows
# the tools' Python: a venv's, Linux / MSYS2 layout (.venv/bin) or Windows layout (.venv/Scripts)
ifneq ($(wildcard .venv/Scripts/python.exe),)
PY      ?= .venv/Scripts/python.exe -I
else
PY      ?= .venv/bin/python -I
endif
OPT     ?= -O0
GAMES   ?= "Viper Racing" "viper_racing_1.0" "viper_racing_1.1" "viper_racing_1.1_community_1.2.5"
B       := build
CFLAGS  := $(OPT) -w -I$(B) -g
RTOPT   ?= -O2
RT      := plat.c rt.c ver.c shim.c gfxopts.c camera.c gpu.c shim_kernel.c shim_user.c shim_dx.c shim_d3d.c raster.c audio.c input.c mirror.c paintkit.c lod.c gameopts.c ai.c carlight.c net.c com.c sdl.c threads.c main.c

# ViperRecomp's version, checked between multiplayer players (net.c): tools/version.sh
VIPER_VERSION ?= $(shell sh tools/version.sh)

# the translations generated so far (build/v10, build/v11), each built in (-DHAVE_v10 ...)
VDIRS   := $(patsubst %/gen_tab.c,%,$(wildcard $(B)/v*/gen_tab.c))
VERDEF  := $(foreach d,$(VDIRS),-DHAVE_$(notdir $(d)))
GENSRC  := $(foreach d,$(VDIRS),$(wildcard $(d)/gen_0*.c))
GENOBJ  := $(GENSRC:.c=.o) $(addsuffix /gen_tab.o,$(VDIRS))
OBJS    := $(GENOBJ) $(patsubst %.c,$(B)/%.o,$(RT))

ifeq ($(OS),Windows_NT)
all: windows
else
all: $(B)/viper
endif
$(B)/viper: $(OBJS)
	gcc -o $@ $^ -lm -lSDL3 -lpthread
$(B)/%.o: $(B)/%.c $(B)/rt.h $(B)/shim.h
	gcc $(CFLAGS) -c $< -o $@
# the generated code includes copies of the runtime headers: keep them current
$(B)/rt.h: runtime/rt.h
	cp $< $@
$(B)/shim.h: runtime/shim.h
	cp $< $@
$(B)/%.o: runtime/%.c runtime/rt.h runtime/shim.h runtime/com.h runtime/ver.h
	gcc $(CFLAGS) $(RTOPT) -I runtime -c $< -o $@
# rebuilt when the set of translations changes
$(B)/vers.stamp: FORCE
	@mkdir -p $(B); [ "$$(cat $@ 2>/dev/null)" = '$(VERDEF)' ] || echo '$(VERDEF)' > $@
FORCE:
$(B)/ver.o $(B)/dbg/ver.o $(B)/win/ver.o $(B)/ai/ver.o: $(B)/vers.stamp
$(B)/ver.o $(B)/dbg/ver.o $(B)/ai/ver.o: CFLAGS += $(VERDEF)
$(B)/win/ver.o: WCFLAGS += $(VERDEF)
$(B)/version.stamp: FORCE
	@mkdir -p $(B); [ "$$(cat $@ 2>/dev/null)" = '$(VIPER_VERSION)' ] || echo '$(VIPER_VERSION)' > $@
$(B)/net.o $(B)/dbg/net.o $(B)/win/net.o $(B)/ai/net.o: $(B)/version.stamp
$(B)/net.o $(B)/dbg/net.o $(B)/ai/net.o: CFLAGS += -DVIPER_VERSION='"$(VIPER_VERSION)"'
$(B)/win/net.o: WCFLAGS += -DVIPER_VERSION='"$(VIPER_VERSION)"'
print-version:
	@echo '$(VIPER_VERSION)'
# GPU backend shaders: GLSL -> SPIR-V, embedded as C arrays (glslangValidator: Fedora glslang, Debian glslang-tools)
SHADERS := runtime/shaders/d3d.vert $(addprefix runtime/shaders/,d3d.frag copy.frag hload.frag down.frag comp.frag)
$(B)/gpu_shaders.h: $(SHADERS)
	@mkdir -p $(B)
	for f in $(SHADERS); do n=$$(basename $$f | tr . _)_spv; glslangValidator -V --quiet --vn $$n $$f -o $(B)/$$n.h || exit 1; done
	cat $(foreach f,$(SHADERS),$(B)/$(subst .,_,$(notdir $(f)))_spv.h) > $@
$(B)/gpu.o $(B)/win/gpu.o $(B)/ai/gpu.o: $(B)/gpu_shaders.h
# the rasterizer's pixel loops: vectorization, inline floorf/ceilf (no errno); valid on any x86-64
RASTOPT := -O3 -fno-math-errno
$(B)/raster.o: RTOPT += $(RASTOPT)
gen:
	@mkdir -p $(B); rm -f $(B)/gen_*.c $(B)/gen_*.o $(B)/gen.h
	cp runtime/rt.h runtime/shim.h $(B)/
	sh tools/gen.sh "$(PY)" $(B) $(GAMES)
.PHONY: all gen FORCE print-version

# debug build with a ring buffer of the last executed guest instructions dumped on fatal errors
$(B)/dbg/%.o: $(B)/%.c $(B)/rt.h $(B)/shim.h
	@mkdir -p $(dir $@); gcc $(CFLAGS) -DRT_TRACE -DRT_RING -c $< -o $@
$(B)/dbg/%.o: runtime/%.c runtime/rt.h runtime/shim.h runtime/com.h
	@mkdir -p $(B)/dbg; gcc $(CFLAGS) -DRT_TRACE -DRT_RING -I runtime -c $< -o $@
DOBJS := $(GENOBJ:$(B)/%=$(B)/dbg/%) $(patsubst %.c,$(B)/dbg/%.o,$(RT))
$(B)/viper_dbg: $(DOBJS)
	gcc -o $@ $^ -lm -lSDL3 -lpthread
dbg: $(B)/viper_dbg
.PHONY: dbg

# ---- Linux AppImage. `make appimage` runs tools/appimage.sh, which runs `make ai-bin` inside the container (SDL3 in
# /opt/sdl3 there) and packs the result; the binary finds the bundled libSDL3 through its rpath ($ORIGIN/../lib) ----
AB      := $(B)/ai
ASDL    ?= /opt/sdl3
AOBJS   := $(GENOBJ:$(B)/%=$(AB)/%) $(patsubst %.c,$(AB)/%.o,$(RT))
$(AB)/%.o: $(B)/%.c $(B)/rt.h $(B)/shim.h
	@mkdir -p $(dir $@); gcc $(CFLAGS) -c $< -o $@
$(AB)/%.o: runtime/%.c runtime/rt.h runtime/shim.h runtime/com.h runtime/ver.h
	@mkdir -p $(AB); gcc $(CFLAGS) $(RTOPT) -I runtime -I$(ASDL)/include -c $< -o $@
$(AB)/raster.o: RTOPT += $(RASTOPT)
$(AB)/viper: $(AOBJS)
	gcc -o $@ $^ -L$(ASDL)/lib -lSDL3 -lm -lpthread -Wl,-rpath,'$$ORIGIN/../lib'
ai-bin: $(AB)/viper
appimage:
	sh tools/appimage.sh
.PHONY: ai-bin appimage

# ---- Windows (cross-compiled with MinGW-w64: Fedora packages mingw64-gcc mingw64-SDL3) ----
ifeq ($(OS),Windows_NT)
# native: MSYS2's UCRT64 (or MINGW64) environment sets MINGW_PREFIX (/ucrt64), where its gcc and SDL3 live
WCC     ?= gcc
WSYS    ?= $(MINGW_PREFIX)
else
WCC     ?= x86_64-w64-mingw32-gcc
endif
WB      := $(B)/win
WSYS    ?= /usr/x86_64-w64-mingw32/sys-root/mingw
WCFLAGS := $(OPT) -w -I$(B) -D__USE_MINGW_ANSI_STDIO=1
WOBJS   := $(GENOBJ:$(B)/%=$(WB)/%) $(patsubst %.c,$(WB)/%.o,$(RT))
WDIST   := dist/ViperRecomp-win64
$(WB)/%.o: $(B)/%.c $(B)/rt.h $(B)/shim.h
	@mkdir -p $(dir $@); $(WCC) $(WCFLAGS) -c $< -o $@
$(WB)/%.o: runtime/%.c runtime/rt.h runtime/shim.h runtime/com.h runtime/plat.h
	@mkdir -p $(WB); $(WCC) $(WCFLAGS) $(RTOPT) -I runtime -c $< -o $@
$(WB)/raster.o: RTOPT += $(RASTOPT)
$(WB)/viper.exe: $(WOBJS)
	$(WCC) -o $@ $^ -mwindows -static-libgcc -Wl,--stack,16777216 -lSDL3 -lws2_32 -Wl,-Bstatic -lpthread -Wl,-Bdynamic
windows: $(WB)/viper.exe
	rm -rf $(WDIST) $(WDIST).zip; mkdir -p $(WDIST)
	cp $(WB)/viper.exe $(WSYS)/bin/SDL3.dll $(WDIST)/
	cp README-Windows.txt $(WDIST)/README.txt
	cd dist && zip -qr ViperRecomp-win64.zip ViperRecomp-win64
	@echo "built $(WDIST) and $(WDIST).zip"
.PHONY: windows
