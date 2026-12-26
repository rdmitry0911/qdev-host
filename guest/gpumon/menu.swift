// uniq-vgpu-gpumon.app: the menu's rows and how they reach an NSMenu (main.swift composes them every refresh).
// SPDX-License-Identifier: GPL-2.0-or-later
//
// While AppKit tracks the open menu, its items keep their identity: a changed text is written into the existing item
// (NSMenuItem.title), and a change of the row structure waits for menuNeedsUpdate(_:), which AppKit calls before it
// shows the menu again. Replacing the items of a tracking menu (removeAllItems + addItem) made AppKit log
// "[com.apple.AppKit:Menu_Tracking] didChangeImage: rep returned item view with wrong item:" once per refresh on VM 104
// (macOS 26.7.3, R1 retry 2026-12-26, 30 rows while the menu was open).
import AppKit

enum MenuRow: Equatable {
    case header(String), note(String, Int), separator, quit

    /// The row without its text: two row lists with equal shapes map one to one onto the same items.
    var shape: String {
        switch self {
        case .header: return "h"
        case .note(_, let indent): return "n\(indent)"
        case .separator: return "s"
        case .quit: return "q"
        }
    }

    var text: String? {
        switch self {
        case .header(let s), .note(let s, _): return s
        case .separator, .quit: return nil
        }
    }
}

enum MenuApply: Equatable {
    case unchanged                  // the rows are the ones shown
    case rebuilt                    // closed menu: items replaced
    case updatedInPlace(Int)        // open menu, same shape: n item titles written, no item added or removed
    case deferred                   // open menu, other shape: nothing touched; menuNeedsUpdate composes anew next time
}

final class MenuRows {
    let menu: NSMenu
    let quitTitle: String
    private(set) var shown: [MenuRow] = []

    init(menu: NSMenu, quitTitle: String) { self.menu = menu; self.quitTitle = quitTitle }

    /// `tracking`: the menu is open (between menuWillOpen and menuDidClose).
    @discardableResult
    func apply(_ rows: [MenuRow], tracking: Bool) -> MenuApply {
        if rows == shown { return .unchanged }
        if !tracking {
            replace(rows)
            return .rebuilt
        }
        guard rows.map(\.shape) == shown.map(\.shape), menu.items.count == rows.count else { return .deferred }
        var n = 0
        for (i, (new, old)) in zip(rows, shown).enumerated() where new != old {
            if let s = new.text { menu.items[i].title = s; n += 1 }
        }
        shown = rows
        return .updatedInPlace(n)
    }

    private func replace(_ rows: [MenuRow]) {
        menu.removeAllItems()
        for r in rows {
            switch r {
            case .header(let s): menu.addItem(MenuRows.header(s))
            case .separator: menu.addItem(.separator())
            case .quit: menu.addItem(NSMenuItem(title: quitTitle, action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q"))
            case .note(let s, let indent):
                let i = NSMenuItem(title: s, action: nil, keyEquivalent: "")
                i.isEnabled = false
                i.indentationLevel = indent
                menu.addItem(i)
            }
        }
        shown = rows
    }

    static func header(_ s: String) -> NSMenuItem {
        if #available(macOS 14.0, *) { return NSMenuItem.sectionHeader(title: s) }
        let i = NSMenuItem(title: s, action: nil, keyEquivalent: "")
        i.isEnabled = false
        return i
    }
}
