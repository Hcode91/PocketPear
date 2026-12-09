# Desktop test build of the native player and one game.
#   make GAME=<path to the game executable>
#   out/ppnative out/game.so <exe> <bundle> <documents>
GAME ?= $(error set GAME to the game executable)
OUT = out
CC = clang
GENFLAGS = -O1 -w -fPIC $(EXTRA)
RTFLAGS = $(EXTRA) -O1 -g -fPIC -Wall -Wno-unused-function -Iruntime -Irecomp -Iruntime/include
GEN_C = $(wildcard $(OUT)/gen/*.c)
GEN_O = $(patsubst $(OUT)/gen/%.c,$(OUT)/obj/gen_%.o,$(GEN_C))
RT_SRC = core.c libc.c objc.c foundation.c uikit.c gl.c gl_gen.c pvrtc.c threads.c al.c main.c text.c nib.c audio.c cf.c net.c foundation2.c cxx.c platform_desktop.c
RT_O = $(patsubst %.c,$(OUT)/obj/rt_%.o,$(RT_SRC))

all: $(OUT)/ppnative $(OUT)/game.so

gen:
	python3 recomp/recomp.py $(GAME) $(OUT)/gen

runtime/gl_gen.c: runtime/gen_gl.py
	cd runtime && python3 gen_gl.py

$(OUT)/obj/gen_%.o: $(OUT)/gen/%.c recomp/cpu.h
	@mkdir -p $(OUT)/obj
	$(CC) $(GENFLAGS) -Irecomp -c $< -o $@

$(OUT)/obj/rt_%.o: runtime/%.c runtime/rt.h recomp/cpu.h runtime/objc.h
	@mkdir -p $(OUT)/obj
	$(CC) $(RTFLAGS) -c $< -o $@

$(OUT)/ppnative: $(RT_O)
	$(CC) -rdynamic -o $@ $^ /usr/lib/x86_64-linux-gnu/libEGL.so.1 -lm -ldl -lpthread

$(OUT)/game.so: $(GEN_O)
	$(CC) -shared -o $@ $^
