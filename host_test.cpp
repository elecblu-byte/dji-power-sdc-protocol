// PC test for duml.h and charger_emu.h against raw byte streams exported from real captures.
// Build:  g++ -std=c++17 -Wall -Wextra -I../sdc_emulator host_test.cpp -o host_test
// Run:    ./host_test <station_tx.bin> <accessory_tx.bin>
#include <cstdio>
#include <cmath>
#include <vector>
#include "duml.h"
#include "charger_emu.h"
#include "reply_table.h"

static std::vector<uint8_t> load(const char *p) {
  std::vector<uint8_t> v;
  FILE *f = fopen(p, "rb");
  if (!f) { perror(p); return v; }
  int c;
  while ((c = fgetc(f)) != EOF) v.push_back((uint8_t)c);
  fclose(f);
  return v;
}

static std::vector<duml::Frame> parseAll(const std::vector<uint8_t> &b, uint32_t &crcErr) {
  duml::Parser p;
  std::vector<duml::Frame> out;
  duml::Frame f;
  for (uint8_t x : b)
    if (p.feed(x, f)) out.push_back(f);
  crcErr = p.crcErrors;
  return out;
}

// Rebuild every frame from its parsed fields and check the bytes appear identically in the stream.
static int checkRoundTrip(const std::vector<duml::Frame> &fr, const std::vector<uint8_t> &raw) {
  int bad = 0;
  for (auto &f : fr) {
    uint8_t out[duml::MAX_FRAME];
    size_t n = duml::build(out, sizeof(out), f.src, f.dst, f.seq, f.attr, f.set, f.id, f.payload, f.len);
    bool found = false;
    for (size_t i = 0; i + n <= raw.size() && !found; i++) found = memcmp(&raw[i], out, n) == 0;
    if (!found) bad++;
  }
  return bad;
}

int main(int argc, char **argv) {
  if (argc < 3) { printf("usage: %s station.bin accessory.bin\n", argv[0]); return 2; }
  auto a = load(argv[1]), b = load(argv[2]);
  uint32_t ea = 0, eb = 0;
  auto fa = parseAll(a, ea), fb = parseAll(b, eb);
  printf("station frames: %zu (crc errors %u), accessory frames: %zu (crc errors %u)\n", fa.size(), ea,
         fb.size(), eb);
  int fail = 0;
  int rt = checkRoundTrip(fa, a) + checkRoundTrip(fb, b);
  printf("round trip (build == captured bytes): %s (%d mismatches)\n", rt ? "FAIL" : "OK", rt);
  fail += rt;

  // Feed the station requests into the emulator and compare with the real charger answers.
  emu::ChargerEmu emu;
  int n71 = 0, ok71 = 0, n70 = 0, ok70 = 0, maxDiffP = 0;
  for (auto &req : fa) {
    if (!emu.onRequest(req)) continue;
    const duml::Frame *real = nullptr;
    for (auto &r : fb)
      if (r.seq == req.seq && r.id == req.id && r.isResponse()) { real = &r; break; }
    if (!real) continue;
    uint8_t pl[duml::MAX_FRAME];
    // use the voltage the real charger measured as "ADC" value
    float uMeas = real->id == 0x70 ? duml::u16(real->payload, 15) / 100.0f : -1;
    size_t n = emu.buildResponse(req, uMeas, pl, sizeof(pl));
    if (req.id == 0x71) {
      n71++;
      if (n == real->len && memcmp(pl, real->payload, n) == 0) ok71++;
    } else if (req.id == 0x70) {
      n70++;
      bool lenOk = n == real->len;
      int dP = abs((int)duml::u16(pl, 21) - (int)duml::u16(real->payload, 21));
      if (dP > maxDiffP) maxDiffP = dP;
      if (lenOk && duml::u16(pl, 48) == 1000 && duml::u16(pl, 15) == duml::u16(real->payload, 15)) ok70++;
    }
  }
  printf("0x71 echo identical to original charger: %d/%d\n", ok71, n71);
  printf("0x70 length/rated power/U_in plausible: %d/%d, max power difference %d W\n", ok70, n70, maxDiffP);
  if (n71 && ok71 != n71) fail++;
  if (n70 && ok70 != n70) fail++;

  // Self check: emulator answer must parse back as a valid frame.
  duml::Frame req;
  req.src = 0xab; req.dst = 0x6c; req.seq = 4242; req.attr = 0x40; req.set = 0x5a; req.id = 0x70;
  uint8_t rq[] = {0x01, 0x78, 0x14, 0x2c, 0xff, 0x00, 0x00};  // enable, 52.40 V, -2.12 A
  memcpy(req.payload, rq, sizeof(rq)); req.len = sizeof(rq);
  emu.st.mode = 1; emu.st.uTarget = 13.0f;
  emu.onRequest(req);
  uint8_t pl[duml::MAX_FRAME], fr[duml::MAX_FRAME];
  size_t pn = emu.buildResponse(req, -1, pl, sizeof(pl));
  size_t fn = duml::build(fr, sizeof(fr), 0x6c, 0xab, req.seq, 0x80, 0x5a, 0x70, pl, pn);
  duml::Parser p; duml::Frame back; bool got = false;
  for (size_t i = 0; i < fn; i++) got = p.feed(fr[i], back) || got;
  printf("emulated 0x70 at 2.12 A discharge: U_in=%.2f I_in=%.2f P=%u W U_out=%.2f I_out=%.2f -> %s\n",
         emu.last.uIn, emu.last.iIn, emu.last.power, emu.last.uOut, emu.last.iOut,
         got && back.len == 54 ? "frame OK" : "FAIL");
  if (!(got && back.len == 54 && fabsf(emu.last.iIn - (2.12f - emu.cfg.idleA)) < 0.01f)) fail++;

  // Handshake as sent by yhzyhzyhz' host script: header CRC8 must be 0x66, reply table must answer.
  {
    uint8_t hs[32];
    const uint8_t one[] = {0x01};
    size_t n = duml::build(hs, sizeof(hs), 0xab, 0x00, 1, 0x40, 0x00, 0x01, one, 1);
    emu::ReplyTable t;
    t.loadDefaults();
    duml::Parser p2; duml::Frame h; bool got = false;
    for (size_t i = 0; i < n; i++) got = p2.feed(hs[i], h) || got;
    bool ok = n == 14 && hs[3] == 0x66 && got && t.find(h.set, h.id) && !t.find(0x5a, 0x70);
    printf("handshake frame 00/01: len=%zu crc8=0x%02x reply in table: %s\n", n, hs[3], ok ? "OK" : "FAIL");
    if (!ok) fail++;
  }

  // Test vectors from yhzyhzyhz/DJI_SDC_ReverseEngineer pull request #1 by @mistial-dev (duml.py self-test)
  {
    const char *vec[] = {
        "550e0466ab000100400001013791",
        "550e0466abeb0100405a0101b435",
        "550e0466abeb0100405a0201dc1f",
        "55170438ab000100405a03016414fd0201010071011e6d"};
    int ok = 0;
    for (const char *h : vec) {
      uint8_t raw[64]; size_t n = strlen(h) / 2;
      for (size_t i = 0; i < n; i++) { char b2[3] = {h[2 * i], h[2 * i + 1], 0}; raw[i] = (uint8_t)strtoul(b2, nullptr, 16); }
      duml::Parser p3; duml::Frame fr; bool got = false;
      for (size_t i = 0; i < n; i++) got = p3.feed(raw[i], fr) || got;
      uint8_t out[64];
      size_t m = got ? duml::build(out, sizeof(out), fr.src, fr.dst, fr.seq, fr.attr, fr.set, fr.id, fr.payload, fr.len) : 0;
      if (got && m == n && memcmp(out, raw, n) == 0) ok++;
    }
    printf("reference frames from yhzyhzyhz PR #1: %d/4 parsed and rebuilt identically\n", ok);
    if (ok != 4) fail++;
  }

  printf(fail ? "RESULT: FAIL\n" : "RESULT: OK\n");
  return fail ? 1 : 0;
}
