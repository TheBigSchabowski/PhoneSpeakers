plugins {
    id("com.android.application")
}

kotlin {
    jvmToolchain(21)
}

// Eigene App-ID und eigener Schlüssel, ohne sie ins Repo zu schreiben:
//   ./gradlew assembleRelease -PappId=… -PkeyFile=/pfad/name.jks   (Passwort daneben in name.pass)
val keyFile = providers.gradleProperty("keyFile").orNull?.let(::File)

android {
    namespace = "com.example.phonespeakers"
    compileSdk = 36
    ndkVersion = "28.2.13676358"

    defaultConfig {
        applicationId = providers.gradleProperty("appId").getOrElse("com.example.phonespeakers")
        // 23 = Android 6: auch alte Handys sollen noch als Lautsprecher taugen.
        minSdk = 23
        targetSdk = 36
        versionCode = 2
        versionName = "0.2.0"
        ndk {
            abiFilters += listOf("arm64-v8a", "armeabi-v7a", "x86_64")
        }
        externalNativeBuild {
            cmake {
                arguments += "-DANDROID_STL=c++_shared"
            }
        }
    }

    buildFeatures {
        prefab = true
    }

    signingConfigs {
        if (keyFile != null) {
            create("own") {
                val pass = File(keyFile.path.removeSuffix(".jks") + ".pass").readText().trim()
                storeFile = keyFile
                storePassword = pass
                keyAlias = "phonespeakers"
                keyPassword = pass
            }
        }
    }

    buildTypes {
        // Auch die Testversion mit schnellem Code: der Ton läuft im Takt von 2 ms.
        release {
            signingConfig = signingConfigs.getByName(if (keyFile != null) "own" else "debug")
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
}

dependencies {
    implementation("com.google.oboe:oboe:1.11.2")
    implementation("com.journeyapps:zxing-android-embedded:4.3.0")
    // Neuere Fassungen von zxing laufen erst ab Android 7.
    implementation("com.google.zxing:core") { version { strictly("3.3.0") } }
}
