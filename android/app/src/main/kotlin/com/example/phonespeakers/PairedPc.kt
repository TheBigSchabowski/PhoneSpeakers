package com.example.phonespeakers

import android.content.SharedPreferences
import android.net.Uri
import android.util.Base64

/** Woher der Ton kommt: vom gekoppelten PC (verschlüsselt) oder von einem Mac (offen). */
object Source {
    const val PC = 0
    const val MAC = 1

    fun isPc(prefs: SharedPreferences) = prefs.getInt("source", PC) == PC

    /** Vom PC kommt meist Musik oder ein Video, vom Mac die eigene Gitarre. Bis jemand etwas anderes wählt. */
    fun mode(prefs: SharedPreferences) = prefs.getInt("mode", if (isPc(prefs)) 2 else 1)
}

/** Der gekoppelte PC. Echt ist er, wenn er den geheimen Teil zu [key] hat; Adressen sind nur Hinweise. */
class PairedPc(val name: String, val key: ByteArray, val port: Int, val hosts: String, val token: ByteArray?) {
    fun save(prefs: SharedPreferences) = prefs.edit()
        .putString("pc_name", name)
        .putString("pc_key", encode(key))
        .putInt("pc_port", port)
        .putString("pc_hosts", hosts)
        .putString("pc_token", token?.let(::encode))
        .apply()

    companion object {
        private const val FLAGS = Base64.URL_SAFE or Base64.NO_PADDING or Base64.NO_WRAP

        private fun encode(bytes: ByteArray) = Base64.encodeToString(bytes, FLAGS)
        private fun decode(text: String?, size: Int): ByteArray? =
            runCatching { Base64.decode(text, FLAGS) }.getOrNull()?.takeIf { it.size == size }

        /** Inhalt des QR-Codes: `phonespeakers://pair?v=2&k=…&t=…&p=…&h=…&n=…` */
        fun parse(link: String): PairedPc? {
            val uri = Uri.parse(link.trim())
            if (uri.scheme != "phonespeakers" || uri.host != "pair" || uri.isOpaque) return null
            if (uri.getQueryParameter("v") != "2") return null
            return PairedPc(
                name = uri.getQueryParameter("n")?.takeIf { it.isNotBlank() }?.take(40) ?: "PC",
                key = decode(uri.getQueryParameter("k"), 32) ?: return null,
                port = uri.getQueryParameter("p")?.toIntOrNull()?.takeIf { it in 1..65535 } ?: return null,
                hosts = uri.getQueryParameter("h").orEmpty(),
                token = decode(uri.getQueryParameter("t"), 16) ?: return null,
            )
        }

        fun load(prefs: SharedPreferences): PairedPc? {
            val key = decode(prefs.getString("pc_key", null), 32) ?: return null
            return PairedPc(
                name = prefs.getString("pc_name", null) ?: "PC",
                key = key,
                port = prefs.getInt("pc_port", 47800),
                hosts = prefs.getString("pc_hosts", null).orEmpty(),
                token = decode(prefs.getString("pc_token", null), 16),
            )
        }

        fun tokenUsed(prefs: SharedPreferences) {
            if (prefs.contains("pc_token")) prefs.edit().remove("pc_token").apply()
        }

        /** Der geheime Schlüssel dieses Handys. Verlässt es nie. */
        fun secret(prefs: SharedPreferences): ByteArray =
            decode(prefs.getString("secret", null), 32)
                ?: Player.newSecret().also { prefs.edit().putString("secret", encode(it)).apply() }
    }
}
