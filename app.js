// 画面・操作・保存・進行の管理
'use strict';
const $ = (id) => document.getElementById(id);
const K = { A: 1, B: 2, SEL: 4, STA: 8, R: 16, L: 32, U: 64, D: 128, SR: 256, SL: 512, X: 1024, Y: 2048 };   // 十字: 右16 左32 上64 下128
const FPS = 59.8261;
const conf = Object.assign({ speed: 1, layout: 'side', layoutP: 'stack', sound: 1 }, JSON.parse(localStorage.getItem('kartds2') || '{}'));
const saveConf = () => { try { localStorage.setItem('kartds2', JSON.stringify(conf)); } catch (e) {} };

// ---------------------------------------------------------------- 端末内の保存 (IndexedDB)
const db = new Promise((ok) => {
  try { const r = indexedDB.open('kartds', 1); r.onupgradeneeded = () => r.result.createObjectStore('kv'); r.onsuccess = () => ok(r.result); r.onerror = () => ok(null); } catch (e) { ok(null); }
});
async function kv(mode, fn) { const d = await db; if (!d) throw new Error('保存領域が使えません'); return new Promise((ok, ng) => { const t = d.transaction('kv', mode), q = fn(t.objectStore('kv')); t.oncomplete = () => ok(q.result); t.onerror = t.onabort = () => ng(t.error); }); }
const kvGet = (k) => kv('readonly', (s) => s.get(k)).catch(() => undefined);
const kvSet = (k, v) => kv('readwrite', (s) => s.put(v, k));
const kvDel = (k) => kv('readwrite', (s) => s.delete(k));

let toastT; function toast(s) { const t = $('toast'); t.textContent = s; t.classList.add('on'); clearTimeout(toastT); toastT = setTimeout(() => t.classList.remove('on'), 1800); }
function fail(s) { $('err').textContent = s; $('start').hidden = false; }

// ---------------------------------------------------------------- 描画
const canvas = $('screen'); let rd = null;
try { rd = new Renderer(canvas); } catch (e) { fail('このブラウザではHD描画（WebGL2）が使えません。iOS 15以降のSafariで開いてください。'); console.error(e); }
canvas.addEventListener('webglcontextlost', (e) => e.preventDefault());
canvas.addEventListener('webglcontextrestored', () => { rd.setup(); worker.postMessage({ t: 'forget' }); });

// ---------------------------------------------------------------- エミュレーター本体 (Worker)
const worker = new Worker('worker.js');
let ready, readyP = new Promise((r) => { ready = r; }), code = '', running = false, busy = false, back = {}, stats = { ms: 0, runs: 0, drawn: 0, skipped: 0 };
fetch('core.wasm').then((r) => { if (!r.ok) throw 0; return r.arrayBuffer(); }).then((b) => worker.postMessage({ t: 'init', wasm: b }, [b]))
  .catch(() => fail('core.wasm を読み込めません。index.html を直接開かず、Webサーバー経由で開いてください。'));
worker.onerror = (e) => fail('エミュレーターを起動できませんでした。' + (e.message || ''));
worker.onmessage = (e) => {
  const m = e.data;
  if (m.t === 'ready') ready();
  else if (m.t === 'frame') {
    if (m.pcm) { if (ring) ring.push(m.pcm); else if (node) node.port.postMessage(m.pcm, [m.pcm]); }
    if (m.part) { rd.upload(m); worker.postMessage({ t: 'back', f2: m.f2, geo: m.geo }, [m.f2, m.geo].filter(Boolean)); return; }
    busy = false; stats.ms = m.ms; stats.runs++; stats.skipped += m.n - 1;
    rd.upload(m); back = { f2: m.f2, geo: m.geo }; dirty = true;
    if (m.dead) { running = false; fail('ゲームの動作が止まりました。リセットするか、ROMを選び直してください。'); }
  } else if (m.t === 'save') { const c = code; kvSet('save:' + c, m.buf).then(() => { toast('セーブを保存しました'); if (saveWait) saveWait(); }, () => toast('セーブを保存できませんでした')); }
};
let saveWait = null;

// ---------------------------------------------------------------- 音
let ac = null, node = null, ring = null;
async function startAudio() {
  if (ac) { if (ac.state !== 'running') ac.resume().catch(() => {}); return; }
  const AC = window.AudioContext || window.webkitAudioContext; if (!AC) return;
  try { if (navigator.audioSession) navigator.audioSession.type = 'playback'; } catch (e) {}
  ac = new AC({ latencyHint: 'interactive' }); ac.resume().catch(() => {});
  const gain = ac.createGain(); ac.g = gain; gain.gain.value = conf.sound; gain.connect(ac.destination);
  try {
    if (!ac.audioWorklet) throw 0;
    await ac.audioWorklet.addModule('audio.js');
    node = new AudioWorkletNode(ac, 'ds-audio', { outputChannelCount: [2] }); node.port.postMessage({ speed: conf.speed }); node.connect(gain);
  } catch (e) {   // https でない場所など、AudioWorklet が無いとき
    ring = new AudioRing(ac.sampleRate); ring.speed = conf.speed;
    const sp = ac.createScriptProcessor(1024, 0, 2); sp.onaudioprocess = (ev) => ring.pull(ev.outputBuffer.getChannelData(0), ev.outputBuffer.getChannelData(1)); sp.connect(gain); ac.sp = sp;
  }
}
for (const ev of ['touchend', 'pointerup', 'keydown']) addEventListener(ev, () => { if (running) startAudio(); }, { passive: true });

// ---------------------------------------------------------------- 入力
let padKeys = 0, kbKeys = 0, gpKeys = 0, touch = null, gpSeen = 0;
const zones = [], ptr = new Map();
const KEYMAP = { ArrowUp: 64, ArrowDown: 128, ArrowLeft: 32, ArrowRight: 16, KeyX: 1, KeyZ: 2, KeyS: 1024, KeyA: 2048, KeyQ: 512, KeyW: 256, Enter: 8, ShiftRight: 4, Backspace: 4 };
addEventListener('keydown', (e) => { if (e.code === 'Escape' && running) return openMenu(); if (KEYMAP[e.code] && running) { kbKeys |= KEYMAP[e.code]; e.preventDefault(); } });
addEventListener('keyup', (e) => { kbKeys &= ~(KEYMAP[e.code] || 0); });
addEventListener('blur', () => { kbKeys = 0; });

function hit(x, y, held = 0) {   // 指の位置から押しているボタンを求める。held: 直前まで押していたもの（少しズレても離さない）
  let k = 0;
  for (const z of zones) {
    const dx = x - z.x, dy = y - z.y, m = held & z.k ? 14 : 0;
    if (z.dpad) {
      const r = Math.hypot(dx, dy); if (r > z.r * (held & 0xF0 ? 1.8 : 1.35) || r < z.r * 0.1) continue;
      const a = Math.abs(dx), b = Math.abs(dy);
      if (a > b * 0.42) k |= dx > 0 ? 16 : 32; if (b > a * 0.42) k |= dy > 0 ? 128 : 64;
    } else if (z.w) { if (Math.abs(dx) < z.w + m && dy > -z.h - m && dy < (z.down || z.h) + m) k |= z.k; }
    else if (Math.hypot(dx, dy) < z.r * 1.16 + m || (z.up && Math.abs(dx) < z.r * 1.2 + m && dy <= 0 && dy > -z.up - m)) k |= z.k;
  }
  return k;
}
function refreshPad() {
  let k = 0; touch = null;
  for (const p of ptr.values()) { if (p.screen) touch = p; else k |= p.k = hit(p.x, p.y, p.k); }
  if (k !== padKeys) {
    padKeys = k;
    for (const z of zones) if (z.dpad) z.el.querySelectorAll('.ar').forEach((a) => a.classList.toggle('on', !!(k & a.dataset.k))); else z.el.classList.toggle('on', !!(k & z.k));
  }
}
let rects = [{ x: 0, y: 0, w: 4, h: 3 }, { x: 0, y: 0, w: 4, h: 3 }], cvPos = { x: 0, y: 0 };
function toScreen(p, x, y) { const r = rects[1]; p.sx = Math.max(0, Math.min(255, (x - r.x) / r.w * 256 | 0)); p.sy = Math.max(0, Math.min(191, (y - r.y) / r.h * 192 | 0)); }
const stage = $('stage');
stage.addEventListener('pointerdown', (e) => {
  if (e.target.closest('#bar')) return;
  e.preventDefault(); const x = e.clientX, y = e.clientY, r = rects[1], p = { x, y };
  if ((padOff || !hit(x, y)) && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) { p.screen = true; toScreen(p, x, y); }
  if (e.pointerType !== 'mouse' && gpSeen) { gpSeen = 0; layout(); }
  ptr.set(e.pointerId, p); refreshPad();
});
stage.addEventListener('pointermove', (e) => { const p = ptr.get(e.pointerId); if (!p) return; p.x = e.clientX; p.y = e.clientY; if (p.screen) toScreen(p, p.x, p.y); refreshPad(); });
for (const ev of ['pointerup', 'pointercancel', 'lostpointercapture']) stage.addEventListener(ev, (e) => { if (ptr.delete(e.pointerId)) refreshPad(); });
for (const ev of ['touchstart', 'touchmove', 'touchend', 'gesturestart', 'contextmenu', 'dblclick']) stage.addEventListener(ev, (e) => { if (!e.target.closest('#bar')) e.preventDefault(); }, { passive: false });

const GP = [K.B, K.A, K.Y, K.X, K.SL, K.SR, K.SL, K.SR, K.SEL, K.STA, 0, 0, 64, 128, 32, 16];
function pollPad() {
  gpKeys = 0;
  for (const g of navigator.getGamepads ? navigator.getGamepads() : []) {
    if (!g || !g.connected) continue;
    g.buttons.forEach((b, i) => { if (b.pressed || b.value > 0.4) gpKeys |= GP[i] || 0; });
    const [ax = 0, ay = 0] = g.axes; if (ax < -0.4) gpKeys |= 32; if (ax > 0.4) gpKeys |= 16; if (ay < -0.5) gpKeys |= 64; if (ay > 0.5) gpKeys |= 128;
  }
  if (gpKeys && !gpSeen) { gpSeen = 1; layout(); }
}
addEventListener('gamepaddisconnected', () => { gpSeen = 0; layout(); });

// ---------------------------------------------------------------- 画面の配置
let padOff = false, dirty = true;
const probe = document.createElement('div'); probe.style.cssText = 'position:fixed;visibility:hidden;padding:env(safe-area-inset-top) env(safe-area-inset-right) env(safe-area-inset-bottom) env(safe-area-inset-left)'; document.body.appendChild(probe);
function layout() {
  const W = innerWidth, H = innerHeight, cs = getComputedStyle(probe), st = parseFloat(cs.paddingTop) || 0, sr = parseFloat(cs.paddingRight) || 0, sb = parseFloat(cs.paddingBottom) || 0, sl = parseFloat(cs.paddingLeft) || 0;
  const coarse = matchMedia('(pointer: coarse)').matches; padOff = !!gpSeen || !coarse;
  const port = H > W, side = conf[port ? 'layoutP' : 'layout'] === 'side'; stage.style.background = port ? '' : '#000'; zones.length = 0;
  const bar = $('bar'), kerb = $('kerb'), pad = $('pad'); pad.className = padOff ? 'off' : port ? '' : 'over';
  const fit = (x, y, w, h) => { const s = Math.min(w / 4, h / 3), ww = Math.floor(s * 4), hh = Math.floor(s * 3); return { x: Math.round(x + (w - ww) / 2), y: Math.round(y + (h - hh) / 2), w: ww, h: hh }; };
  let a, b;
  const put = (id, x, y, w, h, k, o) => { const el = $(id); el.style.cssText = `left:${x - w / 2}px;top:${y - h / 2}px;width:${w}px;height:${h}px`; zones.push(Object.assign({ el, x, y, k, r: w / 2 }, o)); };
  if (port) {
    const top = st + 44, ch = padOff ? 0 : Math.min(300, Math.max(214, H * 0.31)), bot = H - sb - ch - (padOff ? 0 : 8);
    if (side) {
      const wa = Math.floor(W * 0.62); a = fit(0, top, wa, bot - top); a.y = Math.round(top + Math.max(0, (bot - top - a.h) * 0.4)); a.x = 0;
      b = { x: a.w + 3, w: W - a.w - 3 }; b.h = Math.floor(b.w * 0.75); b.y = a.y + ((a.h - b.h) >> 1);
    } else {
      const ha = Math.min(W * 0.75, (bot - top) * (padOff ? 0.5 : 0.64)); a = fit(0, top, W, ha); a.y = top;
      const shw = padOff ? 0 : 66; b = fit(shw, a.y + a.h + 4, W - shw * 2, bot - a.y - a.h - 4); b.y = a.y + a.h + 4;
    }
    bar.style.cssText = `right:${sr + 8}px;top:${st + 4}px`;
    const by = Math.max(a.y + a.h, b.y + b.h), cy0 = by + 14;
    kerb.style.cssText = padOff ? 'display:none' : `left:0;right:0;top:${by + 5}px`;
    if (!padOff) {
      const area = H - sb - cy0, shY = side ? cy0 + 24 : b.y + b.h - 34, sy = H - sb - 18, m = side ? 62 : 6, h2 = area - m - 34, R = Math.min(h2 / 2, W * 0.215, 92), cy = cy0 + m + h2 / 2;
      put('bL', side ? 66 : 33, shY, side ? 116 : 60, side ? 42 : 66, K.SL, { w: side ? 66 : 36, h: side ? 26 : 40 });
      put('bR', W - (side ? 66 : 33), shY, side ? 116 : 60, side ? 42 : 66, K.SR, { w: side ? 66 : 36, h: side ? 26 : 40 });
      put('dpad', R + 12, cy, R * 2, R * 2, 0, { dpad: 1 });
      const f = R * 0.92, cx = W - R - 12, d = R * 0.64;
      put('bA', cx + d, cy + R * 0.12, f, f, K.A); put('bB', cx - R * 0.08, cy + d * 0.98, f * 0.86, f * 0.86, K.B); put('bX', cx, cy - d, f * 0.74, f * 0.74, K.X); put('bY', cx - d, cy - R * 0.08, f * 0.74, f * 0.74, K.Y);
      put('bSel', W / 2 - 42, sy, 74, 28, K.SEL, { w: 40, h: 20 }); put('bSta', W / 2 + 42, sy, 74, 28, K.STA, { w: 40, h: 20 });
    }
  } else {
    // 横持ち: 左に上画面を特大で置き、右の隙間に下画面（マップ）を小さく入れる。ボタンは半透明で重ねる
    const h = H - st, aw = W - sl - sr;
    if (side) {
      // 切り欠き（Dynamic Island など）のない側は、角の丸みを避ける分だけ空けて端まで使う
      const ang = screen.orientation && screen.orientation.type ? screen.orientation.angle : window.orientation;
      const notch = Math.max(sl, sr) > 20, L = notch && (ang === 270 || ang === -90) ? Math.min(sl, 30) : sl, R0 = notch && ang === 90 ? Math.min(sr, 12) : sr;
      const uw = W - L - R0, wa = Math.min(h / 0.75, uw * 0.7);
      a = { x: Math.round(L), w: Math.floor(wa), h: Math.floor(wa * 0.75) }; a.y = Math.round(st + (h - a.h) / 2);
      const bx = a.x + a.w + 6, by = Math.max(st, notch ? 8 : 0), wb = Math.floor(Math.min(W - R0 - bx, (H - sb - by) / 0.75));
      b = { x: Math.round(W - R0 - wb), y: by, w: wb, h: Math.floor(wb * 0.75) };
    } else {
      const ha = Math.floor((h - 3) * 0.64); a = fit(sl, st, aw, ha); b = fit(sl, st, aw, h - 3 - ha); a.y = st; b.y = a.y + a.h + 3;
    }
    kerb.style.cssText = 'display:none';
    bar.style.cssText = `right:${sr + 8}px;bottom:${sb + 8}px`;
    if (!padOff) {
      const z = Math.max(0.8, Math.min(1.25, H / 375)), R = 76 * z, lx = Math.max(sl * 0.55, 6) + R + 4, ly = H - Math.max(sb * 0.5, 6) - R - 2;
      put('dpad', lx, ly, R * 2, R * 2, 0, { dpad: 1 });
      put('bL', lx, ly - R - 38 * z, 124 * z, 52 * z, K.SL, { w: 68 * z, h: 32 * z });
      const ax = W - Math.max(sr * 0.55, 6) - 56 * z, ay = H - Math.max(sb * 0.5, 6) - 54 * z;
      put('bA', ax, ay, 100 * z, 100 * z, K.A, { up: 80 * z });
      put('bR', ax - 2, ay - 84 * z, 112 * z, 58 * z, K.SR, { w: 62 * z, h: 37 * z, down: 48 * z });   // A と R の境目あたりは広めに同時押しになる
      put('bB', ax - 98 * z, ay + 12 * z, 74 * z, 74 * z, K.B);
      put('bX', ax - 90 * z, ay - 66 * z, 48 * z, 48 * z, K.X); put('bY', ax - 146 * z, ay - 44 * z, 48 * z, 48 * z, K.Y);
      // 小さいボタンは画面表示に被らないよう、右の隙間にまとめる
      const cx = side ? Math.min(a.x + a.w + 44, ax - 177 * z) : ax - 177 * z, low = side && b.y + b.h + 24 > H - sb - 104, top = low ? H - sb - 26 : side ? b.y + b.h + 24 : st + 28;
      put('bSel', cx, H - sb - 66, 72, 30, K.SEL, { w: 40, h: 17 }); put('bSta', cx, H - sb - 26, 72, 30, K.STA, { w: 40, h: 20 });
      bar.style.cssText = `left:${(low ? a.x + a.w - 34 : side ? a.x + a.w + 28 : W - Math.max(sr, 6) - 30) - 22}px;top:${top - 16}px`;
    }
  }
  rects = [a, b];
  // canvas は 2 画面を囲む範囲だけにする
  const X0 = Math.min(a.x, b.x), Y0 = Math.min(a.y, b.y), X1 = Math.max(a.x + a.w, b.x + b.w), Y1 = Math.max(a.y + a.h, b.y + b.h), dpr = Math.min(devicePixelRatio || 1, 3);
  cvPos = { x: X0, y: Y0, dpr }; canvas.style.cssText = `left:${X0}px;top:${Y0}px;width:${X1 - X0}px;height:${Y1 - Y0}px;background:${port && !side ? 'transparent' : '#000'}`;
  canvas.width = Math.round((X1 - X0) * dpr); canvas.height = Math.round((Y1 - Y0) * dpr);
  for (const [s, v] of [['segSpeed', conf.speed], ['segLayout', side ? 'side' : 'stack'], ['segSound', conf.sound]]) $(s).querySelectorAll('button').forEach((q) => q.classList.toggle('on', q.dataset.v === String(v)));
  dirty = true;
}
let turned = false; const hint = () => { if (running && !turned && innerHeight > innerWidth && matchMedia('(pointer: coarse)').matches) { turned = true; toast('横向きにすると大きな画面で遊べます'); } };
addEventListener('resize', layout); addEventListener('orientationchange', () => setTimeout(layout, 300)); layout();

// ---------------------------------------------------------------- 進行（画面更新に合わせて 1 コマずつ動かす）
let last = 0, acc = 0, per = 16.67;
function tick(t) {
  requestAnimationFrame(tick);
  const dt = Math.min(200, t - last); last = t;
  if (running) {
    pollPad();
    if (dt > 4 && dt < 50) per += (dt - per) * 0.05;
    const want = FPS * conf.speed / 1000;
    let step = dt * want;
    const base = per * want, r = Math.round(base);         // 60Hz 画面ではちょうど 1 コマずつにして揺れをなくす
    if (r >= 1 && Math.abs(base - r) < 0.03) step = Math.round(dt / per) * r;
    acc = Math.min(acc + step, 4);
    if (!busy && acc >= 0.999) {
      const n = Math.min(3, Math.floor(acc + 0.001)); acc -= n;
      const keys = padKeys | kbKeys | gpKeys, x = []; if (back.f2) x.push(back.f2); if (back.geo) x.push(back.geo);
      worker.postMessage({ t: 'run', n, keys, touch: touch ? 1 : 0, x: touch ? touch.sx : 0, y: touch ? touch.sy : 0, f2: back.f2, geo: back.geo }, x); back = {}; busy = true;
    }
  }
  if (dirty && rd) {
    dirty = false; stats.drawn++;
    const d = cvPos.dpr; rd.present(rects.map((r) => ({ x: Math.round((r.x - cvPos.x) * d), y: Math.round((r.y - cvPos.y) * d), w: Math.round(r.w * d), h: Math.round(r.h * d) })));
  }
}
requestAnimationFrame(tick);

// ---------------------------------------------------------------- ROM の読み込み
async function boot(buf, remember) {
  $('err').textContent = '';
  const h = new Uint8Array(buf, 0, Math.min(buf.byteLength, 0x200)), id = String.fromCharCode(...h.subarray(12, 16));
  if (h[0] === 0x50 && h[1] === 0x4B) return fail('ZIPのままでは読み込めません。展開して、中の .nds ファイルを選んでください。');
  if (!/^AMC/.test(id) || buf.byteLength < 0x200000) return fail('マリオカートDSのROMではないようです。.nds ファイルを確認してください。');
  await readyP; if (!rd) return;
  code = id;
  const sav = await kvGet('save:' + id);
  if (remember) { try { await kvSet('rom', buf); $('btnResume').hidden = false; } catch (e) { console.warn(e); setTimeout(toast, 2500, 'ROMを端末に残せませんでした。次回も選び直してください'); } if (navigator.storage && navigator.storage.persist) navigator.storage.persist().catch(() => {}); }
  worker.postMessage({ t: 'rom', rom: buf, save: sav }, [buf]);
  $('start').hidden = true; $('menu').hidden = true; acc = 0; running = true; layout(); hint();
}
async function pickFile(f) { if (!f) return; $('lead').textContent = '読み込んでいます…'; try { await boot(await f.arrayBuffer(), true); } catch (e) { fail('ファイルを読み込めませんでした。' + (e.message || '')); } $('lead').textContent = LEAD; }
const LEAD = $('lead').textContent;
$('btnPick').onclick = () => { running && startAudio(); $('file').value = ''; $('file').click(); };
$('file').onchange = (e) => { startAudio(); pickFile(e.target.files[0]); };
$('btnResume').onclick = async () => { startAudio(); const r = await kvGet('rom'); if (r) boot(r, false); else { $('btnResume').hidden = true; fail('端末に残したROMが見つかりません。もう一度ファイルを選んでください。'); } };
// 一度読み込んだROMがあれば、開いただけで電源オンから始める。無いときだけ選択画面を出す
(async () => {
  const slow = setTimeout(() => { if (!running) $('start').hidden = false; }, 6000);
  const r = await kvGet('rom'); if (r) $('btnResume').hidden = false;
  if (r && !code) {
    try { await boot(r, false); if (running && conf.sound) toast('画面に触ると音が出ます'); } catch (e) { fail('起動できませんでした。もう一度試してください。'); }
  } else if (!code) $('start').hidden = false;
  clearTimeout(slow);
})();
addEventListener('dragover', (e) => { e.preventDefault(); document.body.classList.add('drag'); });
addEventListener('dragleave', (e) => { if (!e.relatedTarget) document.body.classList.remove('drag'); });
addEventListener('drop', (e) => { e.preventDefault(); document.body.classList.remove('drag'); pickFile(e.dataTransfer.files[0]); });

// ---------------------------------------------------------------- メニュー
function openMenu() { if (!running) return; running = false; ptr.clear(); refreshPad(); kbKeys = 0; worker.postMessage({ t: 'flush' }); if (ac) ac.suspend().catch(() => {}); $('note').textContent = 'セーブはゲーム内で保存すると、この端末に自動で残ります。'; $('menu').hidden = false; $('mResume').focus({ preventScroll: true }); disarm(); }
function closeMenu() { $('menu').hidden = true; if (code) { running = true; acc = 0; startAudio(); } }
$('btnMenu').onclick = openMenu; $('mResume').onclick = closeMenu;
const seg = (id, fn) => $(id).addEventListener('click', (e) => { const v = e.target.dataset.v; if (v) { fn(v); saveConf(); layout(); } });
seg('segSpeed', (v) => { conf.speed = +v; if (node) node.port.postMessage({ speed: +v }); if (ring) ring.speed = +v; });
seg('segLayout', (v) => { conf[innerHeight > innerWidth ? 'layoutP' : 'layout'] = v; }); seg('segSound', (v) => { conf.sound = +v; if (ac) ac.g.gain.value = +v; });
let armed = null; function disarm() { if (armed) { armed.el.textContent = armed.txt; armed.el.classList.remove('warn'); armed = null; } }
function confirmBtn(id, msg, fn) { const el = $(id), txt = el.textContent; el.onclick = () => { if (armed && armed.el === el) { disarm(); fn(); } else { disarm(); armed = { el, txt }; el.textContent = msg; el.classList.add('warn'); } }; }
confirmBtn('mReset', 'もう一度押すとリセットします', () => { worker.postMessage({ t: 'reset' }); closeMenu(); });
confirmBtn('mForget', 'もう一度押すとROMを消します（セーブは残ります）', () => kvDel('rom').then(() => { $('btnResume').hidden = true; toast('ROMを消しました'); }, () => {}));
$('mRom').onclick = () => { $('file').value = ''; $('file').click(); };
$('mExport').onclick = async () => {
  worker.postMessage({ t: 'flush' }); const s = await kvGet('save:' + code); if (!s) return toast('まだセーブがありません');
  const f = new File([s], 'mariokartds.sav', { type: 'application/octet-stream' });
  if (navigator.canShare && navigator.canShare({ files: [f] }) && matchMedia('(pointer: coarse)').matches) { try { await navigator.share({ files: [f] }); } catch (e) {} return; }
  const a = document.createElement('a'); a.href = URL.createObjectURL(f); a.download = f.name; a.click(); setTimeout(() => URL.revokeObjectURL(a.href), 5000);
};
$('mImport').onclick = () => { $('fileSav').value = ''; $('fileSav').click(); };
$('fileSav').onchange = async (e) => {
  const f = e.target.files[0]; if (!f) return; const b = await f.arrayBuffer();
  if (b.byteLength < 0x2000 || b.byteLength > 0x100400) return toast('セーブファイルではないようです');
  const s = new Uint8Array(0x40000).fill(255); s.set(new Uint8Array(b).subarray(0, 0x40000)); await kvSet('save:' + code, s.buffer);
  const r = await kvGet('rom'); if (r) { await boot(r, false); startAudio(); toast('セーブを読み込みました'); } else { fail('セーブを読み込みました。ROMを選び直してください。'); $('menu').hidden = true; }
};
document.addEventListener('visibilitychange', () => { if (document.hidden && running) openMenu(); });
addEventListener('pagehide', () => worker.postMessage({ t: 'flush' }));
