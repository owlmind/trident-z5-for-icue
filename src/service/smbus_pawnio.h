// SPDX-License-Identifier: GPL-2.0-or-later
//
// SMBus access on Windows through PawnIO (https://pawnio.eu), the signed
// kernel driver OpenRGB 1.0 and LibreHardwareMonitor use. PawnIO itself is
// installed by its own setup; this file loads PawnIOLib.dll at run time and
// the signed SMBus modules (SmbusI801.bin, SmbusPIIX4.bin from
// PawnIO.Modules) from tz5svc.exe's folder.
//
// Opening PawnIO needs administrator rights, which is why this runs in the
// tz5svc service and not in the iCUE plugin.
#pragma once

#include "dimm_service.h"

#include <string>
#include <vector>

namespace pawnio {

// Opens every DRAM-capable SMBus controller PawnIO supports on this PC:
// Intel i801, AMD PIIX4 port 0. `log` receives one line per attempt.
std::vector<NamedBus> OpenDramBuses(std::string* log);

} // namespace pawnio
