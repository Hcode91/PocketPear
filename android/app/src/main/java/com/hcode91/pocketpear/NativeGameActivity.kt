package com.hcode91.pocketpear

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.Bundle
import android.text.InputType
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.EditText

/** Compile to Native: runs a game compiled for this phone (native_build.py) on a SurfaceView. The game
 * has its own thread in the native player (libppnative.so). */
class NativeGameActivity : Activity(), SurfaceHolder.Callback, SensorEventListener {
    private external fun nativeStart(library: String, exe: String, bundle: String, docs: String, log: String)
    private external fun nativeSurface(surface: Surface?)
    private external fun nativePause(paused: Boolean)
    private external fun nativeTouch(id: Int, action: Int, x: Float, y: Float)
    private external fun nativeTilt(x: Float, y: Float, z: Float)
    private external fun nativeTextResult(ok: Boolean, text: String?)

    private var started = false
    private lateinit var view: SurfaceView
    private var sensors: SensorManager? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        System.loadLibrary("ppnative")
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.attributes.layoutInDisplayCutoutMode =
            WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        view = SurfaceView(this)
        view.holder.addCallback(this)
        setContentView(view)
        hideBars()
        sensors = getSystemService(Context.SENSOR_SERVICE) as SensorManager
    }

    private fun hideBars() {
        window.insetsController?.let {
            it.hide(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
            it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideBars()
    }

    override fun surfaceCreated(holder: SurfaceHolder) {}

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        nativeSurface(holder.surface)
        if (!started) {
            started = true
            nativeStart(intent.getStringExtra("library")!!, intent.getStringExtra("exe")!!, intent.getStringExtra("bundle")!!,
                intent.getStringExtra("docs")!!, java.io.File(filesDir, "run.log").absolutePath)
        }
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) = nativeSurface(null)

    override fun onResume() {
        super.onResume()
        sensors?.getDefaultSensor(Sensor.TYPE_ACCELEROMETER)?.let {
            sensors?.registerListener(this, it, SensorManager.SENSOR_DELAY_GAME)
        }
        if (started) nativePause(false)
    }

    override fun onPause() {
        super.onPause()
        sensors?.unregisterListener(this)
        if (started) nativePause(true)
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        val action = when (e.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> 0
            MotionEvent.ACTION_MOVE -> 1
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_CANCEL -> 2
            else -> return true
        }
        if (action == 1) {
            for (i in 0 until e.pointerCount) nativeTouch(e.getPointerId(i), 1, e.getX(i), e.getY(i))
        } else {
            val i = e.actionIndex
            nativeTouch(e.getPointerId(i), action, e.getX(i), e.getY(i))
        }
        return true
    }

    /** Android gives m/s² with +z out of a face-up screen; iOS gave g with -1 for the same pose. Both use
     * the phone's natural (portrait) axes, so the sign is all; in the other landscape the game still
     * thinks it is the first, so x and y turn round. */
    override fun onSensorChanged(e: SensorEvent) {
        val g = 9.80665f
        var x = -e.values[0] / g
        var y = -e.values[1] / g
        val z = -e.values[2] / g
        if (display?.rotation == Surface.ROTATION_270) { x = -x; y = -y }
        nativeTilt(x, y, z)
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}

    /** Called from the game thread when the game wants text (the name entry). */
    @Suppress("unused")
    fun showTextPrompt(initial: String) = runOnUiThread {
        val edit = EditText(this).apply {
            setText(initial)
            setSelection(initial.length)
            isSingleLine = true
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        }
        val d = AlertDialog.Builder(this)
            .setTitle("Enter your name")
            .setView(edit)
            .setPositiveButton("OK") { _, _ -> nativeTextResult(true, edit.text.toString()) }
            .setNegativeButton("Cancel") { _, _ -> nativeTextResult(false, null) }
            .setOnCancelListener { nativeTextResult(false, null) }
            .create()
        d.window?.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_VISIBLE)
        d.show()
        edit.requestFocus()
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        AlertDialog.Builder(this)
            .setTitle("Quit the game?")
            .setPositiveButton("Quit") { _, _ ->
                finish()
                // the game thread cannot be stopped from outside: end this process (the game has its own)
                android.os.Process.killProcess(android.os.Process.myPid())
            }
            .setNegativeButton("Back to the game", null)
            .show()
    }
}
