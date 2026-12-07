# Trident Z5 RGB for iCUE

Control the RGB lighting of **G.SKILL Trident Z5 RGB** (DDR5) memory from
**CORSAIR iCUE 5**, as regular iCUE devices (effects, Lighting Link,
Murals), without G.SKILL's software or OpenRGB running.

> **Status: 0.1.9. Version 0.1.7 was tested on one PC** (2× Trident Z5 RGB,
> AMD board with PIIX4 SMBus, iCUE 5): lighting layers, per-LED and
> per-stick control, Murals. The reliability changes of 0.1.8 and 0.1.9 have
> not been run on hardware yet. Unofficial; not
> affiliated with Corsair or G.SKILL. It uses an undocumented iCUE
> interface and writes to the memory modules' RGB controller over SMBus.
> Read [docs/research.md](docs/research.md) section 3 (Safety) first.

## How it works

```
iCUE 5 ──loads──▶ TridentZ5ForIcue.dll          (iCUE plugin, runs as you)
                        │  named pipe \\.\pipe\tz5-icue-v1
                        ▼  "set colours of DIMM n" only
                  tz5svc.exe                     (Windows service, LocalSystem)
                        │  PawnIO SMBus (i801 / PIIX4), shared SMBus mutex
                        ▼
                  ENE RGB controller on each Trident Z5 DIMM
```

The plugin cannot touch SMBus itself because iCUE runs third-party plugins
without administrator rights, hence the small service. Background, sources
and open questions: [docs/research.md](docs/research.md).

## Safety defaults

- **Lighting writes are off** after install (`EnableWrites=0`): the service
  finds the DIMMs and iCUE shows them, but nothing is written.
- No address remap unless `AllowRemap=1`. Unknown controller firmware is
  rejected unless `AllowUnknownFirmware=1`.
- Never saves to the controller's flash; when iCUE or the service stops,
  the DIMMs go back to their own stored effect.
- Only ENE controller addresses are touched. SPD EEPROM/hub (0x50–0x57),
  DDR5 PMIC (0x48–0x4F) and DDR4 SPD page/protect (0x30–0x37) addresses are
  blocked in the driver itself.
- Every ENE register access holds the shared SMBus mutex from the
  register-pointer write to the data access, so another program cannot
  redirect it, and a failed pointer write sends no data.
- A stick that stops answering gets no more writes; the service checks it
  again every few seconds with reads only. After sleep or hibernate it puts
  the sticks back in direct mode and rewrites the last frame.

## Install (Windows 10/11 x64, iCUE 5)

1. Install **PawnIO** from <https://pawnio.eu> and download `SmbusI801.bin`
   (Intel) and/or `SmbusPIIX4.bin` (AMD) from the PawnIO.Modules release.
2. Close G.SKILL Trident Z Lighting Control, OpenRGB and SignalRGB.
3. Put the modules next to `install.ps1` in the package folder, then in an
   **elevated** Windows PowerShell:
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File .\install.ps1
   ```
4. Check detection (no lighting writes):
   ```powershell
   & "$env:ProgramFiles\TridentZ5ForIcue\tz5svc.exe" --scan
   ```
   Note the firmware string and LED count it prints.
5. Only if the scan looks right: one short hardware test, then enable writes.
   ```powershell
   & "$env:ProgramFiles\TridentZ5ForIcue\tz5svc.exe" --demo FF0000   # red for 5 s
   ```
   Set `EnableWrites=1` in `%ProgramData%\TridentZ5ForIcue\service.ini`,
   `Restart-Service TridentZ5ForIcue`, start iCUE.
   (`--demo` refuses to run while the service itself writes, that is with
   `EnableWrites=1`; `Stop-Service TridentZ5ForIcue` first. `--scan` is
   always safe to run.)

Logs: `%ProgramData%\TridentZ5ForIcue\service.log`,
`%LOCALAPPDATA%\TridentZ5ForIcue\plugin.log`. Uninstall: `uninstall.ps1`.

## Build

Windows (release): Visual Studio 2022, "Desktop development with C++":
```powershell
cmake -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release
```
Linux (tests of the portable core, and a MinGW cross-compile check):
```sh
cmake -B build && cmake --build build && ./build/tz5_tests
cmake -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake && cmake --build build-win
scripts/package.sh build-win   # -> dist/TridentZ5ForIcue-<version>.zip
```
`tools/make_images.py` redraws the device pictures. GitHub Actions
(`.github/workflows/ci.yml`) runs the tests with sanitizers, the MinGW
cross-compile and the MSVC build on every push and pull request; none of it
touches real hardware.

## Layout

| Path | What |
| --- | --- |
| `src/service/ene_dram.*` | ENE controller driver (ported from OpenRGB) |
| `src/service/dimm_service.*` | Detection, request handling, frame pacing (portable) |
| `src/service/smbus_pawnio.*` | PawnIO SMBus backend (Windows) |
| `src/service/service_main.cpp` | Windows service, pipe server, `--scan/--demo/--console` |
| `src/plugin/*` | iCUE plugin DLL and pipe client |
| `src/common/protocol.*` | Pipe protocol |
| `tests/` | Hardware-free tests with a simulated ENE bus |

## Tested so far

- Trident Z5 RGB reports ENE firmware `AUDA0-E6K5-0101`, 8 LEDs per stick.
- iCUE layout that works best: keyboard type (`DeviceType=1`) with custom-key
  LED ids from 267, 12 ids per stick (see `dist/plugin.example.ini`).
- Not tested yet: Intel boards, 4 sticks, sticks still at address 0x77
  (needs `AllowRemap=1`).

License: GPL-2.0-or-later. See [THIRD_PARTY.md](THIRD_PARTY.md).
