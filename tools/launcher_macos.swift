// SPDX-License-Identifier: GPL-3.0-or-later
// macOS launcher: pick the installed version to play, resolution, anti-aliasing,
// volume, widescreen and the
// DOAXBV swimsuit switch (with the DOAXBV disc it builds swimsuits from),
// remember them in private/launcher.json, then exit 0 so launcher.sh starts
// the game. Mirrors tools/launcher.cs without SMAA (D3D11 only); its Game
// page builds the game from the player's disc. The layout is the DOA2U launcher's:
// a top bar, a rail of pages at the left, the chosen page's settings, and a footer
// with their information, over tools/launcher-background.jpg.
// Keyboard, mouse and GameController pads all work. Exits 1 if the window is closed.
import AppKit
import GameController

let root = URL(fileURLWithPath: CommandLine.arguments.count > 1
    ? CommandLine.arguments[1] : FileManager.default.currentDirectoryPath)
let settingsURL = root.appendingPathComponent("private/launcher.json")

let heights = [480, 720, 1080, 1440, 2160]
let samples = [1, 2, 4, 8]
let screens = ["4:3", "16:9", "16:10", "Ultrawide"]
let frameRates = [60, 120, 180, 240]
let volumes = [0, 25, 50, 75, 100]
// The swimsuit switch builds DOAXBV swimsuits from the player's own DOAXBV
// disc: an .iso image or the extracted folder, remembered in
// private/doaxbv-path.txt.
let doaxbvPathURL = root.appendingPathComponent("private/doaxbv-path.txt")
var doaxbvPath: String = (try? String(contentsOf: doaxbvPathURL, encoding: .utf8))?
    .components(separatedBy: .newlines).first?.trimmingCharacters(in: .whitespaces) ?? ""

// The Game page builds from the player's own DOA3 disc: an .iso image or the
// extracted folder, remembered in private/game-source.txt.
let gameSourceURL = root.appendingPathComponent("private/game-source.txt")
var gameSource: String = (try? String(contentsOf: gameSourceURL, encoding: .utf8))?
    .components(separatedBy: .newlines).first?.trimmingCharacters(in: .whitespaces) ?? ""
let buildLogURL = root.appendingPathComponent("private/build.log")

// A version the build installed: each has its own runner folder, play folder
// (with the saves) and XBE name.
struct Install {
    let name: String, playDisc: String, xbe: String, buildDir: String
    var runner: URL { root.appendingPathComponent("\(buildDir)/recomp_program_runner") }
}

// The versions built here, most recently built last, that still have a runner and a
// play folder, from private/build.json's installed list. A record older than that
// list is the one version its top-level keys describe, in build/recomp-program.
func installedVersions() -> [Install] {
    let record = (try? Data(contentsOf: root.appendingPathComponent("private/build.json")))
        .flatMap { try? JSONSerialization.jsonObject(with: $0) as? [String: Any] } ?? [:]
    let entries = (record["installed"] as? [[String: Any]]) ?? [record]
    return entries.compactMap { entry in
        let install = Install(name: entry["version"] as? String ?? "USA 3.0",
                              playDisc: entry["play_disc"] as? String ?? "play-disc",
                              xbe: entry["xbe"] as? String ?? "default.xbe",
                              buildDir: entry["build_dir"] as? String ?? "build/recomp-program")
        return FileManager.default.isExecutableFile(atPath: install.runner.path)
            && FileManager.default.fileExists(
                atPath: root.appendingPathComponent("private/\(install.playDisc)").path) ? install : nil
    }
}

// A disc an earlier build extracted (private/imported-disc*/receipt.json) needs no source.
func isExtracted() -> Bool {
    ["imported-disc", "imported-disc-jp", "imported-disc-eur", "imported-disc-pp"].contains {
        FileManager.default.fileExists(atPath: root.appendingPathComponent("private/\($0)/receipt.json").path)
    }
}

var settings: [String: Any] = [:]
if let data = try? Data(contentsOf: settingsURL),
   let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
    settings = json
}
// Writes the rows changed since the launcher opened. The game's own PC Settings page saves this file
// too, so the other rows, and keys without one here, such as game_source, stay as they are.
func saveSettings(_ chosen: [String: Any], opened: [String: Any]) throws {
    var saved = settings
    if let data = try? Data(contentsOf: settingsURL),
       let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
        saved = json
    }
    for (key, value) in chosen where saved[key] == nil || "\(value)" != opened[key].map({ "\($0)" }) {
        saved[key] = value
    }
    try FileManager.default.createDirectory(
        at: settingsURL.deletingLastPathComponent(), withIntermediateDirectories: true)
    try JSONSerialization.data(withJSONObject: saved, options: [.prettyPrinted, .sortedKeys]).write(to: settingsURL)
}
func intSetting(_ key: String, _ fallback: Int) -> Int {
    (settings[key] as? NSNumber)?.intValue ?? fallback
}
func boolSetting(_ key: String, _ fallback: Bool = false) -> Bool {
    (settings[key] as? NSNumber)?.boolValue ?? fallback
}
// "4:3", "16:9", "16:10" or an ultrawide "W:H"; settings saved before 16:10
// hold a widescreen flag.
func screenSetting() -> String {
    settings["screen"] as? String ?? (boolSetting("widescreen") ? "16:9" : "4:3")
}
// The main screen's own shape when it is wider than 16:9, else 21:9 (2560x1080).
func ultrawideShape() -> String {
    guard let screen = NSScreen.screens.first else { return "64:27" }
    let w = Int(screen.frame.width * screen.backingScaleFactor)
    let h = Int(screen.frame.height * screen.backingScaleFactor)
    return w * 9 > h * 16 ? "\(min(w, h * 4)):\(h)" : "64:27" // the runtime takes up to 4:1
}
let screenHeight: Int = {
    guard let screen = NSScreen.screens.first ?? NSScreen.main else { return 1080 }
    return Int(screen.frame.height * screen.backingScaleFactor)
}()

func wrapIndex(_ value: Int, _ count: Int) -> Int {
    guard count > 0 else { return 0 }
    return ((value % count) + count) % count
}

func rgb(_ r: Int, _ g: Int, _ b: Int, _ a: Int = 255) -> NSColor {
    NSColor(srgbRed: CGFloat(r) / 255, green: CGFloat(g) / 255, blue: CGFloat(b) / 255, alpha: CGFloat(a) / 255)
}
func font(_ name: String, _ size: CGFloat) -> NSFont { NSFont(name: name, size: size) ?? .boldSystemFont(ofSize: size) }

// A setting with its choices, or an action row when action != nil: its one name is the button's text.
// defaultIndex is the choice used when private/launcher.json has no such key, for Reset Defaults.
final class Row {
    let label: String
    var info: String
    var names: [String]
    var index: Int
    let defaultIndex: Int
    var section: String?
    var isToggle: Bool
    var action: (() -> Void)?
    init(_ label: String, _ info: String, _ names: [String], _ index: Int, defaultIndex: Int = 0,
         isToggle: Bool = false, section: String? = nil) {
        self.label = label; self.info = info; self.names = names
        self.index = max(0, index); self.defaultIndex = max(0, defaultIndex)
        self.isToggle = isToggle; self.section = section
    }
}

struct Page { let name: String; var info: String; let rows: [Row]; let hasDefaults: Bool }

// tools/update.py's exit codes; the last line it prints is the message to show.
enum UpdateResult: Int32 { case current = 0, failed = 1, available = 2, installed = 3 }

// Runs tools/update.py (check or install) off the main thread. done gets its result and its last stdout line,
// or its last stderr line if it crashed.
func runUpdate(_ command: String, done: @escaping (UpdateResult, String) -> Void) {
    let process = Process()
    let output = Pipe(), errors = Pipe()
    // The interpreter run_game.sh and build_game.sh prefer, else python3 on PATH.
    let script = root.appendingPathComponent("tools/update.py").path
    let venv = root.appendingPathComponent("private/venv/bin/python3").path
    if FileManager.default.isExecutableFile(atPath: venv) {
        process.executableURL = URL(fileURLWithPath: venv)
        process.arguments = [script, command]
    } else {
        process.executableURL = URL(fileURLWithPath: "/usr/bin/env")
        process.arguments = ["python3", script, command]
    }
    process.standardOutput = output
    process.standardError = errors
    func lastLine(_ pipe: Pipe) -> String? {
        String(data: pipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8)?
            .split(whereSeparator: \.isNewline).last.map { $0.trimmingCharacters(in: .whitespaces) }
    }
    process.terminationHandler = { finished in
        let status = finished.terminationStatus
        let message = lastLine(output) ?? lastLine(errors) ?? "update.py exited with \(status)"
        // After a signal, terminationStatus is the signal number, not an exit code.
        let result = finished.terminationReason == .exit ? UpdateResult(rawValue: status) ?? .failed : .failed
        DispatchQueue.main.async { done(result, message) }
    }
    do { try process.run() } catch { DispatchQueue.main.async { done(.failed, "Cannot run python3: \(error.localizedDescription)") } }
}

final class LauncherView: NSView {
    static let w: CGFloat = 960, h: CGFloat = 540, topH: CGFloat = 38, railW: CGFloat = 208
    static let contentX: CGFloat = railW + 28, contentRight: CGFloat = w - 28, contentW: CGFloat = contentRight - contentX
    static let headerY: CGFloat = topH + 14, listTopY: CGFloat = topH + 62
    // Short enough that the five Game rows fit below it without a scrollbar.
    static let gameHeroH: CGFloat = 184, gameListTopY: CGFloat = topH + 14 + gameHeroH + 16
    static let footerY: CGFloat = h - 52, footerH: CGFloat = 52
    static let taskBarH: CGFloat = 30, taskBarY: CGFloat = footerY - taskBarH - 8
    static let rowH: CGFloat = 32, rowGap: CGFloat = 2, gameRowH: CGFloat = 42, sectionH: CGFloat = 22, sectionGap: CGFloat = 8
    static let gamePage = 0, updatePage = 4
    // The Game page's rows: Start Game, Version, DOA3 Disc, Movies, Build.
    static let discRow = 2, buildRow = 4
    static let discordUrl = "https://discord.gg/dUdgUF4A"

    static let defaultHeightIdx = heights.lastIndex(where: { $0 <= screenHeight }) ?? 0
    static let displayModes = ["auto", "windowed", "borderless", "fullscreen"]

    let resolution = Row("Resolution", "Sets the render resolution. 480p opens in a window",
                         heights.map { "\($0)p" }, heights.lastIndex(where: { $0 <= intSetting("height", screenHeight) }) ?? 0,
                         defaultIndex: LauncherView.defaultHeightIdx, section: "Display")
    let displayMode = Row("Display Mode",
                          "A window, borderless, or exclusive fullscreen. Auto keeps the window's own rule",
                          ["Auto", "Windowed", "Borderless", "Fullscreen"],
                          LauncherView.displayModes.firstIndex(of: settings["display_mode"] as? String ?? "auto") ?? 0)
    let frameRate = Row("Frame Rate", "Interpolates display frames past 60 Hz while game logic stays at 60 Hz",
                        frameRates.map { "\($0) fps" },
                        frameRates.firstIndex(of: intSetting("fps", 60)) ?? 0)
    let vrr = Row("Variable Refresh", "For G-SYNC and FreeSync displays",
                  ["Off", "On"], boolSetting("vrr") ? 1 : 0, isToggle: true)
    let screen = Row("Screen", "Wider 3D view. The HUD row shapes the HUD and menus", screens,
                     screens.firstIndex(of: screenSetting()) ?? 3)
    let hud = Row("HUD", "On a wide screen, the HUD and menus keep 4:3 or stretch as on the Xbox",
                  ["4:3", "Stretched"], boolSetting("stretch_hud") ? 1 : 0)
    let msaa = Row("MSAA", "Smooths polygon edges with multisampling", samples.map { $0 == 1 ? "Off" : "\($0)x" },
                   samples.firstIndex(of: intSetting("msaa", 1)) ?? 0, section: "Image Quality")
    let water = Row("Water", "The beach, the forest stream and wet floors. Original is the Xbox look",
                    ["Original", "Enhanced"], boolSetting("enhanced_water", true) ? 1 : 0, defaultIndex: 1)
    let volume = Row("Volume", "Sets the master volume", volumes.map { "\($0)%" },
                     volumes.firstIndex(of: intSetting("volume", 100)) ?? volumes.count - 1,
                     defaultIndex: volumes.count - 1, section: "Sound")
    let freeCamera = Row("Free Camera", "F1, \u{60} or a right-stick click flies the camera; P freezes the game",
                         ["Off", "On"], boolSetting("free_camera") ? 1 : 0, isToggle: true, section: "Camera")
    let swimsuits = Row("Swimsuits", "In a fight, click L3: LB / LT P1, RB / RT P2, X / B favorite",
                        ["Off", "On"], boolSetting("swimsuits", true) ? 1 : 0, defaultIndex: 1, isToggle: true, section: "Costumes")
    let startFavorite = Row("Start In Favorite", "Each fighter starts in her first favorite (L3 + X / B)",
                            ["Off", "On"], boolSetting("swimsuit_start_favorite") ? 1 : 0, isToggle: true)
    let disc = Row("DOAXBV Disc", "", ["Choose Disc"], 0)
    let chooseGame = Row("DOA3 Disc", "", ["Choose Disc"], 0)
    let movies = Row("Movies", "Off saves 3.4 GB; the game then skips every movie", ["Off", "On"],
                     boolSetting("movies", true) ? 1 : 0, defaultIndex: 1, isToggle: true)
    let playRow = Row("Start Game", "Saves these settings and starts the game", ["Launch"], 0)
    let versionRow = Row("Version", "The version Start Game plays; each keeps its own saves", ["None"], 0)
    let buildRow = Row("Build", "Builds the game from your disc; takes 10-20 minutes", ["Build"], 0)
    let updateRow = Row("Update", "Choose Check to look for a newer release", ["Check"], 0, section: "Release Updates")
    let checkAtStart = Row("Check At Start", "Looks for a newer release when the launcher opens", ["Off", "On"],
                           boolSetting("check_updates", true) ? 1 : 0, defaultIndex: 1, isToggle: true)
    lazy var pages: [Page] = [
        Page(name: "Game", info: "Starts the game, or builds it from your own DOA3 disc",
             rows: [playRow, versionRow, chooseGame, movies, buildRow], hasDefaults: false),
        Page(name: "Video", info: "Sets resolution, display mode, frame rate, anti-aliasing and screen shape",
             rows: [resolution, displayMode, frameRate, vrr, screen, hud, msaa, water], hasDefaults: true),
        Page(name: "Audio", info: "Sets the master volume", rows: [volume], hasDefaults: true),
        Page(name: "Gameplay", info: "In game, F4 (pad: hold Back, press Start) opens PC Settings",
             rows: [freeCamera, swimsuits, startFavorite, disc], hasDefaults: true),
        Page(name: "Updates", info: "Checks GitHub for a newer release and installs it",
             rows: [updateRow, checkAtStart], hasDefaults: true),
    ]
    // Focus is on the page rail, or (inPage) on the current page's row. It opens on Start Game, or
    // DOA3 Disc before a build.
    // Not "menu": NSView inherits menu: NSMenu? from NSResponder.
    var tab = LauncherView.gamePage, row = installedVersions().isEmpty ? LauncherView.discRow : 0, inPage = true
    var scrollPx: CGFloat = 0, maxScrollPx: CGFloat = 0
    var hoverTab = -1, hoverRow = -1, hoverSeg = -1
    var hoverCancel = false, hoverPlay = false, hoverReset = false, hoverDiscord = false
    var usingHandCursor = false
    // Reset Defaults restores a page on its second press within 4 seconds.
    var resetArmedPage = -1
    var resetArmedUntil = Date.distantPast
    // A line that replaces the information text until the next input: a refused action or a result.
    var notice: String?
    // The build's line in the strip above the footer.
    var taskProgress: String?
    var cancelRect: NSRect = .zero
    var playRect: NSRect = .zero
    var resetRect: NSRect = .zero
    var discordRect: NSRect = .zero
    var rowRects: [NSRect] = []
    var segRects: [[NSRect]] = []
    var tabs: [NSRect] = []
    // Whether a check found a newer release, and what update.py is doing.
    // Play and quit wait for an install, which replaces the tools.
    enum UpdateWork { case idle, checking, installing }
    var pending = false
    var work = UpdateWork.idle
    // The installed versions, most recently built last, which the Version row lists.
    var installs = installedVersions()
    // The build runs build_game.sh with its output in private/build.log. Cancel and quit
    // need a second request within 4 seconds to stop it.
    var buildProcess: Process?
    var buildTimer: Timer?
    var buildStart = Date()
    var stopDeadline = Date.distantPast
    var onPlay: () -> Void = {}

    // Native GameController polling (active only while the app is focused).
    var padTimer: Timer?
    var padHeld: UInt32 = 0
    var padDirX = 0, padDirY = 0
    var padRepeat = Date.distantFuture
    var gamepadMode = false
    var playstationPad = false

    let background = NSImage(contentsOf: root.appendingPathComponent("tools/launcher-background.jpg"))

    let titleFont = NSFont.systemFont(ofSize: 20, weight: .bold)
    let sectionFont = NSFont.systemFont(ofSize: 11.5, weight: .semibold)
    let navFont = NSFont.systemFont(ofSize: 13.5, weight: .semibold)
    let rowFont = NSFont.systemFont(ofSize: 13.5, weight: .regular)
    let rowBoldFont = NSFont.systemFont(ofSize: 13.5, weight: .semibold)
    let ctrlFont = NSFont.systemFont(ofSize: 12, weight: .semibold)
    let metaFont = NSFont.systemFont(ofSize: 12, weight: .regular)
    let ctaFont = NSFont.systemFont(ofSize: 14, weight: .bold)
    let smallFont = NSFont.systemFont(ofSize: 11, weight: .semibold)
    let logoFont = font("Arial-Black", 24), bigFont = font("Arial-Black", 44)

    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }

    override init(frame: NSRect) {
        super.init(frame: frame)
        showDisc()
        showGame()
        refreshInstalled(remember: settings["version"] as? String)
        registerForDraggedTypes([.fileURL])
        disc.action = { [unowned self] in self.chooseDisc() }
        chooseGame.action = { [unowned self] in self.chooseGameDisc() }
        playRow.action = { [unowned self] in self.startGame() }
        buildRow.action = { [unowned self] in self.startBuild() }
        updateRow.action = { [unowned self] in self.update(quiet: false) }
        addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect], owner: self, userInfo: nil))
        padTimer = Timer.scheduledTimer(withTimeInterval: 1.0 / 60.0, repeats: true) { [weak self] _ in self?.pollGamepads() }
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is not used") }

    var rows: [Row] { pages[tab].rows }
    var hasTaskBar: Bool { buildProcess != nil || work == .installing }
    var canCancelTask: Bool { buildProcess != nil }
    var listStartY: CGFloat { tab == LauncherView.gamePage ? LauncherView.gameListTopY : LauncherView.listTopY }
    var listBottom: CGFloat { hasTaskBar ? LauncherView.taskBarY - 6 : LauncherView.footerY - 8 }
    var currentRowH: CGFloat { tab == LauncherView.gamePage ? LauncherView.gameRowH : LauncherView.rowH }

    // Each row's top inside the list, below the section headings, and the list's whole height.
    func computeRowLayout() -> ([CGFloat], CGFloat) {
        var yTops: [CGFloat] = []
        yTops.reserveCapacity(rows.count)
        var y: CGFloat = 0
        let rh = currentRowH
        for (i, r) in rows.enumerated() {
            if r.section != nil {
                if i > 0 { y += LauncherView.sectionGap }
                y += LauncherView.sectionH
            }
            yTops.append(y)
            y += rh + LauncherView.rowGap
        }
        return (yTops, y)
    }

    // Keeps the scroll within the list, and with reveal the focused row in view.
    func clampScroll(reveal: Bool = true) {
        guard !rows.isEmpty else { row = 0; scrollPx = 0; maxScrollPx = 0; return }
        row = min(max(row, 0), rows.count - 1)
        let (yTops, totalH) = computeRowLayout()
        let viewH = max(40, listBottom - listStartY)
        maxScrollPx = max(0, totalH - viewH)
        if reveal {
            let rowTop = yTops[row] - (rows[row].section != nil ? LauncherView.sectionH : 0), rowBot = yTops[row] + currentRowH
            scrollPx = max(min(scrollPx, rowTop), rowBot - viewH)
        }
        scrollPx = min(max(scrollPx, 0), maxScrollPx)
    }

    func showDisc() {
        disc.info = doaxbvPath.isEmpty ? "No DOAXBV disc chosen; choose its .iso or folder"
            : "Disc: " + (doaxbvPath as NSString).lastPathComponent
    }

    func chooseDisc() {
        let panel = NSOpenPanel()
        panel.message = "Choose your DOAXBV disc image (.iso) or its extracted folder"
        panel.canChooseFiles = true
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let url = panel.url else { return }
        doaxbvPath = url.path
        try? FileManager.default.createDirectory(at: doaxbvPathURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        try? (doaxbvPath + "\n").write(to: doaxbvPathURL, atomically: true, encoding: .utf8)
        showDisc()
    }

    func showGame() {
        chooseGame.info = !gameSource.isEmpty ? "Disc: " + (gameSource as NSString).lastPathComponent
            : isExtracted() ? "Disc: the one already extracted" : "No DOA3 disc chosen; choose its .iso or folder, or drop it here"
    }

    // A disc to build from: the chosen one, or the one an earlier build extracted.
    var hasDisc: Bool { !gameSource.isEmpty || isExtracted() }
    // The DOA3 Disc row's text and the hero's, beside the button.
    var discDetail: String {
        !gameSource.isEmpty ? (gameSource as NSString).lastPathComponent : isExtracted() ? "Already extracted" : "No disc chosen"
    }

    // The installed versions, and the Version row's pick: the remembered one while it
    // is installed, else the one built last.
    func refreshInstalled(remember: String? = nil) {
        let keep = remember ?? versionName
        installs = installedVersions()
        // Before a build the row shows None, a value, rather than a button that does nothing.
        versionRow.names = installs.isEmpty ? ["None"] : installs.map { $0.name }
        versionRow.index = installs.firstIndex { $0.name == keep } ?? max(installs.count - 1, 0)
        playRow.info = playInfo
    }

    // The version Start Game plays, saved as private/launcher.json's "version".
    var versionName: String {
        installs.isEmpty || versionRow.names.isEmpty ? "" : versionRow.names[min(versionRow.index, versionRow.names.count - 1)]
    }
    var picked: Install? { installs.isEmpty ? nil : installs[min(versionRow.index, installs.count - 1)] }
    var built: Bool { !installs.isEmpty }

    var playInfo: String {
        guard let version = picked else { return "Saves these settings and starts the game" }
        return "Starts Dead or Alive 3 \(version.name) with these settings"
    }

    func chooseGameDisc() {
        let panel = NSOpenPanel()
        panel.message = "Choose your Dead or Alive 3 disc image (.iso) or its extracted folder"
        panel.canChooseFiles = true
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let url = panel.url else { return }
        useGame(url.path)
    }

    // Takes an ISO, a disc folder or its default.xbe from the panel or a drop; anything else is refused.
    func useGame(_ chosenPath: String) {
        guard buildProcess == nil else { notice = "Wait for the build to finish"; return }
        var path = chosenPath
        var isDirectory: ObjCBool = false
        guard FileManager.default.fileExists(atPath: path, isDirectory: &isDirectory) else { return }
        let name = (path as NSString).lastPathComponent.lowercased()
        if !isDirectory.boolValue && name == "default.xbe" {
            path = (path as NSString).deletingLastPathComponent
        } else if !isDirectory.boolValue && (path as NSString).pathExtension.lowercased() != "iso" {
            notice = "Choose an Xbox .iso, or a disc folder with default.xbe"
            goTo(LauncherView.gamePage, LauncherView.discRow)
            return
        }
        gameSource = path
        try? FileManager.default.createDirectory(at: gameSourceURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        try? (gameSource + "\n").write(to: gameSourceURL, atomically: true, encoding: .utf8)
        showGame()
        goTo(LauncherView.gamePage, LauncherView.buildRow)
        notice = "Disc: " + (gameSource as NSString).lastPathComponent + ". Press Build"
    }

    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation { .copy }
    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        let urls = sender.draggingPasteboard.readObjects(forClasses: [NSURL.self],
                                                         options: [.urlReadingFileURLsOnly: true]) as? [URL]
        guard let url = urls?.first else { return false }
        useGame(url.path)
        needsDisplay = true
        return true
    }

    func startBuild() {
        guard buildProcess == nil else { return }
        if work == .installing { notice = "Wait for the update to finish"; return }
        if !hasDisc { notice = "Choose your DOA3 ISO or disc folder first"; return }
        let manager = FileManager.default
        try? manager.createDirectory(at: buildLogURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        manager.createFile(atPath: buildLogURL.path, contents: nil)
        guard let log = try? FileHandle(forWritingTo: buildLogURL) else { notice = "Cannot write private/build.log"; return }
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/bin/bash")
        process.arguments = [root.appendingPathComponent("build_game.sh").path]
            + (gameSource.isEmpty ? [] : [gameSource]) + [movies.index == 1 ? "--movies" : "--no-movies"]
        process.currentDirectoryURL = root
        var environment = ProcessInfo.processInfo.environment
        environment["PYTHONUNBUFFERED"] = "1"
        environment["PYTHONIOENCODING"] = "utf-8"
        process.environment = environment
        process.standardOutput = log
        process.standardError = log
        process.standardInput = FileHandle.nullDevice
        process.terminationHandler = { [weak self] finished in
            let status = finished.terminationStatus, exited = finished.terminationReason == .exit
            DispatchQueue.main.async { self?.buildFinished(finished, status: status, exited: exited) }
        }
        do { try process.run() } catch { notice = "Cannot start the build: \(error.localizedDescription)"; return }
        buildProcess = process
        stopDeadline = .distantPast
        buildStart = Date()
        buildRow.names = ["Working..."]
        taskProgress = "Building 00:00  \u{00B7}  Starting..."
        notice = nil
        clampScroll()
        buildTimer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in
            guard let self = self, self.buildProcess != nil else { return }
            let seconds = Int(Date().timeIntervalSince(self.buildStart))
            let line = self.logTail()
            self.taskProgress = String(format: "Building %02d:%02d", seconds / 60, seconds % 60)
                + (line.isEmpty ? "" : "  \u{00B7}  " + line)
            self.needsDisplay = true
        }
    }

    // The last non-empty line of the build log.
    func logTail() -> String {
        guard let handle = try? FileHandle(forReadingFrom: buildLogURL) else { return "" }
        defer { try? handle.close() }
        let size = (try? handle.seekToEnd()) ?? 0
        try? handle.seek(toOffset: size > 4096 ? size - 4096 : 0)
        let data = (try? handle.readToEnd()) ?? Data()
        return String(decoding: data, as: UTF8.self).split(whereSeparator: \.isNewline).last
            .map { $0.trimmingCharacters(in: .whitespaces) } ?? ""
    }

    func buildFinished(_ process: Process, status: Int32, exited: Bool) {
        // A cancelled build can finish after another one has started.
        guard buildProcess === process else { return }
        buildTimer?.invalidate()
        buildTimer = nil
        buildProcess = nil
        taskProgress = nil
        buildRow.names = ["Build"]
        refreshInstalled(remember: versionName)
        showGame()
        if exited && status == 0 {
            notice = "Build complete. Choose Start Game to play"
            goTo(LauncherView.gamePage, 0) // Start Game
        } else {
            notice = "Build failed (see private/build.log): " + logTail()
            goTo(LauncherView.gamePage, LauncherView.buildRow)
        }
        needsDisplay = true
    }

    // Stops the build and everything it started: the children are found through their parents,
    // which are paused first so that none starts another in the meantime.
    func stopBuild() {
        guard let process = buildProcess, process.isRunning else { return }
        let tree = Process()
        tree.executableURL = URL(fileURLWithPath: "/bin/sh")
        tree.arguments = ["-c", "kill_tree() { kill -STOP $1; for c in $(pgrep -P $1); do kill_tree $c; done; kill -TERM $1; kill -CONT $1; }; kill_tree $0",
                          String(process.processIdentifier)]
        try? tree.run()
        tree.waitUntilExit()
        process.waitUntilExit()
    }

    // The Cancel button, Ctrl+C and the pad's X: the first request asks for a second.
    func cancelBuild() {
        guard buildProcess != nil else { return }
        guard Date() < stopDeadline else {
            stopDeadline = Date().addingTimeInterval(4)
            notice = "Cancel again to stop the build"
            return
        }
        stopBuild()
        buildTimer?.invalidate()
        buildTimer = nil
        buildProcess = nil
        taskProgress = nil
        stopDeadline = .distantPast
        buildRow.names = ["Build"]
        refreshInstalled(remember: versionName)
        showGame()
        notice = "Build cancelled"
    }

    // Leaving needs an install to finish, and a running build to be stopped, which takes a second request.
    func exitBlocked() -> Bool {
        if waitForInstall() { return true }
        guard buildProcess != nil else { return false }
        if Date() < stopDeadline { stopBuild(); return false }
        stopDeadline = Date().addingTimeInterval(4)
        goTo(LauncherView.gamePage, LauncherView.buildRow)
        notice = "A build is running. Quit again (or click Cancel) to stop it"
        needsDisplay = true
        return true
    }

    var chosen: [String: Any] {
        [
            "movies": movies.index == 1,
            "swimsuits": swimsuits.index == 1,
            "swimsuit_start_favorite": startFavorite.index == 1,
            "height": heights[resolution.index],
            "msaa": samples[msaa.index],
            "smaa": false,
            "volume": volumes[volume.index],
            "screen": screen.index == 3 ? ultrawideShape() : screens[screen.index],
            "stretch_hud": hud.index == 1,
            "display_mode": LauncherView.displayModes[displayMode.index],
            "fps": frameRates[frameRate.index],
            "vrr": vrr.index == 1,
            "enhanced_water": water.index == 1,
            "free_camera": freeCamera.index == 1,
            "check_updates": checkAtStart.index == 1,
            // Without an installed version the saved pick stays.
            "version": versionName.isEmpty ? settings["version"] as? String ?? "" : versionName,
        ]
    }

    // Checks for a newer release, or installs the one found. A quiet check says nothing unless it finds one.
    func update(quiet: Bool) {
        guard work == .idle else { return }
        // An install replaces the tools the build is reading; a check may run beside it.
        if pending && buildProcess != nil { notice = "Wait for the build to finish"; return }
        work = pending ? .installing : .checking
        updateRow.names = ["Working..."]
        if !quiet { updateRow.info = work == .installing ? "Downloading the update" : "Checking for updates" }
        runUpdate(work == .installing ? "install" : "check") { [self] result, message in
            work = .idle
            if result != .failed { pending = result == .available }
            if !quiet || result == .available { updateRow.info = message }
            updateRow.names = [pending ? "Install" : "Check"]
            needsDisplay = true
        }
    }

    // Shows the update page with why play or quit has to wait; false when nothing is installing.
    func waitForInstall() -> Bool {
        guard work == .installing else { return false }
        goTo(LauncherView.updatePage, 0)
        updateRow.info = "Wait for the update to finish"
        needsDisplay = true
        return true
    }

    // Moves the focus to a row of a page.
    func goTo(_ page: Int, _ index: Int) {
        tab = page
        inPage = true
        row = index
        scrollPx = 0
        rowRects = [] // the last draw's rows belong to the old page
        clampScroll()
    }

    // Reset Defaults: the first press asks, a second within 4 seconds restores the page's rows.
    func resetCurrentPage() {
        guard pages[tab].hasDefaults else { return }
        let now = Date()
        if resetArmedPage == tab && now < resetArmedUntil {
            for r in rows where r.action == nil { r.index = r.defaultIndex }
            resetArmedPage = -1
            notice = "Defaults restored on \(pages[tab].name)"
        } else {
            resetArmedPage = tab
            resetArmedUntil = now.addingTimeInterval(4)
            notice = "Click Confirm Reset? again to restore defaults on \(pages[tab].name)"
        }
    }

    func clearTransient() {
        notice = nil
        if Date() >= resetArmedUntil { resetArmedPage = -1 }
    }

    @discardableResult
    func change(_ delta: Int) -> Bool {
        let r = rows[row]
        guard r.action == nil else { return false }
        r.index = wrapIndex(r.index + delta, r.names.count)
        if r === versionRow { playRow.info = playInfo }
        return true
    }

    // Start Game; before a build the cursor goes to the row that comes next, DOA3 Disc or Build.
    func startGame() {
        if waitForInstall() { return }
        if buildProcess != nil { goTo(LauncherView.gamePage, LauncherView.buildRow); notice = "Wait for the build to finish"; return }
        if picked == nil {
            goTo(LauncherView.gamePage, hasDisc ? LauncherView.buildRow : LauncherView.discRow)
            notice = "Build the game first"
            return
        }
        onPlay()
    }

    // The rail's button: Play, or before a build Build, or Choose Disc when there is no disc.
    func pressPrimaryCta() {
        if waitForInstall() { return }
        if buildProcess != nil { notice = "Wait for the build to finish"; return }
        if built { startGame(); return }
        goTo(LauncherView.gamePage, hasDisc ? LauncherView.buildRow : LauncherView.discRow)
        if hasDisc { startBuild() } else { chooseGameDisc() }
    }

    func switchPage(_ delta: Int) {
        tab = wrapIndex(tab + delta, pages.count)
        row = 0
        scrollPx = 0
        rowRects = []
        hoverRow = -1
        hoverSeg = -1
        resetArmedPage = -1
    }

    // From the rail, enters the list; on a row, runs its action or steps its value.
    func accept() {
        if !inPage {
            inPage = true
            row = 0
            clampScroll()
        } else if let action = rows[row].action {
            action()
        } else {
            change(1)
        }
    }

    func back(canClose: Bool) {
        if inPage { inPage = false }
        else if canClose { NSApp.terminate(nil) }
    }

    func pollGamepads() {
        var buttons: UInt32 = 0
        var ps = false
        for controller in GCController.controllers() {
            if controller.productCategory.lowercased().contains("dual") || controller.productCategory.lowercased().contains("playstation") {
                ps = true
            }
            guard let pad = controller.extendedGamepad else { continue }
            if pad.dpad.up.isPressed || pad.leftThumbstick.yAxis.value > 0.5 { buttons |= 0x1 }
            if pad.dpad.down.isPressed || pad.leftThumbstick.yAxis.value < -0.5 { buttons |= 0x2 }
            if pad.dpad.left.isPressed || pad.leftThumbstick.xAxis.value < -0.5 { buttons |= 0x4 }
            if pad.dpad.right.isPressed || pad.leftThumbstick.xAxis.value > 0.5 { buttons |= 0x8 }
            if pad.buttonMenu.isPressed { buttons |= 0x10 }
            if pad.leftShoulder.isPressed { buttons |= 0x100 }
            if pad.rightShoulder.isPressed { buttons |= 0x200 }
            if pad.buttonA.isPressed { buttons |= 0x1000 }
            if pad.buttonB.isPressed { buttons |= 0x2000 }
            if pad.buttonX.isPressed { buttons |= 0x4000 }
            if pad.buttonY.isPressed { buttons |= 0x8000 }
        }
        if ps != playstationPad { playstationPad = ps; if gamepadMode { needsDisplay = true } }
        guard NSApp.isActive else {
            padHeld = buttons
            padDirX = 0; padDirY = 0
            return
        }
        let pressed = buttons & ~padHeld
        padHeld = buttons

        var dirty = false
        func onPad() { gamepadMode = true; clearTransient(); dirty = true }
        if (pressed & 0x1000) != 0 { onPad(); accept() }
        if (pressed & 0x10) != 0 { onPad(); startGame() }
        if (pressed & 0x2000) != 0 { onPad(); back(canClose: true) }
        if (pressed & 0x4000) != 0 { onPad(); if canCancelTask { cancelBuild() } }
        if (pressed & 0x8000) != 0 { onPad(); resetCurrentPage() }
        if (pressed & 0x100) != 0 { onPad(); switchPage(-1) }
        if (pressed & 0x200) != 0 { onPad(); switchPage(1) }

        let dx = ((buttons & 0x8) != 0 ? 1 : 0) - ((buttons & 0x4) != 0 ? 1 : 0)
        var dy = ((buttons & 0x2) != 0 ? 1 : 0) - ((buttons & 0x1) != 0 ? 1 : 0)
        if dx != 0 { dy = 0 }
        let now = Date()
        if dx != padDirX || dy != padDirY {
            padDirX = dx; padDirY = dy
            padRepeat = now.addingTimeInterval(0.35)
            if dx != 0 || dy != 0 {
                onPad()
                applyDirection(dx, dy)
            }
        } else if (dx != 0 || dy != 0) && now >= padRepeat {
            padRepeat = now.addingTimeInterval(0.12)
            onPad()
            applyDirection(dx, dy)
        }
        if dirty { needsDisplay = true }
    }

    func applyDirection(_ dx: Int, _ dy: Int) {
        if !inPage {
            if dy != 0 { switchPage(dy) }
            else if dx > 0 { accept() }
        } else if dx != 0 {
            if !change(dx) && dx < 0 { inPage = false }
        } else if dy != 0 {
            row = wrapIndex(row + dy, rows.count)
            clampScroll()
        }
    }

    override func keyDown(with event: NSEvent) {
        // A held key repeats. Only moves may, or one long press would confirm its own prompt.
        // C, R, Return, Space, Esc, Enter, F5, F11
        if event.isARepeat && [8, 15, 36, 49, 53, 76, 96, 103].contains(event.keyCode) { return }
        gamepadMode = false
        clearTransient()
        let mods = event.modifierFlags
        let noMod = !mods.contains(.command) && !mods.contains(.control) && !mods.contains(.option)
        // F5 (96) or Cmd/Ctrl+Return starts the game from any page.
        if event.keyCode == 96 || ((event.keyCode == 36 || event.keyCode == 76) && (mods.contains(.command) || mods.contains(.control))) {
            startGame(); needsDisplay = true; return
        }
        // Ctrl+C (keyCode 8) cancels a running build.
        if event.keyCode == 8 && mods.contains(.control) && !mods.contains(.command) && !mods.contains(.option) {
            if canCancelTask { cancelBuild() }
            needsDisplay = true
            return
        }
        // Tab / Shift+Tab switches pages.
        if event.keyCode == 48 && noMod {
            switchPage(mods.contains(.shift) ? -1 : 1); needsDisplay = true; return
        }
        switch event.keyCode {
        case 123: applyDirection(-1, 0) // Left
        case 0 where noMod: applyDirection(-1, 0) // A
        case 124: applyDirection(1, 0) // Right
        case 2 where noMod: applyDirection(1, 0) // D
        case 126: applyDirection(0, -1) // Up
        case 13 where noMod: applyDirection(0, -1) // W
        case 125: applyDirection(0, 1) // Down
        case 1 where noMod: applyDirection(0, 1) // S
        case 15 where noMod: resetCurrentPage() // R
        case 12 where noMod, 116: switchPage(-1) // Q, PageUp
        case 14 where noMod, 121: switchPage(1) // E, PageDown
        case 36, 76, 49: accept() // Return, Enter, Space
        case 53: back(canClose: true) // Esc
        case 51: back(canClose: false) // Backspace never quits the window
        default: super.keyDown(with: event); return
        }
        needsDisplay = true
    }

    func hitTab(_ p: NSPoint) -> Int { tabs.firstIndex { $0.contains(p) } ?? -1 }
    func hitRow(_ p: NSPoint) -> Int {
        guard p.y >= listStartY, p.y < listBottom else { return -1 }
        for (i, rect) in rowRects.enumerated() where !rect.isEmpty && rect.contains(p) { return i }
        return -1
    }
    func hitSeg(_ rowIdx: Int, _ p: NSPoint) -> Int {
        guard rowIdx >= 0, rowIdx < segRects.count else { return -1 }
        for (s, rect) in segRects[rowIdx].enumerated() where rect.contains(p) { return s }
        return -1
    }

    func setHandCursor(_ hand: Bool) {
        guard hand != usingHandCursor else { return }
        usingHandCursor = hand
        (hand ? NSCursor.pointingHand : NSCursor.arrow).set()
    }

    override func mouseMoved(with event: NSEvent) {
        let p = convert(event.locationInWindow, from: nil)
        let m = hitTab(p), i = hitRow(p), s = hitSeg(i, p)
        let overCancel = !cancelRect.isEmpty && cancelRect.contains(p)
        let overPlay = !playRect.isEmpty && playRect.contains(p)
        let overReset = !resetRect.isEmpty && resetRect.contains(p)
        let overDiscord = !discordRect.isEmpty && discordRect.contains(p)
        setHandCursor(m >= 0 || i >= 0 || overCancel || overPlay || overReset || overDiscord)
        var dirty = false
        if m != hoverTab { hoverTab = m; dirty = true }
        if overCancel != hoverCancel { hoverCancel = overCancel; dirty = true }
        if overPlay != hoverPlay { hoverPlay = overPlay; dirty = true }
        if overReset != hoverReset { hoverReset = overReset; dirty = true }
        if overDiscord != hoverDiscord { hoverDiscord = overDiscord; dirty = true }
        if i != hoverRow || s != hoverSeg { hoverRow = i; hoverSeg = s; dirty = true }
        if i >= 0 && (i != row || !inPage) { row = i; inPage = true; dirty = true }
        if dirty { needsDisplay = true }
    }

    override func mouseExited(with event: NSEvent) {
        if hoverTab >= 0 || hoverRow >= 0 || hoverCancel || hoverPlay || hoverReset || hoverDiscord {
            hoverTab = -1; hoverRow = -1; hoverSeg = -1
            hoverCancel = false; hoverPlay = false; hoverReset = false; hoverDiscord = false
            needsDisplay = true
        }
        setHandCursor(false)
    }

    override func scrollWheel(with event: NSEvent) {
        guard maxScrollPx > 0.5 else { return }
        let delta: CGFloat = event.hasPreciseScrollingDeltas ? -event.scrollingDeltaY : (event.scrollingDeltaY > 0 ? -48 : event.scrollingDeltaY < 0 ? 48 : 0)
        if delta != 0 {
            let next = min(max(scrollPx + delta, 0), maxScrollPx)
            if abs(next - scrollPx) > 0.5 { scrollPx = next; needsDisplay = true }
        }
    }

    override func mouseDown(with event: NSEvent) {
        gamepadMode = false
        clearTransient()
        let p = convert(event.locationInWindow, from: nil)
        defer { needsDisplay = true }
        if !discordRect.isEmpty && discordRect.contains(p) {
            if let url = URL(string: LauncherView.discordUrl) { NSWorkspace.shared.open(url) }
            return
        }
        if !playRect.isEmpty && playRect.contains(p) { pressPrimaryCta(); return }
        if !resetRect.isEmpty && resetRect.contains(p) { resetCurrentPage(); return }
        if !cancelRect.isEmpty && cancelRect.contains(p) { cancelBuild(); return }
        let m = hitTab(p)
        if m >= 0 {
            if m != tab { switchPage(m - tab) }
            inPage = true
            return
        }
        let i = hitRow(p)
        guard i >= 0, i < rows.count else { return }
        inPage = true
        row = i
        let r = rows[i]
        if let action = r.action { action() }
        else if r.isToggle { change(1) }
        else {
            let seg = hitSeg(i, p)
            if seg >= 0 && seg < r.names.count { change(seg - r.index) }
            else { change(1) }
        }
    }

    // Right-click never closes the launcher.
    override func rightMouseDown(with event: NSEvent) {}

    // Text vertically centred in rect; shadowed text gets the logo's dark drop shadow.
    func text(_ s: String, _ f: NSFont, _ color: NSColor, _ rect: NSRect, _ align: NSTextAlignment = .left,
              shadow: Bool = false, oblique: CGFloat = 0) {
        let style = NSMutableParagraphStyle()
        style.alignment = align
        style.lineBreakMode = .byTruncatingTail
        var attributes: [NSAttributedString.Key: Any] = [.font: f, .foregroundColor: color, .paragraphStyle: style, .obliqueness: oblique]
        if shadow {
            let drop = NSShadow()
            drop.shadowColor = rgb(20, 14, 10, 230)
            drop.shadowOffset = NSSize(width: 2, height: -2)
            attributes[.shadow] = drop
        }
        let string = NSAttributedString(string: s, attributes: attributes)
        let height = min(rect.height, string.boundingRect(with: rect.size, options: [.usesLineFragmentOrigin]).height)
        string.draw(in: NSRect(x: rect.minX, y: rect.minY + (rect.height - height) / 2, width: rect.width, height: height))
    }

    func width(_ s: String, _ f: NSFont) -> CGFloat { NSAttributedString(string: s, attributes: [.font: f]).size().width }

    override func draw(_ dirtyRect: NSRect) {
        let w = LauncherView.w, h = LauncherView.h, topH = LauncherView.topH, railW = LauncherView.railW
        let contentX = LauncherView.contentX, contentRight = LauncherView.contentRight, contentW = LauncherView.contentW
        let headerY = LauncherView.headerY, footerY = LauncherView.footerY, footerH = LauncherView.footerH
        let gold = rgb(229, 181, 123), goldHover = rgb(240, 198, 145)
        let ink = rgb(243, 236, 228), inkSoft = rgb(206, 196, 187), muted = rgb(158, 147, 137), darkInk = rgb(26, 19, 13)
        let readyDot = rgb(107, 203, 139), danger = rgb(201, 77, 69), dangerHover = rgb(222, 95, 86), chrome = rgb(226, 228, 228)
        let hairline = rgb(255, 255, 255, 18)

        // Obsidian base + softened atmospheric backdrop across right workspace.
        rgb(16, 13, 12).setFill()
        bounds.fill()
        background?.draw(in: bounds, from: .zero, operation: .sourceOver, fraction: 1, respectFlipped: true, hints: nil)
        NSGradient(starting: rgb(16, 13, 12, 236), ending: rgb(16, 13, 12, 212))?
            .draw(in: NSRect(x: railW, y: topH, width: w - railW, height: h - topH), angle: 0)

        // Left navigation rail.
        rgb(18, 15, 14, 248).setFill()
        NSRect(x: 0, y: topH, width: railW, height: h - topH).fill(using: .sourceOver)
        hairline.setFill()
        NSRect(x: railW, y: topH, width: 1, height: h - topH).fill(using: .sourceOver)

        // Slim top status bar.
        rgb(14, 12, 11, 248).setFill()
        NSRect(x: 0, y: 0, width: w, height: topH).fill(using: .sourceOver)
        hairline.setFill()
        NSRect(x: 0, y: topH, width: w, height: 1).fill(using: .sourceOver)

        let brand = "DEAD OR ALIVE 3"
        let brandW = width(brand, smallFont)
        text(brand, smallFont, inkSoft, NSRect(x: 18, y: 0, width: brandW + 4, height: topH))
        let dotX = 18 + brandW + 14
        (pending || !built ? gold : readyDot).setFill()
        NSBezierPath(ovalIn: NSRect(x: dotX, y: topH / 2 - 3.5, width: 7, height: 7)).fill()
        let statusLabel = pending ? "Update available" : (built ? "Ready to play" : "Not built yet")
        text(statusLabel, metaFont, muted, NSRect(x: dotX + 12, y: 0, width: 220, height: topH))

        // Left navigation items.
        var ny = topH + 16
        tabs = pages.enumerated().map { m, p in
            let nr = NSRect(x: 12, y: ny, width: railW - 24, height: 38)
            let active = m == tab, hovered = m == hoverTab
            let path = NSBezierPath(roundedRect: nr, xRadius: 7, yRadius: 7)
            if active {
                (inPage ? rgb(229, 181, 123, 28) : rgb(229, 181, 123, 52)).setFill()
                path.fill()
                (inPage ? rgb(229, 181, 123, 75) : gold).setStroke()
                path.lineWidth = 1.25
                path.stroke()
            } else if hovered {
                rgb(255, 255, 255, 14).setFill()
                path.fill()
            }
            text(p.name, active ? navFont : rowFont, active || hovered ? ink : inkSoft,
                 NSRect(x: nr.minX + 14, y: nr.minY, width: nr.width - 36, height: nr.height))
            if active || (m == LauncherView.updatePage && pending) {
                gold.setFill()
                NSBezierPath(ovalIn: NSRect(x: nr.maxX - 18, y: nr.midY - 3, width: 6, height: 6)).fill()
            }
            ny += 42
            return nr
        }

        // Bottom pinned primary Play CTA + quiet Discord link.
        hairline.setFill()
        NSRect(x: 16, y: h - 118, width: railW - 32, height: 1).fill(using: .sourceOver)
        playRect = NSRect(x: 14, y: h - 104, width: railW - 28, height: 42)
        let building = buildProcess != nil, installing = work == .installing
        let canPlay = built && !building && !installing
        let primaryGold = !building && !installing
        let playPath = NSBezierPath(roundedRect: playRect, xRadius: 8, yRadius: 8)
        (primaryGold ? (hoverPlay ? goldHover : gold) : (hoverPlay ? rgb(255, 255, 255, 28) : rgb(255, 255, 255, 16))).setFill()
        playPath.fill()
        if !primaryGold { rgb(255, 255, 255, 36).setStroke(); playPath.lineWidth = 1; playPath.stroke() }
        let ctaLabel = building ? "Building..." : installing ? "Working..." : built ? "Play" : hasDisc ? "Build" : "Choose Disc"
        text(ctaLabel, ctaFont, primaryGold ? darkInk : ink, playRect, .center)
        if canPlay {
            text(gamepadMode ? "START" : "F5", smallFont, rgb(26, 19, 13, 150),
                 NSRect(x: playRect.minX, y: playRect.minY, width: playRect.width - 12, height: playRect.height), .right)
        }

        discordRect = NSRect(x: 14, y: h - 50, width: railW - 28, height: 32)
        if hoverDiscord {
            rgb(88, 101, 242, 48).setFill()
            NSBezierPath(roundedRect: discordRect, xRadius: 6, yRadius: 6).fill()
        }
        text("Join Discord", metaFont, hoverDiscord ? ink : muted,
             NSRect(x: discordRect.minX + 14, y: discordRect.minY, width: discordRect.width - 20, height: discordRect.height))

        // Right workspace header or Game hero banner.
        let page = pages[tab]
        resetRect = .zero
        if tab == LauncherView.gamePage {
            let hero = NSRect(x: contentX, y: headerY, width: contentW, height: LauncherView.gameHeroH)
            let heroPath = NSBezierPath(roundedRect: hero, xRadius: 10, yRadius: 10)
            NSGraphicsContext.saveGraphicsState()
            heroPath.addClip()
            if let bg = background {
                // The picture from 40/540 of its height down, as wide as the picture and as tall as the hero's shape
                // needs. The source rectangle's origin is the picture's bottom left.
                let sz = bg.size
                let srcH = sz.width * hero.height / hero.width
                let src = NSRect(x: 0, y: sz.height - sz.height * 40 / 540 - srcH, width: sz.width, height: srcH)
                bg.draw(in: hero, from: src, operation: .sourceOver, fraction: 1, respectFlipped: true, hints: nil)
            }
            NSGradient(colors: [rgb(14, 11, 10, 20), rgb(14, 11, 10, 90), rgb(14, 11, 10, 238)],
                       atLocations: [0, 0.55, 1], colorSpace: .sRGB)?.draw(in: hero, angle: 90)
            let logoRight = hero.maxX - 22, three = width("3", bigFont)
            text("3", bigFont, chrome, NSRect(x: hero.minX, y: hero.minY + 14, width: logoRight - hero.minX, height: 58), .right, shadow: true, oblique: 0.2)
            text("DEAD OR ALIVE", logoFont, chrome, NSRect(x: hero.minX, y: hero.minY + 28, width: logoRight - hero.minX - three - 6, height: 36), .right, shadow: true, oblique: 0.2)
            let heroTitle = built ? "Ready to Fight" : "Build Required"
            let summary = "\(versionName)  \u{00B7}  \(resolution.names[resolution.index])  \u{00B7}  \(screen.names[screen.index])"
            text(heroTitle, titleFont, ink, NSRect(x: hero.minX + 20, y: hero.maxY - 56, width: hero.width - 40, height: 26))
            text(built ? summary : discDetail, metaFont, inkSoft, NSRect(x: hero.minX + 20, y: hero.maxY - 28, width: hero.width - 40, height: 20))
            NSGraphicsContext.restoreGraphicsState()
            rgb(255, 255, 255, 28).setStroke()
            heroPath.lineWidth = 1
            heroPath.stroke()
        } else {
            let headTextW = page.hasDefaults ? contentW - 190 : contentW
            text(page.name, titleFont, ink, NSRect(x: contentX, y: headerY - 2, width: headTextW, height: 26))
            text(page.info, metaFont, muted, NSRect(x: contentX, y: headerY + 21, width: headTextW, height: 18))
            if page.hasDefaults {
                let armed = resetArmedPage == tab && Date() < resetArmedUntil
                let resetLabel = (armed ? "Confirm Reset?" : "Reset Defaults") + (!gamepadMode ? " (R)" : playstationPad ? " (Triangle)" : " (Y)")
                let rw = width(resetLabel, ctrlFont) + 24
                resetRect = NSRect(x: contentRight - rw, y: headerY + 4, width: rw, height: 28)
                let rp = NSBezierPath(roundedRect: resetRect, xRadius: 6, yRadius: 6)
                (armed ? rgb(229, 181, 123, 56) : (hoverReset ? rgb(255, 255, 255, 24) : rgb(255, 255, 255, 12))).setFill()
                rp.fill()
                (armed ? gold : (hoverReset ? rgb(255, 255, 255, 50) : rgb(255, 255, 255, 24))).setStroke()
                rp.lineWidth = 1
                rp.stroke()
                text(resetLabel, ctrlFont, armed ? gold : (hoverReset ? ink : inkSoft), resetRect, .center)
            }
            hairline.setFill()
            NSRect(x: contentX, y: LauncherView.listTopY - 8, width: contentW, height: 1).fill(using: .sourceOver)
        }

        // Scrollable grouped rows list.
        clampScroll(reveal: false)
        let (yTops, totalH) = computeRowLayout()
        let listTop = listStartY, listBot = listBottom, rh = currentRowH
        let hasScroll = maxScrollPx > 1
        let listRight = hasScroll ? contentRight - 14 : contentRight
        rowRects = Array(repeating: .zero, count: rows.count)
        segRects = Array(repeating: [], count: rows.count)

        NSGraphicsContext.saveGraphicsState()
        NSBezierPath(rect: NSRect(x: contentX - 2, y: listTop, width: contentW + 4, height: max(1, listBot - listTop))).addClip()
        for (i, r) in rows.enumerated() {
            let ry = listTop + yTops[i] - scrollPx
            if let sec = r.section {
                let sy = ry - LauncherView.sectionH
                if sy + LauncherView.sectionH >= listTop && sy <= listBot {
                    let sw = width(sec, sectionFont)
                    text(sec, sectionFont, muted, NSRect(x: contentX + 2, y: sy, width: sw + 6, height: LauncherView.sectionH))
                    hairline.setFill()
                    NSRect(x: contentX + sw + 14, y: sy + LauncherView.sectionH / 2 + 1, width: max(0, listRight - (contentX + sw + 14)), height: 1).fill(using: .sourceOver)
                }
            }
            if ry + rh < listTop || ry > listBot { continue }

            let rr = NSRect(x: contentX, y: ry, width: listRight - contentX, height: rh)
            rowRects[i] = rr
            let selected = inPage && i == row, hovered = i == hoverRow
            if selected || hovered {
                let rp = NSBezierPath(roundedRect: rr, xRadius: 6, yRadius: 6)
                (selected ? rgb(229, 181, 123, 24) : rgb(255, 255, 255, 11)).setFill()
                rp.fill()
                if selected { rgb(229, 181, 123, 72).setStroke(); rp.lineWidth = 1; rp.stroke() }
            }

            text(r.label, selected ? rowBoldFont : rowFont, selected ? ink : inkSoft,
                 NSRect(x: rr.minX + 12, y: rr.minY, width: 210, height: rr.height))

            if r.action != nil {
                let verb = r.names.first ?? ""
                let bw = max(88, width(verb, ctrlFont) + 26)
                let btn = NSRect(x: rr.maxX - bw - 8, y: rr.minY + (rr.height - 26) / 2, width: bw, height: 26)
                segRects[i] = [btn]
                let fill = hovered ? rgb(229, 181, 123, 44) : (selected ? rgb(255, 255, 255, 26) : rgb(255, 255, 255, 16))
                let borderCol = hovered ? rgb(229, 181, 123, 150) : rgb(255, 255, 255, 34)
                let bp = NSBezierPath(roundedRect: btn, xRadius: 6, yRadius: 6)
                fill.setFill(); bp.fill()
                borderCol.setStroke(); bp.lineWidth = 1; bp.stroke()
                text(verb, ctrlFont, ink, btn, .center)
                if r === chooseGame {
                    text(discDetail, metaFont, muted, NSRect(x: rr.minX + 190, y: rr.minY, width: max(20, btn.minX - (rr.minX + 204)), height: rr.height), .right)
                }
            } else if r.isToggle {
                let on = r.index == 1
                let track = NSRect(x: rr.maxX - 52, y: rr.minY + (rr.height - 22) / 2, width: 42, height: 22)
                segRects[i] = [track]
                text(on ? "On" : "Off", metaFont, on ? gold : muted, NSRect(x: track.minX - 46, y: rr.minY, width: 38, height: rr.height), .right)
                let tp = NSBezierPath(roundedRect: track, xRadius: 11, yRadius: 11)
                (on ? gold : rgb(255, 255, 255, 20)).setFill(); tp.fill()
                (on ? gold : rgb(255, 255, 255, 42)).setStroke(); tp.lineWidth = 1; tp.stroke()
                let kx = on ? track.maxX - 19 : track.minX + 3
                (on ? darkInk : ink).setFill()
                NSBezierPath(ovalIn: NSRect(x: kx, y: track.minY + 3, width: 16, height: 16)).fill()
            } else {
                let sws = r.names.map { max(46, width($0, ctrlFont) + 20) }
                let totalSegW = sws.reduce(0, +)
                let trayH: CGFloat = 26, trayX = rr.maxX - totalSegW - 8, trayY = rr.minY + (rr.height - trayH) / 2
                let tray = NSRect(x: trayX, y: trayY, width: totalSegW, height: trayH)
                let trayPath = NSBezierPath(roundedRect: tray, xRadius: 6, yRadius: 6)
                rgb(255, 255, 255, 11).setFill(); trayPath.fill()
                var segs: [NSRect] = []
                var sx = trayX
                for (s, name) in r.names.enumerated() {
                    let sr = NSRect(x: sx, y: trayY, width: sws[s], height: trayH)
                    segs.append(sr)
                    let active = s == r.index, segHot = hovered && hoverSeg == s
                    if active {
                        (selected || segHot ? goldHover : gold).setFill()
                        NSBezierPath(roundedRect: sr.insetBy(dx: 1.5, dy: 1.5), xRadius: 4.5, yRadius: 4.5).fill()
                    } else if segHot {
                        rgb(255, 255, 255, 22).setFill()
                        NSBezierPath(roundedRect: sr.insetBy(dx: 1.5, dy: 1.5), xRadius: 4.5, yRadius: 4.5).fill()
                    }
                    text(name, ctrlFont, active ? darkInk : (segHot ? ink : inkSoft), sr, .center)
                    sx += sws[s]
                }
                rgb(255, 255, 255, 24).setStroke(); trayPath.lineWidth = 1; trayPath.stroke()
                segRects[i] = segs
            }
        }
        NSGraphicsContext.restoreGraphicsState()

        if hasScroll {
            let trackX = contentRight - 5, viewH = max(40, listBot - listTop)
            let thumbH = max(28, viewH * viewH / max(viewH, totalH))
            let thumbY = listTop + (viewH - thumbH) * (scrollPx / maxScrollPx)
            rgb(255, 255, 255, 20).setFill()
            NSBezierPath(roundedRect: NSRect(x: trackX, y: listTop, width: 4, height: viewH), xRadius: 2, yRadius: 2).fill()
            rgb(229, 181, 123, 150).setFill()
            NSBezierPath(roundedRect: NSRect(x: trackX, y: thumbY, width: 4, height: thumbH), xRadius: 2, yRadius: 2).fill()
        }

        // Dedicated task progress strip above the footer during a build or an update install.
        cancelRect = .zero
        if hasTaskBar {
            let strip = NSRect(x: contentX, y: LauncherView.taskBarY, width: contentW, height: LauncherView.taskBarH)
            let sp = NSBezierPath(roundedRect: strip, xRadius: 6, yRadius: 6)
            rgb(229, 181, 123, 28).setFill(); sp.fill()
            rgb(229, 181, 123, 85).setStroke(); sp.lineWidth = 1; sp.stroke()
            var textRight = strip.maxX - 10
            if canCancelTask {
                let cw = max(68, width("Cancel", ctrlFont) + 22)
                cancelRect = NSRect(x: strip.maxX - cw - 4, y: strip.minY + 3, width: cw, height: strip.height - 6)
                (hoverCancel ? dangerHover : danger).setFill()
                NSBezierPath(roundedRect: cancelRect, xRadius: 5, yRadius: 5).fill()
                text("Cancel", ctrlFont, .white, cancelRect, .center)
                textRight = cancelRect.minX - 8
            }
            text(building ? taskProgress ?? "Working..." : "Downloading the update", ctrlFont, gold,
                 NSRect(x: strip.minX + 12, y: strip.minY, width: max(40, textRight - (strip.minX + 12)), height: strip.height))
        }

        // Calm footer: description of hovered/selected row on the left, subtle hints on the right.
        rgb(14, 12, 11, 238).setFill()
        NSRect(x: railW + 1, y: footerY, width: w - railW - 1, height: footerH).fill(using: .sourceOver)
        hairline.setFill()
        NSRect(x: railW + 1, y: footerY, width: w - railW - 1, height: 1).fill(using: .sourceOver)

        let info = notice ?? (inPage ? rows[row].info : page.info)
        let hint = canCancelTask
            ? (gamepadMode
                ? (playstationPad ? "L1/R1 Tab  \u{00B7}  D-Pad Adjust  \u{00B7}  Square Cancel" : "LB/RB Tab  \u{00B7}  D-Pad Adjust  \u{00B7}  X Cancel")
                : "Q/E Tab  \u{00B7}  Arrows Adjust  \u{00B7}  Ctrl+C Cancel")
            : (gamepadMode
                ? (playstationPad ? "L1/R1 Tab  \u{00B7}  D-Pad Adjust  \u{00B7}  Start Play" : "LB/RB Tab  \u{00B7}  D-Pad Adjust  \u{00B7}  Start Play")
                : "Q/E Tab  \u{00B7}  Arrows Adjust  \u{00B7}  F5 Play")
        let hintW = width(hint, smallFont) + 8
        text(hint, smallFont, muted, NSRect(x: contentRight - hintW, y: footerY, width: hintW, height: footerH), .right)
        let style = NSMutableParagraphStyle()
        style.lineBreakMode = .byWordWrapping
        let infoRect = NSRect(x: contentX, y: footerY + 10, width: max(120, contentRight - hintW - contentX - 18), height: footerH - 14)
        NSAttributedString(string: info, attributes: [.font: metaFont, .foregroundColor: notice != nil ? gold : inkSoft, .paragraphStyle: style])
            .draw(with: infoRect, options: [.usesLineFragmentOrigin, .truncatesLastVisibleLine])
    }
}

// Keeps the fixed 960x540 scene centred and scaled on black when the window grows or goes fullscreen.
final class Letterbox: NSView {
    override func draw(_ dirtyRect: NSRect) {
        NSColor.black.setFill()
        bounds.fill()
    }

    override func resizeSubviews(withOldSize oldSize: NSSize) {
        guard let scene = subviews.first else { return }
        let s = min(bounds.width / 960, bounds.height / 540)
        scene.frame = NSRect(x: (bounds.width - 960 * s) / 2, y: (bounds.height - 540 * s) / 2,
                             width: 960 * s, height: 540 * s)
        scene.setBoundsSize(NSSize(width: 960, height: 540))
    }
}

final class Launcher: NSObject, NSApplicationDelegate, NSWindowDelegate {
    let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 960, height: 540),
                          // The traffic lights give close, minimize and fullscreen.
                          styleMask: [.titled, .closable, .miniaturizable, .resizable],
                          backing: .buffered, defer: false)
    let view = LauncherView(frame: NSRect(x: 0, y: 0, width: 960, height: 540))
    var launched = false
    var opened: [String: Any] = [:] // the rows as the launcher first showed them

    func applicationDidFinishLaunching(_ notification: Notification) {
        opened = kept
        view.onPlay = { [unowned self] in self.play() }
        window.title = "Dead or Alive 3"
        // The Dock icon, when private/launcher-icon.png is present (fan art, so it stays untracked).
        if let icon = NSImage(contentsOf: root.appendingPathComponent("private/launcher-icon.png")) {
            NSApp.applicationIconImage = icon
        }
        window.delegate = self
        let letterbox = Letterbox(frame: view.frame)
        letterbox.addSubview(view)
        window.contentView = letterbox
        window.contentAspectRatio = view.frame.size
        window.acceptsMouseMovedEvents = true
        window.makeFirstResponder(view)
        window.center()
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
        if view.checkAtStart.index == 1 { view.update(quiet: true) }
    }

    func play() {
        do {
            try saveSettings(view.chosen, opened: opened)
        } catch {
            NSAlert(error: error).runModal()
            return
        }
        launched = true
        NSApp.terminate(nil)
    }

    // Settings hold after a plain quit too, so the game plays with them later.
    func keepSettings() {
        guard !launched else { return }
        try? saveSettings(kept, opened: opened)
    }

    // A quit keeps an untouched saved ultrawide; play saves what the row shows.
    var kept: [String: Any] {
        var kept = view.chosen
        if view.screen.index == 3, screens.firstIndex(of: screenSetting()) == nil { kept["screen"] = screenSetting() }
        return kept
    }

    // An install replaces the tools unattended, so closing or quitting waits for it; a build asks to be stopped.
    func windowShouldClose(_ sender: NSWindow) -> Bool { !view.exitBlocked() }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        view.exitBlocked() ? .terminateCancel : .terminateNow
    }

    func windowWillClose(_ notification: Notification) {
        keepSettings()
        if !launched { exit(1) }
    }

    // AppKit exits 0 after terminate, so a Dock or Cmd-Q quit would start the game.
    func applicationWillTerminate(_ notification: Notification) {
        keepSettings()
        exit(launched ? 0 : 1)
    }
}

let app = NSApplication.shared
app.setActivationPolicy(.regular)
let launcher = Launcher()
app.delegate = launcher
app.run()
exit(launcher.launched ? 0 : 1)
