// DJI DUML v1 framing as seen on the DJI Power SDC port.
// Pure C++ (no Arduino dependencies) so it can be unit-tested on a PC.
//
// Frame: 0x55 | len(10 bit) + ver(6 bit) LE | CRC8 | src | dst | seq LE16 | attr | set | id | payload | CRC16 LE
//   CRC8:  init 0x77, reflected poly 0x8C, over the first 3 bytes
//   CRC16: init 0x3692, reflected poly 0x8408, over everything except the CRC16 itself
//   attr:  0x40 = request, 0x80 = response (bit 7)
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace duml {

static const size_t MAX_FRAME = 128;   // longest frame seen so far: 67 bytes
static const size_t HEADER = 11;       // bytes before the payload
static const size_t OVERHEAD = 13;     // header + CRC16

inline uint8_t crc8(const uint8_t *d, size_t n, uint8_t c = 0x77) {
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) c = (c & 1) ? (uint8_t)((c >> 1) ^ 0x8C) : (uint8_t)(c >> 1);
  }
  return c;
}

inline uint16_t crc16(const uint8_t *d, size_t n, uint16_t c = 0x3692) {
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) c = (c & 1) ? (uint16_t)((c >> 1) ^ 0x8408) : (uint16_t)(c >> 1);
  }
  return c;
}

struct Frame {
  uint8_t src = 0, dst = 0, attr = 0, set = 0, id = 0;
  uint16_t seq = 0;
  uint8_t payload[MAX_FRAME];
  size_t len = 0;  // payload length
  bool isResponse() const { return attr & 0x80; }
};

// Builds a complete frame into out[]. Returns the total length, 0 if it does not fit.
inline size_t build(uint8_t *out, size_t cap, uint8_t src, uint8_t dst, uint16_t seq,
                    uint8_t attr, uint8_t set, uint8_t id, const uint8_t *pl, size_t plen,
                    uint8_t version = 1) {
  size_t n = OVERHEAD + plen;
  if (n > cap || n > 1023) return 0;
  out[0] = 0x55;
  out[1] = (uint8_t)(n & 0xFF);
  out[2] = (uint8_t)(((n >> 8) & 0x03) | (version << 2));
  out[3] = crc8(out, 3);
  out[4] = src;
  out[5] = dst;
  out[6] = (uint8_t)(seq & 0xFF);
  out[7] = (uint8_t)(seq >> 8);
  out[8] = attr;
  out[9] = set;
  out[10] = id;
  if (plen) memcpy(out + HEADER, pl, plen);
  uint16_t c = crc16(out, n - 2);
  out[n - 2] = (uint8_t)(c & 0xFF);
  out[n - 1] = (uint8_t)(c >> 8);
  return n;
}

// Byte-wise stream parser. feed() returns true when a frame with valid CRCs is complete.
class Parser {
 public:
  uint32_t crcErrors = 0;

  bool feed(uint8_t b, Frame &f) {
    if (pos_ == 0 && b != 0x55) return false;
    buf_[pos_++] = b;
    if (pos_ == 4) {
      if (crc8(buf_, 3) != buf_[3]) { resync(); return false; }
      need_ = buf_[1] | ((buf_[2] & 0x03) << 8);
      if (need_ < OVERHEAD || need_ > MAX_FRAME) { resync(); return false; }
    }
    if (pos_ >= 4 && pos_ == need_) {
      uint16_t c = buf_[need_ - 2] | (buf_[need_ - 1] << 8);
      bool ok = crc16(buf_, need_ - 2) == c;
      size_t n = need_;
      pos_ = 0;
      need_ = 0;
      if (!ok) { crcErrors++; return false; }
      f.src = buf_[4];
      f.dst = buf_[5];
      f.seq = buf_[6] | (buf_[7] << 8);
      f.attr = buf_[8];
      f.set = buf_[9];
      f.id = buf_[10];
      f.len = n - OVERHEAD;
      memcpy(f.payload, buf_ + HEADER, f.len);
      return true;
    }
    if (pos_ >= MAX_FRAME) resync();
    return false;
  }

  void reset() { pos_ = 0; need_ = 0; }

 private:
  // Drop the first byte and rescan the rest for another 0x55 start byte.
  void resync() {
    size_t n = pos_;
    uint8_t tmp[MAX_FRAME];
    memcpy(tmp, buf_, n);
    pos_ = 0;
    need_ = 0;
    Frame dummy;
    for (size_t i = 1; i < n; i++) feed(tmp[i], dummy);
  }

  uint8_t buf_[MAX_FRAME];
  size_t pos_ = 0, need_ = 0;
};

inline uint16_t u16(const uint8_t *p, size_t o) { return p[o] | (p[o + 1] << 8); }
inline int16_t s16(const uint8_t *p, size_t o) { return (int16_t)u16(p, o); }
inline void put16(uint8_t *p, size_t o, uint16_t v) { p[o] = v & 0xFF; p[o + 1] = v >> 8; }

}  // namespace duml
