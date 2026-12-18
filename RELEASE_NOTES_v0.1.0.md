# v0.1.0 – ESP32 experiment base (untested on hardware)

First release with ESP32 firmware for experiments on the DJI Power SDC port.

## New
- **`firmware/`** – Arduino / PlatformIO sketch for a classic ESP32 DevKit
  - `sniff`: decodes both SDC data lines live over USB serial
  - `12v`: switches a 12 kΩ ID resistor via PhotoMOS relay (like the SDC to XT60 cable) → 13.6 V output
  - `hv`: emulates the 1 kW Super Fast Car Charger (`0x6c`) in charge mode, so the station should put ~52 V on the SDC power pins
  - safe defaults: boots in `off`, `hv` needs `arm`, software stop above 5 A discharge
- PC test (`firmware/test_host`) against a real capture: 243 frames rebuilt byte-identical, `0x71` echo identical in 61/61 cycles
- README: accessory hardware notes (SDC to XT60 cable PCB, DJI 240 W adapter with Mini SDC)

## Known limitations
- Not compiled with the ESP32 toolchain yet, not tested on a station
- Pin mapping of the SDC connector and the accessory detection are still unknown (see firmware test plan)

**Warning:** experimental. The SDC port can deliver ~52 V at high current. Use a fuse and a small load.
