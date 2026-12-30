// WebGL2 による HD 描画。3D は元の 4 倍の解像度で描き直し、2D と合成する
'use strict';
const VS3 = `#version 300 es
precision highp float;
layout(location=0) in vec4 p; layout(location=1) in vec2 st; layout(location=2) in vec4 col;
uniform vec2 ts; out vec2 uv; out vec3 vc;
void main(){ gl_Position = p / 4096.0; uv = st / (16.0 * ts); vc = col.rgb; }`;
const FS3 = `#version 300 es
precision highp float;
in vec2 uv; in vec3 vc;
layout(location=0) out vec4 o; layout(location=1) out vec4 at;
uniform sampler2D tex; uniform vec4 poly;   // α, モード, テクスチャ有無(1=抜き 2=半透明形式), 使う画素(0全部 1不透明 2半透明)
uniform vec4 dep;                           // W深度か, 深度のずらし, ID/63, 霧
uniform vec2 misc;                          // α比較値, ハイライト
uniform vec3 toon[32];
void main(){
  vec4 t = vec4(1.0); vec3 c = vc; float a = poly.x;
  if (poly.z > 0.5) {
    t = texture(tex, uv);
    if (poly.z < 1.5) { if (poly.y != 1.0 && t.a < 0.5) discard; t.rgb /= max(t.a, 0.001); if (poly.y != 1.0) t.a = 1.0; }
    else t.rgb /= max(t.a, 0.001);
  }
  if (poly.y == 1.0) { c = mix(vc, t.rgb, poly.z > 0.5 ? t.a : 0.0); }
  else if (poly.y == 2.0) {
    vec3 tn = toon[int(vc.r * 31.0 + 0.5)];
    if (misc.y > 0.5) c = min(t.rgb * vc.r + tn, 1.0); else c = t.rgb * tn;
    a *= t.a;
  } else { c = t.rgb * vc; a *= t.a; }
  if (a <= misc.x) discard;
  if (poly.w == 1.0) { if (a < 0.98) discard; } else if (poly.w == 2.0) { if (a >= 0.98) discard; }
  if (a > 0.98) a = 1.0;
  o = vec4(c * a, a); at = vec4(dep.z, dep.w, 1.0, 1.0);
  gl_FragDepth = clamp((dep.x > 0.5 ? (4096.0 / gl_FragCoord.w) / 16777215.0 : gl_FragCoord.z) - dep.y, 0.0, 1.0);
}`;
const VSQ = `#version 300 es
precision highp float;
uniform vec4 r; uniform float rot; out vec2 v;
void main(){ vec2 q = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1)); v = rot > 1.5 ? vec2(1.0 - q.y, q.x) : rot > 0.5 ? vec2(q.y, 1.0 - q.x) : q; gl_Position = vec4(r.xy + q * r.zw, 0.0, 1.0); }`;
// 輪郭線と霧
const FSP = `#version 300 es
precision highp float;
in vec2 v; out vec4 o;
uniform sampler2D c, at; uniform highp sampler2D dp; uniform vec3 edge[8]; uniform vec4 fog; uniform vec4 fp; uniform float ft[32];
uniform ivec2 flags; uniform int sc; uniform vec2 clr;
void main(){
  ivec2 p = ivec2(gl_FragCoord.xy), mx = textureSize(c, 0) - 1;
  vec4 x = texelFetch(c, p, 0), a = texelFetch(at, p, 0); float d = texelFetch(dp, p, 0).r;
  if (flags.x == 1 && a.b > 0.5) {
    for (int i = 0; i < 4; i++) {
      ivec2 q = p + (i == 0 ? ivec2(sc, 0) : i == 1 ? ivec2(-sc, 0) : i == 2 ? ivec2(0, sc) : ivec2(0, -sc));
      bool outside = any(lessThan(q, ivec2(0))) || any(greaterThan(q, mx));
      float id = outside ? clr.x : texelFetch(at, q, 0).r, e = outside ? clr.y : texelFetch(dp, q, 0).r;
      if (abs(id - a.r) > 0.008 && d < e) { x = vec4(edge[int(a.r * 63.0 + 0.5) >> 3], 1.0); break; }
    }
  }
  if (flags.y > 0 && a.g > 0.5) {
    float z = d * 32768.0 - fp.x, k = z / fp.y - 1.0, den;
    if (k <= 0.0) den = z < 0.0 ? 0.0 : ft[0]; else if (k >= 31.0) den = ft[31]; else { int n = int(k); den = mix(ft[n], ft[n + 1], fract(k)); }
    float na = mix(x.a, fog.a, den);
    if (flags.y == 1) { vec3 s = x.a > 0.0 ? x.rgb / x.a : fog.rgb; x.rgb = mix(s, fog.rgb, den) * na; } else x.rgb = x.a > 0.0 ? x.rgb / x.a * na : vec3(0.0);
    x.a = na;
  }
  o = x;
}`;
// 2D と 3D の合成。2D の輪郭もドットの段差が目立たないよう整える
const FSC = `#version 300 es
precision highp float;
in vec2 v; out vec4 o;
uniform sampler2D A, L, T3; uniform vec4 mode;   // 3D/写しあり(1=3D 2=写し), 表の行位置, 行パラメータの列, 明るさ調整なし
uniform vec2 outPx;
vec4 px(ivec2 p) { return texelFetch(A, clamp(p, ivec2(0), ivec2(255, 191)) + ivec2(0, int(mode.y)), 0); }
vec3 comp(ivec2 p, vec4 c3) {
  p = clamp(p, ivec2(0), ivec2(255, 191));
  vec4 u = px(p); vec3 c = u.rgb;
  vec4 l0 = texelFetch(L, ivec2(int(mode.z), p.y), 0) * 255.0;
  int f = int(u.a * 255.0 + 0.5);
  if ((f & 16) != 0) { if (mode.x > 1.5) c = c3.rgb; }
  else if (f != 0 && c3.a > 0.0) {
    vec4 b = texelFetch(A, p + ivec2(0, 192 + int(mode.y)), 0);
    if ((f & 1) != 0) {
      vec3 s = c3.rgb / c3.a;
      if ((f & 8) != 0) { int m = int(l0.z + 0.5); float y = float(m & 31) / 16.0; s = (m >> 6) == 1 ? s + (1.0 - s) * y : s * (1.0 - y); }
      c = (f & 4) != 0 ? b.rgb * (1.0 - c3.a) + s * c3.a : s;
    } else {
      if ((f & 4) != 0) {
        int e = int(b.a * 255.0 + 0.5); float ea = float(e & 31) / 16.0, eb = (e & 128) != 0 ? min(l0.y, 16.0) / 16.0 : 1.0 - ea;
        c = mix(c, min(b.rgb * ea + c3.rgb / c3.a * eb, 1.0), c3.a);
      } else c = b.rgb;
    }
  }
  if (mode.w > 0.5) return c;
  int mb = int(l0.w + 0.5); float mf = float(mb & 31) / 16.0;
  if ((mb >> 6) == 1) c += (1.0 - c) * mf; else if ((mb >> 6) == 2) c *= 1.0 - mf;
  return c;
}
float df(vec4 a, vec4 b) { vec3 d = abs(a.rgb - b.rgb); return dot(d, vec3(0.6, 1.0, 0.4)) + step(0.002, abs(a.a - b.a)) * 0.5; }
void main(){
  vec2 q = vec2(v.x, 1.0 - v.y) * vec2(256.0, 192.0);
  vec4 c3 = vec4(0.0); ivec2 p = ivec2(floor(q)); vec2 f = q - vec2(p) - 0.5;
  if (mode.x > 1.5) c3 = texture(T3, v);
  else if (mode.x > 0.5) {
    vec4 l1 = texelFetch(L, ivec2(1, clamp(p.y, 0, 191)), 0) * 255.0;
    float h = floor(l1.x + 0.5) + 256.0 * floor(l1.y + 0.5); if (h > 255.0) h -= 512.0;
    float x = (q.x + h) / 256.0;
    if (x >= 0.0 && x <= 1.0) c3 = texture(T3, vec2(x, v.y));
  }
  // 斜め方向のつながりを見て、角の画素を隣の色で滑らかに埋める
  ivec2 s = ivec2(f.x < 0.0 ? -1 : 1, f.y < 0.0 ? -1 : 1); vec2 g = abs(f);
  vec4 e = px(p), h = px(p + ivec2(s.x, 0)), k = px(p + ivec2(0, s.y)), i = px(p + s);
  vec3 c = comp(p, c3);
  float aa = 256.0 / outPx.x;
  float dhk = df(h, k), dei = df(e, i);
  bool cut = false;
  if (df(e, h) > 0.04 && df(e, k) > 0.04) {
    vec4 b = px(p + ivec2(s.x, -s.y)), d = px(p + ivec2(-s.x, s.y)), h2 = px(p + ivec2(2 * s.x, 0)), k2 = px(p + ivec2(0, 2 * s.y));
    vec4 b1 = px(p - ivec2(0, s.y)), d1 = px(p - ivec2(s.x, 0)), i1 = px(p + ivec2(s.x, 2 * s.y)), i2 = px(p + ivec2(2 * s.x, s.y));
    float w1 = df(e, b) + df(e, d) + df(i, k2) + df(i, h2) + 4.0 * dhk;
    float w2 = df(h, b1) + df(h, i2) + df(k, d1) + df(k, i1) + 4.0 * dei;
    if (w1 < w2) {
      cut = true;
      float ke = df(k, b), hd = df(h, d), pos;
      if (ke * 2.0 <= hd && df(e, b) > 0.04) pos = g.x * 0.5 + g.y - 0.5;           // ゆるい傾き
      else if (hd * 2.0 <= ke && df(e, d) > 0.04) pos = g.x + g.y * 0.5 - 0.5;
      else pos = (g.x + g.y - 0.75) * 0.8;
      float m = clamp(pos / aa + 0.5, 0.0, 1.0);
      if (m > 0.0) c = mix(c, comp(p + (df(e, h) <= df(e, k) ? ivec2(s.x, 0) : ivec2(0, s.y)), c3), m);
    }
  }
  if (!cut) {   // 画素の境目だけを 1 画面ドット分ぼかす
    vec2 w = clamp((g - 0.5) / aa + 0.5, 0.0, 1.0);
    if (w.x > 0.0) c = mix(c, comp(p + ivec2(s.x, 0), c3), w.x);
    if (w.y > 0.0) c = mix(c, comp(p + ivec2(0, s.y), c3), w.y);
  }
  o = vec4(c, 1.0);
}`;

class Renderer {
  constructor(canvas) {
    this.cv = canvas; this.scale = 4;
    const gl = this.gl = canvas.getContext('webgl2', { alpha: false, antialias: false, depth: false, stencil: false, powerPreference: 'high-performance', preserveDrawingBuffer: false });
    if (!gl) throw new Error('WebGL2 が使えません');
    this.setup();
  }
  prog(vs, fs) {
    const gl = this.gl, p = gl.createProgram();
    for (const [t, s] of [[gl.VERTEX_SHADER, vs], [gl.FRAGMENT_SHADER, fs]]) {
      const h = gl.createShader(t); gl.shaderSource(h, s); gl.compileShader(h);
      if (!gl.getShaderParameter(h, gl.COMPILE_STATUS) && !gl.isContextLost()) throw new Error(gl.getShaderInfoLog(h));
      gl.attachShader(p, h);
    }
    gl.linkProgram(p); const u = {};
    for (let i = 0, n = gl.getProgramParameter(p, gl.ACTIVE_UNIFORMS) || 0; i < n; i++) { const nm = gl.getActiveUniform(p, i).name; u[nm.replace('[0]', '')] = gl.getUniformLocation(p, nm); }
    return { p, u };
  }
  tex(w, h, ifmt, fmt, type, filter) {
    const gl = this.gl, t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t);
    gl.texStorage2D(gl.TEXTURE_2D, 1, ifmt, w, h);
    for (const k of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER]) gl.texParameteri(gl.TEXTURE_2D, k, filter);
    for (const k of [gl.TEXTURE_WRAP_S, gl.TEXTURE_WRAP_T]) gl.texParameteri(gl.TEXTURE_2D, k, gl.CLAMP_TO_EDGE);
    return t;
  }
  setup() {
    const gl = this.gl, S = this.scale, W = 256 * S, H = 192 * S;
    this.p3 = this.prog(VS3, FS3); this.pp = this.prog(VSQ, FSP); this.pc = this.prog(VSQ, FSC);
    this.col = this.tex(W, H, gl.RGBA8, 0, 0, gl.LINEAR); this.att = this.tex(W, H, gl.RGBA8, 0, 0, gl.NEAREST);
    this.dep = this.tex(W, H, gl.DEPTH24_STENCIL8, 0, 0, gl.NEAREST); this.post = this.tex(W, H, gl.RGBA8, 0, 0, gl.LINEAR);
    this.fb = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, this.fb);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, this.col, 0);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT1, gl.TEXTURE_2D, this.att, 0);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.DEPTH_STENCIL_ATTACHMENT, gl.TEXTURE_2D, this.dep, 0);
    this.caps = [null, null, null, null]; this.fb3 = gl.createFramebuffer(); this.shown = [0, 0];
    this.fb2 = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, this.fb2);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, this.post, 0);
    this.t2 = this.tex(256, 768, gl.RGBA8, 0, 0, gl.NEAREST); this.tl = this.tex(4, 192, gl.RGBA8, 0, 0, gl.NEAREST);
    this.vao = gl.createVertexArray(); gl.bindVertexArray(this.vao);
    this.vb = gl.createBuffer(); this.ib = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, this.vb); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, this.ib);
    gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 4, gl.FLOAT, false, 24, 0);
    gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 2, gl.SHORT, false, 24, 16);
    gl.enableVertexAttribArray(2); gl.vertexAttribPointer(2, 4, gl.UNSIGNED_BYTE, true, 24, 20);
    this.vao0 = gl.createVertexArray();
    this.texs = new Map(); this.samp = {};
    this.aniso = gl.getExtension('EXT_texture_filter_anisotropic');
    this.has3d = false; this.ready = false; this.blank = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, this.blank); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(4).fill(255));
  }
  sampler(tp, mip) {
    const gl = this.gl, w = (b, f) => !(tp & b) ? gl.CLAMP_TO_EDGE : (tp & f) ? gl.MIRRORED_REPEAT : gl.REPEAT;
    const s = w(1 << 16, 1 << 18), t = w(1 << 17, 1 << 19), k = s + ',' + t + mip;
    let o = this.samp[k];
    if (!o) {
      o = this.samp[k] = gl.createSampler();
      gl.samplerParameteri(o, gl.TEXTURE_WRAP_S, s); gl.samplerParameteri(o, gl.TEXTURE_WRAP_T, t);
      gl.samplerParameteri(o, gl.TEXTURE_MAG_FILTER, gl.LINEAR); gl.samplerParameteri(o, gl.TEXTURE_MIN_FILTER, mip ? gl.LINEAR_MIPMAP_LINEAR : gl.LINEAR);
      if (mip && this.aniso) gl.samplerParameterf(o, this.aniso.TEXTURE_MAX_ANISOTROPY_EXT, 4);
    }
    return o;
  }
  upload(m) {   // 届いたフレームを GPU へ送る
    const gl = this.gl; gl.activeTexture(gl.TEXTURE0);
    if (m.tex) {
      const L = m.tex.list;
      for (let i = 0; i < L.length; i += 5) {
        const old = this.texs.get(L[i]), w = L[i + 1], h = L[i + 2], mip = !L[i + 4];
        let t = old;
        if (!old || old.w !== w || old.h !== h || old.mip !== mip) {
          if (old) gl.deleteTexture(old.t);
          t = { t: gl.createTexture(), w, h, mip }; this.texs.set(L[i], t);
          gl.bindTexture(gl.TEXTURE_2D, t.t); gl.texStorage2D(gl.TEXTURE_2D, mip ? Math.log2(Math.max(w, h)) + 1 | 0 : 1, gl.RGBA8, w, h);
        } else gl.bindTexture(gl.TEXTURE_2D, t.t);
        gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, w, h, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(m.tex.buf, L[i + 3], w * h * 4));
        if (mip) gl.generateMipmap(gl.TEXTURE_2D);
      }
    }
    gl.bindTexture(gl.TEXTURE_2D, this.t2); gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, 256, 768, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(m.f2, 0, 256 * 768 * 4));
    gl.bindTexture(gl.TEXTURE_2D, this.tl); gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, 4, 192, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(m.f2, 256 * 768 * 4, 192 * 16));
    this.swap = m.swap; this.has3d = !!m.has3d; this.ready = true;
    this.shown = m.shown; if (m.has3d) this.draw3d(m);
    if (m.cap) {   // 画面の写しを HD のまま残す
      const S = this.scale, k = m.cap - 1; if (!this.caps[k]) this.caps[k] = this.tex(256 * S, 192 * S, gl.RGBA8, 0, 0, gl.LINEAR);
      gl.bindFramebuffer(gl.FRAMEBUFFER, this.fb3); gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, this.caps[k], 0);
      gl.viewport(0, 0, 256 * S, 192 * S); this.compose(0, -1, -1, 2, 2, 256 * S, 1);
    }
  }
  compose(e, x, y, w, h, px, raw, rot = 0) {   // e: 0=エンジンA 1=エンジンB  rot: 1=左へ90度 2=右へ90度
    const gl = this.gl, U = this.pc.u, sh = this.shown[e], cap = sh ? this.caps[sh - 1] : null;
    gl.useProgram(this.pc.p); gl.bindVertexArray(this.vao0); gl.disable(gl.BLEND); gl.disable(gl.DEPTH_TEST);
    [this.t2, this.tl, cap || this.cur3 || this.col].forEach((t, i) => { gl.activeTexture(gl.TEXTURE0 + i); gl.bindTexture(gl.TEXTURE_2D, t); });
    gl.uniform1i(U.A, 0); gl.uniform1i(U.L, 1); gl.uniform1i(U.T3, 2);
    gl.uniform4f(U.mode, cap ? 2 : e === 0 && this.has3d ? 1 : 0, e * 384, e * 2, raw); gl.uniform2f(U.outPx, px, px * 0.75);
    gl.uniform4f(U.r, x, y, w, h); gl.uniform1f(U.rot, rot); gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4); gl.activeTexture(gl.TEXTURE0);
  }
  draw3d(m) {
    const gl = this.gl, S = this.scale, W = 256 * S, H = 192 * S, G = new Uint32Array(m.geo, 0, 64), B = new Uint32Array(m.geo, 256, m.nb * 8), P = this.p3.u;
    const vo = 256 + m.nb * 32, cnt = G[0], rgb = (c) => [(c & 31) / 31, ((c >> 5) & 31) / 31, ((c >> 10) & 31) / 31];
    gl.bindVertexArray(this.vao); gl.bindBuffer(gl.ARRAY_BUFFER, this.vb);
    gl.bufferData(gl.ARRAY_BUFFER, new Uint8Array(m.geo, vo, m.nv * 24), gl.STREAM_DRAW);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint16Array(m.geo, vo + m.nv * 24, m.ni), gl.STREAM_DRAW);
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.fb); gl.drawBuffers([gl.COLOR_ATTACHMENT0, gl.COLOR_ATTACHMENT1]);
    gl.viewport(0, 0, W, H); gl.disable(gl.BLEND); gl.enable(gl.DEPTH_TEST); gl.enable(gl.STENCIL_TEST); gl.depthMask(true); gl.stencilMask(255); gl.colorMask(true, true, true, true);
    const cc = G[12], ca = ((cc >> 16) & 31) / 31, c = rgb(cc), cd = G[13] & 0x7FFF, cid = ((cc >> 24) & 63) / 63, cdep = cd === 0x7FFF ? 1 : cd * 512 / 16777215;
    gl.clearBufferfv(gl.COLOR, 0, [c[0] * ca, c[1] * ca, c[2] * ca, ca]); gl.clearBufferfv(gl.COLOR, 1, [cid, (cc >> 15) & 1, 0, 1]);
    gl.clearBufferfi(gl.DEPTH_STENCIL, 0, cdep, (cc >> 24) & 63);
    gl.useProgram(this.p3.p); gl.uniform1i(P.tex, 0);
    const toon = new Float32Array(96), T16 = new Uint16Array(m.geo, 24 * 4, 32); for (let i = 0; i < 32; i++) toon.set(rgb(T16[i]), i * 3);
    gl.uniform3fv(P.toon, toon);
    gl.uniform2f(P.misc, (cnt & 4) ? (G[8] & 31) / 31 + 0.01 : 0.005, (cnt >> 1) & 1);
    gl.blendFuncSeparate(gl.ONE, gl.ONE_MINUS_SRC_ALPHA, gl.ONE, gl.ONE_MINUS_SRC_ALPHA);
    const wbuf = (G[1] >> 1) & 1; let shadowMask = false, mrt = true, vp = -1, lastTex = -1, lastSamp = null;
    const setMrt = (on) => { if (on !== mrt) { mrt = on; gl.drawBuffers(on ? [gl.COLOR_ATTACHMENT0, gl.COLOR_ATTACHMENT1] : [gl.COLOR_ATTACHMENT0, gl.NONE]); } };
    for (let i = 0; i < B.length; i += 8) {
      const first = B[i] * 2, n = B[i + 1], id = B[i + 2], at = B[i + 3], tp = B[i + 4], v = B[i + 5], trans = B[i + 6];
      const mode = (at >> 4) & 3, al = (at >> 16) & 31, pid = (at >> 24) & 63, fmt = (tp >> 26) & 7, eq = (at >> 14) & 1;
      if (v !== vp) { vp = v; const x = v & 255, y = (v >> 8) & 255; gl.viewport(x * S, y * S, (((v >> 16) & 255) - x + 1) * S, ((v >>> 24) - y + 1) * S); }
      const tx = (cnt & 1) && id ? this.texs.get(id) : null;
      if (tx) { if (lastTex !== tx.t) { gl.bindTexture(gl.TEXTURE_2D, tx.t); lastTex = tx.t; } const s = this.sampler(tp, tx.mip); if (s !== lastSamp) { gl.bindSampler(0, s); lastSamp = s; } gl.uniform2f(P.ts, tx.w, tx.h); }
      else { if (lastTex !== this.blank) { gl.bindTexture(gl.TEXTURE_2D, this.blank); lastTex = this.blank; } gl.uniform2f(P.ts, 1, 1); }
      gl.uniform4f(P.dep, wbuf, eq ? (wbuf ? 255 : 512) / 16777215 : 0, pid / 63, (at >> 15) & 1);
      const wire = al === 0, A = wire ? 1 : al / 31, tk = tx ? (fmt === 1 || fmt === 6 ? 2 : 1) : 0, df = eq ? gl.LEQUAL : gl.LESS;
      const setPoly = (k) => gl.uniform4f(P.poly, A, mode === 3 ? 1 : mode, tk, k);
      const go = () => gl.drawElements(gl.TRIANGLES, n, gl.UNSIGNED_SHORT, first);
      if (mode === 3) {   // 影
        setMrt(false);
        if (pid === 0) {
          if (!shadowMask) { gl.stencilMask(0x80); gl.clearBufferiv(gl.STENCIL, 0, [0]); shadowMask = true; }
          gl.disable(gl.BLEND); setPoly(0); gl.colorMask(false, false, false, false); gl.depthMask(false); gl.depthFunc(gl.LESS);
          gl.stencilMask(0x80); gl.stencilFunc(gl.ALWAYS, 0x80, 255); gl.stencilOp(gl.KEEP, gl.REPLACE, gl.KEEP); go();
          gl.colorMask(true, true, true, true); continue;
        }
        shadowMask = false; setPoly(0); gl.depthMask(false); gl.depthFunc(df); gl.colorMask(false, false, false, false);
        gl.stencilMask(0x80); gl.stencilFunc(gl.EQUAL, 0x80 | pid, 0xBF); gl.stencilOp(gl.KEEP, gl.KEEP, gl.ZERO); go();
        gl.colorMask(true, true, true, true); gl.enable(gl.BLEND); gl.stencilFunc(gl.EQUAL, 0x80, 0x80); go();
        gl.disable(gl.BLEND); continue;
      }
      shadowMask = false; gl.depthFunc(df);
      if (!trans || (al === 31 && tk === 2)) {
        setMrt(true); gl.disable(gl.BLEND); gl.depthMask(true); gl.stencilMask(255); gl.stencilFunc(gl.ALWAYS, pid, 255); gl.stencilOp(gl.KEEP, gl.KEEP, gl.REPLACE);
        setPoly(trans ? 1 : 0);
        if (wire) for (let k = 0; k < n; k += 3) gl.drawElements(gl.LINE_LOOP, 3, gl.UNSIGNED_SHORT, first + k * 2); else go();
        if (!trans) continue;
      }
      setMrt(false); gl.enable(gl.BLEND); gl.depthMask(!!(at & 0x800)); gl.stencilMask(0x7F); gl.stencilFunc(gl.NOTEQUAL, 0x40 | pid, 0x7F); gl.stencilOp(gl.KEEP, gl.KEEP, gl.REPLACE);
      setPoly(2); go();
    }
    gl.bindSampler(0, null); setMrt(true); gl.disable(gl.BLEND); gl.disable(gl.STENCIL_TEST); gl.disable(gl.DEPTH_TEST); gl.stencilMask(255); gl.depthMask(true);
    this.cur3 = this.col;
    if (cnt & 0xA0) {
      const Q = this.pp.u; gl.useProgram(this.pp.p); gl.bindVertexArray(this.vao0); gl.bindFramebuffer(gl.FRAMEBUFFER, this.fb2); gl.viewport(0, 0, W, H);
      [this.col, this.att, this.dep].forEach((t, i) => { gl.activeTexture(gl.TEXTURE0 + i); gl.bindTexture(gl.TEXTURE_2D, t); });
      gl.uniform1i(Q.c, 0); gl.uniform1i(Q.at, 1); gl.uniform1i(Q.dp, 2); gl.uniform4f(Q.r, -1, -1, 2, 2); gl.uniform1i(Q.sc, Math.max(1, S >> 1)); gl.uniform2f(Q.clr, cid, cdep);
      const E = new Uint16Array(m.geo, 16, 8), ed = new Float32Array(24); for (let i = 0; i < 8; i++) ed.set(rgb(E[i]), i * 3); gl.uniform3fv(Q.edge, ed);
      const fc = G[14]; gl.uniform4f(Q.fog, ...rgb(fc), ((fc >> 16) & 31) / 31); gl.uniform4f(Q.fp, G[15] & 0x7FFF, Math.max(1, 0x400 >> ((cnt >> 8) & 15)), 0, 0);
      const ft = new Float32Array(32), F = new Uint8Array(m.geo, 64, 32); for (let i = 0; i < 32; i++) ft[i] = (F[i] & 127) / 127; gl.uniform1fv(Q.ft, ft);
      gl.uniform2i(Q.flags, (cnt >> 5) & 1, (cnt & 0x80) ? ((cnt & 0x40) ? 2 : 1) : 0);
      gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4); this.cur3 = this.post; gl.activeTexture(gl.TEXTURE0);
    }
  }
  present(rects, rot = 0) {   // rects: 上画面・下画面の位置 (実ピクセル, 左上原点)
    const gl = this.gl, W = this.cv.width, H = this.cv.height;
    gl.bindFramebuffer(gl.FRAMEBUFFER, null); gl.viewport(0, 0, W, H); gl.clearColor(0, 0, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT);
    if (!this.ready) return;
    rects.forEach((r, i) => this.compose((i === 0) === !!this.swap ? 0 : 1, r.x / W * 2 - 1, 1 - (r.y + r.h) / H * 2, r.w / W * 2, r.h / H * 2, rot ? r.h : r.w, 0, rot));
  }
}
