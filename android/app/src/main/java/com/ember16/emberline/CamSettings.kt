// EMBERLINE on a phone: the camera's setup (kept between uses) and what the phone's camera can do.
//  setup   MODE single / dual (dual = picture-in-picture or two files), RESOLUTION 720p / 1080p / 4K, FRAME RATE
//          24 / 30 / 60, STABILISATION, QUALITY standard / high (the encoder's bitrate)
//  manual  (this session only) exposure compensation, ISO + shutter (full manual exposure), focus distance,
//          white balance, zoom. Each one can go back to AUTO on its own.
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.content.SharedPreferences
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraMetadata
import android.hardware.camera2.params.StreamConfigurationMap
import android.graphics.SurfaceTexture
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.util.Size

class CamSettings(private val prefs: SharedPreferences) {
    var res = prefs.getInt("cam_res", 1080)            // 720 / 1080 / 2160
    var fps = prefs.getInt("cam_fps", 30)              // 24 / 30 / 60
    var stab = prefs.getBoolean("cam_stab", true)
    var quality = prefs.getInt("cam_q", 0)             // 0 standard, 1 high
    var dual = prefs.getInt("cam_dual", 0)             // 0 single, 1 picture-in-picture, 2 two files
    var dualKind = prefs.getInt("cam_dualkind", 1)     // what DUAL means when on: 1 PiP, 2 two files

    // manual (not kept): null = automatic
    var ev = 0                                        // exposure compensation steps (auto exposure only)
    var iso: Int? = null                              // ISO + shutter: both set = manual exposure
    var shutterNs: Long? = null
    var focus: Float? = null                          // diopters (0 = infinity), null = continuous autofocus
    var wb = 0                                        // 0 auto, 1 tungsten, 2 fluorescent, 3 daylight, 4 cloudy
    var zoom = 1f

    fun save() = prefs.edit().putInt("cam_res", res).putInt("cam_fps", fps).putBoolean("cam_stab", stab)
        .putInt("cam_q", quality).putInt("cam_dual", dual).putInt("cam_dualkind", dualKind).apply()

    val size: Size get() = when (res) { 720 -> Size(1280, 720); 2160 -> Size(3840, 2160); else -> Size(1920, 1080) }
    fun bitrate(): Int {
        val base = when (res) { 720 -> 8_000_000; 2160 -> 45_000_000; else -> 16_000_000 }
        val f = if (fps >= 60) 1.6 else 1.0
        return (base * f * (if (quality == 1) 1.6 else 1.0)).toInt()
    }
    fun resetManual() { ev = 0; iso = null; shutterNs = null; focus = null; wb = 0 }
    val manualExposure get() = iso != null && shutterNs != null

    fun label(): String = "${if (res == 2160) "4K" else "${res}p"} · $fps" +
        (if (dual == 1) " · Dual PiP" else if (dual == 2) " · Dual 2 files" else "") +
        (if (manualExposure || focus != null || wb != 0 || ev != 0) " · Manual" else "")

    companion object {
        val WB_NAMES = arrayOf("Auto", "Tungsten", "Fluorescent", "Daylight", "Cloudy")
        val WB_MODES = intArrayOf(CameraMetadata.CONTROL_AWB_MODE_AUTO, CameraMetadata.CONTROL_AWB_MODE_INCANDESCENT,
            CameraMetadata.CONTROL_AWB_MODE_FLUORESCENT, CameraMetadata.CONTROL_AWB_MODE_DAYLIGHT, CameraMetadata.CONTROL_AWB_MODE_CLOUDY_DAYLIGHT)
        fun shutterLabel(ns: Long): String = if (ns >= 500_000_000L) "%.1f s".format(ns / 1e9) else "1/${Math.round(1e9 / ns)}"
    }
}

// what one camera (back or front) offers, read from its characteristics
class CamCaps(ch: CameraCharacteristics) {
    private val map: StreamConfigurationMap? = ch.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
    private val fpsRanges = ch.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)?.toList() ?: emptyList()
    val stab = ch.get(CameraCharacteristics.CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES)?.contains(CameraMetadata.CONTROL_VIDEO_STABILIZATION_MODE_ON) == true
    private val capsList = ch.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES)?.toList() ?: emptyList()
    val manualSensor = capsList.contains(CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR)
    val isoRange = ch.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE)
    val expRange = ch.get(CameraCharacteristics.SENSOR_INFO_EXPOSURE_TIME_RANGE)
    val evRange = ch.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE)
    val evStep = ch.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP)?.toFloat() ?: 0.333f
    val minFocus = ch.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE) ?: 0f       // 0 = fixed focus
    val zoomRange = if (Build.VERSION.SDK_INT >= 30) ch.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE) else null
    val awb = ch.get(CameraCharacteristics.CONTROL_AWB_AVAILABLE_MODES)?.toList() ?: emptyList()

    fun hasSize(res: Int): Boolean {
        val s = when (res) { 720 -> Size(1280, 720); 2160 -> Size(3840, 2160); else -> Size(1920, 1080) }
        val outs = map?.getOutputSizes(SurfaceTexture::class.java)?.toList() ?: return false
        return outs.contains(s) && encoderOk(s, 30)
    }
    fun hasFps(res: Int, fps: Int): Boolean {
        val s = when (res) { 720 -> Size(1280, 720); 2160 -> Size(3840, 2160); else -> Size(1920, 1080) }
        if (fpsRanges.none { it.lower <= fps && it.upper >= fps }) return false
        val min = try { map?.getOutputMinFrameDuration(SurfaceTexture::class.java, s) ?: 0L } catch (_: Exception) { 0L }
        return (min == 0L || min <= 1_000_000_000L / fps + 1000) && encoderOk(s, fps)
    }
    fun fpsRange(fps: Int) = fpsRanges.firstOrNull { it.lower == fps && it.upper == fps } ?: fpsRanges.filter { it.upper == fps }.maxByOrNull { it.lower }
        ?: android.util.Range(fps, fps)
    fun zoomStops(): List<Float> {
        val r = zoomRange ?: return listOf(1f)
        return listOf(0.6f, 1f, 2f, 3f, 5f).filter { it >= r.lower - 0.01f && it <= r.upper + 0.01f }.map { if (it < r.lower) r.lower else it }
    }

    companion object {
        fun encoderOk(s: Size, fps: Int): Boolean = try {
            MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.any { ci ->
                ci.isEncoder && ci.supportedTypes.any { it.equals(MediaFormat.MIMETYPE_VIDEO_AVC, true) } &&
                    (ci.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC).videoCapabilities?.areSizeAndRateSupported(s.width, s.height, fps.toDouble()) == true)
            }
        } catch (_: Exception) { true }
    }
}
