package com.example.phonespeakers

import android.Manifest
import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.media.AudioManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.View
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import kotlin.math.roundToInt

/** Nur die Bedienung; gespielt wird im PlayerService. */
class MainActivity : Activity() {
    private val prefs by lazy { getSharedPreferences("box", Context.MODE_PRIVATE) }
    private val handler = Handler(Looper.getMainLooper())

    private lateinit var status: TextView
    private lateinit var delay: TextView
    private lateinit var hint: TextView
    private lateinit var details: TextView
    private lateinit var power: TextView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        volumeControlStream = AudioManager.STREAM_MUSIC
        setContentView(buildView())
        // Ohne Erlaubnis läuft alles genauso, nur die Benachrichtigung bleibt unsichtbar.
        if (Build.VERSION.SDK_INT >= 33 && savedInstanceState == null &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
        }
    }

    override fun onStart() {
        super.onStart()
        PlayerService.visible = true
        startPlaying()
        handler.post(refresh)
    }

    override fun onStop() {
        handler.removeCallbacks(refresh)
        PlayerService.visible = false
        super.onStop()
    }

    private fun startPlaying() {
        val service = Intent(this, PlayerService::class.java).putExtra("host", intent.getStringExtra("host") ?: "")
        if (Build.VERSION.SDK_INT >= 26) startForegroundService(service) else startService(service)
    }

    private val refresh = object : Runnable {
        override fun run() {
            val s = Player.stats()
            val connected = PlayerService.running && s[0] > 0
            status.text = when {
                connected -> "Verbunden mit dem Mac"
                PlayerService.running -> "Suche den Mac …"
                else -> "Beendet"
            }
            power.text = if (PlayerService.running) "Beenden" else "Starten"
            status.setTextColor(if (connected) GREEN else GREY)
            delay.text = if (connected && s[1] > 0) "${s[1].roundToInt()} ms" else "–"
            hint.text = when {
                !connected -> "Mac und Handy müssen im selben WLAN sein. Auf dem Mac muss der Sender " +
                    "laufen."
                s[7] > 1 -> "${s[7].toInt()} Lautsprecher spielen zusammen."
                else -> "vom Eingang bis zum Lautsprecher"
            }
            details.text = String.format(
                java.util.Locale.GERMAN,
                "Ausgabe %.1f ms · Funk hin und zurück %.1f ms\n%d Pakete verloren · %d Lücken\n%s",
                s[3], s[4], s[5].toInt(), s[6].toInt(), Player.describe(),
            )
            handler.postDelayed(this, 500)
        }
    }

    // ---- Oberfläche -------------------------------------------------------------

    private fun buildView(): View {
        val column = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(24), dp(56), dp(24), dp(32))
        }
        status = label(16f, GREY)
        delay = label(64f, Color.WHITE).apply { typeface = Typeface.create("sans-serif-light", Typeface.NORMAL) }
        hint = label(14f, GREY)
        details = label(12f, GREY)
        column.addView(status)
        column.addView(delay)
        column.addView(hint)
        column.addView(caption("Dieses Handy spielt"))
        column.addView(choice(listOf("Links", "Stereo", "Rechts"), prefs.getInt("side", 1)) {
            prefs.edit().putInt("side", it).apply()
            Player.setSide(it)
        })
        column.addView(caption("Verzögerung"))
        column.addView(choice(listOf("Schnell", "Stabil"), if (prefs.getBoolean("safe", true)) 1 else 0) {
            prefs.edit().putBoolean("safe", it == 1).apply()
            Player.setSafe(it == 1)
        })
        column.addView(label(13f, GREY).apply {
            text = "„Stabil“ hilft, wenn es knackt."
            setPadding(0, dp(8), 0, dp(28))
        })
        power = label(16f, Color.WHITE).apply {
            minHeight = dp(52)
            setPadding(dp(32), 0, dp(32), 0)
            isClickable = true
            isFocusable = true
            background = GradientDrawable().apply {
                cornerRadius = dp(14).toFloat()
                setColor(SURFACE)
            }
            setOnClickListener {
                if (PlayerService.running) {
                    stopService(Intent(this@MainActivity, PlayerService::class.java))
                } else {
                    startPlaying()
                }
            }
        }
        column.addView(power, LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT))
        column.addView(label(13f, GREY).apply {
            text = "Spielt weiter, wenn du die App verlässt oder das Handy sperrst."
            setPadding(0, dp(8), 0, dp(28))
        })
        column.addView(details)
        return ScrollView(this).apply {
            setBackgroundColor(BACKGROUND)
            isFillViewport = true
            addView(column)
        }
    }

    private fun label(size: Float, color: Int) = TextView(this).apply {
        textSize = size
        setTextColor(color)
        gravity = Gravity.CENTER
    }

    private fun caption(text: String) = label(14f, Color.WHITE).apply {
        this.text = text
        setPadding(0, dp(32), 0, dp(10))
    }

    private fun choice(names: List<String>, selected: Int, onPick: (Int) -> Unit): View {
        val row = LinearLayout(this)
        val buttons = names.mapIndexed { index, name ->
            label(16f, Color.WHITE).apply {
                text = name
                minHeight = dp(52)
                isClickable = true
                isFocusable = true
                val params = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                if (index > 0) params.marginStart = dp(8)
                row.addView(this, params)
            }
        }
        fun show(picked: Int) = buttons.forEachIndexed { index, button ->
            button.isSelected = index == picked
            button.setTextColor(if (index == picked) BACKGROUND else Color.WHITE)
            button.background = GradientDrawable().apply {
                cornerRadius = dp(14).toFloat()
                setColor(if (index == picked) ORANGE else SURFACE)
            }
        }
        buttons.forEachIndexed { index, button ->
            button.setOnClickListener {
                show(index)
                onPick(index)
            }
        }
        show(selected)
        return row
    }

    private fun dp(value: Int) = (value * resources.displayMetrics.density).roundToInt()

    private companion object {
        val BACKGROUND = Color.rgb(18, 18, 20)
        val SURFACE = Color.rgb(44, 44, 50)
        val GREY = Color.rgb(170, 170, 178)
        val GREEN = Color.rgb(110, 220, 140)
        val ORANGE = Color.rgb(255, 170, 70)
    }
}
