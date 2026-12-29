// ARM946E-S (ARM9) / ARM7TDMI (ARM7) インタープリター
#include "core.h"

Cpu cpu[2];
typedef void (*ArmFn)(Cpu &, u32);

static INLINE int modeBank(u32 m) {
    switch (m & 0x1F) {
    case 0x11: return 1; case 0x12: return 2; case 0x13: return 3; case 0x17: return 4; case 0x1B: return 5;
    default: return 0;
    }
}
u32 cpuGetCpsr(Cpu &c) {
    return (c.N & 0x80000000) | (c.Z == 0 ? 1u << 30 : 0) | (c.C << 29) | ((c.V >> 31) << 28) | c.ctl;
}
static INLINE void setFlags(Cpu &c, u32 v) {
    c.N = v; c.Z = ~v & (1u << 30); c.C = (v >> 29) & 1; c.V = v << 3;
}
static INLINE void stopInner(Cpu &c) { if (c.left > 0) { c.held += c.left; c.left = 0; } }
static void switchMode(Cpu &c, u32 mode) {
    int a = modeBank(c.ctl), b = modeBank(mode);
    if (a != b) {
        c.bankSp[a] = c.R[13]; c.bankLr[a] = c.R[14];
        if ((a == 1) != (b == 1)) {
            for (int i = 0; i < 5; i++) { c.bankR8[a == 1][i] = c.R[8 + i]; c.R[8 + i] = c.bankR8[b == 1][i]; }
        }
        c.R[13] = c.bankSp[b]; c.R[14] = c.bankLr[b];
    }
    c.ctl = (c.ctl & ~0x1F) | (mode & 0x1F);
}
static void setCpsr(Cpu &c, u32 v) {
    switchMode(c, v | 0x10);
    c.ctl = (v & 0xFF) | 0x10;
    setFlags(c, v);
    stopInner(c);
}
static INLINE u32 getSpsr(Cpu &c) { int b = modeBank(c.ctl); return b ? c.bankSpsr[b] : cpuGetCpsr(c); }
static INLINE void branch(Cpu &c, u32 a) { c.pc = (c.ctl & 0x20) ? (a & ~1u) : (a & ~3u); c.left -= 2; }
static INLINE void branchX(Cpu &c, u32 a) {
    u32 t = (a & 1) << 5;
    if (t != (c.ctl & 0x20)) { c.ctl ^= 0x20; stopInner(c); }
    c.pc = t ? (a & ~1u) : (a & ~3u);
    c.left -= 2;
}

void cpuIrqChanged(int p) {
    Cpu &c = cpu[p];
    if (c.ie & c.iflag) if (c.halted || (c.ime && !(c.ctl & 0x80))) cpuKick(p);
}
void raiseIrq(int p, int n) { cpu[p].iflag |= 1u << n; cpuIrqChanged(p); }

static void exception(Cpu &c, u32 vec, u32 mode, u32 ret) {
    u32 s = cpuGetCpsr(c);
    switchMode(c, mode);
    c.bankSpsr[modeBank(mode)] = s;
    c.R[14] = ret;
    c.ctl = (c.ctl & ~0x20u) | 0x80;
    c.pc = c.vec + vec;
}

// ---------------------------------------------------------------- シフター
template <int SH> static INLINE u32 shifter(Cpu &c, u32 op, u32 &cy) {
    // SH: 0-3 即値シフト / 4-7 レジスタシフト / 8 即値
    if (SH == 8) {
        u32 r = (op >> 7) & 0x1E, v = op & 0xFF;
        if (r) { v = (v >> r) | (v << (32 - r)); cy = v >> 31; } else cy = c.C;
        return v;
    }
    u32 m = c.R[op & 15];
    if (SH < 4) {
        u32 n = (op >> 7) & 31;
        if (SH == 0) { if (!n) { cy = c.C; return m; } cy = (m >> (32 - n)) & 1; return m << n; }
        if (SH == 1) { if (!n) { cy = m >> 31; return 0; } cy = (m >> (n - 1)) & 1; return m >> n; }
        if (SH == 2) { if (!n) { cy = m >> 31; return (u32)((s32)m >> 31); } cy = (m >> (n - 1)) & 1; return (u32)((s32)m >> n); }
        if (!n) { u32 r = (c.C << 31) | (m >> 1); cy = m & 1; return r; }
        cy = (m >> (n - 1)) & 1; return (m >> n) | (m << (32 - n));
    }
    if ((op & 15) == 15) m += 4;
    u32 n = c.R[(op >> 8) & 15] & 0xFF;
    c.left--;
    if (!n) { cy = c.C; return m; }
    if (SH == 4) { if (n < 32) { cy = (m >> (32 - n)) & 1; return m << n; } cy = n == 32 ? m & 1 : 0; return 0; }
    if (SH == 5) { if (n < 32) { cy = (m >> (n - 1)) & 1; return m >> n; } cy = n == 32 ? m >> 31 : 0; return 0; }
    if (SH == 6) { if (n < 32) { cy = (m >> (n - 1)) & 1; return (u32)((s32)m >> n); } cy = m >> 31; return (u32)((s32)m >> 31); }
    n &= 31;
    if (!n) { cy = m >> 31; return m; }
    cy = (m >> (n - 1)) & 1; return (m >> n) | (m << (32 - n));
}
static INLINE u32 addF(Cpu &c, u32 a, u32 b) { u32 r = a + b; c.N = c.Z = r; c.C = r < a; c.V = ~(a ^ b) & (a ^ r); return r; }
static INLINE u32 subF(Cpu &c, u32 a, u32 b) { u32 r = a - b; c.N = c.Z = r; c.C = a >= b; c.V = (a ^ b) & (a ^ r); return r; }
static INLINE u32 adcF(Cpu &c, u32 a, u32 b) { u64 t = (u64)a + b + c.C; u32 r = (u32)t; c.N = c.Z = r; c.C = (u32)(t >> 32); c.V = ~(a ^ b) & (a ^ r); return r; }
static INLINE u32 sbcF(Cpu &c, u32 a, u32 b) { return adcF(c, a, ~b); }

template <int P, int OP, bool S, int SH> static void aData(Cpu &c, u32 op) {
    u32 cy, rn = c.R[(op >> 16) & 15];
    if (SH >= 4 && SH < 8 && ((op >> 16) & 15) == 15) rn += 4;
    u32 b = shifter<SH>(c, op, cy), r = 0;
    const bool logic = OP == 0 || OP == 1 || OP == 8 || OP == 9 || OP >= 12;
    u32 rd = (op >> 12) & 15;
    if (S && UNLIKELY(rd == 15) && !(OP >= 8 && OP <= 11)) {
        switch (OP) {   // SPSR から復帰
        case 0: r = rn & b; break; case 1: r = rn ^ b; break; case 2: r = rn - b; break; case 3: r = b - rn; break;
        case 4: r = rn + b; break; case 5: r = rn + b + c.C; break; case 6: r = rn - b - !c.C; break; case 7: r = b - rn - !c.C; break;
        case 12: r = rn | b; break; case 13: r = b; break; case 14: r = rn & ~b; break; case 15: r = ~b; break;
        }
        setCpsr(c, getSpsr(c)); branch(c, r); c.left--;
        return;
    }
    if (!S) {
        switch (OP) {
        case 0: r = rn & b; break; case 1: r = rn ^ b; break; case 2: r = rn - b; break; case 3: r = b - rn; break;
        case 4: r = rn + b; break; case 5: r = rn + b + c.C; break; case 6: r = rn - b - !c.C; break; case 7: r = b - rn - !c.C; break;
        case 12: r = rn | b; break; case 13: r = b; break; case 14: r = rn & ~b; break; case 15: r = ~b; break;
        }
    } else {
        switch (OP) {
        case 0: case 8: r = rn & b; break; case 1: case 9: r = rn ^ b; break;
        case 2: case 10: r = subF(c, rn, b); break; case 3: r = subF(c, b, rn); break;
        case 4: case 11: r = addF(c, rn, b); break; case 5: r = adcF(c, rn, b); break;
        case 6: r = sbcF(c, rn, b); break; case 7: r = sbcF(c, b, rn); break;
        case 12: r = rn | b; break; case 13: r = b; break; case 14: r = rn & ~b; break; case 15: r = ~b; break;
        }
        if (logic) { c.N = c.Z = r; c.C = cy; }
    }
    c.left--;
    if (OP < 8 || OP > 11) {
        if (UNLIKELY(rd == 15)) branch(c, r); else c.R[rd] = r;
    }
}

// ---------------------------------------------------------------- PSR / 分岐 / 乗算など
template <int P> static void aUndef(Cpu &c, u32 op) { LOG("ARM%d undefined %08X at %08X\n", P ? 7 : 9, op, c.pc - 4); c.left--; }
template <int P> static void aMrs(Cpu &c, u32 op) { c.R[(op >> 12) & 15] = (op & (1 << 22)) ? getSpsr(c) : cpuGetCpsr(c); c.left -= 2; }
template <int P> static void aMsr(Cpu &c, u32 op) {
    u32 cy, v = (op & (1 << 25)) ? shifter<8>(c, op, cy) : c.R[op & 15];
    u32 mask = ((op & (1 << 16)) ? 0xFF : 0) | ((op & (1 << 17)) ? 0xFF00 : 0) | ((op & (1 << 18)) ? 0xFF0000 : 0) | ((op & (1 << 19)) ? 0xFF000000 : 0);
    c.left--;
    if (op & (1 << 22)) { int b = modeBank(c.ctl); if (b) c.bankSpsr[b] = (c.bankSpsr[b] & ~mask) | (v & mask); return; }
    if ((c.ctl & 0x1F) == 0x10) mask &= 0xFF000000;
    if (mask & 0xFF) setCpsr(c, (cpuGetCpsr(c) & ~(mask & ~0x20u)) | (v & mask & ~0x20u));
    else if (mask & 0xFF000000) setFlags(c, v);
}
template <int P> static void aBx(Cpu &c, u32 op) { branchX(c, c.R[op & 15]); c.left--; }
template <int P> static void aBlxR(Cpu &c, u32 op) { u32 t = c.R[op & 15]; c.R[14] = c.pc; branchX(c, t); c.left--; }
template <int P> static void aB(Cpu &c, u32 op) { c.pc = c.R[15] + ((s32)(op << 8) >> 6); c.left -= 3; }
template <int P> static void aBl(Cpu &c, u32 op) { c.R[14] = c.pc; c.pc = c.R[15] + ((s32)(op << 8) >> 6); c.left -= 3; }
template <int P> static void aClz(Cpu &c, u32 op) { u32 v = c.R[op & 15]; c.R[(op >> 12) & 15] = v ? __builtin_clz(v) : 32; c.left--; }
template <int P> static void aMul(Cpu &c, u32 op) {
    u32 r = c.R[op & 15] * c.R[(op >> 8) & 15];
    if (op & (1 << 21)) r += c.R[(op >> 12) & 15];
    c.R[(op >> 16) & 15] = r;
    if (op & (1 << 20)) c.N = c.Z = r;
    c.left -= P ? 3 : 2;
}
template <int P> static void aMull(Cpu &c, u32 op) {
    u32 lo = (op >> 12) & 15, hi = (op >> 16) & 15;
    u64 r = (op & (1 << 22)) ? (u64)((s64)(s32)c.R[op & 15] * (s32)c.R[(op >> 8) & 15]) : (u64)c.R[op & 15] * c.R[(op >> 8) & 15];
    if (op & (1 << 21)) r += ((u64)c.R[hi] << 32) | c.R[lo];
    c.R[lo] = (u32)r; c.R[hi] = (u32)(r >> 32);
    if (op & (1 << 20)) { c.N = (u32)(r >> 32); c.Z = (u32)r | (u32)(r >> 32); }
    c.left -= P ? 4 : 3;
}
static INLINE s32 half(u32 v, u32 top) { return top ? (s32)v >> 16 : (s32)(s16)v; }
template <int P> static void aSmulxy(Cpu &c, u32 op) {   // SMLAxy/SMLAWy/SMULWy/SMLALxy/SMULxy
    s32 m = c.R[op & 15], s = half(c.R[(op >> 8) & 15], op & 0x40);
    u32 &d = c.R[(op >> 16) & 15], n = c.R[(op >> 12) & 15];
    switch ((op >> 21) & 3) {
    case 0: d = half(m, op & 0x20) * s + n; break;
    case 1: { s32 r = (s32)(((s64)m * s) >> 16); d = (op & 0x20) ? r : r + n; break; }
    case 2: { u32 &lo = c.R[(op >> 12) & 15]; s64 r = (s64)(((u64)d << 32) | lo) + (s64)half(m, op & 0x20) * s; lo = (u32)r; d = (u32)(r >> 32); break; }
    case 3: d = half(m, op & 0x20) * s; break;
    }
    c.left--;
}
static INLINE u32 sat(s64 v) { return v > 0x7FFFFFFFLL ? 0x7FFFFFFF : v < -0x80000000LL ? 0x80000000 : (u32)v; }
template <int P> static void aQadd(Cpu &c, u32 op) {
    s64 m = (s32)c.R[op & 15], n = (s32)c.R[(op >> 16) & 15];
    int k = (op >> 21) & 3;
    if (k & 2) n = (s32)sat(n * 2);
    c.R[(op >> 12) & 15] = sat((k & 1) ? m - n : m + n);
    c.left--;
}
template <int P> static void aSwp(Cpu &c, u32 op) {
    u32 a = c.R[(op >> 16) & 15], s = c.R[op & 15], v;
    if (op & (1 << 22)) { v = memR8<P>(a); memW8<P>(a, s); }
    else { v = memR32<P>(a); u32 r = (a & 3) * 8; if (r) v = (v >> r) | (v << (32 - r)); memW32<P>(a, s); }
    c.R[(op >> 12) & 15] = v; c.left -= 4;
}
template <int P> static void aSwi(Cpu &c, u32 op) { c.left -= 3; swi(P, (op >> 16) & 0xFF); }

// ---------------------------------------------------------------- ロード/ストア
template <int P> static INLINE void loadPc(Cpu &c, u32 v) { if (P == 0) branchX(c, v); else branch(c, v); }

// F: bit0 load, bit1 writeback, bit2 byte, bit3 up, bit4 pre / SH: 0-3 レジスタ, 8 即値
template <int P, int F, int SH> static void aLdst(Cpu &c, u32 op) {
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, cy, off = SH == 8 ? op & 0xFFF : shifter<SH == 8 ? 0 : SH>(c, op, cy);
    u32 b = c.R[rn], a2 = (F & 8) ? b + off : b - off, a = (F & 16) ? a2 : b;
    const bool wb = (F & 2) || !(F & 16);
    if (F & 1) {
        u32 v;
        if (F & 4) v = memR8<P>(a);
        else { v = memR32<P>(a); u32 r = (a & 3) * 8; if (UNLIKELY(r)) v = (v >> r) | (v << (32 - r)); }
        if (wb) c.R[rn] = a2;
        c.left -= P ? 3 : 2;
        if (UNLIKELY(rd == 15)) loadPc<P>(c, v); else c.R[rd] = v;
    } else {
        u32 v = c.R[rd]; if (UNLIKELY(rd == 15)) v += 4;
        c.left -= 2;
        if (F & 4) memW8<P>(a, v); else memW32<P>(a, v);
        if (wb) c.R[rn] = a2;
    }
}
// K: 1 H, 2 SB, 3 SH (load) / store 時 1 STRH 2 LDRD 3 STRD
template <int P, bool L, int K> static void aLdstH(Cpu &c, u32 op) {
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    u32 off = (op & (1 << 22)) ? ((op >> 4) & 0xF0) | (op & 15) : c.R[op & 15];
    u32 b = c.R[rn], a2 = (op & (1 << 23)) ? b + off : b - off, a = (op & (1 << 24)) ? a2 : b;
    bool wb = !(op & (1 << 24)) || (op & (1 << 21));
    c.left -= 2;
    if (L) {
        u32 v = K == 1 ? memR16<P>(a) : K == 2 ? (u32)(s32)(s8)memR8<P>(a) : (u32)(s32)(s16)memR16<P>(a);
        if (wb) c.R[rn] = a2;
        c.R[rd] = v;
    } else if (K == 1) {
        memW16<P>(a, c.R[rd]);
        if (wb) c.R[rn] = a2;
    } else if (P == 0) {
        if (K == 2) { u32 v0 = memR32<P>(a), v1 = memR32<P>(a + 4); if (wb) c.R[rn] = a2; c.R[rd & 14] = v0; c.R[rd | 1] = v1; }
        else { memW32<P>(a, c.R[rd & 14]); memW32<P>(a + 4, c.R[rd | 1]); if (wb) c.R[rn] = a2; }
    }
}
// F: bit0 load, bit1 writeback, bit2 S, bit3 up, bit4 pre
template <int P, int F> static void aLdm(Cpu &c, u32 op) {
    u32 rn = (op >> 16) & 15, list = op & 0xFFFF, n = __builtin_popcount(list), b = c.R[rn];
    u32 a = (F & 8) ? b : b - n * 4, end = (F & 8) ? b + n * 4 : a;
    if (((F >> 4) & 1) == ((F >> 3) & 1)) a += 4;
    a &= ~3u;
    c.left -= n + 1;
    u32 old = c.ctl;
    bool user = (F & 4) && !((F & 1) && (list & 0x8000));
    if (user) switchMode(c, 0x1F);
    if (F & 1) {
        if (F & 2) {
            bool in = list & (1u << rn);
            if (!in || (P == 0 && (list == (1u << rn) || (list >> rn) != 1))) {}
            if (!in) c.R[rn] = end;
        }
        // 同じページの RAM なら直接読む
        u8 *pg = (a < 0x10000000 && ((a ^ (a + n * 4 - 4)) >> 12) == 0) ? pgR[P][a >> 12] : nullptr;
        u32 pcv = 0;
        if (LIKELY(pg != nullptr)) {
            pg += a & 0xFFF;
            for (u32 l = list & 0x7FFF; l; l &= l - 1, pg += 4) c.R[__builtin_ctz(l)] = rd32(pg);
            if (list & 0x8000) pcv = rd32(pg);
        } else {
            for (u32 l = list & 0x7FFF; l; l &= l - 1, a += 4) c.R[__builtin_ctz(l)] = memR32<P>(a);
            if (list & 0x8000) pcv = memR32<P>(a);
        }
        if (P == 0 && (F & 2) && (list & (1u << rn)) && (list == (1u << rn) || (list >> rn) != 1)) c.R[rn] = end;
        if (list & 0x8000) {
            if (F & 4) { setCpsr(c, getSpsr(c)); branch(c, pcv); }
            else loadPc<P>(c, pcv);
        }
    } else {
        u32 pcSave = c.R[15]; c.R[15] += 4;
        bool first = true;
        u8 *pg = (n && a < 0x10000000 && ((a ^ (a + n * 4 - 4)) >> 12) == 0) ? pgW[P][a >> 12] : nullptr;
        if (LIKELY(pg != nullptr) && !(P == 1 && (list & (1u << rn)))) {
            pg += a & 0xFFF;
            for (u32 l = list; l; l &= l - 1, pg += 4) wr32(pg, c.R[__builtin_ctz(l)]);
        } else {
            for (u32 l = list; l; l &= l - 1, a += 4) {
                u32 r = __builtin_ctz(l);
                memW32<P>(a, (P == 1 && r == rn && !first && (F & 2)) ? end : c.R[r]);
                first = false;
            }
        }
        c.R[15] = pcSave;
        if (F & 2) { if (user) { switchMode(c, old); c.R[rn] = end; return; } c.R[rn] = end; }
    }
    if (user) switchMode(c, old);
}

// ---------------------------------------------------------------- CP15 (ARM9)
static void aCp15(Cpu &c, u32 op) {
    u32 cn = (op >> 16) & 15, cm = op & 15, o2 = (op >> 5) & 7, rd = (op >> 12) & 15;
    c.left -= 2;
    if (((op >> 8) & 15) != 15) return;
    if (op & (1 << 20)) {
        u32 v = 0;
        if (cn == 0) v = o2 == 1 ? 0x0F0D2112 : o2 == 2 ? 0x00140180 : 0x41059461;
        else if (cn == 1) v = c.cp15ctl;
        else if (cn == 9 && cm == 1) v = o2 ? c.itcmReg : c.dtcmReg;
        else v = c.cp15misc[(cn * 5 + cm + o2) & 15];
        if (rd == 15) setFlags(c, v); else c.R[rd] = v;
    } else {
        u32 v = c.R[rd];
        if (cn == 1) { c.cp15ctl = (v & 0x000FF085) | 0x78; c.vec = (v & (1 << 13)) ? 0xFFFF0000 : 0; remapTcm(); }
        else if (cn == 9 && cm == 1) { if (o2) c.itcmReg = v; else c.dtcmReg = v; remapTcm(); }
        else if (cn == 7) { if ((cm == 0 && o2 == 4) || (cm == 8 && o2 == 2)) { c.halted = 1; stopInner(c); } }
        else c.cp15misc[(cn * 5 + cm + o2) & 15] = v;
    }
}
static void aCop(Cpu &c, u32 op) { c.left--; }

// ---------------------------------------------------------------- Thumb
template <int P, int OP> static void tShift(Cpu &c, u32 op) {
    u32 cy, v = c.R[(op >> 3) & 7], n = (op >> 6) & 31;
    if (OP == 0) { if (n) { cy = (v >> (32 - n)) & 1; v <<= n; } else cy = c.C; }
    else if (OP == 1) { if (n) { cy = (v >> (n - 1)) & 1; v >>= n; } else { cy = v >> 31; v = 0; } }
    else { if (n) { cy = (v >> (n - 1)) & 1; v = (s32)v >> n; } else { cy = v >> 31; v = (s32)v >> 31; } }
    c.R[op & 7] = v; c.N = c.Z = v; c.C = cy; c.left--;
}
template <int P, int K> static void tAddSub(Cpu &c, u32 op) {
    u32 a = c.R[(op >> 3) & 7], b = (K & 2) ? (op >> 6) & 7 : c.R[(op >> 6) & 7];
    c.R[op & 7] = (K & 1) ? subF(c, a, b) : addF(c, a, b); c.left--;
}
template <int P, int OP> static void tImm(Cpu &c, u32 op) {
    u32 &d = c.R[(op >> 8) & 7], i = op & 0xFF;
    if (OP == 0) { d = i; c.N = 0; c.Z = i; }
    else if (OP == 1) subF(c, d, i);
    else if (OP == 2) d = addF(c, d, i);
    else d = subF(c, d, i);
    c.left--;
}
template <int P, int OP> static void tAlu(Cpu &c, u32 op) {
    u32 &d = c.R[op & 7], s = c.R[(op >> 3) & 7], a = d, r;
    c.left--;
    switch (OP) {
    case 0: r = d = a & s; break; case 1: r = d = a ^ s; break;
    case 2: case 3: case 4: case 7: {
        u32 n = s & 0xFF, cy = c.C; r = a;
        if (n) {
            if (OP == 2) { if (n < 32) { cy = (a >> (32 - n)) & 1; r = a << n; } else { cy = n == 32 ? a & 1 : 0; r = 0; } }
            else if (OP == 3) { if (n < 32) { cy = (a >> (n - 1)) & 1; r = a >> n; } else { cy = n == 32 ? a >> 31 : 0; r = 0; } }
            else if (OP == 4) { if (n < 32) { cy = (a >> (n - 1)) & 1; r = (s32)a >> n; } else { cy = a >> 31; r = (s32)a >> 31; } }
            else { n &= 31; if (n) { cy = (a >> (n - 1)) & 1; r = (a >> n) | (a << (32 - n)); } else cy = a >> 31; }
        }
        d = r; c.C = cy; c.left--; break;
    }
    case 5: d = adcF(c, a, s); return; case 6: d = sbcF(c, a, s); return;
    case 8: r = a & s; break; case 9: d = subF(c, 0, s); return;
    case 10: subF(c, a, s); return; case 11: addF(c, a, s); return;
    case 12: r = d = a | s; break; case 13: r = d = a * s; c.left -= 2; break;
    case 14: r = d = a & ~s; break; default: r = d = ~s; break;
    }
    c.N = c.Z = r;
}
template <int P, int OP> static void tHi(Cpu &c, u32 op) {
    u32 rd = (op & 7) | ((op >> 4) & 8), s = c.R[(op >> 3) & 15];
    c.left--;
    if (OP == 1) { subF(c, c.R[rd], s); return; }
    if (OP == 3) { if (P == 0 && (op & 0x80)) { c.R[14] = c.pc | 1; } branchX(c, s); return; }
    u32 v = OP == 0 ? c.R[rd] + s : s;
    if (rd == 15) branch(c, v); else c.R[rd] = v;
}
template <int P> static void tLdrPc(Cpu &c, u32 op) { c.R[(op >> 8) & 7] = memR32<P>((c.R[15] & ~2u) + (op & 0xFF) * 4); c.left -= 2; }
template <int P, int K> static INLINE void tMem(Cpu &c, u32 rd, u32 a) {
    c.left -= 2;
    switch (K) {
    case 0: memW32<P>(a, c.R[rd]); break; case 1: memW16<P>(a, c.R[rd]); break; case 2: memW8<P>(a, c.R[rd]); break;
    case 3: c.R[rd] = (s32)(s8)memR8<P>(a); break;
    case 4: { u32 v = memR32<P>(a), r = (a & 3) * 8; if (UNLIKELY(r)) v = (v >> r) | (v << (32 - r)); c.R[rd] = v; break; }
    case 5: c.R[rd] = memR16<P>(a); break; case 6: c.R[rd] = memR8<P>(a); break; case 7: c.R[rd] = (s32)(s16)memR16<P>(a); break;
    }
}
template <int P, int K> static void tMemReg(Cpu &c, u32 op) { tMem<P, K>(c, op & 7, c.R[(op >> 3) & 7] + c.R[(op >> 6) & 7]); }
template <int P, int K, int S> static void tMemImm(Cpu &c, u32 op) { tMem<P, K>(c, op & 7, c.R[(op >> 3) & 7] + (((op >> 6) & 31) << S)); }
template <int P, int K> static void tMemSp(Cpu &c, u32 op) { tMem<P, K>(c, (op >> 8) & 7, c.R[13] + (op & 0xFF) * 4); }
template <int P, int SP> static void tAdr(Cpu &c, u32 op) { c.R[(op >> 8) & 7] = (SP ? c.R[13] : (c.R[15] & ~2u)) + (op & 0xFF) * 4; c.left--; }
template <int P> static void tAddSp(Cpu &c, u32 op) { u32 n = (op & 0x7F) * 4; c.R[13] += (op & 0x80) ? -n : n; c.left--; }
template <int P, int R> static void tPush(Cpu &c, u32 op) {
    u32 l = (op & 0xFF) | (R ? 0x4000 : 0), n = __builtin_popcount(l), a = c.R[13] - n * 4;
    c.R[13] = a; c.left -= n + 1;
    for (; l; l &= l - 1, a += 4) memW32<P>(a, c.R[__builtin_ctz(l)]);
}
template <int P, int R> static void tPop(Cpu &c, u32 op) {
    u32 l = op & 0xFF, a = c.R[13];
    c.left -= __builtin_popcount(l) + 1 + R;
    for (; l; l &= l - 1, a += 4) c.R[__builtin_ctz(l)] = memR32<P>(a);
    if (R) { u32 v = memR32<P>(a); a += 4; c.R[13] = a; loadPc<P>(c, v); }
    else c.R[13] = a;
}
template <int P, int L> static void tLdm(Cpu &c, u32 op) {
    u32 rn = (op >> 8) & 7, l = op & 0xFF, a = c.R[rn], n = __builtin_popcount(l);
    c.left -= n + 1;
    if (L) { bool in = l & (1u << rn); for (; l; l &= l - 1, a += 4) c.R[__builtin_ctz(l)] = memR32<P>(a); if (!in) c.R[rn] = a; }
    else { for (; l; l &= l - 1, a += 4) memW32<P>(a, c.R[__builtin_ctz(l)]); c.R[rn] = a; }
}
template <int CC> static INLINE bool cond(Cpu &c) {
    switch (CC) {
    case 0: return c.Z == 0; case 1: return c.Z != 0; case 2: return c.C; case 3: return !c.C;
    case 4: return (s32)c.N < 0; case 5: return (s32)c.N >= 0; case 6: return (s32)c.V < 0; case 7: return (s32)c.V >= 0;
    case 8: return c.C && c.Z != 0; case 9: return !c.C || c.Z == 0;
    case 10: return (s32)(c.N ^ c.V) >= 0; case 11: return (s32)(c.N ^ c.V) < 0;
    case 12: return c.Z != 0 && (s32)(c.N ^ c.V) >= 0; case 13: return c.Z == 0 || (s32)(c.N ^ c.V) < 0;
    default: return true;
    }
}
template <int P, int CC> static void tBcc(Cpu &c, u32 op) { c.left--; if (cond<CC>(c)) { c.pc = c.R[15] + (s32)(s8)op * 2; c.left -= 2; } }
template <int P> static void tSwi(Cpu &c, u32 op) { c.left -= 3; swi(P, op & 0xFF); }
template <int P> static void tB(Cpu &c, u32 op) { c.pc = c.R[15] + ((s32)(op << 21) >> 20); c.left -= 3; }
template <int P> static void tBl1(Cpu &c, u32 op) { c.R[14] = c.R[15] + ((s32)(op << 21) >> 9); c.left--; }
template <int P> static void tBl2(Cpu &c, u32 op) { u32 t = c.R[14] + (op & 0x7FF) * 2; c.R[14] = c.pc | 1; c.pc = t & ~1u; c.left -= 3; }
template <int P> static void tBlx2(Cpu &c, u32 op) { u32 t = c.R[14] + (op & 0x7FF) * 2; c.R[14] = c.pc | 1; branchX(c, t & ~3u); c.left--; }

// ---------------------------------------------------------------- 命令表 (起動時に作る)
static ArmFn armTab[2][4096], thumbTab[2][1024];

template <int P, int OP, bool S> static ArmFn dataFn(int sh) {
    switch (sh) {
    case 0: return aData<P, OP, S, 0>; case 1: return aData<P, OP, S, 1>; case 2: return aData<P, OP, S, 2>; case 3: return aData<P, OP, S, 3>;
    case 4: return aData<P, OP, S, 4>; case 5: return aData<P, OP, S, 5>; case 6: return aData<P, OP, S, 6>; case 7: return aData<P, OP, S, 7>;
    default: return aData<P, OP, S, 8>;
    }
}
template <int P, int OP> struct DataSel { static ArmFn get(int op, bool s, int sh) { return op == OP ? (s ? dataFn<P, OP, true>(sh) : dataFn<P, OP, false>(sh)) : DataSel<P, OP + 1>::get(op, s, sh); } };
template <int P> struct DataSel<P, 16> { static ArmFn get(int, bool, int) { return aUndef<P>; } };
template <int P, int F> struct LdstSel {
    static ArmFn get(int f, int sh) {
        if (f != F) return LdstSel<P, F + 1>::get(f, sh);
        switch (sh) { case 0: return aLdst<P, F, 0>; case 1: return aLdst<P, F, 1>; case 2: return aLdst<P, F, 2>; case 3: return aLdst<P, F, 3>; default: return aLdst<P, F, 8>; }
    }
};
template <int P> struct LdstSel<P, 32> { static ArmFn get(int, int) { return aUndef<P>; } };
template <int P, int F> struct LdmSel { static ArmFn get(int f) { return f == F ? aLdm<P, F> : LdmSel<P, F + 1>::get(f); } };
template <int P> struct LdmSel<P, 32> { static ArmFn get(int) { return aUndef<P>; } };

template <int P> static ArmFn decodeArm(u32 i) {   // i = 命令の bit27-20 と bit7-4
    u32 hi = i >> 4, lo = i & 15;
    switch (hi >> 5) {
    case 0:
        if (lo == 9) {
            if (hi < 4) return aMul<P>;
            if (hi >= 8 && hi < 16) return aMull<P>;
            if (hi == 0x10 || hi == 0x14) return aSwp<P>;
            return aUndef<P>;
        }
        if ((lo & 9) == 9) {
            int k = (lo >> 1) & 3;
            if (hi & 1) return k == 1 ? aLdstH<P, true, 1> : k == 2 ? aLdstH<P, true, 2> : aLdstH<P, true, 3>;
            return k == 1 ? aLdstH<P, false, 1> : k == 2 ? aLdstH<P, false, 2> : aLdstH<P, false, 3>;
        }
        if ((hi & 0x19) == 0x10) {
            if (lo == 0) return (hi & 2) ? aMsr<P> : aMrs<P>;
            if (lo == 1) return hi == 0x12 ? aBx<P> : hi == 0x16 ? aClz<P> : aUndef<P>;
            if (lo == 3 && hi == 0x12 && P == 0) return aBlxR<P>;
            if (lo == 5 && P == 0) return aQadd<P>;
            if ((lo & 9) == 8 && P == 0) return aSmulxy<P>;
            return aUndef<P>;
        }
        return DataSel<P, 0>::get((hi >> 1) & 15, hi & 1, ((lo & 1) ? 4 : 0) | ((lo >> 1) & 3));
    case 1:
        if ((hi & 0x1B) == 0x12) return aMsr<P>;
        if ((hi & 0x19) == 0x10) return aUndef<P>;
        return DataSel<P, 0>::get((hi >> 1) & 15, hi & 1, 8);
    case 2: return LdstSel<P, 0>::get(hi & 31, 8);
    case 3: if (lo & 1) return aUndef<P>; return LdstSel<P, 0>::get(hi & 31, (lo >> 1) & 3);
    case 4: return LdmSel<P, 0>::get(hi & 31);
    case 5: return (hi & 16) ? aBl<P> : aB<P>;
    case 6: return aCop;
    default: if (hi & 16) return aSwi<P>; return ((lo & 1) && P == 0) ? aCp15 : aCop;
    }
}
template <int P, int CC> struct BccSel { static ArmFn get(int cc) { return cc == CC ? tBcc<P, CC> : BccSel<P, CC + 1>::get(cc); } };
template <int P> struct BccSel<P, 14> { static ArmFn get(int) { return aUndef<P>; } };
template <int P, int OP> struct AluSel { static ArmFn get(int op) { return op == OP ? tAlu<P, OP> : AluSel<P, OP + 1>::get(op); } };
template <int P> struct AluSel<P, 16> { static ArmFn get(int) { return aUndef<P>; } };

template <int P> static ArmFn decodeThumb(u32 i) {   // i = 命令 >> 6
    u32 h = i >> 2;   // 上位8bit
    switch (h >> 3) {
    case 0: return tShift<P, 0>; case 1: return tShift<P, 1>; case 2: return tShift<P, 2>;
    case 3: switch ((h >> 1) & 3) { case 0: return tAddSub<P, 0>; case 1: return tAddSub<P, 1>; case 2: return tAddSub<P, 2>; default: return tAddSub<P, 3>; }
    case 4: return tImm<P, 0>; case 5: return tImm<P, 1>; case 6: return tImm<P, 2>; case 7: return tImm<P, 3>;
    case 8:
        if (h < 0x44) return AluSel<P, 0>::get(i & 15);
        switch (h & 3) { case 0: return tHi<P, 0>; case 1: return tHi<P, 1>; case 2: return tHi<P, 2>; default: return tHi<P, 3>; }
    case 9: return tLdrPc<P>;
    case 10: case 11: switch ((h >> 1) & 7) {
        case 0: return tMemReg<P, 0>; case 1: return tMemReg<P, 1>; case 2: return tMemReg<P, 2>; case 3: return tMemReg<P, 3>;
        case 4: return tMemReg<P, 4>; case 5: return tMemReg<P, 5>; case 6: return tMemReg<P, 6>; default: return tMemReg<P, 7>; }
    case 12: return tMemImm<P, 0, 2>; case 13: return tMemImm<P, 4, 2>; case 14: return tMemImm<P, 2, 0>; case 15: return tMemImm<P, 6, 0>;
    case 16: return tMemImm<P, 1, 1>; case 17: return tMemImm<P, 5, 1>;
    case 18: return tMemSp<P, 0>; case 19: return tMemSp<P, 4>;
    case 20: return tAdr<P, 0>; case 21: return tAdr<P, 1>;
    case 22: case 23:
        if (h == 0xB0) return tAddSp<P>;
        if (h == 0xB4) return tPush<P, 0>; if (h == 0xB5) return tPush<P, 1>;
        if (h == 0xBC) return tPop<P, 0>; if (h == 0xBD) return tPop<P, 1>;
        return aUndef<P>;
    case 24: return tLdm<P, 0>; case 25: return tLdm<P, 1>;
    case 26: case 27: if (h == 0xDF) return tSwi<P>; return BccSel<P, 0>::get(h & 15);
    case 28: return tB<P>; case 29: return P == 0 ? tBlx2<P> : aUndef<P>;
    case 30: return tBl1<P>; default: return tBl2<P>;
    }
}
// 条件コード表: condTab[cond] の bit(NZCV) が立っていれば実行
static u16 condTab[16];

static void buildTables() {
    for (u32 i = 0; i < 4096; i++) { armTab[0][i] = decodeArm<0>(i); armTab[1][i] = decodeArm<1>(i); }
    for (u32 i = 0; i < 1024; i++) { thumbTab[0][i] = decodeThumb<0>(i); thumbTab[1][i] = decodeThumb<1>(i); }
    for (int cc = 0; cc < 15; cc++) {
        condTab[cc] = 0;
        for (int f = 0; f < 16; f++) {
            bool n = f & 8, z = f & 4, cy = f & 2, v = f & 1, r;
            switch (cc) {
            case 0: r = z; break; case 1: r = !z; break; case 2: r = cy; break; case 3: r = !cy; break;
            case 4: r = n; break; case 5: r = !n; break; case 6: r = v; break; case 7: r = !v; break;
            case 8: r = cy && !z; break; case 9: r = !cy || z; break; case 10: r = n == v; break; case 11: r = n != v; break;
            case 12: r = !z && n == v; break; case 13: r = z || n != v; break; default: r = true;
            }
            if (r) condTab[cc] |= 1 << f;
        }
    }
}
static INLINE bool condOk(Cpu &c, u32 cc) {
    u32 f = ((c.N >> 31) << 3) | ((c.Z == 0) << 2) | (c.C << 1) | (c.V >> 31);
    return (condTab[cc] >> f) & 1;
}

template <int P> static NOINLINE bool refetch(Cpu &c, u32 pc) {
    u8 *b = nullptr;
    if (pc < 0x10000000) b = pgR[P][pc >> 12];
    else if (P == 0 && pc >= 0xFFFF0000) b = bios9;
    if (!b) {
        LOG("ARM%d bad PC %08X lr=%08X\n", P ? 7 : 9, pc, c.R[14]);
        c.halted = 2; c.left = 0; c.held = 0;
        return false;
    }
    c.page = pc >> 12;
    c.code = (unsigned long)b - (unsigned long)(pc & ~0xFFFu);
    return true;
}

#ifdef TRACE_PC
#include <cstdlib>
extern void tracePc(int p, u32 pc);
#endif

template <int P> static void run(Cpu &c) {
    for (;;) {
        if (c.halted) {
            if (c.halted == 1 && (c.ie & c.iflag)) c.halted = 0;
            else { c.left = c.held = 0; c.debt = 0; return; }
        }
        if (UNLIKELY(c.ime && (c.ie & c.iflag) && !(c.ctl & 0x80))) exception(c, 0x18, 0x12, c.pc + 4);
        if (c.ctl & 0x20) {
            while (c.left > 0) {
                u32 pc = c.pc;
                if (UNLIKELY((pc >> 12) != c.page) && !refetch<P>(c, pc)) break;
                u32 op = rd16((void *)(c.code + pc));
#ifdef TRACE_PC
                tracePc(P, pc);
#endif
                c.R[15] = pc + 4; c.pc = pc + 2;
                thumbTab[P][op >> 6](c, op);
            }
        } else {
            while (c.left > 0) {
                u32 pc = c.pc;
                if (UNLIKELY((pc >> 12) != c.page) && !refetch<P>(c, pc)) break;
                u32 op = rd32((void *)(c.code + pc));
#ifdef TRACE_PC
                tracePc(P, pc);
#endif
                c.R[15] = pc + 8; c.pc = pc + 4;
                u32 cc = op >> 28;
                if (LIKELY(cc == 14)) armTab[P][((op >> 16) & 0xFF0) | ((op >> 4) & 15)](c, op);
                else if (cc == 15) {
                    if (P == 0 && (op & 0x0E000000) == 0x0A000000) {   // BLX imm
                        c.R[14] = c.pc;
                        branchX(c, (c.R[15] + ((s32)(op << 8) >> 6) + ((op >> 23) & 2)) | 1);
                    }
                    c.left--;                                          // PLD などは何もしない
                } else if (condOk(c, cc)) armTab[P][((op >> 16) & 0xFF0) | ((op >> 4) & 15)](c, op);
                else c.left--;
            }
        }
        if (c.held) { c.left += c.held; c.held = 0; if (c.left > 0) continue; }
        break;
    }
    c.debt = -c.left; c.left = 0;
}
void cpuRun(int p, s32 cycles) {
    Cpu &c = cpu[p];
    c.held = 0;
    c.left = cycles - c.debt;
    if (c.left <= 0 && !c.halted) { c.debt = -c.left; c.left = 0; return; }
    if (p) run<1>(c); else run<0>(c);
}

void cpuReset(int p) {
    if (!condTab[14]) buildTables();
    Cpu &c = cpu[p];
    memset(&c, 0, sizeof c);
    c.ctl = 0xDF; c.Z = 1; c.page = ~0u;
    c.vec = p ? 0 : 0xFFFF0000;
}
