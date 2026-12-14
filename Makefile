TARGET	= vitastream
OBJS	= src/main.o src/audio.o src/video.o src/firmware.o src/config.o src/settings.o src/audio_relay.o src/audio_route.o src/serial.o
LIBS	= -lSceSysmemForDriver_stub -lSceThreadmgrForDriver_stub \
	-lSceSysrootForKernel_stub \
	-lSceKernelSuspendForDriver_stub \
	-lSceCpuForDriver_stub -lSceUdcdForDriver_stub \
	-lSceDmacmgrForDriver_stub \
	-lSceDisplayForDriver_stub -lSceIftuForDriver_stub \
	-ltaihenForKernel_stub -ltaihenModuleUtils_stub \
	-lSceSysclibForDriver_stub -lSceIofilemgrForDriver_stub \
	-lSceProcEventForDriver_stub

ifeq ($(DEBUG), 1)
	OBJS	+= debug/log.o debug/draw.o debug/console.o debug/font_data.o
	CFLAGS	+= -DDEBUG -Idebug
endif

ifeq ($(DIAGNOSTIC), 1)
	OBJS	+= src/diagnostic.o
	CFLAGS	+= -DDIAGNOSTIC
endif

ifeq ($(OBS_USB), 1)
	OBJS += src/panel_timing.o
	CFLAGS += -DVITASTREAM_OBS_USB
endif

ifeq ($(PARALLEL), 0)
	CFLAGS	+= -DUVC_FRAMEBUFFER_COUNT=1
	VIDEO_CAMERA_BORROW ?= 0
else
	VIDEO_CAMERA_BORROW ?= 1
endif

# Normal builds keep one kernel buffer and optionally borrow Camera's backing.
# lowmemory=on disables borrowing at runtime. Unknown layouts use one buffer.
ifeq ($(VIDEO_CAMERA_BORROW), 1)
	OBJS += src/video_camera.o
	CFLAGS += -DUVC_VIDEO_CAMERA_BORROW -DUVC_VIDEO_KERNEL_POOL -DUVC_FRAMEBUFFER_COUNT=2
else ifeq ($(VIDEO_KERNEL_POOL), 1)
# Legacy comparison build: VIDEO_CAMERA_BORROW=0 VIDEO_KERNEL_POOL=1.
	CFLAGS	+= -DUVC_VIDEO_KERNEL_POOL -DUVC_FRAMEBUFFER_COUNT=1
endif

PREFIX	= arm-vita-eabi
CC	= $(PREFIX)-gcc
CFLAGS	+= -std=gnu11 -Wl,-q -Wall -O2 -nostartfiles -mcpu=cortex-a9 -mthumb-interwork -Iinclude
LDFLAGS += -Wl,-Ttext-segment=0x0
DEPS	= $(OBJS:.o=.d)

all: $(TARGET).skprx

%.skprx: %.velf
	vita-make-fself -c $< $@

%.velf: %.elf
	vita-elf-create -e $(TARGET).yml $< $@

$(TARGET).elf: $(OBJS)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS) $(LIBS)

%.o: %.c
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

.PHONY: clean send test

test:
	$(MAKE) -C tests test

clean:
	@rm -rf $(TARGET).skprx $(TARGET).velf $(TARGET).elf $(OBJS) $(DEPS)

send: $(TARGET).skprx
	curl -q -T $(TARGET).skprx ftp://$(PSVITAIP):1337/ux0:/data/tai/kplugin.skprx
	@echo "Sent."

launch: send
	echo "load_skprx ux0:/data/tai/kplugin.skprx" | nc $(PSVITAIP) 1338
	@echo "Launched!"

taisend: $(TARGET).skprx
	curl -q -T $(TARGET).skprx ftp://$(PSVITAIP):1337/ux0:/tai/$(TARGET).skprx
	@echo "Sent."

-include $(DEPS)
