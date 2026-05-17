# Build the iree_nif as a NIF .so. Mac for now; cross-compile recipe
# for Android is in the README.

ERLANG_PATH := $(shell erl -noshell -eval 'io:format("~s/erts-16.4/include", [code:root_dir()])' -s init stop)
IREE_SRC    := /Users/kevin/code/iree_src
IREE_BUILD  := $(IREE_SRC)/build-mac

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
    SO_EXT := so
    SHARED := -dynamiclib -undefined dynamic_lookup -Wl,-no_warn_duplicate_libraries
    PLATFORM_LIBS := -framework Foundation -framework Metal -framework CoreFoundation -framework IOKit
endif

# Glob every static lib in the build tree; let the linker figure it out.
IREE_LIBS := $(shell find $(IREE_BUILD)/runtime $(IREE_BUILD)/build_tools -name "lib*.a" | tr '\n' ' ')

CFLAGS  := -O2 -Wall -fPIC \
           -I$(ERLANG_PATH) \
           -I$(IREE_SRC)/runtime/src \
           -I$(IREE_SRC)/build_tools/embed_data \
           -I$(IREE_BUILD)/runtime/src \
           -I$(IREE_BUILD)/runtime/src/iree/base/internal/flatcc \
           -I$(IREE_BUILD)/runtime/src/iree/schemas \
           -DIREE_ALLOCATOR_SYSTEM_CTL=iree_allocator_libc_ctl \
           -DIREE_PLATFORM_HAS_DYNAMIC_LIBRARIES=1
LDFLAGS := $(SHARED) -lm $(PLATFORM_LIBS)

priv/native/libiree_nif.$(SO_EXT): c_src/iree_nif.c
	@mkdir -p priv/native
	cc $(CFLAGS) $< $(IREE_LIBS) $(LDFLAGS) -o $@
	@echo "built $@"

clean:
	rm -rf priv/native

# ─── Android arm64 cross-compile ──────────────────────────────────────────
# Targets the IREE build at iree_src/build-android (which must already be
# built for arm64; see ../iree_src/build-android setup notes).

ANDROID_NDK ?= /Users/kevin/Library/Android/sdk/ndk/27.2.12479018
NDK_HOST     := darwin-x86_64
NDK_CC       := $(ANDROID_NDK)/toolchains/llvm/prebuilt/$(NDK_HOST)/bin/aarch64-linux-android29-clang
ANDROID_BUILD := $(IREE_SRC)/build-android

# Same glob, but Android tree
IREE_LIBS_ANDROID := $(shell find $(ANDROID_BUILD)/runtime $(ANDROID_BUILD)/build_tools -name "lib*.a" 2>/dev/null | tr '\n' ' ')

priv/android/libiree_nif.so: c_src/iree_nif.c
	@mkdir -p priv/android
	$(NDK_CC) -O2 -Wall -fPIC -shared \
	    -I$(ERLANG_PATH) \
	    -I$(IREE_SRC)/runtime/src \
	    -I$(IREE_SRC)/build_tools/embed_data \
	    -I$(ANDROID_BUILD)/runtime/src \
	    -I$(ANDROID_BUILD)/runtime/src/iree/base/internal/flatcc \
	    -I$(ANDROID_BUILD)/runtime/src/iree/schemas \
	    -DIREE_ALLOCATOR_SYSTEM_CTL=iree_allocator_libc_ctl \
	    -DIREE_PLATFORM_HAS_DYNAMIC_LIBRARIES=1 \
	    -Wl,--undefined-version \
	    $< $(IREE_LIBS_ANDROID) \
	    -ldl -llog -lm \
	    -o $@
	@echo "built $@"

android: priv/android/libiree_nif.so
