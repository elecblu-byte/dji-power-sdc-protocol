// DJI Power SDC port - ESP32 experiment base
//
// Modes (switch over the USB serial console, 115200 baud, line ending LF or CRLF):
//   off      passive, ESP32 does not drive anything (default after every boot)
//   sniff    decode both SDC data lines, e.g. between the station and an original accessory
//   hv       emulate the 1 kW Super Fast Car Charger (0x6c) in charge mode, so the station
//            switches its battery voltage (~52 V) onto the SDC power pins. Needs "arm" first.
//   12v      close the ID relay (12 kOhm across the ID contacts) like the SDC to XT60/car socket
//            cable, so the station outputs 13.6 V. No data traffic needed.
//
// EXPERIMENTAL. Based on captures of one DJI Power 1000 V2, not on any DJI documentation.
// The SDC port can deliver ~52 V at high current. Read firmware/README.md before wiring anything.

#include <Arduino.h>
#include "config.h"
#include "duml.h"
#include "charger_emu.h"

enum Mode { MODE_OFF, MODE_SNIFF, MODE_HV, MODE_12V };
static const char *modeName(Mode m) {
  switch (m) {
    case MODE_SNIFF: return "sniff";
    case MODE_HV: return "hv";
    case MODE_12V: return "12v";
    default: return "off";
  }
}

static Mode mode = MODE_OFF;
static HardwareSerial lineA(2);   // station TX
static HardwareSerial lineB(1);   // accessory TX (sniff mode only)
static duml::Parser parserA, parserB;
static emu::ChargerEmu charger;

static int logLevel = 1;          // 0 = quiet, 1 = decoded, 2 = decoded + hex
static bool armed = false;
static uint32_t armedAt = 0;
static float maxDischargeA = DEFAULT_MAX_DISCHARGE_A;
static float adcRatio = SDC_ADC_RATIO;
static bool adcEnabled = PIN_SDC_ADC >= 0;
static uint32_t lastStationMs = 0;
static bool timeoutWarned = false;
static uint32_t txFrames = 0, rxFrames = 0;
static uint16_t ownSeq = 0x1000;  // sequence counter for frames sent with "send"

// ---------------------------------------------------------------- helpers

static void printHex(const uint8_t *d, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (d[i] < 16) Serial.print('0');
    Serial.print(d[i], HEX);
  }
}

static float readSdcVoltage() {
#if PIN_SDC_ADC >= 0
  if (!adcEnabled) return -1;
  uint32_t mv = 0;
  for (int i = 0; i < 8; i++) mv += analogReadMilliVolts(PIN_SDC_ADC);
  return (mv / 8.0f) / 1000.0f * adcRatio;
#else
  return -1;
#endif
}

static void setIdRelay(bool on) {
#if PIN_ID_RELAY >= 0
  digitalWrite(PIN_ID_RELAY, on ? HIGH : LOW);
#endif
}

static void logFrame(const char *tag, const duml::Frame &f) {
  if (logLevel == 0) return;
  Serial.printf("%10.3f %s %02x->%02x seq=%5u %s set=%02x id=%02x len=%2u",
                millis() / 1000.0, tag, f.src, f.dst, f.seq, f.isResponse() ? "rsp" : "req",
                f.set, f.id, (unsigned)f.len);
  const uint8_t *p = f.payload;
  if (f.set == 0x5a && f.id == 0x70 && !f.isResponse() && f.len >= 5)
    Serial.printf("  enable=%u U_batt=%.2fV I_batt=%.2fA", p[0], duml::u16(p, 1) / 100.0,
                  duml::s16(p, 3) / 100.0);
  else if (f.set == 0x5a && f.id == 0x70 && f.isResponse() && f.len >= 53)
    Serial.printf("  U_out=%.2fV I_out=%.2fA U_in=%.2fV I_in=%.2fA P=%uW T=%.1fC U_12V=%.2fV",
                  duml::u16(p, 5) / 100.0, duml::s16(p, 9) / 100.0, duml::u16(p, 15) / 100.0,
                  duml::s16(p, 17) / 100.0, duml::u16(p, 21), duml::u16(p, 31) / 10.0,
                  duml::u16(p, 51) / 100.0);
  else if (f.set == 0x5a && f.id == 0x71) {
    const uint8_t *q = f.isResponse() ? p + 1 : p;
    size_t n = f.isResponse() ? f.len - 1 : f.len;
    if (n >= 17)
      Serial.printf("  mode=%u P_set=%uW P2=%uW U_a=%.2fV U_target=%.2fV", q[0], duml::u16(q, 4),
                    duml::u16(q, 8), duml::u16(q, 10) / 1000.0, duml::u16(q, 12) / 1000.0);
  } else if (f.set == 0x5a && f.id == 0x03 && !f.isResponse() && f.len >= 9)
    Serial.printf("  U_batt=%.2fV I_batt=%.2fA en1=%u en2=%u ramp=%u%%", duml::u16(p, 1) / 100.0,
                  duml::s16(p, 3) / 100.0, p[5], p[6], p[8]);
  else if (f.set == 0x5a && f.id == 0x02 && f.isResponse() && f.len >= 21)
    Serial.printf("  U_out=%.2fV I_out=%.2fA U_in=%.2fV I_in=%.2fA P~%uW T=%.1fC",
                  duml::u16(p, 5) / 100.0, duml::u16(p, 7) / 100.0, duml::u16(p, 9) / 100.0,
                  duml::u16(p, 11) / 100.0, p[15], duml::u16(p, 17) / 10.0);
  if (logLevel >= 2) {
    Serial.print("  payload=");
    printHex(f.payload, f.len);
  }
  Serial.println();
}

static void sendFrame(uint8_t dst, uint16_t seq, uint8_t attr, uint8_t set, uint8_t id,
                      const uint8_t *pl, size_t plen, uint8_t src) {
  uint8_t out[duml::MAX_FRAME];
  size_t n = duml::build(out, sizeof(out), src, dst, seq, attr, set, id, pl, plen);
  if (!n) return;
  lineA.write(out, n);   // lineA's TX pin is PIN_LINE_B_TX in hv mode
  txFrames++;
  if (logLevel >= 1) {
    duml::Frame f;
    duml::Parser p;
    for (size_t i = 0; i < n; i++) p.feed(out[i], f);
    logFrame("TX", f);
  }
}

// ---------------------------------------------------------------- modes

static void stopUarts() {
  lineA.end();
  lineB.end();
  pinMode(PIN_LINE_B_TX, INPUT);
  parserA.reset();
  parserB.reset();
}

static void enterMode(Mode m) {
  stopUarts();
  setIdRelay(false);
  if (m == MODE_SNIFF) {
    lineA.begin(115200, SERIAL_8N1, PIN_LINE_A_RX, PIN_DUMMY_TX2);
    lineB.begin(115200, SERIAL_8N1, PIN_LINE_B_RX, PIN_DUMMY_TX1);
    pinMode(PIN_LINE_B_TX, INPUT);
  } else if (m == MODE_HV) {
    lineA.begin(115200, SERIAL_8N1, PIN_LINE_A_RX, PIN_LINE_B_TX);
  } else if (m == MODE_12V) {
    setIdRelay(true);
  }
  mode = m;
  armed = false;
  lastStationMs = millis();
  timeoutWarned = false;
  digitalWrite(PIN_LED, m == MODE_OFF ? LOW : HIGH);
  Serial.printf("mode: %s\n", modeName(m));
  if (m == MODE_HV)
    Serial.println("HV mode active: the station may now switch ~52 V onto the SDC power pins. 'off' stops.");
}

static void handleStationFrame(const duml::Frame &f) {
  rxFrames++;
  lastStationMs = millis();
  timeoutWarned = false;
  logFrame("RX", f);
  if (mode != MODE_HV) return;
  if (!charger.onRequest(f)) return;

  // Safety: stop answering if the station reports too much discharge current.
  if (f.id == emu::CMD_STATUS && -charger.st.iBatt > maxDischargeA) {
    Serial.printf("SAFETY STOP: station discharge %.2f A > limit %.2f A\n", -charger.st.iBatt, maxDischargeA);
    enterMode(MODE_OFF);
    return;
  }

  uint8_t pl[duml::MAX_FRAME];
  size_t n = charger.buildResponse(f, readSdcVoltage(), pl, sizeof(pl));
  if (n) sendFrame(f.src, f.seq, 0x80, f.set, f.id, pl, n, emu::ADDR_CHARGER);
}

// ---------------------------------------------------------------- console

static void printHelp() {
  Serial.println(
      "Commands:\n"
      "  status                 show state\n"
      "  off | sniff | 12v      switch mode\n"
      "  arm                    allow hv mode for 30 s\n"
      "  hv                     emulate 1 kW charger in charge mode (needs arm)\n"
      "  log 0|1|2              quiet / decoded / decoded + hex\n"
      "  set u12 <V>            reported car battery voltage (default 12.10)\n"
      "  set bat 0|1            report 12 V battery present\n"
      "  set temp <C>           reported temperature\n"
      "  set mirror 0|1         mirror the station's own current as charger load\n"
      "  set idle <A>           station idle current subtracted when mirroring (0.24)\n"
      "  set eff <0..1>         efficiency used for the 12 V side (0.94)\n"
      "  set limit <A>          safety stop above this discharge current (5.0)\n"
      "  set adc 0|1            use the SDC voltage divider\n"
      "  set ratio <x>          divider ratio (22.28)\n"
      "  poke <offset> <hex>    override byte in the 0x70 response (hex -1 = clear)\n"
      "  send <dst> <set> <id> <hexpayload>   send a raw request (hv mode only)\n"
      "  adc                    read the SDC voltage once\n");
}

static void printStatus() {
  const auto &s = charger.st;
  Serial.printf("fw %s  mode=%s  log=%d  rx=%u tx=%u crcErr=%u\n", FW_VERSION, modeName(mode), logLevel,
                (unsigned)rxFrames, (unsigned)txFrames, (unsigned)(parserA.crcErrors + parserB.crcErrors));
  Serial.printf("station: enable=%u U_batt=%.2fV I_batt=%.2fA mode=%u P_set=%uW U_target=%.2fV (last %u ms ago)\n",
                s.enable, s.uBatt, s.iBatt, s.mode, s.powerSet, s.uTarget,
                (unsigned)(millis() - lastStationMs));
  Serial.printf("report:  U_in=%.2fV I_in=%.2fA U_out=%.2fV I_out=%.2fA P=%uW\n", charger.last.uIn,
                charger.last.iIn, charger.last.uOut, charger.last.iOut, charger.last.power);
  Serial.printf("config:  u12=%.2f bat=%d temp=%.1f mirror=%d idle=%.2f eff=%.2f limit=%.1fA adc=%d ratio=%.2f\n",
                charger.cfg.u12, charger.cfg.batteryPresent, charger.cfg.tempC, charger.cfg.mirrorLoad,
                charger.cfg.idleA, charger.cfg.efficiency, maxDischargeA, adcEnabled, adcRatio);
  float u = readSdcVoltage();
  if (u >= 0) Serial.printf("SDC voltage: %.2f V\n", u);
}

static size_t parseHex(const char *s, uint8_t *out, size_t cap) {
  size_t n = 0;
  while (s[0] && s[1] && n < cap) {
    char b[3] = {s[0], s[1], 0};
    out[n++] = (uint8_t)strtoul(b, nullptr, 16);
    s += 2;
  }
  return n;
}

static void handleCommand(char *line) {
  char *cmd = strtok(line, " \t");
  if (!cmd) return;
  char *a1 = strtok(nullptr, " \t");
  char *a2 = strtok(nullptr, " \t");
  char *a3 = strtok(nullptr, " \t");
  char *a4 = strtok(nullptr, " \t");

  if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) printHelp();
  else if (!strcmp(cmd, "status")) printStatus();
  else if (!strcmp(cmd, "off")) enterMode(MODE_OFF);
  else if (!strcmp(cmd, "sniff")) enterMode(MODE_SNIFF);
  else if (!strcmp(cmd, "12v")) enterMode(MODE_12V);
  else if (!strcmp(cmd, "arm")) {
    armed = true;
    armedAt = millis();
    Serial.println("armed for 30 s - type 'hv' to start the charger emulation");
  } else if (!strcmp(cmd, "hv")) {
    if (!armed || millis() - armedAt > 30000) {
      Serial.println("refused: type 'arm' first (safety)");
      return;
    }
    enterMode(MODE_HV);
  } else if (!strcmp(cmd, "log") && a1) logLevel = atoi(a1);
  else if (!strcmp(cmd, "adc")) Serial.printf("SDC voltage: %.2f V\n", readSdcVoltage());
  else if (!strcmp(cmd, "set") && a1 && a2) {
    float v = atof(a2);
    if (!strcmp(a1, "u12")) charger.cfg.u12 = v;
    else if (!strcmp(a1, "bat")) charger.cfg.batteryPresent = v != 0;
    else if (!strcmp(a1, "temp")) charger.cfg.tempC = v;
    else if (!strcmp(a1, "mirror")) charger.cfg.mirrorLoad = v != 0;
    else if (!strcmp(a1, "idle")) charger.cfg.idleA = v;
    else if (!strcmp(a1, "eff")) charger.cfg.efficiency = v;
    else if (!strcmp(a1, "limit")) maxDischargeA = v;
    else if (!strcmp(a1, "adc")) adcEnabled = (v != 0) && PIN_SDC_ADC >= 0;
    else if (!strcmp(a1, "ratio")) adcRatio = v;
    else { Serial.println("unknown setting"); return; }
    Serial.println("ok");
  } else if (!strcmp(cmd, "poke") && a1 && a2) {
    int off = atoi(a1);
    if (off < 0 || off >= 54) { Serial.println("offset 0..53"); return; }
    charger.cfg.poke70[off] = (a2[0] == '-') ? -1 : (int16_t)strtoul(a2, nullptr, 16);
    Serial.println("ok");
  } else if (!strcmp(cmd, "send") && a1 && a2 && a3) {
    if (mode != MODE_HV) { Serial.println("send works in hv mode only"); return; }
    uint8_t pl[duml::MAX_FRAME];
    size_t n = a4 ? parseHex(a4, pl, sizeof(pl) - duml::OVERHEAD) : 0;
    sendFrame((uint8_t)strtoul(a1, nullptr, 16), ownSeq++, 0x40, (uint8_t)strtoul(a2, nullptr, 16),
              (uint8_t)strtoul(a3, nullptr, 16), pl, n, emu::ADDR_CHARGER);
  } else Serial.println("unknown command - type 'help'");
}

static void pollConsole() {
  static char buf[160];
  static size_t n = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (n) {
        buf[n] = 0;
        handleCommand(buf);
        n = 0;
      }
    } else if (n < sizeof(buf) - 1) {
      buf[n++] = c;
    }
  }
}

// ---------------------------------------------------------------- main

void setup() {
  Serial.begin(115200);
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);
  pinMode(PIN_LINE_B_TX, INPUT);
#if PIN_ID_RELAY >= 0
  pinMode(PIN_ID_RELAY, OUTPUT);
  digitalWrite(PIN_ID_RELAY, LOW);
#endif
#if PIN_SDC_ADC >= 0
  analogSetPinAttenuation(PIN_SDC_ADC, ADC_11db);
#endif
  delay(300);
  Serial.printf("\nDJI Power SDC experiment base %s - EXPERIMENTAL, type 'help'\n", FW_VERSION);
  enterMode(MODE_OFF);
}

void loop() {
  pollConsole();
  duml::Frame f;

  if (mode == MODE_SNIFF || mode == MODE_HV) {
    while (lineA.available())
      if (parserA.feed((uint8_t)lineA.read(), f)) handleStationFrame(f);
  }
  if (mode == MODE_SNIFF) {
    while (lineB.available())
      if (parserB.feed((uint8_t)lineB.read(), f)) {
        rxFrames++;
        logFrame("B ", f);
      }
  }

  if ((mode == MODE_HV || mode == MODE_SNIFF) && !timeoutWarned &&
      millis() - lastStationMs > STATION_TIMEOUT_MS) {
    timeoutWarned = true;
    Serial.println("no frames from the station for 3 s (asleep? wiring? wrong line?)");
  }
}
