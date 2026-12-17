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
        var lastFrame = -1L
        val peak = FloatArray(64)          // per channel, since the UI last read it
    }

    val streams = ConcurrentHashMap<String, StreamInfo>()
    @Volatile var deviceName = "Android phone"
    @Volatile var error: String? = null; private set
    @Volatile var take: Take? = null; private set
    @Volatile var lastTake: Take? = null; private set
    @Volatile var recordAll = false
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
                if (st.lastFrame >= 0) {
                    val gap = (pk.frame - st.lastFrame - 1) and 0xFFFFFFFFL
                    if (gap in 1..63) st.lost += gap
                }
                st.lastFrame = pk.frame; st.packets++; st.lastSeenMs = now
                val total = pk.samples * pk.channels
                for (i in 0 until total) {
                    val c = i % pk.channels
                    if (c >= 64) continue
                    val v = Math.abs(Vban.sample24(buf, Vban.HEADER, pk.type, i)) / 8388608f
                    if (v > st.peak[c]) st.peak[c] = v
                }
                if (key == mainKey) {
                    if (monitorOn) monitor.push(buf, Vban.HEADER, pk.type, pk.channels, pk.samples, 0, minOf(1, pk.channels - 1))
                }
                take?.offer(key, pk, buf, n)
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
