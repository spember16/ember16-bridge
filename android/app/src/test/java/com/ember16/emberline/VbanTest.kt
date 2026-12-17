package com.ember16.emberline

import org.junit.Assert.*
import org.junit.Test

class VbanTest {
    // a packet exactly as EMBER16 builds it (juce/app/Vban.h header + put24): 44.1 kHz, 24-bit, 8 ch, 48 samples
    private fun ember16Packet(name: String, ch: Int, samples: Int, frame: Long, value: (Int, Int) -> Int): ByteArray {
        val p = ByteArray(28 + samples * ch * 3)
        p[0] = 'V'.code.toByte(); p[1] = 'B'.code.toByte(); p[2] = 'A'.code.toByte(); p[3] = 'N'.code.toByte()
        p[4] = 16; p[5] = (samples - 1).toByte(); p[6] = (ch - 1).toByte(); p[7] = 2
        name.toByteArray().copyInto(p, 8)
        for (i in 0 until 4) p[24 + i] = (frame shr (8 * i)).toByte()
        for (s in 0 until samples) for (c in 0 until ch) {
            val v = value(s, c); val o = 28 + (s * ch + c) * 3
            p[o] = v.toByte(); p[o + 1] = (v shr 8).toByte(); p[o + 2] = (v shr 16).toByte()
        }
        return p
    }

    @Test fun parsesEmber16Packets() {
        val b = ember16Packet("SP16-OUTS", 8, 48, 0xF0000001L) { s, c -> (s * 1000 - c * 300000) }
        val pk = Vban.Packet()
        assertTrue(Vban.parse(b, b.size, pk))
        assertEquals("SP16-OUTS", pk.name); assertEquals(44100, pk.rate); assertEquals(48, pk.samples)
        assertEquals(8, pk.channels); assertEquals(2, pk.type); assertEquals(0xF0000001L, pk.frame)
        for (s in 0 until 48) for (c in 0 until 8)
            assertEquals(s * 1000 - c * 300000, Vban.sample24(b, 28, 2, s * 8 + c))
        assertFalse(Vban.parse(b, b.size - 1, pk))                    // wrong length
        assertEquals(-8388607, Vban.sample24(ember16Packet("X", 1, 1, 0) { _, _ -> -8388607 }, 28, 2, 0))
    }

    @Test fun answersTheSp16Search() {
        val req = ByteArray(28); "VBAN".toByteArray().copyInto(req); req[4] = 0x60; "VBAN Service".toByteArray().copyInto(req, 8)
        assertTrue(Vban.isPingRequest(req, 28))
        val r = Vban.pingReply(req, "EMBERLINE Phone", "Pixel 8")
        assertEquals(28 + 676, r.size)
        assertEquals(0x80.toByte(), r[5])
        assertEquals("Pixel 8", String(r, 28 + 356, 7))
        assertEquals("EMBERLINE Phone", String(r, 28 + 292, 15))
        val audio = ember16Packet("SP16-OUTS", 2, 4, 0) { _, _ -> 0 }
        assertFalse(Vban.isPingRequest(audio, audio.size))
    }

    @Test fun namesFilesLikeTheBridge() {
        assertEquals("Main", Vban.pairName("SP16-OUTS", 0)); assertEquals("Out 7-8", Vban.pairName("SP16-OUTS", 3))
        assertEquals("Track 06", Vban.pairName("SP16-T05-08", 1)); assertEquals("Master", Vban.pairName("SP16-MASTER", 0))
        assertEquals("Input", Vban.pairName("SP16-BUSES", 2))
    }
}
