# Uxn

Uxn is an external foreground app for ESP32-S3 devices with PSRAM. It runs [Varvara](https://wiki.xxiivv.com/site/varvara.html) 79K ROMs through the vendored upstream Uxn core. Two runners share one core: `uxn` attaches a Screen, Controller and Mouse for graphical ROMs on devices with a display, and `uxncli` runs the same ROMs against the shell's console with no Screen device. No ROM images are bundled.

## Quick reference

```text
pkg install uxn
uxn /sdcard/roms/nx.uxn
pkg install uxncli
uxncli /sdcard/roms/nx.uxn
session create uxn display0 /sdcard/roms/nx.uxn
```

## Installation and launch

Install from a compatible module catalog with `pkg install uxn` (graphical runner) or `pkg install uxncli` (console runner), or copy the built ELFs to `modules/apps/uxn.elf` and `modules/apps/uxncli.elf` in the preferred storage volume. Files opens `.rom` files with the graphical runner. ROM paths can be relative to the launching shell's current directory.

You can also launch an ELF directly:

```text
load /sdcard/solaros_native_uxn.app.elf /sdcard/roms/nx.uxn
```

## Screen

At boot the graphical runner reports the host display size to the ROM, for example 480×320 on color QEMU. Smaller guest screens are centered at their original size. Larger screens are scaled down to fit, with the pointer mapped into the same rectangle. ROMs can resize the screen and change the four-color palette while running. The maximum guest size is 1024 pixels per axis.

## Controls

Keyboard text is delivered to the Varvara Controller device, matching upstream `uxn2`: printable characters go to `Controller/key`, and Enter is delivered as carriage return (`\r`). Modifier chords are reported through the Controller button byte: Ctrl is bit 0 (`0x01`), Alt is bit 1 (`0x02`), Shift is bit 2 (`0x04`), and Home is bit 3 (`0x08`); a bare modifier press or release is also delivered. Note that the OS session switcher consumes Alt chords, so ROMs that offer both should be driven through Ctrl chords.

On displays with pointer support the ROM receives absolute pointer moves and button presses through the Mouse device, enabling tap targets and menus in ROMs such as the graphical editor.

Launch `uxn --gamepad file.rom` to use Z and X as held Varvara A and B buttons. Use the arrow keys for the D-pad. This lets you use chords like X+Right in Potato while keeping SolarOS session switching shortcuts available.

A ROM exits by setting `System/state`; the session then returns to the terminal. Closing the session releases the display for the next foreground app.

## Files

Both runners implement independent Varvara File devices at ports 0xa0 and 0xb0. The launching directory defines the guest workspace. A launch from a volume root or without a working directory uses the ROM's directory. File paths stay inside that workspace and its volume. Writes honor `.File/append`, and directory listings use the upstream 79K byte layout.

## Console runner

`uxncli` requires only PSRAM and runs from any shell, including UART, USB CDC, and Telnet. With no Screen device attached, ROMs that support both front-ends select their console interface, and Console output writes to the shell's byte stream. This is the runner for command-line style ROMs and for driving ROMs from scripts.

## Sessions and state

Session switching retains the guest's Uxn RAM, devices, and stacks. Display and input are released while suspended and reclaimed on resume. The VM uses one 64 KiB base bank. Extra banks live in PSRAM and are allocated as the ROM loads or writes to them, up to 16 banks total.

The emulated devices are System, Console, File, Datetime, Screen, Controller, Mouse, and Audio. Battery is unavailable.

The Audio device drives the four Varvara voices through the foreground synth service. The synth session opens on the first pitch write and closes on suspend or exit, so ROMs that never touch audio hold no audio output. A voice plays unsigned 8-bit mono samples from the base RAM bank. Pitch 60 plays one sample byte per output frame, and each semitone scales the rate by 2^(1/12); the sample rate follows the device's default output. The sample loops until the ADSR envelope finishes, or plays once with the 0x80 pitch bit. The console runner never opens a synth session, so audio writes stay silent there.

See the [module build instructions](../README.md#build) and the [SolarOS foreground app contract](https://github.com/nilseuropa/solar_os/blob/main/doc/manual/native-app.md).
