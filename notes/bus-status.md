# Bus status indicator

The header line reports what the device can actually tell about its
connection:

| Reading | Meaning |
| --- | --- |
| `offline` | The bridge did not start, or the CAN port failed to open |
| `bus off` | Controller in bus-off; recovery requested |
| `no response` | Frames go out, nothing acknowledges them: unplugged drop cable, or no terminator |
| `claiming address` | Bus is healthy, ISO address claim still in progress |
| `online (addr N)` | Address claimed, controller error-active |

The reading comes from the CAN controller's error state, rather than from
waiting for received traffic to stop. A node alone on the wire leaves
error-active within a few transmit attempts. A quiet but healthy bus, on the
other hand, may send nothing for a minute between heartbeats.

A *fault* is held for three seconds before a better reading is believed,
because a disconnected bus cycles through bus-off and recovery continuously
and would otherwise flicker.

Claiming an address is not held. It happens once at startup, finishes in about
a quarter of a second, and never oscillates.
