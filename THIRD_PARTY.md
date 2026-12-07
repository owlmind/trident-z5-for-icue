# Third-party code and references

| Source | License | Used for |
| --- | --- | --- |
| [OpenRGB](https://gitlab.com/CalcProgrammer1/OpenRGB) (`Controllers/ENESMBusController`, `i2c_smbus/Windows/i2c_smbus_pawnio.cpp`) | GPL-2.0-or-later | ENE register map, detection and remap sequence (`src/service/ene_dram.*`), PawnIO SMBus call packing (`src/service/smbus_pawnio.cpp`). Ported, not copied verbatim. |
| [derdiggn/msi-gpu-for-icue](https://github.com/derdiggn/msi-gpu-for-icue) | GPL-2.0-or-later | iCUE 5 plugin ABI header (`src/plugin/cue_plugin_abi.h`), plugin life cycle and structure filling, local-certificate signing approach in `install.ps1`. |
| [expired6978/CUEORGBPlugin](https://github.com/expired6978/CUEORGBPlugin) | MIT | Original reverse engineering of the iCUE plugin interface (via msi-gpu-for-icue). |
| [PawnIO](https://pawnio.eu) / PawnIO.Modules | PawnIOLib LGPL-2.1+, modules per their repository | SMBus access driver. Not bundled: installed separately, loaded at run time. |

This project is distributed under GPL-2.0-or-later (see `LICENSE`).
It is not affiliated with, endorsed by or supported by Corsair or G.SKILL.
