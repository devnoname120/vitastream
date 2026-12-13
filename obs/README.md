# VitaStream USB for OBS on macOS

This OBS source captures uncompressed NV12 video and 48 kHz stereo
audio from the Vita. New sources default to native 960×544 at 59.94 FPS.
All USB reads and frame assembly run inside OBS. No companion application
or virtual camera is required.

## Use

1. Install the matching Vita build below. Use `lowmemory=off` and connect the
   Vita directly to a high-speed USB port. A shared hub can limit throughput.
2. Restart OBS after installing the Mac plugin. Choose **Settings → Video**
   to set your canvas, output size and output FPS. Use 960×544 for a 1:1
   image at native resolution.
3. In **Sources → +** choose **VitaStream USB**. The source starts when
   visible. Reuse that source in other scenes. Close applications using the
   Vita webcam before switching to the OBS source. The two video modes
   share one capture engine.
4. **VitaStream USB** also appears in the Audio Mixer. It captures the
   Vita's 48 kHz stereo mix automatically. Disable any separate **Audio Input
   Capture** for this Vita to avoid doubling the audio. To hear it through
   the Mac as well as record it, select **Monitor and Output** in Advanced
   Audio Properties and use headphones or speakers as the monitoring device.

Existing scenes from the video-only version get the default OBS audio tracks
on first load if none were assigned. Later track selections are preserved.
The plugin opens the Vita's USB audio device by UID. If it is unavailable,
video continues and the plugin retries without falling back to the default
microphone. Allow OBS microphone access in macOS if prompted.

The source reports full-range BT.601 NV12. OBS applies its own color
conversion, scaling and recording settings downstream. A lossy recording
preset can still introduce encoding artifacts.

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
native 960×544 and the Mac upscales it with the OBS bicubic scaler.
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
changing anything. It restores the timing on suspend. The Mac uses a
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

Update both plugins together. The new Mac plugin can also receive
the native-only protocol 1 and 2 streams. With those versions the
Mac performs scaling and half-rate selection after transfer, so smaller
settings do not reduce USB traffic.

CoreAudio supplies the first sample time of each input buffer. The plugin
compensates for 50 ms of audio delay measured with the Vita monitor, PCM
ring and USB queue active. Both audio and video use nanoseconds relative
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
