// DS pocket 共通定義（マリオカートDS / リズム天国ゴールド用）
#pragma once
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef signed char s8;
typedef short s16;
typedef int s32;
typedef long long s64;

#define INLINE inline __attribute__((always_inline))
#define NOINLINE __attribute__((noinline))
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

#ifdef __wasm__
extern "C" void *memcpy(void *, const void *, unsigned long);
extern "C" void *memset(void *, int, unsigned long);
#define LOG(...) ((void)0)
#else
#include <cstdio>
#include <cstring>
extern int g_log;
#define LOG(...) do { if (g_log) fprintf(stderr, __VA_ARGS__); } while (0)
#endif

template <class T> INLINE T mn(T a, T b) { return a < b ? a : b; }
template <class T> INLINE T mx(T a, T b) { return a > b ? a : b; }
INLINE u16 rd16(const void *p) { u16 v; __builtin_memcpy(&v, p, 2); return v; }
INLINE u32 rd32(const void *p) { u32 v; __builtin_memcpy(&v, p, 4); return v; }
INLINE void wr16(void *p, u16 v) { __builtin_memcpy(p, &v, 2); }
INLINE void wr32(void *p, u32 v) { __builtin_memcpy(p, &v, 4); }

// ---------------------------------------------------------------- 割り込み番号
enum {
    IRQ_VBLANK = 0, IRQ_HBLANK = 1, IRQ_VCOUNT = 2, IRQ_TIMER0 = 3, IRQ_DMA0 = 8, IRQ_KEY = 12,
    IRQ_IPCSYNC = 16, IRQ_IPCSEND = 17, IRQ_IPCRECV = 18, IRQ_CART = 19, IRQ_GXFIFO = 21, IRQ_SPI = 23,
};

// ---------------------------------------------------------------- CPU
struct Cpu {
    u32 R[16];
    u32 pc;              // 次に取り出す命令の番地
    s32 left;            // このスライスの残りサイクル（各CPUのクロック単位）
    u32 N, Z, C, V;      // N,V は bit31、Z は 0 のとき成立、C は 0/1
    u32 ctl;             // CPSR の下位8bit (I F T mode)
    u32 page;            // 実行中コードの 4KB ページ番号
    unsigned long code;  // code + pc が命令の実体の番地
    u32 bankR8[2][5];    // [0]=usr系 [1]=fiq の r8-r12
    u32 bankSp[6], bankLr[6], bankSpsr[6];
    u32 ime, ie, iflag;
    u32 halted, waitPc;
    s32 held;            // kick() で中断したときの残り
    s32 debt;            // 使いすぎたサイクル
    // CP15 (ARM9のみ)
    u32 cp15ctl, dtcmReg, itcmReg, dtcmBase, dtcmSize, itcmSize, vec;
    u32 cp15misc[16];
};
extern Cpu cpu[2];
void cpuReset(int p);
void cpuRun(int p, s32 cycles);       // 指定サイクルぶん実行
void raiseIrq(int p, int n);
void cpuIrqChanged(int p);            // IME/IE/IF/CPSR が変わった
INLINE void cpuKick(int p) { Cpu &c = cpu[p]; if (c.left > 0) { c.held += c.left; c.left = 0; } }
u32 cpuGetCpsr(Cpu &c);

// ---------------------------------------------------------------- メモリ
extern u8 mainRam[0x400000], sharedWram[0x8000], wram7[0x10000], itcm[0x8000], dtcm[0x4000];
extern u8 vram[0xA4000];              // A..I を LCDC と同じ並びで保持
extern u8 palRam[0x800], oamRam[0x800];
extern u8 bios9[0x1000], bios7[0x4000];
extern u8 *pgR[2][0x10000], *pgW[2][0x10000];   // 4KBページ → 実体 (0x00000000-0x0FFFFFFF)
u32 slowRead(int p, u32 a, int size);
void slowWrite(int p, u32 a, u32 v, int size);
void memReset();
void remapTcm();

template <int P> INLINE u32 memR32(u32 a) {
    a &= ~3u;
    if (LIKELY(a < 0x10000000)) if (u8 *b = pgR[P][a >> 12]) return rd32(b + (a & 0xFFF));
    return slowRead(P, a, 4);
}
template <int P> INLINE u32 memR16(u32 a) {
    a &= ~1u;
    if (LIKELY(a < 0x10000000)) if (u8 *b = pgR[P][a >> 12]) return rd16(b + (a & 0xFFF));
    return slowRead(P, a, 2);
}
template <int P> INLINE u32 memR8(u32 a) {
    if (LIKELY(a < 0x10000000)) if (u8 *b = pgR[P][a >> 12]) return b[a & 0xFFF];
    return slowRead(P, a, 1);
}
template <int P> INLINE void memW32(u32 a, u32 v) {
    a &= ~3u;
    if (LIKELY(a < 0x10000000)) if (u8 *b = pgW[P][a >> 12]) { wr32(b + (a & 0xFFF), v); return; }
    slowWrite(P, a, v, 4);
}
template <int P> INLINE void memW16(u32 a, u32 v) {
    a &= ~1u;
    if (LIKELY(a < 0x10000000)) if (u8 *b = pgW[P][a >> 12]) { wr16(b + (a & 0xFFF), v); return; }
    slowWrite(P, a, v & 0xFFFF, 2);
}
template <int P> INLINE void memW8(u32 a, u32 v) {
    // ARM9 の VRAM/パレット/OAM への 8bit 書き込みは無視される
    if (LIKELY(a < 0x05000000 || (P == 1 && a < 0x10000000))) if (u8 *b = pgW[P][a >> 12]) { b[a & 0xFFF] = v; return; }
    slowWrite(P, a, v & 0xFF, 1);
}
INLINE u32 busR32(int p, u32 a) { return p ? memR32<1>(a) : memR32<0>(a); }
INLINE u32 busR16(int p, u32 a) { return p ? memR16<1>(a) : memR16<0>(a); }
INLINE u32 busR8(int p, u32 a) { return p ? memR8<1>(a) : memR8<0>(a); }
INLINE void busW32(int p, u32 a, u32 v) { p ? memW32<1>(a, v) : memW32<0>(a, v); }
INLINE void busW16(int p, u32 a, u32 v) { p ? memW16<1>(a, v) : memW16<0>(a, v); }
INLINE void busW8(int p, u32 a, u32 v) { p ? memW8<1>(a, v) : memW8<0>(a, v); }

// VRAM の割り当て表 (16KB 単位)
extern u8 *vBgA[32], *vBgB[8], *vObjA[16], *vObjB[8], *vTex[4], *vTexPal[8];
extern u8 *vExtBgA[4], *vExtBgB[4], *vExtObjA, *vExtObjB;   // 拡張パレット 8KB スロット
extern u8 zeroPage[0x20000];
extern u32 vramEpoch;                  // テクスチャVRAMの割り当てが変わるたびに増える

// ---------------------------------------------------------------- システム
struct Sys {
    s64 now;             // 33.5MHz 単位の現在時刻
    s64 sliceEnd;
    u32 keys;            // 押されているキー (bit=1で押下) A B SEL STA R L U D R L X Y
    u32 touch, touchX, touchY;
    u32 vcount;
    u32 dispstat[2];
    u32 frame;
    u32 powcnt1;
    u32 skipRender;
    u32 frameDone;
};
extern Sys sys;
enum { EV_HBLANK, EV_LINE, EV_CART, EV_TIMER, EV_COUNT = EV_TIMER + 8 };
extern s64 evTime[EV_COUNT];
void evSet(int e, s64 t);
s64 curTime(int p);                    // スライス途中も含めた時刻
void runFrame();
void systemReset();

// DMA
void dmaTrigger(int p, int mode);
bool dmaArmed(int p, int mode);

// カートリッジ / 周辺
extern u8 *rom; extern u32 romSize;
extern u8 saveMem[0x100000]; extern u32 saveSize, saveDirty;
void cartReset(); u32 chipId();
void cartWrite(int p, u32 a, u32 v, u32 mask);
u32 cartRead(int p, u32 a);
u32 cartData(int p);
void cartEvent();
void spiReset();
void spiWrite(u32 v, u32 mask);
u32 spiRead();
void rtcWrite(u32 v, u32 mask);
u32 rtcRead();
extern u8 firmware[0x40000];
extern u8 rtcTime[7];

// BIOS 相当の処理
void swi(int p, u32 n);

// 2D
void gpu2dReset();
void gpu2dWrite(int e, u32 off, u32 v, u32 mask);
u32 gpu2dRead(int e, u32 off);
void gpu2dFrameStart();
void gpu2dLine(int y);
void gpu2dWindowLine(int y);
void captureWrite(u32 v, u32 mask);
u32 captureRead();
extern u32 outA[256 * 192 * 2];        // エンジンA: [0]=3D抜きの色+状態 [1]=相手の色
extern u32 outB[256 * 192 * 2];
extern u32 outLine[192 * 4];           // 行ごとの合成パラメータ (A, B)
extern u32 dispCntA();
extern u32 lcdcBanks;

// 3D
void gpu3dReset();
void gxFifoWrite(u32 v);
void gxPortWrite(u32 cmd, u32 v);
void gxVblank();
u32 gxRead(u32 a);
void gxWrite(u32 a, u32 v, u32 mask);
void gxSnapshot();                     // 描画用リストを作る
void gxIrqCheck();

// 音
void spuReset();
void spuCatchUp(s64 t);
void spuWrite(u32 a, u32 v, u32 mask);
u32 spuRead(u32 a);
extern s16 audioOut[4096 * 2]; extern u32 audioCount;
