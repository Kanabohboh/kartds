// 2D エンジン A/B と画面取り込み
#include "core.h"

u32 outA[256 * 192 * 2], outB[256 * 192 * 2], outLine[192 * 4];
extern u32 disp3d;
static u32 reg[2][0x70 / 4];
static s32 affX[2][2], affY[2][2];
static bool winV[2][2];
static u32 capCnt, capOn;
u32 capSeen;
// 3D 入りの画面を丸ごと取り込んだ VRAM バンクを覚えておき、それを表示する画素を HD の写しに差し替える
u32 capFrame[4], capShown[2], capNow;      // 取り込んだフレーム番号 / 各画面が表示中の写し(バンク+1) / 今回の取り込み先(+1)
static u8 bgTag[256], objTag[256];
static u32 col8[0x8000];

static u16 bgLine[4][256];             // bit15 = 不透明
static u16 objCol[256]; static u8 objPri[256], objFlg[256], objAlpha[256];   // flg: 1=半透明 2=ビットマップ
static u8 win[256], objWin[256];

u32 dispCntA() { return reg[0][0]; }
static INLINE u32 bgcnt(int e, int n) { return (reg[e][(8 + (n >> 1) * 4) / 4] >> ((n & 1) * 16)) & 0xFFFF; }

void gpu2dReset() {
    memset(reg, 0, sizeof reg); memset(affX, 0, sizeof affX); memset(affY, 0, sizeof affY); capCnt = capOn = 0; memset(capFrame, 0, sizeof capFrame);
    for (u32 c = 0; c < 0x8000; c++) { u32 r = c & 31, g = (c >> 5) & 31, b = c >> 10; col8[c] = ((r << 3) | (r >> 2)) | (((g << 3) | (g >> 2)) << 8) | (((b << 3) | (b >> 2)) << 16); }
}
u32 gpu2dRead(int e, u32 o) { if (o == 0x60 && e == 0) return disp3d; return (o < 0x10 || (o >= 0x48 && o < 0x54) || o == 0x6C) ? reg[e][o >> 2] : 0; }
void gpu2dWrite(int e, u32 o, u32 v, u32 mask) {
    if (o == 0x60) { if (e == 0) disp3d = (disp3d & ~mask) | (v & mask & 0x4FFF); return; }
    u32 &r = reg[e][o >> 2]; r = (r & ~mask) | (v & mask);
    if (o == 0x28 || o == 0x38) affX[e][o == 0x38] = (s32)(r << 4) >> 4;
    if (o == 0x2C || o == 0x3C) affY[e][o == 0x3C] = (s32)(r << 4) >> 4;
}
void captureWrite(u32 v, u32 mask) { capCnt = (capCnt & ~mask) | (v & mask); if (v & mask & 0x80000000) capSeen = capCnt; }
u32 captureRead() { return capCnt; }
void gpu2dFrameStart() {
    for (int e = 0; e < 2; e++) for (int i = 0; i < 2; i++) { affX[e][i] = (s32)(reg[e][(0x28 + i * 16) / 4] << 4) >> 4; affY[e][i] = (s32)(reg[e][(0x2C + i * 16) / 4] << 4) >> 4; }
    capOn = capCnt >> 31; capNow = 0; capShown[0] = capShown[1] = 0;
    u32 bk = (capCnt >> 16) & 3;
    if (capOn && (lcdcBanks & (1 << bk))) {
        capFrame[bk] = 0;
        // 256x192 全面・A面のみ(または 100%)・3D 表示中
        if (((capCnt >> 20) & 3) == 3 && !((capCnt >> 18) & 3) && !((capCnt >> 29) & 3) && (dispCntA() & 8)) { capFrame[bk] = sys.frame + 1; capNow = bk + 1; }
    }
}
void gpu2dWindowLine(int y) {
    for (int e = 0; e < 2; e++) for (int i = 0; i < 2; i++) {
        u32 v = reg[e][0x44 / 4] >> (i * 16);
        if ((u32)(y & 255) == (v & 255)) winV[e][i] = false;
        if ((u32)(y & 255) == ((v >> 8) & 255)) winV[e][i] = true;
    }
}

static INLINE const u8 *bgMem(int e, u32 a) { const u8 *p = e ? vBgB[(a >> 14) & 7] : vBgA[(a >> 14) & 31]; return p ? p + (a & 0x3FFF) : zeroPage; }
static INLINE const u8 *objMem(int e, u32 a) { const u8 *p = e ? vObjB[(a >> 14) & 7] : vObjA[(a >> 14) & 15]; return p ? p + (a & 0x3FFF) : zeroPage; }

static INLINE u32 capPixel(const u8 *m, int x, int y) {              // 写しの同じ位置を指していればバンク+1
    unsigned long d = (unsigned long)m - (unsigned long)vram;
    if (d >= 0x80000 || (d & 0x1FFFF) != (unsigned long)(y * 512 + x * 2)) return 0;
    u32 b = d >> 17; return capFrame[b] && sys.frame + 1 - capFrame[b] < 5 ? b + 1 : 0;
}
static void drawText(int e, int n, int y, u16 *o) {
    u32 dc = reg[e][0], bc = bgcnt(e, n), sc = reg[e][(0x10 + n * 4) / 4];
    u32 hofs = sc & 511, vofs = (sc >> 16) & 511;
    u32 chr = ((bc >> 2) & 15) * 0x4000, scr = ((bc >> 8) & 31) * 0x800;
    if (!e) { chr += ((dc >> 24) & 7) * 0x10000; scr += ((dc >> 27) & 7) * 0x10000; }
    u32 mos = reg[e][0x4C / 4], mv = (bc & 0x40) ? ((mos >> 4) & 15) + 1 : 1;
    u32 yy = (y - y % mv + vofs) & 511;
    u32 wide = bc & 0x4000, tall = bc & 0x8000;
    u32 row = scr + ((yy >> 3) & 31) * 64;
    if (tall && (yy & 256)) row += wide ? 0x1000 : 0x800;
    const u16 *pal = (const u16 *)(palRam + e * 0x400);
    bool c256 = bc & 0x80;
    const u16 *ext = nullptr;
    if (c256 && (dc & (1 << 30))) { u32 s = n + ((n < 2 && (bc & 0x2000)) ? 2 : 0); ext = (const u16 *)(e ? vExtBgB[s] : vExtBgA[s]); if (!ext) ext = (const u16 *)zeroPage; }
    for (int x = -(int)(hofs & 7); x < 256; x += 8) {
        u32 xx = (x + hofs) & 511;
        u32 ma = row + ((xx >> 3) & 31) * 2 + ((wide && (xx & 256)) ? 0x800 : 0);
        u32 t = rd16(bgMem(e, ma)), ty = (t & 0x800) ? 7 - (yy & 7) : yy & 7;
        u32 fx = (t & 0x400) ? 7 : 0;
        if (c256) {
            const u8 *d = bgMem(e, chr + (t & 0x3FF) * 64 + ty * 8);
            if (!(rd32(d) | rd32(d + 4))) continue;
            const u16 *pl = ext ? ext + (t >> 12) * 256 : pal;
            for (u32 k = 0; k < 8; k++) { u32 c = d[k ^ fx]; if (c && (u32)(x + k) < 256) o[x + k] = pl[c] | 0x8000; }
        } else {
            u32 d = rd32(bgMem(e, chr + (t & 0x3FF) * 32 + ty * 4));
            if (!d) continue;
            const u16 *pl = pal + (t >> 12) * 16;
            for (u32 k = 0; k < 8; k++) { u32 c = (d >> ((k ^ fx) * 4)) & 15; if (c && (u32)(x + k) < 256) o[x + k] = pl[c] | 0x8000; }
        }
    }
}
static void drawAffine(int e, int n, int y, u16 *o, int kind) {      // kind 0=通常 1=拡張 2=大画面
    u32 dc = reg[e][0], bc = bgcnt(e, n), a = 0x20 + (n - 2) * 16;
    s32 pa = (s16)reg[e][a / 4], pc = (s16)reg[e][a / 4 + 1];
    s32 X = affX[e][n - 2], Y = affY[e][n - 2];
    const u16 *pal = (const u16 *)(palRam + e * 0x400);
    u32 sz = bc >> 14; bool wrap = bc & 0x2000;
    if (kind == 2 || (kind == 1 && (bc & 0x80))) {
        static const u16 W[4] = { 128, 256, 512, 512 }, H[4] = { 128, 256, 256, 512 };
        u32 w = W[sz], h = H[sz], base = ((bc >> 8) & 31) * 0x4000; bool direct = bc & 4;
        if (kind == 2) { w = (sz & 1) ? 1024 : 512; h = (sz & 1) ? 512 : 1024; base = 0; direct = false; }
        for (int x = 0; x < 256; x++, X += pa, Y += pc) {
            u32 px = X >> 8, py = Y >> 8;
            if (wrap) { px &= w - 1; py &= h - 1; } else if (px >= w || py >= h) continue;
            if (direct) { const u8 *m = bgMem(e, base + (py * w + px) * 2); u32 c = rd16(m); if (c & 0x8000) { o[x] = c; if (u32 t = capPixel(m, x, y)) { bgTag[x] = n; capShown[e] = t; } } }
            else { u32 c = *bgMem(e, base + py * w + px); if (c) o[x] = pal[c] | 0x8000; }
        }
        return;
    }
    u32 size = 128 << sz, chr = ((bc >> 2) & 15) * 0x4000, scr = ((bc >> 8) & 31) * 0x800;
    if (!e) { chr += ((dc >> 24) & 7) * 0x10000; scr += ((dc >> 27) & 7) * 0x10000; }
    const u16 *ext = nullptr;
    if (kind == 1 && (dc & (1 << 30))) { ext = (const u16 *)(e ? vExtBgB[n] : vExtBgA[n]); if (!ext) ext = (const u16 *)zeroPage; }
    for (int x = 0; x < 256; x++, X += pa, Y += pc) {
        u32 px = X >> 8, py = Y >> 8;
        if (wrap) { px &= size - 1; py &= size - 1; } else if (px >= size || py >= size) continue;
        if (kind == 0) {
            u32 t = *bgMem(e, scr + (py >> 3) * (size >> 3) + (px >> 3)), c = *bgMem(e, chr + t * 64 + (py & 7) * 8 + (px & 7));
            if (c) o[x] = pal[c] | 0x8000;
        } else {
            u32 t = rd16(bgMem(e, scr + ((py >> 3) * (size >> 3) + (px >> 3)) * 2));
            u32 tx = (t & 0x400) ? 7 - (px & 7) : px & 7, ty = (t & 0x800) ? 7 - (py & 7) : py & 7;
            u32 c = *bgMem(e, chr + (t & 0x3FF) * 64 + ty * 8 + tx);
            if (c) o[x] = (ext ? ext[(t >> 12) * 256 + c] : pal[c]) | 0x8000;
        }
    }
}

static void drawObj(int e, int y) {
    memset(objPri, 4, 256); memset(objWin, 0, 256); memset(objTag, 0, 256);
    u32 dc = reg[e][0];
    if (!(dc & 0x1000)) return;
    static const u8 SW[3][4] = { { 8, 16, 32, 64 }, { 16, 32, 32, 64 }, { 8, 8, 16, 32 } }, SH[3][4] = { { 8, 16, 32, 64 }, { 8, 8, 16, 32 }, { 16, 32, 32, 64 } };
    const u8 *oam = oamRam + e * 0x400;
    const u16 *pal = (const u16 *)(palRam + 0x200 + e * 0x400);
    const u16 *ext = (dc >> 31) ? (const u16 *)(e ? vExtObjB : vExtObjA) : nullptr;
    if ((dc >> 31) && !ext) ext = (const u16 *)zeroPage;
    for (int i = 0; i < 128; i++) {
        u32 a0 = rd16(oam + i * 8), a1 = rd16(oam + i * 8 + 2), a2 = rd16(oam + i * 8 + 4);
        bool aff = a0 & 0x100;
        if (!aff && (a0 & 0x200)) continue;
        u32 sh = a0 >> 14, mode = (a0 >> 10) & 3; if (sh == 3) continue;
        s32 w = SW[sh][a1 >> 14], h = SH[sh][a1 >> 14], bw = w, bh = h;
        if (aff && (a0 & 0x200)) { bw *= 2; bh *= 2; }
        s32 ly = (y - (a0 & 255)) & 255; if (ly >= bh) continue;
        s32 x0 = (s32)(a1 << 23) >> 23; if (x0 + bw <= 0) continue;
        u32 pri = (a2 >> 10) & 3, tile = a2 & 0x3FF, pn = a2 >> 12; bool c256 = a0 & 0x2000;
        s32 dx, dy, X, Y;
        if (aff) {
            const u8 *m = oam + ((a1 >> 9) & 31) * 32;
            dx = (s16)rd16(m + 6); s32 dmx = (s16)rd16(m + 14); dy = (s16)rd16(m + 22); s32 dmy = (s16)rd16(m + 30);
            X = (w << 7) + (ly - bh / 2) * dmx - (bw / 2) * dx; Y = (h << 7) + (ly - bh / 2) * dmy - (bw / 2) * dy;
        } else {
            dx = (a1 & 0x1000) ? -256 : 256; dy = 0;
            X = (a1 & 0x1000) ? (w - 1) << 8 : 0; Y = ((a1 & 0x2000) ? h - 1 - ly : ly) << 8;
        }
        u32 base, stride;                                            // stride: タイル1行(または1ライン)のバイト数
        if (mode == 3) {
            if (!pn) continue;
            if (dc & 0x40) { base = tile << (7 + ((dc >> 22) & 1)); stride = w * 2; }
            else if (dc & 0x20) { base = (tile & 0x1F) * 0x10 + (tile & 0x3E0) * 0x80; stride = 512; }
            else { base = (tile & 0x0F) * 0x10 + (tile & 0x3F0) * 0x80; stride = 256; }
        } else if (dc & 0x10) { base = tile << (5 + ((dc >> 20) & 3)); stride = (w >> 3) * (c256 ? 64 : 32); }
        else { base = (c256 ? tile & ~1u : tile) * 32; stride = 1024; }
        const u16 *pl = c256 ? (ext ? ext + pn * 256 : pal) : pal + pn * 16;
        for (s32 k = 0; k < bw; k++, X += dx, Y += dy) {
            s32 sx = x0 + k; if ((u32)sx >= 256) continue;
            u32 px = X >> 8, py = Y >> 8; if (px >= (u32)w || py >= (u32)h) continue;
            u32 c, tag = 0;
            if (mode == 3) { const u8 *m = objMem(e, base + py * stride + px * 2); c = rd16(m); if (!(c & 0x8000)) continue; tag = capPixel(m, sx, y); }
            else {
                u32 ta = base + (py >> 3) * stride;
                if (c256) { u32 v = *objMem(e, ta + (px >> 3) * 64 + (py & 7) * 8 + (px & 7)); if (!v) continue; c = pl[v]; }
                else { u32 v = *objMem(e, ta + (px >> 3) * 32 + (py & 7) * 4 + ((px & 7) >> 1)); v = (px & 1) ? v >> 4 : v & 15; if (!v) continue; c = pl[v]; }
            }
            if (mode == 2) { objWin[sx] = 1; continue; }
            if (pri < objPri[sx]) { objPri[sx] = pri; objCol[sx] = c & 0x7FFF; objFlg[sx] = mode == 1 ? 1 : mode == 3 ? 2 : 0; objAlpha[sx] = pn; objTag[sx] = tag; if (tag) capShown[e] = tag; }
        }
    }
}

static INLINE u32 mix8(u32 a, u32 b, u32 ea, u32 eb) {               // (a*ea + b*eb) / 16
    u32 r = 0;
    for (int s = 0; s < 24; s += 8) { u32 v = (((a >> s) & 255) * ea + ((b >> s) & 255) * eb) >> 4; r |= mn(v, 255u) << s; }
    return r;
}
static INLINE u32 bright(u32 c, u32 mode, u32 f) {                   // mode 1=明るく 2=暗く
    u32 r = 0;
    for (int s = 0; s < 24; s += 8) { u32 v = (c >> s) & 255; v = mode == 1 ? v + (((255 - v) * f) >> 4) : v - ((v * f) >> 4); r |= v << s; }
    return r;
}

static u32 topP[256], botP[256];       // 色15bit | 1<<(16+層) | 半透明<<24 | ビットマップα<<25
static u8 st3[256];                    // 3D 面の位置: 0 なし/隠れ, 1 最前面, 2 二番目

static void engineLine(int e, int y) {
    u32 dc = reg[e][0], mode = (dc >> 16) & 3, bld = reg[e][0x50 / 4], bldy = mn(reg[e][0x54 / 4] & 31, 16u);
    u32 mb = reg[e][0x6C / 4], mbm = (mb >> 14) & 3, mbf = mn(mb & 31, 16u);
    u32 *o = (e ? outB : outA) + y * 256, *o2 = o + 256 * 192, *ol = outLine + y * 4 + e * 2;
    bool on = e ? (sys.powcnt1 & 0x200) : (sys.powcnt1 & 2);
    if (!(sys.powcnt1 & 1)) on = false;
    if (e && mode > 1) mode &= 1;
    ol[0] = (mbm << 30) | (mbf << 24); ol[1] = 0;
    bool capA = !e && capOn && (lcdcBanks & (1 << ((capCnt >> 16) & 3)));
    if (!on) { memset(o, 0, 1024); memset(o2, 0, 1024); return; }
    if (mode == 0 && !capA) { for (int x = 0; x < 256; x++) o[x] = 0xFFFFFF; memset(o2, 0, 1024); return; }
    if (mode == 2) {
        u32 bk = (dc >> 18) & 3; const u8 *v = vram + bk * 0x20000 + y * 512;
        bool ok = lcdcBanks & (1 << bk), hd = ok && capPixel(v, 0, y) && capNow != bk + 1;
        if (hd) capShown[0] = bk + 1;
        for (int x = 0; x < 256; x++) o[x] = ok ? col8[rd16(v + x * 2) & 0x7FFF] | (hd ? 0x11000000 : 0) : 0;
        memset(o2, 0, 1024);
        if (!capA) return;
    }
    memset(bgTag, 255, 256);
    // ---- 各面を描く
    u32 bgm = dc & 7, en = (dc >> 8) & 15; bool d3 = !e && (dc & 8);
    static const u8 kinds[8][4] = { { 1, 1, 1, 1 }, { 1, 1, 1, 2 }, { 1, 1, 2, 2 }, { 1, 1, 1, 3 }, { 1, 1, 2, 3 }, { 1, 1, 3, 3 }, { 0, 0, 4, 0 }, { 0, 0, 0, 0 } };
    u32 mos = reg[e][0x4C / 4];
    for (int n = 0; n < 4; n++) if (en & (1 << n)) {
        int k = kinds[bgm][n];
        if (n == 0 && d3) continue;
        if (!k) { en &= ~(1 << n); continue; }
        memset(bgLine[n], 0, 512);
        if (k == 1) drawText(e, n, y, bgLine[n]); else drawAffine(e, n, y, bgLine[n], k - 2);
        if ((bgcnt(e, n) & 0x40) && (mos & 15)) { u32 mh = (mos & 15) + 1; for (u32 x = 0; x < 256; x++) bgLine[n][x] = bgLine[n][x - x % mh]; }
    }
    if (bgm == 6 && d3) en |= dc >> 8 & 1;
    drawObj(e, y);
    // ---- 窓
    bool useWin = dc & 0xE000;
    if (useWin) {
        u32 wh = reg[e][0x40 / 4], wio = reg[e][0x48 / 4];
        memset(win, (wio >> 16) & 63, 256);
        if (dc & 0x8000) for (int x = 0; x < 256; x++) if (objWin[x]) win[x] = (wio >> 24) & 63;
        for (int i = 1; i >= 0; i--) if ((dc & (0x2000 << i)) && winV[e][i]) {
            u32 r = (wh >> (i * 16)) & 255, l = (wh >> (i * 16 + 8)) & 255, v = (wio >> (i * 8)) & 63;
            if (l <= r) { if (r == 0 && l == 0) continue; for (u32 x = l; x < r; x++) win[x] = v; }
            else { for (u32 x = l; x < 256; x++) win[x] = v; for (u32 x = 0; x < r; x++) win[x] = v; }
        }
    } else memset(win, 63, 256);
    // ---- 奥から手前へ重ねる
    u32 bdc = (rd16(palRam + e * 0x400) & 0x7FFF) | (1 << 21);
    for (int x = 0; x < 256; x++) { topP[x] = bdc; botP[x] = bdc; }
    bool has3 = d3 && (en & 1);
    memset(st3, 0, 256);
    bool mark = has3 || capShown[e];
    for (int pr = 3; pr >= 0; pr--) {
        for (int n = 3; n >= 0; n--) if ((en & (1 << n)) && (bgcnt(e, n) & 3) == (u32)pr) {
            u32 tag = 1u << (16 + n); u8 wb = 1 << n;
            if (n == 0 && d3) { for (int x = 0; x < 256; x++) if (win[x] & 1) st3[x] = 1; continue; }
            const u16 *l = bgLine[n];
            if (mark) { for (int x = 0; x < 256; x++) if ((l[x] & 0x8000) && (win[x] & wb)) {
                if (bgTag[x] == n) { st3[x] = 1; }
                else st3[x] = st3[x] == 1 ? 2 : 0;
                botP[x] = topP[x]; topP[x] = (l[x] & 0x7FFF) | tag; } }
            else for (int x = 0; x < 256; x++) if ((l[x] & 0x8000) && (win[x] & wb)) { botP[x] = topP[x]; topP[x] = (l[x] & 0x7FFF) | tag; }
        }
        for (int x = 0; x < 256; x++) if (objPri[x] == pr && (win[x] & 16)) {
            botP[x] = topP[x]; topP[x] = objCol[x] | (1 << 20) | (objFlg[x] ? (objFlg[x] == 1 ? 1u << 24 : (u32)(objAlpha[x] + 1) << 25) : 0);
            if (mark) st3[x] = objTag[x] ? 1 : st3[x] == 1 ? 2 : 0;
        }
    }
    // ---- 合成
    u32 bm = (bld >> 6) & 3, t1 = bld & 63, t2 = (bld >> 8) & 63, eva = mn((bld >> 16) & 31, 16u), evb = mn((bld >> 24) & 31, 16u);
    static u32 line[256];
    for (int x = 0; x < 256; x++) {
        u32 t = topP[x], b = botP[x], c = col8[t & 0x7FFF], tt = (t >> 16) & 63;
        bool eff = win[x] & 32;
        if (t >> 24) {
            if ((b >> 16) & 63 & t2) { u32 ea = eva, eb = evb; if (t >> 25) { ea = t >> 25; eb = 16 - ea; } c = mix8(c, col8[b & 0x7FFF], ea, eb); goto done; }
        }
        if (eff && (tt & t1)) {
            if (bm == 1) { if ((b >> 16) & 63 & t2) c = mix8(c, col8[b & 0x7FFF], eva, evb); }
            else if (bm) c = bright(c, bm - 1, bldy);
        }
    done:
        line[x] = c;
    }
    if (mode == 1) {
        memcpy(o, line, 1024);
        // 上位8bit: bit0 3Dが最前面 / bit1 3Dが二番目 / bit2 αブレンド可 / bit3 明るさ変更 / bit4-7 予備
        if (mark) {
            for (int x = 0; x < 256; x++) {
                if (!st3[x]) { o2[x] = 0; continue; }
                u32 t = topP[x];
                if (st3[x] == 1) {
                    u32 f = 1;
                    if (!has3) { o[x] |= 0x11 << 24; o2[x] = 0; continue; }   // HD の写し
                    if ((t >> 16) & 63 & t2) f |= 4;
                    if ((win[x] & 32) && (t1 & 1) && bm >= 2) f |= 8;
                    o[x] |= f << 24; o2[x] = col8[t & 0x7FFF];
                } else {
                    u32 f = 2, c = col8[t & 0x7FFF], ea = eva, eb = evb;
                    bool semi = (t >> 24) && (t2 & 1);
                    if (semi) { if (t >> 25) { ea = t >> 25; eb = 16 - ea; } }
                    else if ((win[x] & 32) && bm == 1 && ((t >> 16) & 63 & t1) && (t2 & 1)) semi = true;
                    else c = line[x];
                    if (semi) f |= 4;
                    o[x] |= f << 24; o2[x] = c | (semi ? (ea | (eb == 16 - ea ? 0 : 0x80)) << 24 : 0);
                }
            }
        } else memset(o2, 0, 1024);
        ol[0] |= eva | (evb << 8) | (((bm >= 2 ? (bm - 1) << 6 : 0) | bldy) << 16);
        if (has3) ol[1] = reg[0][0x10 / 4] & 511;
    }
    if (capA) {
        static const u16 CW[4] = { 128, 256, 256, 256 }, CH[4] = { 128, 64, 128, 192 };
        u32 sz = (capCnt >> 20) & 3, w = CW[sz], h = CH[sz];
        if ((u32)y < h) {
            u8 *d = vram + ((capCnt >> 16) & 3) * 0x20000; u32 wo = ((capCnt >> 18) & 3) * 0x8000 + y * w * 2;
            const u8 *sb = vram + ((dc >> 18) & 3) * 0x20000; u32 ro = (mode == 2 ? 0 : ((capCnt >> 26) & 3) * 0x8000) + y * w * 2;
            u32 src = (capCnt >> 29) & 3, ea = mn(capCnt & 31, 16u), eb = mn((capCnt >> 8) & 31, 16u);
            for (u32 x = 0; x < w; x++) {
                u32 a = line[x], ca = ((a >> 3) & 31) | ((a >> 11) & 31) << 5 | ((a >> 19) & 31) << 10 | 0x8000, cb = (lcdcBanks & (1 << ((dc >> 18) & 3))) ? rd16(sb + ((ro + x * 2) & 0x1FFFF)) : 0, c;
                if (src == 0) c = ca; else if (src == 1) c = cb;
                else { c = 0x8000; for (int s = 0; s < 15; s += 5) c |= mn((((ca >> s) & 31) * ea + ((cb >> s) & 31) * eb) >> 4, 31u) << s; }
                wr16(d + ((wo + x * 2) & 0x1FFFF), c);
            }
        }
    }
}

void gpu2dLine(int y) {
    if (!sys.skipRender || capOn) engineLine(0, y);
    if (!sys.skipRender) engineLine(1, y);
    for (int e = 0; e < 2; e++) for (int i = 0; i < 2; i++) { u32 v = reg[e][(0x20 + i * 16) / 4], w = reg[e][(0x24 + i * 16) / 4]; affX[e][i] += (s16)(v >> 16); affY[e][i] += (s16)(w >> 16); }
    if (y == 191 && capOn) { capOn = 0; capCnt &= ~0x80000000u; }
}
