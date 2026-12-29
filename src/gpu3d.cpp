// ジオメトリエンジンと、WebGL へ渡す描画リストの生成
#include "core.h"

struct Mtx { s32 m[16]; };
struct Vtx { float x, y, z, w; s16 s, t; u8 r, g, b, a; };          // 24 バイト (GPU へそのまま渡す)
struct Poly { u32 attr, tex, pal; u16 vp; u16 n; u16 v[4]; u32 key; };

enum { MAXV = 12288, MAXP = 4096, MAXBATCH = 4096, MAXTEX = 2048, TEXBUF = 0xC00000 };
static Vtx vbuf[2][MAXV]; static Poly pbuf[2][MAXP];
static u32 nv, np, frontV, frontP; static int back;
static u32 vpList[2][16], nvp, frontVp;
static u32 swapPending, swapMode, frontMode;
static struct { u32 cmd, v; } queue[65536]; static u32 qHead, qTail;

static u32 mtxMode, posSp, projSp, stackErr;
static Mtx proj, pos, vec, tex, clip, projStk, texStk, posStk[32], vecStk[32];
static bool clipDirty;
static u32 fifoCmd, params[32], np_, gxIrqMode;
static u32 vtxColor, polyAttr, polyAttrNext, texParam, palBase, viewport;
static s16 rawS, rawT, curS, curT, vx, vy, vz;
static u32 prim, primN, primIdx[4], inBegin, stripOdd;
static s32 lightVec[4][3], halfVec[4][3]; static u32 lightCol[4], difAmb, speEmi; static u8 shine[128];
static s32 posRes[4]; static s16 vecRes[3]; static u32 boxRes;
static const u8 pcount[0x73] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 1,0,1,1,1,0,16,12,16,12,9,3,3,0,0,0, 1,1,1,2,1,1,1,1,1,1,1,1,0,0,0,0,
    1,1,1,1,32,0,0,0,0,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 3,2,1
};
u32 disp3d;
static u32 regs3d[0x90 / 4];                                         // 0x330-0x3BF

static const Mtx IDENT = { { 4096, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 4096 } };
static void mul(Mtx &r, const Mtx &a, const Mtx &b) {                // r = a * b (行ベクトル形式)
    Mtx t;
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++)
        t.m[i * 4 + j] = (s32)(((s64)a.m[i * 4] * b.m[j] + (s64)a.m[i * 4 + 1] * b.m[4 + j] + (s64)a.m[i * 4 + 2] * b.m[8 + j] + (s64)a.m[i * 4 + 3] * b.m[12 + j]) >> 12);
    r = t;
}
static void updClip() { if (clipDirty) { mul(clip, pos, proj); clipDirty = false; } }

static void applyMtx(const Mtx &m, bool load, bool posOnly = false) {
    switch (mtxMode) {
    case 0: if (load) proj = m; else mul(proj, m, proj); clipDirty = true; break;
    case 1: case 2:
        if (load) pos = m; else mul(pos, m, pos);
        if (mtxMode == 2 && !posOnly) { if (load) vec = m; else mul(vec, m, vec); }
        clipDirty = true; break;
    case 3: if (load) tex = m; else mul(tex, m, tex); break;
    }
}

static void addPoly(const u32 *idx, u32 n, bool flip) {
    if (np >= MAXP) return;
    Vtx *V = vbuf[back];
    // 画面外の判定
    u32 all = 63, any = 0;
    for (u32 i = 0; i < n; i++) {
        const Vtx &v = V[idx[i]];
        u32 o = (v.x < -v.w) | ((v.x > v.w) << 1) | ((v.y < -v.w) << 2) | ((v.y > v.w) << 3) | ((v.z < -v.w) << 4) | ((v.z > v.w) << 5);
        all &= o; any |= o;
    }
    if (all) return;
    if ((any & 32) && !(polyAttr & (1 << 12))) return;
    // 表裏の判定 (同次座標の行列式)
    if ((polyAttr & 0xC0) != 0xC0) {
        const Vtx &a = V[idx[0]], &b = V[idx[1]], &c = V[idx[2]];
        double d = (double)a.x * ((double)b.y * c.w - (double)c.y * b.w) - (double)a.y * ((double)b.x * c.w - (double)c.x * b.w) + (double)a.w * ((double)b.x * c.y - (double)c.x * b.y);
        if (flip) d = -d;
        if (d > 0 && !(polyAttr & 0x80)) return;
        if (d < 0 && !(polyAttr & 0x40)) return;
    }
    Poly &p = pbuf[back][np++];
    p.attr = polyAttr; p.tex = texParam; p.pal = palBase; p.n = n; p.vp = nvp - 1;
    for (u32 i = 0; i < n; i++) p.v[i] = idx[i];
    // 半透明の並べ替え用 (画面上の下端と上端)
    float yt = 1e9f, yb = -1e9f;
    for (u32 i = 0; i < n; i++) {
        const Vtx &v = V[idx[i]];
        float y = v.w > 0 ? (1 - v.y / v.w) * 96.0f : (v.y > 0 ? 0 : 191);
        yt = mn(yt, y); yb = mx(yb, y);
    }
    p.key = ((u32)mx(0.0f, mn(yb, 191.0f)) << 8) | (u32)mx(0.0f, mn(yt, 191.0f));
}

static void addVertex() {
    if (nv >= MAXV) return;
    updClip();
    s64 x = vx, y = vy, z = vz;
    const s32 *m = clip.m;
    Vtx &v = vbuf[back][nv];
    v.x = (float)(s32)((x * m[0] + y * m[4] + z * m[8] + (s64)m[12] * 4096) >> 12);
    v.y = (float)(s32)((x * m[1] + y * m[5] + z * m[9] + (s64)m[13] * 4096) >> 12);
    v.z = (float)(s32)((x * m[2] + y * m[6] + z * m[10] + (s64)m[14] * 4096) >> 12);
    v.w = (float)(s32)((x * m[3] + y * m[7] + z * m[11] + (s64)m[15] * 4096) >> 12);
    if ((texParam >> 30) == 3) {
        curS = rawS + (s16)((x * tex.m[0] + y * tex.m[4] + z * tex.m[8]) >> 24);
        curT = rawT + (s16)((x * tex.m[1] + y * tex.m[5] + z * tex.m[9]) >> 24);
    }
    v.s = curS; v.t = curT;
    u32 r = vtxColor & 31, g = (vtxColor >> 5) & 31, b = (vtxColor >> 10) & 31;
    v.r = (r << 3) | (r >> 2); v.g = (g << 3) | (g >> 2); v.b = (b << 3) | (b >> 2); v.a = 255;
    u32 i = nv++;
    if (!inBegin) return;
    switch (prim) {
    case 0: primIdx[primN++] = i; if (primN == 3) { addPoly(primIdx, 3, false); primN = 0; } break;
    case 1: primIdx[primN++] = i; if (primN == 4) { addPoly(primIdx, 4, false); primN = 0; } break;
    case 2:
        if (primN < 2) { primIdx[primN++] = i; break; }
        primIdx[2] = i; addPoly(primIdx, 3, stripOdd); stripOdd ^= 1;
        primIdx[0] = primIdx[1]; primIdx[1] = i;
        break;
    case 3:
        primIdx[primN++] = i;
        if (primN == 4) {
            u32 q[4] = { primIdx[0], primIdx[1], primIdx[3], primIdx[2] };
            addPoly(q, 4, false);
            primIdx[0] = primIdx[2]; primIdx[1] = primIdx[3]; primN = 2;
        }
        break;
    }
}

static INLINE s32 n10(u32 v) { return (s32)(v << 22) >> 22; }
static void doNormal(u32 v) {
    s64 x = n10(v), y = n10(v >> 10), z = n10(v >> 20);              // 1.0.9
    if ((texParam >> 30) == 2) {
        curS = rawS + (s16)((x * tex.m[0] + y * tex.m[4] + z * tex.m[8]) >> 21);
        curT = rawT + (s16)((x * tex.m[1] + y * tex.m[5] + z * tex.m[9]) >> 21);
    }
    s32 n[3];
    for (int i = 0; i < 3; i++) n[i] = (s32)((x * vec.m[i] + y * vec.m[4 + i] + z * vec.m[8 + i]) >> 12);
    s32 c[3];
    for (int k = 0; k < 3; k++) c[k] = ((speEmi >> (16 + k * 5)) & 31) << 9;
    for (int i = 0; i < 4; i++) if (polyAttr & (1 << i)) {
        s32 d = -(s32)(((s64)lightVec[i][0] * n[0] + (s64)lightVec[i][1] * n[1] + (s64)lightVec[i][2] * n[2]) >> 9);
        s32 h = -(s32)(((s64)halfVec[i][0] * n[0] + (s64)halfVec[i][1] * n[1] + (s64)halfVec[i][2] * n[2]) >> 9);
        d = mx(0, mn(d, 511)); h = mx(0, mn(h, 511)); h = (h * h) >> 9;
        if (speEmi & 0x8000) h = shine[h >> 2] * 2;
        for (int k = 0; k < 3; k++) {
            s32 lc = (lightCol[i] >> (k * 5)) & 31;
            c[k] += (((difAmb >> (k * 5)) & 31) * lc * d) / 32;
            c[k] += (((speEmi >> (k * 5)) & 31) * lc * h) / 32;
            c[k] += (((difAmb >> (16 + k * 5)) & 31) * lc * 512) / 32;
        }
    }
    vtxColor = 0;
    for (int k = 0; k < 3; k++) vtxColor |= mn(c[k] >> 9, 31) << (k * 5);
}

static void boxTest(const u32 *p) {
    updClip();
    s32 b[6] = { (s16)p[0], (s16)(p[0] >> 16), (s16)p[1], (s16)(p[1] >> 16), (s16)p[2], (s16)(p[2] >> 16) };
    u32 all = 63;
    for (int i = 0; i < 8; i++) {
        s64 x = (s16)(b[0] + ((i & 1) ? b[3] : 0)), y = (s16)(b[1] + ((i & 2) ? b[4] : 0)), z = (s16)(b[2] + ((i & 4) ? b[5] : 0));
        s64 c[4];
        for (int k = 0; k < 4; k++) c[k] = (x * clip.m[k] + y * clip.m[4 + k] + z * clip.m[8 + k] + (s64)clip.m[12 + k] * 4096) >> 12;
        all &= (c[0] < -c[3]) | ((c[0] > c[3]) << 1) | ((c[1] < -c[3]) << 2) | ((c[1] > c[3]) << 3) | ((c[2] < -c[3]) << 4) | ((c[2] > c[3]) << 5);
    }
    boxRes = all ? 0 : 1;
}

static void exec(u32 cmd, const u32 *p) {
    Mtx m;
    switch (cmd) {
    case 0x10: mtxMode = p[0] & 3; break;
    case 0x11:
        if (mtxMode == 0) { projStk = proj; if (projSp) stackErr = 1; projSp = 1; }
        else if (mtxMode == 3) texStk = tex;
        else { if (posSp > 30) stackErr = 1; posStk[posSp & 31] = pos; vecStk[posSp & 31] = vec; posSp = (posSp + 1) & 63; }
        break;
    case 0x12:
        if (mtxMode == 0) { proj = projStk; projSp = 0; clipDirty = true; }
        else if (mtxMode == 3) tex = texStk;
        else { posSp = (posSp - ((s32)(p[0] << 26) >> 26)) & 63; if (posSp > 30) stackErr = 1; pos = posStk[posSp & 31]; vec = vecStk[posSp & 31]; clipDirty = true; }
        break;
    case 0x13: if (mtxMode == 0) projStk = proj; else if (mtxMode == 3) texStk = tex; else { posStk[p[0] & 31] = pos; vecStk[p[0] & 31] = vec; } break;
    case 0x14:
        if (mtxMode == 0) { proj = projStk; clipDirty = true; } else if (mtxMode == 3) tex = texStk;
        else { pos = posStk[p[0] & 31]; vec = vecStk[p[0] & 31]; clipDirty = true; }
        break;
    case 0x15: applyMtx(IDENT, true); break;
    case 0x16: case 0x18: for (int i = 0; i < 16; i++) m.m[i] = p[i]; applyMtx(m, cmd == 0x16); break;
    case 0x17: case 0x19: m = IDENT; for (int i = 0; i < 4; i++) for (int j = 0; j < 3; j++) m.m[i * 4 + j] = p[i * 3 + j]; applyMtx(m, cmd == 0x17); break;
    case 0x1A: m = IDENT; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) m.m[i * 4 + j] = p[i * 3 + j]; applyMtx(m, false); break;
    case 0x1B: m = IDENT; for (int i = 0; i < 3; i++) m.m[i * 5] = p[i]; applyMtx(m, false, true); break;
    case 0x1C: m = IDENT; for (int i = 0; i < 3; i++) m.m[12 + i] = p[i]; applyMtx(m, false); break;
    case 0x20: vtxColor = p[0] & 0x7FFF; break;
    case 0x21: doNormal(p[0]); break;
    case 0x22:
        rawS = (s16)p[0]; rawT = (s16)(p[0] >> 16);
        if ((texParam >> 30) == 1) {
            curS = (s16)(((s64)rawS * tex.m[0] + (s64)rawT * tex.m[4] + tex.m[8] + tex.m[12]) >> 12);
            curT = (s16)(((s64)rawS * tex.m[1] + (s64)rawT * tex.m[5] + tex.m[9] + tex.m[13]) >> 12);
        } else { curS = rawS; curT = rawT; }
        break;
    case 0x23: vx = p[0]; vy = p[0] >> 16; vz = p[1]; addVertex(); break;
    case 0x24: vx = (p[0] & 0x3FF) << 6; vy = ((p[0] >> 10) & 0x3FF) << 6; vz = ((p[0] >> 20) & 0x3FF) << 6; addVertex(); break;
    case 0x25: vx = p[0]; vy = p[0] >> 16; addVertex(); break;
    case 0x26: vx = p[0]; vz = p[0] >> 16; addVertex(); break;
    case 0x27: vy = p[0]; vz = p[0] >> 16; addVertex(); break;
    case 0x28: vx += n10(p[0]); vy += n10(p[0] >> 10); vz += n10(p[0] >> 20); addVertex(); break;
    case 0x29: polyAttrNext = p[0]; break;
    case 0x2A: texParam = p[0]; break;
    case 0x2B: palBase = p[0] & 0x1FFF; break;
    case 0x30: difAmb = p[0]; if (p[0] & 0x8000) vtxColor = p[0] & 0x7FFF; break;
    case 0x31: speEmi = p[0]; break;
    case 0x32: {
        u32 i = p[0] >> 30; s64 x = n10(p[0]), y = n10(p[0] >> 10), z = n10(p[0] >> 20);
        for (int k = 0; k < 3; k++) lightVec[i][k] = (s32)((x * vec.m[k] + y * vec.m[4 + k] + z * vec.m[8 + k]) >> 12);
        halfVec[i][0] = lightVec[i][0] >> 1; halfVec[i][1] = lightVec[i][1] >> 1; halfVec[i][2] = (lightVec[i][2] - 512) >> 1;
        break;
    }
    case 0x33: lightCol[p[0] >> 30] = p[0] & 0x7FFF; break;
    case 0x34: for (int i = 0; i < 128; i++) shine[i] = p[i >> 2] >> ((i & 3) * 8); break;
    case 0x40: prim = p[0] & 3; primN = 0; stripOdd = 0; inBegin = 1; polyAttr = polyAttrNext; break;
    case 0x41: break;
    case 0x50: swapMode = p[0] & 3; swapPending = 1; break;
    case 0x60:
        viewport = p[0];
        if (nvp && vpList[back][nvp - 1] == p[0]) break;
        if (nvp < 16) vpList[back][nvp++] = p[0]; else vpList[back][15] = p[0];
        break;
    case 0x70: boxTest(p); break;
    case 0x71: {
        vx = p[0]; vy = p[0] >> 16; vz = p[1]; updClip();
        for (int k = 0; k < 4; k++) posRes[k] = (s32)(((s64)vx * clip.m[k] + (s64)vy * clip.m[4 + k] + (s64)vz * clip.m[8 + k] + (s64)clip.m[12 + k] * 4096) >> 12);
        break;
    }
    case 0x72: { s64 x = n10(p[0]), y = n10(p[0] >> 10), z = n10(p[0] >> 20); for (int k = 0; k < 3; k++) vecRes[k] = (s16)((x * vec.m[k] + y * vec.m[4 + k] + z * vec.m[8 + k]) >> 9); break; }
    }
}
static void command(u32 cmd, u32 v) {                                // 1 ワードずつ受け取り、揃ったら実行
    static u32 cur, n;
    if (cmd != cur) { cur = cmd; n = 0; }
    if (cmd >= 0x73) return;
    params[n++] = v;
    if (n >= pcount[cmd]) { n = 0; exec(cmd, params); }
}
static INLINE void submit(u32 cmd, u32 v) {
    if (swapPending || qHead != qTail) {
        u32 nx = (qTail + 1) & 65535;
        if (nx != qHead) { queue[qTail].cmd = cmd; queue[qTail].v = v; qTail = nx; } else LOG("gx queue full\n");
        return;
    }
    command(cmd, v);
}
void gxFifoWrite(u32 v) {
    if (!fifoCmd) { fifoCmd = v; np_ = 0; }
    else {
        submit(fifoCmd & 0xFF, v);
        if (++np_ >= pcount[(fifoCmd & 0xFF) < 0x73 ? fifoCmd & 0xFF : 0]) { np_ = 0; fifoCmd >>= 8; }
    }
    while (fifoCmd) {                                                // 引数なし命令をまとめて処理
        u32 c = fifoCmd & 0xFF;
        if (c < 0x73 && pcount[c]) break;
        if (c) submit(c, 0);
        fifoCmd >>= 8;
    }
}
void gxPortWrite(u32 cmd, u32 v) { submit(cmd, v); }

void gxIrqCheck() { if (gxIrqMode && !(qHead != qTail && ((qTail - qHead) & 65535) > 128)) cpu[0].iflag |= 1u << IRQ_GXFIFO, cpuIrqChanged(0); }

void gxVblank() {
    if (!swapPending) return;
    swapPending = 0;
    frontV = nv; frontP = np; frontVp = nvp; frontMode = swapMode; back ^= 1;
    nv = np = 0; nvp = 1; vpList[back][0] = viewport;
    primN = 0;
    while (qHead != qTail && !swapPending) { u32 h = qHead; qHead = (qHead + 1) & 65535; command(queue[h].cmd, queue[h].v); }
    gxIrqCheck();
}

u32 gxRead(u32 o) {
    if (o < 0x400) return o >= 0x330 && o < 0x3C0 ? regs3d[(o - 0x330) >> 2] : 0;
    if (o == 0x600) {
        u32 q = mn((qTail - qHead) & 65535, 256u);
        return (boxRes << 1) | ((posSp & 31) << 8) | (projSp << 13) | (stackErr << 15) | (q << 16) | ((q < 128) << 25) | ((q == 0) << 26) | ((swapPending || q) ? 1u << 27 : 0) | (gxIrqMode << 30);
    }
    if (o == 0x604) return mn(np, 2048u) | (mn(nv, 6144u) << 16);
    if (o >= 0x620 && o < 0x630) return posRes[(o >> 2) & 3];
    if (o >= 0x630 && o < 0x638) return o == 0x630 ? (u16)vecRes[0] | ((u32)(u16)vecRes[1] << 16) : (u16)vecRes[2];
    if (o >= 0x640 && o < 0x680) { updClip(); return clip.m[(o - 0x640) >> 2]; }
    if (o >= 0x680 && o < 0x6A4) { u32 i = (o - 0x680) >> 2; return vec.m[(i / 3) * 4 + i % 3]; }
    return 0;
}
void gxWrite(u32 o, u32 v, u32 mask) {
    if (o >= 0x330 && o < 0x3C0) { u32 &r = regs3d[(o - 0x330) >> 2]; r = (r & ~mask) | (v & mask); return; }
    if (o >= 0x400 && o < 0x440) { gxFifoWrite(v); return; }
    if (o >= 0x440 && o < 0x5CC) { gxPortWrite((o - 0x400) >> 2, v); return; }
    if (o == 0x600) {
        if (v & mask & 0x8000) { stackErr = 0; projSp = 0; }
        if (mask & 0xFF000000) { gxIrqMode = v >> 30; gxIrqCheck(); }
    }
}
void gpu3dReset() {
    nv = np = frontV = frontP = 0; back = 0; swapPending = qHead = qTail = 0; nvp = 1; frontVp = 1; viewport = 0xBFFF0000; vpList[0][0] = vpList[1][0] = viewport;
    mtxMode = posSp = projSp = stackErr = 0; proj = pos = vec = tex = clip = projStk = texStk = IDENT; clipDirty = true;
    for (int i = 0; i < 32; i++) posStk[i] = vecStk[i] = IDENT;
    fifoCmd = np_ = gxIrqMode = 0; polyAttr = polyAttrNext = texParam = palBase = 0; inBegin = 0; vtxColor = 0x7FFF; disp3d = 0;
    memset(regs3d, 0, sizeof regs3d);
}

// ================================================================ テクスチャ
struct TexEnt { u32 param, pal, hash, epoch, used, id, w, h; };
static TexEnt texEnt[MAXTEX]; static u32 texN, texClock;
u32 texUpload[MAXTEX * 5], texUploadN;                               // id, w, h, offset, 透明部分の有無
u8 texData[TEXBUF]; static u32 texFill;

static INLINE u32 col(u32 c, u32 a) {                                // RGB555 → 乗算済み RGBA8
    u32 r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
    if (a != 255) { r = r * a / 255; g = g * a / 255; b = b * a / 255; }
    return r | (g << 8) | (b << 16) | (a << 24);
}
static INLINE u8 texByte(u32 a) { u8 *s = vTex[(a >> 17) & 3]; return s ? s[a & 0x1FFFF] : 0; }
static INLINE u32 palCol(u32 a) { u8 *s = vTexPal[(a >> 14) & 7]; return s ? rd16(s + (a & 0x3FFE)) : 0; }

static u32 hashRange(u8 **tab, u32 shift, u32 n, u32 a, u32 len, u32 h) {
    u32 msk = (1u << shift) - 1;
    for (u32 i = 0; i < len; i += 8) {
        u8 *s = tab[((a + i) >> shift) & (n - 1)];
        u32 x = s ? rd32(s + ((a + i) & msk)) : 0, y = s ? rd32(s + ((a + i + 4) & msk)) : 0;
        h = (h ^ x) * 0x9E3779B1u; h = (h << 13) | (h >> 19); h = (h ^ y) * 0x85EBCA77u; h ^= h >> 15;
    }
    return h;
}
static void texRange(u32 prm, u32 pal, u32 &addr, u32 &len, u32 &pa, u32 &pl) {
    static const u8 bpp[8] = { 0, 8, 2, 4, 8, 2, 8, 16 };
    u32 f = (prm >> 26) & 7, w = 8u << ((prm >> 20) & 7), h = 8u << ((prm >> 23) & 7);
    addr = (prm & 0xFFFF) << 3; len = w * h * bpp[f] / 8;
    pa = pal << (f == 2 ? 3 : 4);
    static const u16 plen[8] = { 0, 64, 8, 32, 512, 0, 16, 0 };
    pl = plen[f];
}
static void decode(const TexEnt &e, u32 *o) {
    u32 f = (e.param >> 26) & 7, w = e.w, h = e.h, a, len, pa, pl;
    texRange(e.param, e.pal, a, len, pa, pl);
    bool t0 = e.param & (1 << 29);
    u32 P[256];
    if (pl) for (u32 i = 0; i < pl / 2; i++) P[i] = col(palCol(pa + i * 2), 255);
    if (t0 && f >= 2 && f <= 4) P[0] = 0;
    u32 n = w * h;
    switch (f) {
    case 1: for (u32 i = 0; i < n; i++) { u32 b = texByte(a + i), al = b >> 5; al = al * 4 + al / 2; o[i] = col(palCol(pa + (b & 31) * 2), al * 255 / 31); } break;
    case 6: for (u32 i = 0; i < n; i++) { u32 b = texByte(a + i), al = b >> 3; o[i] = col(palCol(pa + (b & 7) * 2), al * 255 / 31); } break;
    case 2: for (u32 i = 0; i < n; i += 4) { u32 b = texByte(a + i / 4); for (int k = 0; k < 4; k++) o[i + k] = P[(b >> (k * 2)) & 3]; } break;
    case 3: for (u32 i = 0; i < n; i += 2) { u32 b = texByte(a + i / 2); o[i] = P[b & 15]; o[i + 1] = P[b >> 4]; } break;
    case 4: for (u32 i = 0; i < n; i++) o[i] = P[texByte(a + i)]; break;
    case 7: for (u32 i = 0; i < n; i++) { u32 c = texByte(a + i * 2) | (texByte(a + i * 2 + 1) << 8); o[i] = (c & 0x8000) ? col(c, 255) : 0; } break;
    case 5: {
        u32 slot1 = 0x20000 + ((a & 0x1FFFF) >> 1) + ((a >> 17) == 2 ? 0x10000 : 0);
        for (u32 by = 0; by < h / 4; by++) for (u32 bx = 0; bx < w / 4; bx++) {
            u32 bi = by * (w / 4) + bx, info = texByte(slot1 + bi * 2) | (texByte(slot1 + bi * 2 + 1) << 8);
            u32 pb = pa + (info & 0x3FFF) * 4, md = info >> 14, c0 = palCol(pb), c1 = palCol(pb + 2), C[4];
            C[0] = col(c0, 255); C[1] = col(c1, 255);
            auto mix = [&](u32 x, u32 y, u32 d) {
                u32 r = 0; for (int s = 0; s < 15; s += 5) r |= ((((c0 >> s) & 31) * x + ((c1 >> s) & 31) * y) / d) << s; return col(r, 255);
            };
            if (md == 0) { C[2] = col(palCol(pb + 4), 255); C[3] = 0; }
            else if (md == 1) { C[2] = mix(1, 1, 2); C[3] = 0; }
            else if (md == 2) { C[2] = col(palCol(pb + 4), 255); C[3] = col(palCol(pb + 6), 255); }
            else { C[2] = mix(5, 3, 8); C[3] = mix(3, 5, 8); }
            for (int y = 0; y < 4; y++) { u32 b = texByte(a + bi * 4 + y); u32 *q = o + (by * 4 + y) * w + bx * 4; for (int k = 0; k < 4; k++) q[k] = C[(b >> (k * 2)) & 3]; }
        }
        break;
    }
    }
}
static u32 getTexture(u32 param, u32 pal) {                          // 0 = テクスチャなし
    u32 f = (param >> 26) & 7;
    if (!f) return 0;
    param &= 0x3FF0FFFF;
    if (f == 7) pal = 0;
    u32 hi = ((param * 0x9E3779B1u) ^ (pal * 0x85EBCA77u)) >> 21, i = hi;
    u32 oldest = ~0u, oi = hi;
    for (u32 k = 0; k < 24; k++) {
        i = (hi + k) & (MAXTEX - 1);
        TexEnt &e = texEnt[i];
        if (!e.id) { oi = i; break; }
        if (e.param == param && e.pal == pal) { oi = i; break; }
        if (e.used < oldest) { oldest = e.used; oi = i; }
    }
    TexEnt &e = texEnt[oi];
    bool same = e.id && e.param == param && e.pal == pal;
    if (same && e.epoch == vramEpoch) { e.used = texClock; return e.id; }
    u32 a, len, pa, pl; texRange(param, pal, a, len, pa, pl);
    u32 h = hashRange(vTex, 17, 4, a, len, 0x1234567);
    if (f == 5) {
        h = hashRange(vTex, 17, 4, 0x20000 + ((a & 0x1FFFF) >> 1) + ((a >> 17) == 2 ? 0x10000 : 0), len / 2, h);
        h = hashRange(vTexPal, 14, 8, pa, 0x1000, h);                // 使う範囲が不定なので広めに見る
    } else if (pl) h = hashRange(vTexPal, 14, 8, pa, pl, h);
    e.used = texClock; e.epoch = vramEpoch;
    if (same && e.hash == h) return e.id;
    e.param = param; e.pal = pal; e.hash = h; e.id = oi + 1;
    e.w = 8u << ((param >> 20) & 7); e.h = 8u << ((param >> 23) & 7);
    u32 bytes = e.w * e.h * 4;
    if (texFill + bytes > TEXBUF || texUploadN >= MAXTEX) { e.epoch = vramEpoch - 1; e.hash = ~h; return e.id; }
    decode(e, (u32 *)(texData + texFill));
    u32 *u = texUpload + texUploadN++ * 5, all = ~0u;
    for (u32 i = 0; i < e.w * e.h; i++) all &= ((u32 *)(texData + texFill))[i];
    u[0] = e.id; u[1] = e.w; u[2] = e.h; u[3] = texFill; u[4] = (all >> 24) != 255;
    texFill += bytes;
    return e.id;
}

// ================================================================ 描画リスト
static Vtx listVbuf[MAXV];
Vtx *listV = listVbuf; u32 listVN;                                   // 描画中に書き換わらないよう写しを持つ
u16 listI[MAXP * 6]; u32 listIN;
u32 listB[MAXBATCH * 8], listBN;                                     // 先頭, 数, テクスチャ, attr, texparam, viewport, 種類, 予備
u32 list3D[64];                                                      // 3D 全体の設定
u32 snapSeq;

void gxSnapshot() {
    texClock++; texUploadN = 0; texFill = 0;
    int f = back ^ 1;
    memcpy(listVbuf, vbuf[f], frontV * sizeof(Vtx)); listVN = frontV; listIN = 0; listBN = 0; snapSeq++;
    list3D[0] = disp3d; list3D[1] = frontMode;
    for (int i = 0; i < 0x90 / 4; i++) list3D[4 + i] = regs3d[i];
    static u16 order[MAXP], tmp[MAXP]; u32 n = 0, tr = 0;
    for (u32 i = 0; i < frontP; i++) {
        const Poly &p = pbuf[f][i]; u32 al = (p.attr >> 16) & 31, fmt = (p.tex >> 26) & 7;
        if ((al == 0 || al == 31) && fmt != 1 && fmt != 6 && ((p.attr >> 4) & 3) != 3) order[n++] = i; else tmp[tr++] = i;
    }
    u32 solid = n;
    if (frontMode & 1) for (u32 i = 0; i < tr; i++) order[n++] = tmp[i];
    else {                                                           // 下端→上端の順で安定ソート
        static u16 cnt[2][257]; static u16 t2[MAXP];
        for (int pass = 0; pass < 2; pass++) {
            u16 c[257] = {}; u16 *src = pass ? t2 : tmp, *dst = pass ? tmp : t2;
            for (u32 i = 0; i < tr; i++) c[((pbuf[f][src[i]].key >> (pass * 8)) & 255) + 1]++;
            for (int i = 0; i < 256; i++) c[i + 1] += c[i];
            for (u32 i = 0; i < tr; i++) dst[c[(pbuf[f][src[i]].key >> (pass * 8)) & 255]++] = src[i];
        }
        for (u32 i = 0; i < tr; i++) order[n++] = tmp[i];
    }
    const Poly *last = nullptr; u32 *b = nullptr;
    for (u32 i = 0; i < n; i++) {
        const Poly &p = pbuf[f][order[i]];
        u32 kind = i >= solid;
        if (!last || last->attr != p.attr || last->tex != p.tex || last->pal != p.pal || last->vp != p.vp || b[6] != kind) {
            if (listBN >= MAXBATCH) break;
            b = listB + listBN++ * 8;
            b[0] = listIN; b[1] = 0; b[2] = getTexture(p.tex, p.pal); b[3] = p.attr; b[4] = p.tex; b[5] = vpList[f][p.vp]; b[6] = kind; b[7] = p.pal;
            last = &p;
        }
        u16 *o = listI + listIN;
        o[0] = p.v[0]; o[1] = p.v[1]; o[2] = p.v[2]; listIN += 3; b[1] += 3;
        if (p.n == 4) { o[3] = p.v[0]; o[4] = p.v[2]; o[5] = p.v[3]; listIN += 3; b[1] += 3; }
    }
}
void gxForgetTextures() { memset(texEnt, 0, sizeof texEnt); }
