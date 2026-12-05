#pragma once

/**
 * Bus modules: optional features that talk to other devices on the bus.
 *
 * The bridge owns the NMEA 2000 stack and the one task that may touch it --
 * tNMEA2000 is not thread-safe, so every send has to happen there. A feature
 * that needs to send as well as listen (the autopilot page, for one) plugs in
 * here rather than adding cases to the bridge: it declares the PGNs it uses
 * and gets called from the bridge's task for each received message and on
 * every service loop. Anything another task wants sent is queued by the
 * module and sent from on_tick().
 *
 * C++ only: the callbacks take the library's own types.
 */

#include <stdint.h>

#include "N2kMsg.h"

class tNMEA2000;

typedef struct {
    const char *name;

    /* PGNs this module transmits and receives, each list ending in 0. Merged
     * into the node's PGN list (PGN 126464). NULL for none. */
    const unsigned long *tx_pgns;
    const unsigned long *rx_pgns;

    /* Every received message, from the bridge's task, before the bridge's own
     * decoders see it. Returns true to keep the message from them -- used to
     * stop the autopilot's echo of a PGN being read as the sensor's. */
    bool (*on_msg)(tNMEA2000 &bus, const tN2kMsg &msg);

    /* Called on every service loop (N2K_SERVICE_PERIOD_MS), from the bridge's
     * task: the place to send. */
    void (*on_tick)(tNMEA2000 &bus, int64_t now_us);
} n2k_module_t;
