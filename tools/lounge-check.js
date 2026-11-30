// Checks that Lo-fi Lounge sounds the same in the Android app's native engine as in a browser.
//
// The browser plays the Lounge with Web Audio (LoungeSong in index.html); the app writes the same song for
// native/lofi.c (NativeLounge), whose Lounge mix copies LoungeSong's nodes. This renders songs both ways in
// headless Chrome: LoungeSong into an OfflineAudioContext, with every note and raindrop it plays written down
// together with the random numbers it drew, and then those very notes through NativeLounge's writer into the
// page's WebAssembly build of lofi.c, with the Lounge's recordings decoded from lounge/samples as the app does.
// Nobody has to listen: it compares the two by when the notes start, how loud each instrument is over time and
// how its sound is spread over the octaves, each part alone and then whole songs, and prints the numbers.
//
// Run: node tools/lounge-check.js   (needs Google Chrome; after a change to lofi.c run sh tools/lofi-wasm.sh first)
// It exits with 1 when a number is out of bounds. The Web Audio output is stereo and lofi.c's is mono, so the
// native sound is compared with each side (L and R): that is what each speaker plays.
const http = require("http");
const fs = require("fs");
const path = require("path");
const { spawn } = require("child_process");

const ROOT = path.join(__dirname, "..");
const CHROME = process.env.CHROME || "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome";
const SECS = 60; // of each song

// [name, seed, mood, knobs, part]: part alone ("keys", "lead", "bass", "drums") or the whole song. Each part
// alone is played dry (no crackle, no rain and no reverb), so the instruments are compared as they are; the
// reverb is compared on its own, and the whole songs have everything.
const quiet = { lcrackle: 0, lrain: 0, lspace: 0 };
const day = { alt: 20, rain: 0, places: false, region: "" },
  flamenco = { alt: 20, rain: 0, places: false, region: "flamenco" },
  rainyNight = { alt: -20, rain: 0.8, places: false, region: "japan" };
const only = process.argv.includes("--only") ? process.argv[process.argv.indexOf("--only") + 1] : "";
const CASES = [
  ...["keys", "lead", "bass", "drums"].map((p) => [`plain lounge, ${p} (Rhodes, vibes, bass)`, 12345, day, quiet, p]),
  ...["keys", "lead", "bass", "drums"].map((p) => [`flamenco, ${p} (piano, guitar, upright)`, 777, flamenco, quiet, p]),
  ["plain lounge, whole song", 12345, day, {}, null],
  ["flamenco, whole song", 777, flamenco, {}, null],
  ["Japan at night in the rain, whole song", 4242, rainyNight, {}, null],
  ["plain lounge, keys with the reverb", 12345, day, { lcrackle: 0, lrain: 0 }, "keys"],
  ["plain lounge, lead with the reverb", 12345, day, { lcrackle: 0, lrain: 0 }, "lead"],
].filter(([name]) => name.includes(only));

// ---- run in the page ----
async function inPage({ cases, secs }) {
  const SR = 48000;
  const idx = await (await fetch("lounge/samples/samples.json")).json();
  // the recordings at their own rate: FLAC is lossless, so these are the 16-bit samples the app decodes
  const dec = new OfflineAudioContext(1, 1, 44100),
    pcm = {};
  for (const set of Object.values(idx))
    for (const [, , file] of set.zones) {
      const b = await dec.decodeAudioData(await (await fetch("lounge/samples/" + file)).arrayBuffer());
      pcm[file] = { rate: b.sampleRate, data: b.getChannelData(0) };
    }
  // lofi.c, from the page's own WebAssembly
  const wasm = Uint8Array.from(atob(document.getElementById("lofi-wasm").textContent), (c) => c.charCodeAt(0)),
    c = new WebAssembly.Instance(new WebAssembly.Module(wasm), { env: { emscripten_notify_memory_growth() {} } }).exports;
  c._initialize();
  c.lofi_init(SR);
  c.lofi_volume(1);
  const str = (t) => {
    const p = c.malloc(t.length + 1),
      m = new Uint8Array(c.memory.buffer, p, t.length + 1);
    for (let i = 0; i < t.length; i++) m[i] = t.charCodeAt(i);
    m[t.length] = 0;
    return p;
  };
  for (const [file, { rate, data }] of Object.entries(pcm)) {
    const p = c.malloc(data.length * 2),
      v = new Int16Array(c.memory.buffer, p, data.length);
    for (let i = 0; i < data.length; i++) v[i] = Math.max(-32768, Math.min(32767, Math.round(data[i] * 32768)));
    const n = str(file);
    c.lofi_sample(n, p, data.length, rate);
    c.free(n);
    c.free(p);
  }
  const group = (part) => (["keys", "lead", "bass"].includes(part) ? part : "drums");

  async function web([, seed, mood, knobs, part]) {
    for (const k of Object.keys(musicKnobs)) delete musicKnobs[k];
    Object.assign(musicKnobs, knobs);
    audioCtx = new OfflineAudioContext(2, secs * SR, SR);
    music.eq = null;
    music.bus = audioCtx.createGain();
    music.bus.connect(audioCtx.destination);
    const rec = [],
      real = Math.random,
      orig = {};
    for (const name of ["play", "drop"]) {
      const f = (orig[name] = LoungeSong.prototype[name]);
      LoungeSong.prototype[name] = function (...a) {
        if (name === "play" && part && group(a[0].part) !== part) return;
        const r = [];
        Math.random = () => (r.push(real()), r.at(-1));
        try {
          return f.apply(this, a);
        } finally {
          Math.random = real;
          rec.push([name, structuredClone(a), r]);
        }
      };
    }
    const song = new LoungeSong(seed, mood, 0.5);
    while (!song.ready) await new Promise((r) => setTimeout(r, 50));
    song.schedule(secs);
    Object.assign(LoungeSong.prototype, orig);
    const buf = await audioCtx.startRendering();
    return { song, rec, L: buf.getChannelData(0), R: buf.getChannelData(1) };
  }
  // the same notes, with the same random numbers, through NativeLounge's writer and lofi.c
  let ids = 0;
  function native(w) {
    const s = w.song,
      n = Object.assign(Object.create(NativeLounge.prototype), {
        song: s.song, v: s.v, parts: s.parts, bars: s.bars, keys: 0, lead: 1, bass: 2, drums: 3,
        sets: {}, lines: [], pageSets: new Set(),
      });
    for (const name of Object.keys(s.sets))
      n.sets[name] = idx[name].zones.map(([note, layer, file]) => ({ note, layer, file }));
    const real = Math.random;
    for (const [name, a, r] of w.rec) {
      let i = 0;
      Math.random = () => r[i++];
      if (name === "play") n.play(a[0], a[1] - s.t0, a[2]);
      else n.drop(a[0] - s.t0);
    }
    Math.random = real;
    const text = n.text(s.end - s.t0);
    c.lofi_tone(knob("lowcut"), knob("bass"), knob("treble"), knob("gain")); // musicIn's tone
    const p = str(text),
      id = ++ids;
    c.lofi_start(id, p, s.t0, 0.5);
    c.free(p);
    const o = c.malloc(128 * 4),
      x = new Float32Array(secs * SR);
    for (let i = 0; i < x.length; i += 128) {
      c.lofi_render(o, 128);
      x.set(new Float32Array(c.memory.buffer, o, 128), i);
    }
    c.lofi_stop(id);
    c.lofi_render(o, 128);
    c.free(o);
    return { x, lines: n.lines.length };
  }

  // ---- measures ----
  const from = 2 * SR; // after the fade-in and musicIn's first glide
  const db = (e) => 10 * Math.log10(e + 1e-20);
  const energy = (x, a, b) => {
    let e = 0;
    for (let i = a; i < b; i++) e += x[i] * x[i];
    return e / (b - a);
  };
  const env = (x, hop) => Float32Array.from({ length: Math.floor(x.length / hop) }, (_, i) => energy(x, i * hop, (i + 1) * hop));
  // the lag (ms, to the sample) that lines up the two whole waveforms best, within 2 ms
  function lag(a, b) {
    let best = 0, bestC = -Infinity;
    for (let l = -96; l <= 96; l++) {
      let s = 0;
      for (let i = from; i < a.length - 96; i += 2) s += a[i] * b[i + l];
      if (s > bestC) (bestC = s), (best = l);
    }
    return (best / SR) * 1000;
  }
  // how far apart the levels are in 250 ms windows no more than range dB under the loudest: median and 90th percentile
  function windows(w, x, range) {
    const W = env(w, 12000), X = env(x, 12000), top = Math.max(...W), d = [];
    for (let i = 8; i < W.length; i++) if (W[i] > top * 10 ** (-range / 10)) d.push(Math.abs(db(X[i]) - db(W[i])));
    d.sort((p, q) => p - q);
    return [d[Math.floor(d.length / 2)], d[Math.floor(d.length * 0.9)]];
  }
  // Each note's timing: the lag (within 3 ms) at which the two waveforms from 2 ms before the note to 40 ms
  // after it match best, after the 21 ms that the tape's delay and the compressor's look-ahead add in both (the
  // notes are the same recordings and synths in both; this early on, the two reverbs have barely begun). Returns
  // how far apart the notes are (ms): median, 95th percentile and the largest.
  function onsets(w, x, times) {
    const d = [], L = 144;
    for (const t of times) {
      const i0 = Math.round((t + 0.021) * SR) - 96, n = 2016;
      if (i0 < from || i0 + n + L >= x.length) continue;
      const c = [];
      for (let l = -L; l <= L; l++) {
        let s = 0;
        for (let i = i0; i < i0 + n; i++) s += w[i] * x[i + l];
        c.push([l, s]);
      }
      // a note over one still ringing matches nearly as well a whole cycle off: of the lags within 0.5% of
      // the best match, the nearest
      const top = Math.max(...c.map(([, s]) => s)),
        best = c.filter(([, s]) => s >= top - 0.005 * Math.abs(top)).reduce((p, q) => (Math.abs(q[0]) < Math.abs(p[0]) ? q : p))[0];
      d.push((Math.abs(best) / SR) * 1000);
    }
    d.sort((p, q) => p - q);
    return { notes: d.length, median: d[Math.floor(d.length / 2)], p95: d[Math.floor(d.length * 0.95)], max: d.at(-1) };
  }
  // energy in octaves from 63 Hz to 8 kHz (Welch, 8192-point Hann windows), in dB
  function octaves(x) {
    const N = 8192, re = new Float64Array(N), im = new Float64Array(N), psd = new Float64Array(N / 2);
    const hann = Float64Array.from({ length: N }, (_, i) => 0.5 - 0.5 * Math.cos((2 * Math.PI * i) / N));
    for (let s = from; s + N <= x.length; s += N / 2) {
      for (let i = 0; i < N; i++) (re[i] = x[s + i] * hann[i]), (im[i] = 0);
      for (let i = 1, j = 0; i < N; i++) {
        let bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) [re[i], re[j], im[i], im[j]] = [re[j], re[i], im[j], im[i]];
      }
      for (let len = 2; len <= N; len <<= 1) {
        const ang = (-2 * Math.PI) / len, wr = Math.cos(ang), wi = Math.sin(ang);
        for (let i = 0; i < N; i += len) {
          let cr = 1, ci = 0;
          for (let j = 0; j < len / 2; j++) {
            const a = i + j, b = a + len / 2, tr = re[b] * cr - im[b] * ci, ti = re[b] * ci + im[b] * cr;
            (re[b] = re[a] - tr), (im[b] = im[a] - ti), (re[a] += tr), (im[a] += ti);
            [cr, ci] = [cr * wr - ci * wi, cr * wi + ci * wr];
          }
        }
      }
      for (let k = 0; k < N / 2; k++) psd[k] += re[k] * re[k] + im[k] * im[k];
    }
    return [63, 125, 250, 500, 1000, 2000, 4000, 8000].map((f) => {
      let e = 0;
      for (let k = Math.round((f / Math.SQRT2 / SR) * N); k < Math.round((f * Math.SQRT2 / SR) * N); k++) e += psd[k];
      return db(e);
    });
  }

  // the two reverbs alone: LoungeSong's convolver and lofi.c's network, each fed one click, in 250 ms steps
  const ctx = new OfflineAudioContext(2, 4 * SR, SR),
    click = new AudioBufferSourceNode(ctx, { buffer: ctx.createBuffer(1, 1, SR) });
  click.buffer.getChannelData(0)[0] = 1;
  click.connect(new ConvolverNode(ctx, { buffer: LoungeSong.impulse(ctx) })).connect(ctx.destination);
  click.start(0);
  const ir = (await ctx.startRendering()).getChannelData(0);
  const verb = { web: [], native: [], energy: [db(energy(ir, 0, ir.length) * ir.length)] };
  for (let k = 0; k < 12; k++) verb.web.push(db(energy(ir, k * 12000, (k + 1) * 12000) * 12000));
  { // lofi.c's: a Lounge song of one bass hit through the reverb only, against the same song without the reverb
    const one = (space) => {
      const p = str(`lounge 0 0 ${space} 0 0 4\nlsmp snare/1_3_6.flac 0 0 1 0.02 1 0.01 3`), id = ++ids;
      c.lofi_start(id, p, 0, 0.001);
      c.free(p);
      const o = c.malloc(512), y = new Float32Array(4 * SR);
      for (let i = 0; i < y.length; i += 128) c.lofi_render(o, 128), y.set(new Float32Array(c.memory.buffer, o, 128), i);
      c.lofi_stop(id), c.lofi_render(o, 128), c.free(o);
      return y;
    };
    c.lofi_tone(20, 0, 0, 0);
    const dry = one(0), wet = one(1 / 0.7).map((v, i) => v - dry[i]);
    for (let k = 0; k < 12; k++) verb.native.push(db(energy(wet, k * 12000, (k + 1) * 12000)));
    // the shape only, with the same energy in all (as lofi.c sets its gain): the level is checked in the songs
    const sum = (l) => db(l.reduce((a, e) => a + 10 ** (e / 10), 0)), off = sum(verb.web) - sum(verb.native);
    verb.native = verb.native.map((e) => e + off);
  }
  const results = [];
  for (const cs of cases) {
    const w = await web(cs), { x, lines } = native(w);
    const r = { name: cs[0], notes: w.rec.length, lines, dry: cs[3].lspace === 0 };
    r.level = { L: db(energy(w.L, from, w.L.length)), R: db(energy(w.R, from, w.R.length)), C: db(energy(x, from, x.length)) };
    r.lag = lag(w.L, x);
    r.windowsL = windows(w.L, x, 30);
    r.windowsR = windows(w.R, x, 30);
    r.tails = windows(w.L, x, 50);
    r.onsets = onsets(w.L, x, w.rec.map(([name, a]) => (name === "play" ? a[1] : a[0])));
    const oL = octaves(w.L), oR = octaves(w.R), oX = octaves(x), top = Math.max(...oL);
    r.octaves = oX.map((e, i) => (oL[i] > top - 40 ? +(e - (oL[i] + oR[i]) / 2).toFixed(1) : null));
    results.push(r);
  }
  return { results, verb };
}

// ---- the page and the browser ----
function serve() {
  const types = { ".html": "text/html", ".js": "text/javascript", ".json": "application/json", ".flac": "audio/flac" };
  const server = http.createServer((req, res) => {
    const file = path.join(ROOT, decodeURIComponent(new URL(req.url, "http://x").pathname));
    if (!file.startsWith(ROOT) || !fs.existsSync(file) || fs.statSync(file).isDirectory()) return res.writeHead(404).end();
    res.writeHead(200, { "content-type": types[path.extname(file)] || "application/octet-stream" });
    fs.createReadStream(file).pipe(res);
  });
  return new Promise((ok) => server.listen(0, "127.0.0.1", () => ok(server)));
}

async function main() {
  const server = await serve();
  const port = 9300 + Math.floor(Math.random() * 600),
    dir = fs.mkdtempSync(path.join(require("os").tmpdir(), "lounge-check-")),
    chrome = spawn(CHROME, ["--headless=new", `--remote-debugging-port=${port}`, `--user-data-dir=${dir}`, "--no-first-run", "about:blank"], { stdio: "ignore" });
  try {
    let tabs;
    for (let i = 0; i < 100 && !tabs; i++)
      tabs = await fetch(`http://127.0.0.1:${port}/json`).then((r) => r.json(), () => new Promise((r) => setTimeout(r, 200)));
    const ws = new WebSocket(tabs.find((t) => t.type === "page").webSocketDebuggerUrl);
    await new Promise((r) => (ws.onopen = r));
    let n = 0;
    const wait = new Map();
    ws.onmessage = (m) => {
      const d = JSON.parse(m.data);
      if (wait.has(d.id)) wait.get(d.id)(d), wait.delete(d.id);
    };
    const call = (method, params = {}) => new Promise((r) => (wait.set(++n, r), ws.send(JSON.stringify({ id: n, method, params }))));
    await call("Page.enable");
    await call("Page.navigate", { url: `http://127.0.0.1:${server.address().port}/index.html` });
    for (let i = 0; i < 100; i++) {
      const r = await call("Runtime.evaluate", { expression: "typeof NativeLounge == 'function' && document.readyState == 'complete'", returnByValue: true });
      if (r.result?.result?.value) break;
      await new Promise((r) => setTimeout(r, 200));
    }
    const res = await call("Runtime.evaluate", {
      expression: `(${inPage})(${JSON.stringify({ cases: CASES, secs: SECS })})`,
      awaitPromise: true,
      returnByValue: true,
    });
    if (res.result?.exceptionDetails) throw new Error(JSON.stringify(res.result.exceptionDetails, null, 1));
    report(res.result.result.value);
  } finally {
    await new Promise((r) => (chrome.on("exit", r), chrome.kill()));
    server.close();
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

// The bounds: the parts line up within half a millisecond, half the notes start within 0.5 ms of the browser's and,
// for the dry parts (where the two reverbs can't blur the onsets), nineteen in twenty within 2 ms, each part is within 1 dB of each side's level, and its level over time (where it is no more than
// 30 dB under its loudest) within 1.5 dB half the time and 4 dB nine times in ten (the noise in drums and crackle
// is random, and the keys' auto-pan moves each side), and each octave is within 2 dB.
function report({ results, verb }) {
  let bad = 0;
  console.log("The reverbs alone, one click, energy in 250 ms steps with the same energy in all (dB):");
  console.log("  browser (convolver): " + verb.web.map((e) => e.toFixed(0)).join(" "));
  console.log("  native (network):    " + verb.native.map((e) => e.toFixed(0)).join(" "));
  const f = (x) => (x == null ? "  -  " : (x >= 0 ? "+" : "") + x.toFixed(1));
  for (const r of results) {
    const lv = r.level, dL = lv.C - lv.L, dR = lv.C - lv.R;
    const fail = [];
    if (Math.abs(r.lag) > 0.5 || r.onsets.median > 0.5 || (r.dry && r.onsets.p95 > 2)) fail.push("timing");
    if (Math.abs(dL) > 1 || Math.abs(dR) > 1) fail.push("level");
    if (r.windowsL[0] > 1.5 || r.windowsL[1] > 4 || r.windowsR[0] > 1.5 || r.windowsR[1] > 4) fail.push("level over time");
    if (r.octaves.some((d) => d != null && Math.abs(d) > 2)) fail.push("octaves");
    bad += fail.length > 0;
    console.log(`\n${r.name}: ${r.notes} notes, ${r.lines} engine calls ${fail.length ? "FAILS: " + fail.join(", ") : "ok"}`);
    console.log(`  level: browser L ${lv.L.toFixed(1)} dB, R ${lv.R.toFixed(1)} dB, native ${lv.C.toFixed(1)} dB (${f(dL)} / ${f(dR)} dB)`);
    console.log(`  timing: the whole part lines up at ${r.lag.toFixed(2)} ms; of ${r.onsets.notes} notes, half start within ${r.onsets.median.toFixed(2)} ms ` +
      `of the browser's, 95% within ${r.onsets.p95.toFixed(2)} ms, the farthest ${r.onsets.max.toFixed(2)} ms`);
    console.log(`  level in 250 ms windows, native against L: median ${r.windowsL[0].toFixed(2)} dB, 90% within ${r.windowsL[1].toFixed(2)} dB ` +
      `(against R: ${r.windowsR[0].toFixed(2)}, ${r.windowsR[1].toFixed(2)}); counting the quiet tails down to -50 dB: ` +
      `${r.tails[0].toFixed(2)}, ${r.tails[1].toFixed(2)}`);
    console.log(`  octaves 63 Hz to 8 kHz, native minus browser (dB): ${r.octaves.map(f).join(" ")}`);
  }
  console.log(bad ? `\n${bad} of ${results.length} cases out of bounds` : `\nall ${results.length} cases within bounds`);
  process.exitCode = bad ? 1 : 0;
}

main().catch((e) => {
  console.error(e);
  process.exitCode = 1;
});
