# Uxn core provenance

SolarOS vendors the Uxn console core from:

- Project: Uxn (Uxncli, the Varvara 79K console emulator)
- Upstream: https://git.sr.ht/~rabbits/uxn
- Retrieved: 2026-12-13
- License: © 2021-2026 Devine Lu Linvega, Andrew Alderwick, Andrew Richards,
  Eiríkr Åsheim, Sigrid Solveig Haflínudóttir. The notice at the top of
  `uxn_core.h` is the upstream license.

`uxn_core.h` adapts the interpreter, device dispatch and devices from
upstream `uxncli.c` and `uxn2.c`. The local changes are:

- `main()` moved to the integrating module ([src/main.c](../../main.c)).
- stdio, dirent and time calls are routed through the `uxn_platform.h` seam;
  a port implements that seam and includes `uxn_core.h` from exactly one
  translation unit. Stateful File-device calls carry the device id (0 or 1)
  so both Varvara File devices keep independent open states.
- Boot clears the base RAM, devices, stack pointers and event vectors.
  The loader reports I/O errors and checks the ROM's bank range. Expansion
  banks are allocated on first use and released on exit. Untouched banks
  read as zero.
- Directory listings read one entry at a time through the seam instead of
  holding a `DIR *`, composing the same Varvara listing bytes (including the
  79K tab separator). Entry sizes are measured against the listed directory.
- The Screen device keeps upstream layering, blend tables and sprite auto
  advance. Its two layers share four bits per pixel, with 8-pixel margins.
  The composited frame uses two bits per pixel. The core retains existing
  buffers on a failed resize and requests redraws for changed pixels and
  palettes. Screen sizes are clamped to 1024.
- File reads without a prior name write report zero instead of dereferencing
  a NULL path. A missing file or exhausted stream continues to return zero
  until the guest sets its name again or starts writing.
- The upstream per-Console-event Datetime cache is elided; each DEI takes a
  fresh platform snapshot.
- `uxn_cli_args` exposes upstream's Console ARG/EOA/END argv framing, and
  `uxn_cli_frame`, `uxn_cli_button`, `uxn_cli_key` and `uxn_cli_mouse` drive
  the Screen, Controller and Mouse vectors from the module's event loop.
- The interpreter polls the platform between instruction batches so the
  foreground worker can suspend or close while a vector is running.
- The Audio device implements the four Varvara voices (pages 0x30-0x60)
  over unsigned 8-bit mono samples in the base RAM bank. A pitch write
  starts or replaces a note; the sample loops until the ADSR envelope
  finishes, or plays once with the 0x80 pitch bit, as the Varvara spec
  describes. The pitch-to-rate mapping and the base rate are emulator
  choices (upstream's reference emulator omits audio): pitch 60 plays one
  sample byte per output frame, each semitone scales the rate by
  2^(1/12), and the rate comes from the platform's render callback. The
  module renders blocks through `uxn_audio_render` on the synth worker
  under the host mutex; the VM thread guards channel mutations and reads
  with `uxn_platform_audio_lock`. Note-end vectors are marshaled to the
  module event loop through `uxn_cli_audio` — the interpreter is not
  reentrant. A Battery device would conflict with Datetime and is not
  implemented.
- Reads of the `uxn-test` fixtures in [tests/uxn_core_test.c](../../../tests/uxn_core_test.c) must match
  the upstream `uxncli` oracle byte for byte, and the Screen fixture asserts
  hand-computed fill, pixel, sprite, blend and auto-advance results.
