# STEP ARP for the M-VAVE FM-1

A standalone MIDI step arpeggiator firmware, built on FM1 Open V14, with 8 tracks.
Hold a chord on the keys (or send MIDI notes in); STEP ARP plays it through a
16-step pattern and sends the notes out over USB (and BLE) MIDI.

## What changed from FM1 Open V14

| File | Change |
|---|---|
| `app/screen.c` | New: the STEP ARP panel, screen, LEDs and MIDI glue |
| `app/steparp_core.h` | New: the arpeggiator engine (pure C, testable on a computer) |
| `app/midi_router.c` | Incoming MIDI now goes to the arp instead of the FM engine |
| `app/screen.c.original` | The original FM1 Open panel, kept for reference (not compiled) |

Everything else (firmware update, workbench transfer, Bluetooth) is untouched,
so you can always flash back to the official firmware from the workbench.

## Tracks

There are 8 tracks running in sync. Each has its own step pattern, rate,
direction, octaves, swing, length, latch, CC lane, mute and MIDI output channel
(track N sends on channel N by default). MIDI notes coming in on channel 1–8 go
to track 1–8; the FM-1's keys play the selected track. Tempo, clock source,
clock out, ports and SOUND are shared. With SOUND on, track N plays the FM-1's
own track N.

Tip: in Ableton, avoid sending the FM-1's output straight back into it
(MIDI feedback loop).

## Controls

| Control | What it does |
|---|---|
| Keys | Hold notes to arpeggiate (starts automatically) |
| SELECT encoder | Page: 1 STEPS, 2 ARP, 3 CLOCK, 4 MIDI, 5 CC, 6 KEYS |
| K1–K4 | The four values at the bottom of the screen |
| Left free encoder (PRESETS) | Select track 1–8 |
| Other free encoder (ALGORITHM) | Move the step cursor |
| SAVE | Mute/unmute the selected track |
| PLAY | Start/stop (internal clock) |
| ARP | Latch on/off: notes keep playing after you let go |
| SEQ | Keys mode: NOTES (play chords) or STEPS (white keys toggle steps 1–16) |
| OCT− / OCT+ | Move the keyboard an octave; in STEPS mode, previous/next lane |
| HOME / EDIT / GLO / SCL / LFO / ENV | Jump to STEPS / ARP / CLOCK / MIDI / CC / KEYS page |
| REC | Randomize the current lane |
| FX | Reset the current lane |
| MASTER | Volume of the FM-1's own sound (if SOUND is on) |

### Pages

- **STEPS:** LANE, STEP, VALUE, LENGTH (1–16). Lanes per step: ON, VELOCITY,
  GATE (5–200%), CHANCE (0–100%), TRANSPOSE (±24), OCTAVE (±3), RATCHET (×1–4),
  CC (0–127).
- **ARP:** RATE (1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32), DIRECTION (UP, DOWN, UPDN,
  DNUP, RAND, PLAY = as played, CHRD = whole chord), OCTAVES (1–4), SWING (50–75%).
- **CLOCK:** BPM (30–300), SOURCE (AUTO/INT/EXT), CLK OUT (send MIDI clock), LATCH.
  AUTO follows a DAW's MIDI clock when it is running, otherwise uses the internal tempo.
- **MIDI:** OUT CH (1–16), MUTE, PORTS (USB/BLE/both), SOUND
  (also play the FM-1's own FM sound on track 1).
- **CC:** CC NUM (which controller, default 74), SEND (on/off), VALUE (this step).
  The CC lane sends its value on every step, also on rests, on the OUT channel;
  repeated values are skipped.
- **KEYS:** LOW KEY (the note of the lowest key, default C2 = MIDI 48; K1 moves
  by semitones, K2 by octaves), HIGH KEY (shown), KEYS mode (NOTE/STEP).
  Note names follow Ableton Live (MIDI 60 = C3).

## Build in the cloud (GitHub, no Windows needed)

Push this folder to a GitHub repository. The workflow in
`.github/workflows/build.yml` downloads JieLi's Linux toolchain, runs
`tools/Build-Linux.ps1` (a Linux copy of `sdk/Build.ps1`) and uploads
`FM1_OFFICIAL_OPEN.fwsc` as the run's artifact (Actions tab -> latest run ->
Artifacts -> steparp-firmware).

Note: the official SDK pins the Windows toolchain. The Linux toolchain is a
different build, so the first cloud build is an experiment.

## Build (Windows)

The FM1 SDK toolchain is Windows-only. On a Mac, use a Windows PC or a Windows VM.

1. Install the JieLi PI32v2 clang 4.0.1 r3 toolchain (link in README.md).
2. In PowerShell, from this folder:

   ```powershell
   $env:FM1_PI32_TOOLCHAIN = 'C:\JL\pi32'   # the folder that contains bin\clang.exe
   powershell -ExecutionPolicy Bypass -File .\sdk\Build.ps1 -FirmwareOnly
   ```

3. The firmware file is `build\dx7\generated\FM1_OFFICIAL_OPEN.fwsc`.

## Flash

Back up your projects, voices and samples in the workbench first. Flash the
`.fwsc` file with the FM1 workbench (open.m-vave.com/fm1-workbench) or another
FM-1 flasher, and keep USB connected during the write. To go back, flash the
official firmware from the workbench.

## Not in this version

- Patterns are not saved; the arp starts from a default pattern at power-on.
- No browser-simulator page for STEP ARP.
- Untested on hardware: built and checked against the SDK headers, with the
  arp engine and screen tested in a desktop simulation.
