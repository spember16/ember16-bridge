// EMBERLINE on a phone: one screen. Where the SP-16 should send (this phone's name + address), what is arriving,
// meters for the main mix, RECORD / STOP, what to record (MAIN or ALL TRACKS), headphone MONITOR.
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.Manifest
import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.net.ConnectivityManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.util.TypedValue
import android.view.Gravity
import android.view.OrientationEventListener
import android.view.TextureView
import android.widget.FrameLayout
import android.view.View
import android.view.WindowManager
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import java.net.Inet4Address

class MainActivity : Activity() {
    private val bg = Color.parseColor("#16120F")
    private val fg = Color.parseColor("#F1E9E1")
    private val dim = Color.parseColor("#9A8E84")
    private val ember = Color.parseColor("#FF6A2B")
    private val rec = Color.parseColor("#E5322B")

    private lateinit var where: TextView
    private lateinit var source: TextView
    private lateinit var meter: Meter
    private lateinit var recBtn: Button
    private lateinit var recInfo: TextView
    private lateinit var modeBtn: Button
    private lateinit var monBtn: Button
    // [camera]
    private lateinit var camBtn: Button
    private lateinit var flipBtn: Button
    private lateinit var preview: TextureView
    private lateinit var previewBox: FrameLayout
    private var camera: Camera? = null
    private var cameraOn = false
    private var lastVideo: VideoTake? = null
    private var deviceRotation = 0
    private lateinit var orient: OrientationEventListener
    private val ui = Handler(Looper.getMainLooper())

    private fun dp(v: Float) = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, resources.displayMetrics)
    private fun text(size: Float, color: Int, bold: Boolean = false) = TextView(this).apply {
        setTextColor(color); setTextSize(TypedValue.COMPLEX_UNIT_SP, size)
        if (bold) typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD)
        setPadding(0, dp(6f).toInt(), 0, dp(6f).toInt())
    }
    private fun pill(color: Int, fill: Boolean) = GradientDrawable().apply {
        cornerRadius = dp(28f)
        if (fill) setColor(color) else { setColor(Color.TRANSPARENT); setStroke(dp(1.5f).toInt(), color) }
    }
    private fun button(label: String) = Button(this).apply {
        text = label; isAllCaps = false; setTextColor(fg); maxLines = 1
        setAutoSizeTextTypeUniformWithConfiguration(10, 16, 1, TypedValue.COMPLEX_UNIT_SP)
        background = pill(dim, false); stateListAnimator = null
        layoutParams = LinearLayout.LayoutParams(0, dp(52f).toInt(), 1f).apply { marginEnd = dp(8f).toInt() }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.statusBarColor = bg; window.navigationBarColor = bg
        Engine.deviceName = phoneName()
        Engine.recordAll = getPreferences(Context.MODE_PRIVATE).getBoolean("all", false)

        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20f).toInt(), dp(28f).toInt(), dp(20f).toInt(), dp(28f).toInt())
        }
        col.addView(text(28f, ember, true).apply { text = "EMBERLINE"; letterSpacing = 0.08f })
        where = text(15f, fg).apply { minLines = 5; maxLines = 5 }; col.addView(where)   // fixed heights: the buttons never move
        source = text(14f, dim).apply { minLines = 2; maxLines = 2 }; col.addView(source)
        // [camera] the preview, shown while CAMERA is on (a square, the image centre-cropped into it)
        previewBox = FrameLayout(this).apply { visibility = View.GONE }
        preview = TextureView(this).apply {
            surfaceTextureListener = object : TextureView.SurfaceTextureListener {
                override fun onSurfaceTextureAvailable(t: android.graphics.SurfaceTexture, w: Int, h: Int) { if (cameraOn) camera?.open() }
                override fun onSurfaceTextureSizeChanged(t: android.graphics.SurfaceTexture, w: Int, h: Int) { camera?.fitPreview() }
                override fun onSurfaceTextureDestroyed(t: android.graphics.SurfaceTexture) = true
                override fun onSurfaceTextureUpdated(t: android.graphics.SurfaceTexture) {}
            }
        }
        previewBox.addView(preview, FrameLayout.LayoutParams(-1, -1))
        val sw = resources.displayMetrics.widthPixels - dp(40f).toInt()
        col.addView(previewBox, LinearLayout.LayoutParams(-1, sw).apply { topMargin = dp(8f).toInt() })
        meter = Meter(this); col.addView(meter, LinearLayout.LayoutParams(-1, dp(56f).toInt()).apply { topMargin = dp(12f).toInt() })

        recBtn = Button(this).apply {
            isAllCaps = false; setTextSize(TypedValue.COMPLEX_UNIT_SP, 22f)
            typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD); stateListAnimator = null
            setOnClickListener { toggleRecord() }
        }
        col.addView(recBtn, LinearLayout.LayoutParams(-1, dp(88f).toInt()).apply { topMargin = dp(24f).toInt() })
        recInfo = text(14f, dim).apply { gravity = Gravity.CENTER_HORIZONTAL; minLines = 3; maxLines = 3 }
        col.addView(recInfo)

        val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        modeBtn = button("").apply { setOnClickListener { toggleMode() } }
        monBtn = button("").apply { setOnClickListener { Engine.setMonitor(!Engine.monitorOn); refresh() } }
        row.addView(modeBtn); row.addView(monBtn)
        col.addView(row, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(16f).toInt() })
        val row2 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        camBtn = button("").apply { setOnClickListener { toggleCamera() } }
        flipBtn = button("Flip camera").apply { setOnClickListener { if (Engine.video == null) camera?.flip() } }
        row2.addView(camBtn); row2.addView(flipBtn)
        col.addView(row2, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(10f).toInt() })
        col.addView(text(13f, dim).apply {
            text = "MAIN records the stereo mix. ALL TRACKS records every stem the SP-16 sends " +
                "(set NETWORK AUDIO to TRACKS on the SP-16). Takes go to Music/EMBERLINE on this phone, " +
                "24-bit 44.1 kHz WAV, exactly as the SP-16 sent them.\n\n" +
                "MONITOR plays the mix on this phone about 0.1 s late: for checking, not for playing along.\n\n" +
                "CAMERA films the jam: RECORD then also saves a video to Movies/EMBERLINE with the SP-16's mix as " +
                "its sound (not the phone's microphone), lined up with the picture. Keep the app open while filming."
            setPadding(0, dp(20f).toInt(), 0, 0)
        })

        setContentView(ScrollView(this).apply { setBackgroundColor(bg); addView(col) })

        orient = object : OrientationEventListener(this) {
            override fun onOrientationChanged(d: Int) { if (d != ORIENTATION_UNKNOWN) deviceRotation = ((d + 45) / 90 * 90) % 360 }
        }
        if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED)
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
    }

    override fun onStart() {
        super.onStart()
        startForegroundService(Intent(this, EmberlineService::class.java))
        tick()
    }

    override fun onResume() { super.onResume(); orient.enable(); if (cameraOn && preview.isAvailable) camera?.open() }

    override fun onPause() {
        super.onPause()
        orient.disable()
        stopVideo()                                   // the camera closes with the app: the film ends, the WAV goes on
        camera?.close()
    }

    override fun onDestroy() { super.onDestroy(); camera?.release(); camera = null }

    override fun onRequestPermissionsResult(rq: Int, perms: Array<out String>, res: IntArray) {
        super.onRequestPermissionsResult(rq, perms, res)
        if (rq == 2 && res.firstOrNull() == PackageManager.PERMISSION_GRANTED) toggleCamera()
    }

    private fun toggleCamera() {
        if (Engine.video != null) return
        if (!cameraOn && checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.CAMERA), 2); return
        }
        cameraOn = !cameraOn
        previewBox.visibility = if (cameraOn) View.VISIBLE else View.GONE
        val lines = if (cameraOn) 2 else 5                 // room for the preview: RECORD stays on screen
        where.minLines = lines; where.maxLines = lines
        source.minLines = 1; source.maxLines = if (cameraOn) 1 else 2
        if (cameraOn) {
            window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
            val c = camera ?: Camera(this, preview).also { camera = it }
            if (preview.isAvailable) c.open()
        } else {
            camera?.close()
            if (Engine.take == null) window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        }
        refresh()
    }

    private fun stopVideo() { Engine.video?.let { Engine.video = null; it.stop(); lastVideo = it } }

    override fun onStop() {
        super.onStop()
        ui.removeCallbacksAndMessages(null)
        // keep listening in the background only while recording or monitoring
        if (Engine.take == null && !Engine.monitorOn) stopService(Intent(this, EmberlineService::class.java))
    }

    private fun tick() { refresh(); ui.postDelayed({ tick() }, 100) }

    private fun toggleMode() {
        if (Engine.take != null) return
        Engine.recordAll = !Engine.recordAll
        getPreferences(Context.MODE_PRIVATE).edit().putBoolean("all", Engine.recordAll).apply()
        refresh()
    }

    private fun toggleRecord() {
        if (Engine.take != null) {
            Engine.stopRecording()
            stopVideo()
            if (!cameraOn) window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        } else {
            Engine.startRecording()
            val c = camera
            if (cameraOn && c != null) {
                try { Engine.video = VideoTake(this, c, deviceRotation) } catch (e: Exception) { android.util.Log.e("emberline", "video", e); recInfo.text = "Camera: ${e.message}" }
            }
            // refresh the notification text
            startForegroundService(Intent(this, EmberlineService::class.java))
        }
        refresh()
    }

    private fun phoneName(): String =
        Settings.Global.getString(contentResolver, Settings.Global.DEVICE_NAME)?.takeIf { it.isNotBlank() } ?: Build.MODEL

    private fun phoneIp(): String? {
        val cm = getSystemService(ConnectivityManager::class.java)
        val lp = cm.getLinkProperties(cm.activeNetwork) ?: return null
        return lp.linkAddresses.map { it.address }.firstOrNull { it is Inet4Address }?.hostAddress
    }

    private fun fmtTime(ms: Long): String { val s = ms / 1000; return "%d:%02d:%02d".format(s / 3600, (s / 60) % 60, s % 60) }
    private fun fmtSize(b: Long) = if (b > 1 shl 30) "%.2f GB".format(b / 1073741824.0) else "%.0f MB".format(b / 1048576.0)

    private fun refresh() {
        val ip = Engine.wifiAddress()
        val main = Engine.mainStream()
        val now = System.currentTimeMillis()
        where.text = when {
            Engine.error != null -> Engine.error
            ip == null -> "Turn on Wi-Fi and join the same network as the SP-16."
            main == null -> "Waiting for the SP-16.\nOn the SP-16: UTILITY > NETWORK AUDIO > SEND TO > ${Engine.deviceName}\n(this phone is $ip)"
            else -> "Receiving from the SP-16 at ${main.ip}"
        }
        if (main != null) {
            val mine = Engine.streams.values.filter { it.ip == main.ip && now - it.lastSeenMs < 2000 }
            val ch = mine.sumOf { it.channels }
            val lost = mine.sumOf { it.lost }
            val mode = if (mine.any { it.name == "SP16-MASTER" }) "TRACKS" else if (main.name == "SP16-OUTS") "OUTPUTS" else main.name
            val twice = mine.any { it.copies > 0 }
            val rec = mine.sumOf { it.recovered }
            source.text = "$mode · ${mine.size} stream${if (mine.size == 1) "" else "s"}, $ch ch · lost packets $lost" +
                (if (twice) " · SEND TWICE on, $rec recovered" else "") +
                if (Engine.monitorOn && Engine.monitor.underruns > 0) " · monitor gaps ${Engine.monitor.underruns}" else ""
            meter.set(main.peak[0], main.peak[minOf(1, main.channels - 1)])
            main.peak.fill(0f)
        } else { source.text = ""; meter.set(0f, 0f) }

        val t = Engine.take
        if (t != null) {
            recBtn.text = "STOP  " + fmtTime(now - t.startedMs)
            recBtn.setTextColor(Color.WHITE); recBtn.background = pill(rec, true)
            recInfo.text = (if (Engine.video != null) "Filming · " else "") + "${t.files} file${if (t.files == 1) "" else "s"} · ${fmtSize(t.bytes)}" +
                (if (t.dropped.get() > 0) " · ${t.dropped.get()} packets not written (phone too slow)" else "") +
                (t.error?.let { "\n$it" } ?: "")
            window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        } else {
            recBtn.text = "RECORD"
            recBtn.setTextColor(if (main != null) rec else dim); recBtn.background = pill(if (main != null) rec else dim, false)
            val last = Engine.lastTake
            recInfo.text = when {
                last == null -> if (main == null) "RECORD starts as soon as you press it; the files fill in when the SP-16 sends." else ""
                !last.finished -> "Saving…"
                last.error != null -> "Saved with a problem: ${last.error}"
                else -> "Saved ${last.files} file${if (last.files == 1) "" else "s"} (${fmtSize(last.bytes)}) to ${last.folder}"
            } + (lastVideo?.let { v -> when {
                !v.finished -> "\nSaving the video…"
                v.error != null -> "\nVideo: ${v.error}"
                else -> "\nVideo saved to ${v.folder}"
            } } ?: "")
        }
        modeBtn.text = if (Engine.recordAll) "Record: ALL TRACKS" else "Record: MAIN"
        modeBtn.alpha = if (t != null) 0.4f else 1f
        monBtn.text = if (Engine.monitorOn) "Monitor: ON" else "Monitor: OFF"
        camBtn.text = if (cameraOn) "Camera: ON" else "Camera: OFF"
        camBtn.background = pill(if (cameraOn) ember else dim, false)
        camBtn.alpha = if (Engine.video != null) 0.4f else 1f
        flipBtn.alpha = if (cameraOn && Engine.video == null) 1f else 0.4f
        camera?.error?.let { if (cameraOn) source.text = it }
        monBtn.background = pill(if (Engine.monitorOn) ember else dim, false)
    }

    // two horizontal peak bars (L, R), dBFS scale -60..0, with hold-free decay
    private inner class Meter(ctx: Context) : View(ctx) {
        private var l = 0f; private var r = 0f
        private val track = Paint().apply { color = Color.parseColor("#2A231E") }
        private val bar = Paint().apply { color = ember }
        private val hot = Paint().apply { color = rec }
        fun set(pl: Float, pr: Float) {
            fun db(v: Float) = if (v <= 0.001f) 0f else ((20 * Math.log10(v.toDouble()) + 60) / 60).toFloat().coerceIn(0f, 1f)
            l = maxOf(db(pl), l - 0.03f); r = maxOf(db(pr), r - 0.03f); invalidate()
        }
        override fun onDraw(c: Canvas) {
            val h = height / 2f - dp(3f); val w = width.toFloat()
            for ((i, v) in listOf(l, r).withIndex()) {
                val y = i * (h + dp(6f))
                c.drawRoundRect(0f, y, w, y + h, dp(4f), dp(4f), track)
                c.drawRoundRect(0f, y, w * v, y + h, dp(4f), dp(4f), if (v > 0.985f) hot else bar)
            }
        }
    }
}
