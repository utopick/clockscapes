/*
 * The native music engine: plays the page's lo-fi songs in C instead of Web Audio (the MUSIC tab's
 * "Native sound engine", Android app only).
 *
 * The page still writes each song (LOFI.song) and turns it into a list of voice calls (LOFI.score), such as
 * "keys 62 1.25 0.9 0.08" (a note at 1.25 s) or "kick 3.4 1". This file plays that list: each voice below is
 * the same recipe as the Player method of the same name in index.html's script#lofi (oscillators, filters and
 * gain envelopes with Web Audio's timing rules), and each song has the Player's echo, tape saturation, dark
 * low-pass, vinyl crackle and city sound beds. When a voice changes in index.html, change it here too.
 *
 * NativeMusic.kt runs it: an AudioTrack thread calls lofi_render, and the page's calls (song start, fade,
 * stop, volume) arrive from other threads through the mutex. It is built by the Android app's Gradle build
 * (android/app/build.gradle.kts) and, as WebAssembly for the page, by tools/lofi-wasm.sh. On a computer:
 *   cc -O2 -DLOFI_CLI lofi.c -o lofi -lm   then   ./lofi song.txt out.wav 30   (renders 30 s on a computer)
 */
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __ANDROID__
#include <android/log.h> // "adb logcat -s lofi" shows the samples as they load
#endif

#define BLK 8      // parameters (envelopes, sweeps) are worked out every 8 samples
#define MAXV 256   // voices sounding at once, over all songs
#define MAXS 4     // songs at once (two while crossfading)
#define MAXCMD 32
#define TAB 2048
#define PI 3.14159265358979

static float SR = 48000;

// ---- parameters: Web Audio's setValueAtTime, linearRamp, exponentialRamp and setTargetAtTime ----
enum { SET, LIN, EXP, TGT };
typedef struct { double t; float v, tc; uint8_t k; } PEv;
typedef struct { PEv e[8]; uint8_t n; float v0; } Param;

static void pev(Param *p, int k, double t, float v, float tc) {
  if (p->n < 8) p->e[p->n++] = (PEv){t, v, tc, (uint8_t)k};
}
static float pat(const Param *p, double t) {
  float cur = p->v0, tv = 0, tc = 1, sv = 0;
  double curT = -1e9, st = 0;
  int tgt = 0;
  for (int i = 0; i < p->n; i++) {
    const PEv *e = &p->e[i];
    if (t < e->t) {
      if (e->k == LIN || e->k == EXP) {
        if (tgt) cur = sv;
        double f = (t - curT) / (e->t - curT);
        if (f <= 0) return cur;
        if (e->k == LIN) return cur + (e->v - cur) * (float)f;
        if (cur * e->v <= 0) return cur;
        return cur * powf(e->v / cur, (float)f);
      }
      break;
    }
    if (e->k == TGT) {
      sv = tgt ? tv + (sv - tv) * expf(-(float)(e->t - st) / tc) : cur;
      st = curT = e->t;
      tv = e->v;
      tc = e->tc;
      tgt = 1;
    } else {
      cur = e->v;
      curT = e->t;
      tgt = 0;
    }
  }
  return tgt ? tv + (sv - tv) * expf(-(float)(t - st) / tc) : cur;
}
static double plast(const Param *p) { return p->n ? p->e[p->n - 1].t : -1e9; }
// Player.env: rise to peak in attack, then die away (a time constant of decay / 4)
static void env(Param *p, double t, float peak, float attack, float decay) {
  pev(p, SET, t, 0, 0);
  pev(p, LIN, t + attack, peak, 0);
  pev(p, TGT, t + attack, 0, decay / 4);
}

// ---- biquad filters, as Web Audio defines them (low- and high-pass Q in dB, band- and all-pass Q plain) ----
enum { LP, HP, BP, AP };
typedef struct { float b0, b1, b2, a1, a2, x1, x2, y1, y2; } Bq;
static void bqset(Bq *f, int type, float freq, float q) {
  if (freq < 10) freq = 10;
  if (freq > SR * 0.49f) freq = SR * 0.49f;
  float w = 2 * (float)PI * freq / SR, cw = cosf(w), sw = sinf(w);
  float alpha = type >= BP ? sw / (2 * q) : sw / (2 * powf(10, q / 20)), a0 = 1 + alpha;
  if (type == LP) f->b0 = f->b2 = (1 - cw) / 2 / a0, f->b1 = (1 - cw) / a0;
  else if (type == HP) f->b0 = f->b2 = (1 + cw) / 2 / a0, f->b1 = -(1 + cw) / a0;
  else if (type == AP) f->b0 = (1 - alpha) / a0, f->b1 = -2 * cw / a0, f->b2 = 1;
  else f->b0 = alpha / a0, f->b1 = 0, f->b2 = -alpha / a0;
  f->a1 = -2 * cw / a0;
  f->a2 = (1 - alpha) / a0;
}
static inline float bq(Bq *f, float x) {
  float y = f->b0 * x + f->b1 * f->x1 + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;
  f->x2 = f->x1, f->x1 = x, f->y2 = f->y1, f->y1 = y;
  return y;
}

// ---- sources ----
enum { SINE, TRI, SAW, SQR, NOISE, SMP };
static float sintab[TAB + 1], *noise, *vinyl;
static int NN, NV; // lengths of the noise (2 s) and vinyl (4 s) buffers
static uint32_t seed = 2463534242u;
static float rnd(void) { // 0..1
  seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
  return (seed >> 8) / 16777216.0f;
}
static inline float sinp(float ph) {
  float x = ph * TAB;
  int i = (int)x;
  return sintab[i] + (sintab[i + 1] - sintab[i]) * (x - i);
}
static inline float blep(float t, float dt) { // smooths a jump, so saws and squares don't alias
  if (t < dt) return t /= dt, t + t - t * t - 1;
  if (t > 1 - dt) return t = (t - 1) / dt, t * t + t + t + 1;
  return 0;
}

typedef struct { uint8_t wave; int16_t smp; float ratio, cents, ph; int pos; Param gain; } Src;
typedef struct { uint8_t type; float q; Param f; Bq b; } Flt;
typedef struct {
  uint8_t on, song, dest, nsrc, nflt, par, nowob, fm, lane;
  double t0, t1, lagEnd; // lagEnd, lag: Chromium's first block (chromeStart)
  float lag;
  Param freq, det, vib, idx, out;
  float vibHz, fmRatio, fmPh, tremHz, tremD;
  Src src[2];
  Flt flt[2];
} Voice;
enum { TONE, BUS, AMB, LKEYS, LLEAD, LBASS, LDRUMS, LDROPS, LAMB }; // L...: a Lo-fi Lounge song's parts (Lounge below)

// t: when it plays, from the song's start; smp: the recording a Lounge "lsmp" plays
typedef struct { double t; char name[12]; float a[6]; uint8_t lane; int16_t smp; } Ev;
typedef struct Lounge Lounge;
typedef struct { uint8_t buf, fader; int pos; Bq f; float gain, swell, hz; } Bed;
#define LANES 5 // the Player's lanes: 0 none (and the tape's low-pass), 1 chords, 2 lead, 3 regional parts, 4 pads
// a recorded instrument in place of a voice ("@use" lines, the page's LOFI.RECORDED and the music panel's choice):
// the sample set, its loudness, how long it rings past the note, its fade, a low-pass (0 none), whether it is a drum
// (played at its own pitch, from (time, velocity)) and whether it goes to the bus (dry, like the bass and drums)
typedef struct { char voice[12], set[12]; float gain, ring, tail, lp, shift; uint8_t drum, bus; } Use; // shift: semitones
typedef struct {
  int id, used, nev, next, nbed;
  double start, stopAt, end;
  float cutoff, level, send, fb, wobble, lfoHz, crackle, places, crowd, rain, sea, wind;
  Param fader;
  Ev *ev;
  Bq tape, muffle, dark;
  float *dl;
  float rv[8][4096], rvg[8]; // the reverb's delay lines (Player's RV_MS) and their feedback gains
  int rvl[8], rvp[8];
  Bq rvf[8];
  int dlen, dpos;
  Bed bed[9];
  float tone[BLK], bus[BLK], amb[BLK], direct[BLK];
  // the lanes (drift and phaser): each lane's tone and bus through its own low-pass, whose frequency is lhz
  // (lhz[0] is the tape's), and lane 4's tone through the phaser when phHz is set
  float ln[LANES][2][BLK], lnHz[LANES], phHz, water;
  Bq lf[LANES][2], ap[2];
  Param lhz[LANES];
  int lanes; // the lanes in use, a bit each
  Use use[48];
  int nuse;
  float kick[2]; // the music panel's kick: level and decay in seconds ("@kick"; 0 0 for 1 and 0.35)
  Lounge *lg;    // a Lo-fi Lounge song's own mix, or NULL for Clockscapes' songs
} Song;

// the phaser and its water bed, as the Player's PH_* and WATER in index.html
#define PH_HZ 900
#define PH_DEPTH 600
#define PH_Q 0.7f
static const float WATER[3][4] = {{380, 0.03f, 0.6f, 5}, {900, 0.02f, 0.7f, 7}, {2100, 0.012f, 0.8f, 11}};

// the reverb, as the Player's RV_* in index.html
static const float RV_MS[8] = {31.7f, 37.3f, 41.9f, 47.1f, 53.3f, 59.9f, 67.1f, 73.7f};
#define RV_TIME 3.2f
#define RV_DAMP 2000
#define RV_SEND 0.4f
#define RV_OUT 0.4f

static Voice V[MAXV];
static Song *S[MAXS];
static double now; // seconds rendered so far
static float vol = 0.36f, volTarget = 0.36f;
static uint8_t laneNow; // the lane of the call being played: its voices go there

static Voice *nv(int song, int dest, double t0, double t1) {
  for (int i = 0; i < MAXV; i++)
    if (!V[i].on) {
      Voice *v = &V[i];
      memset(v, 0, sizeof *v);
      v->on = 1, v->song = song, v->dest = dest, v->t0 = t0, v->t1 = t1, v->nsrc = 1, v->lane = laneNow;
      v->out.v0 = v->src[0].gain.v0 = v->src[1].gain.v0 = 1;
      v->src[0].ratio = v->src[1].ratio = 1;
      return v;
    }
  return NULL; // full: the note is left out
}
static float hz(float n) { return 440 * powf(2, (n - 69) / 12); }
static Src *src(Voice *v, int i, int wave, float ratio) {
  Src *s = &v->src[i];
  s->wave = wave, s->ratio = ratio;
  if (wave == NOISE) s->pos = (int)(rnd() * 1.5f * SR) % NN;
  if (i + 1 > v->nsrc) v->nsrc = i + 1;
  return s;
}
static Flt *flt(Voice *v, int type, float freq, float q) {
  Flt *f = &v->flt[v->nflt++];
  f->type = type, f->q = q, f->f.v0 = freq;
  bqset(&f->b, type, freq, q);
  return f;
}
// Player.lowpass: a low-pass that slides from one frequency to another
static void sweep(Voice *v, double t, float from, float to, float time, float q) {
  Flt *f = flt(v, LP, from, q);
  pev(&f->f, SET, t, from, 0);
  pev(&f->f, TGT, t, to, time);
}

// ---- the voices (Player methods in index.html) ----
typedef struct { int k; double at; } Ctx; // the song and when it started
static void fmv(Ctx c, float n, double t, float dur, float vel, float ratio, float bright, float mellow) {
  float f = hz(n);
  Voice *v = nv(c.k, TONE, t, t + dur + 1.5);
  if (!v) return;
  v->freq.v0 = f, v->fm = 1, v->fmRatio = ratio;
  src(v, 0, SINE, 1);
  pev(&v->idx, SET, t, f * bright, 0);
  pev(&v->idx, TGT, t, f * 0.2f, mellow);
  env(&v->out, t, vel, 0.006f, dur + 0.8f);
}
static void hit(Ctx c, double t, float dur, int type, float freq, float vel, float attack) {
  Voice *v = nv(c.k, BUS, t, t + dur + attack + 0.1);
  if (!v) return;
  src(v, 0, NOISE, 1);
  flt(v, type, freq, 1);
  env(&v->out, t, vel, attack, dur);
}
static void ping(Ctx c, float f, double t, float dur, float vel, int wave) {
  Voice *v = nv(c.k, BUS, t, t + dur + 0.05);
  if (!v) return;
  v->freq.v0 = f;
  src(v, 0, wave, 1);
  env(&v->out, t, vel, 0.001f, dur);
}
static void kick(Ctx c, double t, float vel) {
  const float *k = S[c.k]->kick, len = k[1] > 0 ? k[1] : 0.35f;
  if (k[1] > 0) vel *= k[0];
  Voice *v = nv(c.k, BUS, t, t + len + 0.15f);
  if (!v) return;
  v->nowob = 1;
  src(v, 0, SINE, 1);
  pev(&v->freq, SET, t, 110, 0);
  pev(&v->freq, EXP, t + 0.12, 42, 0);
  env(&v->out, t, 0.85f * vel, 0.003f, len);
}
static void plk(Ctx c, float n, double t, float vel, int wave, float bright, float ring) {
  Voice *v = nv(c.k, TONE, t, t + ring * 5 + 0.1);
  if (!v) return;
  v->freq.v0 = hz(n);
  src(v, 0, wave, 1);
  sweep(v, t, bright, hz(n) * 1.5f, 0.06f, 1);
  env(&v->out, t, vel, 0.002f, ring * 4);
}
static void noisev(Ctx c, double t, int type, float freq, float q, float peak, float attack, float len, float endFreq) {
  Voice *v = nv(c.k, AMB, t, t + len + 0.05);
  if (!v) return;
  src(v, 0, NOISE, 1);
  Flt *f = flt(v, type, freq, q);
  pev(&f->f, SET, t, freq, 0);
  if (endFreq) pev(&f->f, EXP, t + len, endFreq, 0);
  pev(&v->out, SET, t, 0, 0);
  pev(&v->out, LIN, t + attack, peak, 0);
  pev(&v->out, EXP, t + len, 0.0001f, 0);
}

// Player.wind: a wind or bowed lead that scoops up into the note, through a band-pass (none when bp is 0),
// with a late vibrato and a breath of noise
static void wind(Ctx c, float n, double t, float dur, float vel, int wave, float bp, float q, float attack,
                 float scoop, float vib, float breath) {
  Voice *v = nv(c.k, TONE, t, t + dur + 0.5);
  if (!v) return;
  v->freq.v0 = hz(n);
  src(v, 0, wave, 1);
  if (bp) flt(v, BP, bp, q);
  pev(&v->det, SET, t, -scoop, 0);
  pev(&v->det, LIN, t + attack, 0, 0);
  if (vib) {
    v->vibHz = 5.5f;
    pev(&v->vib, SET, t, 0, 0);
    pev(&v->vib, LIN, t + fminf(dur, 0.5f), vib, 0);
  }
  pev(&v->out, SET, t, 0, 0);
  pev(&v->out, LIN, t + attack, vel, 0);
  pev(&v->out, TGT, t + dur, 0, 0.06f);
  if (breath) hit(c, t, fminf(dur, 0.5f), BP, hz(n) * 2, breath, attack);
}
// Player.thump: a drum skin, a sine falling from one pitch to another
static void thump(Ctx c, double t, float from, float to, float drop, float vel, float decay) {
  Voice *v = nv(c.k, BUS, t, t + decay * 1.5 + 0.1);
  if (!v) return;
  v->nowob = 1;
  src(v, 0, SINE, 1);
  pev(&v->freq, SET, t, from, 0);
  pev(&v->freq, EXP, t + drop, to, 0);
  env(&v->out, t, vel, 0.003f, decay);
}
// Player.brass, Player.strings and Player.accordion: two waves a few cents apart
static Voice *duo(Ctx c, int dest, int wave, float f, double t, double end, float cents) {
  Voice *v = nv(c.k, dest, t, end);
  if (!v) return NULL;
  v->freq.v0 = f;
  src(v, 0, wave, 1)->cents = -cents;
  src(v, 1, wave, 1)->cents = cents;
  return v;
}

// ---- the sampled instruments: the page sends them with a song ("@smp" lines, from script#lofi-samples), and
// the Android app hands over Lo-fi Lounge's own recordings (lounge/samples) as 16-bit sound (lofi_sample) ----
// a, b: the loop (0 0 for none); rate: its samples a second; pcm or s16 holds the sound
typedef struct { char name[32]; float root, rate; int a, b, n; float *pcm; int16_t *s16; } Smp;
#define MAXSMP 512
static Smp SM[MAXSMP];
static int nsm;
#define GAITA 0.85f
#define SPANISH 2.0f
#define GRAND 1.6f
static float ulaw(int u) { // G.711 mu-law to -1..1, as the page's ULAW
  u = ~u & 0xFF;
  int x = (((u & 0x0F) << 3) + 0x84) << ((u >> 4) & 7);
  return (u & 0x80 ? 0x84 - x : x - 0x84) / 32768.0f;
}
// Player.sample: the note nearest n, played faster or slower, looped while held. 0 when there is none.
static int sampler(Ctx c, const char *name, float n, double t, float dur, float vel, float attack, float tail, float lp, int dest) {
  int best = -1;
  for (int i = 0; i < nsm; i++)
    if (!strcmp(SM[i].name, name) && (best < 0 || fabsf(SM[i].root - n) < fabsf(SM[best].root - n))) best = i;
  if (best < 0) return 0;
  Voice *v = nv(c.k, dest, t, t + dur + tail * 8);
  if (!v) return 1;
  v->freq.v0 = hz(n);
  src(v, 0, SMP, SM[best].rate / hz(SM[best].root))->smp = (int16_t)best;
  if (lp) flt(v, LP, lp, 0);
  pev(&v->out, SET, t, 0, 0);
  pev(&v->out, LIN, t + attack, vel, 0);
  pev(&v->out, TGT, t + dur, 0, tail);
  return 1;
}

/*
 * ---- Lo-fi Lounge's songs (LoungeSong in index.html, which browsers still play with Web Audio) ----
 * The page writes a whole Lounge song as "lsmp", "lrhodes", "lkick" and "ldrop" lines, and this part plays
 * them through the same mix as LoungeSong's: the keys (auto-panned and ducked by the kick), the lead, the bass
 * and the drums, a reverb, then the tape (saturation, a warmth low-pass, a low cut, wow and flutter) and a glue
 * compressor, with rain, crackle and raindrops going straight into the compressor. Each number below is the
 * one in LoungeSong; when one changes there, change it here too. Two things differ on purpose: the output is
 * mono (the keys' auto-pan and the reverb's stereo spread are lost; each side keeps its level), and the
 * reverb is the feedback delay network above, tuned to the energy and decay of LoungeSong's noise impulse,
 * instead of a 2.8 s convolution.
 */
#define WOW 4800 // the wow and flutter's delay line: 0.1 s at 48 kHz
// Chromium's DynamicsCompressorNode (third_party/blink/renderer/platform/audio/dynamics_compressor_kernel.cc),
// so the Lounge's glue compressor (threshold -18 dB, knee 30 dB, ratio 3, attack 10 ms, release 250 ms)
// squeezes and lifts the music as much as it does in a browser
typedef struct {
  float k, lin, kneeLin, kneeDb, yKneeDb, slope, makeup, attack, satRelease, rel[5];
  float det, gain, maxDiff, rate, want; // the detector, the gain, and this division's goal and rate
  float pre[1024];                      // the 6 ms look-ahead
  int w, delay, n;
} Comp;
static float todb(float x) { return x > 0 ? 20 * log10f(x) : -1000; }
static float fromdb(float d) { return powf(10, 0.05f * d); }
static float knee(const Comp *c, float x, float k) { return x < c->lin ? x : c->lin + (1 - expf(-k * (x - c->lin))) / k; }
static float saturate(const Comp *c, float x, float k) {
  return x < c->kneeLin ? knee(c, x, k) : fromdb(c->yKneeDb + c->slope * (todb(x) - c->kneeDb));
}
static void compInit(Comp *c, float thr, float kneeDb, float ratio, float attack, float release) {
  memset(c, 0, sizeof *c);
  c->lin = fromdb(thr), c->slope = 1 / ratio;
  // the knee's k: the one whose slope (in dB) at the knee's end is 1 / ratio, found by halving
  float x = fromdb(thr + kneeDb), lo = 0.1f, hi = 10000, k = 5;
  for (int i = 0; i < 15; i++) {
    float x2 = x * 1.001f, m = x < c->lin ? 1 : (todb(knee(c, x2, k)) - todb(knee(c, x, k))) / (todb(x2) - todb(x));
    if (m < 1 / ratio) hi = k;
    else lo = k;
    k = sqrtf(lo * hi);
  }
  c->k = k, c->kneeDb = thr + kneeDb, c->kneeLin = fromdb(c->kneeDb), c->yKneeDb = todb(knee(c, c->kneeLin, k));
  c->makeup = powf(1 / saturate(c, 1, k), 0.6f);
  c->attack = fmaxf(0.001f, attack) * SR, c->satRelease = 0.0025f * SR;
  // the adaptive release: a curve through the release zones 0.09, 0.16, 0.42 and 0.98 of the release time
  float r = SR * release, y1 = r * 0.09f, y2 = r * 0.16f, y3 = r * 0.42f, y4 = r * 0.98f;
  c->rel[0] = 0.9999999999999998f * y1 + 1.8432219684323923e-16f * y2 - 1.9373394351676423e-16f * y3 + 8.824516011816245e-18f * y4;
  c->rel[1] = -1.5788320352845888f * y1 + 2.3305837032074286f * y2 - 0.9141194204840429f * y3 + 0.1623677525612032f * y4;
  c->rel[2] = 0.5334142869106424f * y1 - 1.272736789213631f * y2 + 0.9258856042207512f * y3 - 0.18656310191776226f * y4;
  c->rel[3] = 0.08783463138207234f * y1 - 0.1694162967925622f * y2 + 0.08588057951595272f * y3 - 0.00429891410546283f * y4;
  c->rel[4] = -0.042416883008123074f * y1 + 0.1115693827987602f * y2 - 0.09764676325265872f * y3 + 0.028494263462021576f * y4;
  c->gain = 1, c->maxDiff = -1, c->delay = (int)(0.006f * SR);
}
static float comp(Comp *c, float x) {
  if (!c->n) { // every 32 frames: how fast the gain moves towards what the detector wants
    if (!isfinite(c->det)) c->det = 1;
    float want = asinf(c->det) / (float)(PI / 2), diff;
    int releasing = want > c->gain;
    diff = want == 0 ? (releasing ? -1 : 1) : todb(c->gain / want);
    if (releasing) {
      c->maxDiff = -1;
      if (!isfinite(diff)) diff = -1;
      float u = 0.25f * (fminf(fmaxf(diff, -12), 0) + 12), u2 = u * u;
      c->rate = fromdb(5 / (c->rel[0] + c->rel[1] * u + c->rel[2] * u2 + c->rel[3] * u2 * u + c->rel[4] * u2 * u2));
    } else {
      if (!isfinite(diff)) diff = 1;
      if (c->maxDiff == -1 || c->maxDiff < diff) c->maxDiff = diff;
      c->rate = 1 - powf(0.25f / fmaxf(0.5f, c->maxDiff), 1 / c->attack);
    }
    c->want = want;
  }
  c->n = (c->n + 1) % 32;
  c->pre[c->w] = x;
  float in = fabsf(x), att = in <= 0.0001f ? 1 : saturate(c, in, c->k) / in;
  float rate = att > c->det ? fromdb(fmaxf(2, -todb(att)) / c->satRelease) - 1 : 1;
  c->det = fminf(1, c->det + (att - c->det) * rate);
  if (c->rate < 1) c->gain += (c->want - c->gain) * c->rate;
  else c->gain = fminf(1, c->gain * c->rate);
  float y = c->pre[(c->w - c->delay) & 1023] * c->makeup * sinf((float)(PI / 2) * c->gain);
  c->w = (c->w + 1) & 1023;
  return y;
}

struct Lounge {
  float warmth, wobble, space, crackle, rain, drive, tdrive, verb, ph[2];
  float in[6][BLK]; // what the keys, lead, bass, drums, raindrops and the recorded city play in this block
  Param duck;       // the keys' gain, ducked by each kick
  Bq bassLp, drumLp, tapeLp, tapeHp, rainHp, rainLp, crackHp;
  float wow[WOW];
  int wpos, rainPos, crackPos;
  Comp comp;
};
static float *crackle; // the Lounge's 7 s of crackle (LoungeSong.crackle), made once
static int NC;
static float loungeVerb; // the reverb's gain that gives LoungeSong's impulse energy (worked out once)
#define LRV_TIME 4.0f    // the reverb's decay: within 1.5 dB of LoungeSong's for its first 25 dB (about 1.5 s), longer after
#define LRV_DAMP 16000
// LoungeSong starts its wobbles (the auto-pan, wow and flutter) when it is made, 0.1 s before the song once its
// recordings are in, so they start that far along here too
#define LFO0 0.1f

// Chromium plays an oscillator's first 128-sample block (counted from the AudioContext's start, here the
// engine's) with the frequency, and anything connected to it, read from the block's start rather than from the
// note's: until the next block they come o samples late (o: where in its block the note starts), so the
// kick starts on the oscillator's own 440 Hz and the Rhodes without its FM. That is part of how the Lounge
// sounds in a browser (measured: tools/lounge-check.js), so voiceBlock does the same for these voices.
static void chromeStart(Voice *v, double t) {
  int o = (int)(lround(t * SR) % 128);
  v->lag = o / SR, v->lagEnd = o ? t + (128 - o) / SR : 0;
}
// LoungeSong.rhodes: two sine operators, whose bark fades as the note rings, and a faint bell partial
static void lrhodes(Ctx c, double t, float n, float dur, float vel, int part) {
  float f = hz(n), peak = vel * 0.32f * (n < 60 ? 1.15f : 1);
  Voice *v = nv(c.k, LKEYS + part, t, t + dur + 0.8);
  if (!v) return;
  v->nowob = 1, v->freq.v0 = f, v->fm = 1, v->fmRatio = 1;
  chromeStart(v, t);
  src(v, 0, SINE, 1);
  Param *bell = &src(v, 1, SINE, 7.02f)->gain;
  pev(bell, SET, t, vel * 0.03f, 0);
  pev(bell, TGT, t, 0, 0.06f);
  pev(&v->idx, SET, t, f * (0.6f + vel * 1.6f), 0);
  pev(&v->idx, TGT, t, f * 0.15f, 0.35f);
  pev(&v->out, SET, t, 0, 0);
  pev(&v->out, LIN, t + 0.006, peak, 0);
  pev(&v->out, TGT, t + 0.006, peak * 0.35f, 1.4f);
  pev(&v->out, TGT, t + dur, 0, 0.12f);
}
// LoungeSong.kick, and the duck it gives the keys
static void lkick(Ctx c, double t, float gain, float len) {
  Lounge *L = S[c.k]->lg;
  L->duck.v0 = pat(&L->duck, t), L->duck.n = 0;
  pev(&L->duck, TGT, t, 0.72f, 0.008f);
  pev(&L->duck, TGT, t + 0.05, 1, 0.14f);
  Voice *v = nv(c.k, LDRUMS, t, t + len + 0.2);
  if (!v) return;
  v->nowob = 1;
  src(v, 0, SINE, 1);
  chromeStart(v, t);
  v->freq.v0 = 440; // an OscillatorNode's own frequency, heard in Chromium's first block
  pev(&v->freq, SET, t, 115, 0);
  pev(&v->freq, EXP, t + 0.11, 46, 0);
  pev(&v->out, SET, t, gain, 0);
  pev(&v->out, EXP, t + len + 0.15, 0.001f, 0);
}
// LoungeSong.sample: a recording at a speed (1 for drums), held for dur, then let go over rel
static void lsmp(Ctx c, const Ev *e) {
  const float *a = e->a;
  double t = c.at + a[0];
  int part = (int)a[5];
  if (e->smp < 0 || part < 0 || part > 5 || part == 4) return; // 5: the recorded city (LoungeSong.amb)
  Voice *v = nv(c.k, LKEYS + part, t, t + a[2] + a[4] * 2);
  if (!v) return;
  v->nowob = 1, v->freq.v0 = a[1];
  src(v, 0, SMP, SM[e->smp].rate)->smp = e->smp;
  pev(&v->out, SET, t, a[3], 0);
  pev(&v->out, TGT, t + a[2], 0, a[4] / 3);
}
// LoungeSong.drop: a drop of rain, a click of band-passed noise
static void ldrop(Ctx c, double t, float gain, float freq) {
  Voice *v = nv(c.k, LDROPS, t, t + 0.05);
  if (!v) return;
  v->nowob = 1;
  src(v, 0, NOISE, 1);
  flt(v, BP, freq, 8);
  pev(&v->out, SET, t, gain, 0);
  pev(&v->out, EXP, t + 0.04, 0.0001f, 0);
}

static void play(Ctx c, const Ev *e) {
  const char *m = e->name;
  const float *a = e->a;
  double T = c.at + a[0]; // drums and sounds of the place: (time, ...)
  double t = c.at + a[1]; // notes: (note, time, length, velocity)
  float n = a[0], dur = a[2], vel = a[3];
  Voice *v;
  laneNow = e->lane;
#define IS(s) !strcmp(m, s)
  if (S[c.k]->lg) { // a Lo-fi Lounge song: (time, ...) for all its calls
    if (IS("lsmp")) lsmp(c, e);
    else if (IS("lrhodes")) lrhodes(c, T, a[1], a[2], a[3], (int)a[4] == 1);
    else if (IS("lkick")) lkick(c, T, a[1], a[2]);
    else if (IS("ldrop")) ldrop(c, T, a[1], a[2]);
    return;
  }
  // a voice the song plays recorded: a drum from (time, velocity), a note from (note, time, length, velocity);
  // the bass voices have no velocity. Without its samples the voice is synthesized as usual.
  for (int i = 0; i < S[c.k]->nuse; i++) {
    const Use *u = &S[c.k]->use[i];
    if (strcmp(u->voice, m)) continue;
    int dest = u->bus ? BUS : TONE;
    if (u->drum ? sampler(c, u->set, 60, T, u->ring, a[1] * u->gain, 0.001f, u->tail, u->lp, dest)
                : sampler(c, u->set, n + u->shift, t, dur + u->ring, (vel > 0 ? vel : 0.6f) * u->gain, 0.004f, u->tail, u->lp, dest))
      return;
    break;
  }
  if (IS("bright")) { // (time, lane, hz, time constant): Player.bright, from wherever the low-pass is now
    int l = (int)a[1];
    if (l < 0 || l >= LANES) return;
    Param *p = &S[c.k]->lhz[l];
    p->v0 = pat(p, T), p->n = 0;
    pev(p, TGT, T, a[2], a[3] > 0.001f ? a[3] : 0.001f);
  } else if (IS("organ")) {
    if (!(v = nv(c.k, TONE, t, t + dur + 3))) return;
    v->freq.v0 = hz(n);
    src(v, 0, SINE, 1);
    src(v, 1, SINE, 2)->gain.v0 = 0.35f;
    pev(&v->out, SET, t, 0, 0);
    pev(&v->out, LIN, t + 0.8, vel, 0);
    pev(&v->out, TGT, t + dur, 0, 0.5f);
  } else if (IS("keys")) fmv(c, n, t, dur, vel, 1, 1.8f, 0.12f);
  else if (IS("bell")) fmv(c, n - 12, t, fminf(dur, 0.6f), vel * 0.8f, 3.5f, 1.2f, 0.05f);
  else if (IS("kalimba")) fmv(c, n, t, fminf(dur, 0.5f), vel * 1.1f, 5.4f, 0.7f, 0.02f);
  else if (IS("flute")) wind(c, n - 12, t, dur, vel * 0.9f, SINE, 0, 0, 0.15f, 25, 10, 0.006f);
  // the recorded piano rings to its own end; without samples it is the felt piano
  else if (IS("grand") && sampler(c, "grand", n, t, 2.2f, vel * GRAND, 0.004f, 0.3f, 1600, TONE)) {
  } else if (IS("felt") || IS("grand")) {
    if (!(v = nv(c.k, TONE, t, t + dur + 2.5))) return;
    v->freq.v0 = hz(n);
    src(v, 0, TRI, 1);
    src(v, 1, SINE, 2)->gain.v0 = 0.3f;
    sweep(v, t, 2400, 450, 0.3f, 0.7f);
    env(&v->out, t, vel * 1.3f, 0.01f, dur + 1.5f);
  } else if (IS("vibes")) {
    if (!(v = nv(c.k, TONE, t, t + dur + 2.5))) return;
    v->freq.v0 = hz(n);
    src(v, 0, SINE, 1);
    env(&src(v, 1, SINE, 4)->gain, t, 0.12f, 0.002f, 0.25f);
    v->tremHz = 4.5f, v->tremD = 0.25f;
    env(&v->out, t, vel * 1.1f, 0.003f, dur + 1.8f);
  } else if (IS("horn")) {
    if (!(v = nv(c.k, TONE, t, t + dur + 0.5))) return;
    v->freq.v0 = hz(n - 12);
    src(v, 0, SAW, 1);
    pev(&v->det, SET, t, -40, 0);
    pev(&v->det, LIN, t + 0.06, 0, 0);
    flt(v, BP, 900, 2.5f);
    pev(&v->out, SET, t, 0, 0);
    pev(&v->out, LIN, t + 0.08, vel, 0);
    pev(&v->out, TGT, t + 0.08, vel * 0.6f, 0.2f);
    pev(&v->out, TGT, t + dur, 0, 0.06f);
  } else if (IS("pad")) {
    if (!(v = nv(c.k, TONE, t, t + dur + 2.5))) return;
    v->freq.v0 = hz(n);
    src(v, 0, SAW, 1)->cents = -8;
    src(v, 1, SAW, 1)->cents = 8;
    flt(v, LP, 900, 0.5f);
    pev(&v->out, SET, t, 0, 0);
    pev(&v->out, LIN, t + 0.6, vel * 0.4f, 0);
    pev(&v->out, TGT, t + dur, 0, 0.4f);
  } else if (IS("rhodes")) {
    float f = hz(n);
    if (!(v = nv(c.k, TONE, t, t + dur + 2))) return;
    v->freq.v0 = f, v->fm = 1, v->fmRatio = 1;
    src(v, 0, SINE, 1);
    pev(&v->idx, SET, t, f * 0.9f, 0);
    pev(&v->idx, TGT, t, f * 0.1f, 0.25f);
    v->tremHz = 3.2f, v->tremD = 0.3f;
    env(&v->out, t, vel * 1.1f, 0.008f, dur + 1);
  } else if (IS("wurli")) {
    if (!(v = nv(c.k, TONE, t, t + dur + 1.5))) return;
    v->freq.v0 = hz(n);
    src(v, 0, SQR, 1);
    sweep(v, t, 1800, 700, 0.2f, 0.7f);
    v->tremHz = 5.5f, v->tremD = 0.25f;
    env(&v->out, t, vel * 0.55f, 0.005f, dur + 0.6f);
  } else if (IS("musicbox")) {
    if (!(v = nv(c.k, TONE, t, t + 2))) return;
    v->freq.v0 = hz(n);
    env(&src(v, 0, SINE, 1)->gain, t, vel * 0.8f, 0.002f, 1.2f);
    env(&src(v, 1, SINE, 3)->gain, t, vel * 0.06f, 0.001f, 0.15f);
  } else if (IS("marimba")) {
    if (!(v = nv(c.k, TONE, t, t + 1))) return;
    v->freq.v0 = hz(n);
    env(&src(v, 0, SINE, 1)->gain, t, vel * 1.2f, 0.002f, 0.5f);
    env(&src(v, 1, SINE, 4)->gain, t, vel * 0.12f, 0.001f, 0.06f);
  } else if (IS("guitar")) {
    if (!(v = nv(c.k, TONE, t, t + dur + 1))) return;
    v->freq.v0 = hz(n);
    src(v, 0, TRI, 1);
    env(&src(v, 1, SAW, 1)->gain, t, 0.25f, 0.002f, 0.3f);
    sweep(v, t, 1600, hz(n) * 2, 0.15f, 0.8f);
    env(&v->out, t, vel * 1.2f, 0.003f, fminf(dur, 0.8f) + 0.4f);
  } else if (IS("whistle")) wind(c, n - 12, t, dur, vel * 0.6f, SINE, 0, 0, 0.12f, 40, 16, 0.006f);
  else if (IS("pluck")) plk(c, n - 12, t, vel * 0.9f, SQR, 1400, 0.3f);
  else if (IS("nylon")) plk(c, n, t, vel * 1.4f, SAW, 2200, 0.6f);
  else if (IS("upright") || IS("bass") || IS("sub")) { // (note, time, length)
    int up = IS("upright"), sub = IS("sub");
    if (!(v = nv(c.k, BUS, t, t + dur + (up ? 0.8 : 0.3)))) return;
    v->freq.v0 = hz(n);
    src(v, 0, up ? SAW : sub ? SINE : TRI, 1);
    if (up) sweep(v, t, 1100, 220, 0.08f, 0.7f);
    else if (!sub) flt(v, LP, 380, 1);
    if (up) env(&v->out, t, 0.6f, 0.004f, fminf(dur, 0.5f) + 0.4f);
    else env(&v->out, t, sub ? 0.6f : 0.5f, sub ? 0.015f : 0.01f, dur);
  }
  // the voices of regional styles and of the kaiju song
  else if (IS("bowed")) wind(c, n, t, dur, vel * 0.9f, SAW, 1400, 1.2f, 0.12f, 40, 22, 0);
  else if (IS("reed")) wind(c, n, t, dur, vel * 0.7f, SQR, 1300, 2.5f, 0.06f, 25, 12, 0);
  else if (IS("sax")) wind(c, n - 12, t, dur, vel * 0.9f, SAW, 1000, 0.9f, 0.04f, 30, 15, 0.01f);
  else if (IS("gaita")) {
    if (!sampler(c, "gaita", n, t, dur, vel * GAITA, 0.02f, 0.06f, 0, TONE)) wind(c, n, t, dur, vel * 0.9f, SAW, 1600, 1.8f, 0.01f, 0, 0, 0);
  } else if (IS("spanish")) {
    if (!sampler(c, "spanish", n, t, dur + 0.4f, vel * SPANISH, 0.003f, 0.15f, 0, TONE)) plk(c, n, t, vel * 1.4f, SAW, 2200, 0.6f);
  } else if (IS("pipes")) wind(c, n, t, dur, vel * 0.9f, SAW, 1600, 1.8f, 0.01f, 0, 0, 0);
  else if (IS("fife")) wind(c, n, t, dur, vel * 0.8f, TRI, 0, 0, 0.07f, 0, 10, 0.01f);
  else if (IS("shaku")) wind(c, n, t, dur, vel * 0.9f, SINE, 0, 0, 0.1f, 60, 15, 0.03f);
  else if (IS("drone")) wind(c, n, t, dur, vel, SAW, 700, 0.8f, 0.3f, 0, 0, 0);
  else if (IS("plucked")) plk(c, n, t, vel * 1.3f, SAW, 2600, 0.45f);
  else if (IS("zither")) plk(c, n, t, vel * 1.2f, TRI, 4000, 0.9f);
  else if (IS("riff")) plk(c, n, t, vel, SAW, 300 + 20000 * vel * vel, 0.25f);
  else if (IS("brass")) {
    if (!(v = duo(c, TONE, SAW, hz(n - 12), t, t + dur + 0.6, 6))) return;
    sweep(v, t, 250, 1500, 0.08f, 1);
    pev(&v->out, SET, t, 0, 0);
    pev(&v->out, LIN, t + 0.06, vel * 0.9f, 0);
    pev(&v->out, TGT, t + 0.06, vel * 0.6f, 0.3f);
    pev(&v->out, TGT, t + dur, 0, 0.1f);
  } else if (IS("strings")) {
    if (!(v = duo(c, BUS, SAW, hz(n), t, t + dur + 0.5, 10))) return;
    flt(v, LP, 900, 0.5f);
    pev(&v->out, SET, t, 0, 0);
    pev(&v->out, LIN, t + 0.03, vel, 0);
    pev(&v->out, TGT, t + 0.03, vel * 0.6f, 0.15f);
    pev(&v->out, TGT, t + dur, 0, 0.08f);
  } else if (IS("accordion")) {
    if (!(v = duo(c, TONE, SQR, hz(n), t, t + dur + 0.6, 12))) return;
    flt(v, LP, 1300, 0.7f);
    pev(&v->out, SET, t, 0, 0);
    pev(&v->out, LIN, t + 0.03, vel * 0.4f, 0);
    pev(&v->out, TGT, t + dur, 0, 0.08f);
  } else if (IS("guitarra")) {
    float ring = fmaxf(dur, 0.3f);
    if (!(v = nv(c.k, TONE, t, t + ring + 0.6))) return;
    v->freq.v0 = hz(n);
    src(v, 0, SAW, 1);
    sweep(v, t, 2800, hz(n) * 3, 0.15f, 1);
    v->tremHz = 11, v->tremD = 0.45f;
    env(&v->out, t, vel * 2.2f, 0.002f, ring + 0.3f);
  } else if (IS("vox")) {
    if (!(v = nv(c.k, TONE, t, t + dur + 0.5))) return;
    v->freq.v0 = hz(n), v->par = 1;
    src(v, 0, SAW, 1);
    pev(&v->det, SET, t, -30, 0);
    pev(&v->det, LIN, t + 0.08, 0, 0);
    v->vibHz = 5.5f;
    pev(&v->vib, SET, t, 0, 0);
    pev(&v->vib, LIN, t + fminf(dur, 0.5f), 25, 0);
    flt(v, BP, 700, 5);
    flt(v, BP, 1150, 6);
    pev(&v->out, SET, t, 0, 0);
    pev(&v->out, LIN, t + 0.08, vel * 1.6f, 0);
    pev(&v->out, TGT, t + dur, 0, 0.1f);
  } else if (IS("twang")) plk(c, n, t, vel * 1.1f, SQR, 4500, 0.35f);
  else if (IS("steel")) wind(c, n, t, dur, vel * 0.9f, TRI, 0, 0, 0.3f, 120, 8, 0);
  else if (IS("santur")) fmv(c, n, t, fminf(dur, 0.8f), vel * 0.9f, 2, 1.5f, 0.08f);
  else if (IS("piano")) fmv(c, n, t, dur, vel * 1.3f, 1, 3.5f, 0.2f);
  else if (IS("throat")) {
    float f = hz(n - 12);
    if (!(v = nv(c.k, TONE, t, t + dur + 0.5))) return;
    v->freq.v0 = f, v->par = 1;
    src(v, 0, SAW, 1);
    flt(v, LP, 400, 1);
    flt(v, BP, f * 6, 12);
    pev(&v->out, SET, t, 0, 0);
    pev(&v->out, LIN, t + 0.3, vel * 0.5f, 0);
    pev(&v->out, TGT, t + dur, 0, 0.06f);
  } else if (IS("timpani")) { // (note, time, length)
    if (!(v = nv(c.k, BUS, t, t + 2))) return;
    v->freq.v0 = hz(n + 12);
    src(v, 0, SINE, 1);
    env(&v->out, t, 0.4f, 0.004f, 1.4f);
    hit(c, t, 0.12f, LP, 600, 0.25f, 0.002f);
  } else if (IS("frame")) thump(c, T, 110, 65, 0.08f, 0.3f * a[1], 0.3f), hit(c, T, 0.05f, BP, 800, 0.08f * a[1], 0.002f);
  else if (IS("goblet")) thump(c, T, 330, 260, 0.04f, 0.3f * a[1], 0.15f), hit(c, T, 0.03f, HP, 3000, 0.12f * a[1], 0.002f);
  else if (IS("taiko")) thump(c, T, 140, 70, 0.1f, 0.4f * a[1], 0.4f), hit(c, T, 0.1f, BP, 500, 0.1f * a[1], 0.002f);
  else if (IS("jingles")) hit(c, T, 0.2f, HP, 7500, 0.08f * a[1], 0.004f), hit(c, T + 0.025, 0.12f, HP, 9000, 0.05f * a[1], 0.002f);
  else if (IS("castanets")) hit(c, T, 0.015f, BP, 3500, 0.3f * a[1], 0.002f), hit(c, T + 0.028, 0.015f, BP, 3800, 0.22f * a[1], 0.002f);
  else if (IS("palmas")) {
    for (int i = 0; i < 3; i++) hit(c, T + i * 0.007, 0.015f, BP, 2000, 0.14f * a[1], 0.002f);
    hit(c, T + 0.02, 0.09f, BP, 1700, 0.1f * a[1], 0.002f);
  } else if (IS("tamboril")) hit(c, T, 0.12f, BP, 2300, 0.26f * a[1], 0.002f), thump(c, T, 260, 220, 0.03f, 0.18f * a[1], 0.1f);
  else if (IS("triangle")) ping(c, 4200, T, 0.5f, 0.02f * a[1], SINE);
  else if (IS("scrape")) hit(c, T, 0.07f, BP, 3200, 0.12f * a[1], 0.03f);
  else if (IS("gong"))
    ping(c, 98, T, 2.5f, 0.3f * a[1], SINE), ping(c, 98 * 2.76f, T, 1.5f, 0.1f * a[1], SINE),
        hit(c, T, 1.8f, BP, 1200, 0.12f * a[1], 0.01f);
  else if (IS("bombo")) thump(c, T, 100, 55, 0.08f, 0.5f * a[1], 0.35f), hit(c, T, 0.03f, LP, 600, 0.15f * a[1], 0.002f);
  else if (IS("bigdrum")) thump(c, T, 85, 38, 0.25f, 0.8f * a[1], 0.9f), hit(c, T, 0.25f, LP, 300, 0.35f * a[1], 0.002f);
  // drums: (time, velocity)
  else if (IS("kick")) kick(c, T, a[1]);
  else if (IS("softKick")) kick(c, T, 0.6f * a[1]);
  else if (IS("snare")) hit(c, T, 0.18f, BP, 1700, 0.32f * a[1], 0.002f);
  else if (IS("hat")) hit(c, T, 0.04f, HP, 7000, 0.09f * a[1], 0.002f);
  else if (IS("open")) hit(c, T, 0.22f, HP, 6000, 0.06f * a[1], 0.002f);
  else if (IS("brush")) hit(c, T, 0.3f, BP, 2800, 0.2f * a[1], 0.03f);
  else if (IS("ride")) hit(c, T, 0.5f, BP, 7500, 0.08f * a[1], 0.002f), ping(c, 3700, T, 0.3f, 0.012f * a[1], SQR);
  else if (IS("tick")) ping(c, 2400, T, 0.02f, 0.2f * a[1], SINE);
  else if (IS("tock")) ping(c, 1500, T, 0.03f, 0.25f * a[1], SINE);
  else if (IS("rim")) hit(c, T, 0.03f, BP, 2200, 0.35f * a[1], 0.002f), ping(c, 1800, T, 0.015f, 0.06f * a[1], SQR);
  else if (IS("clap")) {
    for (int i = 0; i < 3; i++) hit(c, T + i * 0.011, 0.02f, BP, 1200, 0.18f * a[1], 0.002f);
    hit(c, T + 0.03, 0.15f, BP, 1100, 0.14f * a[1], 0.002f);
  } else if (IS("shaker")) hit(c, T, 0.07f, HP, 5500, 0.08f * a[1], 0.015f);
  // the place: (time, ...)
  else if (IS("chirp")) {
    int k = 2 + (int)(rnd() * 3), up = rnd() < 0.5f;
    float f = 2600 + rnd() * 2400;
    for (int i = 0; i < k; i++) {
      double at = T + i * (0.07 + rnd() * 0.03);
      if (!(v = nv(c.k, AMB, at, at + 0.07))) return;
      v->nowob = 1;
      src(v, 0, SINE, 1);
      pev(&v->freq, SET, at, f * (up ? 0.85f : 1.15f), 0);
      pev(&v->freq, EXP, at + 0.05, f, 0);
      pev(&v->out, SET, at, 0, 0);
      pev(&v->out, LIN, at + 0.01, 0.018f, 0);
      pev(&v->out, EXP, at + 0.06, 0.0001f, 0);
    }
  } else if (IS("trill")) {
    if (!(v = nv(c.k, AMB, T, T + 0.15))) return;
    v->nowob = 1, v->freq.v0 = 4300 + rnd() * 600;
    src(v, 0, SINE, 1);
    pev(&v->out, SET, T, 0, 0);
    for (int i = 0; i < 3; i++) {
      pev(&v->out, SET, T + i * 0.045, 0.008f, 0);
      pev(&v->out, SET, T + i * 0.045 + 0.018, 0, 0);
    }
  } else if (IS("drop")) {
    float f = 1800 + rnd() * 2600;
    if (!(v = nv(c.k, AMB, T, T + 0.08))) return;
    v->nowob = 1;
    src(v, 0, SINE, 1);
    pev(&v->freq, SET, T, f, 0);
    pev(&v->freq, EXP, T + 0.05, f * 0.7f, 0);
    pev(&v->out, SET, T, 0, 0);
    pev(&v->out, LIN, T + 0.003, a[1], 0);
    pev(&v->out, EXP, T + 0.07, 0.0001f, 0);
  } else if (IS("thunder")) {
    int near = a[1] > 0;
    float len = 4 + rnd() * 3;
    if (!(v = nv(c.k, AMB, T, T + len + 0.1))) return;
    src(v, 0, NOISE, 1);
    Flt *f = flt(v, LP, near ? 900 : 260, 1);
    pev(&f->f, SET, T, near ? 900 : 260, 0);
    pev(&f->f, EXP, T + len, 90, 0);
    pev(&v->out, SET, T, 0, 0);
    pev(&v->out, LIN, T + (near ? 0.05 : 0.6), near ? 2.2f : 1.6f, 0);
    pev(&v->out, EXP, T + len, 0.0001f, 0);
  } else if (IS("train")) {
    int cars = 5 + (int)(rnd() * 5);
    float gap = 0.5f + rnd() * 0.25f, len = cars * gap + 2;
    noisev(c, T, LP, 220, 0.7f, 0.9f, len * 0.45f, len, 120);
    for (int k = 0; k < cars; k++)
      for (int b = 0; b < 2; b++) {
        double at = T + 1 + k * gap + b * 0.13;
        float near = 1 - fabsf((k + 0.5f) / cars - 0.5f) * 1.4f;
        noisev(c, at, BP, 1500 + rnd() * 400, 1.2f, 0.35f * near, 0.003f, 0.05f, 0);
        noisev(c, at, LP, 300, 1, 0.5f * near, 0.003f, 0.08f, 0);
      }
  } else if (IS("voice")) { // someone talking: syllables of a low hum through two vowel bands
    float pitch = 100 + rnd() * 120, out = 0.5f + rnd() * 0.3f;
    double at = T;
    for (int k = 3 + (int)(rnd() * 5); k > 0; k--) {
      float len = 0.09f + rnd() * 0.16f;
      if (!(v = nv(c.k, AMB, at, at + len + 0.02))) return;
      v->nowob = 1, v->par = 1;
      src(v, 0, SAW, 1);
      pev(&v->freq, SET, at, pitch * (0.9f + rnd() * 0.25f), 0);
      pev(&v->freq, LIN, at + len, pitch * (0.85f + rnd() * 0.2f), 0);
      flt(v, BP, 300 + rnd() * 500, 6);
      flt(v, BP, 900 + rnd() * 1100, 6);
      pev(&v->out, SET, at, 0, 0);
      pev(&v->out, LIN, at + 0.03, 0.25f * out, 0);
      pev(&v->out, LIN, at + len, 0, 0);
      at += len + 0.03 + rnd() * 0.12;
    }
  }
#undef IS
}

// ---- rendering ----
static void voiceBlock(Voice *v, Song *s, double T) {
  double Te = T + BLK / SR, T0 = T;
  float *dst = v->dest >= LKEYS ? s->lg->in[v->dest - LKEYS]
             : v->dest == AMB ? s->amb : v->lane ? s->ln[v->lane][v->dest == BUS] : v->dest == TONE ? s->tone : s->bus;
  int i0 = v->t0 > T ? (int)ceil((v->t0 - T) * SR) : 0;
  if (i0 < BLK) {
    if (T < v->t0) T = v->t0; // a voice starting inside this block: its settings from its start, not before
    float cents = pat(&v->det, T);
    if (!v->nowob) cents += s->wobble * sinf(2 * (float)PI * s->lfoHz * (float)(T - s->start));
    if (v->vibHz) cents += pat(&v->vib, T) * sinf(2 * (float)PI * v->vibHz * (float)(T - v->t0));
    float f = pat(&v->freq, T) * exp2f(cents / 1200), inc[2], g0[2], g1[2];
    for (int k = 0; k < v->nsrc; k++) {
      Src *sr = &v->src[k];
      inc[k] = f * sr->ratio * (sr->cents ? exp2f(sr->cents / 1200) : 1) / SR;
      g0[k] = pat(&sr->gain, T), g1[k] = pat(&sr->gain, Te);
    }
    for (int k = 0; k < v->nflt; k++)
      if (v->flt[k].f.n) bqset(&v->flt[k].b, v->flt[k].type, pat(&v->flt[k].f, T), v->flt[k].q);
    float idx = v->fm ? pat(&v->idx, T) * exp2f(cents / 1200) / SR : 0, mInc = v->fmRatio * f / SR;
    float trem = v->tremHz ? 1 - v->tremD + v->tremD * sinf(2 * (float)PI * v->tremHz * (float)(T - v->t0)) : 1;
    float o0 = pat(&v->out, T) * trem, o1 = pat(&v->out, Te) * trem;
    for (int i = i0; i < BLK; i++) {
      float fr = (float)i / BLK, x = 0, late = -1;
      double Tn = T0 + i / SR;
      if (Tn < v->lagEnd) { // Chromium's first block (chromeStart): the first source's frequency and FM, late
        double tl = Tn - v->lag;
        late = pat(&v->freq, tl) / SR;
        if (v->fm && tl >= v->t0) late += pat(&v->idx, tl) / SR * sinf(2 * (float)PI * v->fmRatio * v->freq.v0 * (float)(tl - v->t0));
      }
      for (int k = 0; k < v->nsrc; k++) {
        Src *sr = &v->src[k];
        float y, dt = k || late < 0 ? inc[k] : late;
        if (v->fm && !k) { // the first source only
          if (late < 0) dt += idx * sinp(v->fmPh);
          v->fmPh += mInc, v->fmPh -= (int)v->fmPh;
        }
        // a deep FM swing takes the frequency below zero, and then the wave runs backwards, as in Web Audio.
        // Clamping it at 0 cut the downward half off and left the note sharp until the swing narrowed.
        float adt = fabsf(dt);
        switch (sr->wave) {
          case SINE: y = sinp(sr->ph); break;
          case TRI: y = sr->ph < 0.25f ? 4 * sr->ph : sr->ph < 0.75f ? 2 - 4 * sr->ph : 4 * sr->ph - 4; break;
          case SAW: {
            float p = sr->ph + 0.5f;
            p -= (int)p;
            y = 2 * p - 1 - blep(p, adt);
            break;
          }
          case SQR: {
            float p = sr->ph + 0.5f;
            p -= (int)p;
            y = (sr->ph < 0.5f ? 1 : -1) + blep(sr->ph, adt) - blep(p, adt);
            break;
          }
          case SMP: { // ph counts the sample's own samples; past its end it is silent
            const Smp *m = &SM[sr->smp];
            int j = (int)sr->ph, k = m->b && j + 1 >= m->b ? m->a : j + 1;
            if (j + 1 >= m->n) y = 0;
            else if (m->s16) y = (m->s16[j] + (m->s16[k] - m->s16[j]) * (sr->ph - j)) * (1 / 32768.0f);
            else y = m->pcm[j] + (m->pcm[k] - m->pcm[j]) * (sr->ph - j);
            break;
          }
          default: y = noise[sr->pos], sr->pos = (sr->pos + 1) % NN;
        }
        sr->ph += dt;
        if (sr->wave != SMP) sr->ph -= floorf(sr->ph); // into 0..1 either way
        else if (SM[sr->smp].b && sr->ph >= SM[sr->smp].b) sr->ph -= SM[sr->smp].b - SM[sr->smp].a;
        x += y * (g0[k] + (g1[k] - g0[k]) * fr);
      }
      if (v->par) x = bq(&v->flt[0].b, x) + bq(&v->flt[1].b, x);
      else
        for (int k = 0; k < v->nflt; k++) x = bq(&v->flt[k].b, x);
      dst[i] += x * (o0 + (o1 - o0) * fr);
    }
    // silent for good: past its envelope's last change and too quiet to hear
    if (Te > plast(&v->out) + 0.05 && fabsf(o1) < 1e-5f && v->out.n) v->on = 0;
  }
  if (Te >= v->t1) v->on = 0;
}

// the reverb: eight lines, each darkened and turned down, mixed into all the others (Householder); in goes
// into every line, and the sum of their outputs comes back. With mixed, in goes into half the lines turned over:
// fed and read alike, every line takes the one pattern the mixing turns over, which cancels the low notes.
static float fdn(Song *s, float in, int mixed) {
  float sum = 0, ry[8];
  for (int k = 0; k < 8; k++) ry[k] = bq(&s->rvf[k], s->rv[k][s->rvp[k]]) * s->rvg[k], sum += ry[k];
  for (int k = 0; k < 8; k++)
    s->rv[k][s->rvp[k]] = (mixed && k & 1 ? -in : in) + ry[k] - 0.25f * sum, s->rvp[k] = (s->rvp[k] + 1) % s->rvl[k];
  return sum;
}
static void fdnSetup(Song *s, float rt, float damp) {
  for (int k = 0; k < 8; k++) {
    int len = (int)lroundf(RV_MS[k] * SR / 1000);
    s->rvl[k] = len < 1 ? 1 : len > 4096 ? 4096 : len;
    s->rvg[k] = powf(10, -3 * RV_MS[k] / 1000 / rt);
    bqset(&s->rvf[k], LP, damp, -3.01f); // Butterworth: no peak, so the loop can never ring up
  }
}

// one block of a Lounge song's mix (LoungeSong's nodes, in the same order), added into out
static void loungeBlock(Song *s, double T, float *out) {
  Lounge *L = s->lg;
  double Te = T + BLK / SR;
  // the keys' auto-pan (2.6 Hz, 0.3 deep), its two sides averaged, since this engine plays in mono
  float p = 0.3f * sinf(2 * (float)PI * 2.6f * (float)(T - s->start + LFO0)), th = (p + 1) * (float)PI / 4;
  float pan = 0.55f * (cosf(th) + sinf(th)) / 2, d0 = pat(&L->duck, T), d1 = pat(&L->duck, Te);
  float f0 = pat(&s->fader, T), f1 = pat(&s->fader, Te);
  float wob = L->wobble * SR, i1 = 0.45f / SR, i2 = 6.3f / SR;
  for (int i = 0; i < BLK; i++) {
    float fr = (float)i / BLK, keys = L->in[0][i] * pan * (d0 + (d1 - d0) * fr), lead = L->in[1][i] * 0.4f;
    float bass = bq(&L->bassLp, L->in[2][i] * 0.75f), drums = bq(&L->drumLp, L->in[3][i] * 0.8f);
    float x = keys + lead + bass + drums + L->verb * fdn(s, (keys + 0.9f * lead + 0.25f * drums) * L->space * 0.7f, 1);
    // the tape: the WaveShaper's tanh curve (flat past -1 and 1), the warmth low-pass and the low cut
    x = tanhf(L->drive * fminf(1, fmaxf(-1, x))) / L->tdrive;
    L->wow[L->wpos] = bq(&L->tapeHp, bq(&L->tapeLp, x));
    // wow and flutter: the tape read 15 ms late, give or take two slow wobbles
    float dl = 0.015f * SR + wob * (0.0028f * sinp(L->ph[0]) + 0.00025f * sinp(L->ph[1])), rp = L->wpos - dl;
    L->ph[0] += i1, L->ph[1] += i2;
    L->ph[0] -= (int)L->ph[0], L->ph[1] -= (int)L->ph[1];
    if (rp < 0) rp += WOW;
    int j = (int)rp, j1 = (j + 1) % WOW;
    float y = L->wow[j] + (L->wow[j1] - L->wow[j]) * (rp - j);
    L->wpos = (L->wpos + 1) % WOW;
    // rain (a steady hush), crackle and the drops skip the tape
    y += bq(&L->rainLp, bq(&L->rainHp, noise[L->rainPos])) * L->rain * L->rain * 0.22f;
    y += bq(&L->crackHp, crackle[L->crackPos]) * L->crackle * 0.55f + L->in[4][i];
    L->rainPos = (L->rainPos + 1) % NN, L->crackPos = (L->crackPos + 1) % NC;
    // the recorded city joins after the compressor, as LoungeSong's amb does, so its highs stay
    out[i] += (comp(&L->comp, y) + L->in[5][i]) * 0.42f * (f0 + (f1 - f0) * fr); // 0.42: as loud as Clockscapes' engine
  }
}

static float shape(float x) { // the tape: the Player's WaveShaper curve, tanh(1.6 x) / tanh(1.6)
  if (x > 1) x = 1;
  if (x < -1) x = -1;
  return tanhf(1.6f * x) / 0.92166855f;
}

// one block of song k, added into out
static void songBlock(int k, Song *s, double T, float *out) {
  double Te = T + BLK / SR;
  Ctx c = {k, s->start};
  // start the voices that begin in this block (the Player plans nothing past stopAt)
  while (s->next < s->nev && s->start + s->ev[s->next].t < Te) {
    if (s->start + s->ev[s->next].t < s->stopAt) play(c, &s->ev[s->next]);
    s->next++;
  }
  memset(s->tone, 0, sizeof s->tone), memset(s->bus, 0, sizeof s->bus);
  memset(s->amb, 0, sizeof s->amb), memset(s->direct, 0, sizeof s->direct);
  if (s->lanes) memset(s->ln, 0, sizeof s->ln);
  if (s->lg) memset(s->lg->in, 0, sizeof s->lg->in);
  for (int i = 0; i < MAXV; i++)
    if (V[i].on && V[i].song == k) voiceBlock(&V[i], s, T);
  if (s->lg) return loungeBlock(s, T, out);
  // the lanes' low-passes (their frequencies worked out once a block, as the voices' are), then the phaser
  for (int l = 0; l < LANES; l++) {
    float f = pat(&s->lhz[l], T);
    if (fabsf(f - s->lnHz[l]) > 0.001f * f) {
      s->lnHz[l] = f;
      if (!l) bqset(&s->tape, LP, f, 0.4f);
      else bqset(&s->lf[l][0], LP, f, 0), bqset(&s->lf[l][1], LP, f, 0);
    }
  }
  for (int l = 1; l < LANES; l++)
    if (s->lanes >> l & 1)
      for (int i = 0; i < BLK; i++) {
        float x = bq(&s->lf[l][0], s->ln[l][0][i]);
        if (l == 4 && s->phHz) {
          float w = x;
          for (int a = 0; a < 2; a++) w = bq(&s->ap[a], w);
          x = 0.5f * (x + w);
        }
        s->tone[i] += x, s->bus[i] += bq(&s->lf[l][1], s->ln[l][1][i]);
      }
  if (s->phHz) {
    float f = PH_HZ + PH_DEPTH * sinf(2 * (float)PI * s->phHz * (float)(T - s->start));
    for (int a = 0; a < 2; a++) bqset(&s->ap[a], AP, f, PH_Q);
  }
  // the beds: vinyl straight to the fader, the others into the muffled sounds of the place
  for (int b = 0; b < s->nbed; b++) {
    Bed *d = &s->bed[b];
    float g = d->gain * (1 + d->swell * sinf(2 * (float)PI * d->hz * (float)(T - s->start)));
    float *buf = d->buf ? vinyl : noise, *to = d->fader ? s->direct : s->amb;
    int len = d->buf ? NV : NN;
    for (int i = 0; i < BLK; i++) to[i] += bq(&d->f, buf[d->pos]) * g, d->pos = (d->pos + 1) % len;
  }
  float f0 = pat(&s->fader, T), f1 = pat(&s->fader, Te);
  for (int i = 0; i < BLK; i++) {
    // the echo: a delay fed back through a dark low-pass, its output into the bus
    float back = bq(&s->dark, s->dl[(s->dpos + 2 * (int)SR - s->dlen) % (2 * (int)SR)]);
    s->dl[s->dpos] = s->send * s->tone[i] + s->fb * back;
    s->dpos = (s->dpos + 1) % (2 * (int)SR);
    float sum = fdn(s, RV_SEND * s->tone[i], 0);
    float bus = (s->bus[i] + s->tone[i] + back + RV_OUT * sum) * 0.8f * s->level;
    float y = bq(&s->tape, shape(bus)) * 0.8f + bq(&s->muffle, s->amb[i]) + s->direct[i];
    out[i] += y * (f0 + (f1 - f0) * (float)i / BLK);
  }
}

// ---- commands from the page (any thread) ----
enum { C_START, C_FADE, C_STOP, C_NOTE };
typedef struct { int kind, id; float delay, secs; Song *song; Ev ev; } Cmd; // ev: a note added to a song (C_NOTE)
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static Cmd cmds[MAXCMD];
static int ncmd;
static Song *dead[MAXS * 4];
static int ndead;

static void push(Cmd c) {
  pthread_mutex_lock(&lock);
  for (int i = 0; i < ndead; i++) free(dead[i]->ev), free(dead[i]->dl), free(dead[i]->lg), free(dead[i]);
  ndead = 0;
  if (ncmd < MAXCMD) cmds[ncmd++] = c;
  else if (c.song) free(c.song->ev), free(c.song->dl), free(c.song->lg), free(c.song);
  pthread_mutex_unlock(&lock);
}

static const char *NOTES[] = {"keys", "bell", "kalimba", "flute", "felt", "vibes", "horn", "pad", "rhodes", "wurli",
                              "musicbox", "marimba", "guitar", "whistle", "pluck", "nylon", "upright", "bass", "sub",
                              "bowed", "reed", "sax", "pipes", "fife", "shaku", "drone", "plucked", "zither", "riff",
                              "brass", "strings", "timpani", "accordion", "guitarra", "vox", "twang", "steel",
                              "santur", "throat", "piano", "gaita", "spanish", "grand", "organ"};
static int byTime(const void *a, const void *b) {
  double d = ((const Ev *)a)->t - ((const Ev *)b)->t;
  return d < 0 ? -1 : d > 0;
}
static void addBed(Song *s, int buf, int fader, int type, float freq, float gain, float swell, float period) {
  Bed *b = &s->bed[s->nbed++];
  b->buf = buf, b->fader = fader, b->gain = gain, b->swell = swell;
  b->hz = swell ? 1 / (period * (0.8f + rnd() * 0.4f)) : 0;
  b->pos = (int)(rnd() * 2 * SR) % (buf ? NV : NN);
  bqset(&b->f, type, freq, 1);
}

static int b64(int ch) {
  return ch >= 'A' && ch <= 'Z' ? ch - 'A' : ch >= 'a' && ch <= 'z' ? ch - 'a' + 26 : ch >= '0' && ch <= '9' ? ch - '0' + 52
       : ch == '+' ? 62 : ch == '/' ? 63 : -1;
}
// "@smp name root loopStart loopEnd base64": one recorded note, decoded the first time and kept for good
static void loadSample(const char *p) {
  Smp m = {.rate = 11025};
  int k = 0;
  if (sscanf(p, "%11s %f %d %d %n", m.name, &m.root, &m.a, &m.b, &k) < 4 || !k) return;
  pthread_mutex_lock(&lock);
  int have = nsm == MAXSMP;
  for (int i = 0; i < nsm; i++) have |= !strcmp(SM[i].name, m.name) && SM[i].root == m.root;
  pthread_mutex_unlock(&lock);
  if (have) return;
  p += k;
  size_t len = strcspn(p, "\n");
  if (!(m.pcm = malloc((len / 4 * 3 + 3) * sizeof(float)))) return;
  unsigned acc = 0;
  for (size_t i = 0, bits = 0; i < len; i++) {
    int d = b64((unsigned char)p[i]);
    if (d < 0) continue;
    acc = acc << 6 | d, bits += 6;
    if (bits >= 8) bits -= 8, m.pcm[m.n++] = ulaw(acc >> bits & 0xFF);
  }
  if (m.b > m.n || m.a >= m.b) m.a = m.b = 0;
  // filled in before it is counted: the audio thread only reads the first nsm
  pthread_mutex_lock(&lock);
  if (nsm < MAXSMP) SM[nsm++] = m;
  else free(m.pcm);
  pthread_mutex_unlock(&lock);
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_INFO, "lofi", "sample %s %.2f: %d samples", m.name, m.root, m.n);
#endif
}

// One of Lo-fi Lounge's recordings, as 16-bit sound at rate (the Android app decodes them from lounge/samples):
// copied and kept for good, under its file name, which the page's "lsmp" lines name.
void lofi_sample(const char *name, const int16_t *pcm, int n, int rate) {
  Smp m = {.rate = (float)rate, .n = n};
  snprintf(m.name, sizeof m.name, "%s", name);
  pthread_mutex_lock(&lock);
  int have = nsm == MAXSMP;
  for (int i = 0; i < nsm; i++) have |= !strcmp(SM[i].name, m.name);
  pthread_mutex_unlock(&lock);
  if (have || n < 2 || !(m.s16 = malloc(n * sizeof(int16_t)))) return;
  memcpy(m.s16, pcm, n * sizeof(int16_t));
  pthread_mutex_lock(&lock);
  if (nsm < MAXSMP) SM[nsm++] = m;
  else free(m.s16);
  pthread_mutex_unlock(&lock);
}
// the recording called name (with root, for the page's own), or -1
static int findSmp(const char *name, float root) {
  int k = -1;
  pthread_mutex_lock(&lock);
  for (int i = 0; i < nsm && k < 0; i++)
    if (!strcmp(SM[i].name, name) && (SM[i].s16 || SM[i].root == root)) k = i;
  pthread_mutex_unlock(&lock);
  return k;
}
// reads the numbers of a voice call after its name; a Lounge "lsmp" call starts with its recording's name and root
static void evArgs(const char *p, Ev *e) {
  char *end;
  e->smp = -1;
  if (!strcmp(e->name, "lsmp")) {
    char name[32];
    float root;
    int n = 0;
    if (sscanf(p, "%31s %f%n", name, &root, &n) != 2) return;
    e->smp = (int16_t)findSmp(name, root);
    p += n;
  }
  for (int i = 0; i < 6; i++) {
    while (*p == ' ') p++;
    if (*p == '\n' || !*p) break;
    e->a[i] = strtof(p, &end), p = end;
  }
  int note = 0;
  for (unsigned i = 0; i < sizeof NOTES / sizeof *NOTES; i++) note |= !strcmp(e->name, NOTES[i]);
  e->t = note ? e->a[1] : e->a[0];
}

/*
 * Starts a song: text is the page's NativeSong text, a first line of numbers (bpm, cutoff, level, echo send,
 * echo steps, echo feedback, wobble, wobble rate, crackle, places, crowd, rain, sea, wind, seconds, and with the
 * phaser on its rate and whether the water plays), then one voice call a line ("lane k" lines say which lane the
 * calls after them play in). It starts delay seconds from now and fades in over fade seconds.
 * A Lo-fi Lounge song (the page's NativeLounge) starts with "lounge" and its warmth, wobble, space, crackle, rain
 * and seconds instead, and its calls are the Lounge's ("lsmp", "lrhodes", "lkick", "ldrop").
 */
void lofi_start(int id, const char *text, float delay, float fade) {
  Song *s = calloc(1, sizeof *s);
  float h[17] = {0};
  const char *p = text;
  char *end;
  for (int i = 0; i < 17; i++) {
    while (*p == ' ') p++;
    if (*p == '\n' || !*p) break;
    h[i] = strtof(p, &end), p = end;
  }
  if (!strncmp(text, "lounge", 6)) {
    Lounge *L = s->lg = calloc(1, sizeof *L);
    float *k[] = {&L->warmth, &L->wobble, &L->space, &L->crackle, &L->rain, &h[14]}; // h[14]: its seconds
    for (p = text + 6; *p == ' '; p++) {}
    for (int i = 0; i < 6 && *p != '\n' && *p; i++) {
      *k[i] = strtof(p, &end), p = end;
      while (*p == ' ') p++;
    }
    L->drive = 1 + L->warmth * 2.5f, L->tdrive = tanhf(L->drive);
    bqset(&L->bassLp, LP, 650, 0.7f), bqset(&L->drumLp, LP, 7000, 0.7f);
    bqset(&L->tapeLp, LP, 900 + 15000 * powf(1 - L->warmth, 2.2f), 0.5f), bqset(&L->tapeHp, HP, 35, 0.7f);
    bqset(&L->rainHp, HP, 400, 0.7f), bqset(&L->rainLp, LP, 2600, 0.7f), bqset(&L->crackHp, HP, 900, 0.7f);
    L->duck.v0 = 1, L->verb = loungeVerb;
    L->ph[0] = 0.45f * LFO0, L->ph[1] = 6.3f * LFO0 - (int)(6.3f * LFO0);
    L->rainPos = (int)(rnd() * NN) % NN, L->crackPos = (int)(rnd() * NC) % NC;
    compInit(&L->comp, -18, 30, 3, 0.01f, 0.25f);
  }
  float sd = 60 / (h[0] > 0 ? h[0] : 80) / 4;
  s->id = id, s->cutoff = h[1], s->level = h[2] ? h[2] : 1, s->send = h[3], s->fb = h[5];
  s->wobble = h[6], s->lfoHz = h[7], s->crackle = h[8], s->places = h[9], s->crowd = h[10];
  s->rain = h[11], s->sea = h[12], s->wind = h[13], s->end = h[14], s->phHz = h[15], s->water = h[16];
  s->dlen = (int)(fminf(2, h[4] * sd) * SR);
  if (s->dlen < 1) s->dlen = 1;
  s->dl = calloc(2 * (int)SR, sizeof(float));
  int cap = 1024, lane = 0;
  s->ev = malloc(cap * sizeof(Ev));
  while ((p = strchr(p, '\n'))) {
    p++;
    Ev e = {0};
    int n = 0;
    if (sscanf(p, "%11s%n", e.name, &n) != 1) break;
    p += n;
    if (e.name[0] == '@') { // a sample the song uses, before its voice calls
      if (!strcmp(e.name, "@smp")) loadSample(p);
      if (!strcmp(e.name, "@kick") && sscanf(p, "%f %f", &s->kick[0], &s->kick[1]) == 2)
        s->kick[0] = fminf(fmaxf(s->kick[0], 0), 2), s->kick[1] = fminf(fmaxf(s->kick[1], 0.05f), 1);
      // "@use voice set gain ring tail lowpass shift drum bus"
      Use u = {0};
      int drum = 0, bus = 0;
      if (!strcmp(e.name, "@use") && s->nuse < 48 &&
          sscanf(p, "%11s %11s %f %f %f %f %f %d %d", u.voice, u.set, &u.gain, &u.ring, &u.tail, &u.lp, &u.shift, &drum, &bus) == 9)
        u.drum = (uint8_t)drum, u.bus = (uint8_t)bus, s->use[s->nuse++] = u;
      continue;
    }
    if (!strcmp(e.name, "lane")) { // the lane of the calls that follow
      lane = (int)strtol(p, &end, 10);
      if (lane < 0 || lane >= LANES) lane = 0;
      s->lanes |= 1 << lane;
      continue;
    }
    e.lane = (uint8_t)lane;
    evArgs(p, &e);
    if (s->nev == cap) s->ev = realloc(s->ev, (cap *= 2) * sizeof(Ev));
    s->ev[s->nev++] = e;
  }
  qsort(s->ev, s->nev, sizeof(Ev), byTime);
  bqset(&s->tape, LP, s->cutoff, 0.4f);
  s->lhz[0].v0 = s->lnHz[0] = s->cutoff;
  for (int l = 1; l < LANES; l++) {
    s->lhz[l].v0 = s->lnHz[l] = 20000;
    bqset(&s->lf[l][0], LP, 20000, 0), bqset(&s->lf[l][1], LP, 20000, 0);
  }
  for (int a = 0; a < 2; a++) bqset(&s->ap[a], AP, PH_HZ, PH_Q);
  bqset(&s->muffle, LP, 3200, 1);
  bqset(&s->dark, LP, 1500, 1);
  if (s->lg) fdnSetup(s, LRV_TIME, LRV_DAMP);
  else fdnSetup(s, RV_TIME, RV_DAMP);
  if (!s->lg) addBed(s, 1, 1, HP, 900, 0.25f * s->crackle, 0, 9);
  if (s->places && !s->lg) {
    if (s->crowd > 0) addBed(s, 0, 0, LP, 160, 0.13f * s->crowd, 0.3f, 17);
    if (s->rain > 0) addBed(s, 0, 0, BP, 2400, 0.12f * s->rain, 0, 9), addBed(s, 0, 0, LP, 420, 0.16f * s->rain * s->rain, 0, 9);
    if (s->sea) addBed(s, 0, 0, LP, 650, 0.07f, 0.9f, 8);
    if (s->wind > 0.15f) addBed(s, 0, 0, BP, 420, 0.05f * s->wind, 0.8f, 13);
    if (s->water && !(s->rain > 0))
      for (int w = 0; w < 3; w++) addBed(s, 0, 0, BP, WATER[w][0], WATER[w][1], WATER[w][2], WATER[w][3]);
  }
  push((Cmd){C_START, id, delay, fade, s});
}
// fades song id out over secs, starting delay seconds from now (Player.fadeOut)
void lofi_fade(int id, float delay, float secs) { push((Cmd){C_FADE, id, delay, secs, NULL}); }
void lofi_stop(int id) { push((Cmd){C_STOP, id, 0, 0, NULL}); }
void lofi_volume(float v) { volTarget = v; }
int lofi_idle(void) {
  pthread_mutex_lock(&lock);
  int busy = ncmd;
  for (int i = 0; i < MAXS; i++) busy |= S[i] != NULL;
  pthread_mutex_unlock(&lock);
  return !busy;
}

static void drop(int k) {
  for (int i = 0; i < MAXV; i++)
    if (V[i].song == k) V[i].on = 0;
  if (ndead < MAXS * 4) dead[ndead++] = S[k];
  S[k] = NULL;
}
static void apply(Cmd *c) {
  if (c->kind == C_START) {
    Song *s = c->song;
    int k = 0;
    while (k < MAXS && S[k]) k++;
    if (k == MAXS) { // too many: the oldest goes
      k = 0;
      drop(0);
    }
    s->start = now + c->delay;
    s->stopAt = s->start + s->end;
    pev(&s->fader, SET, s->start, 0, 0);
    pev(&s->fader, LIN, s->start + c->secs, 1, 0);
    S[k] = s;
    return;
  }
  for (int k = 0; k < MAXS; k++)
    if (S[k] && S[k]->id == c->id) {
      if (c->kind == C_STOP) return drop(k);
      if (c->kind == C_NOTE) return play((Ctx){k, S[k]->start}, &c->ev);
      Song *s = S[k];
      double at = now + c->delay;
      float v = pat(&s->fader, at);
      while (s->fader.n && s->fader.e[s->fader.n - 1].t >= at) s->fader.n--;
      pev(&s->fader, SET, at, v, 0);
      pev(&s->fader, LIN, at + c->secs, 0, 0);
      if (at + c->secs < s->stopAt) s->stopAt = at + c->secs;
    }
}

// Adds one call to song id while it plays, timed from the song's start (a tap on the buildings: NativeLounge.tap).
void lofi_note(int id, const char *line) {
  Cmd c = {C_NOTE, id};
  int n = 0;
  if (sscanf(line, "%11s%n", c.ev.name, &n) != 1) return;
  evArgs(line + n, &c.ev);
  push(c);
}
// How far song id has been played (rendered, which is a little ahead of what is heard), or -1 when it isn't
static double rendered; // now, as the last block saw it (read under the lock)
double lofi_pos(int id) {
  double at = -1;
  pthread_mutex_lock(&lock);
  for (int k = 0; k < MAXS; k++)
    if (S[k] && S[k]->id == id) at = rendered - S[k]->start;
  for (int i = 0; i < ncmd; i++) // started but not yet reached by the audio thread
    if (cmds[i].kind == C_START && cmds[i].id == id) at = -cmds[i].delay;
  pthread_mutex_unlock(&lock);
  return at;
}

// The music panel's tone (the page's musicIn): a low cut, a bass shelf at 120 Hz, a treble shelf at 3 kHz and
// a gain, over everything this engine plays. Off until the page first sends it.
static Bq tone[3], toneNext[3];
static float toneGain = 1, toneGainNext = 1;
static int toneOn, toneNew;
static void shelf(Bq *f, int high, float freq, float db) { // Web Audio's lowshelf and highshelf (slope 1)
  float A = powf(10, db / 40), w = 2 * (float)PI * freq / SR, cw = cosf(w), alpha = sinf(w) / 2 * sqrtf(2);
  float k2 = 2 * sqrtf(A) * alpha, ap = A + 1, am = A - 1, s = high ? 1 : -1;
  float a0 = ap - s * am * cw + k2;
  f->b0 = A * (ap + s * am * cw + k2) / a0;
  f->b1 = -2 * s * A * (am + s * ap * cw) / a0;
  f->b2 = A * (ap + s * am * cw - k2) / a0;
  f->a1 = 2 * s * (am - s * ap * cw) / a0;
  f->a2 = (ap - s * am * cw - k2) / a0;
}
void lofi_tone(float lowcut, float bass, float treble, float gain) {
  pthread_mutex_lock(&lock);
  bqset(&toneNext[0], HP, lowcut, 0.7f);
  shelf(&toneNext[1], 0, 120, bass);
  shelf(&toneNext[2], 1, 3000, treble);
  toneGainNext = powf(10, gain / 20), toneNew = 1;
  pthread_mutex_unlock(&lock);
}

void lofi_init(int rate) {
  SR = (float)rate;
  for (int i = 0; i <= TAB; i++) sintab[i] = sinf(2 * (float)PI * i / TAB);
  NN = 2 * rate, NV = 4 * rate, NC = 7 * rate;
  noise = malloc(NN * sizeof(float)), vinyl = malloc(NV * sizeof(float)), crackle = calloc(NC, sizeof(float));
  for (int i = 0; i < NN; i++) noise[i] = rnd() * 2 - 1;
  for (int i = 0; i < NV; i++) vinyl[i] = (rnd() * 2 - 1) * 0.012f + (rnd() < 0.0004f ? (rnd() - 0.5f) * 0.7f : 0);
  // LoungeSong.crackle: a faint hiss with a pop now and then, a tiny spike that rings for a few samples (the
  // random numbers are put back afterwards, so Clockscapes' songs come out the same as before it was here)
  uint32_t keep = seed;
  for (int i = 0; i < NC; i++) {
    crackle[i] += (rnd() * 2 - 1) * 0.006f;
    if (rnd() < 0.00035f) {
      float a = powf(rnd(), 2.5f) * (rnd() < 0.5f ? -1 : 1) * 0.9f;
      int len = 4 + (int)(rnd() * 30);
      for (int j = 0; j < len && i + j < NC; j++) crackle[i + j] += a * powf(0.7f, j) * (j % 2 ? -1 : 1);
    }
  }
  seed = keep;
  // the Lounge's reverb gain: its impulse response as strong as LoungeSong's convolver (whose noise impulse,
  // normalized as Chromium does, has an energy of 0.18 on each side: measured, see tools/lounge-check.js)
  Song *t = calloc(1, sizeof *t);
  fdnSetup(t, LRV_TIME, LRV_DAMP);
  double e = 0;
  for (int i = 0; i < 6 * rate; i++) {
    float y = fdn(t, i == 0, 1);
    e += y * y;
  }
  free(t);
  loungeVerb = (float)sqrt(0.18 / e);
}

// Renders frames of mono sound into out (frames a multiple of BLK). Called by the audio thread only.
void lofi_render(float *out, int frames) {
  pthread_mutex_lock(&lock);
  for (int i = 0; i < ncmd; i++) apply(&cmds[i]);
  ncmd = 0;
  for (int k = 0; k < MAXS; k++) // a song nobody stopped (the page went away) is dropped once it's over
    if (S[k] && now > S[k]->stopAt + 3) drop(k);
  if (toneNew) // new coefficients, keeping each filter's state
    for (int i = 0; i < 3; i++) {
      Bq *f = &tone[i], *g = &toneNext[i];
      f->b0 = g->b0, f->b1 = g->b1, f->b2 = g->b2, f->a1 = g->a1, f->a2 = g->a2;
    }
  if (toneNew) toneGain = toneGainNext, toneOn = 1, toneNew = 0;
  rendered = now;
  pthread_mutex_unlock(&lock);
  float smooth = 1 - expf(-BLK / (SR * 0.05f));
  for (int j = 0; j < frames; j += BLK) {
    float *o = out + j;
    memset(o, 0, BLK * sizeof(float));
    for (int k = 0; k < MAXS; k++)
      if (S[k] && now >= S[k]->start - BLK / SR) songBlock(k, S[k], now, o);
    vol += (volTarget - vol) * smooth;
    if (toneOn)
      for (int i = 0; i < BLK; i++) o[i] = bq(&tone[2], bq(&tone[1], bq(&tone[0], o[i]))) * toneGain;
    for (int i = 0; i < BLK; i++) {
      float y = o[i] * vol;
      o[i] = y > 1 ? 1 : y < -1 ? -1 : y;
    }
    now += BLK / SR;
  }
}

#ifdef __ANDROID__
#include <jni.h>
#define J(name) Java_io_github_utopick_clockscapes_NativeMusic_##name
JNIEXPORT void JNICALL J(setup)(JNIEnv *env, jobject o, jint rate) { lofi_init(rate); }
JNIEXPORT void JNICALL J(render)(JNIEnv *env, jobject o, jfloatArray buf, jint frames) {
  float *p = (*env)->GetPrimitiveArrayCritical(env, buf, NULL);
  lofi_render(p, frames);
  (*env)->ReleasePrimitiveArrayCritical(env, buf, p, 0);
}
JNIEXPORT void JNICALL J(start)(JNIEnv *env, jobject o, jint id, jstring text, jfloat delay, jfloat fade) {
  const char *t = (*env)->GetStringUTFChars(env, text, NULL);
  lofi_start(id, t, delay, fade);
  (*env)->ReleaseStringUTFChars(env, text, t);
}
JNIEXPORT void JNICALL J(fade)(JNIEnv *env, jobject o, jint id, jfloat delay, jfloat secs) { lofi_fade(id, delay, secs); }
JNIEXPORT void JNICALL J(stop)(JNIEnv *env, jobject o, jint id) { lofi_stop(id); }
JNIEXPORT void JNICALL J(volume)(JNIEnv *env, jobject o, jfloat v) { lofi_volume(v); }
JNIEXPORT jboolean JNICALL J(idle)(JNIEnv *env, jobject o) { return lofi_idle(); }
JNIEXPORT void JNICALL J(sample)(JNIEnv *env, jobject o, jstring name, jshortArray pcm, jint rate) {
  const char *n = (*env)->GetStringUTFChars(env, name, NULL);
  jshort *p = (*env)->GetShortArrayElements(env, pcm, NULL);
  lofi_sample(n, p, (*env)->GetArrayLength(env, pcm), rate);
  (*env)->ReleaseShortArrayElements(env, pcm, p, JNI_ABORT);
  (*env)->ReleaseStringUTFChars(env, name, n);
}
JNIEXPORT void JNICALL J(note)(JNIEnv *env, jobject o, jint id, jstring text) {
  const char *t = (*env)->GetStringUTFChars(env, text, NULL);
  lofi_note(id, t);
  (*env)->ReleaseStringUTFChars(env, text, t);
}
JNIEXPORT jdouble JNICALL J(pos)(JNIEnv *env, jobject o, jint id) { return lofi_pos(id); }
JNIEXPORT void JNICALL J(tone)(JNIEnv *env, jobject o, jfloat lowcut, jfloat bass, jfloat treble, jfloat gain) {
  lofi_tone(lowcut, bass, treble, gain);
}
#endif

#ifdef LOFI_CLI
// lofi song.txt out.wav seconds [volume] [fade-in]: renders a song file to a 48 kHz mono WAV, for tests on a computer
int main(int argc, char **argv) {
  if (argc < 4) return fprintf(stderr, "usage: lofi song.txt out.wav seconds [volume]\n"), 1;
  FILE *f = fopen(argv[1], "rb");
  if (!f) return perror(argv[1]), 1;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  rewind(f);
  char *text = calloc(n + 1, 1);
  fread(text, 1, n, f);
  fclose(f);
  lofi_init(48000);
  lofi_volume(argc > 4 ? (float)atof(argv[4]) : 1);
  vol = volTarget;
  lofi_start(1, text, 0, argc > 5 ? (float)atof(argv[5]) : 3);
  int frames = (int)(atof(argv[3]) * 48000) / BLK * BLK;
  float *pcm = malloc(frames * sizeof(float));
  for (int i = 0; i < frames; i += 1024) lofi_render(pcm + i, frames - i < 1024 ? frames - i : 1024);
  FILE *w = fopen(argv[2], "wb");
  uint32_t bytes = frames * 4, hdr[] = {0x46464952, 36 + bytes, 0x45564157, 0x20746d66, 16, 0x00010003, 48000, 192000, 0x00200004, 0x61746164, bytes};
  fwrite(hdr, sizeof hdr, 1, w);
  fwrite(pcm, 4, frames, w);
  fclose(w);
  return 0;
}
#endif
