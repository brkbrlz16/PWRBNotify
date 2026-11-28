SDK_DIR  := MacKernelSDK
SYSROOT  := $(shell xcrun --sdk macosx --show-sdk-path)
OUT      := build
KEXT     := $(OUT)/PWRBNotify.kext
BIN      := $(KEXT)/Contents/MacOS/PWRBNotify

COMMON := -arch x86_64 -mmacosx-version-min=10.13 -isysroot $(SYSROOT) \
          -I$(SDK_DIR)/Headers \
          -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
          -fno-builtin -fno-common -fno-stack-protector \
          -mkernel -fapple-kext -O2 -Wall -Wno-unused-parameter -Wno-deprecated-declarations -DPWRB_IRQ_ONLY=1

CXXFLAGS := $(COMMON) -std=c++17 -fno-rtti -fno-exceptions
CFLAGS   := $(COMMON)

LINK := clang++ -arch x86_64 -mmacosx-version-min=10.13 -isysroot $(SYSROOT) \
        -nostdlib -Xlinker -kext -L$(SDK_DIR)/Library/x86_64 \
        -lkmodc++ -lkmod -lcc_kext

all: $(BIN) $(KEXT)/Contents/Info.plist

$(OUT)/PWRBNotify.o: src/PWRBNotify.cpp
	@mkdir -p $(OUT)
	clang++ $(CXXFLAGS) -c $< -o $@

$(OUT)/kmod_info.o: src/kmod_info.c
	@mkdir -p $(OUT)
	clang $(CFLAGS) -c $< -o $@

$(BIN): $(OUT)/PWRBNotify.o $(OUT)/kmod_info.o
	@mkdir -p $(dir $@)
	$(LINK) $^ -o $@ || $(LINK) -Wl,-ld_classic $^ -o $@

$(KEXT)/Contents/Info.plist: src/Info.plist
	@mkdir -p $(dir $@)
	cp $< $@

clean:
	rm -rf $(OUT)

.PHONY: all clean
