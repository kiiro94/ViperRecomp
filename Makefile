# make            -> build/viper (lifted game + shims)
# make gen        -> re-run the lifter
# make OPT=-O2    -> optimized build
PY      ?= .venv/bin/python -I
OPT     ?= -O0
EXE     := Viper Racing/Data/race.bin
B       := build
CFLAGS  := $(OPT) -w -I$(B) -g
RTOPT   ?= -O2
RT      := rt.c shim.c shim_kernel.c shim_user.c shim_dx.c shim_d3d.c raster.c audio.c input.c com.c sdl.c threads.c main.c

GENSRC  := $(wildcard $(B)/gen_0*.c)
OBJS    := $(GENSRC:.c=.o) $(B)/gen_tab.o $(patsubst %.c,$(B)/%.o,$(RT))

all: $(B)/viper
$(B)/viper: $(OBJS)
	gcc -o $@ $^ -lm -lSDL3 -lpthread
$(B)/%.o: $(B)/%.c $(B)/rt.h $(B)/shim.h
	gcc $(CFLAGS) -c $< -o $@
$(B)/%.o: runtime/%.c runtime/rt.h runtime/shim.h runtime/com.h
	gcc $(CFLAGS) $(RTOPT) -I runtime -c $< -o $@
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
