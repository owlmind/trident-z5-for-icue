# Feasibility findings (December 2026)

Question: can CORSAIR iCUE control the RGB lighting of G.SKILL Trident Z5 RGB
(DDR5) memory through a plugin? **Yes, with two parts and some unknowns.**
Items marked **(guess)** are not verified on real hardware yet.

## 1. iCUE side: an unofficial device-plugin interface exists

- Corsair's public **iCUE SDK** (`CorsairOfficial/cue-sdk`) only lets
  programs control *Corsair* devices. It cannot add new devices.
- Corsair's own third-party support (ASUS, MSI, Gigabyte, Govee, Nanoleaf…)
  runs through "Plugins and Integrations" built with each partner's SDK; the
  partner decides what is controllable
  ([Corsair help article](https://help.corsair.com/hc/en-us/articles/38074254788625-Understanding-Non-CORSAIR-Device-Compatibility-with-iCUE)).
  G.SKILL is not one of them.
- Those integrations are DLLs in `<iCUE>\plugins\<name>\`. Their interface
  is undocumented but was reverse-engineered by
  [CUEORGBPlugin](https://github.com/expired6978/CUEORGBPlugin) (iCUE 4) and
  re-checked for **iCUE 5.52** by
  [msi-gpu-for-icue](https://github.com/derdiggn/msi-gpu-for-icue), which ships
  a working native plugin for MSI GPUs. Four exports
  (`CorsairPluginGetAPIVersion`, `…GetFeatures`, `…GetInstance`,
  `…FreeInstance`), a 0x98-byte function table, `DeviceInfo`/`DeviceView`
  structs with pictures and SVG LED zones.
- iCUE only loads plugin DLLs whose Authenticode signature Windows trusts
  (any trusted signer, not necessarily Corsair). A one-time local
  certificate works; iCUE itself is not modified.
- Third-party plugins run inside `iCUEDevicePluginHost.exe` **as the
  logged-in user, not elevated**.
- LED ids: for API 0x66–0x6A iCUE translates `(group << 16) | n` through an
  internal table. Group 3 (GPU zones 1..50) is known to work. **A DRAM group
  and DRAM device type have not been identified (guess: they exist, as
  iCUE shows Corsair DRAM).** Confirmed on hardware (Dec 2026): `DeviceType=3` (motherboard) works
  outside Murals; type 4 (GPU) only worked under Murals. The id table in
  iCUEDevicePluginHost.exe has groups 0 keyboard, 1 mouse (10), 2 motherboard
  (100), 3 GPU (50) and no DRAM group. Type 3 + group 2 broke lighting on
  hardware, so 0.1.6 went back to type 3 + group 3.
  Keyboard type 1 with group 0 ids from 267 (like CUEORGBPlugin) gave lighting
  layers and per-LED selection; with identical ids on both DIMMs iCUE applied
  edits to both, so 0.1.7 gives each DIMM its own 12-id block (default).
- Risk: Corsair can change this interface in any iCUE update.

## 2. Memory side: ENE SMBus controller

- Trident Z5 RGB lighting is driven by an **ENE** RGB controller on the
  DIMM, reached over the motherboard SMBus (the same bus as the SPD
  EEPROM). OpenRGB controls it with its "ENE SMBus DRAM" driver
  (GPL-2.0-or-later), which this project ports.
- Protocol (from OpenRGB): select a 16-bit register by an SMBus word write
  to command 0x00 (byte-swapped), read at command 0x81, write at 0x01,
  block-write at 0x03. Firmware string at 0x1000, config table at 0x1C00
  (LED count at offset 2), direct-mode switch 0x8020, apply 0x80A0, direct
  colours at 0x8000 (v1) or 0x8100 (v2), stored R,B,G.
- Unmapped modules all sit at 0x77; OpenRGB "remaps" them one by one to
  0x70–0x76 etc. through registers 0x80F8/0x80F9 on every scan.
- Confirmed on hardware (Dec 2026): Trident Z5 RGB reports ENE firmware
  `AUDA0-E6K5-0101` (the v2 register set, colours at 0x8100) and 8 LEDs
  per stick.
- SMBus access on Windows needs a kernel driver. OpenRGB 1.0 switched to
  **PawnIO** (signed driver, signed SMBus modules for Intel i801 and AMD
  PIIX4). Opening it needs administrator rights.
- Everyone sharing the bus (iCUE for Corsair DRAM, HWiNFO, OpenRGB) uses the
  global mutex `Global\Access_SMBUS.HTP.Method`; we do too.

## 3. Safety

- OpenRGB has many reports of DDR5 trouble: modules disappearing after a
  rescan or sleep, and in bad cases corrupted SPD data and machines that
  no longer POST ([meta issue #4934](https://gitlab.com/CalcProgrammer1/OpenRGB/-/issues/4934)).
  G.SKILL Trident Z5 kits show up in such reports
  ([#4111](https://gitlab.com/CalcProgrammer1/OpenRGB/-/issues/4111),
  [#4582](https://gitlab.com/CalcProgrammer1/OpenRGB/-/issues/4582)).
- Mitigations in this code: lighting writes are **off by default**; no
  remap unless `AllowRemap=1`; unknown ENE firmware is rejected; the
  controller's "save to flash" is never used; only the SMBus addresses of
  ENE DRAM controllers are touched (0x30–0x37, the DDR5 PMIC range
  0x48–0x4F and SPD 0x50–0x57 are blocked in the driver; OpenRGB's 0x4F is
  dropped for that reason); the shared SMBus mutex is held from each
  register-pointer write to the data access it selects, and a failed pointer
  write sends no data; a stick that keeps failing gets no more writes until
  it answers a read-only probe again; only LEDs that changed are rewritten.
- Remaining risk: even a read needs a register-pointer write to the ENE
  controller. Having a way to recover (CMOS clear, a second RAM kit) before
  the first test is sensible.

## 4. Options considered

| Option | Verdict |
| --- | --- |
| Plugin talks to SMBus itself | Not possible: plugin host is not elevated. |
| Plugin as an OpenRGB SDK client (like CUEORGBPlugin) | Works today with no SMBus code of ours, but OpenRGB must run all the time and it fights other software for the bus. Good fallback. |
| **Plugin + small SYSTEM service over a named pipe (chosen)** | Self-contained; the service exposes only "set colours of DIMM n"; same pattern Corsair uses for its own plugins. |
| SignalRGB / G.SKILL Trident Z Lighting Control | Separate apps; not iCUE. |
