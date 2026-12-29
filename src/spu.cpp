// 音源 16ch + 取り込み
#include "core.h"

s16 audioOut[4096 * 2]; u32 audioCount;
struct Ch { u32 cnt, sad, tmr, pnt, len; u32 pos, acc; s32 cur; bool on; s32 ad, adL; s32 ix, ixL; u32 noise; };
static Ch ch[16];
static u32 master, bias, capCnt[2], capDad[2], capLen[2], capPos[2], capAcc[2];
static s64 spuTime;
static const s16 stepTab[89] = {   // IMA ADPCM の標準の表
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767 };
static const s8 ixTab[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

void spuReset() {
    memset(ch, 0, sizeof ch); master = 0; bias = 0x200; capCnt[0] = capCnt[1] = 0; spuTime = 0; audioCount = 0;
}
static u32 capReg[4];
u32 spuRead(u32 o) {
    if (o < 0x500) { Ch &c = ch[(o >> 4) & 15]; return (o & 12) == 0 ? (c.cnt & 0x7FFFFFFF) | ((u32)c.on << 31) : 0; }
    switch (o) { case 0x500: return master; case 0x504: return bias; case 0x508: return capCnt[0] | (capCnt[1] << 8); case 0x510: return capDad[0]; case 0x518: return capDad[1]; }
    return 0;
}
static void start(int i) {
    Ch &c = ch[i];
    c.on = true; c.acc = 0; c.pos = 0; c.cur = 0; c.noise = 0x7FFF;
    u32 f = (c.cnt >> 29) & 3;
    if (f == 2) { u32 h = memR32<1>(c.sad); c.ad = c.adL = (s16)h; c.ix = c.ixL = mn((h >> 16) & 127, 88u); c.pos = 8; }
    c.pos--;   // 最初の1歩で先頭のサンプルを読む
}
void spuWrite(u32 o, u32 v, u32 mask) {
    spuCatchUp(curTime(1));
    if (o < 0x500) {
        int i = (o >> 4) & 15; Ch &c = ch[i];
        switch (o & 12) {
        case 0: {
            u32 old = c.cnt; c.cnt = (c.cnt & ~mask) | (v & mask);
            if (mask & 0x80000000) { if (!(c.cnt >> 31)) c.on = false; else if (!(old >> 31) || !c.on) start(i); }
            break;
        }
        case 4: c.sad = ((c.sad & ~mask) | (v & mask)) & 0x07FFFFFC; break;
        case 8: { u32 r = c.tmr | (c.pnt << 16); r = (r & ~mask) | (v & mask); c.tmr = r & 0xFFFF; c.pnt = r >> 16; break; }
        case 12: c.len = ((c.len & ~mask) | (v & mask)) & 0x3FFFFF; break;
        }
        return;
    }
    switch (o) {
    case 0x500: master = (master & ~mask) | (v & mask & 0xBF7F); break;
    case 0x504: bias = (bias & ~mask) | (v & mask & 0x3FF); break;
    case 0x508: for (int i = 0; i < 2; i++) if (mask & (0xFFu << (i * 8))) { u32 n = (v >> (i * 8)) & 0x8F; if (!(capCnt[i] & 0x80) && (n & 0x80)) { capPos[i] = 0; capAcc[i] = 0; } capCnt[i] = n; } break;
    case 0x510: case 0x518: { int i = (o >> 3) & 1; capDad[i] = ((capDad[i] & ~mask) | (v & mask)) & 0x07FFFFFC; break; }
    case 0x514: case 0x51C: { int i = (o >> 3) & 1; capLen[i] = mx(((capLen[i] & ~mask) | (v & mask)) & 0xFFFF, 1u); break; }
    }
}
static INLINE void step(int i, Ch &c) {                              // 次のサンプルへ
    u32 f = (c.cnt >> 29) & 3, rep = (c.cnt >> 27) & 3;
    c.pos++;
    if (f == 3) {
        if (i >= 14) { if (c.noise & 1) { c.noise = (c.noise >> 1) ^ 0x6000; c.cur = -0x7FFF; } else { c.noise >>= 1; c.cur = 0x7FFF; } }
        else if (i >= 8) c.cur = (c.pos & 7) > (6 - ((c.cnt >> 24) & 7)) && ((c.cnt >> 24) & 7) != 7 ? 0x7FFF : -0x7FFF;
        return;
    }
    static const u8 sh[3] = { 2, 1, 3 };                             // 1ワードあたりのサンプル数 (log2)
    u32 end = (c.pnt + c.len) << sh[f], lp = c.pnt << sh[f];
    if (c.pos >= end) {
        if (rep == 1 && c.len) { c.pos = lp; if (f == 2) { c.ad = c.adL; c.ix = c.ixL; } }
        else { c.on = false; c.cur = 0; return; }
    }
    if (f == 0) c.cur = (s32)(s8)memR8<1>(c.sad + c.pos) << 8;
    else if (f == 1) c.cur = (s16)memR16<1>(c.sad + c.pos * 2);
    else {
        if (c.pos == lp) { c.adL = c.ad; c.ixL = c.ix; }
        u32 n = memR8<1>(c.sad + (c.pos >> 1)); n = (c.pos & 1) ? n >> 4 : n & 15;
        s32 s = stepTab[c.ix], d = s >> 3;
        if (n & 1) d += s >> 2; if (n & 2) d += s >> 1; if (n & 4) d += s;
        c.ad = (n & 8) ? mx(c.ad - d, -0x7FFF) : mn(c.ad + d, 0x7FFF);
        c.ix = mx(0, mn(88, c.ix + ixTab[n & 7])); c.cur = c.ad;
    }
}
static void capture(int i, s32 v) {
    if (!(capCnt[i] & 0x80)) return;
    u32 per = 0x10000 - ch[i * 2 + 1].tmr; v = mx(-0x8000, mn(0x7FFF, v));
    capAcc[i] += 512;
    while (capAcc[i] >= per) {
        capAcc[i] -= per;
        if (capCnt[i] & 8) { memW8<1>(capDad[i] + capPos[i], v >> 8); capPos[i]++; } else { memW16<1>(capDad[i] + capPos[i], v); capPos[i] += 2; }
        if (capPos[i] >= capLen[i] * 4) { capPos[i] = 0; if (capCnt[i] & 4) { capCnt[i] &= ~0x80; return; } }
    }
}
void spuCatchUp(s64 t) {
    static const u8 divs[4] = { 0, 1, 2, 4 };
    while (spuTime + 1024 <= t) {
        spuTime += 1024;
        s32 L = 0, R = 0, cl[4] = {}, cr[4] = {};
        for (int i = 0; i < 16; i++) {
            Ch &c = ch[i]; if (!c.on) continue;
            u32 per = 0x10000 - c.tmr;
            c.acc += 512; while (c.acc >= per && c.on) { c.acc -= per; step(i, c); }
            s32 vol = c.cnt & 127; if (vol == 127) vol = 128;
            s32 pan = (c.cnt >> 16) & 127; if (pan == 127) pan = 128;
            s32 s = (c.cur * vol) >> divs[(c.cnt >> 8) & 3];         // 7bit 小数
            s32 l = (s >> 3) * (128 - pan) >> 7, r = (s >> 3) * pan >> 7;   // 4bit 小数
            if (i < 4) { cl[i] = l; cr[i] = r; if ((i == 1 && (master & 0x1000)) || (i == 3 && (master & 0x2000))) continue; }
            L += l; R += r;
        }
        capture(0, ((capCnt[0] & 2) ? cl[0] + cr[0] : L) >> 4); capture(1, ((capCnt[1] & 2) ? cl[2] + cr[2] : R) >> 4);
        s32 ol, or_;
        switch ((master >> 8) & 3) { case 0: ol = L; break; case 1: ol = cl[1]; break; case 2: ol = cl[3]; break; default: ol = cl[1] + cl[3]; }
        switch ((master >> 10) & 3) { case 0: or_ = R; break; case 1: or_ = cr[1]; break; case 2: or_ = cr[3]; break; default: or_ = cr[1] + cr[3]; }
        s32 mv = master & 127; if (mv == 127) mv = 128; if (!(master & 0x8000)) mv = 0;
        ol = (ol >> 4) * mv >> 7; or_ = (or_ >> 4) * mv >> 7;
        if (audioCount < 4096) { audioOut[audioCount * 2] = mx(-32768, mn(32767, ol)); audioOut[audioCount * 2 + 1] = mx(-32768, mn(32767, or_)); audioCount++; }
    }
}
