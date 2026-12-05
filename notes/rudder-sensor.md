# Rudder sensor (Simrad RF300)

Built only with `CONFIG_N2K_RUDDER_LOCAL=y`. The driver is
`main/sensors/rudder_sensor.c`, which measures the signal frequency on a
capture GPIO.

**Signal chain:** RF300 → sense resistor → RS485 screw terminal → RS485
receiver → capture GPIO.

**Sensor:** 3400 Hz is amidships, and each degree is 20 Hz, so ±45° spans
2500-4300 Hz.

## Why RS485

On the 4.3B the LCD uses every free pin. The RS485 receiver is already a
comparator with hysteresis (±200 mV, differential), on an accessible terminal,
so no comparator chip is needed.

## Biasing

If the sense resistor is connected to A, bias B to half of A's voltage swing
with a resistor divider. That gives the best noise immunity and the cleanest
signal.

## ESP32-S3-RS485-CAN

The RS485 port on this board is isolated from the rest of the board. A and B
are measured against the port's own isolated ground, not the board's. Tie that
isolated ground to the sensor circuit, and return the bias divider to it.

**TODO:** this wiring has not been tried on the RS485-CAN board yet.

## Demo mode

`N2K_RUDDER_LOCAL_DEMO` sweeps a simulated angle instead of reading the sensor.
It exercises the transmit path and the gauge without any sensor attached.
