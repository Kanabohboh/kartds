// BIOS の SWI 相当の処理（すべて自作の置き換え）
#include "core.h"

u32 isqrt64(u64 v);

static double exp2d(double x) {   // 2^x (表の生成用)
    s32 n = (s32)x; if (x < n) n--;
    double f = (x - n) * 0.69314718055994530942, t = 1, s = 1;
    for (int i = 1; i < 16; i++) { t *= f / i; s += t; }
    while (n > 0) { s *= 2; n--; } while (n < 0) { s *= 0.5; n++; }
    return s;
}
static u32 sineTab(u32 i) {
    double x = (i & 63) * (3.14159265358979323846 / 128), t = x, s = x;
    for (int k = 1; k < 10; k++) { t *= -x * x / ((2 * k) * (2 * k + 1)); s += t; }
    return (u32)(s * 32768.0);
}
static u32 volTab(u32 i) {
    if (i > 723) i = 723;
    s32 db = (s32)i - 723;    // 0.1dB 単位
    double v = 127.0 * exp2d(db / 200.0 * 3.32192809488736234787);
    if (db < -240) v *= 16; else if (db < -120) v *= 4; else if (db < -60) v *= 2;
    u32 r = (u32)(v + 0.5);
    return r > 127 ? 127 : r;
}

static u32 crc16(int p, u32 crc, u32 a, u32 n) {
    for (; n; n--, a++) { crc ^= busR8(p, a); for (int k = 0; k < 8; k++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1; }
    return crc & 0xFFFF;
}
struct Out {   // 8bit / 16bit 書き込みの切り替え
    int p; u32 a; bool half; u32 buf; int n;
    void put(u32 b) { if (!half) { busW8(p, a++, b); return; } buf |= (b & 0xFF) << (n * 8); if (++n == 2) { busW16(p, a, buf); a += 2; buf = 0; n = 0; } }
    u32 back(u32 disp) { u32 q = half ? a + n - disp : a - disp; if (half && n && q == a) return buf & 0xFF; return busR8(p, q); }
};
static void lz77(int p, u32 s, u32 d, bool half) {
    u32 len = busR32(p, s) >> 8; s += 4;
    Out o = { p, d, half, 0, 0 };
    while (len) {
        u32 f = busR8(p, s++);
        for (int i = 0; i < 8 && len; i++, f <<= 1) {
            if (f & 0x80) {
                u32 b0 = busR8(p, s++), b1 = busR8(p, s++), n = (b0 >> 4) + 3, disp = (((b0 & 15) << 8) | b1) + 1;
                while (n-- && len) { o.put(o.back(disp)); len--; }
            } else { o.put(busR8(p, s++)); len--; }
        }
    }
    if (half && o.n) busW16(p, o.a, o.buf);
}
static void rle(int p, u32 s, u32 d, bool half) {
    u32 len = busR32(p, s) >> 8; s += 4;
    Out o = { p, d, half, 0, 0 };
    while (len) {
        u32 f = busR8(p, s++), n = (f & 0x7F) + ((f & 0x80) ? 3 : 1);
        if (f & 0x80) { u32 b = busR8(p, s++); while (n-- && len) { o.put(b); len--; } }
        else while (n-- && len) { o.put(busR8(p, s++)); len--; }
    }
    if (half && o.n) busW16(p, o.a, o.buf);
}
static void huff(int p, u32 s, u32 d) {
    u32 h = busR32(p, s), bits = h & 15, len = h >> 8, tree = s + 4, size = (busR8(p, tree) + 1) * 2;
    u32 data = tree + size, node = tree + 1, out = 0, on = 0;
    while (len) {
        u32 w = busR32(p, data); data += 4;
        for (int i = 31; i >= 0 && len; i--) {
            u32 nv = busR8(p, node), dir = (w >> i) & 1, next = (node & ~1u) + (nv & 0x3F) * 2 + 2 + dir;
            if (nv & (dir ? 0x40 : 0x80)) {
                out |= busR8(p, next) << on; on += bits;
                if (on >= 32) { busW32(p, d, out); d += 4; out = 0; on = 0; len = len > 4 ? len - 4 : 0; }
                node = tree + 1;
            } else node = next;
        }
    }
}
static void bitUnpack(int p, u32 s, u32 d, u32 info) {
    u32 len = busR16(p, info), sw = busR8(p, info + 2), dw = busR8(p, info + 3), ofs = busR32(p, info + 4), out = 0, on = 0;
    for (; len; len--) {
        u32 b = busR8(p, s++);
        for (u32 i = 0; i < 8; i += sw) {
            u32 v = (b >> i) & ((1u << sw) - 1);
            if (v || (ofs >> 31)) v += ofs & 0x7FFFFFFF;
            out |= v << on; on += dw;
            if (on >= 32) { busW32(p, d, out); d += 4; out = 0; on = 0; }
        }
    }
}

static void intrWait(int p, u32 discard, u32 flags) {
    // 目的の割り込みが来るまで停止。目覚めるたびに SWI をやり直す
    Cpu &c = cpu[p];
    if (c.waitPc == c.pc) discard = 0;                               // やり直しのときは古い印を捨てない
    c.waitPc = 0;
    u32 addr = p ? 0x0380FFF8 : c.dtcmBase + 0x3FF8;
    u32 f = busR32(p, addr);
    c.ime = 1;
    if (f & flags) { busW32(p, addr, f & ~flags); if (!discard) { cpuKick(p); return; } }
    c.waitPc = c.pc;
    c.pc -= (c.ctl & 0x20) ? 2 : 4;
    c.halted = 1; cpuKick(p);
}

void swi(int p, u32 n) {
    Cpu &c = cpu[p]; u32 *r = c.R;
    switch (n) {
    case 0x03: c.left -= mn(r[0] * (p ? 4 : 8), 200000u) ; break;
    case 0x04: intrWait(p, r[0], r[1]); break;
    case 0x05: r[0] = 1; r[1] = 1; intrWait(p, 1, 1); break;
    case 0x06: case 0x07: c.halted = 1; cpuKick(p); break;
    case 0x08: { u32 b = r[0] ? 0x200 : 0; busW16(p, 0x04000504, b); break; }
    case 0x09: {
        s32 a = r[0], b = r[1], q, m;
        if (!b) { q = a < 0 ? -1 : 1; m = a; } else if (b == -1) { q = -(u32)a; m = 0; } else { q = a / b; m = a % b; }
        r[0] = q; r[1] = m; r[3] = q < 0 ? -(u32)q : q; c.left -= 30; break;
    }
    case 0x0B: {
        u32 s = r[0], d = r[1], k = r[2] & 0x1FFFFF, fix = r[2] & (1 << 24);
        if (r[2] & (1 << 26)) { s &= ~3u; d &= ~3u; for (; k; k--, d += 4) { busW32(p, d, busR32(p, s)); if (!fix) s += 4; } }
        else { s &= ~1u; d &= ~1u; for (; k; k--, d += 2) { busW16(p, d, busR16(p, s)); if (!fix) s += 2; } }
        c.left -= (r[2] & 0x1FFFFF) * 4; break;
    }
    case 0x0C: {
        u32 s = r[0] & ~3u, d = r[1] & ~3u, k = ((r[2] & 0x1FFFFF) + 7) & ~7u, fix = r[2] & (1 << 24);
        c.left -= k * 2;
        for (; k; k--, d += 4) { busW32(p, d, busR32(p, s)); if (!fix) s += 4; }
        break;
    }
    case 0x0D: r[0] = isqrt64(r[0]); c.left -= 30; break;
    case 0x0E: r[0] = crc16(p, r[0], r[1], r[2]); break;
    case 0x0F: r[0] = 0; break;
    case 0x10: bitUnpack(p, r[0], r[1], r[2]); break;
    case 0x11: lz77(p, r[0], r[1], false); break;
    case 0x12: lz77(p, r[0], r[1], true); break;
    case 0x13: huff(p, r[0], r[1]); break;
    case 0x14: rle(p, r[0], r[1], false); break;
    case 0x15: rle(p, r[0], r[1], true); break;
    case 0x1A: if (p) r[0] = sineTab(r[0]); break;
    case 0x1B: if (p) r[0] = (u32)((exp2d((r[0] % 768) / 768.0) - 1) * 65536.0); break;
    case 0x1C: if (p) r[0] = volTab(r[0]); break;
    case 0x1F: if (p) { c.halted = 1; cpuKick(p); } break;
    default: LOG("ARM%d swi %02X\n", p ? 7 : 9, n);
    }
}
