package io.github.utopick.clockscapes

import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith

/** Every recording in lounge/samples (instruments and the city's sounds) is in the APK and the phone decodes it. */
@RunWith(AndroidJUnit4::class)
class LoungeSamplesTest {
    @Test
    fun everyRecordingDecodes() {
        val assets = InstrumentationRegistry.getInstrumentation().targetContext.assets
        val index = JSONObject(assets.open("www/lounge/samples/samples.json").bufferedReader().readText())
        val files = mutableListOf<String>()
        for (set in index.keys()) {
            val zones = index.getJSONObject(set).getJSONArray("zones")
            for (i in 0 until zones.length()) files += zones.getJSONArray(i).getString(2)
        }
        assertTrue(files.size > 200)
        var answer = "wait"
        val end = System.currentTimeMillis() + 240_000
        while (answer == "wait" && System.currentTimeMillis() < end) {
            answer = NativeMusic.loungeSamples(assets, files)
            if (answer == "wait") Thread.sleep(500)
        }
        assertEquals("these failed to decode", "", answer)
    }
}
