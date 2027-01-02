// Das Fenster: Zustand, Schalter, Kopplung.

import ServiceManagement
import SwiftUI

extension Speaker {
    var title: String {
        switch link {
        case .off: "Ausgeschaltet"
        case .unpaired: "Noch kein PC gekoppelt"
        case .refused: "Nicht mehr gekoppelt"
        case .blocked: "Kein Zugriff aufs Netzwerk"
        case .searching: "Sucht den PC"
        case .silent: "Bereit"
        case .playing: "Spielt"
        }
    }

    var detail: String {
        switch link {
        case .off: "Der Ton bleibt am PC."
        case .unpaired: "Am PC „phone-speakers pair --link“ ausführen und den Code hier einfügen."
        case .refused: "\(pcName) kennt diesen Mac nicht mehr. Kopplung aufheben und neu koppeln."
        case .blocked: "macOS muss dieser App das lokale Netzwerk erlauben."
        case .searching: "\(pcName) ist gerade nicht erreichbar, oder phone-speakers läuft dort nicht."
        case .silent: "Verbunden mit \(pcName). Gerade spielt dort nichts."
        case .playing: "\(pcName) · \(delayMs) ms Verzögerung"
        }
    }

    var symbol: String { link == .playing ? "hifispeaker.fill" : "hifispeaker" }
    var connected: Bool { link == .playing || link == .silent }
}

struct ContentView: View {
    @ObservedObject var speaker: Speaker
    @State private var code = ""
    @State private var wrongCode = false
    @State private var autostart = SMAppService.mainApp.status == .enabled
    @State private var confirmUnpair = false

    var body: some View {
        VStack(spacing: 18) {
            VStack(spacing: 10) {
                Image(systemName: speaker.symbol)
                    .font(.system(size: 34))
                    .foregroundStyle(speaker.link == .playing ? Color.black : .secondary)
                    .frame(width: 84, height: 84)
                    .background(Circle().fill(speaker.link == .playing ? Color.box : Color.secondary.opacity(0.15)))
                    .accessibilityHidden(true)
                Text(speaker.title).font(.title2.bold())
                Text(speaker.detail).foregroundStyle(.secondary).monospacedDigit()
                    .multilineTextAlignment(.center).fixedSize(horizontal: false, vertical: true)
                if speaker.link == .blocked {
                    Button("Systemeinstellungen öffnen") {
                        NSWorkspace.shared.open(URL(
                            string: "x-apple.systempreferences:com.apple.preference.security?Privacy_LocalNetwork")!)
                    }
                }
            }
            if speaker.link == .unpaired { pairing } else { switches }
        }
        .padding(24)
        .frame(width: 360)
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            autostart = SMAppService.mainApp.status == .enabled
        }
    }

    private var pairing: some View {
        VStack(spacing: 10) {
            TextField("phonespeakers://pair?…", text: $code).textFieldStyle(.roundedBorder).onSubmit(pair)
            if wrongCode { Text("Das ist kein gültiger Code.").foregroundStyle(.red) }
            Button("Koppeln", action: pair).buttonStyle(.borderedProminent).disabled(code.isEmpty)
        }
    }

    private func pair() {
        wrongCode = !speaker.pair(code)
        if !wrongCode { code = "" }
    }

    private var switches: some View {
        VStack(spacing: 12) {
            row("Eingeschaltet", Binding(get: { speaker.settings.enabled }, set: speaker.setEnabled))
            row("Beim Anmelden starten", Binding(get: { autostart }, set: setAutostart))
            choice("Verzögerung", ["Schnell", "Stabil", "Musik"],
                   Binding(get: { speaker.settings.mode }, set: speaker.setMode))
            choice("Kanal", ["Links", "Stereo", "Rechts"],
                   Binding(get: { speaker.settings.side }, set: speaker.setSide))
            Button("Kopplung aufheben …") { confirmUnpair = true }
                .buttonStyle(.link)
                .confirmationDialog("Kopplung mit \(speaker.pcName) aufheben?", isPresented: $confirmUnpair) {
                    Button("Aufheben", role: .destructive) { speaker.unpair() }
                }
        }
    }

    private func row(_ title: String, _ value: Binding<Bool>) -> some View {
        Toggle(isOn: value) { Text(title).frame(maxWidth: .infinity, alignment: .leading) }.toggleStyle(.switch)
    }

    private func choice(_ title: String, _ names: [String], _ value: Binding<Int>) -> some View {
        HStack {
            Text(title)
            Spacer()
            Picker(title, selection: value) {
                ForEach(names.indices, id: \.self) { Text(names[$0]).tag($0) }
            }
            .pickerStyle(.segmented).labelsHidden().fixedSize()
        }
    }

    private func setAutostart(_ wanted: Bool) {
        do {
            if wanted { try SMAppService.mainApp.register() } else { try SMAppService.mainApp.unregister() }
        } catch {
            NSLog("Mac-Lautsprecher: Autostart nicht geändert: \(error)")
        }
        autostart = SMAppService.mainApp.status == .enabled
        // macOS verlangt nach früherem Ausschalten die Zustimmung in den Systemeinstellungen.
        if wanted, !autostart { SMAppService.openSystemSettingsLoginItems() }
    }
}

extension Color {
    static let box = Color(red: 1, green: 0xaa / 255, blue: 0x46 / 255)
}
