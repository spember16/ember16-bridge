// EMBERLINE on a phone: RECORD. One take = one dated folder in Music/EMBERLINE with a 24-bit stereo WAV per pair, at the
// stream's own rate (44.1 kHz from EMBER16): the SP-16's samples as they arrived, never resampled. Every file of a take
// starts on the same sender sample (EMBER16 starts all stream counters together and every stream uses the same packet
// size), and a lost packet becomes silence of its length, so the stems stay lined up.
// The network thread only copies packets into a queue; this class's own thread writes the files.
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.content.ContentValues
import android.content.Context
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.MediaStore
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.FileChannel
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong

// a 24-bit stereo WAV in the phone's Music collection; the header is rewritten every 2 s so a take cut short (app
// killed, phone off) still opens up to that point
class WavOut(ctx: Context, relPath: String, val fileName: String, private val rate: Int) {
    private val resolver = ctx.contentResolver
    val uri: Uri
    private val pfd: ParcelFileDescriptor
    private val ch: FileChannel
    private val buf = ByteBuffer.allocate(1 shl 18)
    var dataBytes = 0L; private set
    private var lastHeaderMs = 0L

    init {
        val cv = ContentValues().apply {
            put(MediaStore.Audio.Media.DISPLAY_NAME, fileName)
            put(MediaStore.Audio.Media.MIME_TYPE, "audio/x-wav")
            put(MediaStore.Audio.Media.RELATIVE_PATH, relPath)
        }
        uri = resolver.insert(MediaStore.Audio.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY), cv)
            ?: throw IllegalStateException("cannot create $fileName")
        pfd = resolver.openFileDescriptor(uri, "rw") ?: throw IllegalStateException("cannot open $fileName")
        ch = FileOutputStream(pfd.fileDescriptor).channel
        ch.position(0)
        ch.write(header(0))
    }

    private fun header(data: Long): ByteBuffer {
        val d = minOf(data, 0xFFFFFFFFL - 36)
        val h = ByteBuffer.allocate(44).order(ByteOrder.LITTLE_ENDIAN)
        h.put("RIFF".toByteArray()); h.putInt((36 + d).toInt()); h.put("WAVE".toByteArray())
        h.put("fmt ".toByteArray()); h.putInt(16); h.putShort(1); h.putShort(2); h.putInt(rate)
        h.putInt(rate * 6); h.putShort(6); h.putShort(24)
        h.put("data".toByteArray()); h.putInt(d.toInt())
        h.flip(); return h
    }

    fun put24(v: Int) {
        if (buf.remaining() < 3) flush()
        buf.put(v.toByte()); buf.put((v shr 8).toByte()); buf.put((v shr 16).toByte())
        dataBytes += 3
    }

    fun flush() {
        buf.flip(); while (buf.hasRemaining()) ch.write(buf); buf.clear()
        val now = System.currentTimeMillis()
        if (now - lastHeaderMs > 2000) { lastHeaderMs = now; ch.write(header(dataBytes), 0) }
    }

    fun close() {
        try { flush(); ch.write(header(dataBytes), 0); ch.force(true) } finally { ch.close(); pfd.close() }
    }
}

class Take(private val ctx: Context, val all: Boolean, private val mainKey: () -> String?) {
    val name: String = SimpleDateFormat("yyyy-MM-dd HH-mm-ss", Locale.US).format(Date())
    val folder = "Music/EMBERLINE/$name/"
    val startedMs = System.currentTimeMillis()
    val dropped = AtomicLong(0)
    @Volatile var bytes = 0L; private set
    @Volatile var files = 0; private set
    @Volatile var error: String? = null; private set
    @Volatile var finished = false; private set
    @Volatile private var stopping = false

    private class Item(val key: String, val stream: String, val channels: Int, val type: Int, val rate: Int,
                       val samples: Int, val frame: Long, val data: ByteArray)

    private val queue = ArrayBlockingQueue<Item>(40000)        // ~7 s of all 6 TRACKS streams

    // network thread: keep a copy of the packet (main only, or everything)
    fun offer(key: String, p: Vban.Packet, buf: ByteArray, n: Int) {
        if (stopping) return
        if (!all && key != mainKey()) return
        val d = buf.copyOfRange(Vban.HEADER, n)
        if (!queue.offer(Item(key, p.name, p.channels, p.type, p.rate, p.samples, p.frame, d))) dropped.incrementAndGet()
    }

    fun stop() { stopping = true }

    private class StreamFiles(val outs: List<WavOut>, val chans: List<Pair<Int, Int>>, var nextPos: Long)

    private val thread = Thread({ run() }, "emberline take").apply { priority = Thread.MAX_PRIORITY - 1; start() }

    private fun run() {
        val streams = HashMap<String, StreamFiles>()
        var startPos = -1L
        try {
            while (true) {
                val it = queue.poll(200, TimeUnit.MILLISECONDS)
                if (it == null) { if (stopping) break else continue }
                val pos = it.frame * it.samples
                if (startPos < 0) startPos = pos
                val sf = streams.getOrPut(it.key) {
                    val pairs = if (all) (it.channels + 1) / 2 else 1
                    val outs = ArrayList<WavOut>(); val chans = ArrayList<Pair<Int, Int>>()
                    for (p in 0 until pairs) {
                        val l = 2 * p; val r = minOf(it.channels - 1, 2 * p + 1)
                        outs.add(WavOut(ctx, folder, Vban.pairName(it.stream, p) + ".wav", it.rate)); chans.add(l to r)
                    }
                    files += outs.size
                    StreamFiles(outs, chans, startPos)
                }
                // place the packet on the take's timeline: a gap = silence, an overlap = trimmed, a sender restart
                // (counters back to 0, or a big jump) = carry on from here
                var skip = 0
                val gap = pos - sf.nextPos
                if (gap > 0 && gap < it.rate * 10L) { for (o in sf.outs) repeat((gap * 2).toInt()) { o.put24(0) }; sf.nextPos = pos }
                else if (gap < 0 && -gap < it.rate * 2L) skip = (-gap).toInt()
                else if (gap != 0L) sf.nextPos = pos
                if (skip >= it.samples) continue
                for ((k, o) in sf.outs.withIndex()) {
                    val (l, r) = sf.chans[k]
                    for (s in skip until it.samples) {
                        o.put24(Vban.sample24(it.data, 0, it.type, s * it.channels + l))
                        o.put24(Vban.sample24(it.data, 0, it.type, s * it.channels + r))
                    }
                }
                sf.nextPos = pos + it.samples
                bytes = streams.values.sumOf { s -> s.outs.sumOf { o -> o.dataBytes } }
            }
        } catch (e: Exception) {
            error = e.message ?: e.toString()
        } finally {
            for (s in streams.values) for (o in s.outs) try { o.close() } catch (_: Exception) {}
            bytes = streams.values.sumOf { s -> s.outs.sumOf { o -> o.dataBytes } }
            finished = true
        }
    }
}
