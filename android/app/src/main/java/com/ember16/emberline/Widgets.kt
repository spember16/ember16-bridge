// EMBERLINE on a phone: the drawn parts of the screen (meters, the record buttons, the level strip) and the palette.
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.view.View
import android.view.animation.DecelerateInterpolator

object Pal {
    val bg = Color.parseColor("#16120F")
    val card = Color.parseColor("#211B17")
    val line = Color.parseColor("#3A302A")
    val track = Color.parseColor("#2A231E")
    val fg = Color.parseColor("#F1E9E1")
    val dim = Color.parseColor("#A89B90")
    val dim2 = Color.parseColor("#B9ACA1")
    val scale = Color.parseColor("#8C7F75")
    val ember = Color.parseColor("#FF6A2B")
    val emberLight = Color.parseColor("#FF8A57")
    val emberDeep = Color.parseColor("#C9481A")
    val hot = Color.parseColor("#FFB070")
    val rec = Color.parseColor("#E5322B")
    val good = Color.parseColor("#8FD694")
    val warn = Color.parseColor("#E8B04B")
}

fun dbPos(peak: Float): Float = if (peak <= 0.001f) 0f else ((20 * Math.log10(peak.toDouble()) + 60) / 60).toFloat().coerceIn(0f, 1f)

private fun View.dpf(v: Float) = v * resources.displayMetrics.density

// L / R bars with a dB scale under them; fall-back like a peak meter
class Meters(ctx: Context, private val cond: Typeface) : View(ctx) {
    private var l = 0f; private var r = 0f
    private val trackP = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Pal.track }
    private val barP = Paint(Paint.ANTI_ALIAS_FLAG)
    private val txt = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Pal.scale; typeface = cond }
    private val lbl = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Pal.dim; typeface = cond }
    fun set(pl: Float, pr: Float) { l = maxOf(dbPos(pl), l - 0.025f); r = maxOf(dbPos(pr), r - 0.025f); invalidate() }
    override fun onMeasure(w: Int, h: Int) = setMeasuredDimension(MeasureSpec.getSize(w), dpf(52f).toInt())
    override fun onDraw(c: Canvas) {
        val x0 = dpf(20f); val w = width - x0; val bh = dpf(10f); val rad = bh / 2
        txt.textSize = dpf(12f); lbl.textSize = dpf(13f)
        barP.shader = LinearGradient(x0, 0f, width.toFloat(), 0f, intArrayOf(Pal.emberDeep, Pal.ember, Pal.hot), floatArrayOf(0f, 0.7f, 1f), Shader.TileMode.CLAMP)
        for ((i, v) in listOf(l, r).withIndex()) {
            val y = i * dpf(16f)
            c.drawText(if (i == 0) "L" else "R", 0f, y + bh, lbl)
            c.drawRoundRect(RectF(x0, y, width.toFloat(), y + bh), rad, rad, trackP)
            if (v > 0f) c.drawRoundRect(RectF(x0, y, x0 + w * v, y + bh), rad, rad, barP)
        }
        val marks = listOf(-60 to "-60", -40 to "-40", -20 to "-20", -12 to "-12", -6 to "-6", 0 to "0")
        for ((db, s) in marks) {
            val x = x0 + w * ((db + 60) / 60f)
            val tw = txt.measureText(s)
            c.drawText(s, (x - tw / 2).coerceIn(x0, width - tw), dpf(48f), txt)
        }
    }
}

// the big REC button of the main screen: ring + red disc + REC; while recording a red disc with a white square that
// pulses (the pulse follows the system's animation setting)
class RecButton(ctx: Context, private val cond: Typeface) : View(ctx) {
    var recording = false; set(v) { field = v; if (v) pulse.start() else pulse.cancel(); invalidate() }
    var enabledLook = true; set(v) { field = v; invalidate() }
    private var phase = 0f
    private val pulse = ValueAnimator.ofFloat(0f, 1f).apply {
        duration = 1600; repeatCount = ValueAnimator.INFINITE; interpolator = DecelerateInterpolator()
        addUpdateListener { phase = it.animatedValue as Float; invalidate() }
    }
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    override fun onDraw(c: Canvas) {
        val cx = width / 2f; val cy = height / 2f
        val red = if (enabledLook) Pal.rec else Pal.line
        if (!recording) {
            val R = minOf(cx, cy) - dpf(12f)
            p.style = Paint.Style.FILL; p.color = Color.argb(20, 229, 50, 43); c.drawCircle(cx, cy, R + dpf(10f), p)
            p.style = Paint.Style.STROKE; p.strokeWidth = dpf(3f); p.color = red; c.drawCircle(cx, cy, R, p)
            p.style = Paint.Style.FILL; c.drawCircle(cx, cy, R * 0.70f, p)
            p.color = if (enabledLook) Color.WHITE else Pal.dim; p.typeface = cond; p.textSize = dpf(26f); p.letterSpacing = 0.08f
            val tw = p.measureText("REC"); c.drawText("REC", cx - tw / 2, cy + dpf(9f), p)
        } else {
            val R = minOf(cx, cy) - dpf(18f)
            p.style = Paint.Style.FILL
            p.color = Color.argb((90 * (1 - phase)).toInt(), 229, 50, 43); c.drawCircle(cx, cy, R + dpf(18f) * phase, p)
            p.color = Pal.rec; c.drawCircle(cx, cy, R, p)
            p.color = Color.WHITE; val s = dpf(26f); c.drawRoundRect(RectF(cx - s, cy - s, cx + s, cy + s), dpf(8f), dpf(8f), p)
        }
    }
    override fun onDetachedFromWindow() { super.onDetachedFromWindow(); pulse.cancel() }
}

// the camera screen's shutter: white ring + red disc, or a red rounded square while recording
class ShutterButton(ctx: Context) : View(ctx) {
    var recording = false; set(v) { field = v; invalidate() }
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    override fun onDraw(c: Canvas) {
        val cx = width / 2f; val cy = height / 2f; val R = minOf(cx, cy)
        p.style = Paint.Style.STROKE; p.strokeWidth = dpf(4f); p.color = Pal.fg; c.drawCircle(cx, cy, R - dpf(2f), p)
        p.style = Paint.Style.FILL; p.color = Pal.rec
        if (recording) { val s = R * 0.40f; c.drawRoundRect(RectF(cx - s, cy - s, cx + s, cy + s), dpf(6f), dpf(6f), p) }
        else c.drawCircle(cx, cy, R - dpf(10f), p)
    }
}

// the recording screen's level strip: the last 40 readings, newest on the right
class LevelStrip(ctx: Context) : View(ctx) {
    private val hist = FloatArray(40)
    private var n = 0
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    fun push(peak: Float) { System.arraycopy(hist, 1, hist, 0, hist.size - 1); hist[hist.size - 1] = dbPos(peak); n++; invalidate() }
    override fun onDraw(c: Canvas) {
        val bw = dpf(4f); val gap = dpf(4f); val total = hist.size * bw + (hist.size - 1) * gap
        var x = (width - total) / 2
        for (v in hist) {
            val h = maxOf(dpf(3f), height * v)
            p.color = if (v > 0.9f) Pal.hot else if (v > 0f) Pal.ember else Pal.line
            c.drawRoundRect(RectF(x, height - h, x + bw, height.toFloat()), dpf(2f), dpf(2f), p)
            x += bw + gap
        }
    }
}

// the camera screen's two thin vertical level bars
class VMeters(ctx: Context) : View(ctx) {
    private var l = 0f; private var r = 0f
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    fun set(pl: Float, pr: Float) { l = maxOf(dbPos(pl), l - 0.025f); r = maxOf(dbPos(pr), r - 0.025f); invalidate() }
    override fun onDraw(c: Canvas) {
        val bw = dpf(6f); val gap = dpf(4f); val x0 = (width - 2 * bw - gap) / 2
        for ((i, v) in listOf(l, r).withIndex()) {
            val x = x0 + i * (bw + gap)
            p.color = Pal.line; c.drawRoundRect(RectF(x, 0f, x + bw, height.toFloat()), bw / 2, bw / 2, p)
            p.color = Pal.ember; c.drawRoundRect(RectF(x, height * (1 - v), x + bw, height.toFloat()), bw / 2, bw / 2, p)
        }
    }
}
