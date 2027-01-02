# PhoneSpeakers

Android-Handys und Macs als kabellose Lautsprecher für Linux, mit so wenig Verzögerung, dass man darüber Gitarre üben
kann, verschlüsselt und als ganz normales Ausgabegerät für alle Programme. Für den Mac als Sender ein kleines Routing-Beispiel, das denselben Eingang gleichzeitig auf Handys, Bluetooth-Boxen und Kabel-Ausgänge
verteilt. Gedacht als Bausteine für eigene Projekte, nicht als fertiges Produkt.

- **Schnell:** auf einem Pixel 9 im normalen WLAN 25–32 ms („Schnell“, mit gelegentlichem Knacken) oder 38–46 ms
  („Stabil“, fast ohne Lücken), vom Eingang bis zum Lautsprecher. Errechnet aus den Uhren beider Geräte.
- **Synchron:** Mehrere Handys spielen zusammen, jedes links, rechts oder stereo. Im simulierten WLAN lagen zwei
  Empfänger höchstens 0,3 ms auseinander.
- **Gesperrt weiterspielen:** Die App läuft mit ausgeschaltetem Bildschirm weiter.
- **Alte Handys:** gebaut für Android ab Version 6 (auf alten Geräten noch nicht getestet).

> **Vom Mac geht der Ton unverschlüsselt und ohne Anmeldung durchs lokale Netz.** Wer im selben WLAN ist, kann mithören.
> Nur im eigenen Netz benutzen. Von Linux geht er immer verschlüsselt und nur an gekoppelte Geräte.

## Linux

Gebraucht werden `g++`, PipeWire mit seinen Headern und `qrencode`.

```sh
./build.sh
linux/install.sh                 # nach ~/.local/bin, startet den Dienst
phone-speakers pair              # zeigt einen QR-Code
```

Die App öffnen, auf „Mit PC koppeln“ tippen, Code scannen. Solange ein Handy verbunden ist, gibt es in den
Toneinstellungen das Gerät **WLAN-Lautsprecher**. Es meldet seine Verzögerung, damit Videos zum Ton passen.

| Befehl | |
|---|---|
| `phone-speakers status` | wer verbunden ist, Verzögerung, verlorene Pakete |
| `phone-speakers watch` | dasselbe laufend als JSON, etwa für eine Statusleiste |
| `phone-speakers forget NAME` | ein Handy oder einen Mac aussperren |
| `systemctl --user enable phone-speakers` | bei jeder Anmeldung starten |

Eine Firewall muss UDP-Port 47800 aus dem eigenen Netz durchlassen, zum Beispiel
`sudo ufw allow proto udp from YOUR_NETWORK to any port 47800`.

### Der Mac als Lautsprecher

Ab macOS 13. Auf dem Mac bauen, die Xcode-Kommandozeilenwerkzeuge reichen:

```sh
APP_ID=YOUR_APP_ID mac/build-app.sh
cp -R build/Mac-Lautsprecher.app /Applications/
open /Applications/Mac-Lautsprecher.app
```

macOS fragt nach dem lokalen Netzwerk, das muss erlaubt sein. Dann am PC `phone-speakers pair --link` ausführen und den
Code in der App einfügen, oder mit SSH-Zugang gleich in die Zwischenablage des Macs legen:
`phone-speakers pair --link | ssh YOUR_MAC pbcopy`.

Die App sitzt in der Menüleiste und spielt über die Ausgabe, die in macOS gewählt ist. Mit den eingebauten Lautsprechern
eines MacBook Air waren es 41 ms („Schnell“), 50 ms („Stabil“) und 150 ms („Musik“), davon 21 ms für die Lautsprecher
selbst. Solange nichts spielt, darf der Mac schlafen. Noch nicht getestet: Bluetooth und Kopfhörer am Mac, und Mac und
Handy gleichzeitig.

### Verschlüsselung

[Noise IK](https://noiseprotocol.org) mit X25519, ChaCha20-Poly1305 und BLAKE2b (`core/SecureLink.h`), die Bausteine
kommen aus [Monocypher](https://monocypher.org). Beide Seiten weisen sich aus, jede Verbindung hat eigene Schlüssel, und
eine Aufnahme lässt sich auch später nicht entschlüsseln. Veränderte und wiederholte Pakete werden verworfen.
Der QR-Code enthält den öffentlichen Schlüssel des PCs und einen Einmal-Code: fünf Minuten gültig, nach dem Koppeln
wertlos. Die Umsetzung besteht die öffentlichen Testvektoren, wurde aber nicht von Dritten geprüft.

## Mac als Sender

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
| `YOUR_MAC`, `YOUR_APP_ID` | SSH-Name des Macs, eigene App-ID für `mac/build-app.sh` |
| `YOUR_NETWORK` | eigenes Heimnetz, zum Beispiel `192.168.1.0/24` |
| `com.example.phonespeakers` | eigene App-ID (`android/app/build.gradle.kts`, Kotlin-Pakete, JNI-Namen in `player.cpp`) |
| `app_name` | Name der App (`res/values/strings.xml`) |
| „Put your own effects here“ | Stelle für eigene Effekte in `mac/router.cpp` |

Release-Versionen sind mit dem Debug-Schlüssel signiert. Eigene App-ID und eigener Schlüssel gehen ohne Änderung am Code:
`./gradlew assembleRelease -PappId=… -PkeyFile=/pfad/name.jks` (Alias `phonespeakers`, Passwort daneben in `name.pass`).

## Wie es funktioniert

- **Pakete:** 128 Frames Stereo in 16 Bit, bei 44,1 kHz also alle 2,9 ms eines (`core/NetProtocol.h`). Jedes enthält das
  vorige noch einmal, ein einzelner Verlust ist deshalb nicht zu hören.
- **Uhren:** Das Handy fragt alle 50 ms die Zeit des Macs ab und nimmt den Austausch mit der kürzesten Laufzeit. Das hält
  nebenbei das WLAN wach, das sonst im Stromsparmodus über 100 ms verschlafen kann.
- **Verzögerung:** Jedes Handy meldet, wie viel Vorlauf es braucht, das langsamste bestimmt den Wert für alle
  (`core/Receiver.h`). Kurze Funkstörungen treiben ihn im Modus „Schnell“ nicht hoch.
- **Gangunterschiede:** Zwei Geräte laufen nie genau gleich schnell. `core/DriftSink.h` gleicht das durch unhörbar
  kleines Umrechnen aus, statt Samples wegzuwerfen.
- **Musik-Modus:** Hält immer 150 ms Abstand. Sucht die WLAN-Karte des Computers nach anderen Netzen, fehlt sie für kurze
  Zeit, gemessen wurden bis zu 70 ms. Zum Mitspielen ist der Abstand zu groß, dafür gibt es „Stabil“ und „Schnell“.
- **Pause (Linux):** Spielt nichts, wird nichts gesendet, und das Handy fragt die Uhr seltener ab. Nach zwei Stunden
  Stille beendet sich die App.
- **Ton am Handy:** [Oboe](https://github.com/google/oboe) im exklusiven Modus, auf dem Pixel 9 etwa 6 ms.
- **Bluetooth, `--fast`:** Boxen mit Mikrofon haben eine zweite Verbindung für Anrufe. Bei einer Bose Mini II waren das
  74–86 ms statt rund 170 ms, dafür mono und dumpfer. macOS nutzt sie, solange das Mikrofon der Box offen ist.

`./build.sh test` prüft Klang, Kanäle und Gleichlauf mit zwei simulierten Handys in einem schlechten WLAN, unter Linux
auch die Verschlüsselung und wer hereingelassen wird.

## Lizenz

MIT, siehe [LICENSE](LICENSE). Oboe und zxing stehen unter Apache 2.0 und werden beim Bauen geladen. Monocypher liegt in
`third_party/` bei (BSD-2-Clause oder CC0).
