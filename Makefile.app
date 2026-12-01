# GuZic as its own PS5 app, so the home-screen tile *is* GuZic.
# Adapted from the FLEX PS5 client's `make app`.
#
#   export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
#   make -f Makefile.app            # -> build-app/PPSA84851/
#   make -f Makefile.app deploy     # upload it to /data/homebrew/PPSA84851
#   make -f Makefile.app package    # PPSA84851.zip, the file attached to a release
#
# The payload SDK has no tools for apps. The native-app kit inside Forwarder
# Manager (github.com/heydemoura/ps5-forwarder-manager, GPL-3.0) supplies the
# linker layout, the converter that turns the linked program into a PS5
# executable signed as a fake SELF, and the libc.prx module the system loader
# requires. Build it into APP_KIT first (FLEX's tools/setup-app-kit.sh does).
# Shadow Mount+ adds the tile for folders in /data/homebrew named after a
# title ID starting PPSA, CUSA, LAPY or FAKE.

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

PS5_HOST     ?= 192.168.1.163
PS5_FTP_PORT ?= 2121

APP_KIT  ?= $(HOME)/ps5-app-kit
# The ps5-opengl kit (github.com/BlackBearRevived/ps5-opengl, GPL-3.0): the
# unpacked release archive. It drives the console's graphics chip.
GL_SDK   ?= $(HOME)/ref/ps5-gl-sdk/ps5-opengl-sdk-1.0.4
GL_PFX   := $(GL_SDK)/sdk
APP_ID   ?= PPSA84851
OUT      ?= build-app
APP_OUT  := $(OUT)/$(APP_ID)
APP_TOOL := $(APP_KIT)/build/host/ps5-native-tool

SRCS := src/main.c src/util.c src/http.c src/auth.c src/library.c src/sync.c \
        src/player.c src/picker.c src/tags.c src/viz.c src/art.c src/update.c src/warp.c src/lyrics.c src/milk.c src/eel.c src/shader.c src/gx.c src/milkgl.c src/vizgl.c src/glbench.c src/dr_impl.c vendor/cJSON.c vendor/qrcodegen.c \
        app/start.c app/heap.c
OBJS := $(patsubst %.c,$(OUT)/obj/%.o,$(SRCS))

SDL2_CONFIG := $(PS5_PAYLOAD_SDK)/bin/prospero-sdl2-config

CFLAGS += -O2 -std=gnu11 -D_GNU_SOURCE -DDT_APP -DDT_APP_ID=\"$(APP_ID)\" -Isrc -Ivendor \
          -DGL_GLEXT_PROTOTYPES=1 -I$(GL_PFX)/include \
          $(shell $(SDL2_CONFIG) --cflags) \
          $(shell $(PKG_CONFIG) --cflags libcurl freetype2)
LIBS   := $(shell $(SDL2_CONFIG) --libs) -lSDL2_ttf \
          $(shell $(PKG_CONFIG) --libs --static libcurl freetype2) -lm -lpthread

# The payload's libraries, minus compiler-only flags, then the system modules.
# The payload SDK's libc.a comes last, for what the system's C library lacks
# (getaddrinfo, ...); the system's own mmap/mprotect must win.
APP_LIBS := $(filter-out -pthread -D%,$(LDADD) $(LIBS)) -L$(PS5_SYSROOT)/lib
APP_SYS  := -lkernel -lSceLibcInternal -lSceNet
# System calls that may not be bound in an app, and the heap; see app/.
APP_WRAP := sceKeyboardInit sceKeyboardOpen sceKeyboardClose sceKeyboardReadState \
            sceImeDialogInit sceImeDialogGetStatus sceImeDialogGetResult sceImeDialogTerm \
            sceKernelAllocateMainDirectMemory sceVideoOutOpen \
            malloc calloc realloc posix_memalign free malloc_usable_size fcntl

all: $(APP_OUT)/eboot.bin

$(OUT)/obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(OUT)/obj/vendor/%.o: CFLAGS += -Wno-unreachable-code-generic-assoc

# The MilkDrop engine works on whole rows of pixels at a time. The PS5's
# processor is a Zen 2, and telling the compiler so lets it do eight at once.
$(OUT)/obj/src/shader.o $(OUT)/obj/src/milk.o: CFLAGS += -O3 -march=znver2 -fno-math-errno

# Link stubs for the two system graphics modules, built from the kit's sources.
$(OUT)/stubs/libSceAgc.so: $(GL_SDK)/native-app/agc_link_stub.c
	@mkdir -p $(OUT)/stubs
	$(CC) -O2 -fPIC -c -o $(OUT)/stubs/agc.o $<
	$(LD) --shared -soname libSceAgc.prx -o $@ $(OUT)/stubs/agc.o
$(OUT)/stubs/libSceAgcDriver.so: $(GL_SDK)/native-app/agc_driver_link_stub.c
	@mkdir -p $(OUT)/stubs
	$(CC) -O2 -fPIC -c -o $(OUT)/stubs/agcdriver.o $<
	$(LD) --shared -soname libSceAgcDriver.prx -o $@ $(OUT)/stubs/agcdriver.o
GL_STUBS := $(OUT)/stubs/libSceAgc.so $(OUT)/stubs/libSceAgcDriver.so

# The kit's C++ parts unwind through these markers.
$(OUT)/pie.ld: $(APP_KIT)/tooling/native/ps5-pie.ld
	@mkdir -p $(OUT)
	( echo 'INCLUDE $(APP_KIT)/tooling/native/ps5-pie.ld'; \
	  echo 'PROVIDE(__eh_frame_start = ADDR(.eh_frame));'; \
	  echo 'PROVIDE(__eh_frame_end = ADDR(.eh_frame) + SIZEOF(.eh_frame));'; \
	  echo 'PROVIDE(__eh_frame_hdr_start = ADDR(.eh_frame_hdr));'; \
	  echo 'PROVIDE(__eh_frame_hdr_end = ADDR(.eh_frame_hdr) + SIZEOF(.eh_frame_hdr));' ) > $@

$(OUT)/pie.elf: $(OBJS) app/symbols.map $(OUT)/pie.ld $(GL_STUBS)
	$(LD) -T $(OUT)/pie.ld --version-script app/symbols.map -e _start --eh-frame-hdr \
	    $(addprefix --wrap=,$(APP_WRAP)) -u ps5_agc_gate2_run -o $@ \
	    $(OBJS) -L$(GL_PFX)/lib --start-group $(APP_LIBS) -lPS5OpenGL -lc++ -lc++abi -lunwind --end-group \
	    $(GL_STUBS) -lSceVideoOut -lSceSystemService -lSceSysmodule -lSceRandom --as-needed $(APP_SYS) -lc

$(APP_OUT)/eboot.bin: $(OUT)/pie.elf app/sce_sys/param.json app/sce_sys/icon0.png
	mkdir -p $(OUT)/stubdir && cp -u $(PS5_SYSROOT)/lib/*.so $(OUT)/stubdir/ && cp $(GL_STUBS) $(OUT)/stubdir/
	$(APP_TOOL) link --in $< --out $(OUT)/eboot.elf --stub-dir $(OUT)/stubdir \
	    --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf
	rm -rf $(APP_OUT)
	mkdir -p $(APP_OUT)/sce_module $(APP_OUT)/sce_sys $(APP_OUT)/assets
	$(APP_TOOL) self --sign --in $(OUT)/eboot.elf --out $@ --magic 0x1D3D154F
	cp $(APP_KIT)/runtime/libc.prx $(APP_OUT)/sce_module/
	sed 's/PPSA84851/$(APP_ID)/g' app/sce_sys/param.json > $(APP_OUT)/sce_sys/param.json
	cp app/sce_sys/icon0.png app/sce_sys/pic0.png app/sce_sys/pic1.png $(APP_OUT)/sce_sys/
	cp assets/NotoSans-Light.ttf assets/NotoSans-Regular.ttf assets/NotoSans-SemiBold.ttf assets/cacert.pem assets/earth.jpg $(APP_OUT)/assets/
	cp -r assets/presets assets/textures $(APP_OUT)/assets/

# Uploads the program and its small files. The bundled MilkDrop presets
# (assets/presets, assets/textures) are thousands of files: copy those folders
# over once with an FTP program, or install from the .zip.
deploy: all
	cd $(APP_OUT) && for f in eboot.bin sce_module/libc.prx sce_sys/param.json sce_sys/icon0.png sce_sys/pic0.png sce_sys/pic1.png \
	    assets/NotoSans-Light.ttf assets/NotoSans-Regular.ttf assets/NotoSans-SemiBold.ttf assets/cacert.pem assets/earth.jpg; do \
	    curl -sS --ftp-create-dirs -T $$f ftp://$(PS5_HOST):$(PS5_FTP_PORT)/data/homebrew/$(APP_ID)/$$f || exit 1; \
	done

# rebuild what includes a header when the header changes
-include $(OBJS:.o=.d)

# The release file: a .zip with the app folder at its top, as stores and
# people installing by hand expect it.
package: all
	rm -f $(OUT)/$(APP_ID).zip
	cd $(OUT) && python3 -c "import shutil; shutil.make_archive('$(APP_ID)', 'zip', '.', '$(APP_ID)')"

clean:
	rm -rf $(OUT)

.PHONY: all deploy package clean
