// DJI Power SDC port - ESP32 experiment base v0.2
//
// Modes (USB serial console, 115200 baud, line ending LF or CRLF):
//   off      passive, nothing is driven (default after every boot)
//   sniff    decode both SDC data lines, e.g. station <-> original accessory; learns the accessory's replies
//   hv       emulate the 1 kW Super Fast Car Charger in charge mode (ID 1 kOhm + replies), so the station
//            switches its battery voltage (~52 V) onto the SDC power pins. Needs "arm" first.
//   out12    ID 12 kOhm like the SDC to XT60 / car socket cable -> station outputs 13.6 V
//   out24    ID 18 kOhm -> station should output 24 V (reported by others, untested). Needs "arm" first.
//
// EXPERIMENTAL. Based on captures of one DJI Power 1000 V2 and on published findings of
// github.com/yhzyhzyhz/DJI_SDC_ReverseEngineer, not on DJI documentation.
// The SDC port can deliver ~52 V at high current. Read firmware/README.md before wiring anything.

#include <Arduino.h>
#include <Preferences.h>
#include "config.h"
#include "duml.h"
#include "charger_emu.h"
#include "reply_table.h"

enum Mode { MODE_OFF, MODE_SNIFF, MODE_HV, MODE_OUT12, MODE_OUT24 };
enum IdSel { ID_OFF, ID_1K, ID_12K, ID_18K };

static const char *modeName(Mode m) {
  switch (m) {
    case MODE_SNIFF: return "sniff";
    case MODE_HV: return "hv";
    case MODE_OUT12: return "out12";
    case MODE_OUT24: return "out24";
    default: return "off";
  }
}
static const char *idName(IdSel i) {
  switch (i) {
    case ID_1K: return "1k";
    case ID_12K: return "12k";
    case ID_18K: return "18k";
    default: return "off";
  }
}

static Mode mode = MODE_OFF;
static IdSel idSel = ID_OFF;
static HardwareSerial lineA(2);   // station TX
static HardwareSerial lineB(1);   // accessory TX (sniff mode only)
static duml::Parser parserA, parserB;
static emu::ChargerEmu charger;
static emu::ReplyTable replies;
static Preferences prefs;

static int logLevel = 1;          // 0 = quiet, 1 = decoded, 2 = decoded + hex
static bool learn = true;         // sniff: copy accessory replies into the reply table
static bool armed = false;
static uint32_t armedAt = 0;
static float maxDischargeA = DEFAULT_MAX_DISCHARGE_A;
static float adcRatio = SDC_ADC_RATIO;
static bool adcEnabled = PIN_SDC_ADC >= 0;
static uint32_t lastStationMs = 0;
static bool timeoutWarned = false;
static uint32_t txFrames = 0, rxFrames = 0, unhandled = 0;
static uint16_t ownSeq = 0x1000;  // sequence counter for frames sent with "send"

// ---------------------------------------------------------------- hardware helpers

static void printHex(const uint8_t *d, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (d[i] < 16) Serial.print('0');
    Serial.print(d[i], HEX);
  }
}

static float adcVolts(int pin, float ratio) {
  if (pin < 0) return -1;
  uint32_t mv = 0;
  for (int i = 0; i < 8; i++) mv += analogReadMilliVolts(pin);
  return (mv / 8.0f) / 1000.0f * ratio;
}

static float readSdcVoltage() { return adcEnabled ? adcVolts(PIN_SDC_ADC, adcRatio) : -1; }
static float read5V() { return adcVolts(PIN_5V_ADC, V5_ADC_RATIO); }
static float readIdVoltage() { return adcVolts(PIN_ID_ADC, 1.0f); }

static void outPin(int pin, bool on) {
  if (pin >= 0) digitalWrite(pin, on ? HIGH : LOW);
}

static void setId(IdSel s) {
  outPin(PIN_ID_1K, false);
  outPin(PIN_ID_12K, false);
  outPin(PIN_ID_18K, false);
  if (s == ID_1K) outPin(PIN_ID_1K, true);
  if (s == ID_12K) outPin(PIN_ID_12K, true);
  if (s == ID_18K) outPin(PIN_ID_18K, true);
  idSel = s;
}

static void printIdReading() {
  float v = readIdVoltage();
  if (v < 0) { Serial.println("ID ADC not fitted"); return; }
  Serial.printf("ID pin: %.3f V", v);
  if (v > 0.02f && v < ID_PULLUP_V - 0.05f)
    Serial.printf("  -> pull-down ~%.1f kOhm (assuming %.0f kOhm pull-up to %.1f V)",
                  ID_PULLUP_OHM * v / (ID_PULLUP_V - v) / 1000.0f, ID_PULLUP_OHM / 1000.0f, ID_PULLUP_V);
  else if (v >= ID_PULLUP_V - 0.05f)
    Serial.print("  -> open (no pull-down)");
  Serial.println();
}

// ---------------------------------------------------------------- logging

static void logFrame(const char *tag, const duml::Frame &f) {
  if (logLevel == 0) return;
  Serial.printf("%10.3f %s %02x->%02x seq=%5u %s set=%02x id=%02x len=%2u", millis() / 1000.0, tag, f.src,
                f.dst, f.seq, f.isResponse() ? "rsp" : "req", f.set, f.id, (unsigned)f.len);
  const uint8_t *p = f.payload;
  bool decoded = true;
  if (f.set == 0x5a && f.id == 0x70 && !f.isResponse() && f.len >= 5)
    Serial.printf("  enable=%u U_batt=%.2fV I_batt=%.2fA", p[0], duml::u16(p, 1) / 100.0,
                  duml::s16(p, 3) / 100.0);
  else if (f.set == 0x5a && f.id == 0x70 && f.isResponse() && f.len >= 53)
    Serial.printf("  U_out=%.2fV I_out=%.2fA U_in=%.2fV I_in=%.2fA P=%uW T=%.1fC U_12V=%.2fV",
                  duml::u16(p, 5) / 100.0, duml::s16(p, 9) / 100.0, duml::u16(p, 15) / 100.0,
                  duml::s16(p, 17) / 100.0, duml::u16(p, 21), duml::u16(p, 31) / 10.0,
                  duml::u16(p, 51) / 100.0);
  else if (f.set == 0x5a && f.id == 0x71 && f.len >= 17) {
    const uint8_t *q = f.isResponse() ? p + 1 : p;
    Serial.printf("  mode=%u P_set=%uW P2=%uW U_a=%.2fV U_target=%.2fV", q[0], duml::u16(q, 4),
                  duml::u16(q, 8), duml::u16(q, 10) / 1000.0, duml::u16(q, 12) / 1000.0);
  } else if (f.set == 0x5a && f.id == 0x03 && !f.isResponse() && f.len >= 9)
    Serial.printf("  U=%.2fV I=%.2fA en1=%u en2=%u ramp=%u%%", duml::u16(p, 1) / 100.0,
                  duml::s16(p, 3) / 100.0, p[5], p[6], p[8]);
  else if (f.set == 0x5a && f.id == 0x02 && f.isResponse() && f.len >= 21)
    Serial.printf("  U_out=%.2fV I_out=%.2fA U_in=%.2fV I_in=%.2fA inputs=%u chg=%u P=%uW T=%.1fC",
                  duml::u16(p, 5) / 100.0, duml::u16(p, 7) / 100.0, duml::u16(p, 9) / 100.0,
                  duml::u16(p, 11) / 100.0, p[13], p[14], duml::u16(p, 15), duml::u16(p, 17) / 10.0);
  else
    decoded = false;
  // Unknown messages (e.g. the handshake) are always shown with their payload.
  if (logLevel >= 2 || !decoded) {
    Serial.print("  payload=");
    printHex(f.payload, f.len);
  }
  Serial.println();
}

static void sendFrame(uint8_t dst, uint16_t seq, uint8_t attr, uint8_t set, uint8_t id, const uint8_t *pl,
                      size_t plen, uint8_t src) {
  uint8_t out[duml::MAX_FRAME];
  size_t n = duml::build(out, sizeof(out), src, dst, seq, attr, set, id, pl, plen);
  if (!n) return;
  lineA.write(out, n);   // in hv mode lineA's TX pin is PIN_LINE_B_TX
  txFrames++;
  if (logLevel >= 1) {
    duml::Frame f;
    duml::Parser p;
    for (size_t i = 0; i < n; i++) p.feed(out[i], f);
    logFrame("TX", f);
  }
}

// ---------------------------------------------------------------- settings (NVS)

static void saveSettings() {
  prefs.begin("sdc", false);
  prefs.putUChar("addr", charger.addr);
  prefs.putFloat("u12", charger.cfg.u12);
  prefs.putFloat("limit", maxDischargeA);
  prefs.putFloat("ratio", adcRatio);
  uint8_t blob[emu::ReplyTable::SIZE * (3 + 64)];
  size_t n = 0;
  for (auto &x : replies.e) {
    if (!x.used) continue;
    blob[n++] = x.set;
    blob[n++] = x.id;
    blob[n++] = x.len;
    memcpy(blob + n, x.payload, x.len);
    n += x.len;
  }
  prefs.putBytes("replies", blob, n);
  prefs.end();
  Serial.printf("saved (address, u12, limit, ratio, %u reply bytes)\n", (unsigned)n);
}

static void loadSettings() {
  replies.loadDefaults();
  if (!prefs.begin("sdc", true)) return;
  charger.addr = prefs.getUChar("addr", emu::ADDR_CHARGER);
  charger.cfg.u12 = prefs.getFloat("u12", charger.cfg.u12);
  maxDischargeA = prefs.getFloat("limit", maxDischargeA);
  adcRatio = prefs.getFloat("ratio", adcRatio);
  uint8_t blob[emu::ReplyTable::SIZE * (3 + 64)];
  size_t n = prefs.getBytes("replies", blob, sizeof(blob));
  prefs.end();
  for (size_t i = 0; i + 3 <= n;) {
    uint8_t len = blob[i + 2];
    if (i + 3 + len > n) break;
    replies.put(blob[i], blob[i + 1], blob + i + 3, len, true);
    i += 3 + len;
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
  setId(ID_OFF);
  if (m == MODE_SNIFF) {
    lineA.begin(115200, SERIAL_8N1, PIN_LINE_A_RX, PIN_DUMMY_TX2);
    lineB.begin(115200, SERIAL_8N1, PIN_LINE_B_RX, PIN_DUMMY_TX1);
    pinMode(PIN_LINE_B_TX, INPUT);
  } else if (m == MODE_HV) {
    lineA.begin(115200, SERIAL_8N1, PIN_LINE_A_RX, PIN_LINE_B_TX);
    setId(ID_1K);
  } else if (m == MODE_OUT12) {
    setId(ID_12K);
  } else if (m == MODE_OUT24) {
    setId(ID_18K);
  }
  mode = m;
  armed = false;
  lastStationMs = millis();
  timeoutWarned = false;
  digitalWrite(PIN_LED, m == MODE_OFF ? LOW : HIGH);
  Serial.printf("mode: %s, ID: %s\n", modeName(m), idName(idSel));
  if (m == MODE_HV)
    Serial.printf("HV mode: answering as 0x%02x. The station may switch ~52 V onto SDC+. 'off' stops.\n",
                  charger.addr);
  if (m == MODE_OUT24) Serial.println("out24: 18 kOhm ID set. 24 V output is untested - measure before loading.");
}

static bool requireArm() {
  if (armed && millis() - armedAt <= ARM_WINDOW_MS) return true;
  Serial.println("refused: type 'arm' first (safety)");
  return false;
}

// ---------------------------------------------------------------- traffic

static void handleStationFrame(const duml::Frame &f) {
  rxFrames++;
  lastStationMs = millis();
  timeoutWarned = false;
  logFrame("A ", f);
  if (mode != MODE_HV || f.isResponse()) return;
  if (f.dst != charger.addr && f.dst != 0x00) return;   // 0x00: discovery during the handshake

  uint8_t pl[duml::MAX_FRAME];
  size_t n = 0;
  if (charger.onRequest(f)) {
    if (f.id == emu::CMD_STATUS && -charger.st.iBatt > maxDischargeA) {
      Serial.printf("SAFETY STOP: station discharge %.2f A > limit %.2f A\n", -charger.st.iBatt, maxDischargeA);
      enterMode(MODE_OFF);
      return;
    }
    n = charger.buildResponse(f, readSdcVoltage(), pl, sizeof(pl));
  } else if (emu::ReplyEntry *r = replies.find(f.set, f.id)) {
    memcpy(pl, r->payload, r->len);
    n = r->len;
  } else {
    unhandled++;
    Serial.printf("UNHANDLED request set=%02x id=%02x - add one with 'reply %02x %02x <hex>'\n", f.set, f.id,
                  f.set, f.id);
    return;
  }
  sendFrame(f.src, f.seq, 0x80, f.set, f.id, pl, n, charger.addr);
}

static void handleAccessoryFrame(const duml::Frame &f) {
  rxFrames++;
  logFrame("B ", f);
  if (!learn || !f.isResponse()) return;
  bool isNew = !replies.find(f.set, f.id) || !replies.find(f.set, f.id)->learned;
  replies.put(f.set, f.id, f.payload, f.len, true);
  if (isNew) Serial.printf("learned reply set=%02x id=%02x (%u bytes) from 0x%02x\n", f.set, f.id, (unsigned)f.len, f.src);
  if (charger.addr != f.src) {
    charger.addr = f.src;
    Serial.printf("learned accessory address 0x%02x\n", f.src);
  }
}

// ---------------------------------------------------------------- console

static void printHelp() {
  Serial.println(
      "Modes:\n"
      "  off | sniff | out12     switch mode (out12 = ID 12k -> 12 V output)\n"
      "  arm                     allow hv / out24 for 30 s\n"
      "  hv                      emulate 1 kW charger (ID 1k + replies)      [arm]\n"
      "  out24                   ID 18k -> 24 V output (untested)            [arm]\n"
      "Measure / control:\n"
      "  status                  show state\n"
      "  id                      read the ID pin, estimate the pull-down\n"
      "  idset off|1k|12k|18k    switch an ID resistor manually (18k needs arm)\n"
      "  wake                    pulse 5 V onto SDC pin 1\n"
      "  adc                     read SDC+ voltage\n"
      "Settings:\n"
      "  log 0|1|2               quiet / decoded / decoded + hex\n"
      "  learn 0|1               learn accessory replies in sniff mode (1)\n"
      "  set addr <hex>          address to answer as (6c)\n"
      "  set u12 <V>             reported car battery voltage (12.10)\n"
      "  set bat 0|1             report 12 V battery present (1)\n"
      "  set temp <C> | mirror 0|1 | idle <A> | eff <0..1>\n"
      "  set limit <A>           safety stop above this discharge current (5.0)\n"
      "  set adc 0|1 | ratio <x> SDC+ voltage divider\n"
      "  poke <offset> <hex>     override byte in the 0x70 answer (- = clear)\n"
      "Reply table (handshake etc.):\n"
      "  replies                 list\n"
      "  reply <set> <id> <hex>  add / change, 'reply <set> <id> -' deletes\n"
      "  defaults                reset table to the 2 guessed handshake replies\n"
      "  save | load             store / restore settings and replies (NVS)\n"
      "  send <dst> <set> <id> <hex>   send a raw request (hv only)\n");
}

static void printReplies() {
  for (auto &x : replies.e) {
    if (!x.used) continue;
    Serial.printf("  set=%02x id=%02x len=%2u %s ", x.set, x.id, x.len, x.learned ? "learned" : "GUESS  ");
    printHex(x.payload, x.len);
    Serial.println();
  }
}

static void printStatus() {
  const auto &s = charger.st;
  Serial.printf("fw %s  mode=%s  ID=%s  addr=0x%02x  log=%d learn=%d  rx=%u tx=%u unhandled=%u crcErr=%u\n",
                FW_VERSION, modeName(mode), idName(idSel), charger.addr, logLevel, learn, (unsigned)rxFrames,
                (unsigned)txFrames, (unsigned)unhandled, (unsigned)(parserA.crcErrors + parserB.crcErrors));
  Serial.printf("station: enable=%u U_batt=%.2fV I_batt=%.2fA mode=%u P_set=%uW U_target=%.2fV (last %u ms ago)\n",
                s.enable, s.uBatt, s.iBatt, s.mode, s.powerSet, s.uTarget, (unsigned)(millis() - lastStationMs));
  Serial.printf("report:  U_in=%.2fV I_in=%.2fA U_out=%.2fV I_out=%.2fA P=%uW\n", charger.last.uIn,
                charger.last.iIn, charger.last.uOut, charger.last.iOut, charger.last.power);
  Serial.printf("config:  u12=%.2f bat=%d temp=%.1f mirror=%d idle=%.2f eff=%.2f limit=%.1fA adc=%d ratio=%.2f\n",
                charger.cfg.u12, charger.cfg.batteryPresent, charger.cfg.tempC, charger.cfg.mirrorLoad,
                charger.cfg.idleA, charger.cfg.efficiency, maxDischargeA, adcEnabled, adcRatio);
  float u = readSdcVoltage(), v5 = read5V();
  if (u >= 0) Serial.printf("SDC+: %.2f V   ", u);
  if (v5 >= 0) Serial.printf("pin 1 (+5 V): %.2f V", v5);
  Serial.println();
  printIdReading();
  Serial.println("replies:");
  printReplies();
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
  else if (!strcmp(cmd, "out12")) enterMode(MODE_OUT12);
  else if (!strcmp(cmd, "arm")) {
    armed = true;
    armedAt = millis();
    Serial.println("armed for 30 s - type 'hv', 'out24' or 'idset 18k'");
  } else if (!strcmp(cmd, "hv")) { if (requireArm()) enterMode(MODE_HV); }
  else if (!strcmp(cmd, "out24")) { if (requireArm()) enterMode(MODE_OUT24); }
  else if (!strcmp(cmd, "id")) printIdReading();
  else if (!strcmp(cmd, "idset") && a1) {
    if (!strcmp(a1, "off")) setId(ID_OFF);
    else if (!strcmp(a1, "1k")) setId(ID_1K);
    else if (!strcmp(a1, "12k")) setId(ID_12K);
    else if (!strcmp(a1, "18k")) { if (!requireArm()) return; setId(ID_18K); }
    else { Serial.println("off|1k|12k|18k"); return; }
    Serial.printf("ID: %s\n", idName(idSel));
  } else if (!strcmp(cmd, "wake")) {
    if (PIN_WAKE < 0) { Serial.println("wake pin not fitted"); return; }
    outPin(PIN_WAKE, true);
    delay(WAKE_PULSE_MS);
    outPin(PIN_WAKE, false);
    Serial.println("wake pulse sent");
  } else if (!strcmp(cmd, "log") && a1) logLevel = atoi(a1);
  else if (!strcmp(cmd, "learn") && a1) learn = atoi(a1) != 0;
  else if (!strcmp(cmd, "adc")) Serial.printf("SDC+: %.2f V\n", readSdcVoltage());
  else if (!strcmp(cmd, "set") && a1 && a2) {
    float v = atof(a2);
    if (!strcmp(a1, "addr")) charger.addr = (uint8_t)strtoul(a2, nullptr, 16);
    else if (!strcmp(a1, "u12")) charger.cfg.u12 = v;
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
  } else if (!strcmp(cmd, "replies")) printReplies();
  else if (!strcmp(cmd, "reply") && a1 && a2 && a3) {
    uint8_t set = (uint8_t)strtoul(a1, nullptr, 16), id = (uint8_t)strtoul(a2, nullptr, 16);
    if (a3[0] == '-') { Serial.println(replies.remove(set, id) ? "deleted" : "not found"); return; }
    uint8_t pl[64];
    size_t n = parseHex(a3, pl, sizeof(pl));
    Serial.println(replies.put(set, id, pl, n, false) ? "ok" : "table full / too long");
  } else if (!strcmp(cmd, "defaults")) { replies.loadDefaults(); Serial.println("ok"); }
  else if (!strcmp(cmd, "save")) saveSettings();
  else if (!strcmp(cmd, "load")) { loadSettings(); Serial.println("loaded"); }
  else if (!strcmp(cmd, "send") && a1 && a2 && a3) {
    if (mode != MODE_HV) { Serial.println("send works in hv mode only"); return; }
    uint8_t pl[duml::MAX_FRAME];
    size_t n = a4 ? parseHex(a4, pl, sizeof(pl) - duml::OVERHEAD) : 0;
    sendFrame((uint8_t)strtoul(a1, nullptr, 16), ownSeq++, 0x40, (uint8_t)strtoul(a2, nullptr, 16),
              (uint8_t)strtoul(a3, nullptr, 16), pl, n, charger.addr);
  } else Serial.println("unknown command - type 'help'");
}

static void pollConsole() {
  static char buf[200];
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
  const int outs[] = {PIN_ID_1K, PIN_ID_12K, PIN_ID_18K, PIN_WAKE};
  for (int p : outs)
    if (p >= 0) { pinMode(p, OUTPUT); digitalWrite(p, LOW); }
  const int adcs[] = {PIN_SDC_ADC, PIN_5V_ADC, PIN_ID_ADC};
  for (int p : adcs)
    if (p >= 0) analogSetPinAttenuation(p, ADC_11db);
  delay(300);
  Serial.printf("\nDJI Power SDC experiment base %s - EXPERIMENTAL, type 'help'\n", FW_VERSION);
  loadSettings();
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
      if (parserB.feed((uint8_t)lineB.read(), f)) handleAccessoryFrame(f);
  }

  if ((mode == MODE_HV || mode == MODE_SNIFF) && !timeoutWarned && millis() - lastStationMs > STATION_TIMEOUT_MS) {
    timeoutWarned = true;
    Serial.println("no frames from the station for 3 s (asleep? wiring? wrong line?)");
  }
}
