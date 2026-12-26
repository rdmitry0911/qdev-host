// Native test of menu.swift (MenuRows) on real AppKit NSMenu / NSMenuItem objects; no window server needed (no menu
// is shown). Built and run by `make test` on the macOS build guest:
//   swiftc -swift-version 5 ../menu.swift main.swift -framework AppKit -o menu-test && ./menu-test   (top-level code: the file must be main.swift)
// Contract GPUMON-MENU-01 (R1 retry 2026-12-26, VM 104 macOS 26.7.3): while the menu tracks (open), no item is added,
// removed or replaced: the existing NSMenuItem objects keep their identity and only changed texts are written; a change
// of the row structure is not applied while open; a closed menu takes any new rows.
// SPDX-License-Identifier: GPL-2.0-or-later
import AppKit

var failures = 0
func check(_ ok: Bool, _ what: String, line: Int = #line) {
    print("\(ok ? "PASS" : "FAIL") \(what)" + (ok ? "" : " (line \(line))"))
    if !ok { failures += 1 }
}
func ids(_ m: NSMenu) -> [ObjectIdentifier] { m.items.map { ObjectIdentifier($0) } }
func titles(_ m: NSMenu) -> [String] { m.items.map { $0.isSeparatorItem ? "---" : $0.title } }

func rows(load: String = "Load: 17%", ago: Int = 0, problem: String? = nil, display: Bool = true) -> [MenuRow] {
    var r: [MenuRow] = []
    if let p = problem { r.append(.note(p, 0)) }
    r += [.header("NVIDIA GeForce RTX 3080"), .note(load, 1), .note("VRAM: 2.8 GB / 10 GB", 1), .separator,
          .header("This guest (VM 104 macos)"), .note("Load: 14%", 1)]
    if display { r.append(.note("Display pvg0 2560x1440: 28 fps", 1)) }
    r += [.separator, .note("Host Vilnius, updated \(ago) s ago", 0), .separator, .quit]
    return r
}

let menu = NSMenu()
menu.autoenablesItems = false
let v = MenuRows(menu: menu, quitTitle: "Quit")

// 1 closed menu: the first rows build the items
check(v.apply(rows(), tracking: false) == .rebuilt, "closed: first rows -> rebuilt")
check(titles(menu) == ["NVIDIA GeForce RTX 3080", "Load: 17%", "VRAM: 2.8 GB / 10 GB", "---", "This guest (VM 104 macos)",
                       "Load: 14%", "Display pvg0 2560x1440: 28 fps", "---", "Host Vilnius, updated 0 s ago", "---", "Quit"],
      "closed: item titles in row order")
check(menu.items[1].indentationLevel == 1 && !menu.items[1].isEnabled, "note rows: indented, disabled")
let quit = menu.items.last!
check(quit.action == #selector(NSApplication.terminate(_:)) && quit.keyEquivalent == "q", "quit row: terminate, cmd-q")
if #available(macOS 14.0, *) { check(menu.items[0].isSectionHeader, "header row: section header (macOS 14+)") }

// 2 open menu, same rows: nothing written
let before = ids(menu)
check(v.apply(rows(), tracking: true) == .unchanged, "open: same rows -> unchanged")
check(ids(menu) == before, "open: same rows keep every item")

// 3 open menu, changed texts (the 1 s refresh): titles written into the same items, none added or removed
check(v.apply(rows(load: "Load: 23%", ago: 1), tracking: true) == .updatedInPlace(2), "open: 2 changed texts -> updatedInPlace(2)")
check(ids(menu) == before, "open: refresh keeps every NSMenuItem identity")
check(menu.items[1].title == "Load: 23%" && menu.items[8].title == "Host Vilnius, updated 1 s ago", "open: new texts shown")
check(menu.items.count == 11, "open: item count unchanged")
if #available(macOS 14.0, *) {
    check(v.apply(rows(load: "Load: 23%", ago: 2).map { $0 == .header("NVIDIA GeForce RTX 3080") ? .header("RTX 3080") : $0 },
                  tracking: true) == .updatedInPlace(2), "open: header text change -> in place")
    check(menu.items[0].isSectionHeader && menu.items[0].title == "RTX 3080" && ids(menu) == before,
          "open: header stays a section header, same item")
}

// 4 open menu, structure change (a problem row appears, a display goes): not applied while open
let shownBefore = titles(menu)
check(v.apply(rows(ago: 3, problem: "The host does not answer"), tracking: true) == .deferred, "open: new row -> deferred")
check(ids(menu) == before && titles(menu) == shownBefore, "open: deferred leaves items and texts untouched")
check(v.apply(rows(ago: 3, display: false), tracking: true) == .deferred, "open: fewer rows -> deferred")
check(ids(menu) == before, "open: fewer rows leave every item")
// an equal-length change of shape (indent differs) is a structure change too
var shifted = rows(ago: 3); shifted[1] = .note("Load: 17%", 2)
check(v.apply(shifted, tracking: true) == .deferred, "open: changed indent -> deferred")

// 5 closed again (menuNeedsUpdate before the next open): the new structure is applied
check(v.apply(rows(ago: 4, problem: "The host does not answer"), tracking: false) == .rebuilt, "closed: new structure -> rebuilt")
check(menu.items.count == 12 && menu.items[0].title == "The host does not answer", "closed: problem row first")
check(v.shown == rows(ago: 4, problem: "The host does not answer"), "shown rows follow the menu")

print(failures == 0 ? "PASS GPUMON-MENU-01 menu_test" : "FAIL GPUMON-MENU-01 menu_test: \(failures) failure(s)")
exit(failures == 0 ? 0 : 1)
