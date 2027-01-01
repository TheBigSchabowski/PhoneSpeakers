// Mac-Lautsprecher: Der Mac als verschlüsselter WLAN-Lautsprecher für den Linux-PC.

import AppKit
import Combine
import SwiftUI

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private let speaker = Speaker()
    private let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
    private var window: NSWindow?
    private var changes: AnyCancellable?

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.mainMenu = mainMenu()
        let menu = NSMenu()
        menu.delegate = self
        item.menu = menu
        changes = speaker.objectWillChange.receive(on: DispatchQueue.main).sink { [weak self] in self?.showState() }
        showState()
        // Beim Anmelden still in die Menüleiste, sonst mit Fenster.
        let event = NSAppleEventManager.shared().currentAppleEvent
        let atLogin = event?.paramDescriptor(forKeyword: keyAEPropData)?.enumCodeValue == keyAELaunchedAsLogInItem
        if !atLogin { showWindow() }
    }

    func applicationShouldHandleReopen(_ app: NSApplication, hasVisibleWindows: Bool) -> Bool {
        showWindow()
        return false
    }

    func applicationWillTerminate(_ notification: Notification) { speaker.quit() }

    private func showState() {
        item.button?.image = NSImage(systemSymbolName: speaker.symbol, accessibilityDescription: "Mac-Lautsprecher")
        item.button?.appearsDisabled = !speaker.connected
        item.button?.toolTip = "Mac-Lautsprecher: \(speaker.title)"
    }

    @objc private func showWindow() {
        if window == nil {
            let content = NSHostingController(rootView: ContentView(speaker: speaker))
            // Das Fenster wächst und schrumpft mit dem Inhalt.
            content.sizingOptions = .preferredContentSize
            let window = NSWindow(contentViewController: content)
            window.title = "Mac-Lautsprecher"
            window.styleMask = [.titled, .closable]
            window.isReleasedWhenClosed = false
            window.center()
            self.window = window
        }
        NSApp.activate(ignoringOtherApps: true)
        window?.makeKeyAndOrderFront(nil)
    }

    // MARK: Menüs

    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        menu.addItem(withTitle: speaker.title, action: nil, keyEquivalent: "")
        menu.addItem(.separator())
        if speaker.link != .unpaired {
            let entry = menu.addItem(withTitle: "Eingeschaltet", action: #selector(toggleEnabled), keyEquivalent: "")
            entry.target = self
            entry.state = speaker.settings.enabled ? .on : .off
        }
        menu.addItem(withTitle: "Fenster öffnen", action: #selector(showWindow), keyEquivalent: "").target = self
        menu.addItem(withTitle: "Beenden", action: #selector(NSApplication.terminate), keyEquivalent: "q")
    }

    @objc private func toggleEnabled() { speaker.setEnabled(!speaker.settings.enabled) }

    /// Unsichtbar, weil die App nur in der Menüleiste lebt. Ohne sie ginge aber Cmd+V im Fenster nicht.
    private func mainMenu() -> NSMenu {
        let main = NSMenu()
        let app = NSMenu(), edit = NSMenu(title: "Bearbeiten")
        app.addItem(withTitle: "Fenster schließen", action: #selector(NSWindow.performClose), keyEquivalent: "w")
        app.addItem(withTitle: "Beenden", action: #selector(NSApplication.terminate), keyEquivalent: "q")
        edit.addItem(withTitle: "Ausschneiden", action: #selector(NSText.cut), keyEquivalent: "x")
        edit.addItem(withTitle: "Kopieren", action: #selector(NSText.copy), keyEquivalent: "c")
        edit.addItem(withTitle: "Einfügen", action: #selector(NSText.paste), keyEquivalent: "v")
        edit.addItem(withTitle: "Alles auswählen", action: #selector(NSText.selectAll), keyEquivalent: "a")
        for menu in [app, edit] {
            let entry = NSMenuItem()
            entry.submenu = menu
            main.addItem(entry)
        }
        return main
    }
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.accessory)
app.run()
