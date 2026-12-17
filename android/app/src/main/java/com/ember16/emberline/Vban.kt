// EMBERLINE on a phone: the VBAN packet format (VBAN spec revision 13: 28-byte header, PCM AUDIO; SERVICE PING0 so the
// SP-16's UTILITY > NETWORK AUDIO > SEND TO lists this phone). Same rules as the desktop Bridge (Source/Receiver.h).
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

object Vban {
    const val PORT = 6980
    const val HEADER = 28
    private val SR = intArrayOf(
        6000, 12000, 24000, 48000, 96000, 192000, 384000, 8000, 16000, 32000, 64000, 128000,
        256000, 512000, 11025, 22050, 44100, 88200, 176400, 352800, 705600
    )

    class Packet {
        var name = ""
        var rate = 0
        var samples = 0
        var channels = 0
        var type = 0            // 1 = 16-bit, 2 = 24-bit, 4 = float32
        var bytesPerSample = 0
        var frame = 0L          // 32-bit frame counter (unsigned)
    }

    private fun magic(b: ByteArray, n: Int) =
        n >= HEADER && b[0] == 'V'.code.toByte() && b[1] == 'B'.code.toByte() && b[2] == 'A'.code.toByte() && b[3] == 'N'.code.toByte()

    private fun u8(b: ByteArray, i: Int) = b[i].toInt() and 0xff

    // a VBAN PCM audio packet with 16 / 24-bit or float samples, else false
    fun parse(b: ByteArray, n: Int, out: Packet): Boolean {
        if (!magic(b, n)) return false
        if ((u8(b, 4) and 0xe0) != 0 || (u8(b, 7) and 0xf0) != 0 || (u8(b, 7) and 0x08) != 0) return false
        val sr = u8(b, 4) and 0x1f
        if (sr >= SR.size) return false
        out.rate = SR[sr]
        out.samples = u8(b, 5) + 1
        out.channels = u8(b, 6) + 1
        out.type = u8(b, 7) and 0x07
        out.bytesPerSample = when (out.type) { 1 -> 2; 2 -> 3; 4 -> 4; else -> 0 }
        if (out.bytesPerSample == 0 || n != HEADER + out.samples * out.channels * out.bytesPerSample) return false
        var len = 0
        while (len < 16 && b[8 + len] != 0.toByte()) len++
        out.name = String(b, 8, len, Charsets.US_ASCII)
        out.frame = (u8(b, 24) or (u8(b, 25) shl 8) or (u8(b, 26) shl 16)).toLong() or (u8(b, 27).toLong() shl 24)
        return true
    }

    // sample i (interleaved index) of a packet's data as a 24-bit integer
    fun sample24(d: ByteArray, off: Int, type: Int, i: Int): Int = when (type) {
        2 -> { val p = off + i * 3; val v = (d[p].toInt() and 0xff) or ((d[p + 1].toInt() and 0xff) shl 8) or (d[p + 2].toInt() shl 16); v }
        1 -> { val p = off + i * 2; ((d[p].toInt() and 0xff) or (d[p + 1].toInt() shl 8)) shl 8 }
        else -> {
            val p = off + i * 4
            val bits = (d[p].toInt() and 0xff) or ((d[p + 1].toInt() and 0xff) shl 8) or ((d[p + 2].toInt() and 0xff) shl 16) or (d[p + 3].toInt() shl 24)
            val f = java.lang.Float.intBitsToFloat(bits).coerceIn(-1f, 1f)
            Math.round(f * 8388607f)
        }
    }

    fun isPingRequest(b: ByteArray, n: Int) =
        magic(b, n) && (u8(b, 4) and 0xe0) == 0x60 && b[5] == 0.toByte() && b[6] == 0.toByte()

    // the identification reply (PING0, 676 bytes): DeviceName @164, ManufacturerName @228, ApplicationName @292,
    // HostName @356. The SP-16 lists this phone by HostName.
    fun pingReply(request: ByteArray, device: String, host: String): ByteArray {
        val v = ByteArray(HEADER + 676)
        System.arraycopy(request, 0, v, 0, HEADER)
        v[5] = 0x80.toByte()
        val svc = "VBAN Service".toByteArray(Charsets.US_ASCII)
        java.util.Arrays.fill(v, 8, 24, 0)
        System.arraycopy(svc, 0, v, 8, svc.size)
        fun put(off: Int, s: String) {
            val u = s.toByteArray(Charsets.UTF_8)
            System.arraycopy(u, 0, v, HEADER + off, minOf(63, u.size))
        }
        put(164, device); put(228, "EMBER16"); put(292, "EMBERLINE Phone"); put(356, host)
        return v
    }

    // a stereo pair's file name, as the Bridge names them (Source/Recorder.h pairName)
    fun pairName(stream: String, p: Int): String {
        if (stream == "SP16-MASTER") return "Master"
        if (stream == "SP16-BUSES") return when (p) { 0 -> "FX Return"; 1 -> "Phones"; else -> "Input" }
        if (stream == "SP16-OUTS") return if (p == 0) "Main" else "Out ${2 * p + 1}-${2 * p + 2}"
        if (stream.startsWith("SP16-T") && stream.length >= 8) {
            val first = stream.substring(6, 8).toIntOrNull() ?: 0
            if (first > 0) return "Track " + (first + p).toString().padStart(2, '0')
        }
        return "$stream ${p + 1}"
    }
}
