# To do

## Recorded city sounds on Android

In a browser the Lo-fi Lounge plays the city's sounds from field recordings (`loungePlaces`, `LoungeSong.ambience`,
`lounge/samples/amb*`). The Android app (`NativeLounge`) still plays the synthesized ones, because `lofi.c`'s `lsmp`
only sends a recording to the music's four parts (0 keys, 1 lead, 2 bass, 3 drums), and all of them go through the
tape's warmth low-pass (about 2 kHz at the default warmth), which would take the birds and crickets away.

The app's page and `lofi.c` ship together in the APK (`www/` assets), so no check for older apps is needed.

1. `native/lofi.c`, `lsmp`: accept part 4 (`part > 3` becomes `part > 4`). Part 4 is `LDROPS`, `L->in[4]`, which the
   Lounge mix adds after the tape, straight into the compressor, as the browser's `this.amb` does.
2. `NativeLounge.schedule` in `src/app.html`:
   - Compute `loungePlaces(LOFI.song(seed, mood), seed, len)` when the sound set is the Lounge's own.
   - Add its sets' files to the `ClockscapesAndroid.loungeSamples` list.
   - Write one `lsmp` line a piece: the file of take % zones, root 0, the piece's time (a negative start can't
     skip into a file here, so drop or shift the first piece), its speed, a duration of the file's length, its
     gain, a release of 0.1 and part 4.
   - Play the synthesized `NativeSong` place only when they're missing.
3. Rebuild the WebAssembly copy of the engine, which browsers use for the old engine and which
   `tests/music.test.js` checks against `lofi.c`: `sh tools/lofi-wasm.sh` on the Mac (`brew install emscripten`),
   then `tools/build.py`.
4. Check the native voices: `MAXV` is 256 for all songs, and the ambience adds up to about seven long voices at once.
5. Build the APK and listen on the phone; update the "city's sounds, recorded" row in `docs/MANUAL.md`.

## Open ideas

- Recorded percussion for Lisbon and Buenos Aires (`reg_perc.py`, `perc_cut.py`, as for the other regions).
- A real bandoneón or accordion, and more regional melody instruments. Free CC0 sources: FreePats (harp, button
  accordion, ukulele) and more VCSL folders. Cutting single notes out of AI recordings doesn't work: they came out
  dissonant.
- Celtic swing: styles are capped at 0.2 swing since the lo-fi recipe.
- Using Magenta (MusicRNN, MusicVAE) to write MIDI phrases for the Lounge.
