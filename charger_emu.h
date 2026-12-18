// Emulation of the DJI Power 1kW Super Fast Car Charger (address 0x6c) on command set 0x5a.
// Pure C++ so it can be tested on a PC.
//
// The station polls 0x70 (status) and 0x71 (settings) every 600 ms. The charger answers 0x70
// with a 54-byte status block and 0x71 with return code 00 + an echo of the settings.
// All field offsets come from captures of an original charger; several bytes are still unknown
// and are copied from a captured frame (see TEMPLATE_70).
#pragma once
#include "duml.h"

namespace emu {

static const uint8_t ADDR_STATION = 0xab;
static const uint8_t ADDR_CHARGER = 0x6c;
static const uint8_t SET_POWER = 0x5a;
static const uint8_t CMD_STATUS = 0x70;
static const uint8_t CMD_SETTINGS = 0x71;

// 0x70 response of the original charger while it fed a 12 V battery (13.00 V / 1.30 A, 15 W).
static const uint8_t TEMPLATE_70[54] = {
    0x00, 0x00, 0x02, 0x00, 0x00, 0x14, 0x05, 0x00, 0x00, 0x82, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x74, 0x14, 0x1d, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0xeb, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0xe8, 0x03, 0x00, 0x06, 0x05, 0x01};

// Offsets in the 0x70 response
static const size_t R_ACTIVE = 2;    // 2 while the output runs, 0 while idle (meaning not confirmed)
static const size_t R_UOUT = 5;      // u16, 0.01 V, 12 V side (in charge mode)
static const size_t R_IOUT = 9;      // s16, 0.01 A
static const size_t R_UIN = 15;      // u16, 0.01 V, SDC side (in charge mode)
static const size_t R_IIN = 17;      // s16, 0.01 A
static const size_t R_POWER = 21;    // u16, W
static const size_t R_TEMP = 31;     // u16, 0.1 °C
static const size_t R_BATFLAG1 = 38; // 1 when a 12 V battery is detected (observed)
static const size_t R_BATFLAG2 = 43; // 2 when a 12 V battery is detected (observed)
static const size_t R_PMAX = 48;     // u16, W (1000)
static const size_t R_U12V = 51;     // u16, 0.01 V, car battery voltage

struct Config {
  bool batteryPresent = true;   // report a connected 12 V battery
  float u12 = 12.10f;           // reported car battery voltage (below 13.5 V -> station should choose charge mode)
  float tempC = 23.5f;          // reported temperature
  float idleA = 0.24f;          // station idle current with SDC enabled (measured: -0.24 A without load)
  float efficiency = 0.94f;     // used to calculate the 12 V side from the SDC side
  bool mirrorLoad = true;       // derive reported current/power from the station's own battery current
  // Raw byte overrides for experiments: offset -> value (-1 = not set)
  int16_t poke70[54];
  Config() { for (auto &v : poke70) v = -1; }
};

struct StationState {
  bool seen70 = false, seen71 = false;
  uint8_t enable = 0;          // 0x70 request byte 0
  float uBatt = 0;             // V
  float iBatt = 0;             // A, + = station charging, - = discharging
  uint8_t mode = 0;            // 0x71 byte 0: 1 = station -> 12 V, 3 = 12 V -> station
  uint16_t powerSet = 0;       // 0x71 u16 @4, W
  float uTarget = 0;           // 0x71 u16 @12, V
  uint8_t settings[32];        // last 0x71 payload
  size_t settingsLen = 0;
};

// What the emulator reports back, filled by buildStatus() for logging.
struct Report {
  float uIn = 0, iIn = 0, uOut = 0, iOut = 0;
  uint16_t power = 0;
};

class ChargerEmu {
 public:
  uint8_t addr = ADDR_CHARGER;  // address the emulator answers as
  Config cfg;
  StationState st;
  Report last;

  // Update the state from a station request. Returns false if the frame is not for the charger.
  bool onRequest(const duml::Frame &f) {
    if (f.isResponse() || f.dst != addr || f.set != SET_POWER) return false;
    if (f.id == CMD_STATUS && f.len >= 5) {
      st.seen70 = true;
      st.enable = f.payload[0];
      st.uBatt = duml::u16(f.payload, 1) / 100.0f;
      st.iBatt = duml::s16(f.payload, 3) / 100.0f;
      return true;
    }
    if (f.id == CMD_SETTINGS && f.len >= 14) {
      st.seen71 = true;
      st.mode = f.payload[0];
      st.powerSet = duml::u16(f.payload, 4);
      st.uTarget = duml::u16(f.payload, 12) / 1000.0f;
      st.settingsLen = f.len < sizeof(st.settings) ? f.len : sizeof(st.settings);
      memcpy(st.settings, f.payload, st.settingsLen);
      return true;
    }
    return false;
  }

  // Builds the response payload for request f into out. Returns the payload length (0 = no answer).
  // uSdcMeasured: voltage on the SDC power pins in V, or a negative value if not measured.
  size_t buildResponse(const duml::Frame &f, float uSdcMeasured, uint8_t *out, size_t cap) {
    if (f.id == CMD_STATUS) return buildStatus(uSdcMeasured, out, cap);
    if (f.id == CMD_SETTINGS) {
      if (cap < f.len + 1) return 0;
      out[0] = 0x00;  // return code: OK
      memcpy(out + 1, f.payload, f.len);
      return f.len + 1;
    }
    return 0;
  }

  size_t buildStatus(float uSdcMeasured, uint8_t *out, size_t cap) {
    if (cap < sizeof(TEMPLATE_70)) return 0;
    memcpy(out, TEMPLATE_70, sizeof(TEMPLATE_70));
    Report r;
    bool on = st.enable == 1;
    bool chargeMode = st.mode == 1;

    // SDC side voltage: measured if available, otherwise assume the station's battery voltage when enabled.
    r.uIn = uSdcMeasured >= 0 ? uSdcMeasured : (on ? st.uBatt : 0.0f);

    if (on && chargeMode && cfg.mirrorLoad) {
      // The station measures its own battery current. Report the same load so both sides agree.
      float load = -st.iBatt - cfg.idleA;
      if (load < 0) load = 0;
      r.iIn = load;
      float pIn = r.uIn * load;
      r.uOut = st.uTarget > 0 ? st.uTarget : 13.0f;
      r.iOut = r.uOut > 0 ? pIn * cfg.efficiency / r.uOut : 0;
      r.power = (uint16_t)(pIn * cfg.efficiency + 0.5f);
    }

    out[R_ACTIVE] = on ? 2 : 0;
    duml::put16(out, R_UOUT, (uint16_t)(r.uOut * 100 + 0.5f));
    duml::put16(out, R_IOUT, (uint16_t)(int16_t)(r.iOut * 100 + 0.5f));
    duml::put16(out, R_UIN, (uint16_t)(r.uIn * 100 + 0.5f));
    duml::put16(out, R_IIN, (uint16_t)(int16_t)(r.iIn * 100 + 0.5f));
    duml::put16(out, R_POWER, r.power);
    duml::put16(out, R_TEMP, (uint16_t)(cfg.tempC * 10 + 0.5f));
    out[R_BATFLAG1] = cfg.batteryPresent ? 1 : 0;
    out[R_BATFLAG2] = cfg.batteryPresent ? 2 : 0;
    duml::put16(out, R_PMAX, 1000);
    duml::put16(out, R_U12V, (uint16_t)((cfg.batteryPresent ? cfg.u12 : 0.29f) * 100 + 0.5f));

    for (size_t i = 0; i < sizeof(TEMPLATE_70); i++)
      if (cfg.poke70[i] >= 0) out[i] = (uint8_t)cfg.poke70[i];

    last = r;
    return sizeof(TEMPLATE_70);
  }
};

}  // namespace emu
