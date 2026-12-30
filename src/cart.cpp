// ゲームカード・セーブメモリ・SPI(ファームウェア/タッチ/電源)・時計
#include "core.h"

u8 *rom; u32 romSize;
u8 saveMem[0x100000]; u32 saveSize = 0x40000, saveDirty;
static u32 auxCnt, auxData, romCtl; static u8 cmd[8];
static u32 xferLeft, xferAddr, xferKind, xferOwner;
u32 chipId() { return 0xC2 | (((1u << ((rom[0x14] & 15) + 17)) >> 20) - 1) << 8; }   // 容量入りの識別番号
static u32 svCmd, svCount, svAddr, svWel;

static u32 svEep;                       // 1: EEPROM 64KB（リズム天国ゴールド） 0: FLASH 256KB（マリオカートDS）
void cartReset() {
    svEep = rom && romSize > 0x200 && rom[12] == 'Y' && rom[13] == 'L' && rom[14] == 'Z';
    saveSize = svEep ? 0x10000 : 0x40000;
    auxCnt = auxData = romCtl = 0; xferLeft = 0; svCount = 0; svWel = 0; }

// ---------------------------------------------------------------- セーブ (EEPROM / FLASH)
static void saveSpi(u32 v) {
    if (svCount == 0) { svCmd = v; svAddr = 0; auxData = 0xFF; if (v == 6) svWel = 2; if (v == 4) svWel = 0; }
    else if (svEep) {
        if (svCmd == 5) auxData = svWel;
        else if ((svCmd == 2 || svCmd == 3) && svCount <= 2) svAddr = (svAddr << 8) | v;
        else if (svCmd == 3) auxData = saveMem[svAddr++ & 0xFFFF];
        else if (svCmd == 2) { saveMem[svAddr & 0xFFFF] = v; svAddr = (svAddr & ~0x7Fu) | ((svAddr + 1) & 0x7F); saveDirty = 1; }
        else auxData = 0xFF;
    }
    else switch (svCmd) {
    case 0x03: case 0x0B:
        if (svCount <= 3) { svAddr = (svAddr << 8) | v; }
        else if (svCmd == 0x0B && svCount == 4) {}
        else auxData = saveMem[svAddr++ & (saveSize - 1)];
        break;
    case 0x02: case 0x0A:
        if (svCount <= 3) { svAddr = (svAddr << 8) | v; }
        else {
            u32 a = (svAddr & (saveSize - 1));
            if (svCmd == 0x0A) saveMem[a] = v; else saveMem[a] &= v;
            svAddr = (svAddr & ~0xFFu) | ((svAddr + 1) & 0xFF); saveDirty = 1;
        }
        break;
    case 0xDB: case 0xD8:
        if (svCount <= 3) svAddr = (svAddr << 8) | v;
        if (svCount == 3) {
            u32 n = svCmd == 0xDB ? 0x100 : 0x10000, a = svAddr & (saveSize - 1) & ~(n - 1);
            memset(saveMem + a, 0xFF, n); saveDirty = 1;
        }
        break;
    case 0x05: auxData = svWel; break;
    case 0x9F: auxData = svCount == 1 ? 0x20 : svCount == 2 ? 0x40 : 0x12; break;
    default: auxData = 0xFF;
    }
    svCount++;
}

// ---------------------------------------------------------------- ROM 転送
static void xferFinish() {
    romCtl &= ~0x80800000u;
    if (auxCnt & 0x4000) raiseIrq(xferOwner, IRQ_CART);
}
static void pump() {
    while (xferLeft && dmaArmed(xferOwner, xferOwner ? 2 : 5)) dmaTrigger(xferOwner, xferOwner ? 2 : 5);
}
u32 cartData(int p) {
    if (!xferLeft) return 0xFFFFFFFF;
    u32 v = 0xFFFFFFFF;
    if (xferKind == 1) {
        u32 a = xferAddr; if (a < 0x8000) a = 0x8000 + (a & 0x1FF);
        a &= (0x20000u << (rom[0x14] & 15)) - 1; if (a + 4 <= romSize) v = rd32(rom + a);   // 使っていない末尾は読み込まずに済ませる
        xferAddr = (xferAddr & ~0xFFFu) | ((xferAddr + 4) & 0xFFF);
    } else if (xferKind == 2) v = chipId();
    if (--xferLeft == 0) { romCtl &= ~0x00800000u; xferOwner = p; evSet(EV_CART, curTime(p) + 200); }
    return v;
}
void cartEvent() { xferFinish(); }
void cartWrite(int p, u32 a, u32 v, u32 mask) {
    switch (a) {
    case 0x1A0:
        if (mask & 0xFFFF) {
            u32 old = auxCnt; auxCnt = (auxCnt & ~mask & 0xFFFF) | (v & mask & 0xFFFF);
            if ((old & 0x8000) && !(auxCnt & 0x8000)) svCount = 0;
        }
        if (mask & 0xFF0000) { saveSpi((v >> 16) & 0xFF); if (!(auxCnt & 0x40)) { if (svEep && svCmd == 2) svWel = 0; svCount = 0; } }
        break;
    case 0x1A8: case 0x1AC: for (int i = 0; i < 4; i++) if (mask & (0xFFu << (i * 8))) cmd[(a & 4) + i] = v >> (i * 8); break;
    case 0x1A4: {
        u32 old = romCtl; romCtl = (romCtl & (~mask | 0x80800000)) | (v & mask & ~0x00800000u);
        if ((v & mask & 0x80000000) && !(old & 0x80000000)) {
            u32 bs = (romCtl >> 24) & 7, n = bs == 0 ? 0 : bs == 7 ? 4 : 0x100u << bs;
            xferLeft = n / 4; xferOwner = p; xferKind = 0;
            if (cmd[0] == 0xB7) { xferKind = 1; xferAddr = (cmd[1] << 24) | (cmd[2] << 16) | (cmd[3] << 8) | cmd[4]; }
            else if (cmd[0] == 0xB8 || cmd[0] == 0x90) xferKind = 2;
            if (!n) evSet(EV_CART, curTime(p) + 200);
            else { romCtl |= 0x00800000; pump(); }
        }
        break;
    }
    }
}
u32 cartRead(int p, u32 a) {
    switch (a) {
    case 0x1A0: return (auxCnt & 0xFF7F) | ((auxData & 0xFF) << 16);
    case 0x1A4: return romCtl | (1 << 29);
    case 0xFFF: pump(); return 0;
    default: return rd32(cmd + (a & 4));
    }
}

// ---------------------------------------------------------------- SPI
u8 firmware[0x40000];
static u32 fwWel;
static u32 spiCnt, spiOut, spiCount, spiCmd, spiAddr; static u8 pmRegs[8];
static u32 crc(u8 *d, u32 n, u32 c) { for (u32 i = 0; i < n; i++) { c ^= d[i]; for (int k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0xA001 : c >> 1; } return c; }
void spiReset() {
    spiCnt = spiOut = spiCount = 0; memset(pmRegs, 0, sizeof pmRegs); pmRegs[0] = 0x0D;
    memset(firmware, 0xFF, sizeof firmware);
    memset(firmware, 0, 0x200);
    firmware[0x1D] = 0xFF; wr16(firmware + 0x20, 0x3FE00 >> 3);
    wr16(firmware + 0x2C, 0x138); firmware[0x36] = 0x00; firmware[0x37] = 0x09; firmware[0x38] = 0xBF; firmware[0x39] = 0x4D; firmware[0x3A] = 0x4B; firmware[0x3B] = 0x44;
    wr16(firmware + 0x3C, 0x3FFE);
    wr16(firmware + 0x2A, crc(firmware + 0x2C, 0x138, 0));
    for (int k = 0; k < 2; k++) {
        u8 *u = firmware + 0x3FE00 + k * 0x100;
        memset(u, 0, 0x70);
        u[0] = 5; u[2] = 4; u[3] = 1; u[4] = 1;                      // 版 / 色 / 誕生日
        static const u16 name[] = { 0x30DE, 0x30EA, 0x30AA };        // 「マリオ」
        for (int i = 0; i < 3; i++) wr16(u + 6 + i * 2, name[i]);
        u[0x1A] = 3;
        wr16(u + 0x58, 0x000); wr16(u + 0x5A, 0x000); u[0x5C] = 0; u[0x5D] = 0;
        wr16(u + 0x5E, 255 << 4); wr16(u + 0x60, 191 << 4); u[0x62] = 255; u[0x63] = 191;
        wr16(u + 0x64, 0x0000);                                      // 日本語
        wr16(u + 0x70, k); wr16(u + 0x72, crc(u, 0x70, 0xFFFF));
    }
}
u32 spiRead() { return (spiCnt & 0xCF03) | (spiOut << 16); }
void spiWrite(u32 v, u32 mask) {
    if (mask & 0xFFFF) {
        u32 old = spiCnt; spiCnt = (spiCnt & ~mask & 0xFFFF) | (v & mask & 0xFFFF);
        if ((old & 0x8000) && !(spiCnt & 0x8000)) spiCount = 0;
    }
    if (!(mask & 0xFF0000) || !(spiCnt & 0x8000)) return;
    u32 d = (v >> 16) & 0xFF; spiOut = 0;
    switch ((spiCnt >> 8) & 3) {
    case 0:
        if (spiCount == 0) spiCmd = d;
        else if (spiCmd & 0x80) spiOut = pmRegs[spiCmd & 7]; else pmRegs[spiCmd & 7] = d;
        break;
    case 1:
        if (spiCount == 0) { spiCmd = d; spiAddr = 0; if (d == 6) fwWel = 2; if (d == 4) fwWel = 0; }
        else if (spiCmd == 0x0A || spiCmd == 0x02) {
            if (spiCount <= 3) spiAddr = (spiAddr << 8) | d;
            else { u8 &m = firmware[spiAddr & 0x3FFFF]; if (spiCmd == 0x0A) m = d; else m &= d; spiAddr = (spiAddr & ~0xFFu) | ((spiAddr + 1) & 0xFF); }
        }
        else if (spiCmd == 0xDB || spiCmd == 0xD8) {
            if (spiCount <= 3) spiAddr = (spiAddr << 8) | d;
            if (spiCount == 3) { u32 n = spiCmd == 0xDB ? 0x100 : 0x10000; memset(firmware + (spiAddr & 0x3FFFF & ~(n - 1)), 0xFF, n); }
        }
        else if (spiCmd == 3) { if (spiCount <= 3) spiAddr = (spiAddr << 8) | d; else spiOut = firmware[spiAddr++ & 0x3FFFF]; }
        else if (spiCmd == 5) spiOut = fwWel;
        break;
    case 2: {
        static u32 val;
        if (spiCount && (spiCount & 1)) spiOut = val >> 5; else if (spiCount) spiOut = val << 3;
        if (d & 0x80) {
            switch ((d >> 4) & 7) {
            case 1: val = sys.touch ? sys.touchY << 4 : 0xFFF; break;
            case 5: val = sys.touch ? sys.touchX << 4 : 0; break;
            case 3: val = sys.touch ? 0x200 : 0; break; case 4: val = sys.touch ? 0x400 : 0xFFF; break;
            case 6: val = 0x800; break;
            default: val = 0xFFF;
            }
            if (spiCnt & 0x800) spiCount = 0;
        }
        spiOut &= 0xFF;
        break;
    }
    }
    if (!(spiCnt & 0x800) && ((spiCnt >> 8) & 3) == 1 && (spiCmd == 0x0A || spiCmd == 2 || spiCmd == 0xDB || spiCmd == 0xD8)) fwWel = 0;
    spiCount = (spiCnt & 0x800) ? spiCount + 1 : 0;
    if (spiCnt & 0x4000) raiseIrq(1, IRQ_SPI);
}

// ---------------------------------------------------------------- 時計
u8 rtcTime[7] = { 0x26, 0x01, 0x01, 0x04, 0x12, 0x00, 0x00 };
static u32 rtcReg, rtcBit, rtcByte, rtcCmd, rtcCur, rtcOutBit; static u8 rtcStat1 = 2, rtcStat2;
static u32 rtcByteOut(u32 i) {
    switch (rtcCmd) {
    case 0: return rtcStat1; case 1: return rtcStat2;
    case 2: return i < 7 ? rtcTime[i] : 0; case 3: return i < 3 ? rtcTime[4 + i] : 0;
    default: return 0;
    }
}
u32 rtcRead() { return (rtcReg & ~1u) | ((rtcReg & 0x10) ? (rtcReg & 1) : rtcOutBit); }
void rtcWrite(u32 v, u32 mask) {
    if (!(mask & 0xFF)) return;
    u32 old = rtcReg; rtcReg = v & 0xFFFF;
    if (!(v & 4)) { rtcBit = rtcByte = 0; return; }
    if (!(old & 4)) { rtcBit = rtcByte = 0; rtcCur = 0; }
    if ((old & 2) || !(v & 2)) {
        // 立ち下がりで次の出力ビットを用意
        if ((old & 2) && !(v & 2) && rtcByte > 0 && !(v & 0x10)) rtcOutBit = (rtcByteOut(rtcByte - 1) >> rtcBit) & 1;
        return;
    }
    if (v & 0x10) rtcCur |= (v & 1) << rtcBit;                      // 立ち上がりで取り込み
    else if (rtcByte > 0) rtcOutBit = (rtcByteOut(rtcByte - 1) >> rtcBit) & 1;
    if (++rtcBit == 8) {
        rtcBit = 0;
        if (rtcByte == 0) {
            if ((rtcCur & 15) == 6) rtcCmd = ((rtcCur >> 4) & 1) << 2 | ((rtcCur >> 5) & 1) << 1 | ((rtcCur >> 6) & 1);
            else rtcCmd = (rtcCur >> 1) & 7;
        } else if (v & 0x10) { if (rtcCmd == 0) rtcStat1 = (rtcStat1 & 0xF0) | (rtcCur & 0x0E); else if (rtcCmd == 1) rtcStat2 = rtcCur; }
        rtcCur = 0; rtcByte++;
    }
}
