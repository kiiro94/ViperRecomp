# make            -> build/viper (lifted game + shims)
# make gen        -> re-run the lifter
# make OPT=-O2    -> optimized build
# make windows    -> build/win/viper.exe (cross-compiled with MinGW-w64) + dist/ViperRecomp-win64.zip
PY      ?= .venv/bin/python -I
OPT     ?= -O0
EXE     := Viper Racing/Data/race.bin
B       := build
CFLAGS  := $(OPT) -w -I$(B) -g
RTOPT   ?= -O2
RT      := plat.c rt.c shim.c gfxopts.c gpu.c shim_kernel.c shim_user.c shim_dx.c shim_d3d.c raster.c audio.c input.c com.c sdl.c threads.c main.c

GENSRC  := $(wildcard $(B)/gen_0*.c)
OBJS    := $(GENSRC:.c=.o) $(B)/gen_tab.o $(patsubst %.c,$(B)/%.o,$(RT))

all: $(B)/viper
$(B)/viper: $(OBJS)
	gcc -o $@ $^ -lm -lSDL3 -lpthread
$(B)/%.o: $(B)/%.c $(B)/rt.h $(B)/shim.h
	gcc $(CFLAGS) -c $< -o $@
$(B)/%.o: runtime/%.c runtime/rt.h runtime/shim.h runtime/com.h
	gcc $(CFLAGS) $(RTOPT) -I runtime -c $< -o $@
# GPU backend shaders: GLSL -> SPIR-V, embedded as C arrays (glslangValidator: Fedora glslang, Debian glslang-tools)
$(B)/gpu_shaders.h: runtime/shaders/d3d.vert runtime/shaders/d3d.frag runtime/shaders/copy.frag
	@mkdir -p $(B)
	glslangValidator -V --quiet --vn d3d_vert_spv runtime/shaders/d3d.vert -o $(B)/d3d_vert.h
	glslangValidator -V --quiet --vn d3d_frag_spv runtime/shaders/d3d.frag -o $(B)/d3d_frag.h
	glslangValidator -V --quiet --vn copy_frag_spv runtime/shaders/copy.frag -o $(B)/copy_frag.h
	cat $(B)/d3d_vert.h $(B)/d3d_frag.h $(B)/copy_frag.h > $@
$(B)/gpu.o $(B)/win/gpu.o: $(B)/gpu_shaders.h
# the rasterizer's pixel loops: vectorization, inline floorf/ceilf (no errno); valid on any x86-64
RASTOPT := -O3 -fno-math-errno
$(B)/raster.o: RTOPT += $(RASTOPT)
gen:
	$(PY) tools/lift.py "$(EXE)" analysis/race.db --all $(B)/
	cp runtime/rt.h runtime/shim.h $(B)/
.PHONY: all gen

# debug build with a ring buffer of the last executed guest instructions dumped on fatal errors
$(B)/dbg/%.o: $(B)/%.c $(B)/rt.h $(B)/shim.h
	@mkdir -p $(B)/dbg; gcc $(CFLAGS) -DRT_TRACE -DRT_RING -c $< -o $@
$(B)/dbg/%.o: runtime/%.c runtime/rt.h runtime/shim.h runtime/com.h
	@mkdir -p $(B)/dbg; gcc $(CFLAGS) -DRT_TRACE -DRT_RING -I runtime -c $< -o $@
DOBJS := $(GENSRC:$(B)/%.c=$(B)/dbg/%.o) $(B)/dbg/gen_tab.o $(patsubst %.c,$(B)/dbg/%.o,$(RT))
$(B)/viper_dbg: $(DOBJS)
	gcc -o $@ $^ -lm -lSDL3 -lpthread
dbg: $(B)/viper_dbg
.PHONY: dbg

# ---- Windows (cross-compiled with MinGW-w64: Fedora packages mingw64-gcc mingw64-SDL3) ----
WCC     ?= x86_64-w64-mingw32-gcc
WB      := $(B)/win
WSYS    ?= /usr/x86_64-w64-mingw32/sys-root/mingw
WCFLAGS := $(OPT) -w -I$(B) -D__USE_MINGW_ANSI_STDIO=1
WOBJS   := $(GENSRC:$(B)/%.c=$(WB)/%.o) $(WB)/gen_tab.o $(patsubst %.c,$(WB)/%.o,$(RT))
WDIST   := dist/ViperRecomp-win64
$(WB)/%.o: $(B)/%.c $(B)/rt.h $(B)/shim.h
	@mkdir -p $(WB); $(WCC) $(WCFLAGS) -c $< -o $@
$(WB)/%.o: runtime/%.c runtime/rt.h runtime/shim.h runtime/com.h runtime/plat.h
	@mkdir -p $(WB); $(WCC) $(WCFLAGS) $(RTOPT) -I runtime -c $< -o $@
$(WB)/raster.o: RTOPT += $(RASTOPT)
$(WB)/viper.exe: $(WOBJS)
	$(WCC) -o $@ $^ -mwindows -static-libgcc -Wl,--stack,16777216 -lSDL3 -Wl,-Bstatic -lpthread -Wl,-Bdynamic
windows: $(WB)/viper.exe
	rm -rf $(WDIST) $(WDIST).zip; mkdir -p $(WDIST)
	cp $(WB)/viper.exe $(WSYS)/bin/SDL3.dll $(WDIST)/
	cp README-Windows.txt $(WDIST)/README.txt
	cd dist && zip -qr ViperRecomp-win64.zip ViperRecomp-win64
	@echo "built $(WDIST) and $(WDIST).zip"
.PHONY: windows
