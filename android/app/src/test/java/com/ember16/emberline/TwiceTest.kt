package com.ember16.emberline

import org.junit.Assert.*
import org.junit.Test

class TwiceTest {
    private fun pkt(frame: Long): ByteArray {
        val p = ByteArray(28 + 48 * 2 * 3)
        "VBAN".toByteArray().copyInto(p); p[4] = 16; p[5] = 47; p[6] = 1; p[7] = 2
        "SP16-MASTER".toByteArray().copyInto(p, 8)
        for (i in 0 until 4) p[24 + i] = (frame shr (8 * i)).toByte()
        return p
    }

    // what the SP-16 sends with SEND TWICE: frames 0..15, then each new frame followed by the one 16 before it
    private fun twiceOrder(frames: Int): List<Long> {
        val out = ArrayList<Long>()
        for (f in 0 until frames) { out.add(f.toLong()); if (f >= 16) out.add((f - 16).toLong()) }
        return out
    }

    private fun run(order: List<Long>, drop: (Int, Long) -> Boolean): Triple<List<Long>, Engine.StreamInfo, Int> {
        val st = Engine.StreamInfo("k", "SP16-MASTER", "1.2.3.4", 2, 44100)
        val got = ArrayList<Long>()
        Engine.releaseHook = { got.add(it) }
        val pk = Vban.Packet()
        for ((i, f) in order.withIndex()) {
            if (drop(i, f)) continue
            val b = pkt(f); assertTrue(Vban.parse(b, b.size, pk))
            Engine.arrive(st, "k", pk, b, b.size)
        }
        Engine.releaseHook = null
        return Triple(got, st, order.size)
    }

    @Test fun copiesAreDroppedAndOrderIsKept() {
        val (got, st, _) = run(twiceOrder(200)) { _, _ -> false }
        assertEquals((0L until 200L).toList(), got)
        assertEquals(184L, st.copies); assertEquals(0L, st.lost)
    }

    @Test fun aBurstOfLossIsFilledByTheSecondCopies() {
        // Wi-Fi drops 10 packets in a row (both copies of nothing: the second copies come 16 later)
        val (got, st, _) = run(twiceOrder(300)) { i, _ -> i in 100..109 }
        assertEquals((0L until 300L).toList(), got)
        assertEquals(0L, st.lost); assertTrue(st.recovered > 0)
    }

    @Test fun bothCopiesLostBecomesAGap() {
        val (got, st, _) = run(twiceOrder(300)) { _, f -> f == 120L }
        assertEquals((0L until 300L).filter { it != 120L }, got)
        assertEquals(1L, st.lost)
    }

    @Test fun withoutSendTwiceAGapWaitsOnlyTheWindow() {
        val (got, st, _) = run((0L until 100L).toList()) { _, f -> f == 50L }
        assertEquals((0L until 100L).filter { it != 50L }, got)
        assertEquals(1L, st.lost); assertEquals(0L, st.copies)
    }

    @Test fun aSenderRestartStartsOver() {
        val (got, _, _) = run((1000L until 1100L).toList() + (0L until 50L).toList()) { _, _ -> false }
        assertEquals((1000L until 1100L).toList() + (0L until 50L).toList(), got)
    }
}
