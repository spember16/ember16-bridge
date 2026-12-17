// EMBERLINE on a phone: the screens (design: the "EMBERLINE Phone App" canvas, 2026-12-17).
//  MAIN    status line, then either the "send the SP-16 to this phone" steps (nothing received yet) or the recorder:
//          L/R meters, the REC button (timer, level strip and STOP while recording), MAIN MIX / ALL TRACKS, the MONITOR /
//          CAMERA / TAKES tiles and the last take. Nothing scrolls, so RECORD is always where the thumb expects it.
//  CAMERA  the picture full screen, controls on top: close, status, flip, levels, the shutter (films the SP-16's mix
//          as the sound), the last take, MONITOR.
//  TAKES   recordings by day: play, share, delete.
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.content.res.ColorStateList
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.os.StatFs
import android.provider.Settings
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.style.StyleSpan
import android.util.Size
import android.util.TypedValue
import android.view.Gravity
import android.view.OrientationEventListener
import android.view.TextureView
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import java.text.SimpleDateFormat
import java.util.Calendar
import java.util.Locale

class MainActivity : Activity() {
    private lateinit var reg: Typeface
    private lateinit var semi: Typeface
    private lateinit var cond: Typeface
    private lateinit var condBold: Typeface
    private val ui = Handler(Looper.getMainLooper())

    private enum class Screen { MAIN, CAMERA, TAKES }
    private var screen = Screen.MAIN
    private lateinit var root: FrameLayout
    private lateinit var mainScreen: LinearLayout
    private lateinit var cameraScreen: FrameLayout
    private lateinit var takesScreen: LinearLayout

    // main
    private lateinit var recChip: TextView
    private lateinit var infoBtn: View
    private lateinit var statusDot: View
    private lateinit var statusTitle: TextView
    private lateinit var statusSub: TextView
    private lateinit var waitingPanel: LinearLayout
    private lateinit var sendToValue: TextView
    private lateinit var readyPanel: LinearLayout
    private lateinit var meters: Meters
    private lateinit var timer: TextView
    private lateinit var timerSub: TextView
    private lateinit var strip: LevelStrip
    private lateinit var recButton: RecButton
    private lateinit var recLine: TextView
    private lateinit var recSub: TextView
    private lateinit var segMain: TextView
    private lateinit var segAll: TextView
    private lateinit var segBox: LinearLayout
    private lateinit var tileMon: LinearLayout
    private lateinit var tileCam: LinearLayout
    private lateinit var tileTakes: LinearLayout
    private lateinit var lastCard: LinearLayout
    private lateinit var lastLine: TextView

    // camera
    private lateinit var preview: TextureView
    private var camera: Camera? = null
    private lateinit var camTop: LinearLayout
    private lateinit var camBottom: LinearLayout
    private lateinit var camChip: TextView
    private lateinit var camFlip: View
    private lateinit var camMeters: VMeters
    private lateinit var shutter: ShutterButton
    private lateinit var chipAll: TextView
    private lateinit var camMon: ImageView
    private lateinit var camThumb: ImageView
    private var deviceRotation = 0
    private lateinit var orient: OrientationEventListener

    // takes
    private lateinit var takesList: LinearLayout
    private lateinit var takesFree: TextView
    private var takes: List<TakeInfo> = emptyList()
    private var openTake: String? = null

    private var lastVideo: VideoTake? = null
    private var driveCheckMs = 0L
    @Volatile private var driveReady = false
    @Volatile private var driveInfo: Pair<String, Long?>? = null
    private var manualTick = 0
    private lateinit var storageSheet: FrameLayout
    private lateinit var storageBody: LinearLayout
    private val lossHist = ArrayDeque<Pair<Long, Long>>()      // (time, lost so far) for "losing sound"
    private var stripTick = 0
    private var lastFinishedSeen: Take? = null

    // ---- building blocks ----
    private fun dp(v: Float) = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, resources.displayMetrics)
    private fun dpi(v: Float) = dp(v).toInt()
    private fun text(size: Float, color: Int, face: Typeface = reg, s: CharSequence = "") = TextView(this).apply {
        setTextSize(TypedValue.COMPLEX_UNIT_SP, size); setTextColor(color); typeface = face; text = s; includeFontPadding = false
    }
    private fun rounded(fill: Int, radius: Float, stroke: Int = 0) = GradientDrawable().apply {
        setColor(fill); cornerRadius = dp(radius); if (stroke != 0) setStroke(dpi(1f), stroke)
    }
    private fun oval(fill: Int, stroke: Int = 0) = GradientDrawable().apply { shape = GradientDrawable.OVAL; setColor(fill); if (stroke != 0) setStroke(dpi(1f), stroke) }
    private fun icon(res: Int, color: Int, sizeDp: Float = 22f) = ImageView(this).apply {
        setImageResource(res); imageTintList = ColorStateList.valueOf(color)
        layoutParams = LinearLayout.LayoutParams(dpi(sizeDp), dpi(sizeDp))
    }
    private fun lp(w: Int, h: Int, weight: Float = 0f, top: Float = 0f) = LinearLayout.LayoutParams(w, h, weight).apply { topMargin = dpi(top) }
    private fun col() = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    private fun row() = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
    private fun circleButton(res: Int, desc: String, fill: Int, stroke: Int, sizeDp: Float, onClick: () -> Unit) = FrameLayout(this).apply {
        background = oval(fill, stroke); contentDescription = desc; isClickable = true; isFocusable = true
        setOnClickListener { onClick() }
        addView(icon(res, if (stroke != 0) Pal.dim2 else Pal.fg, 20f), FrameLayout.LayoutParams(dpi(20f), dpi(20f), Gravity.CENTER))
        layoutParams = LinearLayout.LayoutParams(dpi(sizeDp), dpi(sizeDp))
    }
    private fun bold(vararg parts: Pair<String, Boolean>): CharSequence {
        val b = SpannableStringBuilder()
        for ((s, isBold) in parts) { val st = b.length; b.append(s); if (isBold) b.setSpan(StyleSpan(Typeface.BOLD), st, b.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE) }
        return b
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        reg = resources.getFont(R.font.barlow_regular); semi = resources.getFont(R.font.barlow_semibold)
        cond = resources.getFont(R.font.barlowcondensed_semibold); condBold = resources.getFont(R.font.barlowcondensed_bold)
        window.statusBarColor = Color.TRANSPARENT; window.navigationBarColor = Color.TRANSPARENT
        Engine.deviceName = phoneName()
        Engine.recordAll = getPreferences(Context.MODE_PRIVATE).getBoolean("all", false)

        root = FrameLayout(this).apply { setBackgroundColor(Pal.bg) }
        mainScreen = buildMain(); cameraScreen = buildCamera(); takesScreen = buildTakes()
        root.addView(mainScreen, FrameLayout.LayoutParams(-1, -1))
        root.addView(cameraScreen, FrameLayout.LayoutParams(-1, -1))
        root.addView(takesScreen, FrameLayout.LayoutParams(-1, -1))
        buildSheet().let { storageSheet = it.first; storageBody = it.second }
        root.addView(storageSheet, FrameLayout.LayoutParams(-1, -1))
        // edge to edge: the system bars' room goes to padding (the camera picture stays full screen)
        root.setOnApplyWindowInsetsListener { _, ins ->
            @Suppress("DEPRECATION") val t = ins.systemWindowInsetTop
            @Suppress("DEPRECATION") val b = ins.systemWindowInsetBottom
            mainScreen.setPadding(dpi(20f), t + dpi(12f), dpi(20f), b + dpi(16f))
            takesScreen.setPadding(dpi(12f), t + dpi(12f), dpi(12f), b + dpi(16f))
            camTop.setPadding(dpi(16f), t + dpi(12f), dpi(16f), 0)
            camBottom.setPadding(dpi(24f), dpi(18f), dpi(24f), b + dpi(18f))
            storageBody.setPadding(dpi(20f), dpi(18f), dpi(20f), b + dpi(24f))
            camSheetBody.setPadding(dpi(20f), dpi(18f), dpi(20f), b + dpi(24f))
            ins
        }
        setContentView(root)
        show(Screen.MAIN)

        orient = object : OrientationEventListener(this) {
            override fun onOrientationChanged(d: Int) { if (d != ORIENTATION_UNKNOWN) deviceRotation = ((d + 45) / 90 * 90) % 360 }
        }
        if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED)
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
    }

    // ---- MAIN ----
    private fun buildMain(): LinearLayout {
        val m = col()
        val header = row()
        header.addView(text(28f, Pal.ember, condBold, "EMBERLINE").apply { letterSpacing = 0.06f })
        header.addView(View(this), lp(0, 1, 1f))
        recChip = text(15f, Color.parseColor("#FF7A70"), condBold, "●  REC").apply {
            letterSpacing = 0.08f; background = rounded(Color.argb(41, 229, 50, 43), 16f)
            setPadding(dpi(12f), dpi(6f), dpi(12f), dpi(6f)); visibility = View.GONE
        }
        header.addView(recChip)
        infoBtn = row().apply {
            addView(circleButton(R.drawable.ic_settings, "Where takes go", Color.TRANSPARENT, Pal.line, 44f) { showStorageSheet(true) })
            addView(circleButton(R.drawable.ic_info, "How it works", Color.TRANSPARENT, Pal.line, 44f) { showHelp() }.apply { (layoutParams as LinearLayout.LayoutParams).marginStart = dpi(8f) })
        }
        header.addView(infoBtn)
        m.addView(header, lp(-1, dpi(44f)))

        val status = row().apply { background = rounded(Pal.card, 14f); setPadding(dpi(14f), dpi(12f), dpi(14f), dpi(12f)) }
        statusDot = View(this).apply { background = oval(Pal.warn) }
        status.addView(statusDot, LinearLayout.LayoutParams(dpi(10f), dpi(10f)).apply { marginEnd = dpi(12f) })
        val st = col()
        statusTitle = text(16f, Pal.fg, semi); statusSub = text(13f, Pal.dim).apply { setPadding(0, dpi(3f), 0, 0); maxLines = 1 }
        st.addView(statusTitle); st.addView(statusSub)
        status.addView(st, lp(0, -2, 1f))
        m.addView(status, lp(-1, -2, 0f, 14f))

        waitingPanel = buildWaiting(); m.addView(waitingPanel, lp(-1, 0, 1f))
        readyPanel = buildReady(); m.addView(readyPanel, lp(-1, 0, 1f))
        return m
    }

    private fun buildWaiting(): LinearLayout {
        val w = col().apply { gravity = Gravity.CENTER_VERTICAL }
        w.addView(View(this), lp(1, 0, 1f))
        w.addView(text(30f, Pal.fg, semi, "Send the SP-16 to this phone").apply { setLineSpacing(0f, 1.1f) }, lp(-1, -2))
        fun step(n: Int, s: CharSequence) = row().apply {
            gravity = Gravity.TOP
            addView(text(16f, Pal.emberLight, condBold, n.toString()).apply { gravity = Gravity.CENTER; background = oval(Pal.track) }, LinearLayout.LayoutParams(dpi(28f), dpi(28f)).apply { marginEnd = dpi(14f) })
            addView(text(16f, Pal.fg, reg, s).apply { setLineSpacing(0f, 1.25f); setPadding(0, dpi(5f), 0, 0) }, lp(0, -2, 1f))
        }
        w.addView(step(1, bold("On the SP-16, open " to false, "UTILITY" to true, " and scroll to " to false, "NETWORK AUDIO" to true, "." to false)), lp(-1, -2, 0f, 22f))
        w.addView(step(2, bold("Set " to false, "SEND" to true, " to " to false, "OUTPUTS 8CH" to true, "." to false)), lp(-1, -2, 0f, 14f))
        w.addView(step(3, bold("Set " to false, "SEND TO" to true, " to this phone:" to false)), lp(-1, -2, 0f, 14f))

        val box = col().apply { background = rounded(Color.parseColor("#0E0C0B"), 12f, Pal.line); clipToOutline = true }
        fun sp16Row(k: String, v: String, sel: Boolean = false): TextView {
            val r = row().apply { setPadding(dpi(14f), dpi(9f), dpi(14f), dpi(9f)); if (sel) setBackgroundColor(Color.parseColor("#D2A58C")) }
            val c = if (sel) Color.parseColor("#1A1411") else Color.parseColor("#CFC6BE")
            r.addView(text(15f, c, cond, k), LinearLayout.LayoutParams(dpi(104f), -2))
            val vt = text(15f, c, cond, v).apply { maxLines = 1 }
            r.addView(vt, lp(0, -2, 1f)); box.addView(r); return vt
        }
        box.addView(text(15f, Color.parseColor("#CFC6BE"), cond, "NETWORK AUDIO").apply { setBackgroundColor(Color.parseColor("#2B2622")); setPadding(dpi(14f), dpi(8f), dpi(14f), dpi(8f)) })
        sp16Row("SEND", "OUTPUTS 8CH")
        sendToValue = sp16Row("▶ SEND TO", "", true)
        sp16Row("SEND TWICE", "ON (PHONE ONLY)")
        w.addView(box, lp(-1, -2, 0f, 22f))
        w.addView(text(14f, Pal.dim, reg, "Pick the phone, not ALL: sending to everyone over Wi-Fi loses most of the sound. SEND TWICE turns on by itself.").apply { setLineSpacing(0f, 1.3f) }, lp(-1, -2, 0f, 18f))
        w.addView(View(this), lp(1, 0, 1f))
        val tip = row().apply { background = rounded(Color.TRANSPARENT, 14f, Pal.line); setPadding(dpi(14f), dpi(12f), dpi(14f), dpi(12f)) }
        tip.addView(icon(R.drawable.ic_wifi, Pal.dim2).apply { (layoutParams as LinearLayout.LayoutParams).marginEnd = dpi(12f) })
        tip.addView(text(14f, Color.parseColor("#CFC6BE"), reg, "Phone and SP-16 on the same network. The SP-16 can be on a cable to the router.").apply { setLineSpacing(0f, 1.25f) }, lp(0, -2, 1f))
        w.addView(tip, lp(-1, -2))
        return w
    }

    private fun buildReady(): LinearLayout {
        val r = col()
        meters = Meters(this, cond); r.addView(meters, lp(-1, -2, 0f, 16f))

        val center = col().apply { gravity = Gravity.CENTER }
        timer = text(64f, Pal.fg, cond, "0:00").apply { fontFeatureSettings = "tnum"; gravity = Gravity.CENTER }
        timerSub = text(14f, Pal.dim, reg).apply { gravity = Gravity.CENTER; setPadding(0, dpi(6f), 0, 0) }
        strip = LevelStrip(this)
        recButton = RecButton(this, condBold).apply { contentDescription = "Record"; isClickable = true; setOnClickListener { toggleRecord(false) } }
        recLine = text(17f, Pal.fg, semi).apply { gravity = Gravity.CENTER }
        recSub = text(13f, Pal.dim).apply { gravity = Gravity.CENTER; setPadding(0, dpi(4f), 0, 0) }
        center.addView(timer, lp(-2, -2)); center.addView(timerSub, lp(-2, -2))
        center.addView(strip, lp(-1, dpi(40f), 0f, 10f))
        center.addView(recButton, lp(dpi(212f), dpi(212f), 0f, 8f))
        center.addView(recLine, lp(-2, -2, 0f, 8f)); center.addView(recSub, lp(-2, -2))
        r.addView(center, lp(-1, 0, 1f))

        segBox = row().apply { background = rounded(Pal.card, 14f); setPadding(dpi(4f), dpi(4f), dpi(4f), dpi(4f)) }
        fun seg(s: String, all: Boolean) = text(15f, Pal.dim2, semi, s).apply {
            gravity = Gravity.CENTER; isClickable = true; contentDescription = s
            setOnClickListener { if (Engine.take == null) { Engine.recordAll = all; getPreferences(Context.MODE_PRIVATE).edit().putBoolean("all", all).apply(); refresh() } }
        }
        segMain = seg("Main mix", false); segAll = seg("All tracks", true)
        segBox.addView(segMain, lp(0, dpi(44f), 1f)); segBox.addView(segAll, lp(0, dpi(44f), 1f).apply { marginStart = dpi(4f) })
        r.addView(segBox, lp(-1, -2, 0f, 14f))

        val tiles = row()
        fun tile(res: Int, s: String, onClick: () -> Unit) = col().apply {
            gravity = Gravity.CENTER; background = rounded(Color.TRANSPARENT, 14f, Pal.line); isClickable = true; contentDescription = s
            setOnClickListener { onClick() }
            addView(icon(res, Pal.fg)); addView(text(13f, Pal.fg, semi, s).apply { setPadding(0, dpi(4f), 0, 0); gravity = Gravity.CENTER })
        }
        tileMon = tile(R.drawable.ic_headphones, "Monitor") { Engine.setMonitor(!Engine.monitorOn); refresh() }
        tileCam = tile(R.drawable.ic_camera, "Camera") { if (Engine.take == null) openCamera() }
        tileTakes = tile(R.drawable.ic_music, "Takes") { show(Screen.TAKES) }
        tiles.addView(tileMon, lp(0, dpi(64f), 1f))
        tiles.addView(tileCam, lp(0, dpi(64f), 1f).apply { marginStart = dpi(10f) })
        tiles.addView(tileTakes, lp(0, dpi(64f), 1f).apply { marginStart = dpi(10f) })
        r.addView(tiles, lp(-1, -2, 0f, 14f))

        lastCard = row().apply { background = rounded(Pal.card, 14f); setPadding(dpi(14f), dpi(12f), dpi(14f), dpi(12f)); isClickable = true; setOnClickListener { show(Screen.TAKES) } }
        val lc = col()
        lc.addView(text(13f, Pal.dim, reg, "Last take"))
        lastLine = text(15f, Pal.fg, semi).apply { setPadding(0, dpi(3f), 0, 0); maxLines = 1 }
        lc.addView(lastLine)
        lastCard.addView(lc, lp(0, -2, 1f))
        lastCard.addView(icon(R.drawable.ic_chevron, Pal.dim, 18f))
        r.addView(lastCard, lp(-1, -2, 0f, 14f))
        return r
    }

    // where takes go: the phone or a folder on a USB drive
    private fun showStorageSheet(open: Boolean) {
        val b = storageBody
        b.removeAllViews()
        b.addView(text(20f, Pal.fg, semi, "Where takes go"))
        val tree = Storage.tree(this)
        val useDrive = Storage.useDrive(this) && tree != null
        choiceRow(b, "Save to", listOf("This phone" to true, "USB drive" to true), if (useDrive) 1 else 0) { i ->
            if (i == 1 && tree == null) pickDriveFolder() else { Storage.setUseDrive(this, i == 1); showStorageSheet(false); refresh() }
        }
        val info = driveInfo
        val state = when {
            tree == null -> "No folder on a drive chosen yet. Plug in a USB-C drive, then choose a folder on it."
            driveReady && info != null -> "${info.first}" + (info.second?.let { " · ${size(it)} free" } ?: "")
            driveReady -> "The drive folder is ready."
            else -> "The drive is not plugged in. Takes go to the phone until it is."
        }
        b.addView(text(14f, if (tree != null && !driveReady && useDrive) Pal.warn else Pal.dim2, reg, state).apply { setLineSpacing(0f, 1.3f) }, lp(-1, -2, 0f, 14f))
        b.addView(text(15f, Pal.fg, semi, if (tree == null) "Choose a folder on the drive" else "Choose a different folder").apply {
            gravity = Gravity.CENTER; background = rounded(Color.TRANSPARENT, 12f, Pal.line); isClickable = true
            setOnClickListener { pickDriveFolder() }
        }, lp(-1, dpi(48f), 0f, 14f))
        b.addView(text(13f, Pal.dim, reg, "On the drive each take is a folder EMBERLINE/<date and time>/ with its WAVs and videos together. " +
            "On the phone: Music/EMBERLINE and Movies/EMBERLINE.").apply { setLineSpacing(0f, 1.3f) }, lp(-1, -2, 0f, 14f))
        if (open) storageSheet.visibility = View.VISIBLE
    }

    private fun pickDriveFolder() {
        @Suppress("DEPRECATION")
        try { startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).addFlags(Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION or Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION), 3) }
        catch (_: Exception) { toastLine("This phone has no folder picker") }
    }

    private fun showHelp() {
        AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
            .setTitle("How EMBERLINE works")
            .setMessage("The SP-16 sends its sound over the network (UTILITY > NETWORK AUDIO). This phone receives it and records " +
                "exactly what the SP-16 sent: 24-bit, 44.1 kHz WAV files in Music/EMBERLINE.\n\n" +
                "Main mix records the stereo mix. All tracks records every track as its own file (set SEND to TRACKS 16X2 on the " +
                "SP-16; best near the router).\n\n" +
                "Monitor plays the mix on this phone about 0.1 s late: for checking, not for playing along.\n\n" +
                "Camera films the jam with the SP-16's mix as the sound, not the phone's microphone. Videos go to Movies/EMBERLINE.\n\n" +
                "Stay close to the router. If the status says sound is being lost, move closer.")
            .setPositiveButton("OK", null).show()
    }

    // ---- CAMERA ----
    private lateinit var camSet: CamSettings
    private var frontCam: Camera? = null
    private lateinit var frontPreview: TextureView
    private lateinit var frontBox: FrameLayout
    private lateinit var camLabel: TextView
    private lateinit var zoomRow: LinearLayout
    private lateinit var manualRow: LinearLayout
    private lateinit var sliderRow: LinearLayout
    private lateinit var sliderLabel: TextView
    private lateinit var slider: android.widget.SeekBar
    private lateinit var sliderAuto: TextView
    private lateinit var camSheet: FrameLayout
    private lateinit var camSheetBody: LinearLayout
    private var manualSel: String? = null              // EV / ISO / SHUTTER / FOCUS / WB, its slider shown
    private var pip: PipCompositor? = null
    private var sliderBusy = false

    private val dualOn get() = camSet.dual != 0

    private fun buildCamera(): FrameLayout {
        camSet = CamSettings(getPreferences(Context.MODE_PRIVATE))
        val c = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        preview = TextureView(this).apply {
            surfaceTextureListener = object : TextureView.SurfaceTextureListener {
                override fun onSurfaceTextureAvailable(t: android.graphics.SurfaceTexture, w: Int, h: Int) { if (screen == Screen.CAMERA) startCameras() }
                override fun onSurfaceTextureSizeChanged(t: android.graphics.SurfaceTexture, w: Int, h: Int) { camera?.fitPreview() }
                override fun onSurfaceTextureDestroyed(t: android.graphics.SurfaceTexture) = true
                override fun onSurfaceTextureUpdated(t: android.graphics.SurfaceTexture) {}
            }
        }
        c.addView(preview, FrameLayout.LayoutParams(-1, -1))

        // dual: the front camera's own preview, top right
        frontBox = FrameLayout(this).apply { background = rounded(Pal.fg, 14f); setPadding(dpi(2f), dpi(2f), dpi(2f), dpi(2f)); visibility = View.GONE }
        frontPreview = TextureView(this).apply {
            surfaceTextureListener = object : TextureView.SurfaceTextureListener {
                override fun onSurfaceTextureAvailable(t: android.graphics.SurfaceTexture, w: Int, h: Int) { if (screen == Screen.CAMERA && dualOn) frontCam?.open() }
                override fun onSurfaceTextureSizeChanged(t: android.graphics.SurfaceTexture, w: Int, h: Int) { frontCam?.fitPreview() }
                override fun onSurfaceTextureDestroyed(t: android.graphics.SurfaceTexture) = true
                override fun onSurfaceTextureUpdated(t: android.graphics.SurfaceTexture) {}
            }
        }
        val inner = FrameLayout(this).apply { background = rounded(Color.BLACK, 12f); clipToOutline = true }
        inner.addView(frontPreview, FrameLayout.LayoutParams(-1, -1))
        frontBox.addView(inner, FrameLayout.LayoutParams(-1, -1))
        c.addView(frontBox, FrameLayout.LayoutParams(dpi(104f), dpi(184f), Gravity.TOP or Gravity.END).apply { topMargin = dpi(150f); marginEnd = dpi(16f) })

        val topCol = col()
        camTop = row()
        camTop.addView(circleButton(R.drawable.ic_close, "Close camera", Color.argb(115, 0, 0, 0), 0, 44f) { closeCamera() })
        camTop.addView(View(this), lp(0, 1, 1f))
        camChip = text(14f, Pal.fg, semi).apply { background = rounded(Color.argb(128, 0, 0, 0), 18f); setPadding(dpi(14f), dpi(8f), dpi(14f), dpi(8f)) }
        camTop.addView(camChip)
        camTop.addView(View(this), lp(0, 1, 1f))
        camTop.addView(circleButton(R.drawable.ic_settings, "Camera setup", Color.argb(115, 0, 0, 0), 0, 44f) { if (Engine.take == null) showCamSheet(true) })
        camFlip = circleButton(R.drawable.ic_flip, "Flip camera", Color.argb(115, 0, 0, 0), 0, 44f) {
            if (Engine.videos.isEmpty() && !dualOn) { camera?.flip(); manualSel = null; buildZoomRow(); refreshManual() }
        }
        camTop.addView(camFlip, LinearLayout.LayoutParams(dpi(44f), dpi(44f)).apply { marginStart = dpi(8f) })
        topCol.addView(camTop)
        camLabel = text(13f, Pal.fg, semi).apply {
            background = rounded(Color.argb(115, 0, 0, 0), 12f); setPadding(dpi(10f), dpi(5f), dpi(10f), dpi(5f)); isClickable = true
            contentDescription = "Camera setup"; setOnClickListener { if (Engine.take == null) showCamSheet(true) }
        }
        topCol.addView(LinearLayout(this).apply { gravity = Gravity.CENTER_HORIZONTAL; addView(camLabel) }, lp(-1, -2, 0f, 8f))
        c.addView(topCol, FrameLayout.LayoutParams(-1, -2, Gravity.TOP))

        camMeters = VMeters(this).apply { background = rounded(Color.argb(115, 0, 0, 0), 10f); contentDescription = "Levels" }
        c.addView(camMeters, FrameLayout.LayoutParams(dpi(22f), dpi(160f), Gravity.START or Gravity.TOP).apply { marginStart = dpi(16f); topMargin = dpi(150f) })

        camBottom = col().apply {
            background = GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, intArrayOf(Color.argb(0, 11, 9, 8), Color.argb(200, 11, 9, 8), Color.argb(235, 11, 9, 8)))
        }
        // manual: a slider for the chosen control
        sliderRow = row().apply { visibility = View.GONE; background = rounded(Color.argb(150, 0, 0, 0), 14f); setPadding(dpi(12f), dpi(4f), dpi(6f), dpi(4f)) }
        sliderLabel = text(14f, Pal.fg, semi).apply { minWidth = dpi(88f) }
        slider = android.widget.SeekBar(this).apply {
            max = 1000; progressTintList = ColorStateList.valueOf(Pal.ember); thumbTintList = ColorStateList.valueOf(Pal.fg)
            setOnSeekBarChangeListener(object : android.widget.SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(sb: android.widget.SeekBar, p: Int, user: Boolean) { if (user) applySlider(p) }
                override fun onStartTrackingTouch(sb: android.widget.SeekBar) { sliderBusy = true }
                override fun onStopTrackingTouch(sb: android.widget.SeekBar) { sliderBusy = false }
            })
        }
        sliderAuto = text(13f, Pal.emberLight, semi, "Auto").apply {
            gravity = Gravity.CENTER; setPadding(dpi(10f), dpi(10f), dpi(10f), dpi(10f)); isClickable = true
            setOnClickListener { autoOne(manualSel) }
        }
        sliderRow.addView(sliderLabel); sliderRow.addView(slider, lp(0, dpi(44f), 1f)); sliderRow.addView(sliderAuto)
        camBottom.addView(sliderRow, lp(-1, -2))
        // manual: the controls with their live readouts
        manualRow = row()
        camBottom.addView(android.widget.HorizontalScrollView(this).apply { isHorizontalScrollBarEnabled = false; addView(manualRow) }, lp(-1, -2, 0f, 10f))
        // zoom stops
        zoomRow = row().apply { gravity = Gravity.CENTER }
        camBottom.addView(zoomRow, lp(-1, -2, 0f, 10f))

        val chips = row().apply { gravity = Gravity.CENTER }
        chips.addView(text(14f, Pal.bg, semi, "Video + main mix").apply { background = rounded(Pal.fg, 16f); setPadding(dpi(14f), dpi(7f), dpi(14f), dpi(7f)) })
        chipAll = text(14f, Color.parseColor("#CFC6BE"), semi, "+ all tracks").apply {
            setPadding(dpi(14f), dpi(7f), dpi(14f), dpi(7f)); isClickable = true; contentDescription = "Also record all tracks"
            setOnClickListener { if (Engine.take == null) { Engine.recordAll = !Engine.recordAll; getPreferences(Context.MODE_PRIVATE).edit().putBoolean("all", Engine.recordAll).apply(); refresh() } }
        }
        chips.addView(chipAll, LinearLayout.LayoutParams(-2, -2).apply { marginStart = dpi(8f) })
        camBottom.addView(chips, lp(-1, -2, 0f, 12f))
        val ctr = row()
        camThumb = ImageView(this).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP; background = rounded(Color.parseColor("#3B2A1E"), 12f, Color.argb(153, 241, 233, 225))
            clipToOutline = true; contentDescription = "Takes"; isClickable = true
            setOnClickListener { if (Engine.take == null) { closeCamera(); show(Screen.TAKES) } }
        }
        ctr.addView(camThumb, LinearLayout.LayoutParams(dpi(52f), dpi(52f)))
        ctr.addView(View(this), lp(0, 1, 1f))
        shutter = ShutterButton(this).apply { contentDescription = "Record video"; isClickable = true; setOnClickListener { toggleRecord(true) } }
        ctr.addView(shutter, LinearLayout.LayoutParams(dpi(84f), dpi(84f)))
        ctr.addView(View(this), lp(0, 1, 1f))
        camMon = ImageView(this).apply {
            setImageResource(R.drawable.ic_headphones); scaleType = ImageView.ScaleType.CENTER; contentDescription = "Monitor on headphones"
            background = oval(Color.argb(128, 0, 0, 0)); isClickable = true; setOnClickListener { Engine.setMonitor(!Engine.monitorOn); refresh() }
        }
        ctr.addView(camMon, LinearLayout.LayoutParams(dpi(52f), dpi(52f)))
        camBottom.addView(ctr, lp(-1, -2, 0f, 14f))
        camBottom.addView(text(13f, Pal.dim2, reg, "The sound comes from the SP-16, not the phone's mic").apply { gravity = Gravity.CENTER }, lp(-1, -2, 0f, 12f))
        c.addView(camBottom, FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM))

        camSheet = buildSheet().also { camSheetBody = it.second }.first
        c.addView(camSheet, FrameLayout.LayoutParams(-1, -1))
        return c
    }

    // a dimmed overlay with a panel at the bottom; tapping outside closes it
    private fun buildSheet(): Pair<FrameLayout, LinearLayout> {
        val scrim = FrameLayout(this).apply { setBackgroundColor(Color.argb(140, 0, 0, 0)); visibility = View.GONE; isClickable = true }
        val panel = col().apply { background = rounded(Pal.bg, 22f); setPadding(dpi(20f), dpi(18f), dpi(20f), dpi(28f)); isClickable = true }
        scrim.addView(ScrollView(this).apply { addView(panel) }, FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM))
        scrim.setOnClickListener { it.visibility = View.GONE }
        return scrim to panel
    }

    // one setting: a label and a row of options (greyed when this phone cannot do it)
    private fun choiceRow(into: LinearLayout, label: String, opts: List<Pair<String, Boolean>>, sel: Int, pick: (Int) -> Unit) {
        into.addView(text(13f, Pal.dim, semi, label), lp(-1, -2, 0f, 14f))
        val r = row().apply { background = rounded(Pal.card, 12f); setPadding(dpi(4f), dpi(4f), dpi(4f), dpi(4f)) }
        for ((i, o) in opts.withIndex()) {
            val (name, ok) = o
            r.addView(text(14f, if (i == sel) Pal.bg else if (ok) Pal.dim2 else Pal.line, semi, name).apply {
                gravity = Gravity.CENTER; background = if (i == sel) rounded(Pal.fg, 9f) else null
                isClickable = ok; contentDescription = "$label $name"
                if (ok) setOnClickListener { pick(i) }
            }, lp(0, dpi(40f), 1f).apply { if (i > 0) marginStart = dpi(4f) })
        }
        into.addView(r, lp(-1, -2, 0f, 6f))
    }

    private fun showCamSheet(open: Boolean) {
        val b = camSheetBody
        b.removeAllViews()
        b.addView(text(20f, Pal.fg, semi, "Camera setup"))
        val back = (camera?.caps ?: camera?.loadCaps())
        val front = frontCam?.caps ?: frontCam?.loadCaps()
        fun capsOk(f: (CamCaps) -> Boolean) = back?.let(f) ?: true
        val dualPossible = camera?.let { it.cameraId(true) != null } ?: true
        choiceRow(b, "Mode", listOf("Single" to true, "Dual" to dualPossible), if (dualOn) 1 else 0) { i ->
            camSet.dual = if (i == 1) camSet.dualKind else 0
            if (dualOn && camSet.res > 1080) camSet.res = 1080
            applySetup()
        }
        if (dualOn) choiceRow(b, "Dual records", listOf("Picture-in-picture" to true, "Two files" to true), camSet.dual - 1) { i ->
            camSet.dual = i + 1; camSet.dualKind = i + 1; applySetup()
        }
        val resOpts = listOf(720, 1080, 2160)
        choiceRow(b, "Resolution", resOpts.map { r -> (if (r == 2160) "4K" else "${r}p") to (capsOk { it.hasSize(r) } && !(dualOn && r > 1080)) },
            resOpts.indexOf(camSet.res)) { i -> camSet.res = resOpts[i]; if (back != null && !back.hasFps(camSet.res, camSet.fps)) camSet.fps = 30; applySetup() }
        val fpsOpts = listOf(24, 30, 60)
        choiceRow(b, "Frame rate", fpsOpts.map { f -> "$f fps" to capsOk { it.hasFps(camSet.res, f) } }, fpsOpts.indexOf(camSet.fps)) { i -> camSet.fps = fpsOpts[i]; applySetup() }
        choiceRow(b, "Stabilisation", listOf("Off" to true, "On" to capsOk { it.stab }), if (camSet.stab) 1 else 0) { i -> camSet.stab = i == 1; applySetup() }
        choiceRow(b, "Quality", listOf("Standard" to true, "High" to true), camSet.quality) { i -> camSet.quality = i; applySetup() }
        b.addView(text(13f, Pal.dim, reg,
            "${(camSet.bitrate() / 1_000_000)} Mb/s video · about ${camSet.bitrate() / 8 / 1_000_000 * 60 + 2} MB a minute" +
                (if (dualOn) "\nDual: the front camera films at 720p" + (if (front == null && camera?.cameraId(true) == null) " (no front camera)" else "") else "") +
                "\nManual exposure, focus, white balance and zoom are on the camera screen.").apply { setLineSpacing(0f, 1.3f) }, lp(-1, -2, 0f, 16f))
        if (open) camSheet.visibility = View.VISIBLE
    }

    private fun applySetup() {
        camSet.save()
        showCamSheet(false)
        startCameras()
        refresh()
    }

    // open the camera(s) for the current mode
    private fun startCameras() {
        val back = camera ?: Camera(this, preview, camSet).also { camera = it }
        if (dualOn) {
            if (back.front) back.flip()
            back.forcedSize = if (camSet.res > 1080) android.util.Size(1920, 1080) else null
            val f = frontCam ?: Camera(this, frontPreview, camSet, startFront = true).also { frontCam = it }
            f.forcedSize = android.util.Size(1280, 720)
            frontBox.visibility = View.VISIBLE
            if (preview.isAvailable) back.open()
            if (frontPreview.isAvailable) f.open()
        } else {
            back.forcedSize = null
            frontCam?.close(); frontBox.visibility = View.GONE
            if (preview.isAvailable) back.open()
        }
        back.onOpened = { runOnUiThread { buildZoomRow(); refreshManual() } }
    }

    private fun buildZoomRow() {
        zoomRow.removeAllViews()
        val c = camera ?: return
        val stops = c.caps?.zoomStops() ?: return
        if (stops.size < 2) return
        for (z in stops) {
            val on = Math.abs(camSet.zoom - z) < 0.05f
            zoomRow.addView(text(13f, if (on) Pal.ember else Pal.fg, semi, if (z < 1f) ".${Math.round(z * 10)}" else "${z.toInt()}×").apply {
                gravity = Gravity.CENTER; background = oval(Color.argb(140, 0, 0, 0)); isClickable = true; contentDescription = "Zoom $z"
                setOnClickListener { camSet.zoom = z; camera?.update(); buildZoomRow() }
            }, LinearLayout.LayoutParams(dpi(40f), dpi(40f)).apply { marginStart = dpi(6f); marginEnd = dpi(6f) })
        }
    }

    // the manual controls: each pill shows its value (automatic ones in grey); a tap opens its slider
    private fun refreshManual() {
        val c = camera ?: return
        val caps = c.caps ?: return
        manualRow.removeAllViews()
        fun pill(key: String, value: String, manual: Boolean, ok: Boolean) {
            val sel = manualSel == key
            manualRow.addView(col().apply {
                gravity = Gravity.CENTER; setPadding(dpi(12f), dpi(6f), dpi(12f), dpi(6f))
                background = rounded(if (sel) Pal.fg else Color.argb(140, 0, 0, 0), 12f); isClickable = ok; alpha = if (ok) 1f else 0.4f
                contentDescription = "$key $value"
                addView(text(11f, if (sel) Pal.bg else Pal.dim2, cond, key).apply { gravity = Gravity.CENTER })
                addView(text(14f, if (sel) Pal.bg else if (manual) Pal.emberLight else Pal.fg, semi, value).apply { gravity = Gravity.CENTER })
                if (ok) setOnClickListener { manualSel = if (sel) null else key; refreshManual() }
            }, LinearLayout.LayoutParams(-2, -2).apply { marginEnd = dpi(8f) })
        }
        val evStepTxt = "%+.1f".format(camSet.ev * caps.evStep)
        pill("EV", if (camSet.ev == 0) "0" else evStepTxt, camSet.ev != 0, caps.evRange != null && !camSet.manualExposure)
        pill("ISO", (camSet.iso ?: c.lastIso).let { if (it > 0) "$it" else "Auto" }, camSet.manualExposure, caps.manualSensor)
        pill("SHUTTER", (camSet.shutterNs ?: c.lastShutterNs).let { if (it > 0) CamSettings.shutterLabel(it) else "Auto" }, camSet.manualExposure, caps.manualSensor)
        pill("FOCUS", camSet.focus?.let { if (it < 0.01f) "∞" else "%.1f m".format(1f / it) } ?: "Auto", camSet.focus != null, caps.minFocus > 0f)
        pill("WB", CamSettings.WB_NAMES[camSet.wb], camSet.wb != 0, caps.awb.size > 1)
        if (camSet.manualExposure || camSet.focus != null || camSet.wb != 0 || camSet.ev != 0)
            manualRow.addView(text(13f, Pal.emberLight, semi, "All auto").apply {
                gravity = Gravity.CENTER; setPadding(dpi(12f), dpi(12f), dpi(12f), dpi(12f)); isClickable = true
                setOnClickListener { camSet.resetManual(); manualSel = null; camera?.update(); frontCam?.update(); refreshManual() }
            })
        sliderRow.visibility = if (manualSel != null) View.VISIBLE else View.GONE
        if (manualSel != null && !sliderBusy) syncSlider()
    }

    private fun logPos(v: Double, lo: Double, hi: Double) = ((Math.log(v / lo) / Math.log(hi / lo)) * 1000).toInt().coerceIn(0, 1000)
    private fun logVal(p: Int, lo: Double, hi: Double) = lo * Math.pow(hi / lo, p / 1000.0)

    private fun syncSlider() {
        val c = camera ?: return; val caps = c.caps ?: return
        when (manualSel) {
            "EV" -> caps.evRange?.let { r -> slider.progress = ((camSet.ev - r.lower) * 1000 / maxOf(1, r.upper - r.lower)); sliderLabel.text = "EV " + "%+.1f".format(camSet.ev * caps.evStep) }
            "ISO" -> caps.isoRange?.let { r -> val v = (camSet.iso ?: c.lastIso).coerceIn(r.lower, r.upper); slider.progress = logPos(v.toDouble(), r.lower.toDouble(), r.upper.toDouble()); sliderLabel.text = "ISO $v" }
            "SHUTTER" -> caps.expRange?.let { r -> val hi = minOf(r.upper, 1_000_000_000L / camSet.fps); val v = (camSet.shutterNs ?: c.lastShutterNs).coerceIn(r.lower, hi)
                slider.progress = logPos(v.toDouble(), r.lower.toDouble(), hi.toDouble()); sliderLabel.text = CamSettings.shutterLabel(v) }
            "FOCUS" -> { val v = camSet.focus ?: c.lastFocus; slider.progress = (v / caps.minFocus * 1000).toInt().coerceIn(0, 1000); sliderLabel.text = if (v < 0.01f) "∞" else "%.2f m".format(1f / v) }
            "WB" -> { slider.progress = camSet.wb * 250; sliderLabel.text = CamSettings.WB_NAMES[camSet.wb] }
        }
        sliderAuto.visibility = if (manualSel == "WB" && camSet.wb == 0 || manualSel == "EV" && camSet.ev == 0) View.INVISIBLE else View.VISIBLE
    }

    private fun applySlider(p: Int) {
        val c = camera ?: return; val caps = c.caps ?: return
        when (manualSel) {
            "EV" -> caps.evRange?.let { r -> camSet.ev = r.lower + Math.round(p / 1000f * (r.upper - r.lower)) }
            "ISO" -> caps.isoRange?.let { r ->
                camSet.iso = logVal(p, r.lower.toDouble(), r.upper.toDouble()).toInt()
                if (camSet.shutterNs == null) camSet.shutterNs = c.lastShutterNs.takeIf { it > 0 } ?: (1_000_000_000L / camSet.fps / 2)
            }
            "SHUTTER" -> caps.expRange?.let { r ->
                val hi = minOf(r.upper, 1_000_000_000L / camSet.fps)
                camSet.shutterNs = logVal(p, r.lower.toDouble(), hi.toDouble()).toLong()
                if (camSet.iso == null) camSet.iso = c.lastIso.takeIf { it > 0 } ?: 400
            }
            "FOCUS" -> camSet.focus = p / 1000f * caps.minFocus
            "WB" -> camSet.wb = Math.round(p / 250f).coerceIn(0, 4)
        }
        c.update(); frontCam?.update()
        syncSlider(); refreshManual()
    }

    private fun autoOne(key: String?) {
        when (key) { "EV" -> camSet.ev = 0; "ISO", "SHUTTER" -> { camSet.iso = null; camSet.shutterNs = null }; "FOCUS" -> camSet.focus = null; "WB" -> camSet.wb = 0 }
        camera?.update(); frontCam?.update(); refreshManual()
    }

    private fun openCamera() {
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) { requestPermissions(arrayOf(Manifest.permission.CAMERA), 2); return }
        show(Screen.CAMERA)
        startCameras()
    }

    private fun closeCamera() {
        stopVideo()                                   // the film ends; a WAV take started with it goes on
        camera?.close(); frontCam?.close()
        camSheet.visibility = View.GONE
        show(Screen.MAIN)
    }

    // ---- TAKES ----
    private fun buildTakes(): LinearLayout {
        val t = col()
        val head = row()
        head.addView(circleButton(R.drawable.ic_back, "Back", Color.TRANSPARENT, 0, 44f) { show(Screen.MAIN) })
        head.addView(text(24f, Pal.fg, semi, "Takes").apply { setPadding(dpi(8f), 0, 0, 0) })
        head.addView(View(this), lp(0, 1, 1f))
        takesFree = text(13f, Pal.dim).apply { setPadding(0, 0, dpi(8f), 0) }
        head.addView(takesFree)
        t.addView(head, lp(-1, dpi(44f)))
        takesList = col().apply { setPadding(dpi(8f), dpi(8f), dpi(8f), dpi(8f)) }
        t.addView(ScrollView(this).apply { addView(takesList); isVerticalScrollBarEnabled = false }, lp(-1, 0, 1f, 8f))
        t.addView(text(13f, Pal.dim, reg, "Saved in Music/EMBERLINE and Movies/EMBERLINE.\nShare sends the WAVs or the video to any app.").apply { gravity = Gravity.CENTER; setLineSpacing(0f, 1.3f) }, lp(-1, -2, 0f, 8f))
        return t
    }

    private fun dayLabel(t: TakeInfo): String {
        val d = t.date ?: return "Earlier"
        val c = Calendar.getInstance(); val today = c.get(Calendar.DAY_OF_YEAR) to c.get(Calendar.YEAR)
        c.add(Calendar.DAY_OF_YEAR, -1); val yday = c.get(Calendar.DAY_OF_YEAR) to c.get(Calendar.YEAR)
        val k = Calendar.getInstance().apply { time = d }.let { it.get(Calendar.DAY_OF_YEAR) to it.get(Calendar.YEAR) }
        return when (k) { today -> "Today"; yday -> "Yesterday"; else -> SimpleDateFormat("EEE d MMM", Locale.getDefault()).format(d) }
    }
    private fun clock(t: TakeInfo) = t.date?.let { SimpleDateFormat("HH:mm", Locale.getDefault()).format(it) } ?: t.name
    private fun dur(s: Long) = if (s >= 3600) "%d:%02d:%02d".format(s / 3600, (s / 60) % 60, s % 60) else "%d:%02d".format(s / 60, s % 60)
    private fun size(b: Long) = if (b >= 1L shl 30) "%.1f GB".format(b / 1073741824.0) else "%d MB".format(maxOf(1L, b / 1048576))

    private fun loadTakes() {
        Thread {
            val l = try { TakeStore.load(this) } catch (_: Exception) { emptyList() }
            runOnUiThread { takes = l; renderTakes(); renderLast() }
        }.start()
    }

    private fun renderTakes() {
        takesFree.text = "${size(freeBytes())} free"
        takesList.removeAllViews()
        if (takes.isEmpty()) {
            takesList.addView(text(16f, Pal.dim, reg, "No takes yet. Press REC on the main screen to record the SP-16.").apply { setLineSpacing(0f, 1.3f); setPadding(dpi(4f), dpi(24f), dpi(4f), 0) })
            return
        }
        var day = ""
        for (t in takes) {
            val d = dayLabel(t)
            if (d != day) { day = d; takesList.addView(text(13f, Pal.dim, semi, d).apply { setPadding(dpi(4f), dpi(if (takesList.childCount == 0) 0f else 16f), 0, dpi(8f)) }) }
            takesList.addView(takeCard(t), lp(-1, -2).apply { bottomMargin = dpi(8f) })
        }
    }

    private fun takeCard(t: TakeInfo): LinearLayout {
        val card = col().apply { background = rounded(Pal.card, 16f); clipToOutline = true }
        val top = row().apply { setPadding(dpi(14f), dpi(14f), dpi(14f), dpi(14f)); isClickable = true }
        val thumb = ImageView(this).apply { background = rounded(Pal.track, 10f); clipToOutline = true; scaleType = ImageView.ScaleType.CENTER }
        val v = t.video
        if (v != null) {
            thumb.setImageResource(R.drawable.ic_play); thumb.imageTintList = ColorStateList.valueOf(Pal.fg)
            Thread {
                val bm: Bitmap? = try { contentResolver.loadThumbnail(v, Size(256, 256), null) } catch (_: Exception) { null }
                if (bm != null) runOnUiThread { thumb.imageTintList = null; thumb.scaleType = ImageView.ScaleType.CENTER_CROP; thumb.setImageBitmap(bm) }
            }.start()
        } else { thumb.setImageResource(R.drawable.ic_music); thumb.imageTintList = ColorStateList.valueOf(Pal.emberLight) }
        top.addView(thumb, LinearLayout.LayoutParams(dpi(64f), dpi(64f)).apply { marginEnd = dpi(12f) })
        val tx = col()
        tx.addView(text(16f, Pal.fg, semi, "${clock(t)} · ${dur(t.seconds)}"))
        tx.addView(text(13f, Pal.dim, reg, "${t.kind()} · ${size(t.bytes)}").apply { setPadding(0, dpi(4f), 0, 0) })
        top.addView(tx, lp(0, -2, 1f))
        val open = openTake == t.name
        top.addView(icon(R.drawable.ic_chevron, Pal.dim, 18f).apply { rotation = if (open) 90f else 0f })
        top.setOnClickListener { openTake = if (open) null else t.name; renderTakes() }
        card.addView(top)
        if (open) {
            val acts = row().apply { setBackgroundColor(Color.parseColor("#2E2621")) }
            fun act(s: String, color: Int, f: () -> Unit) = text(14f, color, semi, s).apply {
                gravity = Gravity.CENTER; setBackgroundColor(Pal.card); isClickable = true; setOnClickListener { f() }
            }
            acts.addView(act("Play", Pal.fg) { play(t) }, lp(0, dpi(46f), 1f))
            acts.addView(act("Share", Pal.fg) { share(t) }, lp(0, dpi(46f), 1f).apply { marginStart = 1 })
            acts.addView(act("Delete", Color.parseColor("#FF8A80")) { confirmDelete(t) }, lp(0, dpi(46f), 1f).apply { marginStart = 1 })
            card.addView(acts, lp(-1, -2).apply { topMargin = 1 })
        }
        return card
    }

    private fun play(t: TakeInfo) {
        val (u, mime) = t.playUri() ?: return
        try { startActivity(Intent(Intent.ACTION_VIEW).setDataAndType(u, mime).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)) }
        catch (_: Exception) { toastLine("No app on this phone plays $mime") }
    }

    private fun share(t: TakeInfo) {
        val uris = ArrayList<Uri>(t.all())
        if (uris.isEmpty()) return
        val i = if (uris.size == 1) Intent(Intent.ACTION_SEND).putExtra(Intent.EXTRA_STREAM, uris[0])
                else Intent(Intent.ACTION_SEND_MULTIPLE).putParcelableArrayListExtra(Intent.EXTRA_STREAM, uris)
        i.type = if (t.video != null && t.wavs.isEmpty()) "video/mp4" else if (t.video == null) "audio/x-wav" else "*/*"
        i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        startActivity(Intent.createChooser(i, "Share take ${clock(t)}"))
    }

    private fun confirmDelete(t: TakeInfo) {
        AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
            .setTitle("Delete this take?")
            .setMessage("${clock(t)} · ${t.kind()} · ${size(t.bytes)}. The files are removed from this phone.")
            .setNegativeButton("Keep", null)
            .setPositiveButton("Delete") { _, _ -> Thread { TakeStore.delete(this, t); runOnUiThread { openTake = null; loadTakes() } }.start() }
            .show()
    }

    private fun toastLine(s: String) = android.widget.Toast.makeText(this, s, android.widget.Toast.LENGTH_SHORT).show()

    // ---- navigation, recording ----
    private fun show(s: Screen) {
        screen = s
        mainScreen.visibility = if (s == Screen.MAIN) View.VISIBLE else View.GONE
        cameraScreen.visibility = if (s == Screen.CAMERA) View.VISIBLE else View.GONE
        takesScreen.visibility = if (s == Screen.TAKES) View.VISIBLE else View.GONE
        if (s == Screen.TAKES || s == Screen.CAMERA) loadTakes()
        keepScreen()
        refresh()
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        when (screen) {
            Screen.CAMERA -> closeCamera()
            Screen.TAKES -> show(Screen.MAIN)
            else -> @Suppress("DEPRECATION") super.onBackPressed()
        }
    }

    private fun keepScreen() {
        if (Engine.take != null || screen == Screen.CAMERA) window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        else window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
    }

    private fun toggleRecord(withVideo: Boolean) {
        if (Engine.take != null) {
            Engine.stopRecording(); stopVideo()
        } else {
            val t = Engine.startRecording() ?: return
            val back = camera
            if (withVideo && back != null) {
                try {
                    val f = frontCam
                    when {
                        camSet.dual == 2 && f != null -> Engine.videos = listOf(
                            VideoTake(this, back, deviceRotation, t.target, " back"), VideoTake(this, f, deviceRotation, t.target, " front"))
                        camSet.dual == 1 && f != null -> {
                            val upright = android.util.Size(back.size.height, back.size.width)      // composed portrait
                            val vt = VideoTake(this, back, deviceRotation, t.target, "", externalInput = true, size = upright)
                            val comp = PipCompositor(vt.surface, upright, f.size, deviceRotation % 360)
                            pip = comp
                            back.setTargets(listOf(comp.backSurface)); f.setTargets(listOf(comp.frontSurface))
                            Engine.videos = listOf(vt)
                        }
                        else -> Engine.videos = listOf(VideoTake(this, back, deviceRotation, t.target))
                    }
                } catch (e: Exception) { toastLine("Camera: ${e.message}") }
            }
            startForegroundService(Intent(this, EmberlineService::class.java))   // the notification says Recording
        }
        keepScreen(); refresh()
    }

    private fun stopVideo() {
        val vs = Engine.videos
        if (vs.isEmpty()) return
        Engine.videos = emptyList()
        val comp = pip; pip = null
        if (comp != null) { camera?.setTargets(emptyList()); frontCam?.setTargets(emptyList()) }
        for (v in vs) v.stop()
        lastVideo = vs.first()
        if (comp != null) ui.postDelayed({ comp.release() }, 4000)
    }

    private fun phoneName(): String =
        Settings.Global.getString(contentResolver, Settings.Global.DEVICE_NAME)?.takeIf { it.isNotBlank() } ?: Build.MODEL

    private fun freeBytes(): Long = try { StatFs(Environment.getExternalStorageDirectory().path).availableBytes } catch (_: Exception) { 0L }

    @Suppress("DEPRECATION")
    private fun rssi(): Int? = try { (applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager).connectionInfo.rssi.takeIf { it > -127 && it < 0 } } catch (_: Exception) { null }

    private fun fmtTimer(ms: Long): String { val s = ms / 1000; return if (s >= 3600) "%d:%02d:%02d".format(s / 3600, (s / 60) % 60, s % 60) else "%d:%02d".format(s / 60, s % 60) }

    // ---- lifecycle ----
    override fun onStart() { super.onStart(); startForegroundService(Intent(this, EmberlineService::class.java)); loadTakes(); tick() }
    override fun onResume() { super.onResume(); orient.enable(); if (screen == Screen.CAMERA) startCameras() }
    override fun onPause() { super.onPause(); orient.disable(); stopVideo(); camera?.close(); frontCam?.close() }

    override fun onRequestPermissionsResult(rq: Int, perms: Array<out String>, res: IntArray) {
        super.onRequestPermissionsResult(rq, perms, res)
        if (rq == 2 && res.firstOrNull() == PackageManager.PERMISSION_GRANTED) openCamera()
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(rq: Int, rc: Int, data: Intent?) {
        @Suppress("DEPRECATION") super.onActivityResult(rq, rc, data)
        val u = data?.data
        if (rq == 3 && rc == RESULT_OK && u != null) {
            try { Storage.setTree(this, u) } catch (e: Exception) { toastLine("Cannot use that folder: ${e.message}") }
            driveCheckMs = 0; showStorageSheet(true); loadTakes()
        }
    }
    override fun onStop() {
        super.onStop()
        ui.removeCallbacksAndMessages(null)
        if (Engine.take == null && !Engine.monitorOn) stopService(Intent(this, EmberlineService::class.java))
    }
    override fun onDestroy() { super.onDestroy(); camera?.release(); camera = null; frontCam?.release(); frontCam = null }

    private fun tick() { refresh(); ui.postDelayed({ tick() }, 100) }

    // ---- the 10-a-second refresh ----
    private fun refresh() {
        val now = System.currentTimeMillis()
        val ip = Engine.wifiAddress()
        val main = Engine.mainStream()
        val take = Engine.take
        val recording = take != null
        val mine = if (main != null) Engine.streams.values.filter { it.ip == main.ip && now - it.lastSeenMs < 2000 } else emptyList()
        val lost = mine.sumOf { it.lost }
        val recovered = mine.sumOf { it.recovered }
        val twice = mine.any { it.copies > 0 }
        lossHist.addLast(now to lost)
        while (lossHist.size > 1 && now - lossHist.first().first > 5000) lossHist.removeFirst()
        val losing = lossHist.size > 1 && lost - lossHist.first().second > 3
        val mode = when { mine.any { it.name == "SP16-MASTER" } -> "TRACKS"; main?.name == "SP16-OUTS" -> "OUTPUTS"; else -> main?.name ?: "" }
        val rs = rssi()
        val wifiWord = if (rs == null) "Wi-Fi" else if (rs >= -67) "Wi-Fi good" else "Wi-Fi weak"

        val (dot, title, sub) = when {
            Engine.error != null -> Triple(Pal.warn, "Network problem", Engine.error ?: "")
            ip == null -> Triple(Pal.warn, "Not on Wi-Fi", "Join the same network as the SP-16")
            main == null && recording -> Triple(Pal.warn, "The SP-16 stopped sending", "Still recording: the gap is kept as silence")
            main == null -> Triple(Pal.warn, "Waiting for the SP-16", "This phone is on Wi-Fi at $ip")
            losing -> Triple(Pal.warn, "Losing sound", "$lost lost · move closer to the router" + if (mode == "TRACKS") " or send OUTPUTS" else "")
            recording -> Triple(Pal.good, "Receiving from the SP-16", "$lost lost" + if (twice) " · $recovered gaps filled by SEND TWICE" else " · $wifiWord")
            else -> Triple(Pal.good, "Receiving from the SP-16", "${main.ip} · $mode · $wifiWord · $lost lost")
        }
        (statusDot.background as GradientDrawable).setColor(dot)
        statusTitle.text = title; statusSub.text = sub

        if (screen == Screen.MAIN) refreshMain(main, take, recording, mode)
        if (screen == Screen.CAMERA) refreshCamera(main, take, recording, lost)
        // a take just finished saving: the list and the last-take line catch up
        val last = Engine.lastTake
        if (last != null && last.finished && last !== lastFinishedSeen && (lastVideo?.finished ?: true)) { lastFinishedSeen = last; loadTakes() }
        if (now - driveCheckMs > 2000) { driveCheckMs = now; Thread { val r = Storage.driveReady(this); val i = if (r) Storage.driveInfo(this) else null; runOnUiThread { driveReady = r; driveInfo = i } }.start() }
    }

    private fun refreshMain(main: Engine.StreamInfo?, take: Take?, recording: Boolean, mode: String) {
        val showReady = main != null || recording
        waitingPanel.visibility = if (showReady) View.GONE else View.VISIBLE
        readyPanel.visibility = if (showReady) View.VISIBLE else View.GONE
        sendToValue.text = "${Engine.deviceName.uppercase(Locale.getDefault())} (PHONE)"
        recChip.visibility = if (recording) View.VISIBLE else View.GONE
        infoBtn.visibility = if (recording) View.GONE else View.VISIBLE
        if (!showReady) return

        if (main != null) meters.set(main.peak[0], main.peak[minOf(1, main.channels - 1)]) else meters.set(0f, 0f)
        if (recording && main != null && ++stripTick % 3 == 0) strip.push(maxOf(main.peak[0], main.peak[minOf(1, main.channels - 1)]))
        main?.peak?.fill(0f)

        if (recButton.recording != recording) {                    // smaller while recording: the timer and strip need the room
            val sz = dpi(if (recording) 144f else 212f)
            recButton.layoutParams = (recButton.layoutParams as LinearLayout.LayoutParams).apply { width = sz; height = sz }
        }
        recButton.recording = recording
        recButton.contentDescription = if (recording) "Stop recording" else "Record"
        timer.visibility = if (recording) View.VISIBLE else View.GONE
        timerSub.visibility = timer.visibility; strip.visibility = timer.visibility
        recSub.visibility = if (recording) View.GONE else View.VISIBLE
        val all = Engine.recordAll
        if (take != null) {
            timer.text = fmtTimer(System.currentTimeMillis() - take.startedMs)
            val rate = if (take.all) maxOf(1, take.files) * 264600L else 264600L
            val free = if (take.target.onDrive) (driveInfo?.second ?: freeBytes()) else freeBytes()
            val left = free / rate
            val what = (if (take.all) "All tracks · ${take.files} files" else "Main mix") + if (take.target.onDrive) " → USB" else ""
            timerSub.text = "$what · ${size(take.bytes)} · ${if (left >= 3600) "${left / 3600} h ${(left / 60) % 60} min" else "${left / 60} min"} of space left" +
                (if (take.dropped.get() > 0) " · phone too slow, ${take.dropped.get()} lost" else "")
            recLine.text = "Tap to stop. Keeps recording with the screen off."
            recLine.setTextColor(Color.parseColor("#CFC6BE")); recLine.typeface = reg; recLine.textSize = 15f
        } else {
            recLine.text = if (all) "Record every track" else "Record the main mix"
            recLine.setTextColor(Pal.fg); recLine.typeface = semi; recLine.textSize = 17f
            recSub.text = if (all) (if (mode == "TRACKS") "A stereo WAV per track to Music/EMBERLINE" else "Set SEND to TRACKS 16X2 on the SP-16 for every track")
                          else "24-bit WAV to Music/EMBERLINE"
            if (Storage.useDrive(this) && Storage.tree(this) != null) recSub.text = if (driveReady) "24-bit WAV to the USB drive" + (if (all) " · every track" else "")
                                                                   else "USB drive not plugged in: saving to the phone"
        }
        fun segLook(v: TextView, on: Boolean) { v.background = if (on) rounded(Pal.fg, 10f) else null; v.setTextColor(if (on) Pal.bg else Pal.dim2) }
        segLook(segMain, !all); segLook(segAll, all)
        segBox.alpha = if (recording) 0.45f else 1f
        tileCam.alpha = if (recording) 0.45f else 1f
        val mon = Engine.monitorOn
        tileMon.background = rounded(Color.TRANSPARENT, 14f, if (mon) Pal.ember else Pal.line)
        (tileMon.getChildAt(0) as ImageView).imageTintList = ColorStateList.valueOf(if (mon) Pal.emberLight else Pal.fg)
        (tileMon.getChildAt(1) as TextView).apply { text = if (mon) "Monitor on" else "Monitor"; setTextColor(if (mon) Pal.emberLight else Pal.fg) }

        val t = takes.firstOrNull()
        lastCard.visibility = if (recording) View.GONE else if (t == null) View.INVISIBLE else View.VISIBLE
        if (t != null) lastLine.text = "${dayLabel(t)} ${clock(t)} · ${dur(t.seconds)} · ${t.kind()}"
    }

    private fun renderLast() {
        val v = takes.firstOrNull()?.video
        if (v != null) Thread {
            val bm = try { contentResolver.loadThumbnail(v, Size(160, 160), null) } catch (_: Exception) { null }
            if (bm != null) runOnUiThread { camThumb.setImageBitmap(bm) }
        }.start() else camThumb.setImageDrawable(null)
    }

    private fun refreshCamera(main: Engine.StreamInfo?, take: Take?, recording: Boolean, lost: Long) {
        if (main != null) { camMeters.set(main.peak[0], main.peak[minOf(1, main.channels - 1)]); main.peak.fill(0f) } else camMeters.set(0f, 0f)
        val filming = Engine.videos.isNotEmpty()
        camLabel.text = camSet.label() + if (Storage.useDrive(this) && driveReady) " · → USB" else ""
        frontBox.visibility = if (dualOn) View.VISIBLE else View.GONE
        if (++manualTick % 5 == 0 && manualSel == null) refreshManual()      // live ISO / shutter readouts
        shutter.recording = recording
        shutter.contentDescription = if (recording) "Stop recording" else "Record video"
        camChip.text = when {
            camera?.error != null -> camera?.error
            take != null -> "●  ${fmtTimer(System.currentTimeMillis() - take.startedMs)}" + if (main == null) " · no sound" else " · $lost lost"
            main == null -> "Waiting for the SP-16"
            else -> "SP-16 · $lost lost"
        }
        camChip.background = rounded(if (take != null) Color.argb(217, 229, 50, 43) else Color.argb(128, 0, 0, 0), 18f)
        camFlip.alpha = if (filming || dualOn) 0.4f else 1f
        val all = Engine.recordAll
        chipAll.background = if (all) rounded(Pal.fg, 16f) else rounded(Color.argb(128, 0, 0, 0), 16f)
        chipAll.setTextColor(if (all) Pal.bg else Color.parseColor("#CFC6BE"))
        chipAll.alpha = if (recording) 0.45f else 1f
        camMon.imageTintList = ColorStateList.valueOf(if (Engine.monitorOn) Pal.emberLight else Pal.fg)
    }
}
