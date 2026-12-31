package com.example.phonespeakers

/** Der native Teil: Netzwerk und Ton. */
object Player {
    init {
        System.loadLibrary("phonespeakers")
    }

    external fun start(id: Int, name: String, host: String): Boolean
    external fun stop()
    external fun setSide(side: Int)
    external fun setSafe(safe: Boolean)

    /** verbunden, Verzögerung, Bedarf, Ausgabe, Hin und zurück (ms), verloren, Lücken, Lautsprecher */
    external fun stats(): FloatArray
    external fun describe(): String
}
