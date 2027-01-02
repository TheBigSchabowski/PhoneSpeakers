// Der Zustand der App. Ton und Netz stecken in Engine.cpp.

import Combine
import Foundation

final class Speaker: ObservableObject {
    enum Link { case off, unpaired, refused, blocked, searching, silent, playing }

    @Published private(set) var link = Link.off
    @Published private(set) var delayMs = 0
    @Published private(set) var settings = Settings.load()

    private var timer: Timer?
    private var activity: (token: NSObjectProtocol, awake: Bool)?

    init() {
        settings.save()
        restart()
        let timer = Timer(timeInterval: 0.5, repeats: true) { [weak self] _ in self?.look() }
        timer.tolerance = 0.1
        RunLoop.main.add(timer, forMode: .common)  // auch bei offenem Menü
        self.timer = timer
    }

    var pcName: String { settings.pc?.name ?? "PC" }

    func setEnabled(_ on: Bool) { change { $0.enabled = on }; restart() }
    func setSide(_ side: Int) { change { $0.side = side }; engineSetSide(Int32(side)) }
    func setMode(_ mode: Int) { change { $0.mode = mode }; engineSetMode(Int32(mode)) }

    func pair(_ link: String) -> Bool {
        guard let pc = Pc(link: link) else { return false }
        change { $0.pc = pc; $0.enabled = true }
        restart()
        return true
    }

    func unpair() { change { $0.pc = nil }; restart() }

    /// Meldet sich beim PC ab, damit der Ton dort gleich weiterspielt.
    func quit() { engineStop() }

    private func change(_ edit: (inout Settings) -> Void) {
        edit(&settings)
        settings.save()
    }

    private func restart() {
        engineStop()
        engineSetSide(Int32(settings.side))
        engineSetMode(Int32(settings.mode))
        if settings.enabled, let pc = settings.pc {
            let name = Host.current().localizedName ?? "Mac"
            pc.key.withBytes { key in
                settings.secret.withBytes { secret in
                    if let token = pc.token {
                        token.withBytes { engineStart(settings.id, name, pc.hosts, pc.port, key, secret, $0) }
                    } else {
                        engineStart(settings.id, name, pc.hosts, pc.port, key, secret, nil)
                    }
                }
            }
        }
        look()
    }

    private func look() {
        let state = engineState()
        let now: Link = settings.pc == nil ? .unpaired
            : !settings.enabled ? .off
            : state.playing ? .playing
            : state.connected ? .silent
            : state.refused ? .refused
            : state.blocked ? .blocked
            : .searching
        if state.connected, settings.pc?.token != nil { change { $0.pc?.token = nil } }
        if now != link {
            link = now
            NSLog("Mac-Lautsprecher: \(title)")
        }
        let delay = Int(state.delayMs.rounded())
        if delay != delayMs { delayMs = delay }
        stayAwake(now == .off || now == .unpaired ? nil : now == .playing)
    }

    /// Ohne das bremst macOS eine App ohne Fenster aus. Der Mac selbst darf schlafen, solange nichts spielt.
    private func stayAwake(_ wanted: Bool?) {
        guard wanted != activity?.awake else { return }
        if let activity { ProcessInfo.processInfo.endActivity(activity.token) }
        activity = wanted.map { awake in
            let options: ProcessInfo.ActivityOptions =
                awake ? [.userInitiated, .latencyCritical] : .userInitiatedAllowingIdleSystemSleep
            return (ProcessInfo.processInfo.beginActivity(options: options, reason: "Lautsprecher für den PC"), awake)
        }
    }
}

private extension Data {
    func withBytes(_ body: (UnsafePointer<UInt8>) -> Void) {
        withUnsafeBytes { body($0.bindMemory(to: UInt8.self).baseAddress!) }
    }
}
