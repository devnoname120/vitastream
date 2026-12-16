# Camera DRAM video buffering

Normal builds include this backend; `make DIAGNOSTIC=1` adds diagnostics. It
borrows SceCamera's preallocated uncached DRAM for both video buffers and takes
nothing from the kernel partition, the game's or the shared PhyCont budgets. It
performs no full-frame copy.

This is the `lowmemory=off` configuration default. `lowmemory=on` uses one
buffer allocated from the kernel partition and skips camera borrowing,
recovery attempts and hook installation. Existing configuration files without
this key use the default. Reboot after changing it. The published v2.3 binaries
predate this backend.

The backend requires one of these matched retail module pairs.

| Firmware | SceCamera NID | SceSysmem NID |
| --- | --- | --- |
| 3.60 | `EC26CAF9` | `3380B323` |
| 3.65 | `EE2FC65D` | `4DC73B57` |

Both Camera images have identical executable code, data, relocation records
and export addresses. The 3.65 Sysmem level-7 query uses the same 184-byte
memory block information structure. The driver checks segment bounds and
instruction signatures before installing hooks. Mixed pairs, unknown layouts
and unavailable backing retain single-buffer capture.

The borrowing thread holds the camera's existing control mutex while IFTU or
USB can access its memory. Both camera clocks, both active-channel fields,
suspend fields and worker read activity must be idle. The backing UID, mapped
size, cache type and every physical page are validated before first use; a
cached validation is reused only for that same UID and backing generation.

SceCamera's control-mutex import revokes borrowing before a native camera
request proceeds. The camera free import fences backing deletion, and its
system-event callback fences suspend/resume notifications. Revocation cancels
pending UVC transfers and wakes the capture thread, which returns the camera
mutex after DMA completion. Hooks do not unlock a mutex owned by another
thread, and a timeout never lets capture write to an in-flight DMA buffer.
The post-enqueue check closes cancellation versus submission races.

Both buffers share one loan, kept while either of them is converted into or
queued to USB. After revocation, capture allocates one kernel buffer and retries
borrowing once per second; that buffer is freed as soon as a new loan succeeds. This covers any app or game using SceCamera, rather than just
the system Camera app. Pending native requests take priority over retries, and
the native control mutex plus the complete idle-state checks must allow a new
loan. A changed UID, camera free, or system event invalidates the backing
validation cache, including when a recreated allocation reuses its UID. A
revocation generation prevents a request arriving during validation from being
lost when a new lease is published. Recovery requires no USB restart or reboot.

Resident camera hooks prevent live plugin unload; activate updates by reboot,
as with the existing audio route guard.

A host can stop reading without a UVC stop: closing a Windows DirectShow graph
sends neither CLEAR_FEATURE nor a new commit, so one transfer stays queued. On
retail 3.65 `ksceUdcdReqCancelAll` then refuses it (0x80243006). The loan used to
be kept for that transfer, and since launching an application locks the camera
mutex, every later launch failed with C4-2331-9 until the host read again or
the console rebooted. The loan now ends after one second without a completion,
or within 50 ms when the camera asks for it, even with that transfer queued.
Nothing is borrowed, allocated, converted or queued again until it completes.
USB only reads this memory, so the transfer left behind cannot corrupt whoever
uses the backing next; the host may receive one frame with stale contents.

`make test` includes camera-buffer overlap, stalled-transfer retention,
pre-submit and enqueue-race revocation, conversion failure, resolution change,
firmware/layout rejection, partial hook installation and concurrent handoff
coverage with ASan/UBSan. Recovery tests cover initial unavailability, repeated
camera use, waiting native callers, recreated backing with the same or a new
UID, and free racing first validation. The native backend fixture also runs
200 cross-thread handoffs and supports a focused ThreadSanitizer run. Host
tests do not establish physical camera/USB behavior.

Test receipts and immutable build provenance are kept in the local private
`builds/video-camera-dram-2026-11-05/` artifact directory and corresponding
`.git/video-camera-dram-2026-11-05/` investigation directory.

## Retail 3.65 capture test

On 12 December 2026 the regular build ran on a retail Vita with
`lowmemory=off` and a direct rear USB connection to a Mac mini. A test
application displayed the intended vblank and a separate frame number in
two bands of pixels. The host decoded both bands from each NV12 sample
delivered by AVFoundation and checked both counters modulo 65,536.

At 896x504 with USB audio active, all 7,490 samples in a 125-second run
decoded correctly. The vblank counter advanced from 3,732 to 11,221 and
the frame number from 3,686 to 11,175. Every step was one, including the
start of the capture. Presentation timestamps spanned 124.942 seconds,
giving 59.9397 FPS. In a second test, all 2,875 samples were consecutive
while the host opened and closed audio four times.

These tests measure a running application with the camera idle.
App launches and camera use can interrupt overlap. A separate run on an
earlier build opened during launch had missing and repeated frame numbers.

In separate instrumented runs on the same direct USB connection, the
median USB duration was 15.04 ms at 896x504 and 17.39 ms at 960x544.
The display period is about 16.68 ms. Native NV12 needs 783,372 bytes
per transfer including the header, or 46.96 MB/s at the display rate.
The measured native payload rate was 45.05 MB/s. Overlap hides conversion
time but cannot make that transfer fit in one refresh. The regular build
delivered 1,146 native samples in 19.94 seconds with 51 skipped numbers.
A raw bulk comparison bypassing video conversion and UVC reached
45.02 MB/s with eight chained device requests and 16 queued host reads.

The [high-speed bulk transaction budget in USB 2.0, Table 5-10](https://www.alsa-project.org/files/pub/datasheets/usb/usb_20.pdf#page=82)
allows 13 full 512-byte transactions per 125 µs microframe under ideal
conditions. Native NV12 needs the equivalent of 11.46 full payloads per
microframe. On this connection, two bulk IN endpoints combined reached
45.052 MB/s, equivalent to 11.00. Reversing direction gave a similar
rate. Changing only the data pattern from zeros to all ones lowered
throughput to about 40.9 MB/s in both directions.

The observed ceiling is shared by the bulk endpoints on this connection.
The rate alone cannot distinguish host scheduling from device turnaround. The normal
SceUdcd IN path starts one DMA descriptor for the full request. Queueing
the next request earlier had negligible impact in the raw comparison.

### Single-stream limit

A separate raw test paired 10 bulk packets of 512 bytes with one scheduled
896-byte interrupt packet. With zero-filled buffers, the two endpoints
delivered 48.10 MB/s combined. The bulk endpoint contributed 40.94 MB/s
and the interrupt endpoint 7.16 MB/s. Pseudorandom data gave 47.85 MB/s
combined. Varying the scheduled traffic while timing only the bulk endpoint
did not increase its rate above 45.05 MB/s.

[UVC 1.5 section 2.4.3](https://cdck-file-uploads-global.s3.dualstack.us-west-2.amazonaws.com/nvidia/original/4X/7/f/f/7ff6c10d83d18060ad3fd0c816537e09314a0035.pdf#page=33)
allows one bulk or isochronous data endpoint per video stream. A standard
webcam client cannot merge the extra interrupt payload into that stream.
A single high-speed isochronous endpoint is limited to 3,072 bytes per
microframe, or 24.576 MB/s. With standard UVC and audio active, the native
retest delivered 2,007 samples in 34.94 seconds with 88 missing source
numbers. The regular build keeps the original single-stream NV12 format.

## Retail verification, 5 November 2026

These receipts describe the original handoff-only candidate. The automatic
recovery update and its separate receipts are in
`builds/video-camera-recovery-2026-11-06/`.

The final private candidate was installed on the retail 3.60 Vita and read back
byte-for-byte. Its SHA-256 is
`662ab0ec4004f3b977f036eacb4a95b7e84171d859a1e57ed782eafde8150e42`.

- The device log confirms validation of the 3,686,400-byte camera allocation,
  two video buffers, and submission of the borrowed buffer to USB.
- Opening the real Camera tile while capture ran returned the borrowed DRAM
  and reduced capture to one buffer. Camera preview remained live; a short
  preview capture contained changing sensor frames. The 20-second capture
  spanning takeover delivered 1,003 frames.
- A final reboot reset the conservative guard. A native 960x544 capture then
  delivered 222 frames over 3.9376 seconds. These are functional samples, not
  controlled performance benchmarks.
- Final LiveArea audio contained non-silent 48 kHz stereo PCM with no host
  callback gaps or full-scale samples. The device configuration and taiHEN
  configuration remained byte-identical; no new Vita coredump appeared.
- Retail OBS inputs were restored using the freshly verified retail USB
  identity. The devkit was not controlled or opened by the capture tools.

Use **960x544** for this candidate. A 1280x720 selection still needs 2 MiB of
physical backing for the first owned kernel buffer, which did not fit on this
setup. Borrowing the second buffer does not remove that first-buffer limit.
The native 960x544 NV12 image is 783,360 bytes; with metadata and page alignment
the mapped allocation is 786,432 bytes, with 1 MiB physical backing under the
current PHYCONT rounding policy. At 1280x720, the image is 1,382,400 bytes and
the mapped allocation is 1,384,448 bytes, rounded to 2 MiB physical backing.
This is the host-requested USB image size; it does not change the Vita panel's
960x544 resolution or add source detail when scaling a native framebuffer.

Photos' `C2-12570-5` in this test came from the title-ID launch route. Its
firmware metadata advertises `photo:` and `camera:`; opening the **Camera tile
in Photos' LiveArea** launched it successfully. No Photos crash dump was
produced by that unsupported launch attempt.

## Automatic recovery verification, 6 November 2026

The recovery candidate SHA-256 is
`19a09f448c20e5d51a52a78eeab56ac8176b9d0a29216e9cfaad7914dc948ecb`.
It was built from an immutable source archive in a clean SDK container,
installed on the retail 3.60 Vita with a backup, and read back byte-for-byte.

Two real Camera open/close cycles were tested with the existing OBS video and
audio inputs active. In each cycle, the camera preview worked, capture used
one buffer while the camera was active, and the device log confirmed recovery
to two buffers after `quit NPXS10004`. Neither a reboot nor a USB/source
restart was used between these phases. A separate direct AVFoundation capture
helper could not obtain the device configuration lock while OBS was active;
there is no new frame-rate benchmark from this pass.

The full ASan/UBSan host suite, focused native backend TSan run with 200
cross-thread handoffs, clean experimental target build, and clean default
single-buffer target build passed. The tested source manifest still matched
the working tree at final verification. Both configuration files were
unchanged, no new files appeared in the Vita's coredump directory, and OBS
settings and monitoring remained as before the test. Physical takeover was
tested with Sony Camera; coverage of other apps and games follows from the
shared driver hook, rather than separate per-title hardware tests.
