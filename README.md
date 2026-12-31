# PhoneSpeakers

Android-Handys als kabellose Lautsprecher für den Mac, mit so wenig Verzögerung, dass man darüber Gitarre üben kann.
Dazu ein kleines Routing-Beispiel, das denselben Eingang gleichzeitig auf Handys, Bluetooth-Boxen und Kabel-Ausgänge
verteilt. Gedacht als Bausteine für eigene Projekte, nicht als fertiges Produkt.

- **Schnell:** auf einem Pixel 9 im normalen WLAN 25–32 ms („Schnell“, mit gelegentlichem Knacken) oder 38–46 ms
  („Stabil“, fast ohne Lücken), vom Eingang bis zum Lautsprecher. Errechnet aus den Uhren beider Geräte.
- **Synchron:** Mehrere Handys spielen zusammen, jedes links, rechts oder stereo. Im simulierten WLAN lagen zwei
  Empfänger höchstens 0,3 ms auseinander.
- **Gesperrt weiterspielen:** Die App läuft mit ausgeschaltetem Bildschirm weiter.
- **Alte Handys:** gebaut für Android ab Version 6 (auf alten Geräten noch nicht getestet).

> **Der Ton geht unverschlüsselt und ohne Anmeldung durchs lokale Netz.** Wer im selben WLAN ist, kann mithören.
> Nur im eigenen Netz benutzen.

## Ausprobieren

```sh
./build.sh                       # braucht die Xcode-Kommandozeilenwerkzeuge
build/router --list              # Namen der Ein- und Ausgänge
build/router --in "YOUR_AUDIO_INPUT" --phones
build/router --in "YOUR_AUDIO_INPUT" --phones --out "YOUR_SPEAKER" --fast
```

Statt des Beispiels kann auch [NicheLooper](https://github.com/TheBigSchabowski/NicheLooper) auf dem Mac der Sender sein.

Die App in `android/` mit Android Studio öffnen oder `./gradlew assembleRelease`. Sie findet den Mac von selbst, wenn
beide im selben WLAN sind. macOS fragt beim ersten Mal nach dem Mikrofon und dem lokalen Netzwerk.
`build/test_tone` schickt einen leisen Testton, ganz ohne Eingang.

## Platzhalter

| Wo | Was |
|---|---|
| `YOUR_AUDIO_INPUT`, `YOUR_SPEAKER` | Gerätenamen aus `router --list` |
| `com.example.phonespeakers` | eigene App-ID (`android/app/build.gradle.kts`, Kotlin-Pakete, JNI-Namen in `player.cpp`) |
| `app_name` | Name der App (`res/values/strings.xml`) |
| „Put your own effects here“ | Stelle für eigene Effekte in `mac/router.cpp` |

Release-Versionen sind mit dem Debug-Schlüssel signiert. Für eine Veröffentlichung einen eigenen eintragen.

## Wie es funktioniert

- **Pakete:** 128 Frames Stereo in 16 Bit, bei 44,1 kHz also alle 2,9 ms eines (`core/NetProtocol.h`). Jedes enthält das
  vorige noch einmal, ein einzelner Verlust ist deshalb nicht zu hören.
- **Uhren:** Das Handy fragt alle 50 ms die Zeit des Macs ab und nimmt den Austausch mit der kürzesten Laufzeit. Das hält
  nebenbei das WLAN wach, das sonst im Stromsparmodus über 100 ms verschlafen kann.
- **Verzögerung:** Jedes Handy meldet, wie viel Vorlauf es braucht, das langsamste bestimmt den Wert für alle
  (`core/Receiver.h`). Kurze Funkstörungen treiben ihn im Modus „Schnell“ nicht hoch.
- **Gangunterschiede:** Zwei Geräte laufen nie genau gleich schnell. `core/DriftSink.h` gleicht das durch unhörbar
  kleines Umrechnen aus, statt Samples wegzuwerfen.
- **Ton am Handy:** [Oboe](https://github.com/google/oboe) im exklusiven Modus, auf dem Pixel 9 etwa 6 ms.
- **Bluetooth, `--fast`:** Boxen mit Mikrofon haben eine zweite Verbindung für Anrufe. Bei einer Bose Mini II waren das
  74–86 ms statt rund 170 ms, dafür mono und dumpfer. macOS nutzt sie, solange das Mikrofon der Box offen ist.

`./build.sh test` prüft Klang, Kanäle und Gleichlauf mit zwei simulierten Handys in einem schlechten WLAN.

## Lizenz

MIT, siehe [LICENSE](LICENSE). Oboe steht unter Apache 2.0 und wird beim Bauen geladen.
