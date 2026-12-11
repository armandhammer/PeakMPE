# Hardware Testing Runbook — `refactor/audit-v2`

A complete, stage-by-stage guide for flashing and verifying the **`refactor/audit-v2`** Summit MPE firmware on a real Novation Summit (firmware 2.2 build 2121, FPGA build 778).

> **Target build summary (`refactor/audit-v2`):**
> - **Source:** `summit-firmware-2.2-build2121.syx` (SHA-256 `83b28931293647f2b4bfcf524c6875d3845468e6f0c037641c4318e3d249396f`)
> - **Patched `.syx`:** `393,155` bytes, `8,936` messages, SHA-256 `5c4097862631929c2cc86c7fc3cf858cce80c22c34b1fbc5c76c99d70e005b27`
> - **Blob:** `6,932` bytes at `0x080501C0`, SHA-256 `78ff10acbc9ebc0b546ce81fe13e4014597a4609cf5acf28168f06c5311c13aa`
> - **Boot label / identity:** `MPE3 Ver 126.778`, identity `2126`

All shell commands below work in both **zsh** and **bash** and should be run from the root of your `refactor/audit-v2` checkout. Never commit anything from `firmware/` or `work/`.

---

## Stage 0: Pre-Flight Safety, Backups & Recovery Check

Complete every item before sending any update SysEx to the synth:

1. **Back up all user patches, Multis, and wavetables** using **Novation Components**. A firmware update can alter or erase stored patches.
2. **Verify you have the official stock image locally** (needed to build and as your recovery fallback):
   ```bash
   scripts/fetch-firmware.sh --all
   ```
   Confirm `firmware/summit-firmware-2.2-build2121.syx` passes SHA-256 verification.
3. **Ensure the native hardware Python venv is installed** (CoreMIDI/CoreAudio/rtmidi — see [SETUP.md](SETUP.md)):
   ```bash
   python3 -m venv .venv
   .venv/bin/pip install -r requirements-hw.txt
   ```
4. **Confirm recovery steps before flashing** ([recovery.md](recovery.md)):
   - The bootloader (`< 0x0800C000`) is never modified and the vector table (`0x73`) is written last.
   - If the synth ever fails to boot after a flash:
     1. Power the Summit **off**.
     2. Hold the **three buttons to the left of the screen** and power it **on**.
     3. It enumerates over USB as **`Summit Bootloader`**.
     4. Re-flash stock via Novation Components or:
        ```bash
        .venv/bin/python -I tools/flash.py flash firmware/summit-firmware-2.2-build2121.syx
        ```
5. **Close or silence other MIDI apps:** Quit Novation Components before using `tools/flash.py` (only one app should talk to the Summit MIDI port during flashing), and ensure no DAW is sending clock or MIDI to the Summit.

---

## Stage 1: Build, Verify & Flash `audit-v2`

### 1.1 Build and verify the flashable image

Start Docker Desktop, then run from the root of the `refactor/audit-v2` checkout:

```bash
scripts/build-image.sh
```

What this does (and stops immediately if anything fails):
1. Runs the full CI suite (`scripts/check`: pytest, web test & build, descriptor compare & check).
2. Builds `patches/mpe/patch.py` with `--verify` (`llvm-objdump` verifies all 41 hooks, 19 entry points, and all branches).
3. Copies the verified `.syx` to `work/flash/summit-firmware-2.2-build2121+mpe-5c4097862631.syx`.
4. Prints the exact recovery and flash commands.

Verify the printed SHA-256 is:
`5c4097862631929c2cc86c7fc3cf858cce80c22c34b1fbc5c76c99d70e005b27`

*(If CI already passed on the exact commit you checked out and you only want to rebuild the image, you may pass `scripts/build-image.sh --skip-checks`.)*

### 1.2 Check, dry-run, and flash via `tools/flash.py`

Connect the Summit directly over **USB** (avoid unpowered hubs). Run each command printed by `build-image.sh` one at a time:

1. **Validate the `.syx` file structure:**
   ```bash
   .venv/bin/python -I tools/flash.py check work/flash/summit-firmware-2.2-build2121+mpe-5c4097862631.syx
   ```
2. **Dry-run against the simulated bootloader (sends nothing to the synth):**
   ```bash
   .venv/bin/python -I tools/flash.py flash work/flash/summit-firmware-2.2-build2121+mpe-5c4097862631.syx --dry-run
   ```
3. **Real flash (type `flash` at the prompt when ready):**
   ```bash
   .venv/bin/python -I tools/flash.py flash work/flash/summit-firmware-2.2-build2121+mpe-5c4097862631.syx --log "work/flash-audit-v2-$(date +%F).log"
   ```
   - **Expected outcome:** Completes in ~15–25 s and ends with `application back: Summit firmware 2126, as in the file header`.
   - **If the transfer stalls:** `flash.py` times out after 10 s. Power-cycle into `Summit Bootloader` (Stage 0 step 4) and re-run from the beginning.

*(Alternative: flash via the local web patcher using Chrome/Edge Web MIDI — run `DEV_PORTS=5173 scripts/dev npm --prefix web run dev -- --host 0.0.0.0 --port 5173`, open `http://127.0.0.1:5173`, drop your official `summit-firmware-2.2-build2121.syx`, confirm the SHA-256 matches `5c409786…`, and flash.)*

---

## Stage 2: Cold Boot & Front-Panel Sanity Checks

Perform these right after the flash reboot, then once more after a full power-off / power-on cycle:

- [ ] **Boot screen:** Row 3 reads `MPE3 Ver 126.778`.
- [ ] **Identity check:** Run `.venv/bin/python -I tools/flash.py identify` — reports Summit firmware `2126`.
- [ ] **Settings SYSTEM page (`2/35`):** Shows `MPE3Ver 126.778`.
- [ ] **Settings MPE pages (`5/35 MPE` and `6/35 MPE BEND RANGE`):**
  - Page `5/35 MPE` shows `Zone`, `Members`, `Channels` (`OK` or `CH CLASH`).
  - Page `6/35 MPE BEND RANGE` shows `Note Bend`, `MasterBend`.
  - Turning the encoder on `Channels` does nothing (read-only).
- [ ] **VOICE page `MPE` switch (`AUD-16`):** Press **Voice** → row 3 shows `MPE Off` / `On`. Toggle Off → On → Off with the encoder and value buttons; confirm normal Single and Multi (Part A / Part B) behavior.
- [ ] **Settings Save & cold power-cycle (`AUD-09`, `AUD-18`):**
  - Set `Zone Lower`, `Members 15`, `Note Bend 48`, `MasterBend 2`, press **Save**.
  - Power-cycle the Summit completely off and back on.
  - Confirm clean boot (`MPE3 Ver 126.778`) and that `5/35 MPE` / `6/35 MPE BEND RANGE` show the saved values **without** `*`.

---

## Stage 3: Automated Test Rig Setup & Stage 1 (`hwrig probe`)

The automated rig (`tools/hwrig`) measures pitch to ~0.01 c, voice counts, expression isolation, and silence over your audio interface. Full details are in [hw-test-rig.md](hw-test-rig.md).

### 3.1 Physical wiring
- **USB MIDI:** Computer ↔ Summit USB port.
- **DIN MIDI:** USB-MIDI interface OUT → Summit MIDI IN (for `--din` runs).
- **Audio:** Summit Main Out L/R (and Aux Out L/R if Multi routes Part B separately) → audio interface line inputs.
- **Turn studio monitors down** (test patches are full-level pure sine waves).

### 3.2 Summit Settings prerequisites (cannot be set over MIDI)
1. **Settings → MIDI CHANNEL (`4/35`):**
   - `Globl Chan`: **`1`**
   - `PartA Chan`: **`4`** (must be in `4–8` so Multi checks aren't skipped)
   - `PartB Chan`: **`5`** (must be in `4–8`)
2. **Settings → MIDI CONTROL (`7/35`):**
   - `CC/NRPN`: **Rx** (or **Rx+Tx**)
   - `Bank/Patch`: **Rx** (or **Rx+Tx**)
3. **Settings → MPE (`5/35`):** `Zone Off` (or `Lower 15`), `Note Bend 48`, `MasterBend 2` (press **Save** if changed).
4. **Base patch slots (`D002` and `D003`):**
   - Load Init Patch into **D002**, set VOICE `MPE` **On**, ensure FX-matrix slots 5–8 are empty, save to **D002**.
   - Load Init Patch into **D003**, set VOICE `MPE` **Off**, ensure FX-matrix slots 5–8 are empty, save to **D003**.

### 3.3 Configure `work/hwrig.toml` and run `probe`

```bash
.venv/bin/python -I tools/hwrig list
```

Copy `tools/hwrig/hwrig.example.toml` to `work/hwrig.toml` and fill in your MIDI port names (`usb_port`, `din_port`), audio device/input channels, and `part_a_channel = 4`, `part_b_channel = 5`.

Run a Stage 1 sanity probe (builds P1 and checks audio level, tuning, SNR, and clean sine partials):

```bash
.venv/bin/python -I tools/hwrig setup p1 --check
```

Type `play` when prompted. **Pass criteria:** input level around −12 dBFS (adjust interface gain if clipping or too quiet), clean sine (strongest harmonic well below −50 dB), silence after note-off.

---

## Stage 4: Automated Rig Checks — Stages 2, 3 & 4 (USB & DIN)

Ensure **no DAW is sending MIDI or clock** to the Summit. Type `play` at each prompt and let each run complete unattended. Reports and any failing WAVs are saved under `work/hw-runs/<timestamp>/`.

### 4.1 USB runs (primary path)

```bash
.venv/bin/python -I tools/hwrig run
```
- **Stage 2 (57 rows):** `bend_one_note`, `bend_range_48` (±48 st monotonic within ±1 c), `stuck_notes_stress` (300 msg/s burst → silence), `pressure_right_note`, `slide_right_note` (CC 74), `pressure_level_right_note`. **Pass:** 57/57 pass, 0 failed.

```bash
.venv/bin/python -I tools/hwrig run --stage 3
```
- **Stage 3 (68 rows):** `master_channel`, `mono_legato`, `b1_zone_change` (300 trials across burst/0/1/5/20 ms delays), `multi_m1`, `global_master_multi` (F5). **Pass:** 68/68 pass, `b1_zone_change` 0 drops of 300.

```bash
.venv/bin/python -I tools/hwrig run --stage 4
```
- **Stage 4 (6 rows):** `voice_rotation` (P7 Diverge 127: idle voices rotate after release, releasing voices are taken over). **Pass:** 6/6 pass.

### 4.2 DIN runs (31,250 baud path)

```bash
.venv/bin/python -I tools/hwrig run --din
```

```bash
.venv/bin/python -I tools/hwrig run --stage 3 --din
```

```bash
.venv/bin/python -I tools/hwrig run --stage 4 --din
```

- **Pass:** Every check passes over DIN at rig pacing. *(Note from [hw-test-rig.md](hw-test-rig.md): some USB–DIN interfaces occasionally drop a byte on dense bursts; if a DIN-only row fails, check the saved `messages.txt` and WAV before attributing it to firmware.)*

---

## Stage 5: Manual HIL Verification of `audit-v2` Fixes

These targeted tests exercise the exact edge cases fixed in `refactor/audit-v2` that go beyond `hwrig` Stages 2–4. Use a DAW/sequencer (Ableton Live, Hapax, or a MIDI utility) connected over **USB** unless DIN is specified.

### Test 5.1 — RPN 0 on Member Ch 16 (Lower-15) & Ch 1 (Upper-15) (`AUD-01`)
1. Open Settings `5/35 MPE`: set `Zone Lower`, `Members 15`. Open `6/35 MPE BEND RANGE` (shows `Note Bend 48`, `MasterBend 2`).
2. Send RPN 0 = 24 on **MIDI channel 16** (`BF 65 00`, `BF 64 00`, `BF 06 18`).
   - **Pass:** Display updates to `Note Bend 24*` and `MasterBend 2` (NOT `MasterBend 24*`).
3. Switch `5/35 MPE` to `Zone Upper`, `Members 15`. Send RPN 0 = 36 on **MIDI channel 1** (`B0 65 00`, `B0 64 00`, `B0 06 24`).
   - **Pass:** Display updates to `Note Bend 36*` and `MasterBend 2`.

### Test 5.2 — Arpeggiator MPE Binding & Clean Non-Zone Notes (`AUD-02`)
1. Select an MPE-enabled Single patch (`Zone Lower 15`, `Note Bend 48`), route ModWheel → Filter Cutoff, and turn the **Arpeggiator On** (Up, ~1/8 rate).
2. Hold C4 on ch 2 with bend `+12` st and CC 74 = `127`; simultaneously hold E4 on ch 3 with bend `0` and CC 74 = `0`.
   - **Pass:** Arpeggiated C4 steps sound bent +12 st and bright (filter open), while E4 steps sound unbent and dull.
3. Release both; set `Zone Lower 5` and Global Ch `10`, then play C4 on ch 10 (outside the zone) with Arp still on.
   - **Pass:** C4 plays unbent and dull (does not inherit ch 2's stale bend/Slide).

### Test 5.3 — Poly2 Duplicate Pitch Across Different Channels (`AUD-03`)
1. Single mode, MPE On (`Zone Lower 15`). Set VOICE **Mode = `Poly2`**.
2. Hold **C4 on ch 2** and bend it up +7 semitones (G4).
3. While still holding ch 2, play **C4 on ch 3** (unbent).
   - **Pass:** Both voices sound simultaneously (C4 + G4 fifth — ch 3 does **not** steal ch 2).
4. Bend ch 3 down −5 semitones, then release ch 2.
   - **Pass:** Only ch 3 moves; releasing ch 2 silences only G4 while ch 3's note keeps sounding; releasing ch 3 yields complete silence.

### Test 5.4 — Mono Held-Note Stack Across MPE-Off / Zone Change (`AUD-04`)
1. Single mode, MPE On (`Zone Lower 15`). Set VOICE **Mode = `Mono`** (repeat with `MonoLG`).
2. Hold **C4 on ch 2**, then hold **E4 on ch 3** (synth plays E4; C4 is held underneath).
3. While holding both keys, toggle VOICE `MPE` **Off** on the front panel (or send MCM `Zone Lower 0` / shrinking Lower to exclude ch 2).
4. Release **C4 (ch 2)** first, then release **E4 (ch 3)**.
   - **Pass:** Complete silence after releasing E4 (synth does **not** fall back to a stuck C4).

### Test 5.5 — Multi Cross-Part MCM Shift (`AUD-04`)
1. Switch to **Multi** mode with **MPE On** on both Part A and Part B (default split: Lower ch 2–8 → Part A, Upper ch 9–15 → Part B).
2. Hold **C4 on ch 8** (sounds on Part A).
3. While holding it, send MCMs shifting ch 8 into Part B: `MCM(ch 1, 6)` (`B0 65 00 B0 64 06 B0 06 06`) then `MCM(ch 16, 8)` (`BF 65 00 BF 64 06 BF 06 08`).
4. Play **C4 on ch 8** (now sounds on Part B too — both parts hold C4).
5. Send a single **Note-Off for C4 on ch 8**.
   - **Pass:** Both Part A and Part B release immediately — complete silence.

### Test 5.6 — Unison Reduction Mid-Channel-Reuse (`AUD-05`)
1. Single mode, MPE On (`Poly`). Set VOICE **Unison = `4`** (4 voices per note) with audible `UniDetune`.
2. Hold **C4 on ch 2** (thick 4-voice stack).
3. Without releasing C4, turn **Unison down to `1`** on the front panel.
4. Send a new **Note-On for C4 on ch 2** (early channel reuse with no prior note-off), then repeat with **E4 on ch 2**.
   - **Pass:** Detuned stack immediately collapses to a single voice (3 surplus voices release cleanly); after releasing ch 2, complete silence (zero orphaned voices).

### Test 5.7 — Interleaved RPN / NRPN Stale-RPN Guard (`AUD-06`)
1. Single mode, MPE On, `CC/NRPN Rx On`. Watch Settings `5/35 MPE`.
2. Send `MCM(ch 1, 5)` (`B0 65 00 B0 64 06 B0 06 05`) → screen shows `Lower*`, `5*`.
3. Send an NRPN patch edit on ch 1 (e.g., Unison = 1: `B0 63 00 B0 62 03 B0 06 01`).
4. Send **only** `CC 101 = 0` followed by `CC 6 = 12` (`B0 65 00 B0 06 0C`) — *without* `CC 100 = 6`.
   - **Pass:** `5/35 MPE` stays at `Members 5*` (does **not** jump to `12*`).

### Test 5.8 — Single ↔ Multi Idle-Voice Rotation (`AUD-10`)
1. Single mode, MPE On, patch with audible `Diverge = 127` and short release. Play and release 4+ notes on ch 2, waiting for full silence between notes.
2. Switch to **Multi** mode: Part A `MPE Off`, Part B `MPE On` (`Zone Lower 5`).
3. Play 6 spaced notes on ch 2 (waiting for silence after each release).
   - **Pass:** Consecutive notes exhibit slightly different Diverge detuning (rotating through Part B's voices 8–15 rather than retriggering one pinned voice).

### Test 5.9 — Heavy 8/16-Voice MPE Burst With OLED on `5/35 MPE` (`AUD-11`, `AUD-12`, `AUD-13`, `AUD-14`)
1. Leave the Summit display open on Settings **`5/35 MPE`** (exercises `mpe_ui_poll` caching).
2. From Push 3 / Ableton Live or a dense MPE controller over **USB**, mash 8–16 simultaneous notes with continuous pitch bend (±48 st), pressure, and CC 74 Slide for 30–60 seconds (both Single 16-voice and Multi 8+8-voice).
3. Release all notes.
   - **Pass:** Responsive per-note bend/pressure/Slide with no sluggish UI, no dropped notes, no zipper glitches, and **complete silence** on release.

### Test 5.10 — Note-On Aftertouch Steal Race & Master-Channel Pressure (`AUD-11`, `AUD-17`)
1. Route `AftTouch → Filter Cutoff` (high depth, filter closed at rest) on an MPE patch.
2. **Steal race (`AUD-11`):** Hold 8 voices (Multi) or 16 voices (Single) at **pressure = 127** (bright). Rapidly trigger new notes on other channels preceded immediately by **pressure = 0** so voices are stolen while `fpga_queue` is active.
   - **Pass:** Stolen voices start dark cleanly with no ~8 ms bright attack blip.
3. **Master held pressure (`AUD-17`):** Set `Zone Lower 5`, Global Ch `10`. Play and release a note on ch 10 (unbound). Now hold **master channel pressure = 100** on ch 1, then play notes on **ch 1**.
   - **Pass:** Every master-channel note starts immediately bright (at pressure 100) from the very first millisecond, not ramping up from dark.

### Test 5.11 — MPE Off → On Broadcast `0x60` Handoff (`AUD-08`, `AUD-13`)
1. Route `ModWheel → Filter Cutoff` (filter closed at rest). Start with VOICE `MPE Off`.
2. Rapidly sweep master Mod Wheel (CC 1) up and down while toggling VOICE `MPE` **On**, then immediately hold two member notes: ch 2 with CC 74 = `127` and ch 3 with CC 74 = `0` (master CC 1 = `0`).
   - **Pass:** Ch 2 stays bright and ch 3 stays dark — no trailing queued broadcast `0x60` clobbers per-voice Slide.

### Test 5.12 — DIN Running Status + 24 PPQN Clock + Interleaved SysEx (`AUD-07`)
1. Connect controller/sequencer over **DIN MIDI** (at moderate MPE density well within 31,250 baud).
2. Enable 24 PPQN MIDI clock (`0xF8`) and play expressive 4-note MPE chords with running status (and occasional SysEx traffic on the bus).
   - **Pass:** Clean per-note bend/pressure/Slide and zero stuck notes on release.

---

## Stage 6: Capturing Evidence If Any Issue Occurs

If you observe a stuck note, dropped note, or glitch during Stage 5, capture the exact MIDI stream so it can be replayed in the Unicorn simulator ([hardware.md](hardware.md#recording-midi)):

```bash
.venv/bin/python -I tools/midirec.py list
```

```bash
.venv/bin/python -I tools/midirec.py record --marker --port "Push" --port "Hapax" --port "Summit"
```

Press **Enter** to drop a `# marker` right when the issue happens, and **Ctrl-C** to stop. Note the printed log path (`work/capture/rec-….log`) and SHA-256 (never commit files in `work/`).

---

## Stage 7: Record the Session in `docs/hardware-log.md`

After completing Stages 1–5, add a new top row to [docs/hardware-log.md](hardware-log.md) recording the exact commit, SHA-256, tool used, `hwrig` stage scores, and Stage 5 manual results:

```markdown
| YYYY-MM-DD | `refactor/audit-v2` (`1da5882`) | `5c4097862631929c2cc86c7fc3cf858cce80c22c34b1fbc5c76c99d70e005b27` (MPE v1.2 audit-v2, 8,936 messages) | `tools/flash.py` | ok: boot `MPE3 Ver 126.778`, identity 2126 | Rig USB & DIN: stage 2 57/57, stage 3 68/68 (B1 0/300), stage 4 6/6; Stage 5 audit-v2 checks 5.1–5.12 pass. Log: `work/flash-audit-v2-YYYY-MM-DD.log` |
```

### Returning to Stock Firmware (Optional)

At any time, restore stock Novation firmware 2.2 via Novation Components or:

```bash
.venv/bin/python -I tools/flash.py flash firmware/summit-firmware-2.2-build2121.syx --log "work/flash-stock-$(date +%F).log"
```
