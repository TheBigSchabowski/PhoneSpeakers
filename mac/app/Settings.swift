// Was zwischen zwei Starts erhalten bleibt.

import Foundation

/// Der gekoppelte PC. Echt ist er, wenn er den geheimen Teil zu `key` hat; Adressen sind nur Hinweise.
struct Pc: Codable, Equatable {
    var name: String
    var key: Data
    var port: UInt16
    var hosts: String
    /// Einmal-Code, bis die Kopplung geklappt hat.
    var token: Data?

    /// Der Code vom PC: `phonespeakers://pair?v=2&k=…&t=…&p=…&h=…&n=…`
    init?(link: String) {
        guard let parts = URLComponents(string: link.trimmingCharacters(in: .whitespacesAndNewlines)),
              parts.scheme == "phonespeakers", parts.host == "pair" else { return nil }
        func value(_ name: String) -> String? { parts.queryItems?.first { $0.name == name }?.value }
        guard value("v") == "2",
              let key = Self.decode(value("k"), count: 32),
              let token = Self.decode(value("t"), count: 16),
              let port = value("p").flatMap(UInt16.init), port > 0 else { return nil }
        let name = value("n") ?? ""
        self.name = name.isEmpty ? "PC" : String(name.prefix(40))
        self.key = key
        self.token = token
        self.port = port
        hosts = value("h") ?? ""
    }

    /// base64url ohne Auffüllung
    private static func decode(_ text: String?, count: Int) -> Data? {
        guard var text = text?.replacingOccurrences(of: "-", with: "+").replacingOccurrences(of: "_", with: "/")
        else { return nil }
        text += String(repeating: "=", count: (4 - text.count % 4) % 4)
        return Data(base64Encoded: text).flatMap { $0.count == count ? $0 : nil }
    }
}

struct Settings: Codable {
    var id = UInt32.random(in: 1...UInt32.max)
    /// Der geheime Schlüssel dieses Macs. Verlässt ihn nie.
    var secret = Settings.newSecret()
    var enabled = true
    var side = 1
    var mode = 2
    var pc: Pc?

    private static func newSecret() -> Data {
        var secret = Data(count: 32)
        secret.withUnsafeMutableBytes { engineNewSecret($0.bindMemory(to: UInt8.self).baseAddress) }
        return secret
    }

    private static var file: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("PhoneSpeakers/config.json")
    }

    static func load() -> Settings {
        guard let data = try? Data(contentsOf: file),
              let settings = try? JSONDecoder().decode(Settings.self, from: data),
              settings.secret.count == 32 else { return Settings() }
        return settings
    }

    /// Nur für den eigenen Benutzer lesbar, denn darin steht der geheime Schlüssel.
    func save() {
        let file = Self.file
        let folder = file.deletingLastPathComponent()
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        do {
            try FileManager.default.createDirectory(
                at: folder, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
            try encoder.encode(self).write(to: file, options: .atomic)
            try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: file.path)
        } catch {
            NSLog("Mac-Lautsprecher: Einstellungen nicht gespeichert: \(error)")
        }
    }
}
