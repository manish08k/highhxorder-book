// itch.hpp - NASDAQ TotalView-ITCH 5.0 style framing (BinaryFILE: u16 BE length + message).
//   'S' system event (12B)           skipped
//   'A' add order, no MPID (36B)     -> ADD      (price = ticks*100, i.e. $0.01 tick, 4 implied decimals)
//   'D' order delete (19B)           -> CANCEL
//   'X' order cancel / partial (23B) -> REDUCE   (shares *cancelled*)
//   'U' order replace (35B)          -> REPLACE  (new ref, loses priority)
//   'M' market order (36B)           -> MARKET   (NON-STANDARD extension: ITCH is exchange output and
//                                                 carries no market orders; same layout as 'A', price 0)
#pragma once
#include "common.hpp"
#include <vector>
namespace lob { namespace itch {
static inline u16 be16(const u8* p) { u16 v; memcpy(&v, p, 2); return __builtin_bswap16(v); }
static inline u32 be32(const u8* p) { u32 v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline u64 be64(const u8* p) { u64 v; memcpy(&v, p, 8); return __builtin_bswap64(v); }
static inline void put16(u8* p, u16 v) { v = __builtin_bswap16(v); memcpy(p, &v, 2); }
static inline void put32(u8* p, u32 v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline void put64(u8* p, u64 v) { v = __builtin_bswap64(v); memcpy(p, &v, 8); }
static inline void put48(u8* p, u64 v) { for (int i = 0; i < 6; ++i) p[i] = (u8)(v >> (8 * (5 - i))); }

// --- encoders: return total bytes written including the 2-byte length prefix
static inline size_t hdr(u8* o, u16 len, char t, u64 ts) {
  put16(o, len); o[2] = (u8)t; put16(o + 3, 1 /*locate*/); put16(o + 5, 0 /*tracking*/); put48(o + 7, ts); return 13;
}
static inline size_t enc_add(u8* o, char t, u64 ts, u64 ref, u8 side, u32 shares, u32 tick) {
  hdr(o, 36, t, ts); put64(o + 13, ref); o[21] = side == BUY ? 'B' : 'S'; put32(o + 22, shares);
  memcpy(o + 26, "SYNTH   ", 8); put32(o + 34, t == 'M' ? 0 : tick * 100); return 38;
}
static inline size_t enc_del(u8* o, u64 ts, u64 ref) { hdr(o, 19, 'D', ts); put64(o + 13, ref); return 21; }
static inline size_t enc_cxl(u8* o, u64 ts, u64 ref, u32 n) { hdr(o, 23, 'X', ts); put64(o + 13, ref); put32(o + 21, n); return 25; }
static inline size_t enc_rep(u8* o, u64 ts, u64 oref, u64 nref, u32 shares, u32 tick) {
  hdr(o, 35, 'U', ts); put64(o + 13, oref); put64(o + 21, nref); put32(o + 29, shares); put32(o + 33, tick * 100); return 37;
}
static inline size_t enc_sys(u8* o, u64 ts, char ev) { hdr(o, 12, 'S', ts); o[13] = (u8)ev; return 14; }

// --- decoder: m points at message type byte. returns false if message is not order-flow.
static inline bool decode(const u8* m, Cmd& c) {
  switch (m[0]) {
    case 'A': case 'M':
      c.op = m[0] == 'A' ? OP_ADD : OP_MARKET; c.id = be64(m + 11); c.side = m[19] == 'B' ? BUY : SELL;
      c.qty = be32(m + 20); c.px = be32(m + 32) / 100; c.new_id = 0; return true;
    case 'D': c.op = OP_CANCEL; c.id = be64(m + 11); c.new_id = 0; c.qty = c.px = 0; c.side = 0; return true;
    case 'X': c.op = OP_REDUCE; c.id = be64(m + 11); c.qty = be32(m + 19); c.new_id = 0; c.px = 0; c.side = 0; return true;
    case 'U': c.op = OP_REPLACE; c.id = be64(m + 11); c.new_id = be64(m + 19); c.qty = be32(m + 27);
              c.px = be32(m + 31) / 100; c.side = 0; return true;
    default: return false;
  }
}
// decode a whole BinaryFILE buffer
static inline size_t decode_all(const u8* buf, size_t n, std::vector<Cmd>& out) {
  size_t off = 0, skipped = 0; Cmd c{};
  while (off + 2 <= n) {
    u16 len = be16(buf + off); const u8* m = buf + off + 2; off += 2 + len;
    if (decode(m, c)) out.push_back(c); else ++skipped;
  }
  return skipped;
}
}} // namespace
