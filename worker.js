// エミュレーター本体を動かす Worker
'use strict';
let ex, mem, id = '', saveQuiet = -1, pool2d = [], poolGeo = [], loaded = false, capRecent = 0;

function grow(bytes) {
  const need = bytes - ex.memory.buffer.byteLength;
  if (need > 0) ex.memory.grow(Math.ceil(need / 65536));
  mem = ex.memory.buffer;
}
function setClock() {
  const d = new Date(), bcd = (n) => ((n / 10 | 0) << 4) | (n % 10);
  new Uint8Array(mem, ex.rtcPtr(), 7).set([bcd(d.getFullYear() % 100), bcd(d.getMonth() + 1), bcd(d.getDate()), d.getDay(), bcd(d.getHours()) | (d.getHours() >= 12 ? 0x40 : 0), bcd(d.getMinutes()), bcd(d.getSeconds())]);
}
function postSave() {
  saveQuiet = -1;
  const b = mem.slice(ex.savePtr(), ex.savePtr() + ex.saveBytes());
  postMessage({ t: 'save', id, buf: b }, [b]);
}
function sendFrame() {
  const I = new Uint32Array(mem, ex.getInfo(), 24), xfer = [];
  const m = { t: 'frame', swap: I[3], has3d: I[4], dead: I[18], cap: I[19], shown: [I[20], I[21]], tex: null };
  // 2D: エンジンA 2面 + エンジンB 2面 + 行パラメータ
  const f2 = pool2d.pop() || new ArrayBuffer(256 * 192 * 16 + 192 * 16), u2 = new Uint8Array(f2);
  u2.set(new Uint8Array(mem, I[0], 256 * 192 * 8), 0);
  u2.set(new Uint8Array(mem, I[1], 256 * 192 * 8), 256 * 192 * 8);
  u2.set(new Uint8Array(mem, I[2], 192 * 16), 256 * 192 * 16);
  m.f2 = f2; xfer.push(f2);
  if (m.has3d) {
    const vb = I[7] * 24, ib = (I[9] * 2 + 3) & ~3, bb = I[11] * 32, need = vb + ib + bb + 256;
    let g = poolGeo.pop(); if (!g || g.byteLength < need) g = new ArrayBuffer(Math.max(need * 1.3 & ~3, 65536));
    const ug = new Uint8Array(g);
    ug.set(new Uint8Array(mem, I[12], 256), 0);
    ug.set(new Uint8Array(mem, I[10], bb), 256);
    ug.set(new Uint8Array(mem, I[6], vb), 256 + bb);
    ug.set(new Uint8Array(mem, I[8], I[9] * 2), 256 + bb + vb);
    m.geo = g; m.nv = I[7]; m.ni = I[9]; m.nb = I[11]; xfer.push(g);
  }
  if (I[14]) {
    const list = new Uint32Array(mem, I[13], I[14] * 5).slice(), last = list.length - 5;
    const buf = mem.slice(I[15], I[15] + list[last + 3] + list[last + 1] * list[last + 2] * 4);
    m.tex = { list, buf }; xfer.push(buf);
  }
  return [m, xfer];
}
onmessage = async (e) => {
  const d = e.data;
  if (d.t === 'init') {
    const r = await WebAssembly.instantiate(d.wasm, {});
    ex = r.instance.exports; mem = ex.memory.buffer; postMessage({ t: 'ready' });
  } else if (d.t === 'rom') {
    if (loaded && saveQuiet >= 0) postSave();
    id = d.id; capRecent = 0;
    const base = ex.heapBase(), rom = new Uint8Array(d.rom);
    grow(base + rom.length + 65536);
    new Uint8Array(mem).set(rom, base); ex.setRom(base, rom.length);
    const s = new Uint8Array(mem, ex.savePtr(), ex.saveBytes()); s.fill(255);
    if (d.save) s.set(new Uint8Array(d.save).subarray(0, s.length));
    setClock(); ex.reset(); ex.saveTaken(); loaded = true; saveQuiet = -1;
    postMessage({ t: 'started' });
  } else if (d.t === 'reset') { if (saveQuiet >= 0) postSave(); setClock(); ex.reset(); }
  else if (d.t === 'forget') ex.forgetTextures();
  else if (d.t === 'flush') { if (loaded && saveQuiet >= 0) postSave(); }
  else if (d.t === 'back') { if (d.f2) pool2d.push(d.f2); if (d.geo) poolGeo.push(d.geo); }
  else if (d.t === 'run') {
    if (d.f2) pool2d.push(d.f2); if (d.geo) poolGeo.push(d.geo);
    if (!loaded) return;
    const t0 = performance.now();
    for (let i = 0; i < d.n; i++) {
      ex.input(d.keys, d.inp[i * 3], d.inp[i * 3 + 1], d.inp[i * 3 + 2]);
      const lastOne = i === d.n - 1;
      ex.frame(lastOne || capRecent > 0 ? 0 : 1);
      const cap = new Uint32Array(mem, ex.getInfo(), 24)[19]; if (cap) capRecent = 8; else if (capRecent) capRecent--;
      if (cap && !lastOne) { const [m, x] = sendFrame(); m.part = 1; postMessage(m, x); }   // 写しは飛ばさず送る
      if (ex.saveTaken()) saveQuiet = 0; else if (saveQuiet >= 0 && ++saveQuiet > 20) postSave();
    }
    const I = new Uint32Array(mem, ex.getInfo(), 24), n = I[17];
    const pcm = n ? mem.slice(I[16], I[16] + n * 4) : null;
    ex.audioClear();
    const [m, x] = sendFrame(); if (pcm) { m.pcm = pcm; x.push(pcm); } m.ms = performance.now() - t0; m.n = d.n;
    postMessage(m, x);
  }
};
