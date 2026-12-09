package io.github.utopick.clockscapes

import android.content.ComponentName
import android.media.browse.MediaBrowser
import android.media.session.MediaController
import android.media.session.PlaybackState
import android.os.Handler
import android.os.Looper
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.fail
import org.junit.Test
import org.junit.runner.RunWith
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * Android Auto's side of the music: connects to CarMusic as the car does, presses Play on its media session with
 * the app closed, and checks that the card says playing and then moves to the next song when Next is pressed.
 * Run on an emulator or phone with: gradle -p android connectedWeatherDebugAndroidTest (it plays sound).
 */
@RunWith(AndroidJUnit4::class)
class CarMusicTest {
    private val main = Handler(Looper.getMainLooper())

    private fun <T> onMain(block: () -> T): T {
        var out: Result<T>? = null
        val done = CountDownLatch(1)
        main.post { out = runCatching(block); done.countDown() }
        assertEquals(true, done.await(10, TimeUnit.SECONDS))
        return out!!.getOrThrow()
    }

    private fun until(what: String, secs: Long = 90, check: () -> Boolean) {
        val end = System.currentTimeMillis() + secs * 1000
        while (System.currentTimeMillis() < end) {
            if (onMain(check)) return
            Thread.sleep(250)
        }
        fail("never: $what")
    }

    @Test
    fun playFromTheCarStartsMusicAndNextChangesTheSong() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        var controller: MediaController? = null
        val connected = CountDownLatch(1)
        lateinit var browser: MediaBrowser
        onMain {
            browser = MediaBrowser(context, ComponentName(context, CarMusic::class.java), object : MediaBrowser.ConnectionCallback() {
                override fun onConnected() {
                    controller = MediaController(context, browser.sessionToken)
                    connected.countDown()
                }
            }, null)
            browser.connect()
        }
        assertEquals(true, connected.await(10, TimeUnit.SECONDS))
        val c = controller!!
        assertEquals(PlaybackState.STATE_PAUSED, c.playbackState?.state)

        onMain { c.transportControls.playFromMediaId("lofi", null) }
        until("the card says playing") { c.playbackState?.state == PlaybackState.STATE_PLAYING }
        // the page names the song it plays (Lo-fi Lounge's titles say "... variation N")
        until("the card shows the page's first song") { c.metadata?.getString("android.media.metadata.TITLE")?.contains("variation") == true }
        val first = onMain { c.metadata?.getString("android.media.metadata.TITLE") }
        assertNotNull(first)

        onMain { c.transportControls.skipToNext() }
        until("the card shows another song") {
            val t = c.metadata?.getString("android.media.metadata.TITLE")
            t != null && t != first && c.playbackState?.state == PlaybackState.STATE_PLAYING
        }

        onMain { c.transportControls.pause() }
        until("the card says paused") { c.playbackState?.state == PlaybackState.STATE_PAUSED }
        assertNotEquals(first, onMain { c.metadata?.getString("android.media.metadata.TITLE") }) // it kept the newer song
        onMain { browser.disconnect() }
    }
}
