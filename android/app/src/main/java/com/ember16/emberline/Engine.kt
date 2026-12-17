// EMBERLINE on a phone: the receiver. One UDP socket on 6980: answers the SP-16's SEND TO search (VBAN ping), counts
// each stream's packets and losses, keeps peak levels for the meters, and hands packets to MONITOR and RECORD.
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetSocketAddress
import java.net.SocketTimeoutException
import java.util.concurrent.ConcurrentHashMap

object Engine {
    class StreamInfo(val key: String, val name: String, val ip: String, val channels: Int, val rate: Int) {
        @Volatile var packets = 0L
        @Volatile var lost = 0L
        @Volatile var lastSeenMs = 0L
        @Volatile var copies = 0L          // second copies dropped (the SP-16's SEND TWICE is on)
        @Volatile var recovered = 0L       // gaps filled by a second copy
        val peak = FloatArray(64)          // per channel, since the UI last read it
        // [twice] reorder window: packets play in frame order; a missing frame waits up to kWindow packets for its
        // second copy (SEND TWICE resends every packet 16 packets later), then counts as lost
        var released = -1L                 // the last frame handed on (-1 = none yet)
        val pending = HashMap<Long, ByteArray>()
        val missed = HashSet<Long>()       // frames that went missing and are still waited for
    }

    val streams = ConcurrentHashMap<String, StreamInfo>()
    @Volatile var deviceName = "Android phone"
    @Volatile var error: String? = null; private set
    @Volatile var take: Take? = null; private set
    @Volatile var lastTake: Take? = null; private set
    @Volatile var recordAll = false
    @Volatile var videos: List<VideoTake> = emptyList()   // CAMERA: the films being made (1, or 2 in dual two-files); their sound = the main mix
    @Volatile var monitorOn = false; private set
    val monitor = Monitor()
    @Volatile private var running = false
    @Volatile private var socket: DatagramSocket? = null
    private var thread: Thread? = null
    @Volatile private var mainKey: String? = null
    private lateinit var appCtx: Context

    val isRunning get() = running

    // [wifi] the phone's Wi-Fi (or Ethernet) network. Phones often keep mobile data as the default network even on
    // Wi-Fi (Samsung's "switch to mobile data"), and then an unbound socket answers the SP-16's search over mobile
    // data, so the SP-16 never sees the phone. The socket is bound to Wi-Fi, and re-made when Wi-Fi changes.
    @Volatile var wifi: Network? = null; private set
    private var netCb: ConnectivityManager.NetworkCallback? = null

    private fun watchWifi() {
        val cm = appCtx.getSystemService(ConnectivityManager::class.java)
        val req = NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
            .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET).build()
        val cb = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) { wifi = network; socket?.close() }
            override fun onLost(network: Network) { if (wifi == network) { wifi = null; socket?.close() } }
        }
        netCb = cb
        try { cm.requestNetwork(req, cb) } catch (e: Exception) { error = "Wi-Fi: ${e.message}" }
    }

    // this phone's address on its Wi-Fi, or null when not on Wi-Fi
    fun wifiAddress(): String? {
        val n = wifi ?: return null
        val lp = appCtx.getSystemService(ConnectivityManager::class.java).getLinkProperties(n) ?: return null
        return lp.linkAddresses.map { it.address }.firstOrNull { it is java.net.Inet4Address }?.hostAddress
    }

    fun start(ctx: Context) {
        if (running) return
        appCtx = ctx.applicationContext
        running = true; error = null
        watchWifi()
        thread = Thread({ loop() }, "emberline net").apply { priority = Thread.MAX_PRIORITY; start() }
    }

    fun stop() {
        running = false
        netCb?.let { try { appCtx.getSystemService(ConnectivityManager::class.java).unregisterNetworkCallback(it) } catch (_: Exception) {} }
        netCb = null
        socket?.close()
        thread?.join(1000); thread = null
        setMonitor(false)
    }

    fun setMonitor(on: Boolean) { monitorOn = on; if (on) monitor.start() else monitor.stop() }

    fun startRecording(): Take? {
        if (take != null) return take
        val t = Take(appCtx, recordAll) { mainKey }
        take = t
        return t
    }

    fun stopRecording() { val t = take ?: return; take = null; t.stop(); lastTake = t }

    // the stream the main mix comes from: from the sender heard most recently, SP16-MASTER (TRACKS) or SP16-OUTS
    // (OUTPUTS, MAIN L R = its first two channels), else that sender's first stream
    fun mainStream(): StreamInfo? {
        val now = System.currentTimeMillis()
        val live = streams.values.filter { now - it.lastSeenMs < 2000 }
        if (live.isEmpty()) return null
        val ip = live.maxBy { it.lastSeenMs }.ip
        val mine = live.filter { it.ip == ip }
        return mine.firstOrNull { it.name == "SP16-MASTER" } ?: mine.firstOrNull { it.name == "SP16-OUTS" }
            ?: mine.minBy { it.name }
    }

    private const val kWindow = 24         // packets (~26 ms at 48 samples)

    // network thread: a packet arrives; hand packets on in frame order (duplicates dropped, a gap waits for its copy)
    internal var releaseHook: ((Long) -> Unit)? = null      // tests
    internal fun arrive(st: StreamInfo, key: String, pk: Vban.Packet, buf: ByteArray, n: Int) {
        val f = pk.frame
        if (st.released < 0) { st.released = f - 1 }
        var d = ((f - st.released) and 0xFFFFFFFFL).toInt()         // frames ahead of the last handed on (wraps)
        if (d > 5000 || d < -200) {                                      // the sender restarted (a copy is never > kWindow behind): start over
            st.pending.clear(); st.missed.clear(); st.released = f - 1; d = 1
        }
        if (d <= 0 || st.pending.containsKey(f)) { st.copies++; return }  // already handed on, or already waiting
        if (st.missed.remove(f)) st.recovered++
        if (d == 1) { release(st, key, pk, buf, n, true); st.released = f }
        else {
            st.pending[f] = buf.copyOf(n)
            for (k in st.released + 1 until f) if (!st.pending.containsKey(k and 0xFFFFFFFFL)) st.missed.add(k and 0xFFFFFFFFL)
        }
        // hand on what is now in order; give up on a missing frame once kWindow newer packets are here
        val tmp = Vban.Packet()
        while (st.pending.isNotEmpty()) {
            val next = (st.released + 1) and 0xFFFFFFFFL
            val p = st.pending.remove(next)
            if (p != null) { if (Vban.parse(p, p.size, tmp)) release(st, key, tmp, p, p.size, false); st.released = next; continue }
            val newest = st.pending.keys.maxOf { ((it - st.released) and 0xFFFFFFFFL) }
            if (newest <= kWindow) break
            st.lost++; st.missed.remove(next); st.released = next              // lost for good: Take fills silence
        }
        if (st.missed.size > 256) st.missed.clear()
    }

    private fun release(st: StreamInfo, key: String, pk: Vban.Packet, b: ByteArray, n: Int, fresh: Boolean) {
        releaseHook?.invoke(pk.frame)
        val total = pk.samples * pk.channels
        for (i in 0 until total) {
            val c = i % pk.channels
            if (c >= 64) continue
            val v = Math.abs(Vban.sample24(b, Vban.HEADER, pk.type, i)) / 8388608f
            if (v > st.peak[c]) st.peak[c] = v
        }
        if (key == mainKey) {
            if (monitorOn) monitor.push(b, Vban.HEADER, pk.type, pk.channels, pk.samples, 0, minOf(1, pk.channels - 1))
            for (v in videos) v.audio(pk, b, if (fresh) v.now() else 0L)
        }
        take?.offer(key, pk, b, n)
    }

    private fun loop() {
        var lastPick = 0L
        while (running) {
          val net = wifi
          if (net == null) { Thread.sleep(300); continue }
          try {
            val s = DatagramSocket(null)
            s.reuseAddress = true; s.broadcast = true
            s.receiveBufferSize = 4 shl 20
            s.soTimeout = 500
            s.bind(InetSocketAddress(Vban.PORT))
            net.bindSocket(s)
            socket = s
            error = null
            val buf = ByteArray(2048)
            val dp = DatagramPacket(buf, buf.size)
            val pk = Vban.Packet()
            while (running) {
                if (wifi != net) break
                try { dp.length = buf.size; s.receive(dp) } catch (_: SocketTimeoutException) { continue }
                val n = dp.length
                val now = System.currentTimeMillis()
                if (now - lastPick > 300) { lastPick = now; mainKey = mainStream()?.key }
                if (Vban.isPingRequest(buf, n)) {
                    val r = Vban.pingReply(buf, "EMBERLINE Phone", deviceName)
                    try { s.send(DatagramPacket(r, r.size, dp.address, dp.port)) } catch (_: Exception) {}
                    continue
                }
                if (!Vban.parse(buf, n, pk)) continue
                val ip = dp.address.hostAddress ?: continue
                val key = "$ip/${pk.name}"
                var st = streams[key]
                if (st == null || st.channels != pk.channels || st.rate != pk.rate) {
                    st = StreamInfo(key, pk.name, ip, pk.channels, pk.rate); streams[key] = st
                    if (mainKey == null) mainKey = mainStream()?.key ?: key
                }
                st.packets++; st.lastSeenMs = now
                arrive(st, key, pk, buf, n)
            }
          } catch (e: Exception) {
            if (running && wifi == net && e !is java.net.SocketException) error = "network: ${e.message}"
            if (running && wifi == net) Thread.sleep(500)
          } finally {
            socket?.close(); socket = null
          }
        }
    }
}
