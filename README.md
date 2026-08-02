# i-BUS to FrSky S.Port bridge

Experimental firmware for a **Seeed Studio XIAO ESP32-C3** that translates a
FlySky i-BUS RPM sensor into FrSky S.Port telemetry.

The initial target is the **FlySky FS-CPD02 optical RPM sensor** connected to a
FrSky X4R receiver. The bridge polls the CPD02 as an i-BUS master, decodes its
RPM value, and answers the X4R as a standard FrSky S.Port RPM sensor.

> [!CAUTION]
> The protocol implementation builds and runs, but the complete electrical
> bridge has not yet been validated on both live buses. ESP32-C3 GPIOs are not
> 5 V tolerant. Do not connect receiver or sensor telemetry lines directly to
> the XIAO.

## Architecture

```text
FS-CPD02              XIAO ESP32-C3                  FrSky X4R
┌──────────┐  i-BUS   ┌────────────────┐  S.Port    ┌─────────┐
│ RPM      │◀────────▶│ poll + decode  │◀──────────▶│ receiver│
│ sensor   │          │ translate RPM  │            │         │
└──────────┘          └───────┬────────┘            └────┬────┘
                              │ USB diagnostics          │ RF
                              ▼                          ▼
                            computer                 XJT module
```

## What it implements

- i-BUS half-duplex UART at 115200 baud, 8N1.
- Automatic scan of i-BUS sensor addresses 1–15.
- Detection of i-BUS RPM sensor type `0x02`.
- Periodic two- or four-byte RPM measurement polling.
- FrSky S.Port at 57600 baud, 8N1, inverted.
- S.Port physical sensor poll ID `0xE4`.
- S.Port application ID `0x0500` (RPM).
- FrSky checksum generation and byte stuffing.
- Stale RPM values become zero after one second.
- Human-readable diagnostics over USB at 115200 baud.

## Pin assignment

| Function | XIAO label | ESP32-C3 GPIO |
|---|---:|---:|
| i-BUS TX | D6 | 21 |
| i-BUS RX | D7 | 20 |
| S.Port TX | D3 | 5 |
| S.Port RX | D2 | 4 |

The separate TX and RX pins for each bus are intended to meet at an external
protected one-wire interface. That interface must provide voltage protection,
prevent contention, and release the telemetry line whenever the C3 is not
transmitting.

## Recommended i-BUS electrical interface

A series resistor by itself does not provide dependable level conversion. The
firmware is configured for the following two-NPN-transistor interface, which
keeps both C3 pins at 3.3 V logic levels:

```text
                        CPD02 V+ (4.0-8.4 V)
                                  │
                                4.7k
                                  │
CPD02 signal ─────────────────────●──────── collector Q1
                                  │                    emitter ── GND
                                  │
                                 22k
                                  │
                               base Q2
                                  │
                           emitter Q2 ── GND
                                  │
                       collector Q2 ───── D7 / GPIO20 (i-BUS RX)
                                  │
                                 10k
                                  │
                                 3V3

D6 / GPIO21 (i-BUS TX) ── 4.7k ── base Q1
                                      │
                                    100k
                                      │
                                     GND
```

Q1 and Q2 can be common small-signal NPN transistors such as a **2N3904**,
**BC547**, or **2N2222**. Be careful: their physical pin orders differ between
parts and manufacturers.

- Q1 is an open-collector transmitter: it can pull the i-BUS line low but
  releases it at all other times.
- Q2 translates the incoming bus level to a 0-3.3 V receive signal.
- The 4.7 kΩ pull-up establishes a defined idle-high i-BUS line.
- All grounds must be connected together.
- The transistor stages invert both directions, so the firmware applies RX and
  TX inversion inside ESP32-C3 UART1.

If the powered CPD02 already provides a strong internal signal-line pull-up, the
external 4.7 kΩ pull-up may prove unnecessary. Retain it for the first bench
build unless measurement shows an unexpectedly low effective resistance.

## Build

Install [PlatformIO](https://platformio.org/), then run:

```sh
pio run
```

Upload to a connected XIAO ESP32-C3:

```sh
pio run -t upload
pio device monitor --baud 115200
```

If several serial devices are attached, select the C3 explicitly:

```sh
pio run -t upload --upload-port /dev/cu.usbmodem101
pio device monitor --port /dev/cu.usbmodem101 --baud 115200
```

## Safe first test

The default build contains:

```ini
-DENABLE_SPORT_TX=0
```

It can therefore be flashed and monitored over USB without driving the X4R
S.Port line. The firmware will scan i-BUS addresses and report any detected
sensor and RPM readings.

Typical output before a sensor is attached:

```text
STATUS ibus=scanning addr=0 rpm=stale/0 queries=388 frames=0 crc=0 \
sport_polls=0 sport_replies=0 sport_tx=OFF
```

When USB powers the C3, do not simultaneously connect an external 5 V supply to
the XIAO 5V pin. A small sensor may be powered temporarily from the USB-derived
5V pin for bench testing, but disconnect that lead before adding receiver/BEC
power. All devices must share a common ground.

## Enable S.Port replies

Only after a suitable protected S.Port interface has been wired and checked,
change the build flag in `platformio.ini` to:

```ini
-DENABLE_SPORT_TX=1
```

The bridge then listens for `7E E4`, waits 400 microseconds, sends an escaped
eight-byte S.Port RPM frame, and releases its transmit pin immediately.

## Current status

- [x] Firmware builds for the XIAO ESP32-C3.
- [x] USB diagnostics verified on hardware.
- [x] i-BUS and S.Port protocol framing implemented.
- [ ] CPD02 i-BUS polling verified through the final level interface.
- [ ] S.Port replies verified with an X4R through the final level interface.
- [ ] Electrical interface schematic documented and validated.

Contributions, captures from other i-BUS sensors, and hardware-interface test
results are welcome.

## Licence

MIT. See [LICENSE](LICENSE).
