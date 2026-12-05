package io.github.utopick.clockscapes

import android.content.res.AssetManager
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaDataSource
import android.media.MediaExtractor
import android.media.MediaFormat
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.webkit.WebView

/**
 * The native music engine (native/lofi.c), which plays all the app's music. The page still writes each song
 * and sends it here as text (NativeLounge for Lo-fi Lounge, NativeSong for the old engine and the kaiju song in
 * index.html); a thread of its own renders it in C and plays it through an AudioTrack with a quarter second of
 * buffer, so the page's work can't make it crackle. The Lounge's recordings (lounge/samples in the assets) are
 * decoded here, once, and handed to the engine.
 */
object NativeMusic {
    /** False when the library isn't in this APK (an unusual processor): the page then hides the option. */
    val available = try {
        System.loadLibrary("lofi")
        true
    } catch (e: Throwable) {
        false
    }
    private const val RATE = 48000
    private const val FRAMES = 1024
    private var thread: Thread? = null
    @Volatile private var running = false

    private external fun setup(rate: Int)
    private external fun render(buf: FloatArray, frames: Int)
    private external fun start(id: Int, text: String, delay: Float, fade: Float)
    external fun fade(id: Int, delay: Float, secs: Float)
    external fun stop(id: Int)
    external fun volume(v: Float)
    private external fun idle(): Boolean
    private external fun sample(name: String, pcm: ShortArray, rate: Int)
    /** Adds one call to a playing song (a tap on the buildings), timed from the song's start. */
    external fun note(id: Int, text: String)
    /** How many seconds of the song the engine has played, or -1. */
    external fun pos(id: Int): Double
    /** The music panel's tone: low cut (Hz), bass and treble (dB) and loudness (dB). */
    external fun tone(lowcut: Float, bass: Float, treble: Float, gain: Float)

    init {
        if (available) setup(RATE)
    }

    /** The page playing, nudged by beat() (only one page plays at a time), and the songs it started. */
    private var page: WebView? = null
    private val songs = mutableSetOf<Int>()
    private val main = Handler(Looper.getMainLooper())

    @Synchronized
    fun play(id: Int, text: String, delay: Float, fade: Float, from: WebView) {
        start(id, text, delay, fade)
        if (page !== from) songs.clear()
        songs += id
        page = from
        if (thread == null) {
            thread = Thread(::loop, "lofi").apply { start() }
            main.post(::beat)
        }
    }

    /**
     * The page writes each next song, but with the screen off Chromium all but stops a silent page's timers,
     * so the page would never start it. Every 2 s while the engine runs, the app runs the page's musicTick
     * itself, which a throttled page still does at once.
     */
    private fun beat() {
        if (thread == null) return
        page?.evaluateJavascript("typeof musicOn == \"function\" && musicOn() && musicTick()", null)
        main.postDelayed(::beat, 2000)
    }

    /**
     * The page stopped its music: the thread and the AudioTrack go once no song is left (another page may
     * still play). The page's last stops reach the engine with its next block, so this looks again a few times.
     */
    fun stopIfIdle(tries: Int = 10) {
        synchronized(this) {
            if (thread == null) return
            if (idle()) {
                running = false
                thread?.join()
                thread = null
                page = null
                return
            }
        }
        if (tries > 0) Handler(Looper.getMainLooper()).postDelayed({ stopIfIdle(tries - 1) }, 200)
    }

    /**
     * The page is going away (the app was closed): its songs stop and the sound with them at once. Without
     * this the engine, which runs apart from the page, went on playing with nothing left to stop it.
     */
    @Synchronized
    fun release(from: WebView) {
        if (page !== from) return
        songs.forEach { stop(it) }
        songs.clear()
        running = false
        thread?.join()
        thread = null
        page = null
    }

    /** The Lounge's recordings already in the engine, and those that couldn't be decoded. */
    private val loaded = mutableSetOf<String>()
    private val failed = mutableSetOf<String>()
    private var decoding: Thread? = null
    private val FILE = Regex("[a-z]+/[0-9_]+\\.flac")

    /**
     * The page asks for a song's recordings (files as lounge/samples/samples.json names them). They are decoded
     * on a thread of their own, so this answers "wait" until all of them are done, and then the ones that failed,
     * joined by commas ("" for none), which the page plays from its own smaller recordings instead.
     */
    @Synchronized
    fun loungeSamples(assets: AssetManager, files: List<String>): String {
        val missing = files.filter { it !in loaded && it !in failed }
        if (missing.isEmpty()) return files.filter { it in failed }.joinToString(",")
        if (decoding == null) decoding = Thread({
            for (file in missing) {
                val ok = runCatching { decode(assets, file) }.getOrDefault(false)
                synchronized(this) { if (ok) loaded += file else failed += file }
            }
            synchronized(this) { decoding = null }
        }, "lounge-samples").apply { start() }
        return "wait"
    }

    /** Decodes one FLAC recording to 16-bit mono with the phone's own decoder, and gives it to the engine. */
    private fun decode(assets: AssetManager, file: String): Boolean {
        if (!FILE.matches(file)) return false
        val bytes = assets.open("www/lounge/samples/$file").use { it.readBytes() }
        val extractor = MediaExtractor()
        try {
            extractor.setDataSource(object : MediaDataSource() {
                override fun readAt(position: Long, buffer: ByteArray, offset: Int, size: Int): Int {
                    if (position >= bytes.size) return -1
                    val n = minOf(size.toLong(), bytes.size - position).toInt()
                    System.arraycopy(bytes, position.toInt(), buffer, offset, n)
                    return n
                }
                override fun getSize() = bytes.size.toLong()
                override fun close() {}
            })
            val format = extractor.getTrackFormat(0)
            extractor.selectTrack(0)
            var rate = format.getInteger(MediaFormat.KEY_SAMPLE_RATE)
            var channels = format.getInteger(MediaFormat.KEY_CHANNEL_COUNT)
            val codec = MediaCodec.createDecoderByType(format.getString(MediaFormat.KEY_MIME)!!)
            var pcm = ShortArray(1 shl 16)
            var n = 0
            try {
                codec.configure(format, null, null, 0)
                codec.start()
                val info = MediaCodec.BufferInfo()
                var fed = false
                while (true) {
                    if (!fed) {
                        val i = codec.dequeueInputBuffer(10000)
                        if (i >= 0) {
                            val size = extractor.readSampleData(codec.getInputBuffer(i)!!, 0)
                            if (size < 0) {
                                codec.queueInputBuffer(i, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
                                fed = true
                            } else {
                                codec.queueInputBuffer(i, 0, size, extractor.sampleTime, 0)
                                extractor.advance()
                            }
                        }
                    }
                    val o = codec.dequeueOutputBuffer(info, 10000)
                    if (o == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                        rate = codec.outputFormat.getInteger(MediaFormat.KEY_SAMPLE_RATE)
                        channels = codec.outputFormat.getInteger(MediaFormat.KEY_CHANNEL_COUNT)
                    } else if (o >= 0) {
                        val out = codec.getOutputBuffer(o)!!.order(java.nio.ByteOrder.nativeOrder()).asShortBuffer()
                        out.position(info.offset / 2).limit((info.offset + info.size) / 2)
                        val k = out.remaining()
                        if (n + k > pcm.size) pcm = pcm.copyOf(maxOf(pcm.size * 2, n + k))
                        out.get(pcm, n, k)
                        n += k
                        codec.releaseOutputBuffer(o, false)
                        if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) break
                    }
                }
            } finally {
                codec.release()
            }
            // the recordings are mono; anything else keeps its first channel
            val mono = if (channels > 1) ShortArray(n / channels) { pcm[it * channels] } else pcm.copyOf(n)
            if (mono.size < 2) return false
            sample(file, mono, rate)
            return true
        } finally {
            extractor.release()
        }
    }

    private fun loop() {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO)
        val track = AudioTrack.Builder()
            .setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                    .build()
            )
            .setAudioFormat(
                AudioFormat.Builder()
                    .setSampleRate(RATE)
                    .setEncoding(AudioFormat.ENCODING_PCM_FLOAT)
                    .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                    .build()
            )
            .setBufferSizeInBytes(RATE * 4) // room for a second; the loop below uses a quarter in front
            .setPerformanceMode(AudioTrack.PERFORMANCE_MODE_POWER_SAVING)
            .setTransferMode(AudioTrack.MODE_STREAM)
            .build()
        val buf = FloatArray(FRAMES)
        running = true
        track.play()
        // With the screen off the page's timers can stall, so its musicIdle() may never come and the track would
        // write silence (and hold the audio wake lock) for hours: after 5 s with no song, close it from here.
        // stopIfIdle runs on the main thread, since it takes the lock and joins this thread.
        var silent = 0
        var size = 0
        while (running) {
            // A quarter second of buffer keeps the building taps quick while the app is on screen; behind
            // another app this thread gets less of the processor, so a whole second keeps it from breaking up.
            val want = if (MainActivity.inFront || ClockScreen.current != null) RATE / 4 else RATE
            if (want != size) {
                track.bufferSizeInFrames = want
                size = want
            }
            render(buf, FRAMES)
            track.write(buf, 0, FRAMES, AudioTrack.WRITE_BLOCKING)
            silent = if (idle()) silent + FRAMES else 0
            if (silent >= RATE * 5) {
                silent = 0
                main.post { stopIfIdle(0) }
            }
        }
        track.stop()
        track.release()
    }
}
