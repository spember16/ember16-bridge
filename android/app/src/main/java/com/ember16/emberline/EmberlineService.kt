// EMBERLINE on a phone: keeps the receiver alive with the screen off (foreground service + Wi-Fi locks: multicast so
// the SP-16's search reaches the phone, low latency so Wi-Fi power saving does not batch the packets, a CPU wake lock).
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.wifi.WifiManager
import android.os.IBinder
import android.os.PowerManager

class EmberlineService : Service() {
    private var mcast: WifiManager.MulticastLock? = null
    private var wifi: WifiManager.WifiLock? = null
    private var cpu: PowerManager.WakeLock? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(NotificationChannel("emberline", "EMBERLINE", NotificationManager.IMPORTANCE_LOW))
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE)
        val n = Notification.Builder(this, "emberline")
            .setContentTitle("EMBERLINE")
            .setContentText(if (Engine.take != null) "Recording" else "Listening for the SP-16")
            .setSmallIcon(R.drawable.ic_fg)
            .setContentIntent(open)
            .setOngoing(true)
            .build()
        startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
        if (mcast == null) {
            val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
            mcast = wm.createMulticastLock("emberline").apply { setReferenceCounted(false); acquire() }
            @Suppress("DEPRECATION")
            wifi = wm.createWifiLock(WifiManager.WIFI_MODE_FULL_LOW_LATENCY, "emberline").apply { setReferenceCounted(false); acquire() }
            val pm = getSystemService(PowerManager::class.java)
            cpu = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "emberline:rx").apply { setReferenceCounted(false); acquire() }
        }
        Engine.start(this)
        return START_STICKY
    }

    override fun onDestroy() {
        Engine.stopRecording()
        Engine.stop()
        mcast?.release(); wifi?.release(); cpu?.release()
        mcast = null; wifi = null; cpu = null
        super.onDestroy()
    }
}
