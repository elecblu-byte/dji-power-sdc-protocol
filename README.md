# DJI Power SDC protocol

Reverse-engineering notes on the **SDC port** of DJI Power portable power stations (tested on a **DJI Power 1000 V2**).
The SDC ("Software Defined Connector") port is used by DJI's car chargers, solar chargers, drone fast-charge
cables and the expansion battery. Its four small signal pins carry a serial link that turns out to be
**DJI DUML** over **UART 115200 8N1**, using a command set (`0x5a`) that is not known to existing DUML tooling.

This repository contains what has been decoded so far, sample captures, a decoder, a pcap converter and a
Wireshark dissector.

<p align="center">
  <img src="docs/test-setup-overview.jpg" width="45%" alt="DJI Power 1000 V2 with a tapped SDC plug and an 8-channel logic analyzer">
  <img src="docs/test-setup-sdc-plug.jpg" width="45%" alt="Close-up: SDC plug with the four signal contacts and both power contacts wired out, free SDC socket below">
</p>
<p align="center"><em>Test setup: SDC plug with the four signal contacts (purple) and both power contacts wired out,
a cheap 24 MHz / 8-channel logic analyzer with PulseView, and the accessory side of the cable.</em></p>

> [!WARNING]
> Unofficial, not affiliated with or endorsed by DJI. Everything here is based on observation and may be wrong.
> The SDC power pins carry **32–58.4 V at up to 42 A** (battery voltage). Shorts or bad injected packets can damage
> the power station, your accessory or you, and opening/modifying hardware may void your warranty.
> **Read-only sniffing** is the safe default. Use at your own risk.

## Status

| Topic | Status |
|---|---|
| Physical layer (UART, levels, baud rate) | ✅ confirmed |
| Frame format (DUML v1, CRC8/CRC16) | ✅ confirmed, all captured frames pass CRC |
| Car power outlet adapter (`0x02` / `0x03`) | ✅ main fields decoded (charging direction) |
| 1 kW Super Fast Car Charger (`0x70` / `0x71`) | ✅ main fields decoded, both directions |
| 12 V output cable | ✅ no protocol, identified by a 12 kΩ resistor |
| Wake-up | ✅ station powers on when voltage is applied to the SDC power pins |
| Expansion Battery 2000, drone cables | ❌ no captures yet |
| Signal pin mapping of the connector | ❓ not documented yet |
| ESP32 experiment base ([`firmware/`](firmware/)) | 🧪 v0.1.0, PC-tested against captures, **not tested on hardware yet** |

## Hardware / physical layer

- **Connector:** two large power contacts (+ / −) and **four signal pins** arranged in a diamond between them.
- **Signal levels:** max. 5 V. Use a level shifter or divider for 3.3 V MCUs (ESP32 etc.).
- **UART:** 115200 baud, 8N1, idle high, **two unidirectional lines**: one TX of the station, one TX of the accessory.
  The other two signal pins stayed high in the car adapter captures (presumably detection/ID pins).
- **Polling:** the station is always the master; the accessory answers ~2–4 ms after each request.
- **12 V output cable** (SDC to car socket / XT60): identified by a **12 kΩ resistor** on the signal side, no UART traffic needed.
  The station then outputs 13.6 V / max. 10 A from an internal buck converter (see [Accessory hardware](#accessory-hardware)).
- **Wake-up:** a powered-off station turns on as soon as a voltage is present on the SDC power pins.

### Capturing

A cheap 24 MHz / 8 ch logic analyzer with PulseView is enough. Use **≥ 4 MHz sample rate** (12 MHz used here);
20 kHz is far too slow for 115200 baud. Connect GND to SDC minus, probe the signal pins only.

## Frame format (DUML v1)

Identical to the DUML framing used in DJI drones
([dji-firmware-tools](https://github.com/o-gs/dji-firmware-tools)):

```
55 | len[9:0] + ver[15:10] (LE) | CRC8 | src | dst | seq (LE16) | attr | cmd_set | cmd_id | payload … | CRC16 (LE)
```

| Field | Notes |
|---|---|
| `len` | total frame length incl. header and CRC16; version = 1 |
| CRC8 | over the first 3 bytes, init `0x77`, poly `0x31` reflected (`0x8C`) |
| CRC16 | over everything except the CRC16 itself, init `0x3692`, poly `0x1021` reflected (`0x8408`) |
| `src` / `dst` | low 5 bits = device type, high 3 bits = index |
| `attr` | `0x40` = request (ack wanted), `0x80` = response |
| `cmd_set` | always `0x5a` on the SDC bus so far |

### Addresses seen

| Address | Type / index | Device |
|---|---|---|
| `0xab` | 11 (battery class) / 5 | power station |
| `0x8b` | 11 (battery class) / 4 | DJI Power Car Power Outlet to SDC Power Cable (12–30 V in, 100 W) |
| `0x6c` | 12 / 3 | DJI Power 1 kW Super Fast Car Charger |

Type 11 is "Battery" in the drone DUML tables. Note that the drone battery command set `0x0d` also contains a
"Battery Authentication" command (`0x23`); whether the expansion battery uses it is unknown.

All numbers below are **little-endian**. Offsets are **payload offsets** (byte 0 = first byte after `cmd_id`).
Units marked with `?` are inferred from plausibility checks only.

## Command set 0x5a – car power outlet adapter (`0x8b`)

Cycle: `0x02` every 800 ms, `0x03` 200 ms later.

### `0x02` status – request (station → adapter)

| Offset | Size | Meaning |
|---|---|---|
| 0 | u8 | always `01` |

### `0x02` status – response (adapter → station), 29 bytes

| Offset | Size | Meaning | Unit |
|---|---|---|---|
| 0 | u8 | return code (0 = OK) | |
| 5 | u16 | output voltage (to station) | 0.01 V |
| 7 | u16 | output current | 0.01 A |
| 9 | u16 | input voltage | 0.01 V |
| 11 | u16 | input current | 0.01 A |
| 14 | u8 | active / ready flag | |
| 15 | u8 | power (approx.) | W |
| 17 | u16 | temperature | 0.1 °C |
| 19 | u16 | input voltage, second measuring point | 0.01 V |
| 25 | u16 | unknown, ~750 (limit?) | ? |

### `0x03` control – request (station → adapter), 10 bytes

| Offset | Size | Meaning | Unit |
|---|---|---|---|
| 0 | u8 | always `01` (mode?) | |
| 1 | u16 | station battery voltage | 0.01 V |
| 3 | s16 | station battery current, **+ charging / − discharging** | 0.01 A |
| 5 | u8 | enable 1 (converter on) | |
| 6 | u8 | enable 2 (charging allowed) | |
| 8 | u8 | soft-start ramp | % |

The response starts with a return code and mirrors voltage and flags; the current field differs (meaning unknown).

## Command set 0x5a – 1 kW Super Fast Car Charger (`0x6c`)

Cycle: `0x71` and `0x70` alternate, period 600 ms.

### `0x70` status – request (station → charger), 7 bytes

| Offset | Size | Meaning | Unit |
|---|---|---|---|
| 0 | u8 | charger / SDC enable (0/1) | |
| 1 | u16 | station battery voltage | 0.01 V |
| 3 | s16 | station battery current, + charging / − discharging | 0.01 A |

### `0x70` status – response (charger → station), 54 bytes

"Output" and "input" follow the **direction of energy flow**, i.e. they swap between the two modes.

| Offset | Size | Meaning | Unit |
|---|---|---|---|
| 0 | u8 | return code | |
| 1, 2 | u8 | state flags (unknown) | |
| 5 | u16 | output voltage | 0.01 V |
| 9 | s16 | output current | 0.01 A |
| 15 | u16 | input voltage | 0.01 V |
| 17 | s16 | input current | 0.01 A |
| 21 | u16 | power | W |
| 31 | u16 | temperature | 0.1 °C |
| 48 | u16 | rated power (1000) | W |
| 50, 53 | u8 | unknown flags | |
| 51 | u16 | 12 V (car) battery voltage | 0.01 V |

### `0x71` settings – request (station → charger), 17 bytes

The charger answers with return code `00` followed by an exact echo of the 17 bytes.
The DJI app offers **no settings** for this charger, so all values are chosen by the station firmware itself.

| Offset | Size | Meaning | Unit |
|---|---|---|---|
| 0 | u8 | mode: `1` = station → 12 V battery ("charge"), `3` = 12 V battery → station ("recharge") | |
| 1 | u8 | unknown (`2` in charge mode, `0` in recharge mode) | |
| 4 | u16 | power setpoint (recharge: ramps 81 → 500 W) | W |
| 8 | u16 | second power value (charge mode: 100) | W? |
| 10 | u16 | 12.80 V (threshold?) | mV |
| 12 | u16 | 13.00 V, **target voltage on the 12 V side** in charge mode (held exactly) | mV |
| 14 | u8 | unknown (`3` / `1`) | |
| 16 | u8 | unknown (`50`) | |

## Observed sequences

### Car adapter charges the station (18 V tool battery as source)

| t | Who | What |
|---|---|---|
| ≤ 1.9 s | station | enable 0/0, adapter output 0.1 V – SDC pins isolated from the battery |
| 2.05 s | station | **enable 1 = 1**, ramp starts at 63 % |
| 2.65 s | adapter | converter running, passes input voltage through (20.1 V) |
| 3.45 s | adapter | reports ready |
| 4.45 s | station | **enable 2 = 1** |
| 5.05–5.85 s | adapter | boosts output 30.5 V → 52.97 V (station battery: 52.99 V) |
| ~6 s | – | current starts flowing once voltages match |
| 6–20 s | both | current ramps up; adapter limits at ~100 W input (19 V × 5.2 A), ~95 % efficiency |

### Station supplies a 12 V battery through the 1 kW charger

| t | What |
|---|---|
| 0.6 s | enable = 1, station already puts **52.4 V on the SDC port** while no power flows |
| 1.8 s | 12 V battery detected (12.1 V) |
| 2.4 s | station sets enable = 0, SDC voltage decays to ~11 V |
| ~7.8 s | pre-charge visible (28 V), then 52.4 V |
| 8.4 s | enable = 1 |
| 9.0 s | charger holds the 12 V side at 13.00 V, 1.3–1.6 A; station delivers 52.4 V / 0.3 A |

### 12 V battery charges the station through the 1 kW charger (400 W)

| | Voltage | Current | Power |
|---|---|---|---|
| 12 V side (input) | 13.1 V | 29.8 A | ~390 W |
| SDC side (to station) | 54.2 V | 6.8 A | ~368 W |

Efficiency ~94 %. Although the power setpoint ramps to 500 W, the charger stays at **~30 A input current**.

## Hardware notes (from the ChargerLab teardown)

Based on [ChargerLab's teardown of the Power 1000 V2](https://www.chargerlab.com/teardown-of-dji-2600w-1024wh-power-1000-v2-portable-power-station/);
the assignment to the SDC port is partly **our interpretation**:

- SDC power wires go straight to the potted battery protection board: GigaDevice **GD32L233RCT6** MCU,
  TI **BQ76200** high-side N-FET driver (with pre-charge / pre-discharge outputs), 2× TI LM5169.
- SDC switches listed as "VBUS MOSFETs": **NCE NCEP035N85GU** (NMOS 85 V, back-to-back → bidirectional
  battery-voltage path) and **Vergiga VSP007P06M** (PMOS 60 V → pre-charge path or 9–28 V output path).
- Separate 5 A fuse + 64 V TVS "for SDC overvoltage protection" – possibly the wake-up / sense path.
- Battery: LiFePO4, 16 cells in series (58.4 V = 16 × 3.65 V), which matches the expansion battery
  (40 Ah, 40.0–58.4 V).
- RS-485 transceivers (TPT75176H) on inverter and panel boards are an internal bus, **not** the SDC link.

## Accessory hardware

Findings from opened accessories. Functions are **derived from photos, not measured**, unless stated otherwise.

### SDC to XT60 power cable (12 V)

![PCB inside the SDC to XT60 cable: component side (top) and back side (bottom)](docs/sdc-xt60-cable-pcb.jpg)

| Finding | Interpretation |
|---|---|
| PCB **PP004563.01**, date code BC 2509, pads marked `IN+` / `OUT+` | |
| No inductor on the board | **No DC/DC converter** – the 13.6 V are generated inside the station |
| 12 kΩ between the signal contacts (**measured**) | ID resistor; the station recognizes the cable without a handshake |
| 5× **R750** (0.75 Ω, size 2512), 2 on top, 3 on the back | Too high for a current shunt and too low for a permanent load. Most likely pre-charge / anti-spark resistors for the input capacitors of connected devices, or an output discharge path. They cannot carry the full 10 A continuously, so they are probably bypassed or only used briefly |
| Larger black parts in the plus path | Possibly MOSFETs (output switch, reverse-current protection) – **unconfirmed** |
| Two round gold pads | Probably test points |

To check: measure IN+ → OUT+ without power. A value between 0.15 Ω (all five in parallel) and 3.75 Ω (all in series) would support the pre-charge theory.

### DJI 240 W power adapter with Mini SDC output (PCB ADS-240HLD-A V1.0)

The area around the 3-pin output connector was inspected on a photo; traces run under solder mask and through vias,
so this is the likely signal path, not a traced schematic.

| Part | Likely function |
|---|---|
| 3-pin output connector | plus, minus and **one data line** (presumably half-duplex, single wire) |
| TVS206 + large pads with vias | ESD / overvoltage protection right at the connector |
| D207, R284–R286, D208/D209 | protection and series resistors of the data line in front of the MCU pin |
| 4 round test pads | probably the MCU programming / debug interface (VDD, GND, clock, data) |
| TVS205 / Q215 | further protection diode and a transistor, maybe level shifter or switch for the data line |
| U202 | **Cmsemicon** MCU (logo visible), 24 pins → very likely **CMS8S6990** (SSOP-24) |

[ChargerLab's teardown of the DJI 240 W adapter for the Mavic 4 Pro (CDX341-240)](https://www.chargerlab.com/teardown-of-dji-original-240w-power-adapter-for-mavic-4-pro-cdx341-240/)
also lists a Cmsemicon CMS8S6990 as charging control MCU. That adapter's Mini SDC output is rated **11.2–17.6 V, 15 A, 240 W**,
so the output voltage is variable and is most likely negotiated over the data line.

**CMS8S6990:** 1T 8051 core up to 48 MHz, 16 KB flash, 256 B RAM + 1 KB XRAM, 1 KB data flash, 2× UART, I²C, SPI,
12-bit ADC, op-amps, comparators, PWM. There is no dedicated SDC chip – the protocol lives in DJI's firmware
(UART or bit-banging). The chip can be reprogrammed via Cmsemicon's 2-wire interface, but the DJI firmware is very likely
read-protected; sniffing the data line is the realistic way in.

## Tools

| File | Purpose |
|---|---|
| [`tools/dji_sdc_decode.py`](tools/dji_sdc_decode.py) | decode a PulseView `.sr` capture (UART → DUML → fields), needs `numpy` |
| [`tools/dji_sdc_sr2pcap.py`](tools/dji_sdc_sr2pcap.py) | convert `.sr` to pcap (DLT_USER0) for Wireshark |
| [`tools/dji_power_sdc.lua`](tools/dji_power_sdc.lua) | Wireshark dissector for command set `0x5a` |
| [`firmware/`](firmware/) | ESP32 firmware: sniffer, 12 V ID switch and 1 kW charger emulation (experimental) |

```bash
pip install numpy
python3 tools/dji_sdc_decode.py capture.sr --tx 0 --rx 3     # logic channels of station TX / accessory TX
python3 tools/dji_sdc_sr2pcap.py capture.sr capture.pcap --tx 0 --rx 3
```

Wireshark: copy `dji_power_sdc.lua` to your personal Lua plugins folder
(*Help → About Wireshark → Folders*), restart, open a pcap. If you also use the dji-firmware-tools dissectors on
DLT_USER0, convert with `--userdlt 1`.

## Captures

All captures from a DJI Power 1000 V2, 12 MHz, decoded and converted to pcap.

| File | Content |
|---|---|
| `captures/car-adapter_20v-in_startup` | car outlet adapter, 20 V input, start of charging |
| `captures/car-adapter_18v-tool-battery_100w-charge` | car outlet adapter, 18 V tool battery, ~100 W charging until the input drops |
| `captures/1kw-charger_station-to-12v_20w` | 1 kW charger, station supplies a 12 V battery (both directions of the link) |
| `captures/1kw-charger_12v-to-station_400w_charger-side-only` | 1 kW charger, 12 V source charges the station at ~400 W (**charger TX only**) |

## Open questions / help wanted

Captures of the following would help a lot (with the decoder you only need a logic analyzer):

- [ ] **DJI Power Expansion Battery 2000** – how does a battery register, is there authentication?
- [ ] **Drone fast-charge cables** (Mavic 3, Air 3, …) – how is a voltage between 9–28 V requested?
- [ ] 1 kW charger, 12 V → station with **both** lines
- [ ] 1 kW charger under different conditions (12 V battery nearly empty / full, engine running vs. off, station nearly full) to see whether the station changes the `0x71` values
- [ ] physical mapping of the four signal pins, ID resistor values for other cables
- [ ] **DJI 240 W adapter (Mini SDC)**: capture of the single data line while charging a battery – how is the output voltage (11.2–17.6 V) requested?
- [ ] SDC to XT60 cable: confirm the function of the 0.75 Ω resistors and the parts in the plus path by measurement
- [ ] meaning of the remaining unknown bytes

Please open an issue or a pull request with your `.sr` file and a short description of what was connected.

## Related projects

- [o-gs/dji-firmware-tools](https://github.com/o-gs/dji-firmware-tools) – DUML documentation, Wireshark dissectors
- [zuyan9/ha-dji-power-ble](https://github.com/zuyan9/ha-dji-power-ble) – Home Assistant, local Bluetooth control
- [meinmotion/dji-power](https://github.com/meinmotion/dji-power) – Home Assistant, cloud or Bluetooth
- [sleikang/dji_power_ble](https://github.com/sleikang/dji_power_ble) – Bluetooth protocol from the DJI Home APK

## License

[MIT](LICENSE). DJI and DJI Power are trademarks of SZ DJI Technology Co., Ltd.
