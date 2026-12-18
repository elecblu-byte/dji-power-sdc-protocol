// Table of fixed replies for requests the charger emulation does not generate itself,
// e.g. the handshake (command set 0x00 id 0x01, command set 0x5a id 0x01).
// The table can be filled by hand ("reply" command) or learned from an original accessory in sniff mode.
// Pure C++ so it can be tested on a PC.
#pragma once
#include "duml.h"

namespace emu {

struct ReplyEntry {
  bool used = false;
  bool learned = false;     // true if copied from an original accessory
  uint8_t set = 0, id = 0;
  uint8_t len = 0;
  uint8_t payload[64];
};

class ReplyTable {
 public:
  static const int SIZE = 16;
  ReplyEntry e[SIZE];

  ReplyEntry *find(uint8_t set, uint8_t id) {
    for (auto &x : e)
      if (x.used && x.set == set && x.id == id) return &x;
    return nullptr;
  }

  bool put(uint8_t set, uint8_t id, const uint8_t *pl, size_t len, bool learned) {
    if (len > sizeof(e[0].payload)) return false;
    ReplyEntry *x = find(set, id);
    if (!x)
      for (auto &y : e)
        if (!y.used) { x = &y; break; }
    if (!x) return false;
    x->used = true;
    x->learned = learned;
    x->set = set;
    x->id = id;
    x->len = (uint8_t)len;
    memcpy(x->payload, pl, len);
    return true;
  }

  bool remove(uint8_t set, uint8_t id) {
    ReplyEntry *x = find(set, id);
    if (!x) return false;
    x->used = false;
    return true;
  }

  // Defaults: GUESSES (return code 00 only) until the real replies are learned (README measurement M3).
  void loadDefaults() {
    for (auto &x : e) x.used = false;
    const uint8_t ok[] = {0x00};
    put(0x00, 0x01, ok, 1, false);
    put(0x5a, 0x01, ok, 1, false);
  }
};

}  // namespace emu
