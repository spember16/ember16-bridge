// EMBERLINE on a phone: MONITOR. Plays the main pair on the phone's headphones with ~100 ms of buffer (Wi-Fi delivers
// most packets within a few ms but now and then one comes ~85 ms late). The SP-16 and the phone run on different
// clocks, so the buffer is kept near its target by dropping or repeating one sample now and then (inaudible), and
// refills with silence if it runs dry. Monitoring only: recordings never go through here.
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import java.util.concurrent.atomic.AtomicLong

class Monitor(private val rate: Int = 44100) {
    private val cap = 1 shl 16                         // frames (~1.5 s)
    private val ring = FloatArray(cap * 2)
    private val writeIdx = AtomicLong(0)
    private val readIdx = AtomicLong(0)
    private val target = rate / 10                     // 100 ms
    @Volatile private var running = false
    @Volatile var underruns = 0; private set
    private var thread: Thread? = null

    // network thread: one packet's L / R
    fun push(d: ByteArray, off: Int, type: Int, channels: Int, samples: Int, l: Int, r: Int) {
        if (!running) return
        var w = writeIdx.get()
        if (w - readIdx.get() + samples > cap) return  // full: drop
        for (s in 0 until samples) {
            val i = ((w and (cap - 1).toLong()) * 2).toInt()
            ring[i] = Vban.sample24(d, off, type, s * channels + l) / 8388608f
            ring[i + 1] = Vban.sample24(d, off, type, s * channels + r) / 8388608f
            w++
        }
        writeIdx.set(w)
    }

    fun start() {
        if (running) return
        running = true
        readIdx.set(writeIdx.get())
        thread = Thread({ play() }, "emberline monitor").apply { priority = Thread.MAX_PRIORITY; start() }
    }

    fun stop() { running = false; thread?.join(500); thread = null }

    private fun play() {
        val fmt = AudioFormat.Builder().setSampleRate(rate).setEncoding(AudioFormat.ENCODING_PCM_FLOAT)
            .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).build()
        val min = AudioTrack.getMinBufferSize(rate, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_FLOAT)
        val track = AudioTrack.Builder()
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
            .setAudioFormat(fmt).setBufferSizeInBytes(maxOf(min, 4096 * 8))
            .setTransferMode(AudioTrack.MODE_STREAM)
            .setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY).build()
        track.play()
        val chunk = 256
        val out = FloatArray(chunk * 2)
        var filling = true
        var r = readIdx.get()
        try {
            while (running) {
                val fill = writeIdx.get() - r
                if (filling && fill >= target) filling = false
                if (!filling && fill < chunk + 2) { filling = true; underruns++ }
                if (filling) { java.util.Arrays.fill(out, 0f); track.write(out, 0, out.size, AudioTrack.WRITE_BLOCKING); continue }
                if (fill > target + rate / 5) r = writeIdx.get() - target          // far behind (a stall): catch up at once
                // steer: one frame dropped (ahead) or repeated (behind) per chunk while off target
                val step = when { fill > target + 1024 -> 1; fill < target - 1024 -> -1; else -> 0 }
                var src = r
                for (k in 0 until chunk) {
                    if (step == -1 && k == chunk / 2) src--                          // repeat one frame
                    val i = ((src and (cap - 1).toLong()) * 2).toInt()
                    out[2 * k] = ring[i]; out[2 * k + 1] = ring[i + 1]
                    src++
                    if (step == 1 && k == chunk / 2) src++                          // skip one frame
                }
                r = src; readIdx.set(r)
                track.write(out, 0, out.size, AudioTrack.WRITE_BLOCKING)
            }
        } finally {
            track.stop(); track.release()
        }
    }
}
