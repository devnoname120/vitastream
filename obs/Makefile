OBS_APP ?= /Applications/OBS.app
OBS_VERSION := $(shell /usr/libexec/PlistBuddy -c 'Print CFBundleShortVersionString' "$(OBS_APP)/Contents/Info.plist")
BUILD ?= ../builds/obs
OBS_SRC ?= $(BUILD)/obs-studio-$(OBS_VERSION)
SIMDE ?= $(BUILD)/simde-0.8.2
USB_LIB := $(shell pkg-config --variable=libdir libusb-1.0)/libusb-1.0.a
FRAMEWORKS := $(OBS_APP)/Contents/Frameworks
BUNDLE := $(BUILD)/vitastream.plugin
PLUGIN_DIR ?= $(HOME)/Library/Application Support/obs-studio/plugins
CFLAGS += -std=c11 -O2 -Wall -Wextra -Werror -fvisibility=hidden -I../include -I$(BUILD)/config \
	-isystem $(OBS_SRC)/libobs -isystem $(SIMDE) $(shell pkg-config --cflags libusb-1.0)
LIBS = $(USB_LIB) -framework CoreAudio -framework CoreFoundation -framework IOKit -framework Security \
	-F"$(FRAMEWORKS)" -framework libobs

.PHONY: all install
all: $(BUNDLE)/Contents/MacOS/vitastream

$(OBS_SRC)/libobs/obs-module.h:
	mkdir -p $(BUILD)
	curl -q -fsSL https://codeload.github.com/obsproject/obs-studio/tar.gz/refs/tags/$(OBS_VERSION) | tar -xz -C $(BUILD) obs-studio-$(OBS_VERSION)/libobs

$(SIMDE)/simde/x86/sse2.h:
	mkdir -p $(BUILD)
	curl -q -fsSL https://codeload.github.com/simd-everywhere/simde/tar.gz/refs/tags/v0.8.2 | tar -xz -C $(BUILD) simde-0.8.2/simde

$(BUILD)/config/obsconfig.h:
	mkdir -p $(BUILD)/config
	printf '#define OBS_RELEASE_CANDIDATE 0\n#define OBS_BETA 0\n' > $@

$(BUNDLE)/Contents/MacOS/vitastream: vitastream.c audio.c audio-mac.c audio.h audio-internal.h receiver.c receiver.h assemble.h ../include/obs_usb.h Info.plist Makefile \
	$(OBS_SRC)/libobs/obs-module.h $(SIMDE)/simde/x86/sse2.h $(BUILD)/config/obsconfig.h
	mkdir -p $(BUNDLE)/Contents/MacOS $(BUNDLE)/Contents/Resources
	cp Info.plist $(BUNDLE)/Contents/
	$(CC) $(CFLAGS) -bundle -Wl,-exported_symbol,'_obs_module_*' vitastream.c audio.c audio-mac.c receiver.c $(LIBS) -o $@
	codesign --force --sign - $(BUNDLE)

install: all
	mkdir -p "$(PLUGIN_DIR)"
	ditto $(BUNDLE) "$(PLUGIN_DIR)/vitastream.plugin"
	codesign --verify --strict "$(PLUGIN_DIR)/vitastream.plugin"

.PHONY: test
test: all
	$(CC) $(CFLAGS) test-audio.c audio.c $(LIBS) -Wl,-rpath,"$(FRAMEWORKS)" -o $(BUILD)/test-audio
	$(BUILD)/test-audio "$(abspath $(BUNDLE))/Contents/MacOS/vitastream" "$(FRAMEWORKS)/libobs-opengl.dylib"
