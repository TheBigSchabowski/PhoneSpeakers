package com.example.phonespeakers

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.os.SystemClock
import android.util.Log
import kotlin.random.Random

/**
 * Spielt weiter, wenn die App verlassen oder das Handy gesperrt wird. Die
 * Benachrichtigung ist Pflicht und zugleich der Aus-Knopf.
 */
class PlayerService : Service() {
    private val handler = Handler(Looper.getMainLooper())
    private val wifiLocks = mutableListOf<WifiManager.WifiLock>()
    private var wakeLock: PowerManager.WakeLock? = null
    private var host = ""
    private var playing = false
    private var ticks = 0
    private var shownConnected: Boolean? = null
    private var lastUseful = 0L

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_STOP) {
            stopSelf()
            return START_NOT_STICKY
        }
        showNotification(false)
        if (running && intent?.action == ACTION_RESTART) {
            // Andere Quelle oder neu gekoppelt.
            lastUseful = SystemClock.elapsedRealtime()
            startPlayer()
        }
        if (!running) {
            running = true
            // Ohne Angabe sucht die App den Mac selbst; "host" ist für Tests per adb.
            host = intent?.getStringExtra("host") ?: ""
            lastUseful = SystemClock.elapsedRealtime()
            keepAwake()
            startPlayer()
            handler.post(watch)
        }
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        handler.removeCallbacks(watch)
        if (running) Player.stop()
        running = false
        wifiLocks.forEach { it.release() }
        wifiLocks.clear()
        wakeLock?.release()
        wakeLock = null
        super.onDestroy()
    }

    private fun startPlayer() {
        val prefs = getSharedPreferences("box", Context.MODE_PRIVATE)
        if (!prefs.contains("id")) prefs.edit().putInt("id", Random.nextInt()).apply()
        Player.setSide(prefs.getInt("side", 1))
        Player.setMode(Source.mode(prefs))
        val id = prefs.getInt("id", 1)
        val name = Build.MODEL.take(30)
        val pc = if (Source.isPc(prefs)) PairedPc.load(prefs) else null
        playing = when {
            pc != null -> Player.startPaired(id, name, pc.hosts, pc.port, pc.key, PairedPc.secret(prefs), pc.token)
            Source.isPc(prefs) -> false  // noch nicht gekoppelt
            else -> Player.start(id, name, host)
        }
    }

    // "Low latency" wirkt nur bei eingeschaltetem Bildschirm, der andere Modus auf
    // älteren Geräten auch danach.
    @Suppress("DEPRECATION")
    private fun keepAwake() {
        val wifi = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
        val modes = mutableListOf(WifiManager.WIFI_MODE_FULL_HIGH_PERF)
        if (Build.VERSION.SDK_INT >= 29) modes += WifiManager.WIFI_MODE_FULL_LOW_LATENCY
        for (mode in modes) {
            wifiLocks += wifi.createWifiLock(mode, "PhoneSpeakers:$mode").apply {
                setReferenceCounted(false)
                acquire()
            }
        }
        val power = getSystemService(Context.POWER_SERVICE) as PowerManager
        wakeLock = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "PhoneSpeakers:play").apply { acquire() }
    }

    private val watch = object : Runnable {
        override fun run() {
            val s = Player.stats()
            val connected = s[0] > 0
            val now = SystemClock.elapsedRealtime()
            val sounding = s[8] > 0
            if (sounding || visible) lastUseful = now
            if (now - lastUseful > if (connected) SILENT_MS else GIVE_UP_MS) {
                stopSelf()  // vergessen: nicht die ganze Nacht suchen oder auf Ton warten
                return
            }
            if (connected) PairedPc.tokenUsed(getSharedPreferences("box", Context.MODE_PRIVATE))
            if (connected != shownConnected) showNotification(connected)
            // Der Ausgang kann kurz belegt sein, etwa durch einen Anruf.
            if (!playing && ticks % 2 == 1) startPlayer()
            if (++ticks % 5 == 0) {
                Log.i("PhoneSpeakers", s.joinToString(" ") { "%.1f".format(it) } + " " + Player.describe())
            }
            handler.postDelayed(this, 1000)
        }
    }

    private fun showNotification(connected: Boolean) {
        shownConnected = connected
        val manager = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        val builder = if (Build.VERSION.SDK_INT >= 26) {
            manager.createNotificationChannel(
                NotificationChannel(CHANNEL, "Wiedergabe", NotificationManager.IMPORTANCE_LOW),
            )
            Notification.Builder(this, CHANNEL)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
        }
        val open = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE,
        )
        val stop = PendingIntent.getService(
            this, 1, Intent(this, PlayerService::class.java).setAction(ACTION_STOP), PendingIntent.FLAG_IMMUTABLE,
        )
        @Suppress("DEPRECATION")
        val notification = builder
            .setSmallIcon(R.drawable.ic_notification)
            .setContentTitle(getString(R.string.app_name))
            .setContentText(if (connected) "Verbunden, spielt auch gesperrt weiter" else "Sucht den Computer …")
            .setContentIntent(open)
            .setOngoing(true)
            .addAction(Notification.Action.Builder(R.drawable.ic_notification, "Beenden", stop).build())
            .build()
        if (Build.VERSION.SDK_INT >= 29) {
            startForeground(1, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK)
        } else {
            startForeground(1, notification)
        }
    }

    companion object {
        const val ACTION_STOP = "stop"
        const val ACTION_RESTART = "restart"
        private const val CHANNEL = "play"
        private const val GIVE_UP_MS = 10 * 60 * 1000L
        private const val SILENT_MS = 2 * 60 * 60 * 1000L

        // Beides nur im Haupt-Thread.
        var running = false
            private set
        var visible = false
    }
}
