package io.github.utopick.clockscapes

import android.app.Service
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build

/**
 * Keeps the app running while its music plays with the screen off, as music apps do: a foreground service
 * that shows the music notification (MusicNotice). Without it Android freezes the page about a minute after
 * the screen goes off, and the page is what writes each next song, so the native engine ran out of songs.
 */
class MusicService : Service() {
    override fun onBind(intent: Intent?) = null

    // Only the music notification starts this, with the music already playing in the open app (FROM_MUSIC);
    // anything else (Android 15 forbids starting media playback from a boot receiver) stops it at once.
    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val notice = MusicNotice.last
        if (notice == null || intent?.getBooleanExtra(FROM_MUSIC, false) != true || !MainActivity.open) {
            stopSelf()
            return START_NOT_STICKY
        }
        try {
            if (Build.VERSION.SDK_INT >= 29) startForeground(MusicNotice.ID, notice, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK)
            else startForeground(MusicNotice.ID, notice)
        } catch (e: Exception) {
            stopSelf() // Android refused (started from the background): the music plays on without it
        }
        return START_NOT_STICKY
    }

    companion object {
        const val FROM_MUSIC = "fromMusic"
    }

    // The app was swiped away from the recent apps: the music stops, as closing the app should.
    override fun onTaskRemoved(rootIntent: Intent?) {
        MainActivity.js(MusicNotice.JS_STOP)
        stopSelf()
        super.onTaskRemoved(rootIntent)
    }
}
