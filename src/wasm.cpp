// JavaScript との窓口
#include "core.h"

extern "C" {
void *memcpy(void *d, const void *s, unsigned long n) { return __builtin_memcpy(d, s, n); }
void *memset(void *d, int c, unsigned long n) { return __builtin_memset(d, c, n); }
extern u8 __heap_base;
}
#define EXPORT(n) extern "C" __attribute__((export_name(#n)))
extern u32 listVN, listIN, listBN, list3D[64], texUploadN, snapSeq, texUpload[], capShown[2], capNow;
extern u16 listI[]; extern u32 listB[]; extern u8 texData[];
struct Vtx; extern Vtx *listV;
void gxForgetTextures();

EXPORT(heapBase) u32 heapBase() { return ((u32)&__heap_base + 0xFFFF) & ~0xFFFFu; }
EXPORT(setRom) void setRom(u32 p, u32 size) { rom = (u8 *)p; romSize = size; cartReset(); }
EXPORT(savePtr) u32 savePtr() { return (u32)saveMem; }
EXPORT(saveBytes) u32 saveBytes() { return saveSize; }
EXPORT(saveTaken) u32 saveTaken() { u32 d = saveDirty; saveDirty = 0; return d; }
EXPORT(rtcPtr) u32 rtcPtr() { return (u32)rtcTime; }
EXPORT(reset) void reset() { gxForgetTextures(); systemReset(); }
EXPORT(input) void input(u32 keys, u32 touch, u32 x, u32 y) { sys.keys = keys; sys.touch = touch; if (touch) { sys.touchX = x; sys.touchY = y; } }
EXPORT(frame) void frame(u32 skip) { sys.skipRender = skip; runFrame(); }
static u32 info[24];
EXPORT(getInfo) u32 getInfo() {
    u32 v[] = { (u32)outA, (u32)outB, (u32)outLine, (sys.powcnt1 >> 15) & 1, (dispCntA() >> 3) & 1, snapSeq,
                (u32)listV, listVN, (u32)listI, listIN, (u32)listB, listBN, (u32)list3D, (u32)texUpload, texUploadN, (u32)texData,
                (u32)audioOut, audioCount, (u32)(cpu[0].halted == 2 || cpu[1].halted == 2), capNow, capShown[0], capShown[1] };
    for (u32 i = 0; i < sizeof v / 4; i++) info[i] = v[i];
    return (u32)info;
}
EXPORT(audioClear) void audioClear() { audioCount = 0; }
EXPORT(forgetTextures) void forgetTextures() { gxForgetTextures(); }
