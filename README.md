# Uxn for SolarOS

Run Varvara 79K ROMs on SolarOS devices with executable PSRAM and native-module
support. Artifacts are available for ESP32-S3, ESP32-P4 and ESP32-S31. Install
either runner from a compatible SolarOS module catalog.

- `pkg install uxn` installs the graphical runner for devices with a display.
  Run `uxn /sdcard/roms/app.rom` or open a `.rom` file from Files.
- `pkg install uxncli` installs the console runner. Run
  `uxncli /sdcard/roms/app.rom` from any shell, including UART, USB CDC, or Telnet.

The [Uxn manual](doc/uxn.md) covers installation, controls, ROM file access, and
session behavior.

## Build

Place this checkout beside a compatible `solar_os` checkout. Use CMake 3.18 or
later, Python 3.11 or later, and the target firmware's toolchain with
`xtensa-esp32s3-elf-gcc` or `riscv32-esp-elf-gcc` on `PATH`. Both packages use the same runner source and
SolarOS native component builder. The builder validates imports, relocations,
and the lifecycle manifest.

```sh
cmake -S packages/uxn -B build/uxn
cmake --build build/uxn --target elf
cmake -S packages/uxncli -B build/uxncli
cmake --build build/uxncli --target elf
```

The default target is ESP32-S3. Pass `-DIDF_TARGET=esp32p4` or
`-DIDF_TARGET=esp32s31` with a separate build directory for each RISC-V target.

Pass `-DSOLAROS_FIRMWARE_PROJECT_DIR=/path/to/solar_os` if the firmware checkout
is elsewhere. The outputs are `build/uxn/solaros_native_uxn.app.elf` and
`build/uxncli/solaros_native_uxncli.app.elf`. For manual installation, copy them
to `modules/apps/uxn.elf` and `modules/apps/uxncli.elf` on the storage volume.

To include both packages in a signed SolarOS CID catalog, pass
`--module-root ../solaros-uxn/packages` to CID's `deploy_modules.sh`.

## Tests

Run `make -C tests test` with a host C compiler. The adapter test uses public
headers from the sibling firmware checkout. Set `SOLAROS_FIRMWARE_PROJECT_DIR`
to an absolute path if needed. The core tests use ROM fixtures assembled from
the included Uxntal test sources.

## Source and licenses

The initial source matches SolarOS commit `95a859b58` on `beta`.
SolarOS code retains its [Apache 2.0 notice](LICENSE.md). The vendored
[Uxn core](src/vendor/uxn/uxn_core.h) retains the upstream license.
The [vendoring notes](src/vendor/uxn/README.solaros.md) describe the source and
local changes.
