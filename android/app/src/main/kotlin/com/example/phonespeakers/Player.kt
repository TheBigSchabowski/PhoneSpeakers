package com.example.phonespeakers

/** Der native Teil: Netzwerk und Ton. */
object Player {
    init {
        System.loadLibrary("phonespeakers")
    }

    external fun start(id: Int, name: String, host: String): Boolean

    /** Nur dieser eine PC, nur verschlüsselt. [token] ist der Einmal-Code aus dem QR-Code, danach null. */
    external fun startPaired(
        id: Int, name: String, hosts: String, port: Int, computer: ByteArray, secret: ByteArray, token: ByteArray?,
    ): Boolean

    /** Ein neuer geheimer Schlüssel für dieses Handy. */
    external fun newSecret(): ByteArray
    external fun stop()
    external fun setSide(side: Int)

    /** 0 schnell, 1 stabil, 2 Musik */
    external fun setMode(mode: Int)

    /** verbunden, Verzögerung, Bedarf, Ausgabe, Hin und zurück (ms), verloren, Lücken, Lautsprecher, spielt, abgewiesen */
    external fun stats(): FloatArray
    external fun describe(): String
}
