# Local microphone capture

SDK revision 111 adds `mic_capture_start`, `mic_capture_stop` and
`mic_capture_is_active`. A watchapp receives signed 16-bit mono PCM at
16 kHz on its app task, in 320-sample (20 ms) callbacks. No audio is sent
to the phone by this API. The sample pointer is valid only for the callback.
The kernel queues up to two frames by default. On Time 2 it queues up to
ten frames when the heap has room at startup, otherwise two. A slow app
can still lose frames when its queue fills. Handle each frame promptly.
Stopping capture discards unread frames.

On Time 2 production boards (`obelix@pvt`), `CONFIG_SERVICE_MIC_MANAGER_PAIR`
enables both microphone inputs for local app capture. The source starts
with the first input and returns one mono frame per period. It compares
the two signals when one sounds muffled, clipped or dominated by rumble.
It favors the first input if the evidence is weak, and fades between
inputs over 5 ms. This can help if one opening is obstructed. It cannot
identify the speaker or reconstruct speech missing from both inputs.
Phone streaming and system dictation retain their original input.

For quiet speech, a second input between two and four times louder can
qualify with more than three times the mid-band level and a 10% increase
in the proportion of that band. A strong mid-band signal on the first
input or a loud second input suppresses this extra test for eight periods.
The same correlation, three-match requirement and fade apply. Returning
to the first input still uses the original recovery rules.

A scrape can hide the shared voice on one side. For one second after
the two microphones agree at comparable levels, four consecutive 20 ms
periods of much stronger, rougher audio on one side can trigger a fade
to the other input. The spare must still have signal and no clipping.
After leaving the primary this way, wait for 360 ms clear of the scrape
before returning. Loss or clipping of the spare can end that wait early.

To exercise the selector, feed identical speech to both inputs, delay
the spare by one sample and scale it to 92%. Add two seconds of white
noise smoothed with weights [1, 2, 2, 1] to the primary at 9 dB above
the speech RMS. In a host test with four synthetic voices, three levels
and three onset times the selector changed inputs in all 36 cases.
Previously it stayed on the noisy input in all 36. With a louder spare
(118%), weights [1, 2, 3, 2, 1] and about 7 dB interference, 68 of 72
cases switched. These are routing checks. They do not measure transcript
accuracy or cover physical rubbing that reaches both microphones.

### Optional paired frames on Time 2 PVT

On this fork only, pass the reserved opaque context
`(void *)(uintptr_t)0x50414952U` to request both inputs. The callback
must check the word count. A paired period contains 641 signed 16-bit
words. The first 640 are 320 interleaved pairs at 16 kHz in driver order.
The final word is the selected input index (0 or 1). For a switch, blend
the previous input into the new one over samples 0 through 79 with new
weight i/80. Neither index implies a physical side.

For an explanation per frame, use context `(void *)(uintptr_t)0x50414953U`
on mods9 or later. Only the final word changes. Bit zero is the selected
lane. Shift right by one for the selector's decisive branch below.
These are signal tests, not a diagnosis of the physical noise source.
A frame is 20 ms of delivered audio. Time switches at the start of the
fade. A lost frame can hide a transition. Ordinary paired callers keep
the original 0 or 1 output.

| Tag | Decision |
| --- | --- |
| 1 | Stay, no qualifying advantage |
| 2 | Stay, protect a recently clear primary |
| 3 | Stay, rough spare |
| 4 | Stay, insufficient cross-channel correlation |
| 5 | Stay, collecting evidence |
| 6 | Stay, waiting for interference to clear |
| 7 | Switch, sustained one-sided interference |
| 8 | Switch, flat primary |
| 9 | Switch, clipping |
| 10 | Switch, stronger quiet speech band |
| 11 | Switch, muffled input |
| 12 | Switch, rumble |
| 13 | Switch, primary recovered |
| 14 | Switch, interference cleared |
| 15 | Switch, signal lost |

Older firmware can accept the context and return ordinary 320-word
periods. Never treat these as paired. If paired startup fails due to
memory or unavailable hardware, a caller can make a new mono request
with a normal context. Permission, foreground and ownership rules apply
to both modes. Each queued paired frame costs 1,282 bytes. The app
receives only the frame size requested for its session.

### Mono fallback

The stereo driver ring, queue and temporary frame require 12,800 extra
bytes at the default 320 ms queue length. If the full queue would leave
less than 8 KiB in the largest free block, allocation fails or the driver
rejects stereo, the source tries the standard mono configuration. Input
selection runs outside the interrupt handler. It starts fresh with each
capture. The microphone permission and the app callback stay the same.

```c
static void on_audio(const int16_t *samples, size_t count, void *context) {
  // Consume or copy samples here.
}

static void on_stopped(MicCaptureStopReason reason, void *context) {
  // Capture has ended; a new start is required.
}

MicCaptureStartResult result = mic_capture_start((MicCaptureHandlers) {
  .data = on_audio,
  .stopped = on_stopped,
}, NULL);
// Later: mic_capture_stop();
```

Declare `manifestVersion: 2` and `usesPermissions: ["WatchMicrophone"]` in
the `pebble` block of `package.json`. The updated phone app syncs only
explicitly allowed Microphone decisions for installed apps while its
experimental permission system is enabled. Permission granted automatically
by a policy does not authorize local capture: enable the permission on the
app's page. Before the first sync, start returns
`MicCaptureStartErrPermissionDenied` and the hardware remains stopped.

The grant is stored on the watch, so capture works after disconnecting the
phone or rebooting the watch. An offline watch cannot receive a new grant or
revocation until it reconnects. A connected revocation discards queued samples,
stops capture and reports `MicCaptureStopReasonPermissionRevoked`.
Disabling the permission system on the phone resyncs app metadata with microphone access denied.

Only foreground watchapps may capture. Watchfaces and workers are rejected.
The OS displays its Listening banner; focus loss, app exit and dictation
preemption stop capture. Permission updates that retain the current app's
grant do not interrupt it. Local capture and phone streaming share the
microphone manager, so only one may run at a time: either start returns busy
while the other runs, including while a stream waits for the phone.

## Synchronization

Firmware advertises capability bit 27, `app_permissions_support`. CoreApp
keeps the watch microphone grant in its existing locker entry and sends it
through the normal AppDB (`0x02`) sync, with the same app selection, sync limits
and deletion handling. No separate permission database or UUID snapshot exists.

The optional wire extension is a little-endian `uint32_t` appended after the
96-byte app name: bit 0 authorizes the microphone. Only extended metadata
(130 bytes) sets or clears the grant; legacy metadata (126 bytes), as an older
companion sends, leaves the stored grant unchanged. Apps without a stored grant
read as denied. CoreApp sends the extension only to capable firmware. The watch
stores the grant in its own AppDB record keyed by the app UUID, keeping the app
record at the legacy size that older firmware expects after a downgrade.
Permission-only updates, extended metadata whose first 126 bytes match the
stored record, preserve the app install ID and cached binary, so toggling the
permission does not close or reinstall the app. Any other insert, including a
resend of identical metadata, is handled as a reinstall. Metadata deletion
revokes the grant.

Streaming and local capture share the same explicit Microphone decision.
Automatic approval policies do not grant either API access. Decisions remain
in the phone's existing permission store; the locker field is its watch-sync
projection, updated transactionally with the app's sync hash.

### Trust

The AppDB permissions field is the only consent point for local capture: any
extended insert with bit 0 set grants capture to that UUID, with no prompt on
the watch beyond the Listening banner while the microphone runs. The watch
keeps it out of apps' reach (only the mobile app talks to BlobDB, and no app
syscall writes the AppDB), but it
cannot check what the companion does. A companion must only ever set the field
from its own consent UI, never from an API an app can reach, including the
app's own PebbleKit JS.

The grant belongs to the app UUID, which the developer chooses, and survives
reinstalls and upgrades. The companion is responsible for asking again when a
different binary arrives under a granted UUID, e.g. a sideloaded app reusing it.

The AppDB extension is phone-controlled and not writable by an app syscall.
Capture syscalls check task, app UUID and session token, validate app buffers,
and copy PCM into the app's memory. Events contain session tokens, never
pointers into kernel memory. A stale event cannot dispatch into a later
capture session.

The firmware and SDK must ship together: an older firmware does not contain
the revision 111 function table entries. The existing
`mic_stream_to_phone_*` API remains unchanged. Frozen SDK platforms expose
unavailable stubs: start returns `MicCaptureStartErrUnavailable`, stop is a
no-op and is-active returns false.

## In the emulator

The QEMU boards capture what the host sends over QEMU protocol 14
(`QemuProtocol_MicAudio`, 16 kHz mono signed 16-bit little-endian PCM),
and silence when it sends nothing. The firmware queues up to 250 ms of it
while an app captures or streams, and drops it otherwise.
`pebble emu-mic` sends a tone, white noise or a WAV file, paced to real time.

The SDK emulator's phone, pypkjs, stands in for CoreApp. It grants the
microphone to every app that declares `WatchMicrophone` with manifestVersion 2,
as if the user had allowed it, and refuses it to the rest with a log line
saying why. It sends the grant in the app's AppDB entry at install and
answers streams to the running app's PebbleKit JS with the same
`audiostreamstart`, `audiostream` and `audiostreamstop` events.
`pebble emu-permission WatchMicrophone --deny` refuses it as a user would,
including mid-capture or mid-stream, and `--reset` undoes that. A watch
emulator without pypkjs, such as `pbl qemu` with `pebble install --qemu`,
gets no grant and has no phone to stream to.
