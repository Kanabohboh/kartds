// 音声の再生。ためた量に応じて再生速度をわずかに変え、途切れを防ぐ
const RATE = 32728.498;
class Ring {
  constructor(out) { this.out = out; this.b = new Float32Array(32768); this.w = 0; this.r = 0; this.speed = 1; this.play = false; this.gain = 0; this.target = 2400; this.l = this.rr = 0; this.under = 0; this.avg = 0; }
  setTarget(n) { this.target = n; this.under = 0; this.play = false; this.r = this.w; this.avg = 0; }   // 小さいほど音が早く出る
  push(ab) {
    const s = new Int16Array(ab);
    for (let i = 0; i < s.length; i += 2) { const k = (this.w & 16383) * 2; this.b[k] = s[i] / 32768; this.b[k + 1] = s[i + 1] / 32768; this.w++; }
    if (this.w - this.r > 12000) this.r = this.w - this.target;
  }
  pull(L, R) {
    const tgt = this.target * this.speed;
    for (let i = 0; i < L.length; i++) {
      const fill = this.w - this.r;
      if (!this.play && fill >= tgt) { this.play = true; this.avg = fill; }
      if (this.play && fill < 4) { this.play = false; this.under++; if (this.under > 2 && this.target < 4000) { this.target += this.target < 2000 ? 300 : 600; this.under = 0; } }
      if (this.play) {
        const p = Math.floor(this.r), f = this.r - p, a = (p & 16383) * 2, c = ((p + 1) & 16383) * 2;
        this.l = this.b[a] + (this.b[c] - this.b[a]) * f; this.rr = this.b[a + 1] + (this.b[c + 1] - this.b[a + 1]) * f;
        this.avg += (fill - this.avg) * 0.0004;
        const e = Math.max(-1, Math.min(1, (this.avg - tgt) / tgt));
        this.r += RATE / this.out * this.speed * (1 + e * 0.015);
        if (this.gain < 1) this.gain = Math.min(1, this.gain + 0.004);
      } else if (this.gain > 0) this.gain = Math.max(0, this.gain - 0.004);
      L[i] = this.l * this.gain; R[i] = this.rr * this.gain;
    }
  }
}
if (typeof registerProcessor === 'function') {
  registerProcessor('ds-audio', class extends AudioWorkletProcessor {
    constructor() {
      super(); this.ring = new Ring(sampleRate);
      this.port.onmessage = (e) => { if (e.data instanceof ArrayBuffer) this.ring.push(e.data); else if (e.data.speed) this.ring.speed = e.data.speed; else if (e.data.target) this.ring.setTarget(e.data.target); else if (e.data.stat) this.port.postMessage({ under: this.ring.under, fill: this.ring.w - this.ring.r, target: this.ring.target }); };
    }
    process(i, o) { this.ring.pull(o[0][0], o[0][1] || o[0][0]); return true; }
  });
} else if (typeof window !== 'undefined') window.AudioRing = Ring;
