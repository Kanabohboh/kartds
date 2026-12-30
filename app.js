// 画面・操作・保存・進行の管理
'use strict';
const $ = (id) => document.getElementById(id);
const K = { A: 1, B: 2, SEL: 4, STA: 8, R: 16, L: 32, U: 64, D: 128, SR: 256, SL: 512, X: 1024, Y: 2048 };   // 十字: 右16 左32 上64 下128
const FPS = 59.8261;
const GAMES = { kart: { key: 'rom', sav: 'mariokartds.sav', buf: 2400 }, rhythm: { key: 'rom:rhythm', sav: 'rhythm-gold.sav', buf: 1150 } };   // buf: 音をためる量。リズ天は遅れを減らすため少なめ
let game = null;
const conf = Object.assign({ speed: 1, layout: 'side', layoutP: 'stack', sound: 1, hand: 'R' }, JSON.parse(localStorage.getItem('kartds2') || '{}'));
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
    if (m.dead) { running = false; fail('ゲームの動作が止まりました。リセットするか、選び直してください。'); shelf(); }
  } else if (m.t === 'save') { kvSet('save:' + m.id, m.buf).then(() => { toast('セーブを保存しました'); if (saveWait) saveWait(); }, () => toast('セーブを保存できませんでした')); }
};
let saveWait = null;

// ---------------------------------------------------------------- 音
let ac = null, node = null, ring = null;
const speed = () => (game === 'rhythm' ? 1 : conf.speed);
function audioMode() { const target = GAMES[game || 'kart'].buf; if (node) { node.port.postMessage({ speed: speed() }); node.port.postMessage({ target }); } if (ring) { ring.speed = speed(); ring.setTarget(target); } }
async function startAudio() {
  if (ac) { if (ac.state !== 'running') ac.resume().catch(() => {}); return; }
  const AC = window.AudioContext || window.webkitAudioContext; if (!AC) return;
  try { if (navigator.audioSession) navigator.audioSession.type = 'playback'; } catch (e) {}
  ac = new AC({ latencyHint: 'interactive' }); ac.resume().catch(() => {});
  const gain = ac.createGain(); ac.g = gain; gain.gain.value = conf.sound; gain.connect(ac.destination);
  try {
    if (!ac.audioWorklet) throw 0;
    await ac.audioWorklet.addModule('audio.js');
    node = new AudioWorkletNode(ac, 'ds-audio', { outputChannelCount: [2] }); node.connect(gain); audioMode();
  } catch (e) {   // https でない場所など、AudioWorklet が無いとき
    ring = new AudioRing(ac.sampleRate); audioMode();
    const sp = ac.createScriptProcessor(1024, 0, 2); sp.onaudioprocess = (ev) => ring.pull(ev.outputBuffer.getChannelData(0), ev.outputBuffer.getChannelData(1)); sp.connect(gain); ac.sp = sp;
  }
}
for (const ev of ['touchend', 'pointerup', 'keydown']) addEventListener(ev, () => { if (running) startAudio(); }, { passive: true });

// ---------------------------------------------------------------- 入力
let padKeys = 0, kbKeys = 0, gpKeys = 0, gpSeen = 0;
const zones = [], ptr = new Map();
const KEYMAP = { ArrowUp: 64, ArrowDown: 128, ArrowLeft: 32, ArrowRight: 16, KeyX: 1, KeyZ: 2, KeyS: 1024, KeyA: 2048, KeyQ: 512, KeyW: 256, Enter: 8, ShiftRight: 4, Backspace: 4 };
addEventListener('keydown', (e) => { if (e.code === 'Escape' && running) return openMenu(); if (game === 'rhythm' && running && (RKEY[e.code] !== undefined)) { e.preventDefault(); if (!e.repeat) keyTouch(e.code, 1); return; } if (KEYMAP[e.code] && running) { kbKeys |= KEYMAP[e.code]; e.preventDefault(); } });
addEventListener('keyup', (e) => { if (RKEY[e.code] !== undefined) keyTouch(e.code, 0); kbKeys &= ~(KEYMAP[e.code] || 0); });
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
  let k = 0;
  for (const p of ptr.values()) { if (!p.screen) k |= p.k = hit(p.x, p.y, p.k); }
  if (k !== padKeys) {
    padKeys = k;
    for (const z of zones) if (z.dpad) z.el.querySelectorAll('.ar').forEach((a) => a.classList.toggle('on', !!(k & a.dataset.k))); else z.el.classList.toggle('on', !!(k & z.k));
  }
}
let rects = [{ x: 0, y: 0, w: 4, h: 3 }, { x: 0, y: 0, w: 4, h: 3 }], cvPos = { x: 0, y: 0 };
const clampX = (v) => Math.max(0, Math.min(255, v)), clampY = (v) => Math.max(0, Math.min(191, v));
function toScreen(x, y) {   // 指の位置 → DS のタッチ座標（リズ天は画面を 90 度回している）
  const r = rects[1], u = (x - r.x) / r.w, v = (y - r.y) / r.h;
  if (game !== 'rhythm') return [clampX(u * 256), clampY(v * 192)];
  return conf.hand === 'L' ? [clampX(v * 256), clampY((1 - u) * 192)] : [clampX((1 - v) * 256), clampY(u * 192)];
}
// ---- タッチを 1 コマずつゲームへ渡す。コマの間に終わった短いタップや、素早いはじきも取りこぼさない
let tq = [], owner = null; const tc = { on: 0, x: 0, y: 0, frames: 0, step: 0, moved: 0 };
function touchReset() { tq = []; owner = null; tc.on = 0; }
function touchDown(id, x, y) { if (owner !== null) tq.push({ k: 'up' }); owner = id; tq.push({ k: 'down', x, y }); }
function touchMove(id, x, y) { if (id === owner) tq.push({ k: 'move', x, y }); }
function touchUp(id, flick) { if (id !== owner) return; owner = null; tq.push({ k: 'up', flick }); }
function touchStep() {
  const e = tq[0], put = (x, y) => { x = clampX(Math.round(x)); y = clampY(Math.round(y)); tc.step = Math.hypot(x - tc.x, y - tc.y); tc.x = x; tc.y = y; tc.frames++; if (tc.step > 4) tc.moved++; };
  if (!e) { tc.frames++; tc.step = 0; return; }
  if (e.k === 'down') { tq.shift(); tc.on = 1; put(e.x, e.y); tc.frames = 1; tc.step = tc.moved = 0; return; }
  if (e.k === 'move') { let m; while (tq.length && tq[0].k === 'move') m = tq.shift();
    if (!tc.moved && tq.length && tq[0].flick) { tq.unshift(m); put((tc.x + m.x) / 2, (tc.y + m.y) / 2); return; }   // 一瞬のはじきは 2 コマに分ける
    put(m.x, m.y); return;
  }
  // 離すとき。リズ天は「離す直前まで速く動いていること」と「3コマ以上の接触」がないと、はじきと見なさないので補う
  if (e.flick && !e.done && (tc.frames < 3 || tc.step < 15)) {
    if (tc.frames < 2) { put(tc.x, tc.y); return; }
    let [dx, dy] = e.flick; const nx = tc.x + dx * 20, ny = tc.y + dy * 20;
    if (nx < 0 || nx > 255) dx = -dx; if (ny < 0 || ny > 191) dy = -dy;
    e.done = true; put(tc.x + dx * 20, tc.y + dy * 20); return;
  }
  tq.shift(); tc.on = 0; tc.frames = 1; tc.step = 0;
}
// リズ天: 画面のどこを触ってもよい。タッチ画面の外では、触った場所を画面の中央とみなして動きだけを伝える
function rhythmDown(p, x, y, t) {
  const r = rects[1], inb = x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
  [p.vx, p.vy] = inb ? toScreen(x, y) : [128, 96]; p.log = [{ t, x, y }]; p.x0 = x; p.y0 = y; touchDown(p.id, p.vx, p.vy);
}
const turn = (dx, dy) => (conf.hand === 'L' ? [dy, -dx] : [-dy, dx]);   // 画面上の向き → DS の向き
function rhythmMove(p, x, y, t) {
  const q = p.log[p.log.length - 1], dx = x - q.x, dy = y - q.y; if (!dx && !dy) return;
  const v = Math.hypot(dx, dy) / Math.max(4, t - q.t) * 1000, g = Math.max(1, Math.min(1.8, 1 + (v - 250) / 600)) * 192 / rects[1].w, [a, b] = turn(dx, dy);
  if (p.gone) return;
  const nx = p.vx + a * g, ny = p.vy + b * g, cx = clampX(nx), cy = clampY(ny);   // 速い動きほど少し大きく伝える
  p.log.push({ t, x, y });
  if (v > 500 && (cx !== nx || cy !== ny)) {   // 勢いよく画面の外へ抜けた: 本物のペンと同じく、抜けたところで離したことにする
    if (Math.hypot(cx - p.vx, cy - p.vy) >= 15) touchMove(p.id, cx, cy);
    const d = Math.hypot(dx, dy); p.gone = true; touchUp(p.id, turn(dx / d, dy / d)); return;
  }
  p.vx = cx; p.vy = cy; if (p.log.length > 24) p.log.shift(); touchMove(p.id, p.vx, p.vy);
}
function rhythmUp(p, t) {   // 離す直前の速さから、はじいたかどうかを見る
  let best = 0, dir = null; const L = p.log, z = L[L.length - 1];
  for (let j = L.length - 1; j > 0 && t - L[j].t < 90; j--) {
    let i = j - 1; while (i > 0 && L[j].t - L[i].t < 12) i--;
    const dx = L[j].x - L[i].x, dy = L[j].y - L[i].y, d = Math.hypot(dx, dy), v = d / Math.max(8, L[j].t - L[i].t) * 1000;
    if (v > best) { best = v; dir = [dx / d, dy / d]; }
  }
  touchUp(p.id, best > 380 && Math.hypot(z.x - p.x0, z.y - p.y0) > 14 ? turn(...dir) : null);
}
const RKEY = { Space: 0, KeyX: 0, KeyZ: 1, KeyC: 1 };   // キーボード: 0=タッチ 1=離すとはじく
function keyTouch(c, on) { const id = 'k' + c; if (on) touchDown(id, 128, 96); else touchUp(id, RKEY[c] ? [1, 0] : null); }
function glow(p, on) { const f = $('flick'); f.classList.toggle('on', on); }
const stage = $('stage');
stage.addEventListener('pointerdown', (e) => {
  if (e.target.closest('#bar')) return;
  e.preventDefault(); const x = e.clientX, y = e.clientY, r = rects[1], p = { x, y, id: e.pointerId };
  if (game === 'rhythm') { if (!hit(x, y)) { p.screen = true; rhythmDown(p, x, y, e.timeStamp); glow(p, true); } }
  else if ((padOff || !hit(x, y)) && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) { p.screen = true; touchDown(p.id, ...toScreen(x, y)); }
  if (e.pointerType !== 'mouse' && gpSeen) { gpSeen = 0; layout(); }
  ptr.set(e.pointerId, p); refreshPad();
});
stage.addEventListener('pointermove', (e) => { const p = ptr.get(e.pointerId); if (!p) return; p.x = e.clientX; p.y = e.clientY; if (!p.screen) refreshPad(); else if (game === 'rhythm') rhythmMove(p, p.x, p.y, e.timeStamp); else touchMove(p.id, ...toScreen(p.x, p.y)); });
for (const ev of ['pointerup', 'pointercancel', 'lostpointercapture']) stage.addEventListener(ev, (e) => {
  const p = ptr.get(e.pointerId); if (!p) return; ptr.delete(e.pointerId);
  if (!p.screen) refreshPad(); else if (game === 'rhythm') { if (ev === 'pointerup') rhythmMove(p, e.clientX, e.clientY, e.timeStamp); rhythmUp(p, e.timeStamp); glow(p, false); } else touchUp(p.id);
});
for (const ev of ['touchstart', 'touchmove', 'touchend', 'gesturestart', 'contextmenu', 'dblclick']) stage.addEventListener(ev, (e) => { if (!e.target.closest('#bar')) e.preventDefault(); }, { passive: false });

const GP = [K.B, K.A, K.Y, K.X, K.SL, K.SR, K.SL, K.SR, K.SEL, K.STA, 0, 0, 64, 128, 32, 16];
const gpHold = {};
function pollPad() {
  gpKeys = 0;
  for (const g of navigator.getGamepads ? navigator.getGamepads() : []) {
    if (!g || !g.connected) continue;
    g.buttons.forEach((b, i) => { if (b.pressed || b.value > 0.4) gpKeys |= GP[i] || 0; });
    const [ax = 0, ay = 0] = g.axes; if (ax < -0.4) gpKeys |= 32; if (ax > 0.4) gpKeys |= 16; if (ay < -0.5) gpKeys |= 64; if (ay > 0.5) gpKeys |= 128;
  }
  if (game === 'rhythm') {   // コントローラー: A=タッチ B=離すとはじく
    for (const [c, m] of [['Space', K.A | K.SR], ['KeyC', K.B | K.SL]]) { const on = !!(gpKeys & m); if (on !== !!gpHold[c]) { gpHold[c] = on; keyTouch(c, on); } }
    gpKeys &= K.STA;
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
  const bar = $('bar'), kerb = $('kerb'), pad = $('pad'); pad.className = game === 'rhythm' ? 'rhythm' : padOff ? 'off' : port ? '' : 'over'; $('flick').hidden = game !== 'rhythm';
  const fit = (x, y, w, h) => { const s = Math.min(w / 4, h / 3), ww = Math.floor(s * 4), hh = Math.floor(s * 3); return { x: Math.round(x + (w - ww) / 2), y: Math.round(y + (h - hh) / 2), w: ww, h: hh }; };
  let a, b;
  const put = (id, x, y, w, h, k, o) => { const el = $(id); el.style.cssText = `left:${x - w / 2}px;top:${y - h / 2}px;width:${w}px;height:${h}px`; zones.push(Object.assign({ el, x, y, k, r: w / 2 }, o)); };
  if (game === 'rhythm') {   // 本のように縦に持つゲーム: 絵の画面とタッチ画面を左右に並べ、余った側を「はじきパッド」にする
    kerb.style.cssText = 'display:none'; stage.style.background = '#000'; const left = conf.hand === 'L', fl = $('flick');
    if (port) {
      const top = st + 46, av = H - sb - top - 8, hb = Math.max(190, av * 0.36), ha = Math.min(av - hb, W / 0.75), wa = Math.floor(ha * 0.75), wb = Math.floor(Math.min(av - ha, W / 0.75) * 0.75);
      a = { x: (W - wa) >> 1, y: Math.round(top), w: wa, h: Math.round(wa / 0.75) };
      b = { x: (W - wb) >> 1, y: a.y + a.h + 8, w: wb, h: Math.round(wb / 0.75) };
      fl.style.cssText = `left:0;right:0;top:${b.y - 4}px;bottom:0`; fl.className = 'under';
      bar.style.cssText = `right:${sr + 8}px;top:${st + 6}px`; put('bPause', 52, st + 22, 84, 32, K.STA, { w: 46, h: 22 });
    } else {
      const ang = screen.orientation && screen.orientation.type ? screen.orientation.angle : window.orientation, notch = Math.max(sl, sr) > 20;
      const L = notch && (ang === 270 || ang === -90) ? Math.min(sl, 30) : sl, R0 = notch && ang === 90 ? Math.min(sr, 30) : sr;   // 切り欠きのない側は詰める
      const w = Math.floor(Math.min(H * 0.75, (W - L - R0 - 6 - 96) / 2)), h = Math.round(w / 0.75), y = Math.round((H - h) / 2);
      a = { x: Math.round(left ? W - R0 - w : L), y, w, h }; b = { x: left ? a.x - 6 - w : a.x + w + 6, y, w, h };
      const x0 = left ? L : b.x + w + 6, x1 = left ? b.x - 6 : W - R0, two = x1 - x0 > 150, m = (x0 + x1) / 2;
      fl.className = ''; fl.style.cssText = `left:${x0}px;width:${x1 - x0}px;top:${two ? 56 : 98}px;bottom:${Math.max(8, sb)}px`;
      put('bPause', two ? x0 + 46 : m, 30, 84, 36, K.STA, { w: 46, h: 24 });
      bar.style.cssText = two ? `left:${x1 - 48}px;top:14px` : `left:${m - 22}px;top:56px`;
    }
  } else if (port) {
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
  for (const [s, v] of [['segSpeed', conf.speed], ['segLayout', side ? 'side' : 'stack'], ['segSound', conf.sound], ['segHand', conf.hand]]) $(s).querySelectorAll('button').forEach((q) => q.classList.toggle('on', q.dataset.v === String(v)));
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
    const want = FPS * speed() / 1000;
    let step = dt * want;
    const base = per * want, r = Math.round(base);         // 60Hz 画面ではちょうど 1 コマずつにして揺れをなくす
    if (r >= 1 && Math.abs(base - r) < 0.03) step = Math.round(dt / per) * r;
    acc = Math.min(acc + step, 4);
    if (!busy && acc >= 0.999) {
      const n = Math.min(3, Math.floor(acc + 0.001)); acc -= n;
      const keys = padKeys | kbKeys | gpKeys, x = []; if (back.f2) x.push(back.f2); if (back.geo) x.push(back.geo);
      const inp = []; for (let i = 0; i < n; i++) { touchStep(); inp.push(tc.on, tc.x, tc.y); }
      worker.postMessage({ t: 'run', n, keys, inp, f2: back.f2, geo: back.geo }, x); back = {}; busy = true;
    }
  }
  if (dirty && rd) {
    dirty = false; stats.drawn++;
    const d = cvPos.dpr; rd.present(rects.map((r) => ({ x: Math.round((r.x - cvPos.x) * d), y: Math.round((r.y - cvPos.y) * d), w: Math.round(r.w * d), h: Math.round(r.h * d) })), game === 'rhythm' ? (conf.hand === 'L' ? 2 : 1) : 0);
  }
}
requestAnimationFrame(tick);

// ---------------------------------------------------------------- ゲームの選択と ROM の読み込み
const nameOf = (id) => (/^AMC/.test(id) ? 'kart' : /^YLZ/.test(id) ? 'rhythm' : null);
async function boot(buf, remember) {
  $('err').textContent = '';
  const h = new Uint8Array(buf, 0, Math.min(buf.byteLength, 0x200)), id = String.fromCharCode(...h.subarray(12, 16)), g = nameOf(id);
  if (h[0] === 0x50 && h[1] === 0x4B) return fail('ZIPのままでは読み込めません。展開して、中の .nds ファイルを選んでください。');
  if (!g || buf.byteLength < 0x200000) return fail('遊べるのは「マリオカートDS」と「リズム天国ゴールド」です。選んだファイルを確認してください。');
  await readyP; if (!rd) return;
  if (remember) {
    const used = new DataView(buf).getUint32(0x80, true) + 0x1000;   // 空きの部分は残さない
    if (g === 'rhythm' && used > 0x1000000 && used < buf.byteLength) buf = buf.slice(0, (used + 3) & ~3);
    try { await kvSet(GAMES[g].key, buf); owned[g] = true; } catch (e) { console.warn(e); setTimeout(toast, 2500, 'ROMを端末に残せませんでした。次回も選び直してください'); }
    if (navigator.storage && navigator.storage.persist) navigator.storage.persist().catch(() => {});
  }
  const sav = await kvGet('save:' + id);
  code = id; game = g; ptr.clear(); touchReset(); refreshPad(); audioMode();
  worker.postMessage({ t: 'rom', id, rom: buf, save: sav }, [buf]);
  $('start').hidden = true; $('menu').hidden = true; acc = 0; running = true; layout(); hint();
}
const owned = { kart: false, rhythm: false }; let want = null, starting = false;
function shelf() {   // 最初の画面。読み込み済みかどうかで表示を変える
  for (const g in GAMES) { const el = $('c-' + g); el.classList.toggle('empty', !owned[g]); el.querySelector('.act').textContent = owned[g] ? 'あそぶ' : 'ROMを選ぶ'; }
  $('lead').textContent = owned.kart && owned.rhythm ? '' : 'ROMファイル（.nds）を選ぶのは、ゲームごとに最初の1回だけです。ファイルはこの端末の中だけで使い、外へは送りません。';
  $('start').hidden = false;
}
async function play(g) {
  startAudio(); $('err').textContent = '';
  if (!owned[g]) { want = g; $('file').value = ''; $('file').click(); return; }
  if (starting) return; starting = true;
  const act = $('c-' + g).querySelector('.act'); act.textContent = '起動中…';
  try { const r = await kvGet(GAMES[g].key); if (r) await boot(r, false); else { owned[g] = false; shelf(); fail('端末に残したROMが見つかりません。もう一度ファイルを選んでください。'); } }
  catch (e) { console.error(e); fail('起動できませんでした。もう一度試してください。'); }
  starting = false; if (!running) shelf();
}
for (const g in GAMES) $('c-' + g).onclick = () => play(g);
async function pickFile(f) {
  if (!f || starting) return; starting = true; const act = want && $('c-' + want).querySelector('.act'); if (act) act.textContent = '読み込み中…';
  try { await boot(await f.arrayBuffer(), true); } catch (e) { console.error(e); fail('ファイルを読み込めませんでした。' + (e.message || '')); }
  want = null; starting = false; if (!running) shelf();
}
$('file').onchange = (e) => { startAudio(); pickFile(e.target.files[0]); };
Promise.all(Object.keys(GAMES).map((g) => kv('readonly', (s) => s.count(GAMES[g].key)).then((n) => { owned[g] = !!n; }, () => {}))).then(() => { if (!running && !starting) shelf(); });
addEventListener('dragover', (e) => { e.preventDefault(); document.body.classList.add('drag'); });
addEventListener('dragleave', (e) => { if (!e.relatedTarget) document.body.classList.remove('drag'); });
addEventListener('drop', (e) => { e.preventDefault(); document.body.classList.remove('drag'); pickFile(e.dataTransfer.files[0]); });

// ---------------------------------------------------------------- メニュー
function openMenu() { if (!running) return; running = false; ptr.clear(); touchReset(); refreshPad(); kbKeys = 0; for (const el of document.querySelectorAll('[data-for]')) el.hidden = el.dataset.for !== game; worker.postMessage({ t: 'flush' }); if (ac) ac.suspend().catch(() => {}); $('note').textContent = 'セーブはゲーム内で保存すると、この端末に自動で残ります。'; $('menu').hidden = false; $('mResume').focus({ preventScroll: true }); disarm(); }
function closeMenu() { $('menu').hidden = true; if (code) { running = true; acc = 0; startAudio(); } }
$('btnMenu').onclick = openMenu; $('mResume').onclick = closeMenu;
const seg = (id, fn) => $(id).addEventListener('click', (e) => { const v = e.target.dataset.v; if (v) { fn(v); saveConf(); layout(); } });
seg('segSpeed', (v) => { conf.speed = +v; if (node) node.port.postMessage({ speed: +v }); if (ring) ring.speed = +v; }); seg('segHand', (v) => { conf.hand = v; $('note').textContent = v === 'L' ? 'リズ天のタイトル画面でも「左キキ」を押してください。' : 'リズ天のタイトル画面でも「右キキ」に戻してください。'; });
seg('segLayout', (v) => { conf[innerHeight > innerWidth ? 'layoutP' : 'layout'] = v; }); seg('segSound', (v) => { conf.sound = +v; if (ac) ac.g.gain.value = +v; });
let armed = null; function disarm() { if (armed) { armed.el.textContent = armed.txt; armed.el.classList.remove('warn'); armed = null; } }
function confirmBtn(id, msg, fn) { const el = $(id), txt = el.textContent; el.onclick = () => { if (armed && armed.el === el) { disarm(); fn(); } else { disarm(); armed = { el, txt }; el.textContent = msg; el.classList.add('warn'); } }; }
confirmBtn('mReset', 'もう一度押すとリセットします', () => { worker.postMessage({ t: 'reset' }); closeMenu(); });
confirmBtn('mForget', 'もう一度押すとROMを消します（セーブは残ります）', () => kvDel(GAMES[game].key).then(() => { owned[game] = false; toast('ROMを消しました'); }, () => {}));
confirmBtn('mRom', 'もう一度押すとゲームを終わります', () => { $('menu').hidden = true; code = ''; shelf(); });
$('mExport').onclick = async () => {
  worker.postMessage({ t: 'flush' }); const s = await kvGet('save:' + code); if (!s) return toast('まだセーブがありません');
  const f = new File([s], GAMES[game].sav, { type: 'application/octet-stream' });
  if (navigator.canShare && navigator.canShare({ files: [f] }) && matchMedia('(pointer: coarse)').matches) { try { await navigator.share({ files: [f] }); } catch (e) {} return; }
  const a = document.createElement('a'); a.href = URL.createObjectURL(f); a.download = f.name; a.click(); setTimeout(() => URL.revokeObjectURL(a.href), 5000);
};
$('mImport').onclick = () => { $('fileSav').value = ''; $('fileSav').click(); };
$('fileSav').onchange = async (e) => {
  const f = e.target.files[0]; if (!f) return; const b = await f.arrayBuffer();
  if (b.byteLength < 0x2000 || b.byteLength > 0x100400) return toast('セーブファイルではないようです');
  const s = new Uint8Array(0x40000).fill(255); s.set(new Uint8Array(b).subarray(0, 0x40000)); await kvSet('save:' + code, s.buffer);
  const r = await kvGet(GAMES[game].key); if (r) { await boot(r, false); startAudio(); toast('セーブを読み込みました'); } else { fail('セーブを読み込みました。ROMを選び直してください。'); $('menu').hidden = true; shelf(); }
};
document.addEventListener('visibilitychange', () => { if (document.hidden && running) openMenu(); });
addEventListener('pagehide', () => worker.postMessage({ t: 'flush' }));
