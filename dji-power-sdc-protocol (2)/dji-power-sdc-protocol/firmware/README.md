# ESP32 SDC experiment base (v0.1.0)

> [!WARNING]
> **Experimental and untested on real hardware.** Everything here is based on captures of one
> DJI Power 1000 V2, not on DJI documentation. In `hv` mode the station may switch its battery
> voltage (~52 V, LiFePO4 16S, up to 58.4 V) onto the SDC power pins, and that source can deliver
> a very high current. Use a fuse, a small load and a physical disconnect. You can damage the
> station, lose the warranty or start a fire. You do this at your own risk.

Firmware for a classic **ESP32 DevKit** that talks to the SDC port of a DJI Power station.

| Mode | What it does | Data traffic |
|---|---|---|
| `off` | passive, nothing is driven (**default after every boot**) | – |
| `sniff` | decodes both SDC data lines, e.g. station ↔ original accessory | listen only |
| `12v` | closes a relay that puts a **12 kΩ ID resistor** across the ID contacts, like the SDC to XT60 / car socket cable → station outputs 13.6 V | none |
| `hv` | emulates the **1 kW Super Fast Car Charger (`0x6c`) in charge mode** → station should switch ~52 V onto the SDC power pins | answers `0x70` / `0x71` |

## How the `hv` emulation works

The station polls the charger every 600 ms (see the main [README](../README.md#command-set-0x5a--1-kw-super-fast-car-charger-0x6c)).
The ESP32 answers like the original charger:

- **`0x71` settings:** return code `00` + exact echo (identical to the original charger in all 61 captured cycles).
- **`0x70` status:** a captured 54-byte answer as template, with these fields filled in live:

| Field | Value reported by the ESP32 |
|---|---|
| U_in (SDC side) | measured with the voltage divider, or the station's own battery voltage if no divider is fitted |
| I_in, power | **mirrored** from the station's own battery current minus its idle current (0.24 A), so both sides agree |
| U_out, I_out (12 V side) | target voltage from `0x71` (13.00 V), current from power × efficiency |
| 12 V battery | present, 12.10 V (below the 13.5 V threshold → charge mode expected) |
| temperature, rated power | 23.5 °C, 1000 W |

Every byte of the answer can be overridden with `poke` to test the unknown bytes.

**Safety stop:** if the station reports more discharge current than `limit` (default 5 A), the ESP32
stops answering and falls back to `off`. That is **not** a hardware cut-off: how fast the station
reacts to a silent charger is unknown. Always keep a fuse and a switch in the SDC+ line.

## Hardware

| Part | Purpose |
|---|---|
| ESP32 DevKit (ESP32-WROOM, `esp32dev`) | needs two UARTs and an ADC1 pin; not tested on S2/S3/C3 |
| 4-channel level shifter (BSS138), LV = 3.3 V, HV = 5 V from the DevKit's 5 V pin | SDC signals are up to 5 V, ESP32 pins are 3.3 V only |
| 100 kΩ + 4.7 kΩ divider, 100 nF, 3.3 V Zener | SDC+ voltage → GPIO34 (optional, recommended for `hv`) |
| PhotoMOS relay (e.g. AQY212 or TLP222A) + 330 Ω + 12 kΩ | ID resistor for `12v` mode (optional) |
| Fuse holder + fuse (start with 2–3 A), switch | SDC+ line in `hv` mode |
| Test load, e.g. 100 Ω / 50 W (≈0.5 A at 52 V) or a 48 V lamp | first `hv` tests |

### Wiring

| From | To |
|---|---|
| SDC minus | ESP32 GND, level shifter GND, divider GND |
| SDC data line A (**station TX**) | level shifter HV1 → LV1 → **GPIO16** |
| SDC data line B (**accessory TX**) | level shifter HV2 → LV2 → **GPIO17** (TX in `hv`) **and GPIO4** (RX in `sniff`) |
| SDC+ (after fuse) | 100 kΩ → GPIO34 → 4.7 kΩ → GND, plus 100 nF and 3.3 V Zener from GPIO34 to GND |
| GPIO25 | 330 Ω → PhotoMOS LED → GND; PhotoMOS output in series with 12 kΩ across the two ID contacts |

Which physical SDC contact is line A, line B and the ID contacts is **not documented yet**. Use the
contacts you already identified with the logic analyzer (station TX = the line that sends first)
and the two contacts where you measured 12 kΩ in the 12 V cable. Measure the idle level of the data
lines first: if it is 3.3 V, the level shifter is optional.

Pins can be changed in [`sdc_emulator/config.h`](sdc_emulator/config.h).

## Build and flash

**Arduino IDE:** install the *esp32 by Espressif* board package (2.x or 3.x), open
`firmware/sdc_emulator/sdc_emulator.ino`, select *ESP32 Dev Module*, upload. Open the serial
monitor at 115200 baud with line ending "Newline".

**PlatformIO:** in `firmware/` run `pio run -t upload` and then `pio device monitor`.

The firmware has only been compiled on a PC against Arduino stubs so far, not with the ESP32
toolchain. If the Arduino IDE reports an error, please open an issue with the message.

## Console commands

```
status                 show state
off | sniff | 12v      switch mode
arm                    allow hv mode for 30 s
hv                     emulate the 1 kW charger in charge mode (needs arm)
log 0|1|2              quiet / decoded / decoded + hex
set u12 <V>            reported car battery voltage (12.10)
set bat 0|1            report 12 V battery present (1)
set temp <C>           reported temperature (23.5)
set mirror 0|1         mirror the station's own current as charger load (1)
set idle <A>           station idle current subtracted when mirroring (0.24)
set eff <0..1>         efficiency used for the 12 V side (0.94)
set limit <A>          safety stop above this discharge current (5.0)
set adc 0|1            use the SDC voltage divider
set ratio <x>          divider ratio (22.28)
poke <offset> <hex>    override a byte in the 0x70 answer (-1 = clear)
send <dst> <set> <id> <hexpayload>   send a raw request (hv mode only)
adc                    read the SDC voltage once
```

Example of the log format in `hv` mode (illustrative values):

```
    12.581 RX ab->6c seq= 3135 req set=5a id=70 len= 7  enable=1 U_batt=52.40V I_batt=-0.57A
    12.584 TX 6c->ab seq= 3135 rsp set=5a id=70 len=54  U_out=13.00V I_out=1.11A U_in=52.38V I_in=0.33A P=16W T=23.5C U_12V=12.10V
```

## Test plan

1. **Bench, no station:** flash, type `help` and `status`.
2. **Sniff an original accessory:** ESP32 in parallel to the 1 kW charger or the car adapter, `sniff`.
   The decoded lines must match the PulseView captures. This confirms the wiring and levels.
3. **Detection:** record with PulseView or `sniff` what happens when the original charger is plugged in
   (does it speak first? which ID resistance does its plug have?). This is the biggest unknown:
   it is not known yet how the station decides which accessory address to poll.
4. **`12v` mode:** relay + 12 kΩ only, multimeter on SDC+ / SDC−, then a small 12 V load through a fuse.
5. **`hv` mode:** divider and fuse fitted, 100 Ω load, wake the station, `arm`, `hv`, watch `status`.
   Expected: station polls `0x6c`, sets enable = 1, ~52 V appear on SDC+. If the station only
   pre-charges (~28 V) and stops, check the reported U_in (divider) and the battery flags (`poke 38`, `poke 43`).

Please report results (also failures) as an issue in this repository with the console log.

## PC test

`test_host/host_test.cpp` checks the frame builder, parser and the charger answers against raw
byte streams from a real capture:

```
cd firmware/test_host
g++ -std=c++17 -Wall -I../sdc_emulator host_test.cpp -o host_test
./host_test data/1kw-charger_20w_station-tx.bin data/1kw-charger_20w_charger-tx.bin
```

Current result: 243 frames, 0 CRC errors, all frames rebuilt byte-identical, `0x71` echo identical
to the original charger in 61/61 cycles.
