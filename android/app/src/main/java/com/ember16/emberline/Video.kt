// EMBERLINE on a phone: CAMERA. Films the jam with the phone's camera and puts the SP-16's main mix (as it arrives
// over EMBERLINE, not the phone's microphone) in the same MP4, lined up with the picture:
// - video: Camera2 -> H.264 encoder surface (1080p, 30 fps). Each frame carries the sensor's capture time.
// - audio: the main stream's packets -> AAC (256 kb/s). The first packet is placed by its arrival time on the
//   same clock as the camera (minus the network delay), later ones by their sample count; a lost packet is silence.
//   The SP-16's crystal and the phone's clock differ by a few ppm (about 80 ms an hour), so one sample is dropped
//   or repeated now and then to keep the sound on the picture (inaudible). The WAV take is recorded as well,
//   untouched, for anyone who wants the exact audio.
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.annotation.SuppressLint
import android.content.ContentValues
import android.content.Context
import android.graphics.Matrix
import android.graphics.RectF
import android.graphics.SurfaceTexture
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.TotalCaptureResult
import android.os.Build
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.MediaMuxer
import android.os.Handler
import android.os.HandlerThread
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.provider.MediaStore
import android.util.Range
import android.util.Size
import android.view.Surface
import android.view.TextureView
import java.nio.ByteBuffer
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

// one camera (back or front): preview on a TextureView, plus extra surfaces while filming (an encoder's, or the
// picture-in-picture compositor's). The setup (size, frame rate, stabilisation) needs a new capture session; the
// manual controls (exposure, focus, white balance, zoom) only a new repeating request, so they act at once, also
// while filming. The last automatic ISO / shutter / focus are read back, so MANUAL starts from what AUTO had.
class Camera(private val ctx: Context, private val view: TextureView, val set: CamSettings, startFront: Boolean = false) {
    private val mgr = ctx.getSystemService(CameraManager::class.java)
    private val thread = HandlerThread("emberline camera").apply { start() }
    private val handler = Handler(thread.looper)
    private var device: CameraDevice? = null
    private var session: CameraCaptureSession? = null
    private var previewSurface: Surface? = null
    @Volatile var front = startFront; private set
    var sensorOrientation = 90; private set
    var caps: CamCaps? = null; private set
    var id: String? = null; private set
    var forcedSize: Size? = null                       // dual mode: both cameras at a size they can share
    val size: Size get() = forcedSize ?: set.size
    @Volatile var error: String? = null; private set
    private var extra: List<Surface> = emptyList()
    // read back from the camera (for the readouts and to seed MANUAL)
    @Volatile var lastIso = 0; private set
    @Volatile var lastShutterNs = 0L; private set
    @Volatile var lastFocus = 0f; private set
    var onOpened: (() -> Unit)? = null

    fun cameraId(front: Boolean): String? = mgr.cameraIdList.firstOrNull {
        val f = mgr.getCameraCharacteristics(it).get(CameraCharacteristics.LENS_FACING)
        f == if (front) CameraCharacteristics.LENS_FACING_FRONT else CameraCharacteristics.LENS_FACING_BACK
    }

    fun loadCaps(): CamCaps? {
        val i = cameraId(front) ?: return null
        id = i
        val ch = mgr.getCameraCharacteristics(i)
        sensorOrientation = ch.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90
        return CamCaps(ch).also { caps = it }
    }

    @SuppressLint("MissingPermission")
    fun open() {
        close()
        loadCaps() ?: run { error = "no camera"; return }
        try {
            mgr.openCamera(id!!, object : CameraDevice.StateCallback() {
                override fun onOpened(d: CameraDevice) { device = d; error = null; startSession(); onOpened?.invoke() }
                override fun onDisconnected(d: CameraDevice) { d.close(); if (device == d) device = null }
                override fun onError(d: CameraDevice, e: Int) { d.close(); if (device == d) device = null; error = "camera error $e" }
            }, handler)
        } catch (e: Exception) { error = "camera: ${e.message}" }
    }

    fun flip() { front = !front; set.zoom = 1f; set.resetManual(); if (device != null) open() }

    // filming: these surfaces join the preview (a new capture session; the preview pauses for a moment)
    fun setTargets(s: List<Surface>) { extra = s; handler.post { startSession() } }
    fun setEncoder(s: Surface?) = setTargets(listOfNotNull(s))
    // a new size / frame rate / stabilisation
    fun reconfigure() { handler.post { startSession() } }
    // manual controls changed
    fun update() { handler.post { repeat() } }

    private var targets: List<Surface> = emptyList()

    private fun startSession() {
        val d = device ?: return
        val st = view.surfaceTexture ?: return
        session?.close(); session = null
        val pv = if (size.width > 1920) Size(1920, 1080) else size        // the preview never needs more than 1080p
        st.setDefaultBufferSize(pv.width, pv.height)
        val ps = previewSurface ?: Surface(st).also { previewSurface = it }
        val t = listOf(ps) + extra
        targets = t
        try {
            @Suppress("DEPRECATION")
            d.createCaptureSession(t, object : CameraCaptureSession.StateCallback() {
                override fun onConfigured(s: CameraCaptureSession) { session = s; repeat() }
                override fun onConfigureFailed(s: CameraCaptureSession) { error = "this camera cannot film at ${if (size.width > 1920) "4K" else "${size.height}p"} here" }
            }, handler)
        } catch (e: Exception) { error = "camera: ${e.message}" }
        view.post { fitPreview() }
    }

    private fun repeat() {
        val d = device ?: return
        val s = session ?: return
        val c = caps ?: return
        try {
            val rq = d.createCaptureRequest(if (targets.size > 1) CameraDevice.TEMPLATE_RECORD else CameraDevice.TEMPLATE_PREVIEW)
            targets.forEach { rq.addTarget(it) }
            val fps = set.fps
            rq.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, c.fpsRange(fps))
            if (c.stab) rq.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE,
                if (set.stab) CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_ON else CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_OFF)
            if (Build.VERSION.SDK_INT >= 30 && c.zoomRange != null) rq.set(CaptureRequest.CONTROL_ZOOM_RATIO, set.zoom.coerceIn(c.zoomRange.lower, c.zoomRange.upper))
            // exposure
            val iso = set.iso; val sh = set.shutterNs
            if (iso != null && sh != null && c.manualSensor) {
                rq.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_OFF)
                rq.set(CaptureRequest.SENSOR_SENSITIVITY, iso)
                rq.set(CaptureRequest.SENSOR_EXPOSURE_TIME, minOf(sh, 1_000_000_000L / fps))   // never longer than a frame
                rq.set(CaptureRequest.SENSOR_FRAME_DURATION, 1_000_000_000L / fps)
            } else {
                rq.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON)
                c.evRange?.let { rq.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, set.ev.coerceIn(it.lower, it.upper)) }
            }
            // focus
            val f = set.focus
            if (f != null && c.minFocus > 0f) {
                rq.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_OFF)
                rq.set(CaptureRequest.LENS_FOCUS_DISTANCE, f.coerceIn(0f, c.minFocus))
            } else rq.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
            // white balance
            val wbMode = CamSettings.WB_MODES[set.wb.coerceIn(0, CamSettings.WB_MODES.size - 1)]
            rq.set(CaptureRequest.CONTROL_AWB_MODE, if (c.awb.contains(wbMode)) wbMode else CaptureRequest.CONTROL_AWB_MODE_AUTO)
            s.setRepeatingRequest(rq.build(), object : CameraCaptureSession.CaptureCallback() {
                override fun onCaptureCompleted(cs: CameraCaptureSession, r: CaptureRequest, res: TotalCaptureResult) {
                    res.get(CaptureResult.SENSOR_SENSITIVITY)?.let { lastIso = it }
                    res.get(CaptureResult.SENSOR_EXPOSURE_TIME)?.let { lastShutterNs = it }
                    res.get(CaptureResult.LENS_FOCUS_DISTANCE)?.let { lastFocus = it }
                }
            }, handler)
        } catch (e: Exception) { error = "camera: ${e.message}" }
    }

    // centre-crop the landscape camera image into the view, upright for a phone held upright
    fun fitPreview() {
        val vw = view.width.toFloat(); val vh = view.height.toFloat()
        if (vw <= 0 || vh <= 0) return
        val bw = 9f; val bh = 16f                                    // the buffer as the system shows it (portrait 16:9)
        val m = Matrix()
        val scale = maxOf(vw / bw, vh / bh)
        m.postScale(scale * bw / vw, scale * bh / vh, vw / 2, vh / 2)
        view.setTransform(m)
    }

    fun close() {
        try { session?.close() } catch (_: Exception) {}
        try { device?.close() } catch (_: Exception) {}
        session = null; device = null
    }

    fun release() { close(); previewSurface?.release(); previewSurface = null; thread.quitSafely() }
}

// one film: the take's target (the WAVs' place: the same take on the phone or the drive), suffix " back" / " front"
// for dual mode's two files
// externalInput: the picture-in-picture compositor draws into the encoder: frames upright (portrait `size`), the file's
// rotation = how the phone was held
class VideoTake(private val ctx: Context, private val cam: Camera, deviceRotation: Int, val target: TakeTarget, suffix: String = "",
                private val externalInput: Boolean = false, val size: android.util.Size = cam.size) {
    val name get() = target.name
    val folder get() = if (target.onDrive) target.where else "Movies/EMBERLINE"
    @Volatile var error: String? = null; private set
    @Volatile var finished = false; private set
    @Volatile var audioSeconds = 0.0; private set

    private val pfd: ParcelFileDescriptor
    private val muxer: MediaMuxer
    private val venc: MediaCodec
    private val aenc: MediaCodec
    val surface: Surface
    private val lock = Object()
    private var vTrack = -1
    private var aTrack = -1
    private var started = false
    private val waiting = ArrayList<Triple<Boolean, ByteArray, MediaCodec.BufferInfo>>()
    // the take's time 0, on the monotonic clock (System.nanoTime). The camera's frame times are on that clock or on
    // elapsedRealtime: which one is found from the first frame (a Galaxy S25 reports REALTIME but stamps frames on
    // the monotonic clock), and vOffUs maps them onto it.
    private val baseUs: Long = System.nanoTime() / 1000
    private var vOffUs = Long.MIN_VALUE
    @Volatile private var stopping = false
    private var vThread: Thread
    private var aThread: Thread

    // audio feed (network thread)
    private val rate = 44100
    private var fed = 0L                    // samples given to the encoder (from time 0)
    private var anchored = false
    private var nextPos = 0L                // sender sample position expected next
    private var driftEma = 0.0              // ms: arrival vs where the samples sit, smoothed
    private var trim = 0L                   // samples still to cut from the stream's start (it began before the take's time 0)
    private var sinceNudge = 0              // packets since the last drift nudge
    private val pcmQ = java.util.concurrent.ArrayBlockingQueue<ShortArray>(2000)

    init {
        val (p, _) = target.open("EMBERLINE $name$suffix.mp4", "video/mp4", true)
        pfd = p
        muxer = MediaMuxer(pfd.fileDescriptor, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
        // upright in the file as the phone was held when RECORD was pressed
        val hint = if (externalInput) deviceRotation % 360
                   else if (cam.front) (cam.sensorOrientation - deviceRotation + 360) % 360 else (cam.sensorOrientation + deviceRotation) % 360
        muxer.setOrientationHint(hint)

        val vf = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, size.width, size.height).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
            setInteger(MediaFormat.KEY_BIT_RATE, cam.set.bitrate())
            setInteger(MediaFormat.KEY_FRAME_RATE, cam.set.fps)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
        }
        venc = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
        venc.configure(vf, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        surface = venc.createInputSurface()
        venc.start()

        val af = MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_AAC, rate, 2).apply {
            setInteger(MediaFormat.KEY_AAC_PROFILE, MediaCodecInfo.CodecProfileLevel.AACObjectLC)
            setInteger(MediaFormat.KEY_BIT_RATE, 256_000)
            setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 16384)
        }
        aenc = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_AAC)
        aenc.configure(af, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        aenc.start()

        vThread = Thread({ drainVideo() }, "emberline video").apply { start() }
        aThread = Thread({ runAudio() }, "emberline aac").apply { start() }
        silence(1024)                        // the audio track exists from time 0 even before the SP-16 sends
        if (!externalInput) cam.setEncoder(surface)      // else the picture-in-picture compositor draws into it
    }

    fun now() = System.nanoTime()

    private fun silence(n: Int) { var left = n; while (left > 0) { val k = minOf(left, 1024); pcmQ.offer(ShortArray(k * 2)); fed += k; left -= k } }

    // network thread: a main-stream packet in frame order. arrivalNanos on the camera's clock, or 0 when it was
    // held back waiting for a lost packet's copy (its arrival time then says nothing about the clock)
    fun audio(pk: Vban.Packet, b: ByteArray, arrivalNanos: Long) {
        if (stopping) return
        val pos = pk.frame * pk.samples
        val arriveUs = arrivalNanos / 1000 - kNetDelayUs
        if (!anchored) {
            if (arrivalNanos == 0L) return
            anchored = true
            val at = (arriveUs - baseUs) * rate / 1_000_000          // where this packet's first sample sits in the take
            if (at > fed) silence((at - fed).toInt()) else trim = fed - at   // early: what overlaps the lead-in silence is cut
            nextPos = pos
        }
        var gap = pos - nextPos
        if (gap in 1 until rate.toLong()) { silence(gap.toInt()); nextPos = pos }     // lost packets: silence
        else if (gap < 0 && -gap < pk.samples) { /* overlap: trimmed below */ }
        else if (gap != 0L) nextPos = pos                                              // a restart: carry on
        var skip = (nextPos - pos).toInt().coerceIn(0, pk.samples)
        if (trim > 0) { val k = minOf(trim, (pk.samples - skip).toLong()).toInt(); skip += k; trim -= k }
        var n = pk.samples - skip
        if (n <= 0) { nextPos = pos + pk.samples; return }
        // clock drift: compare where the samples sit with when they arrived; nudge by one sample at a time
        if (arrivalNanos != 0L) {
            val sitUs = baseUs + fed * 1_000_000 / rate
            val errMs = (arriveUs - sitUs) / 1000.0
            driftEma += (errMs - driftEma) * 0.0005             // ~2000 packets (~2 s) of smoothing: Wi-Fi jitter averages out
        }
        // at most one sample per 200 packets (~0.2 s, 110 ppm): the clocks differ by tens of ppm
        var dup = false
        if (++sinceNudge >= 200 && n > 1) {
            if (driftEma > 4.0) { dup = true; driftEma -= 1000.0 / rate; sinceNudge = 0 }       // arriving late: stretch one sample
            else if (driftEma < -4.0) { n--; driftEma += 1000.0 / rate; sinceNudge = 0 }        // arriving early: drop one sample
        }
        val pcm = ShortArray((n + if (dup) 1 else 0) * 2)
        var o = 0
        val r = minOf(1, pk.channels - 1)
        for (s in skip until skip + n) {
            pcm[o++] = (Vban.sample24(b, Vban.HEADER, pk.type, s * pk.channels) shr 8).toShort()
            pcm[o++] = (Vban.sample24(b, Vban.HEADER, pk.type, s * pk.channels + r) shr 8).toShort()
        }
        if (dup) { pcm[o] = pcm[o - 2]; pcm[o + 1] = pcm[o - 1] }
        pcmQ.offer(pcm)
        fed += pcm.size / 2
        nextPos = pos + pk.samples
        audioSeconds = fed.toDouble() / rate
    }

    private fun runAudio() {
        val info = MediaCodec.BufferInfo()
        var inPts = 0L                    // samples queued so far
        var eosSent = false
        try {
            while (true) {
                if (!eosSent) {
                    val pcm = pcmQ.poll(20, java.util.concurrent.TimeUnit.MILLISECONDS)
                    if (pcm != null) {
                        var off = 0
                        while (off < pcm.size) {
                            val i = aenc.dequeueInputBuffer(10_000)
                            if (i < 0) continue
                            val buf = aenc.getInputBuffer(i)!!
                            buf.clear()
                            val k = minOf(pcm.size - off, buf.capacity() / 2)
                            buf.asShortBuffer().put(pcm, off, k)
                            aenc.queueInputBuffer(i, 0, k * 2, inPts * 1_000_000 / rate, 0)
                            inPts += k / 2; off += k
                        }
                    } else if (stopping && pcmQ.isEmpty()) {
                        val i = aenc.dequeueInputBuffer(10_000)
                        if (i >= 0) { aenc.queueInputBuffer(i, 0, 0, inPts * 1_000_000 / rate, MediaCodec.BUFFER_FLAG_END_OF_STREAM); eosSent = true }
                    }
                }
                while (true) {
                    val o = aenc.dequeueOutputBuffer(info, if (eosSent) 10_000 else 0)
                    if (o == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) { addTrack(false, aenc.outputFormat); continue }
                    if (o < 0) break
                    write(false, aenc.getOutputBuffer(o)!!, info)
                    aenc.releaseOutputBuffer(o, false)
                    if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) return
                }
            }
        } catch (e: Exception) { error = "audio: ${e.message}" }
    }

    private fun drainVideo() {
        val info = MediaCodec.BufferInfo()
        var frames = 0
        try {
            while (true) {
                val o = venc.dequeueOutputBuffer(info, 10_000)
                if (o == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) { addTrack(true, venc.outputFormat); continue }
                if (o < 0) continue
                // the frame's sensor time -> the take's time
                if (vOffUs == Long.MIN_VALUE && info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0 && info.size > 0) {
                    val mono = System.nanoTime() / 1000; val real = SystemClock.elapsedRealtimeNanos() / 1000
                    val p = info.presentationTimeUs
                    vOffUs = if (Math.abs(real - p) < Math.abs(mono - p)) real - mono else 0L
                    android.util.Log.i("emberline", "video clock: frame ${p}, mono $mono, real $real -> offset $vOffUs us, frame ${(mono - (p - vOffUs)) / 1000} ms old")
                }
                info.presentationTimeUs -= baseUs + (if (vOffUs == Long.MIN_VALUE) 0L else vOffUs)
                if (info.presentationTimeUs >= 0 || info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0)
                    write(true, venc.getOutputBuffer(o)!!, info)
                venc.releaseOutputBuffer(o, false)
                if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) return
            }
        } catch (e: Exception) { error = "video: ${e.message}" }
    }

    // the film starts with its first picture: sound from before it (the camera needs ~0.7 s to switch to filming)
    // is cut, so the video and the sound both begin at that moment
    private var firstVideoUs = -1L

    private fun addTrack(video: Boolean, f: MediaFormat) = synchronized(lock) {
        if (video) vTrack = muxer.addTrack(f) else aTrack = muxer.addTrack(f)
        if (vTrack >= 0 && aTrack >= 0 && !started) { muxer.start(); started = true; flush() }
    }

    private fun flush() {
        if (!started || firstVideoUs < 0) return
        for ((v, data, inf) in waiting) {
            if (!v && inf.presentationTimeUs < firstVideoUs) continue
            muxer.writeSampleData(if (v) vTrack else aTrack, ByteBuffer.wrap(data), inf)
        }
        waiting.clear()
    }

    private fun write(video: Boolean, buf: ByteBuffer, info: MediaCodec.BufferInfo) = synchronized(lock) {
        if (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0) return@synchronized   // in the track format already
        if (info.size == 0) return@synchronized
        buf.position(info.offset); buf.limit(info.offset + info.size)
        if (video && firstVideoUs < 0) firstVideoUs = info.presentationTimeUs
        if (started && firstVideoUs >= 0) {
            flush()
            if (video || info.presentationTimeUs >= firstVideoUs) muxer.writeSampleData(if (video) vTrack else aTrack, buf, info)
        } else {
            val copy = ByteArray(info.size); buf.get(copy)
            val inf = MediaCodec.BufferInfo().apply { set(0, info.size, info.presentationTimeUs, info.flags) }
            if (waiting.size < 2000) waiting.add(Triple(video, copy, inf))
        }
    }

    fun stop() {
        if (stopping) return
        stopping = true
        Thread({
            try {
                if (!externalInput) cam.setEncoder(null)
                venc.signalEndOfInputStream()
                vThread.join(3000); aThread.join(3000)
                synchronized(lock) { if (started) muxer.stop() }
            } catch (e: Exception) { error = error ?: "saving: ${e.message}" }
            try { muxer.release() } catch (_: Exception) {}
            try { venc.stop(); venc.release() } catch (_: Exception) {}
            try { aenc.stop(); aenc.release() } catch (_: Exception) {}
            try { pfd.close() } catch (_: Exception) {}
            finished = true
        }, "emberline video stop").start()
    }

    companion object {
        // the SP-16's send lead + Wi-Fi: a packet arrives this long after its samples were played (measured on the
        // wired PC ~2-3 ms; Wi-Fi adds a few). Audio is placed this much earlier than its arrival.
        const val kNetDelayUs = 8_000L
    }
}
