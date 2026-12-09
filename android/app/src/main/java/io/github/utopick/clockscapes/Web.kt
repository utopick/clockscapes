package io.github.utopick.clockscapes

import android.annotation.SuppressLint
import android.app.Activity
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.view.WindowManager
import android.webkit.JavascriptInterface
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebView
import androidx.car.app.connection.CarConnection
import androidx.webkit.ServiceWorkerClientCompat
import androidx.webkit.ServiceWorkerControllerCompat
import androidx.webkit.WebViewAssetLoader
import androidx.webkit.WebViewClientCompat
import androidx.webkit.WebViewFeature
import android.app.WallpaperManager

/**
 * Makes the WebView that shows the web app. The page is served from the APK's assets at a fixed https
 * address (WebViewAssetLoader), so the app, the wallpaper and the car screen share one origin and so one
 * set of saved settings (IndexedDB), and the page works offline like the installed web app.
 */
object Web {
    const val HOST = "appassets.androidplatform.net"
    const val URL = "https://$HOST/assets/www/index.html"

    /** The navigation bar's size as "[right, bottom]" in CSS pixels, kept up to date by MainActivity. */
    @Volatile
    var safeInsets = "[0,0]"

    /** Whether the phone is connected to Android Auto now, for the page's "Calm in the car" setting. */
    @Volatile
    var carLinked = false
    private var watchingCar = false

    /** Starts following the car connection, once (it needs the main thread, where make() runs). */
    private fun watchCar(context: Context) {
        if (watchingCar) return
        watchingCar = true
        CarConnection(context.applicationContext).type.observeForever {
            carLinked = it == CarConnection.CONNECTION_TYPE_PROJECTION
        }
    }

    private fun loader(context: Context) = WebViewAssetLoader.Builder()
        .addPathHandler("/assets/", WebViewAssetLoader.AssetsPathHandler(context))
        .build()

    /** [autoplay] lets the page start sound without a tap (the car); [query] adds URL parameters; [onLoaded] runs when the page has loaded. */
    @SuppressLint("SetJavaScriptEnabled")
    fun make(context: Context, autoplay: Boolean = false, query: String = "", onLoaded: (() -> Unit)? = null): WebView {
        val loader = loader(context)
        watchCar(context)
        // the page registers sw.js; its requests must come from the assets too
        if (WebViewFeature.isFeatureSupported(WebViewFeature.SERVICE_WORKER_BASIC_USAGE)) {
            ServiceWorkerControllerCompat.getInstance().setServiceWorkerClient(object : ServiceWorkerClientCompat() {
                override fun shouldInterceptRequest(request: WebResourceRequest): WebResourceResponse? =
                    loader.shouldInterceptRequest(request.url)
            })
        }
        return WebView(context).apply {
            settings.javaScriptEnabled = true
            settings.domStorageEnabled = true
            settings.mediaPlaybackRequiresUserGesture = !autoplay
            setBackgroundColor(Color.BLACK)
            addJavascriptInterface(Bridge(context, this), "ClockscapesAndroid")
            webViewClient = object : WebViewClientCompat() {
                override fun shouldInterceptRequest(view: WebView, request: WebResourceRequest): WebResourceResponse? =
                    loader.shouldInterceptRequest(request.url)

                override fun onPageFinished(view: WebView, url: String?) {
                    super.onPageFinished(view, url)
                    onLoaded?.invoke()
                }

                // links out of the app (GitHub, Open-Meteo) open in the browser
                override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest): Boolean {
                    if (request.url.host == HOST) return false
                    view.context.startActivity(
                        Intent(Intent.ACTION_VIEW, request.url).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                    )
                    return true
                }
            }
            loadUrl(URL + query)
        }
    }

    /** What the page can ask of Android: window.ClockscapesAndroid in JavaScript. */
    class Bridge(private val context: Context, private val web: WebView) {
        /** Opens the system screen that sets Clockscapes as the live wallpaper. */
        @JavascriptInterface
        fun setWallpaper() {
            val intent = Intent(WallpaperManager.ACTION_CHANGE_LIVE_WALLPAPER)
                .putExtra(
                    WallpaperManager.EXTRA_LIVE_WALLPAPER_COMPONENT,
                    ComponentName(context, ClockWallpaper::class.java)
                )
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            context.startActivity(intent)
        }

        /** Sends the app to the background, like the phone's home button (EXIT in the page). */
        @JavascriptInterface
        fun exit() {
            (context as? Activity)?.runOnUiThread { context.moveTaskToBack(true) }
        }

        /** The page's "Keep the screen on" setting: the app keeps the screen awake only while it is on. */
        @JavascriptInterface
        fun keepScreenOn(on: Boolean) {
            val activity = context as? Activity ?: return // the wallpaper and the screensaver have no window flag
            activity.runOnUiThread {
                val flag = WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON
                if (on) activity.window.addFlags(flag) else activity.window.clearFlags(flag)
            }
        }

        /** The page's alarm list, as JSON, for the phone alarms (Alarms). */
        @JavascriptInterface
        fun setAlarms(json: String) {
            Alarms.save(context.applicationContext, json)
            (context as? MainActivity)?.askForNotifications()
        }

        /** The car screen's page drew a picture for its song (a PNG data URL): the media card's artwork. */
        @JavascriptInterface
        fun musicArt(png: String) {
            val bytes = runCatching { android.util.Base64.decode(png.substringAfter(","), android.util.Base64.DEFAULT) }.getOrNull() ?: return
            val picture = android.graphics.BitmapFactory.decodeByteArray(bytes, 0, bytes.size) ?: return
            android.os.Handler(android.os.Looper.getMainLooper()).post {
                ClockScreen.current?.takeIf { it.owns(web) }?.picture(picture)
            }
        }

        /** The page's music started, stopped or moved to a new song: updates the music notification. */
        @JavascriptInterface
        fun musicState(playing: Boolean, title: String) {
            if (context is MainActivity) context.musicState(playing, title)
            // the car's off-screen page (CarMusic); the wallpaper and screensaver pages play no music
            else android.os.Handler(android.os.Looper.getMainLooper()).post {
                ClockScreen.current?.takeIf { it.owns(web) }?.state(playing, title) ?: CarMusic.current?.state(playing, title)
            }
        }

        // The native music engine (NativeMusic), used by NativeLounge and NativeSong in the page.
        @JavascriptInterface
        fun nativeMusic(): Boolean = NativeMusic.available

        @JavascriptInterface
        fun songStart(id: Int, text: String, delay: Double, fade: Double) =
            NativeMusic.play(id, text, delay.toFloat(), fade.toFloat(), web)

        @JavascriptInterface
        fun songFade(id: Int, delay: Double, secs: Double) = NativeMusic.fade(id, delay.toFloat(), secs.toFloat())

        @JavascriptInterface
        fun songStop(id: Int) = NativeMusic.stop(id)

        @JavascriptInterface
        fun musicVolume(v: Double) = NativeMusic.volume(v.toFloat())

        @JavascriptInterface
        fun musicIdle() = NativeMusic.stopIfIdle()

        /** Lo-fi Lounge's recordings for the native engine: "wait" while they decode, then those that failed. */
        @JavascriptInterface
        fun loungeSamples(files: String): String = NativeMusic.loungeSamples(context.assets, files.split(","))

        @JavascriptInterface
        fun songNote(id: Int, text: String) = NativeMusic.note(id, text)

        @JavascriptInterface
        fun songPos(id: Int): Double = NativeMusic.pos(id)

        @JavascriptInterface
        fun musicTone(lowcut: Double, bass: Double, treble: Double, gain: Double) =
            NativeMusic.tone(lowcut.toFloat(), bass.toFloat(), treble.toFloat(), gain.toFloat())

        /** Whether the phone is connected to Android Auto (the page stops all movement then). */
        @JavascriptInterface
        fun carLinked(): Boolean = Web.carLinked

        /** How much room the page leaves for the phone's navigation bar (see setSafeInsets in the page). */
        @JavascriptInterface
        fun insets(): String = safeInsets
    }
}
