#pragma once

/* The autopilot backend's hook into the NMEA 2000 bridge (n2k_module.h).
 * C++ only; the rest of the firmware uses autopilot.h. */

#include "n2k_module.h"

extern const n2k_module_t ap_bus_module;
