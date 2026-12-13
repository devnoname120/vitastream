# VitaStream USB for OBS on macOS, Windows and Linux

This OBS source captures uncompressed NV12 video and 48 kHz stereo
audio from the Vita. New sources default to native 960×544 at 59.94 FPS.
All USB reads and frame assembly run inside OBS. No companion application
or virtual camera is required.

Install the [Vita plugin](#vita) and one host plugin for
[macOS](#macos), [Windows](#windows) or [Linux](#linux).
Choose the archive matching the architecture of the OBS process. Use
`arm64` for native ARM64 OBS, including Apple Silicon, and `x64` for Intel
or AMD 64-bit OBS, including x64 OBS running under emulation.

The current Vita build asks Windows to load WinUSB automatically on the
OBS interface. Linux needs access to the USB device and its ALSA input.

## Use

1. Install the matching Vita build below. Use `lowmemory=off` and connect the
   Vita directly to a high-speed USB port. A shared hub can limit throughput.
2. Restart OBS after installing the host plugin. Choose **Settings → Video**
   to set your canvas, output size and output FPS. Use 960×544 for a 1:1
   image at native resolution.
3. In **Sources → +** choose **VitaStream USB**. The source starts when
   visible. Reuse that source in other scenes. Close applications using the
   Vita webcam before switching to the OBS source. The two video modes
   share one capture engine.
4. **VitaStream USB** also appears in the Audio Mixer. It captures the
   Vita's 48 kHz stereo mix automatically. Disable any separate **Audio Input
   Capture** for this Vita to avoid doubling the audio. To hear it through
   your computer as well as record it, select **Monitor and Output** in Advanced
   Audio Properties and use headphones or speakers as the monitoring device.

Existing scenes from the video-only version get the default OBS audio tracks
on first load if none were assigned. Later track selections are preserved.
The plugin selects the Vita's USB audio input. If it is unavailable,
video continues and the plugin retries without falling back to the default
microphone. Allow OBS microphone access if prompted.

The source reports full-range BT.601 NV12. OBS applies its own color
conversion, scaling and recording settings downstream. A lossy recording
preset can still introduce encoding artifacts.

## Local Vita outputs

In **VitaStream USB → Properties**, two checkboxes control the handheld
independently. Both are off by default. Changes apply while the source is
capturing, including in preview, without restarting the stream.

- **Turn off Vita screen while capturing** blanks the local OLED or LCD.
  The game continues to run and OBS still receives the picture. Clearing
  the option or stopping capture restores a display blanked by the plugin.
- **Mute Vita speakers and headphones while capturing** stops local playback
  of the USB audio mix. The OBS mixer and recording still receive stereo PCM.
  This requires active USB audio capture and applies to the built-in speakers
  and wired headphone output. Other routing owners such as Bluetooth are left alone.

OBS saves the checkboxes with the source. They do not edit `vitastream.cfg`
or the system volume. Unchecked options follow the console settings, so
`screen=off` and `speakers=off` in the file still apply. Install matching
Vita and host plugins for local output control.

## Capture modes

Open **VitaStream USB → Properties** and choose **Resolution** and
**Frame rate**. The choices apply to this source. To avoid frame rate
conversion, match the profile under **Settings → Video**. OBS keeps
its existing canvas and scene transform when the source size changes.
Use **Transform → Fit to Screen** to fit the new picture if needed.

| Resolution | Available frame rates |
| --- | --- |
| 1280×720 (upscaled) | 30, 29.97 |
| 960×544 (native) | 60, 59.94, 30, 29.97 |
| 896×504 | 60, 59.94, 30, 29.97 |
| 864×488 | 60, 59.94, 30, 29.97 |
| 480×272 | 60, 59.94, 30, 29.97 |

Switching to 720p changes 60 to 30 and 59.94 to 29.97. The Vita sends
native 960×544 and the host upscales it with the OBS bicubic scaler.
The three smaller sizes use the Vita's hardware scaler before USB transfer.
Changing either option briefly restarts the video stream. The USB audio
input stays open across live changes.

| Frame rate | Vita panel | Capture cadence | OBS fractional FPS |
| --- | --- | --- | --- |
| 60 FPS (overdrive) | 60 Hz | Every refresh | 60/1 |
| 59.94 FPS (vita default) | Stock | Every refresh | 60000/1001 |
| 30 FPS | 60 Hz | Every second refresh | 30/1 |
| 29.97 FPS | Stock | Every second refresh | 30000/1001 |

The 60 and 30 FPS settings request experimental 60 Hz panel timing.
Saved scenes using the old overdrive checkbox retain their selected rate.
The console confirms its actual timing in each frame. If overdrive is
unavailable, 60 and 30 run at 59.94 and 29.97 respectively. Select a
fractional rate to restore stock timing if the panel flickers or shifts.
Hiding the source, closing capture or disconnecting USB also restores
stock timing. Avoid other panel refresh overrides during overdrive.

The regular webcam keeps its existing modes. Games that limit their own
rendering speed can show the same image over several refreshes.

## Build and install

### Vita

Use the project's VitaSDK toolchain. From the repository root, rebuild the
Vita kernel plugin with the optional USB interface enabled. Clean when
switching build options because Make does not track flag changes.

```sh
make clean
make OBS_USB=1
```

Install the generated `vitastream.skprx` at the [normal VitaStream
path](../README.md#download-and-installation) and reboot. Keep only one
VitaStream kernel plugin enabled. The standard build and the published 2.3
release lack the OBS interface.

### macOS

The Mac build requires Xcode Command Line Tools, a release of OBS Studio in
`/Applications`, pkg-config and libusb. It downloads the headers for the
installed OBS release and SIMDe into `builds/obs`, links libusb statically,
and signs the plugin locally. Tested on Apple Silicon with OBS 33.0.3.

```sh
brew install pkgconf libusb
make -C obs install
```

The installer writes only the plugin bundle under
`~/Library/Application Support/obs-studio/plugins/vitastream.plugin`.
To uninstall, quit OBS and remove that bundle. To restore the original
USB layout, rebuild the Vita plugin without `OBS_USB=1` and reboot.

### Windows

1. Close OBS. Extract the `vitastream` folder into
   `C:\ProgramData\obs-studio\plugins\`. Check that the resulting file is
   `C:\ProgramData\obs-studio\plugins\vitastream\bin\64bit\vitastream.dll`.
   The x64 and ARM64 packages use the same path. Install one at a time.
2. Connect the Vita with the current OBS build active. Allow Windows to
   finish device setup. It should select its built-in WinUSB driver for
   interface 4 automatically. Leave the webcam, USB audio and composite
   parent drivers intact.
3. Open OBS and add **VitaStream USB**. The plugin uses the Windows device
   container ID to select the matching WASAPI capture endpoint. Make sure
   desktop apps can use audio inputs. No separate libusb DLL is needed.

If the source cannot connect, check Device Manager for
`USB\VID_054C&PID_1337&MI_04`. The expected compatible ID is
`USB\MS_COMP_WINUSB` and the expected driver is `winusb.inf`. If this
interface is missing or has no driver, first verify the Vita kernel build
and reconnect the USB cable. Older Vita builds lack automatic binding.

The Vita advertises Microsoft OS 2.0 descriptors in BOS and supports
the legacy OS string at index `0xee` for hosts that omit BOS. Both sets
identify only the OBS function. The legacy requests use SceUdcd's existing
vendor dispatch only while VitaStream owns the bus. Other USB owners keep
their original request handling.

The Windows builds use MinGW-w64 and OBS 33.0.3. To
cross-compile for x64 on Debian, install `gcc-mingw-w64-x86-64-win32`, `cmake`,
`ninja-build`, `curl`, `ca-certificates`, `unzip`, `7zip` and `bzip2`. Run
from the repository root. The helper verifies dependency checksums before
extracting the headers and libraries.

```sh
obs/windows-deps.sh builds/obs-win/deps
cmake -S obs -B builds/obs-win -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc
cmake --build builds/obs-win
cmake --install builds/obs-win --prefix "$PWD/builds/windows-x64"
```

For ARM64, install `make` and put the `bin` directory from
[LLVM-MinGW](https://github.com/mstorsjo/llvm-mingw/releases) on `PATH`.
The [workflow](../.github/workflows/build.yml) pins the toolchain used for
this build. The helper downloads native ARM64 OBS and compiles libusb
from the verified source archive. Use separate build directories.

```sh
obs/windows-deps.sh builds/obs-win-arm64/deps arm64
cmake -S obs -B builds/obs-win-arm64 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_C_COMPILER=aarch64-w64-mingw32-clang
cmake --build builds/obs-win-arm64
cmake --install builds/obs-win-arm64 --prefix "$PWD/builds/windows-arm64"
```

### Linux

Use a native installation of OBS. Extract the `vitastream` folder under
`~/.config/obs-studio/plugins/` or build against the distribution's libobs.
The following commands use Debian packages on both x64 and ARM64.

```sh
sudo apt install build-essential cmake ninja-build pkg-config libobs-dev libsimde-dev libusb-1.0-0-dev libasound2-dev
cmake -S obs -B builds/obs-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build builds/obs-linux
cmake --install builds/obs-linux --prefix "$HOME/.config/obs-studio/plugins"
```

If OBS reports `LIBUSB_ERROR_ACCESS`, install the included udev rule on a
systemd desktop, then unplug and reconnect the Vita. The rule grants the
active local user access to USB device `054c:1337`.

```sh
sudo install -m 0644 "$HOME/.config/obs-studio/plugins/vitastream/data/70-vitastream.rules" /etc/udev/rules.d/
sudo udevadm control --reload-rules
```

The plugin matches `/proc/asound/card*/usbbus` to the claimed USB device and
opens the matching ALSA hardware capture input at 48 kHz stereo. Close other
applications recording from that input if the device is busy. Sandboxed
OBS packages such as Flatpak may require different permissions and packaging.

### Verification

The Linux and Windows builds accept `-DBUILD_TESTING=ON`. On Linux install
`libx11-dev`, `xvfb` and `xauth` and run
`xvfb-run -a ctest --test-dir builds/obs-linux --output-on-failure` after
building. On Windows copy `test-audio.exe` and `vitastream.dll` alongside
`obs.dll` in a temporary OBS tree and run
`test-audio.exe .\vitastream.dll libobs-d3d11.dll` from that directory.
These checks load the source in libobs and feed synthetic PCM. ARM64 and
x64 passed with OBS 33.0.3 on Windows 11 in Parallels and macOS, and
libobs 30.2.3 on Debian 13. The Linux packages use glibc 2.34 or later,
libobs.so.0, libusb-1.0.so.0 and libasound.so.2.

### Physical USB checks

A retail Vita running the same kernel build was connected to Windows 11
through Parallels, Debian 13 through OrbStack and macOS directly. The
Windows guest saw USB 2.00 without BOS and selected `winusb.inf` through the
legacy descriptor. Its webcam and audio functions kept `usbvideo` and
`usbaudio`. The Mac read both descriptor sets byte for byte.

The first tests used x64 OBS in both VMs and native ARM64 OBS on the Mac.
They counted USB vblanks and separately decoded a moving marker from
rendered pictures. The 30 FPS test expected every second
vblank. All rows had continuous source audio timestamps and stereo signal.

| Host | Resolution and FPS | Received frames | Missing vblanks | Uneven transitions / readable pictures |
| --- | --- | ---: | ---: | ---: |
| Windows 11 VM | 960×544 at 60 | 1,230 | 49 | 99 / 1,277 |
| Windows 11 VM | 896×504 at 60 | 1,471 | 0 | 0 / 1,468 |
| Windows 11 VM | 960×544 at 30 | 389 | 0 | 0 / 386 |
| Debian 13 VM | 960×544 at 60 | 1,803 | 0 | 1 / 1,800 |
| macOS | 960×544 at 60 | 1,508 | 0 | 0 / 1,506 |

Native ARM64 tests at the default 59.94 FPS used the same moving marker.
The following runs had continuous stereo timestamps. Repeating the tests
can produce different results. The first Linux run had 18 uneven transitions
despite consecutive USB frames. Another Windows run at 960×544 had two
audio timestamp jumps.

| ARM64 host | Resolution | Received frames | Missing vblanks | Uneven transitions / readable pictures |
| --- | --- | ---: | ---: | ---: |
| Windows 11 VM | 960×544 | 1,013 | 55 | 112 / 1,066 |
| Windows 11 VM | 896×504 | 1,767 | 0 | 0 / 1,764 |
| Debian 13 VM | 960×544 | 1,716 | 0 | 0 / 1,713 |
| macOS | 960×544 | 1,079 | 0 | 1 / 1,076 |

The results describe these connections. Physical Windows and Linux hosts
may schedule USB and rendering differently. Both VMs also exercised all
four combinations of the local output controls. On returning the device
from USB passthrough, reconnect the cable if the Mac lists the audio input
but cannot start it.

## Panel timing

The 60 Hz request is optional and applies only to the OBS interface.
On supported internal panels the driver shortens horizontal blanking by
two pixel periods per line. It uses the display controller's fractional
line accumulator to add a blank line on selected refreshes. This gives
an average of 60 Hz with the stock pixel clock, active area and minimum
number of blank lines. Individual refresh periods can differ by one
scanline (about 28 µs). OBS uses a uniform 60 FPS presentation interval.

The driver checks the primary head, SceLowio module revision, active
timing table, cached frame area and current timing registers before
changing anything. It restores the timing on suspend. The receiver uses a
flag in the frame stamp to select the corresponding video timestamps.
The low 16 bits still hold the display counter.

The first prototype shortened vertical blanking and produced visible
flicker at the top of LiveArea. That approach was removed. The revised
timing looked stable in LiveArea on the tested retail 3.65 unit. In a
90-second run, all 5,400 refreshes were consecutive. The Vita counter
and timestamps measured 60.000004 Hz, and the next stock session measured
59.940379 Hz.

A separate test used a single moving dot over a steady background and a
stereo pulse every 64 refreshes. The installed OBS plugin delivered 3,694
consecutive rendered pictures with no audio timestamp gaps. Audio followed
the picture by about 1 ms across 58 cues. In another run with builds active,
OBS repeated one picture despite continuous USB delivery. A test including
an application switch also missed seven refreshes. Host load, application
changes and independent hardware clocks can still affect pacing.

## Transport and timing

Protocol 3 selects a resolution, capture divisor and display timing
while interface 4 is idle. Alternate setting 1 starts both transfers
with the selected lengths. Each image has a 16-byte prefix on interrupt
and a matching 16-byte suffix on bulk. At 960×544 the two transfers
carry 118,272 and 665,120 bytes respectively, including the stamps.
The Vita waits for both DMA completions before reusing a buffer.
The receiver checks lengths and matching stamps before assembling
the image.

Update both plugins together. The OBS plugin can also receive
the native-only protocol 1 and 2 streams. With those versions the
host performs scaling and half-rate selection after transfer, so smaller
settings do not reduce USB traffic.

CoreAudio provides a host timestamp. WASAPI anchors device sample positions
to the performance counter. ALSA uses the monotonic capture time and
unread frame count to locate the first sample, then tracks PCM frames
until an overrun or stall. All three backends compensate for the
50 ms of audio delay measured on macOS with the Vita monitor, PCM ring
and USB queue active. Both audio and video use nanoseconds relative
to the same monotonic start time. This lets OBS apply the video presentation
delay to the audio mix. Audio before the first picture is trimmed. A bounded
queue moves stereo samples off the real-time callback before handing them
to OBS. Both streams follow the source's visibility.

On a cold open the Mac can pause delivery after a short initial burst of
audio. At startup the source waits for a third of a second of continuous
samples before opening the video interface. This check times out after
1.8 seconds and runs only at startup.
The Vita display counter wraps every 65,536 refreshes. Frame timing uses
the 16-bit difference across that boundary.

The source queues two frames at startup for one refresh of jitter tolerance.
Presentation time advances with the Vita display count. A game rendering
at 30 FPS can therefore hold a picture for two refreshes. A missing
vblank leaves a timing gap. The OBS log reports capture gaps and duplicate
vblank numbers when a session closes. OBS rendering and encoding lag are
reported separately by OBS.

The measured single bulk pipe could carry about 45.05 MB/s on the test Mac.
Native video needs 46.96 MB/s. The interrupt pipe uses additional bus
time, leaving limited margin. USB topology, competing traffic, pixel data
patterns, game launches and camera memory reclamation can affect delivery.
The two endpoints do not guarantee a bandwidth reservation for bulk data.

Run `make test` at the repository root for host checks, including a full
byte comparison of the reconstructed image, reversed completion order,
mismatched stamps, failed partial submission and delayed DMA completion.

On macOS, `make -C obs test` loads the built plugin into libobs and checks
stereo channel order, sample timestamps, startup trimming, queue limits
and the one-time mixer upgrade with synthetic PCM. It does not require a connected Vita.

## Combined audio and video

### First USB layout

A live 65-second test loaded a copy of a video-only source with no tracks
assigned. OBS enabled the standard six mixes. The new source delivered
3,066,880 stereo sample frames with no gaps in the audio timestamps. Both
channels had signal in the OBS recording mix. In a separate test, hiding
and showing the source stopped and restarted the audio device.

This live workload missed 14 display refreshes in the 65-second test.
With the separate CoreAudio probe and the previous video receiver running
together, USB delivery averaged 16.75 ms per frame and skipped seven
refreshes in 2,100 images. A video-only control delivered 1,200 images
without a gap. The shared clock preserves timing through a video gap.
Audio capture does not guarantee that every video transfer fits a refresh.

### Second USB layout

Replaying the same captured frame with audio active showed that reversing
the order of the two parts reduced delivery time. Using the first 132
interrupt packets took 16.685 ms per image over 1,436 samples following
test-buffer initialization. This result is close to the display period,
and depends on the pixels. The layout changes which bytes go on each
endpoint without modifying any of them.

### Stereo timing on the retail Vita

The installed plugin was checked on the retail 3.65 Vita in three capture
sessions of 10, 13 and 64 seconds. A test application drew the intended
display count and picture number at both ends of the screen and generated
a stereo pulse every 64 refreshes. A libobs harness decoded the counters
after rendering and compared the times of the pictures with the first
samples of corresponding pulses in the recording mix.

The three runs contained 544, 724 and 3,781 readable output pictures after
source startup. Each run had consecutive counters, continuous audio
timestamps and zero OBS render lag. Across all 79 pulses, audio followed
the picture by 1.10 to 3.64 ms, with a median of 2.39 ms. This includes the
test application's audio scheduling. The check covers the mixer and
compositor, before any recording encoder. Earlier runs during app startup
also showed USB interruptions. These measurements apply to a running
application on the tested USB connection.

## Earlier video-only plugin with a separate USB audio input

A retail 3.65 Vita with two capture buffers sent a changing full-screen test
pattern over a direct USB connection to a Mac mini. The test app alternated
images each refresh and drew the frame number and intended vblank in two
bands of pixels. USB audio capture was active. A test harness loaded the
installed plugin in OBS Studio 33.0.3's libobs and read its 960×544 NV12
compositor output at 60000/1001 FPS.

In 125 seconds the source received 7,488 images with no sequence gaps,
skipped vblanks or duplicate vblanks. The compositor started with six ticks
before the first image. From that image through the end of the test, all
7,485 output images had readable, consecutive counters (9,871 through
17,355). All 7,484 presentation intervals were 16,683,333 ns. The fixed
window ended with frames still in the pipeline. OBS reported zero render
lag.

An OBS filter compared the Y and UV data for 7,486 source images with
the two original 960×544 webcam references. All compared bytes matched.
The comparison excluded the two changing counter bands and adjacent rows.
The test measured source and compositor output. File encoding and streaming
were outside its scope. An earlier test while the application was starting
had gaps, so these results apply to steady capture.

A separate 36-second test opened and closed the USB audio input three times.
All 2,151 active output images were consecutive. Hiding and showing the
same source produced four clean sessions of 235, 234, 234 and 234 images.
