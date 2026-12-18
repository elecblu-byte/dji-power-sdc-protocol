# v0.2.0 – SDC pinout, ID resistors, handshake learning

## Documentation
- **SDC port pinout drawing** (`sdc-port-pinout.svg`): station socket front view, pins 1–4, polarity, ID resistor table
- Pin functions, ID resistors (1k / 2.2k / 12k / 18k / 45k), handshake and expansion battery fields from
  [yhzyhzyhz/DJI_SDC_ReverseEngineer](https://github.com/yhzyhzyhz/DJI_SDC_ReverseEngineer), with a naming cross-reference
  (their message names are the header CRC8)
- Connector notes (Amass XT120(2+4))
- New measurement plan M1–M8

## Firmware v0.2.0
- No level shifter needed (3.3 V logic), 1 kΩ series resistors
- Switchable ID resistors 1 k / 12 k / 18 k (`out12`, `out24`, `hv`), ID pin reading with resistance estimate
- Answers discovery requests to `0x00`; reply table for the handshake, **learned automatically** from an original accessory in `sniff` mode, stored in flash
- Pin 1 (+5 V) sense and `wake` pulse
- PC test extended (handshake frame matches the reference host script)

## Known limitations
- Not compiled with the ESP32 toolchain yet, not tested on a station
- Handshake replies are guesses until learned (measurement M3)
- 24 V output (18 kΩ) untested

**Warning:** experimental. The SDC port can deliver ~52 V at high current. Use a fuse and a small load.

## Also included
- Handshake sequence, attribute bits, MPPT address `0xeb` and four reference frames from
  [pull request #1](https://github.com/yhzyhzyhz/DJI_SDC_ReverseEngineer/pull/1) by @mistial-dev
  (used as test vectors in `firmware/test_host`)
- Firmware ignores requests with attribute `0x00` (no reply wanted)
