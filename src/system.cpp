// メモリ割り当て・I/O・DMA・タイマー・割り込み・全体の進行
#include "core.h"

u8 mainRam[0x400000], sharedWram[0x8000], wram7[0x10000], itcm[0x8000], dtcm[0x4000];
u8 vram[0xA4000], palRam[0x800], oamRam[0x800], bios9[0x1000], bios7[0x4000];
u8 *pgR[2][0x10000], *pgW[2][0x10000];
u8 *vBgA[32], *vBgB[8], *vObjA[16], *vObjB[8], *vTex[4], *vTexPal[8];
u8 *vExtBgA[4], *vExtBgB[4], *vExtObjA, *vExtObjB;
u8 zeroPage[0x20000];
u32 vramEpoch;
Sys sys;
s64 evTime[EV_COUNT];
static const s64 NEVER = 0x7FFFFFFFFFFFFFFFLL;
static s32 sliceLen[2];
static u8 wifiRam[0x8000];

static u32 io[2][0x400];               // 単純なレジスタの控え (0x04000000-0x04000FFF)
static u8 vramCnt[10];                 // A..G, WRAMCNT, H, I
u32 lcdcBanks;                         // LCDC 割り当て中の A-D (bit)
static u32 divCnt, sqrtCnt, sqrtRes; static u64 divNum, divDen, divQ, divR, sqrtIn;

struct Dma { u32 sad, dad, cnt, src, dst; };
static Dma dma[2][4];
struct Timer { u32 reload, ctl, cnt; s64 start; };
static Timer tmr[2][4];
struct Fifo { u32 d[16], rp, n; };
static Fifo fifo[2]; static u32 fifoCnt[2], fifoLast[2], ipcSync[2];

// ================================================================ ページ表
static void mapPages(int p, u32 start, u32 end, u8 *mem, u32 mask, bool w = true) {
    for (u32 a = start; a < end; a += 0x1000) {
        u8 *b = mem ? mem + ((a - start) & mask) : nullptr;
        pgR[p][a >> 12] = b; pgW[p][a >> 12] = w ? b : nullptr;
    }
}
static void flushCode() { cpu[0].page = cpu[1].page = ~0u; }

static void mapWram() {
    switch (vramCnt[7] & 3) {
    case 0: mapPages(0, 0x03000000, 0x04000000, sharedWram, 0x7FFF); mapPages(1, 0x03000000, 0x03800000, wram7, 0xFFFF); break;
    case 1: mapPages(0, 0x03000000, 0x04000000, sharedWram + 0x4000, 0x3FFF); mapPages(1, 0x03000000, 0x03800000, sharedWram, 0x3FFF); break;
    case 2: mapPages(0, 0x03000000, 0x04000000, sharedWram, 0x3FFF); mapPages(1, 0x03000000, 0x03800000, sharedWram + 0x4000, 0x3FFF); break;
    case 3: mapPages(0, 0x03000000, 0x04000000, nullptr, 0); mapPages(1, 0x03000000, 0x03800000, sharedWram, 0x7FFF); break;
    }
}
void remapTcm() {
    Cpu &c = cpu[0];
    mapPages(0, 0, 0x02000000, nullptr, 0);
    mapPages(0, 0x02000000, 0x03000000, mainRam, 0x3FFFFF);
    mapWram();
    c.dtcmBase = c.dtcmReg & 0xFFFFF000; c.dtcmSize = 512u << ((c.dtcmReg >> 1) & 31);
    c.itcmSize = 512u << ((c.itcmReg >> 1) & 31);
    if ((c.cp15ctl & (1 << 16)) && c.dtcmBase < 0x04000000)
        mapPages(0, c.dtcmBase, mn(c.dtcmBase + mx(c.dtcmSize, 0x1000u), 0x04000000u), dtcm, 0x3FFF);
    if (c.cp15ctl & (1 << 18)) mapPages(0, 0, mn(c.itcmSize, 0x02000000u), itcm, 0x7FFF);
    flushCode();
}

static const u32 bankOfs[9] = { 0, 0x20000, 0x40000, 0x60000, 0x80000, 0x90000, 0x94000, 0x98000, 0xA0000 };
static const u32 bankLen[9] = { 0x20000, 0x20000, 0x20000, 0x20000, 0x10000, 0x4000, 0x4000, 0x8000, 0x4000 };

static void put(u8 **tab, u32 idx, u32 cap, u8 *m, u32 len) {
    for (u32 i = 0; i < len / 0x4000; i++) if (idx + i < cap) tab[idx + i] = m + i * 0x4000;
}
static void mapVram() {
    u8 *oldTex[4], *oldPal[8];
    for (int i = 0; i < 4; i++) oldTex[i] = vTex[i];
    for (int i = 0; i < 8; i++) oldPal[i] = vTexPal[i];
    static u8 *lcdc[64];
    u8 *arm7v[2] = { nullptr, nullptr };
    for (auto &p : vBgA) p = nullptr; for (auto &p : vBgB) p = nullptr; for (auto &p : vObjA) p = nullptr; for (auto &p : vObjB) p = nullptr;
    for (auto &p : vTex) p = nullptr; for (auto &p : vTexPal) p = nullptr; for (auto &p : lcdc) p = nullptr;
    for (int i = 0; i < 4; i++) vExtBgA[i] = vExtBgB[i] = nullptr;
    vExtObjA = vExtObjB = nullptr;
    lcdcBanks = 0;
    for (int b = 0; b < 4; b++) if ((vramCnt[b] & 0x87) == 0x80) lcdcBanks |= 1 << b;
    for (int b = 0; b < 9; b++) {
        u8 v = vramCnt[b < 7 ? b : b + 1];
        if (!(v & 0x80)) continue;
        u32 mst = v & 7, ofs = (v >> 3) & 3;
        u8 *m = vram + bankOfs[b]; u32 len = bankLen[b];
        if (b < 2 || b == 7 || b == 8) mst &= 3;
        if (mst == 0) { put(lcdc, bankOfs[b] >> 14, 64, m, len); continue; }
        switch (b) {
        case 0: case 1:
            if (mst == 1) put(vBgA, ofs * 8, 32, m, len);
            else if (mst == 2) put(vObjA, (ofs & 1) * 8, 16, m, len);
            else vTex[ofs] = m;
            break;
        case 2: case 3:
            if (mst == 1) put(vBgA, ofs * 8, 32, m, len);
            else if (mst == 2) arm7v[ofs & 1] = m;
            else if (mst == 3) vTex[ofs] = m;
            else if (mst == 4) { if (b == 2) put(vBgB, 0, 8, m, len); else put(vObjB, 0, 8, m, len); }
            break;
        case 4:
            if (mst == 1) put(vBgA, 0, 32, m, len);
            else if (mst == 2) put(vObjA, 0, 16, m, len);
            else if (mst == 3) put(vTexPal, 0, 8, m, len);
            else if (mst == 4) for (int i = 0; i < 4; i++) vExtBgA[i] = m + i * 0x2000;
            break;
        case 5: case 6: {
            u32 s = (ofs & 1) + (ofs >> 1) * 4;
            if (mst == 1) { put(vBgA, s, 32, m, len); put(vBgA, s + 2, 32, m, len); }
            else if (mst == 2) { put(vObjA, s, 16, m, len); put(vObjA, s + 2, 16, m, len); }
            else if (mst == 3) put(vTexPal, s, 8, m, len);
            else if (mst == 4) { vExtBgA[(ofs & 1) * 2] = m; vExtBgA[(ofs & 1) * 2 + 1] = m + 0x2000; }
            else if (mst == 5) vExtObjA = m;
            break;
        }
        case 7:
            if (mst == 1) { put(vBgB, 0, 8, m, len); put(vBgB, 4, 8, m, len); }
            else for (int i = 0; i < 4; i++) vExtBgB[i] = m + i * 0x2000;
            break;
        case 8:
            if (mst == 1) { for (int i = 2; i < 8; i += 4) { put(vBgB, i, 8, m, len); put(vBgB, i + 1, 8, m, len); } }
            else if (mst == 2) put(vObjB, 0, 8, m, len);
            else vExtObjB = m;
            break;
        }
    }
    for (int i = 0; i < 4; i++) if (oldTex[i] != vTex[i]) vramEpoch++;
    for (int i = 0; i < 8; i++) if (oldPal[i] != vTexPal[i]) vramEpoch++;
    auto region = [&](u32 base, u32 end, u8 **tab, u32 n) {
        for (u32 a = base, i = 0; a < end; a += 0x4000, i++) {
            u8 *m = tab[i % n];
            for (u32 k = 0; k < 4; k++) pgR[0][(a >> 12) + k] = pgW[0][(a >> 12) + k] = m ? m + k * 0x1000 : nullptr;
        }
    };
    region(0x06000000, 0x06200000, vBgA, 32); region(0x06200000, 0x06400000, vBgB, 8);
    region(0x06400000, 0x06600000, vObjA, 16); region(0x06600000, 0x06800000, vObjB, 8);
    region(0x06800000, 0x07000000, lcdc, 64);
    for (u32 a = 0x06000000; a < 0x07000000; a += 0x40000)
        for (int i = 0; i < 2; i++) mapPages(1, a + i * 0x20000, a + (i + 1) * 0x20000, arm7v[i], 0x1FFFF);
    flushCode();
}

// ================================================================ 時刻とイベント
s64 curTime(int p) {
    Cpu &c = cpu[p];
    s32 used = sliceLen[p] - (c.left + c.held);
    if (sliceLen[p] == 0) used = 0;
    s64 t = sys.now + (p ? used : used >> 1);
    return t;
}
void evSet(int e, s64 t) { evTime[e] = t; }

// ================================================================ タイマー
static const u8 tmrShift[4] = { 0, 6, 8, 10 };
static u32 timerValue(int p, int i, s64 t) {
    Timer &m = tmr[p][i];
    if (!(m.ctl & 0x80) || (i && (m.ctl & 4))) return m.cnt;
    u32 v = m.cnt + (u32)((t - m.start) >> tmrShift[m.ctl & 3]);
    if (v >= 0x10000) v = m.reload + (v - 0x10000) % (0x10000 - m.reload);
    return v;
}
static void timerSched(int p, int i) {
    Timer &m = tmr[p][i];
    evTime[EV_TIMER + p * 4 + i] = (!(m.ctl & 0x80) || (i && (m.ctl & 4))) ? NEVER : m.start + ((s64)(0x10000 - m.cnt) << tmrShift[m.ctl & 3]);
}
static void timerOverflow(int p, int i, s64 t) {
    Timer &m = tmr[p][i];
    m.cnt = m.reload; m.start = t;
    if (m.ctl & 0x40) raiseIrq(p, IRQ_TIMER0 + i);
    timerSched(p, i);
    if (i < 3 && (tmr[p][i + 1].ctl & 0x84) == 0x84) { if (++tmr[p][i + 1].cnt >= 0x10000) timerOverflow(p, i + 1, t); }
}
static void timerWrite(int p, int i, u32 v, u32 mask) {
    Timer &m = tmr[p][i];
    s64 t = curTime(p);
    if (mask & 0xFFFF) m.reload = (m.reload & ~mask & 0xFFFF) | (v & mask & 0xFFFF);
    if (mask & 0xFFFF0000) {
        u32 old = m.ctl, n = (v >> 16) & 0xC7;
        if (!(mask & 0x00FF0000)) n = old;
        m.cnt = timerValue(p, i, t);
        if (!(old & 0x80) && (n & 0x80)) m.cnt = m.reload;
        m.ctl = n; m.start = t;
        timerSched(p, i);
    }
}

// ================================================================ DMA
static void dmaRun(int p, int ch, bool gx = false) {
    Dma &d = dma[p][ch];
    u32 word = d.cnt & (1 << 26), max = p ? (ch == 3 ? 0x10000 : 0x4000) : 0x200000;
    u32 n = d.cnt & (max - 1); if (!n) n = max;
    static const s32 inc[4] = { 1, -1, 0, 1 };
    s32 si = inc[(d.cnt >> 23) & 3], di = inc[(d.cnt >> 21) & 3];
    u32 total = n;
    if (word) {
        u32 s = d.src & ~3u, t = d.dst & ~3u;
        if (p == 0 && di == 0 && t == 0x04000400) { for (; n; n--, s += si * 4) gxFifoWrite(memR32<0>(s)); }
        else {
            // 同じページどうしの順方向コピーはまとめて処理
            while (n) {
                u8 *a = (s < 0x10000000) ? pgR[p][s >> 12] : nullptr, *b = (t < 0x10000000) ? pgW[p][t >> 12] : nullptr;
                u32 k = 1;
                if (si == 1 && di == 1 && a && b) {
                    k = mn(n, mn((0x1000 - (s & 0xFFF)) >> 2, (0x1000 - (t & 0xFFF)) >> 2));
                    for (u32 i = 0; i < k; i++) wr32(b + (t & 0xFFF) + i * 4, rd32(a + (s & 0xFFF) + i * 4));
                } else busW32(p, t, busR32(p, s));
                n -= k; s += si * 4 * k; t += di * 4 * k;
            }
        }
        d.src = s; d.dst = t;
    } else {
        u32 s = d.src & ~1u, t = d.dst & ~1u;
        for (; n; n--, s += si * 2, t += di * 2) busW16(p, t, busR16(p, s));
        d.src = s; d.dst = t;
    }
    if (!gx) cpu[p].left -= mn(total * (p ? 1 : 2), 4000u);
    bool rep = (d.cnt & (1 << 25)) && !gx;
    u32 mode = p ? (d.cnt >> 28) & 3 : (d.cnt >> 27) & 7;
    if (!rep || mode == 0) d.cnt &= ~0x80000000u;
    else if (((d.cnt >> 21) & 3) == 3) d.dst = d.dad;
    if (d.cnt & (1 << 30)) raiseIrq(p, IRQ_DMA0 + ch);
}
bool dmaArmed(int p, int mode) {
    for (int i = 0; i < 4; i++) if ((dma[p][i].cnt >> 31) && (p ? (dma[p][i].cnt >> 28) & 3 : (dma[p][i].cnt >> 27) & 7) == (u32)mode) return true;
    return false;
}
void dmaTrigger(int p, int mode) {
    for (int i = 0; i < 4; i++) if ((dma[p][i].cnt >> 31) && (p ? (dma[p][i].cnt >> 28) & 3 : (dma[p][i].cnt >> 27) & 7) == (u32)mode) dmaRun(p, i, mode == 7);
}
static void dmaWrite(int p, u32 off, u32 v, u32 mask) {
    Dma &d = dma[p][off / 12];
    switch (off % 12) {
    case 0: d.sad = ((d.sad & ~mask) | (v & mask)) & 0x0FFFFFFF; break;
    case 4: d.dad = ((d.dad & ~mask) | (v & mask)) & 0x0FFFFFFF; break;
    case 8: {
        u32 old = d.cnt; d.cnt = (old & ~mask) | (v & mask);
        if (!(old >> 31) && (d.cnt >> 31)) {
            d.src = d.sad; d.dst = d.dad;
            u32 mode = p ? (d.cnt >> 28) & 3 : (d.cnt >> 27) & 7;
            if (mode == 0) dmaRun(p, off / 12);
            else if (p == 0 && mode == 7) dmaRun(p, off / 12, true);
            else if (p == 0 && mode == 5) cartRead(0, 0xFFF);   // 転送待ちがあれば流す
        }
        break;
    }
    }
}

// ================================================================ 除算・平方根
static void doDiv() {
    u32 mode = divCnt & 3;
    s64 n = mode == 0 ? (s64)(s32)divNum : (s64)divNum, d = mode == 2 ? (s64)divDen : (s64)(s32)divDen;
    if (d == 0) { divR = n; divQ = n < 0 ? 1 : -1; if (mode == 0) divQ ^= 0xFFFFFFFF00000000ULL; }
    else if (d == -1 && n == (s64)0x8000000000000000ULL) { divQ = n; divR = 0; }
    else if (mode == 0 && d == -1 && n == -0x80000000LL) { divQ = 0x80000000ULL; divR = 0; }
    else { divQ = n / d; divR = n % d; }
}
u32 isqrt64(u64 v) {
    u64 r = 0, b = 1ULL << 62;
    while (b > v) b >>= 2;
    while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; }
    return (u32)r;
}
static void set64(u64 &r, u32 hi, u32 v, u32 mask) {
    if (hi) r = (r & (0xFFFFFFFFULL | ((u64)~mask << 32))) | ((u64)(v & mask) << 32);
    else r = (r & (0xFFFFFFFF00000000ULL | (u64)(~mask))) | (v & mask);
}

// ================================================================ IPC
static u32 fifoStat(int p) {
    Fifo &s = fifo[p], &r = fifo[1 - p];
    return (fifoCnt[p] & 0xC404) | (s.n == 0) | ((s.n == 16) << 1) | ((r.n == 0) << 8) | ((r.n == 16) << 9);
}
static void fifoCntWrite(int p, u32 v, u32 mask) {
    u32 old = fifoCnt[p];
    if (mask & 0xFF) {
        if (v & 8) { fifo[p].n = 0; fifo[p].rp = 0; }
        fifoCnt[p] = (fifoCnt[p] & ~4u) | (v & 4);
        if ((v & 4) && !(old & 4) && fifo[p].n == 0) raiseIrq(p, IRQ_IPCSEND);
    }
    if (mask & 0xFF00) {
        if (v & 0x4000) fifoCnt[p] &= ~0x4000u;
        fifoCnt[p] = (fifoCnt[p] & ~0x8400u) | (v & 0x8400);
        if ((v & 0x400) && !(old & 0x400) && fifo[1 - p].n) raiseIrq(p, IRQ_IPCRECV);
    }
}
static void fifoSend(int p, u32 v) {
    if (!(fifoCnt[p] & 0x8000)) return;
    Fifo &f = fifo[p];
    if (f.n == 16) { fifoCnt[p] |= 0x4000; return; }
    f.d[(f.rp + f.n++) & 15] = v;
    if (f.n == 1 && (fifoCnt[1 - p] & 0x400)) raiseIrq(1 - p, IRQ_IPCRECV);
}
static u32 fifoRecv(int p) {
    Fifo &f = fifo[1 - p];
    if (!(fifoCnt[p] & 0x8000)) return fifoLast[p];
    if (!f.n) { fifoCnt[p] |= 0x4000; return fifoLast[p]; }
    fifoLast[p] = f.d[f.rp]; f.rp = (f.rp + 1) & 15;
    if (--f.n == 0 && (fifoCnt[1 - p] & 4)) raiseIrq(1 - p, IRQ_IPCSEND);
    return fifoLast[p];
}

// ================================================================ I/O
static u32 dispstatRead(int p) {
    u32 v = sys.dispstat[p] & 0xFFB8;
    if (sys.vcount >= 192 && sys.vcount < 262) v |= 1;
    if (evTime[EV_HBLANK] > evTime[EV_LINE]) v |= 2;
    if (sys.vcount == ((v >> 8) | ((v & 0x80) << 1))) v |= 4;
    return v | (sys.vcount << 16);
}
static u32 ioRead(int p, u32 a) {   // a は 4 の倍数
    if (a >= 0x04100000 && a < 0x04800000) {
        if (a == 0x04100000) return fifoRecv(p);
        if (a == 0x04100010) return cartData(p);
        return 0;
    }
    u32 o = a & 0xFFFFFF;
    if (p == 1) {
        if (a >= 0x04800000) {
            u32 w = a & 0x7FFC;
            if (w == 0x03C) return 0x0200;               // W_POWERSTATE
            if (w == 0x158 || w == 0x15C || w == 0x180) return 0;
            if (w == 0x000) return 0x1440;
            return rd32(wifiRam + w);
        }
        if (o >= 0x400 && o < 0x520) return spuRead(o);
    } else {
        if (o >= 0x320 && o < 0x6A4) return gxRead(o);
        if (o >= 0x1000 && o < 0x1070) return gpu2dRead(1, o - 0x1000);
        if (o < 0x70 && o != 4) return o == 0x64 ? captureRead() : gpu2dRead(0, o);
    }
    switch (o) {
    case 0x004: return dispstatRead(p);
    case 0x0B0: case 0x0BC: case 0x0C8: case 0x0D4: return dma[p][(o - 0xB0) / 12].sad;
    case 0x0B4: case 0x0C0: case 0x0CC: case 0x0D8: return dma[p][(o - 0xB0) / 12].dad;
    case 0x0B8: case 0x0C4: case 0x0D0: case 0x0DC: return dma[p][(o - 0xB0) / 12].cnt;
    case 0x100: case 0x104: case 0x108: case 0x10C: { int i = (o >> 2) & 3; return timerValue(p, i, curTime(p)) | (tmr[p][i].ctl << 16); }
    case 0x130: return (~sys.keys & 0x3FF) | (io[p][0x130 >> 2] & 0xFFFF0000);
    case 0x134: return (io[p][0x134 >> 2] & 0xFFFF) | ((((~sys.keys >> 10) & 3) | 0x3C | (sys.touch ? 0 : 0x40)) << 16);
    case 0x138: return p ? rtcRead() : 0;
    case 0x180: return (ipcSync[p] & 0x4F00) | ((ipcSync[1 - p] >> 8) & 15);
    case 0x184: return fifoStat(p);
    case 0x1A0: case 0x1A4: case 0x1A8: case 0x1AC: return cartRead(p, o);
    case 0x1C0: return p ? spiRead() : 0;
    case 0x204: return io[0][0x204 >> 2] & (p ? 0xFF80 : 0xFFFF);
    case 0x208: return cpu[p].ime;
    case 0x210: return cpu[p].ie;
    case 0x214: return cpu[p].iflag;
    case 0x240: if (p) return ((vramCnt[2] & 0x87) == 0x82) | (((vramCnt[3] & 0x87) == 0x82) << 1) | ((vramCnt[7] & 3) << 8);
        return vramCnt[0] | (vramCnt[1] << 8) | (vramCnt[2] << 16) | (vramCnt[3] << 24);
    case 0x244: return p ? 0 : vramCnt[4] | (vramCnt[5] << 8) | (vramCnt[6] << 16) | (vramCnt[7] << 24);
    case 0x248: return p ? 0 : vramCnt[8] | (vramCnt[9] << 8);
    case 0x280: return divCnt | ((divDen == 0) << 14);
    case 0x290: return (u32)divNum; case 0x294: return (u32)(divNum >> 32);
    case 0x298: return (u32)divDen; case 0x29C: return (u32)(divDen >> 32);
    case 0x2A0: return (u32)divQ; case 0x2A4: return (u32)(divQ >> 32);
    case 0x2A8: return (u32)divR; case 0x2AC: return (u32)(divR >> 32);
    case 0x2B0: return sqrtCnt; case 0x2B4: return sqrtRes;
    case 0x2B8: return (u32)sqrtIn; case 0x2BC: return (u32)(sqrtIn >> 32);
    case 0x300: return 1;
    case 0x304: return p ? io[1][0x304 >> 2] : sys.powcnt1;
    }
    return o < 0x1000 ? io[p][o >> 2] : 0;
}
static void ioWrite(int p, u32 a, u32 v, u32 mask) {
    u32 o = a & 0xFFFFFF;
    if (p == 1) {
        if (a >= 0x04800000) { u32 w = a & 0x7FFC; if (w == 0x010) wr32(wifiRam + w, rd32(wifiRam + w) & ~(v & mask)); else wr32(wifiRam + w, (rd32(wifiRam + w) & ~mask) | (v & mask)); return; }
        if (o >= 0x400 && o < 0x520) { spuWrite(o, v, mask); return; }
    } else {
        if (o >= 0x320 && o < 0x6A4) { gxWrite(o, v, mask); return; }
        if (o >= 0x1000 && o < 0x1070) { gpu2dWrite(1, o - 0x1000, v, mask); return; }
        if (o < 0x70 && o != 4) { if (o == 0x64) captureWrite(v, mask); else gpu2dWrite(0, o, v, mask); return; }
    }
    if (o < 0x1000) io[p][o >> 2] = (io[p][o >> 2] & ~mask) | (v & mask);
    switch (o) {
    case 0x004: sys.dispstat[p] = (sys.dispstat[p] & ~(mask & 0xFFB8)) | (v & mask & 0xFFB8); break;
    case 0x0B0: case 0x0B4: case 0x0B8: case 0x0BC: case 0x0C0: case 0x0C4: case 0x0C8: case 0x0CC: case 0x0D0: case 0x0D4: case 0x0D8: case 0x0DC:
        dmaWrite(p, o - 0xB0, v, mask); break;
    case 0x100: case 0x104: case 0x108: case 0x10C: timerWrite(p, (o >> 2) & 3, v, mask); break;
    case 0x138: if (p) rtcWrite(v, mask); break;
    case 0x180:
        ipcSync[p] = (ipcSync[p] & ~(mask & 0x4F00)) | (v & mask & 0x4F00);
        if ((v & mask & 0x2000) && (ipcSync[1 - p] & 0x4000)) raiseIrq(1 - p, IRQ_IPCSYNC);
        break;
    case 0x184: fifoCntWrite(p, v, mask); break;
    case 0x188: fifoSend(p, v); break;
    case 0x1A0: case 0x1A4: case 0x1A8: case 0x1AC: cartWrite(p, o, v, mask); break;
    case 0x1C0: if (p) spiWrite(v, mask); break;
    case 0x208: cpu[p].ime = (cpu[p].ime & ~mask) | (v & mask & 1); cpuIrqChanged(p); break;
    case 0x210: cpu[p].ie = (cpu[p].ie & ~mask) | (v & mask); cpuIrqChanged(p); break;
    case 0x214: cpu[p].iflag &= ~(v & mask); if (p == 0) gxIrqCheck(); break;
    case 0x240: case 0x244: case 0x248: {
        if (p) break;
        bool ch = false, wr = false;
        for (int i = 0; i < 4; i++) if (mask & (0xFFu << (i * 8))) {
            u32 k = o - 0x240 + i; if (k >= 10) continue;
            u8 n = v >> (i * 8);
            if (vramCnt[k] != n) { vramCnt[k] = n; if (k == 7) wr = true; else ch = true; }
        }
        if (ch) mapVram();
        if (wr) remapTcm();
        break;
    }
    case 0x280: if (!p) { divCnt = v & 3; doDiv(); } break;
    case 0x290: case 0x294: if (!p) { set64(divNum, o & 4, v, mask); doDiv(); } break;
    case 0x298: case 0x29C: if (!p) { set64(divDen, o & 4, v, mask); doDiv(); } break;
    case 0x2B0: case 0x2B8: case 0x2BC:
        if (p) break;
        if (o == 0x2B0) sqrtCnt = v & 1; else set64(sqrtIn, o & 4, v, mask);
        sqrtRes = isqrt64(sqrtCnt ? sqrtIn : (sqrtIn & 0xFFFFFFFF));
        break;
    case 0x300: if (p && (mask & 0xFF00)) { if ((v & 0xC000) == 0x8000) { cpu[1].halted = 1; cpuKick(1); } } break;
    case 0x304: if (!p) sys.powcnt1 = (sys.powcnt1 & ~mask) | (v & mask & 0x820F); break;
    }
}
u32 slowRead(int p, u32 a, int size) {
    u32 sh = (a & 3) * 8, w = 0;
    u32 seg = a >> 24;
    if (seg == 4) w = ioRead(p, a & ~3u);
    else if (p == 0 && seg == 5) w = rd32(palRam + (a & 0x7FC));
    else if (p == 0 && seg == 7) w = rd32(oamRam + (a & 0x7FC));
    else if (p == 0 && a >= 0xFFFF0000) w = rd32(bios9 + (a & 0xFFC));
    else if (seg >= 8 && seg <= 10) w = 0xFFFFFFFF;
    w >>= sh;
    return size == 4 ? w : size == 2 ? w & 0xFFFF : w & 0xFF;
}
void slowWrite(int p, u32 a, u32 v, int size) {
    u32 sh = (a & 3) * 8, mask = size == 4 ? ~0u : (size == 2 ? 0xFFFFu : 0xFFu) << sh;
    u32 seg = a >> 24;
    if (seg == 4) { ioWrite(p, a & ~3u, v << sh, mask); return; }
    if (p == 0 && size > 1 && (seg == 5 || seg == 7)) {
        u8 *m = (seg == 5 ? palRam : oamRam) + (a & 0x7FC);
        wr32(m, (rd32(m) & ~mask) | ((v << sh) & mask));
    }
}

// ================================================================ 進行
static const s32 LINE = 2130, HBL = 1606, SLICE = 220;

static void lineEvent() {
    sys.vcount++;
    if (sys.vcount == 263) { sys.vcount = 0; gpu2dFrameStart(); }
    if (sys.vcount == 192) {
        gxVblank();
        for (int p = 0; p < 2; p++) if (sys.dispstat[p] & 8) raiseIrq(p, IRQ_VBLANK);
        dmaTrigger(0, 1); dmaTrigger(1, 1);
        sys.frame++; sys.frameDone = 1;
    }
    if (sys.vcount == 214 && !sys.skipRender) gxSnapshot();
    for (int p = 0; p < 2; p++) {
        u32 d = sys.dispstat[p];
        if ((d & 0x20) && sys.vcount == ((d >> 8) | ((d & 0x80) << 1))) raiseIrq(p, IRQ_VCOUNT);
    }
    gpu2dWindowLine(sys.vcount);
    spuCatchUp(sys.now);
}
static void hblankEvent() {
    if (sys.vcount < 192) {
        gpu2dLine(sys.vcount);
        dmaTrigger(0, 2);
    }
    for (int p = 0; p < 2; p++) if (sys.dispstat[p] & 0x10) raiseIrq(p, IRQ_HBLANK);
}
void runFrame() {
    sys.frameDone = 0;
    while (!sys.frameDone) {
        s64 next = evTime[0];
        for (int i = 1; i < EV_COUNT; i++) if (evTime[i] < next) next = evTime[i];
        bool h0 = cpu[0].halted && !(cpu[0].ie & cpu[0].iflag), h1 = cpu[1].halted && !(cpu[1].ie & cpu[1].iflag);
        if (!(h0 && h1)) {
            if (!(h0 || h1)) next = mn(next, sys.now + SLICE);
            else next = mn(next, sys.now + SLICE * 4);
            s32 n = (s32)(next - sys.now);
            if (n > 0) {
                sliceLen[0] = n * 2; cpuRun(0, n * 2); sliceLen[0] = 0;
                sliceLen[1] = n; cpuRun(1, n); sliceLen[1] = 0;
            }
        }
        sys.now = next;
        for (int i = 0; i < EV_COUNT; i++) while (evTime[i] <= sys.now) {
            s64 t = evTime[i];
            if (i == EV_HBLANK) { evTime[i] = t + LINE; hblankEvent(); }
            else if (i == EV_LINE) { evTime[i] = t + LINE; lineEvent(); }
            else if (i == EV_CART) { evTime[i] = NEVER; cartEvent(); }
            else timerOverflow((i - EV_TIMER) >> 2, (i - EV_TIMER) & 3, t);
        }
    }
}

// ================================================================ 起動
static void code(u8 *b, u32 off, const u32 *src, int n) { for (int i = 0; i < n; i++) wr32(b + off + i * 4, src[i]); }

void systemReset() {
    memset(mainRam, 0, sizeof mainRam); memset(sharedWram, 0, sizeof sharedWram); memset(wram7, 0, sizeof wram7);
    memset(itcm, 0, sizeof itcm); memset(dtcm, 0, sizeof dtcm); memset(vram, 0, sizeof vram);
    memset(palRam, 0, sizeof palRam); memset(oamRam, 0, sizeof oamRam); memset(io, 0, sizeof io);
    memset(vramCnt, 0, sizeof vramCnt); memset(dma, 0, sizeof dma); memset(tmr, 0, sizeof tmr);
    memset(fifo, 0, sizeof fifo); memset(wifiRam, 0, sizeof wifiRam); memset(pgR, 0, sizeof pgR); memset(pgW, 0, sizeof pgW);
    for (int i = 0; i < 2; i++) { fifoCnt[i] = fifoLast[i] = ipcSync[i] = 0; sliceLen[i] = 0; }
    divCnt = sqrtCnt = sqrtRes = 0; divNum = divDen = divQ = divR = sqrtIn = 0;
    u32 k = sys.keys; memset(&sys, 0, sizeof sys); sys.keys = k;
    sys.vcount = 0; sys.powcnt1 = 0x820F;
    for (auto &e : evTime) e = NEVER;
    evTime[EV_HBLANK] = HBL; evTime[EV_LINE] = LINE;
    cpuReset(0); cpuReset(1);

    // BIOS の割り込み入口（自作の小さな処理）
    static const u32 irq9[] = { 0xE92D500F, 0xEE190F11, 0xE1A00620, 0xE1A00600, 0xE2800901, 0xE28FE000, 0xE510F004, 0xE8BD500F, 0xE25EF004 };
    static const u32 irq7[] = { 0xE92D500F, 0xE3A00301, 0xE28FE000, 0xE510F004, 0xE8BD500F, 0xE25EF004 };
    static const u32 jmp[] = { 0xEA000038 }, loop[] = { 0xEAFFFFFE };
    memset(bios9, 0, sizeof bios9); memset(bios7, 0, sizeof bios7);
    for (int i = 0; i < 8; i++) { code(bios9, i * 4, loop, 1); code(bios7, i * 4, loop, 1); }
    code(bios9, 0x18, jmp, 1); code(bios9, 0x100, irq9, 9);
    code(bios7, 0x18, jmp, 1); code(bios7, 0x100, irq7, 6);

    vramCnt[7] = 3;
    mapPages(1, 0, 0x4000, bios7, 0x3FFF, false);
    mapPages(1, 0x02000000, 0x03000000, mainRam, 0x3FFFFF);
    mapPages(1, 0x03800000, 0x04000000, wram7, 0xFFFF);
    cpu[0].cp15ctl = 0x00052078; cpu[0].dtcmReg = 0x0300000A; cpu[0].itcmReg = 0x20;
    remapTcm(); mapVram();
    cartReset(); spiReset(); gpu2dReset(); gpu3dReset(); spuReset();

    // ヘッダーと本体を RAM へ置き、本体から直接起動する
    if (romSize < 0x8000) return;
    for (u32 i = 0; i < 0x170; i++) mainRam[0x3FFE00 + i] = rom[i];
    for (int p = 0; p < 2; p++) {
        u32 *h = (u32 *)(rom + 0x20 + p * 0x10), src = h[0], entry = h[1], dst = h[2], len = h[3];
        for (u32 i = 0; i + 4 <= ((len + 3) & ~3u) && src + i + 4 <= romSize; i += 4) busW32(p, dst + i, rd32(rom + src + i));
        cpu[p].pc = entry; cpu[p].R[12] = cpu[p].R[14] = entry;
    }
    u8 *m = mainRam + 0x3FF000;
    wr32(m + 0x800, 0x00001FC2); wr32(m + 0x804, 0x00001FC2); wr16(m + 0x808, rd16(rom + 0x15E)); wr16(m + 0x80A, rd16(rom + 0x6C));
    wr16(m + 0x850, 0x5835); wr16(m + 0x880, 7); wr16(m + 0x884, 6);
    wr32(m + 0xC00, 0x00001FC2); wr32(m + 0xC04, 0x00001FC2); wr16(m + 0xC08, rd16(rom + 0x15E)); wr16(m + 0xC0A, rd16(rom + 0x6C));
    wr16(m + 0xC10, 0x5835); wr16(m + 0xC40, 1);
    memcpy(m + 0xC80, firmware + 0x3FF00, 0x70);
    cpu[0].R[13] = 0x03002F7C; cpu[0].bankSp[2] = 0x03003F80; cpu[0].bankSp[3] = 0x03003FC0;
    cpu[1].R[13] = 0x0380FD80; cpu[1].bankSp[2] = 0x0380FF80; cpu[1].bankSp[3] = 0x0380FFC0;
}
