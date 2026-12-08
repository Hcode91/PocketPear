package com.hcode91.pocketpear

import android.app.Activity
import android.content.pm.ActivityInfo
import android.os.SystemClock
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.SurfaceTexture
import android.media.MediaPlayer
import android.view.Surface
import android.view.TextureView
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.MotionEvent
import android.view.View
import android.view.WindowManager
import android.view.Gravity
import android.widget.Button
import android.widget.FrameLayout
import android.widget.Toast
import android.widget.ImageView
import android.widget.TextView
import com.chaquo.python.PyObject
import java.nio.ByteBuffer
import java.util.concurrent.Executors

/**
 * Runs one game. The emulator runs on its own thread in this activity's own process (":game"),
 * hands each presented frame over as RGBA bytes, and takes touches in the frame's pixels.
 */
class GameActivity : Activity(), android.hardware.SensorEventListener {
    private val ui = Handler(Looper.getMainLooper())
    private var sensors: android.hardware.SensorManager? = null
    private lateinit var keyInput: KeyInput
    private var keyboardWanted = false
    @Volatile private var tiltBusy = false
    private val touches = Executors.newSingleThreadExecutor()
    private lateinit var image: ImageView
    private lateinit var log: TextView
    private lateinit var py: PyObject
    private var bitmap: Bitmap? = null
    private var frameW = 1136
    private var frameH = 640
    private var frames = 0
    // The screen turns to the shape of the game's picture: a portrait game (1 vs 100) is shown on a
    // portrait screen instead of small in the middle of a landscape one. A new shape has to last a
    // second first, so a portrait splash before a landscape game doesn't turn the screen twice.
    private var portraitShown = false
    private var shapeSince = 0L
    private var shapeSeen = false
    /** The newest log lines, kept (not shown) so a game that stops can say why. */
    private val lines = ArrayDeque<String>()
    private lateinit var copyButton: Button
    private var detailedLog = false
    @Volatile private var pending: ByteArray? = null
    private lateinit var root: FrameLayout
    private lateinit var movieView: TextureView
    private var movieSurface: Surface? = null
    private var player: MediaPlayer? = null
    private var playerId = 0
    private var movieRect: IntArray? = null      // x, y, w, h in frame pixels, and the frame's w, h
    private var videoW = 0
    private var videoH = 0

    /**
     * Sets up the game screen: an ImageView showing each frame the emulator presents (fit to the
     * screen), a TextureView underneath for movies, touch handling, and a background thread running
     * the game through the Python side.
     */
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        py = MainActivity.pocketpear(this)

        image = ImageView(this).apply {
            scaleType = ImageView.ScaleType.FIT_CENTER
            // transparent where the frame is: a movie plays underneath, in the movie view's place
            setOnTouchListener { v, e -> onTouch(v, e); true }
        }
        movieView = TextureView(this).apply { visibility = View.INVISIBLE }
        log = TextView(this).apply {
            setTextColor(Color.argb(220, 255, 255, 255))
            setShadowLayer(3f, 1f, 1f, Color.BLACK)
            textSize = 11f
            setPadding(12, 8, 12, 8)
        }
        root = FrameLayout(this)
        root.setBackgroundColor(Color.BLACK)
        root.addView(movieView, FrameLayout.LayoutParams(0, 0))
        root.addView(image, FrameLayout.LayoutParams(-1, -1))
        root.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> placeMovie() }
        // A status line only: while the game starts, and if it stops. Everything else goes to the
        // log file in the background (in full when Detailed log is on in the main screen).
        root.addView(log, FrameLayout.LayoutParams(-1, -2, Gravity.CENTER))
        log.translationZ = 2f
        log.gravity = Gravity.CENTER
        copyButton = Button(this).apply {
            text = "Copy log"
            textSize = 11f
            alpha = 0.6f
            visibility = View.GONE
            setOnClickListener { copyLog(this@GameActivity, py) }
            translationZ = 2f
        }
        root.addView(copyButton, FrameLayout.LayoutParams(-2, -2, Gravity.TOP or Gravity.END))
        // the phone's keyboard, for games that ask for text (the iPhone's isn't drawn)
        keyInput = KeyInput(this,
            onText = { t -> touches.execute { py.callAttr("type_text", t) } },
            onBack = { n -> touches.execute { py.callAttr("backspace", n) } },
            onEnter = { touches.execute { py.callAttr("enter") } })
        root.addView(keyInput, FrameLayout.LayoutParams(1, 1))
        // the keyboard covers the bottom of the game instead of squeezing it
        window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_NOTHING)
        setContentView(root)
        val app = intent.getStringExtra("app")
        // a home screen shortcut can outlive its game
        if (app == null || !java.io.File(app).isDirectory) {
            Toast.makeText(this, "${intent.getStringExtra("name") ?: "This game"} is no longer installed in PocketPear.", Toast.LENGTH_LONG).show()
            finish()
            return
        }
        detailedLog = getSharedPreferences("settings", MODE_PRIVATE).getBoolean(DETAILED_LOG, false)
        status("Starting ${intent.getStringExtra("name")}...\n(the first picture can take a few minutes)")
        // from the game list the speed setting comes along; a shortcut reads the current one
        val realtime = if (intent.hasExtra("realtime")) intent.getBooleanExtra("realtime", false)
                       else getSharedPreferences("games", MODE_PRIVATE).getBoolean("realtime:$app", false)
        val turn = getSharedPreferences("games", MODE_PRIVATE).getString("turn:$app", "auto") ?: "auto"
        Thread({ py.callAttr("run", filesDir.absolutePath, app, Listener(), realtime, turn, detailedLog) }, "pocketpear-emu").apply {
            priority = Thread.MAX_PRIORITY
            start()
        }
        log.setOnClickListener { log.visibility = View.INVISIBLE }
    }

    /** Shows one message in the middle of the screen. */
    private fun status(text: String) {
        log.text = text
        log.visibility = View.VISIBLE
    }

    /** A line from the game's log: remembered for a stop message, never drawn over the game. */
    private fun say(line: String) {
        lines.addLast(line)
        while (lines.size > 8) lines.removeFirst()
    }

    inner class Listener {
        @Suppress("unused")
        fun onFrame(rgba: ByteArray, w: Int, h: Int) {
            // Keep only the newest frame; the UI thread draws whatever is newest when it gets to it.
            val first = pending == null
            pending = rgba
            frameW = w; frameH = h
            if (first) ui.post { show() }
        }

        @Suppress("unused")
        fun onMovie(event: String, id: Int, path: String, repeat: Boolean) {
            ui.post { movie(event, id, path, repeat) }
        }

        @Suppress("unused")
        fun onMovieRect(x: Int, y: Int, w: Int, h: Int, fw: Int, fh: Int) {
            ui.post { movieRect = intArrayOf(x, y, w, h, fw, fh); placeMovie() }
        }

        @Suppress("unused")
        fun onLog(line: String) { ui.post { say(line) } }

        @Suppress("unused")
        fun onExit() { ui.post { stopped() } }

        @Suppress("unused")
        fun onKeyboard(show: Boolean) { ui.post { keyboardWanted = show; keyInput.show(show) } }
    }

    /**
     * Shows the newest frame (posted to the UI thread by the emulator thread; frames that arrive
     * while one is waiting replace it).
     */
    private fun show() {
        val data = pending ?: return
        pending = null
        var b = bitmap
        if (b == null || b.width != frameW || b.height != frameH) {
            b = Bitmap.createBitmap(frameW, frameH, Bitmap.Config.ARGB_8888)
            bitmap = b
        }
        b.copyPixelsFromBuffer(ByteBuffer.wrap(data))     // RGBA bytes, as ARGB_8888 stores them
        // movies played landscape and full screen on the iPhone, whatever the game's own shape
        followShape(frameH > frameW && player == null)
        image.setImageBitmap(b)
        image.invalidate()
        frames++
        if (frames == 1) log.visibility = View.INVISIBLE
    }

    private fun followShape(portrait: Boolean) {
        val now = SystemClock.uptimeMillis()
        if (portrait == portraitShown) { shapeSeen = false; return }
        if (!shapeSeen) { shapeSeen = true; shapeSince = now; return }
        if (now - shapeSince < 1000) return
        portraitShown = portrait; shapeSeen = false
        requestedOrientation = if (portrait) ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
                               else ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
        note(if (portrait) "[screen] the game's picture is portrait (${frameW}x${frameH}): the screen turns to portrait"
             else "[screen] the game's picture is landscape (${frameW}x${frameH}${if (player != null) ", or a movie plays" else ""}): the screen turns to landscape")
    }

    /** Plays a game's movie with the platform's player, in a view under the game's frame. */
    private fun movie(event: String, id: Int, path: String, repeat: Boolean) {
        when (event) {
            "play" -> {
                releasePlayer()
                playerId = id
                movieRect = null            // full screen until the frame shows where its view is
                videoW = 0; videoH = 0
                val mp = MediaPlayer()
                player = mp
                try {
                    mp.setDataSource(path)
                    mp.isLooping = repeat
                    mp.setOnVideoSizeChangedListener { _, w, h -> videoW = w; videoH = h; placeMovie() }
                    mp.setOnPreparedListener {
                        if (player !== mp) return@setOnPreparedListener
                        it.start()
                        note("[movie] host player $id prepared: ${it.videoWidth}x${it.videoHeight}, ${it.duration / 1000.0} s")
                        try {
                            val tracks = it.trackInfo.joinToString { t -> "${t.trackType}:${t.format?.getString(android.media.MediaFormat.KEY_MIME)}" }
                            note("[movie] host player $id tracks: $tracks")
                        } catch (e: Exception) { note("[movie] tracks: $e") }
                        logDecoders(path)
                        val secs = it.duration / 1000.0
                        val w = it.videoWidth
                        val h = it.videoHeight
                        touches.execute { py.callAttr("movie_info", id, secs, w, h) }
                    }
                    mp.setOnInfoListener { _, what, extra ->
                        note("[movie] host player $id info $what/$extra")
                        false
                    }
                    mp.setOnCompletionListener {
                        if (player === mp && !mp.isLooping) {
                            movieView.visibility = View.INVISIBLE
                            touches.execute { py.callAttr("movie_done", id, false) }
                        }
                    }
                    mp.setOnErrorListener { _, what, extra ->
                        note("[movie] could not play ($what/$extra): ${path.substringAfterLast('/')}")
                        if (player === mp) {
                            movieView.visibility = View.INVISIBLE
                            touches.execute { py.callAttr("movie_done", id, true) }
                        }
                        true
                    }
                    // A fresh view per movie: reusing one after its player was released left the
                    // last movie's final frame on screen while the next one played unseen
                    // (Bioshock's menu backdrop stayed up through its whole opening movie).
                    freshMovieView()
                    firstPicture = false
                    movieView.visibility = View.VISIBLE
                    placeMovie()
                    attachSurface(mp)
                } catch (e: Exception) {
                    note("[movie] could not play: ${e.message}")
                    releasePlayer()
                    touches.execute { py.callAttr("movie_done", id, true) }
                }
            }
            "pause" -> if (id == playerId) player?.pause()
            "resume" -> if (id == playerId) player?.start()
            "restart" -> if (id == playerId) player?.seekTo(0)
            "repeat" -> if (id == playerId) player?.isLooping = repeat
            "stop" -> if (id == playerId) releasePlayer()
        }
    }

    /** Gives the player the movie view's surface and prepares it once the surface exists
     *  (a player prepared without one can lose its picture on some devices). */
    private fun attachSurface(mp: MediaPlayer) {
        fun begin(t: SurfaceTexture) {
            if (player !== mp) return
            note("[movie] host player $playerId has its surface (${movieView.width}x${movieView.height})")
            val surface = Surface(t)
            movieSurface = surface
            mp.setSurface(surface)
            mp.prepareAsync()
        }
        val st = movieView.surfaceTexture
        if (st != null) { begin(st); return }
        movieView.surfaceTextureListener = object : TextureView.SurfaceTextureListener {
            override fun onSurfaceTextureAvailable(t: SurfaceTexture, w: Int, h: Int) = begin(t)
            override fun onSurfaceTextureSizeChanged(t: SurfaceTexture, w: Int, h: Int) {}
            override fun onSurfaceTextureDestroyed(t: SurfaceTexture) = true
            override fun onSurfaceTextureUpdated(t: SurfaceTexture) {
                if (!firstPicture) {
                    firstPicture = true
                    note("[movie] host player $playerId shows its first picture")
                    val id = playerId
                    for (secs in intArrayOf(3, 10, 30)) ui.postDelayed({ if (id == playerId) probeMovie(secs) }, secs * 1000L)
                }
            }
        }
    }

    /** Says what is actually on screen where the movie plays: how bright the video's own picture
     *  is, and how see-through the game's frame is over the movie view's centre. A dark picture
     *  points at the decoder; an opaque frame at the composition. */
    private fun probeMovie(secs: Int) {
        try {
            val pic = movieView.getBitmap(32, 18)
            var sum = 0L
            var peak = 0
            if (pic != null) for (y in 0 until pic.height) for (x in 0 until pic.width) {
                val c = pic.getPixel(x, y)
                sum += Color.red(c) + Color.green(c) + Color.blue(c)
                peak = maxOf(peak, Color.red(c), Color.green(c), Color.blue(c))
            }
            val bright = if (pic != null) sum / (3 * pic.width * pic.height) else -1
            val b = bitmap
            val cx = movieView.x + movieView.width / 2f
            val cy = movieView.y + movieView.height / 2f
            var alpha = -1
            if (b != null && image.width > 0 && image.height > 0) {
                val s = minOf(image.width.toFloat() / b.width, image.height.toFloat() / b.height)
                val fx = ((cx - (image.width - b.width * s) / 2) / s).toInt().coerceIn(0, b.width - 1)
                val fy = ((cy - (image.height - b.height * s) / 2) / s).toInt().coerceIn(0, b.height - 1)
                alpha = Color.alpha(b.getPixel(fx, fy))
            }
            note("[movie] after ${secs}s: picture brightness $bright/255 (brightest $peak), view ${movieView.width}x${movieView.height} " +
                 "${if (movieView.visibility == View.VISIBLE) "visible" else "hidden"} z=${movieView.translationZ}, " +
                 "frame alpha over its centre $alpha, playing=${player?.isPlaying}")
        } catch (e: Exception) {
            note("[movie] probe failed: $e")
        }
    }

    /** Which of the phone's decoders take each video track of a movie, at its size. */
    private fun logDecoders(path: String) {
        try {
            val ex = android.media.MediaExtractor()
            ex.setDataSource(path)
            val list = android.media.MediaCodecList(android.media.MediaCodecList.ALL_CODECS)
            for (i in 0 until ex.trackCount) {
                val f = ex.getTrackFormat(i)
                val mime = f.getString(android.media.MediaFormat.KEY_MIME) ?: continue
                if (!mime.startsWith("video/")) continue
                val w = if (f.containsKey(android.media.MediaFormat.KEY_WIDTH)) f.getInteger(android.media.MediaFormat.KEY_WIDTH) else 0
                val h = if (f.containsKey(android.media.MediaFormat.KEY_HEIGHT)) f.getInteger(android.media.MediaFormat.KEY_HEIGHT) else 0
                val names = list.codecInfos.filter { !it.isEncoder && it.supportedTypes.any { t -> t.equals(mime, true) } }.map { ci ->
                    val ok = try { ci.getCapabilitiesForType(mime).videoCapabilities?.isSizeSupported(w, h) } catch (_: Exception) { null }
                    "${ci.name}${if (ok == false) " (not ${w}x$h)" else ""}"
                }
                note("[movie] track $i $mime ${w}x$h decoders: ${names.ifEmpty { listOf("none") }.joinToString()} " +
                     "(the phone picks: ${list.findDecoderForFormat(f) ?: "none"})")
            }
            ex.release()
        } catch (e: Exception) {
            note("[movie] decoder check failed: $e")
        }
    }

    /** The game has stopped: say so over its last picture, with the reason if there was one. */
    private fun stopped() {
        val reason = lines.lastOrNull { it.contains("Error") || it.contains("error") || it.startsWith("[pocketpear]") }
        status("The game has stopped." + (reason?.let { "\n${it.take(200)}" } ?: "") +
               "\n\nPress back to return. Copy log saves what happened, for a bug report.")
        copyButton.visibility = View.VISIBLE
    }

    private var firstPicture = false
    private var lastPlace = ""

    private fun note(line: String) { touches.execute { py.callAttr("note", line) } }

    /** Replaces the movie view with a new, empty one in the same place in the layout. */
    private fun freshMovieView() {
        val index = root.indexOfChild(movieView)
        root.removeView(movieView)
        movieView = TextureView(this).apply { visibility = View.INVISIBLE }
        root.addView(movieView, index.coerceAtLeast(0), FrameLayout.LayoutParams(0, 0))
    }

    private fun releasePlayer() {
        player?.let { try { it.stop() } catch (_: Exception) {}; it.release() }
        player = null
        movieSurface?.release()
        movieSurface = null
        movieView.visibility = View.INVISIBLE
    }

    /** Puts the movie in its view's place in the frame (under the frame, which is transparent
     *  there), or over the whole frame for a fullscreen player, fitted to the video's shape. */
    private fun placeMovie() {
        if (player == null) return
        val vw = root.width.toFloat()
        val vh = root.height.toFloat()
        if (vw <= 0f || vh <= 0f) return
        val r = movieRect
        val fw = (r?.get(4) ?: frameW).toFloat()
        val fh = (r?.get(5) ?: frameH).toFloat()
        val s = minOf(vw / fw, vh / fh)
        val ox = (vw - fw * s) / 2
        val oy = (vh - fh * s) / 2
        val full = r == null || r[2] <= 0 || r[3] <= 0
        var x = if (full) ox else ox + r!![0] * s
        var y = if (full) oy else oy + r!![1] * s
        var w = if (full) fw * s else r!![2] * s
        var h = if (full) fh * s else r!![3] * s
        if (videoW > 0 && videoH > 0) {             // aspect fit, as MPMovieScalingModeAspectFit
            val k = minOf(w / videoW, h / videoH)
            x += (w - videoW * k) / 2; y += (h - videoH * k) / 2
            w = videoW * k; h = videoH * k
        }
        val lp = FrameLayout.LayoutParams(w.toInt().coerceAtLeast(1), h.toInt().coerceAtLeast(1))
        lp.leftMargin = x.toInt(); lp.topMargin = y.toInt()
        movieView.layoutParams = lp
        // under the frame when it has a hole for it, over it when the player is fullscreen
        movieView.translationZ = if (full) 1f else 0f
        val where = "[movie] host view at ${x.toInt()},${y.toInt()} ${w.toInt()}x${h.toInt()} ${if (full) "over" else "under"} the frame, ${if (movieView.visibility == View.VISIBLE) "visible" else "hidden"}"
        if (where != lastPlace) { lastPlace = where; note(where) }
    }

    /** Every finger on the screen, in the game's frame pixels (view coordinates through
     *  FIT_CENTER's scale and offset), so the game sees several touches at once. */
    private fun onTouch(v: View, e: MotionEvent) {
        val lifted = when (e.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN, MotionEvent.ACTION_MOVE -> -1
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> e.getPointerId(e.actionIndex)
            MotionEvent.ACTION_CANCEL -> -2          // every finger goes
            else -> return
        }
        val s = minOf(v.width.toFloat() / frameW, v.height.toFloat() / frameH)
        val ox = (v.width - frameW * s) / 2
        val oy = (v.height - frameH * s) / 2
        val n = if (lifted == -2) 0 else e.pointerCount
        val ids = IntArray(n) { e.getPointerId(it) }
        val xs = FloatArray(n) { ((e.getX(it) - ox) / s).coerceIn(0f, frameW - 1f) }
        val ys = FloatArray(n) { ((e.getY(it) - oy) / s).coerceIn(0f, frameH - 1f) }
        touches.execute { py.callAttr("touches", ids, xs, ys, lifted) }
        // a tap while the game still edits text brings back a keyboard the player put away
        if (keyboardWanted && e.actionMasked == MotionEvent.ACTION_UP) keyInput.show(true)
    }

    companion object {
        /** Settings key: write everything the game does to the log (slower), not just the important lines. */
        const val DETAILED_LOG = "detailed_log"

        /** Puts the run log (see log_text) on the clipboard. Used here and on the main screen. */
        fun copyLog(a: Activity, py: PyObject) {
            Thread {
                val text = try {
                    py.callAttr("log_text", a.filesDir.absolutePath).toString()
                } catch (e: Throwable) {
                    "(could not read the log: ${e.message})"
                }
                a.runOnUiThread {
                    if (text.isEmpty()) {
                        Toast.makeText(a, "No log yet - run a game first.", Toast.LENGTH_SHORT).show()
                    } else {
                        val cm = a.getSystemService(android.content.ClipboardManager::class.java)
                        cm.setPrimaryClip(android.content.ClipData.newPlainText("PocketPear log", text))
                        Toast.makeText(a, "Log copied (${text.length / 1024} KB).", Toast.LENGTH_SHORT).show()
                    }
                }
            }.start()
        }
    }

    private var pausedByActivity = false

    override fun onPause() {
        super.onPause()
        player?.let { if (it.isPlaying) { it.pause(); pausedByActivity = true } }
        sensors?.unregisterListener(this)
    }

    override fun onResume() {
        super.onResume()
        if (pausedByActivity) player?.let { try { it.start() } catch (_: Exception) {} }
        pausedByActivity = false
        // the phone's accelerometer stands in for the iPhone's (games that steer by tilting)
        val manager = getSystemService(SENSOR_SERVICE) as? android.hardware.SensorManager
        manager?.getDefaultSensor(android.hardware.Sensor.TYPE_ACCELEROMETER)?.let {
            manager.registerListener(this, it, android.hardware.SensorManager.SENSOR_DELAY_GAME)
            sensors = manager
        }
    }

    override fun onSensorChanged(event: android.hardware.SensorEvent) {
        if (tiltBusy || !::py.isInitialized) return     // drop readings while one is still being handed over
        val x = event.values[0]; val y = event.values[1]; val z = event.values[2]
        @Suppress("DEPRECATION") val rotation = windowManager.defaultDisplay.rotation
        tiltBusy = true
        touches.execute {
            try { py.callAttr("tilt", x, y, z, rotation) } catch (_: Throwable) {}
            tiltBusy = false
        }
    }

    override fun onAccuracyChanged(sensor: android.hardware.Sensor, accuracy: Int) {}

    override fun onDestroy() {
        releasePlayer()
        try { py.callAttr("stop") } catch (_: Throwable) {}
        super.onDestroy()
        // The emulator's state is per process; end this one so the next run starts clean.
        android.os.Process.killProcess(android.os.Process.myPid())
    }
}
