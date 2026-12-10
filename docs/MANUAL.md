# Clockscapes manual

This manual is for anyone who wants to run, change or fix Clockscapes. You only need a terminal and a browser. The [README](../README.md) covers using the app.

## 1. What you have

Clockscapes is a web page that draws one pixel-art city per time zone, with a clock on top. The app people get is one file, `index.html`, holding the HTML, the CSS and the JavaScript, with no framework and no dependency to install. Two small extra files make it installable and usable offline.

You don't edit `index.html` itself, though. Half of it is the drawings of famous landmarks, so those live in `landmarks/`, one small file per batch of cities, and the rest of the page lives in `src/app.html`. `python3 tools/build.py` joins them back into `index.html`, which is committed, so the website and the Android build use it as it is.

| File | What it is |
|---|---|
| `index.html` | The whole app: page, styles, drawing code, music, settings. Built by `tools/build.py`, so don't edit it by hand |
| `src/app.html` | The page you edit: everything except the one-off landmark drawings |
| `landmarks/` | The one-off landmark drawings, one file per batch (`b01.js`, `spain-a.js`...). Each holds the `case` blocks that go between that batch's two marker lines in `cityLandmark` |
| `tools/build.py` | Joins `src/app.html` and `landmarks/` into `index.html`. `--check` says whether `index.html` is up to date |
| `sw.js` | The service worker, which keeps a copy of the app so it opens offline |
| `manifest.webmanifest` | Name, icons and colours used when the app is installed |
| `icons/` | App icons (192 and 512 pixels) |
| `img/` | Pictures for the README only, not used by the app |
| `tests/music.test.js` | Tests for the music writer |
| `android/` | The Android app for phones, tablets, TVs and cars, which shows the same `index.html` in a web view |
| `native/` | The native music engine (`lofi.c`), used by the Android app and, built to WebAssembly by `tools/lofi-wasm.sh`, by the page |
| `.github/workflows/android.yml` | Builds the APKs on GitHub on every push to `main` |

Everything lives on the one `main` branch. GitHub Pages publishes it as it is, so whatever is on `main` is live at https://utopick.github.io/clockscapes/, and each push also builds the Android APKs (Actions, then Android APK, then the run's Artifacts).

## 2. How the parts fit

![How the parts fit: opening index.html registers the sw.js offline copy, saves settings in IndexedDB, asks Open-Meteo for weather every 10 minutes, makes one Column per city and plays the lofi music script](diagrams/clockscapes-parts.svg)

Inside `index.html` the script is split into sections, each starting with a `// ==== Name ====` comment. Search for those headers to jump around.

| Section header | What lives there |
|---|---|
| `Config` | Default settings and `CITY_ATLAS`, the list of about 3,000 cities with their populations |
| `Astronomy` and `Lighting palette` | Sun and moon position (`skyPos`, `sunPos`, `moonPos`), the `CONSTELLATIONS` table, and the sky colours for each sun height |
| `Weather` | Talking to Open-Meteo and caching the answer |
| `Scene building blocks` | Buildings, streets, water, lamps, trees |
| `Festivities` | Local and national holidays (`FESTIVALS`) and the date rules that find them |
| `Atlas cities` and `Landmarks` | City colours, the landmarks of each city (`CITY_LANDMARKS`) and how each landmark is drawn (`cityLandmark`) |
| `Mountains on the horizon` | Far ranges (`MOUNTAINS`) and famous single peaks (`PEAKS`) |
| `Scene life` | Planes, birds, boats, trains, cars, bikes, people and dogs, and how busy the streets are at each hour |
| `Encounters` | The giant monsters |
| `City events` | Real events at their local time, such as Austin's bats or the Eiffel Tower's sparkle (`EVENTS`, `CITY_EVENTS`) |
| `Alarms` | Alarm messages, trucks, marches, banner planes and the arpeggio |
| `Music` | Picking songs from your clocks (the song writer itself is `<script id="lofi">`) |
| `Column renderer` | `class Column`, which turns one city into a picture |
| `App` | Start-up, keys, gestures and the settings panel |

The comment at the top of the script explains the short names used everywhere: `g` is the canvas being drawn on and `e` is the scene's "environment" (its size, ground line, colours and random numbers).

This is how a single clock is drawn:

![How a single clock is drawn: Column created, resize picks the layout and pixel size, build draws the still sky and city, and frame draws the moving layers 15 times a second, calling build again on each new minute or new weather](diagrams/clockscapes-column.svg)

So far you have seen that the app is one file in named sections, and that each clock is a `Column` that builds a still picture once a minute and draws the moving things on top of it. Next, get it running.

## 3. Tutorial: run it and change it

You need Python 3 (already on macOS and most Linux) and a browser. Node is only needed for the tests.

1. Get the code and go into it:
   ```sh
   git clone https://github.com/utopick/clockscapes.git
   cd clockscapes
   ```
2. Start a small web server in that folder:
   ```sh
   python3 -m http.server 8000     # serves this folder at http://localhost:8000
   ```
3. Open http://localhost:8000 and you should see three clocks (Barcelona, New York and Sydney).
4. Try a fake night with rain by opening http://localhost:8000/?alt=-20&wx=rain. The `alt` value is the sun's height in degrees, so a negative number means night.
5. Make a change. Open `src/app.html`, search for `DEFAULT_CONFIG` and change `"Barcelona"` in the first `zones` entry to `"Barna"`.
6. Run `python3 tools/build.py` to rebuild `index.html`, then open the page in a private window (saved settings would otherwise win over the defaults) and the first clock now says Barna.
7. Undo the change with `git checkout src/app.html index.html`.

You can also open `index.html` straight from the disk, but the offline copy and the install button only work when the page comes from a web server.

## 4. Everyday commands

```sh
python3 -m http.server 8000                         # run it locally at http://localhost:8000
python3 tools/build.py                              # rebuild index.html after editing src/app.html or landmarks/
python3 tools/build.py --check                      # is index.html up to date? (the APK build runs this too)
node --test tests/music.test.js                     # test the music writer and the version (34 tests, about 10 seconds)
npx -y prettier@3 --print-width 110 --write index.html   # format the built page, then run tools/build.py --split to carry it back to the sources
npx -y prettier@3 --print-width 110 --check index.html   # check the format without changing it
git push origin main                                # publish: GitHub Pages rebuilds in about a minute
```

The Google Play copy is a release bundle (`.aab`) signed with the Play upload key, which is kept outside the repository. The build finds it through the Gradle property `clockscapesUpload` in your own `~/.gradle/gradle.properties`, which names a file holding `storeFile=`, `password=` and `alias=upload`. Without that property the bundle is built unsigned. Before each upload, raise `versionCode` and `versionName` in `android/app/build.gradle.kts` and `APP_VERSION` in `index.html` (a test checks the two names match), then build it:

```sh
gradle -p android bundleWeatherRelease              # the Play bundle, in android/app/build/outputs/bundle/weatherRelease/
```

Handy addresses for trying things without waiting for the right time or weather:

| Address ending | What you see |
|---|---|
| `?alt=-10` | The sun 10° below the horizon, so dusk |
| `?wx=snow&i=0.9` | Heavy snow. Other weathers are `clear`, `partly`, `cloudy`, `fog`, `rain`, `drizzle`, `freezing`, `thunder`, `hail`, `grains`, `haze`, `dust`, `smoke`, `rainbow` and `aurora` (the list is `WX_TESTS`) |
| `?layout=rows` or `?layout=columns` | Forces the phone or the desktop layout |
| `?alarm=Hello there` | Shows that alarm message right away (`&style=trucks`, `march` or `planes` to choose) |
| `?enc=0` | Plays a monster encounter: 0 kaiju, 1 mecha, 2 turtle, 3 pterosaur, 4 spiked lizard, 5 three-headed dragon, 6 rose plant, 7 moth |
| `?fx=crt`, `?fx=dmg` and the other names in `FILTER_NAMES` | Shows a screen filter without saving it |
| `?fest=La Mercè` | A festival banner plane crosses every clock now, every 30 seconds |
| `?event=sparkle` | Shows that city event now (a name in `EVENTS`) in the clocks whose city has it. E three times steps through them instead |

## 5. Where to fix things

| If you want to change… | Look in… | Watch out for… |
|---|---|---|
| The cities you can pick | `CITY_ATLAS` in the `Config` section | Each row is `[id, label, country code, lat, lon, time zone, style, art, capital]`. Never rename an `id`, because saved settings point to it |
| A city's landmarks | `CITY_LANDMARKS`, and `cityLandmark` for how a kind is drawn (its one-off cases are in `landmarks/`, then run `tools/build.py`) | Only draw a city's real sights, one or two of them; a city with no famous sight keeps the generic skyline, which grows with its population |
| Mountains behind a city | `MOUNTAINS` (ranges) and `PEAKS` (single famous peaks) | Only add mountains you can really see from the city |
| Trees in a city | `FLORA_OVERRIDES` and `cityFlora`, with the seasons in `plantKind` and `leafSeason` | Trees follow the climate, so palms stay out of Oslo. Away from the tropics they are bare in winter, blossom in spring and turn in autumn, flipped in the southern hemisphere |
| The ground (street, park, railway, water) | `ground` and `street` | Every city calls `ground`, so the bands line up when clocks stand side by side. Don't give one city its own street |
| Cars, trucks, police cars, taxis | `VEHICLE_MIX` and `VEHICLE_HALF` in `Scene life`, drawn in `drawGroundLife` | The chances add up to 100. Each car rolls a new kind every time it crosses the screen |
| Boats | `BOAT_MIX` and the boat loop in `drawGroundLife` | The chances add up to 100. Boats only appear where the scene has water |
| Trains | `TRAIN_KINDS` (looks and speed), `TRAIN_LINES` (which country runs which trains), `railway` (the track, wires and station) and `drawTrain` | Inland cities have a railway in the bottom band. Capitals and big metro cities also get overhead wires and a station where passenger trains stop. Coastal cities in `TRAIN_LINES` get a raised line instead |
| How busy the streets are | `busyness` and `CROWDS` in `Scene life` | `busyness` uses the city's local weekday and hour. `CROWDS` turns the city's population into one of four levels (few people, more people, crowded, super crowded), and both multiply the cars and walkers of a normal hour |
| The list of cities | `CITY_ATLAS`, built with `tools/atlas/build.py` | Never rename an id, because saved settings point to it. The last field of a row is the population. The scripts read GeoNames and Natural Earth files you download yourself, and their README says how |
| Holidays and festivals | `FESTIVALS` in `Festivities` | Rules look like `"07-14"`, `"03-15+4"` (and 4 more days), `"E-47"` (days from Easter) or `"11/4/Thu"` (fourth Thursday). The dates of Lunar New Year (`LUNAR_NEW_YEAR`), Diwali (`DIWALI`) and Eid (`EID`, in `City events`) follow the moon and end in 2030, so add the next years before then |
| City events | `EVENTS` and `CITY_EVENTS` in `City events` | An event says when it happens (months, weekdays, a festival-style date rule, hours, set times or every N minutes, the sun's height) and how it shows: a `draw` function in the `back`, `front` or `street` layer, a `life` function that changes the traffic, or `freeze`. `also` gives it parts in other layers (the Cabalgata's fireworks behind the city, New Year's banner in front), and `at` can be a function of the scene, as the call to prayer's `prayerTimes` is. A procession marked `parade: true` comes in from the left and crosses the whole screen again and again (`paradeHead`), and the event test lets it run instead of starting it over every 40 seconds (`testLen` sets another loop for events longer than that). `road: true` keeps the cars out of the first lane while the event is on, and `quietWith` silences an event's sound while another one plays (New Year's bells give way to the Puerta del Sol chimes in Madrid). To see every event in one place, type `atlantis` on the clocks, swipe down three times and then right three times, or press Down three times and Right three times on a remote. That opens Atlantis, a hidden old harbour city of golden stone, which plays every event two seconds each until a tap stops it; the same code brings your cities back. Atlantis and the two cities out of Robert E. Howard's Conan stories (Tarantia in Hyboria and Arenjun in Mu, made-up country codes `XH` and `XM`) are listed in `FANTASY`, which gives them their own sky, traffic and trains: zeppelins, steam cars and steam trains in Atlantis, and dragons, beasts, ox carts and blood-red dawns in the other two. Their music has its own styles, Victorian for Atlantis and dungeon synth for Hyboria (`OWN_REGIONS`). Carnival parades come from `FESTIVALS`: any city whose festival is a carnival gets one, so a new carnival is only a new festival entry. Only add things that really happen there, at the time they really happen. A `sound` plays only while the music and its city sounds are on |
| Planes and birds | `drawSkyLife` | Gulls need the city in `SEASIDE` (or a scene with water) |
| Clouds | `cloudSprite` in `class Column` | Clouds are drawn once a minute, so keep them cheap |
| Sky colours | `PAL` in `Lighting palette` | Colours are `[r, g, b]` arrays |
| Alarm look and speed | `ALARM_STYLES`, `ALARM_DRAW` and `fireAlarm` | The alarm lane `SYNC_LANE` must line up in every city |
| Alarm sound | `ARP_CHORDS` and `alarmSound` | Browsers only allow sound after the first tap |
| Music | `<script id="lofi">` and the `Music` section | Run `node --test tests/music.test.js` after any change |
| Regional music | `STYLES`, `MODES`, `OWN_REGIONS` and `REGIONS` in `<script id="lofi">`, `moodAt` in `Music` | A style is a small recipe that bends a lo-fi song towards a place: its scales (`modes`), fixed chords (`prog`), a tempo range, voices that replace the band's, a melody voice with grace notes, a drone, a strummed chord, hand drums and an ostinato. `moodAt` passes the style of the song's own place in `mood.region` (none when the MUSIC tab's Regional music box is off), and without a style a song is exactly the plain one, which the test checks. Places live in two tables: `OWN_REGIONS`, picked by hand and checked first, and `REGIONS`, which `python3 tools/lofi-regions.py regional-instruments.tsv` writes from the research table, mapping its `lo-fi style` column to the styles built so far (the others play plain lo-fi). The script also holds the owner's changes to the table: `WHOLE` gives a country one style everywhere (Turkey, the Persian and steppe countries), `COUNTRY_ONLY` changes only a country's own row (the United States, Canada and Australia stay plain while Texas and Nashville play country), `RETARGET` swaps a country's style in all its rows (Slavic folk for the table's polka in Russia, Ukraine and Belarus), and `REGION_STYLE` sets single regions (the Andes). Its pattern only matches the table's own lines, so it can't run past the table's end. To add a style, add a row to `STYLES`, map it in the script's `STYLE_OF` and run the script again. A style that needs a new sound needs a new voice in both the Player and `lofi.c`. A style can also set `meter: "6/8"`, as Galicia's muiñeira does, and then the Player's `schedule` puts the four steps of each beat on the three eighths of a dotted beat and the sixteenth before the next one. `LOFI.score` hands those times to `lofi.c`, so the sheet's 16 steps and the C engine stay as they are. In a style's `perc`, `f` plays a flam and `r` a roll into the next section. Every styled song is pulled back towards lo-fi in `song()`: its cutoff is lowered by a fifth and a lead in `LOW_LEADS` plays the melody an octave down, and the Player plays a style's percussion and strums softer and 12 ms late. Every part keeps off a half step from the others where it is held: the melody's longer notes step away from the bar's chord, each drone note sounds only for the bars whose chords leave it alone, and a bass step that would sit a half step under the chord plays the fifth or the root (the kaiju song keeps its rubs). A test measures the rubs in every style. A style can also set `close` (each chord in the shape nearest the one before, in 52 to 69) and `hold` (how many steps a chord stroke rings, never past the bar line); bossa uses both, after the way the guitar plays in "Águas de Março": short batida strokes and close shapes under the tune. Three more styles take a song as their model for the sound, never its tune or chords: Galicia is a slow air with a harp's arpeggios after Luar na Lubre's "O son do ar", lo-fi techno has minor seventh chords and a sequencer's eighths up and down the chord (an ostinato with `follow`, whose notes are the bar's chord notes) after Kraftwerk's "Computer Love", and lo-fi country is an easy ballad with an acoustic strum, a soft piano and a clean pedal steel after the Eagles' "Lyin' Eyes". Tempo ranges stay at 82 bpm or less (lo-fi techno at 90), which a test checks, and a plain song plays at 62 to 80 |
| The four switches (drift, breathe, swell, phaser) | `drift`, `breathe`, `swellAt`, `PH_*` and `WATER` in `<script id="lofi">`, `Player.play`, `lane` and `bright`, and `musicNF` in `Music` | They change how a sheet is played, never the sheet, so a song with all four off plays the plain score, which a test checks with a fingerprint (change it only when the plain music is meant to change, as on 2026-11-25 when five styles got more progressions). `CONFIG.music.nf` holds the four MUSIC tab boxes, and `?nf=drift,swell` or `?nf=none` overrides them for a test. The Player gets them as its last argument and `LOFI.score(sheet, nf)` too, so both engines play the same thing. Drift writes `bright` calls (a lane's low-pass easing to a frequency) and puts each part's voices in a lane with `lane` calls: 1 chords, 2 the tune, 3 a style's strums and ostinato, 4 pads, drones and the organ, and lane 0 is the tape's own low-pass. In `lofi.c` a `lane k` line is read while the song is parsed and marks the calls after it, and each lane has its own buffers and low-passes in `songBlock`. Breathe only picks which notes of the melody play, swell only leaves steps out, and the phaser adds two numbers to the song's first line (its rate and the water), the `organ` voice and the water's band-passes. Tests check that drift's frequencies move and stay in range, that breathe's answers land on the root or fifth with rests after them, that swell varies the beat and keeps the first step of every bar, and that the parts still don't rub with all four on |
| The kaiju song | `STYLES.kaiju` in `<script id="lofi">`, `kaijuMusic` in `Music` | While a monster is on any clock, `kaijuMusic` (called by `musicTick`) fades into `LOFI.song(seed, { kaiju: true })`, a slow tread in D (60 to 68 bpm) built from the same machinery as any song, and back into a new lo-fi song when the encounter is over. Its key is fixed so that its motto, three brass notes in fifths and octaves (`fanfare` in `STYLES.kaiju`), sounds the same at the start of every section of every kaiju song; the tune and chords between come from the seed. Several clocks starting the same encounter switch the music once, since `music.kaiju` remembers it. Its motto, ostinato and tread are written for this page: keep any change original, and if a figure reminds you of a film's theme, change it. Keep it no louder than about 1.3 times a plain song |
| Lo-fi Lounge's form, pace and sound | `FORM`, `TEMPO`, `motif` and `bar` in `<script id="lounge">`, and the `lwarmth` default | Measured on 24 lo-fi tracks (`TP/outputs/lofi-refs-analysis.jsonl`, kept outside the repo): a track is one groove on one chord loop, a breakdown of keys alone, the groove again and a fade, with drums, bass and keys together and about as loud as each other, nearly straight hats and a dark tone. So a song is `FORM` (intro 2 bars, A 16, break 4, A 16, outro 4), plays one chord loop (`progs.A`, started so the groove's first bar is its first chord), and has one four-bar theme (`motif`, a phrase and its answer ending on the tonic) that sings from A's fifth bar, a step higher in its last four, and once softly in the break. Drums play only in A and the outro, with one fill before the break; the outro fades every part by step. Tempos are 64 to 76 bpm: a style's own `tempo` range (on the old 60 to 95 scale) is scaled into `TEMPO`, so faster styles still sit higher. Style swing is capped at 0.2 and the plain swing is 0.12. Warmth defaults to 0.68, a darker tape |
| Recorded phrases (Seville, Edinburgh, Tokyo, Rio) | `phrases` in `LOUNGE.STYLES` (flamenco, celtic, japan, bossa), the `phrases` branch of `LOUNGE.bar`, `phraseZone`, and the `ph` argument of `LoungeSong.sample` and `NativeLounge.sample` | A style with `phrases: { bpm, perc, gtr }` (each optional) plays, in its grooves, one recorded bar of percussion (`perc`, the same take for the whole section, so the beat is steady) in place of the snare, hats and its `perc` pattern: cajón and palmas in Seville, bodhrán in Edinburgh, soft taiko and wood in Tokyo, pandeiro in Rio. With `gtr` (Seville only) it also plays a recorded bar of guitar on the bar's chord (zone note 40 plus the chord's semitones above the key) in every bar, in place of the keys, and then the song keeps the phrases' tempo and the style's fixed `key`; without it the percussion is played a little faster or slower to fit the song's tempo. Each bar picks its takes with its own dice (`take`), so the browser and the app play the same bars, and the app's engine plays them as ordinary `lsmp` lines, so `lofi.c` is unchanged. The sets are FLACs in `lounge/samples/sevperc`, `sevgtr`, `celtperc`, `japperc` and `bossperc`, made with ACE-Step (see `lounge/CREDITS.md`). With the Lounge's sound set to Clockscapes' recordings there are no phrases, so the grooves play the style's own drum patterns |
| Seville's flamenco | `flamenco` in `LOUNGE.STYLES`: E Phrygian, the cadence Am G F E or E F G F, the `rumba` comp in `LOUNGE.bar` (down and up strums on the nylon guitar), `onTonic` (the melody's G sharp, only over the E chord), and the recorded cajón and palmas (`sevperc`). The recorded guitar bars (`sevgtr`) are no longer played |
| How much decoded sound the page keeps | `loungeBudget` (by device and browser) and `loungeTrim`; `?loungemb=60` sets it for a test |
| Regional instruments | `inst` in `LOUNGE.STYLES`, `LOUNGE_PARTS`, `pageZone` | Some places suggest their own sounds: Edinburgh a harp and a recorder (for a tin whistle), Tokyo and China a zither (the đàn tranh, close to the koto and guzheng), the Andes a recorder (for a quena), Mexico and Afrobeat a marimba. They are also in the Keys (harp, zither) and Melody (recorder, marimba) menus for any city. They are VCSL recordings (CC0, see `lounge/CREDITS.md`) in `lounge/samples/harp`, `zither`, `recorder` and `marimba`; each zone's note is its measured pitch. With Clockscapes' recordings, `pageZone` plays the nearest of the page's own sounds (Spanish guitar, recorder or vibes) |
| The city's sounds, recorded (Lo-fi Lounge in a browser) | `loungePlaces`, `AMB_SEG`, `AMB_XF`, `LoungeSong.ambience` | In a browser the Lounge plays the place's sounds from field recordings instead of synthesizing them: from the same sheet `LOFI.song` writes (crowd, rain, sea, wind, birds by day, crickets on warm nights, trains, thunder), `loungePlaces` lays each bed out as 16-second pieces whose 2-second fades are baked in, overlapped so they cross-fade, in a seeded order and at a slightly different speed each, and adds a passing train about every 75 s and, in a storm, thunder about every 25 s. They play after the tape and the compressor (so birds and crickets keep their highs) and fade with the song. The sets are `lounge/samples/ambcrowd`, `ambtraffic`, `ambrain`, `ambsea`, `ambwind`, `ambbirds`, `ambcrickets`, `ambtrain` and `ambthunder`, CC0 recordings from Freesound made lo-fi (see `lounge/CREDITS.md`); a song loads only the ones its place and weather need. If they can't load, or with Clockscapes' own recordings picked, the synthesized sounds of `LOFI.Player` play as before. The Android app plays them too (`NativeLounge` writes them as `lsmp` lines for part 5, which `loungeBlock` in `lofi.c` adds after the compressor like `LoungeSong.amb`; a piece that began before the song starts at its start instead of skipping into its file), and falls back to the synthesized ones when a recording can't be decoded |
| The native music engine | `native/lofi.c`, played by `NativeMusic.kt` in the app and by `script#lofi-wasm` in a browser | Songs are written in `<script id="lofi">` but played by default by this C engine: natively in the Android app, and compiled to WebAssembly in an AudioWorklet in a browser (the MUSIC tab's "Sound engine" can pick Web Audio, the original `LOFI.Player`). A voice changed or added in `<script id="lofi">` must be changed in `lofi.c` too, where each voice has the same name, and after any change to `lofi.c` run `sh tools/lofi-wasm.sh` (it needs Emscripten, `brew install emscripten`) to rebuild the page's copy. The music test fails when `lofi.c` doesn't know a voice or the page's copy is older than `lofi.c`. To hear a song from it on a computer, build it with `cc -O2 -DLOFI_CLI native/lofi.c -o lofi -lm` and run `./lofi song.txt out.wav 30`. Three voices are recordings rather than synths: `gaita` (a bagpipe, the Celtic and Galician lead), `spanish` (a classical guitar, in flamenco, fado and bossa nova) and `grand` (VCSL's Kawai grand played softly, bossa nova's lead, which rings to its own end however short its note is). Every song also goes through a reverb after the echo, a feedback delay network of eight darkened lines (`RV_*` in `<script id="lofi">` and in `lofi.c`, which must match). `lofi.c` runs the network itself, and the Player plays its impulse response (`reverbIR`, the same network run once on a click) through a ConvolverNode, so the two ring alike. A test checks that it rings and dies away. Their notes are in `<script id="lofi-samples">`, which `python3 tools/samples.py` writes from the FreePats downloads (its first lines say where to get them). `LOFI.Player.sample` plays them in Web Audio, and `NativeSong` sends the notes a song uses to `lofi.c` as `@smp` lines before its voice calls. `lofi.c` decodes each note once and keeps it (`sampler`, `loadSample`), and on Android `adb logcat -s lofi` shows each note as it loads. Without the tag, both engines fall back to the synthesized pipes and nylon guitar. In the app, Lo-fi Lounge (`LoungeSong`) plays on `lofi.c` too, as `NativeLounge`: it plans the same notes with the same random draws (`loungeSetup`, `plan`), writes each one as an `lsmp`, `lrhodes`, `lkick` or `ldrop` line under a `lounge` first line, and `NativeMusic.loungeSamples` decodes the FLAC recordings in `www/lounge/samples` with MediaCodec and hands them to the engine as 16-bit sound. `loungeBlock` in `lofi.c` copies the Lounge's mix (the duck, the tape's saturation, low-pass, wow and the compressor, which follows Chromium's own, and the rain and crackle), but in mono and with the eight-line network for its reverb, tuned to decay like the Lounge's convolver for its first 25 dB. A tap sends its note while the song plays (`songNote`), and `lofi_pos` says where the song is so the note lands on the grid. Run `node tools/lounge-check.js` (it needs Chrome) after changing either side: it renders each part and whole songs in both and compares their levels, note timing and octave bands, and fails when they drift apart |
| Text layout (clock, city, country) | `resize` in `class Column` and the CSS at the top | Check both the phone (390 × 844) and a wide screen |
| Settings panel | `openSettings` in `App`, and `#modal` in the HTML | Saved settings must keep loading, so give new options a default in `DEFAULT_CONFIG` |
| Screen filters | `FILTER_NAMES`, `setFilter` and `paintFilterPicks`, the CSS under "Screen filters" at the top, and the SVG filters in `#fxDefs` | The clocks' box (`#cols`) and each picker sample get `fx fx-<name>`, and the rules start from there (`.fx-crt > .col ...`), so the picker can show every filter at once. Game Boy, CGA, EGA, amber and night red are SVG colour filters, and the LCD grid uses `--px`, the clock's pixel size. A new filter needs a row in `FILTER_NAMES` and its CSS |
| Frame rate, keeping the screen on | `loop` and `keepAwake` in `App`, the `power` and `awake` settings | The loop sleeps between frames on a timer; don't go back to running on every screen refresh, which costs battery |
| Constellations | `CONSTELLATIONS` in `Astronomy`; placed in `build()` (`place`, and the names after the scene is drawn), drawn in `frame()` | A figure shows only when all its stars are up and inside the picture; a name only where nothing of the scene or another name is in its way |
| Calm in the car | `inCar` and `REDUCED_MOTION` in `Column renderer`, `loop()`; `Web.carLinked` in `android/` | It counts as reduced motion, and `loop()` then draws once a minute. The app reports an Android Auto connection through `CarConnection` |
| Burn-in protection | `screenCare` and `CARE_SPOTS` in `App`, and the `.sweep` CSS | The shift stays within 2 CSS pixels so nothing gets cut off |
| Offline copy | `sw.js` | It always asks the network first, so normally nothing needs changing there |

## 6. FAQ and troubleshooting

**My phone still shows the old version after I pushed.** Pages takes about a minute to rebuild. After that, close the app completely and open it again. The service worker asks the network first, so one restart is enough.

**The clock says "Loading weather…" forever.** The page can't reach Open-Meteo, so you're offline or it's blocked. A city that has had weather before keeps showing its last known weather, and one that never had any shows a clear sky. You can also switch the weather off in settings.

**My settings disappeared.** Settings live in the browser's IndexedDB under the name `pixel-timezones`. A private window, clearing site data or a different browser starts fresh. Never rename that database in the code, or everyone's settings are lost.

**The music doesn't play.** Browsers block sound until you touch or click the page once. Tap the screen, then press MUSIC.

**An alarm didn't go off.** Alarms are checked once a second by the open page, so the page must be open (a background tab is fine, a closed one is not). They use the device's own time, not the clocks' time zones.

**How do I test an alarm without waiting?** Write a message in the test box in the ALARMS tab, then press A three times, or swipe down, up and down on the clocks.

**Why is a plane towing a banner over one city?** It's that city's holiday or festival today, from the `FESTIVALS` table. It flies at :00, :15, :30 and :45 local time. To add a festival, add a row for the city id (such as `"madrid-es"`) or the country code (such as `"ES"`).

**Why are there bats (or kites, or fireworks) over a city?** That's a city event, something that really happens there at that local time, from the `EVENTS` table. Press E three times to step through the events of the cities on screen, and once more after the last one to go back to real times.

**The traffic looks thin.** It follows the city's local time, so it may be the middle of the night there, or a weekend. See `busyness` to change it.

**Where did the monster come from?** That's an encounter. They appear for 10 seconds at 00:00, 06:00, 12:00 and 18:00, and there are other ways to call them.

**My phone gets hot.** The screen kept on at full brightness, the music and the drawing all add up. In SCREEN, pick Battery saver and let the screen sleep. The CRT filter also costs a little more, since the browser blurs the picture on every frame.

**The format check fails.** Run the Prettier `--write` command from section 4 and commit the result.

## 7. Words used in this project

| Word | Meaning |
|---|---|
| Column | One clock with its city scene (`class Column`) |
| Scene | The picture of one city. Atlas cities share a recipe and differ by style, colours and landmarks |
| Atlas | `CITY_ATLAS`, the list of cities you can pick |
| Style | The kind of scene a city uses: `harbor`, `island`, `ridge`, `metro`, `old`, `lush` or `desert` |
| Life | Everything that moves in a scene: traffic, people, boats, planes, birds |
| Sync lane | The road lane at the same height in every city (`SYNC_LANE`), where alarm processions drive from one clock into the next |
| Encounter | A giant monster visit |
| Lap | One crossing of the screen by a car, boat or train. Each lap rolls a new kind, so the same car can come back as a taxi |
| Festival | A local or national holiday from `FESTIVALS`, shown as a banner plane and fireworks at night |
| City event | Something that really happens in a city at its local time, from `EVENTS` (bats, a cannon, a fountain show, kites) |
| `e` | The scene environment passed to every drawing function |
| `alt` | The sun's height above the horizon in degrees |
