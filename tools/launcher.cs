// SPDX-License-Identifier: GPL-3.0-or-later
// Windows launcher, built twice by tools/package_test.py with the C# compiler
// every Windows ships (.NET Framework 4):
//   Launcher.exe builds DOA3 from the player's disc, picks resolution,
//     anti-aliasing, widescreen, renderer, volume, the free camera and the DOAXBV swimsuit switch,
//     remembers them in private\launcher.json, then plays. An ISO, disc folder
//     or default.xbe dropped on it opens the Game page with that disc chosen.
//   DOA3.exe (PLAY_ONLY) plays with the saved settings.
// The window draws its menu over a generated beach (tools/launcher-background.jpg), laid out as in DOA2U's launcher; no retail art is used.
// Keep to C# 5: the in-box compiler knows nothing newer.
using System;
using System.Collections;
using System.Collections.Generic;
using System.Collections.Specialized;
using System.ComponentModel;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Web.Script.Serialization;
using System.Windows.Forms;

// Unsigned exes without version details score as suspicious with antivirus heuristics (#57).
[assembly: AssemblyTitle("Dead or Alive 3 PC port launcher")]
[assembly: AssemblyDescription("Builds Dead or Alive 3 from the player's own Xbox disc and starts it.")]
[assembly: AssemblyProduct("doa3-re")]
[assembly: AssemblyCompany("NoRain211")]
[assembly: AssemblyCopyright("GPL-3.0-or-later, https://github.com/NoRain211/doa3-re")]

// A version the build installed: each has its own runner folder, play folder
// (with the saves) and XBE name.
class Install
{
    public string Name, PlayDisc, Xbe, BuildDir;
    public string Runner { get { return Path.Combine(Game.Root, BuildDir, "recomp_program_runner.exe"); } }
    // The same program with the SDL_GPU presenter on Vulkan.
    public string VulkanRunner { get { return Path.Combine(Game.Root, BuildDir, "recomp_program_runner_vulkan.exe"); } }
}

static class Game
{
    public static readonly string Root = AppDomain.CurrentDomain.BaseDirectory.TrimEnd('\\');
    public static string Private(string name) { return Path.Combine(Root, "private", name); }

    static Dictionary<string, object> ReadJson(string path)
    {
        try { return new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(path)) ?? new Dictionary<string, object>(); }
        catch (Exception) { return new Dictionary<string, object>(); }
    }

    public static Dictionary<string, object> LoadSettings() { return ReadJson(Private("launcher.json")); }

    // The build records the versions it installed, most recently built last, in
    // private\build.json; a build older than that list is USA 3.0 in play-disc.
    static Dictionary<string, object> BuildRecord() { return ReadJson(Private("build.json")); }

    static Install Entry(Dictionary<string, object> record)
    {
        return new Install {
            Name = Str(record, "version", "USA 3.0"), PlayDisc = Str(record, "play_disc", "play-disc"),
            Xbe = Str(record, "xbe", "default.xbe"), BuildDir = Str(record, "build_dir", @"build\recomp-program") };
    }

    // Every version built here, most recently built last, that still has its runner
    // and its play folder.
    public static List<Install> Installed()
    {
        var record = BuildRecord();
        var installs = new List<Install>();
        object listed;
        // The serializer reads a JSON array as an ArrayList.
        if (record.TryGetValue("installed", out listed) && listed is IList)
            foreach (object each in (IList)listed)
            {
                var entry = each as Dictionary<string, object>;
                if (entry != null) installs.Add(Entry(entry));
            }
        else installs.Add(Entry(record));
        return installs.Where(i => File.Exists(i.Runner) && Directory.Exists(Private(i.PlayDisc))).ToList();
    }

    // START GAME plays the remembered version while it is installed, else the one built last.
    public static Install Chosen(Dictionary<string, object> settings)
    {
        var installs = Installed();
        string remembered = Str(settings, "version", "");
        return installs.FirstOrDefault(i => i.Name == remembered) ?? installs.LastOrDefault();
    }

    // Writes the rows changed since the launcher showed them, and returns the file's settings. The game's
    // own PC Settings page saves this file too, so the other rows, and keys without one here, stay as they are.
    public static Dictionary<string, object> SaveSettings(Dictionary<string, object> settings, Dictionary<string, object> shown)
    {
        Directory.CreateDirectory(Path.Combine(Root, "private"));
        var merged = LoadSettings();
        foreach (var setting in settings)
            if (!merged.ContainsKey(setting.Key) || !Equals(setting.Value, shown[setting.Key])) merged[setting.Key] = setting.Value;
        // UTF-8 without a byte order mark keeps a non-ASCII disc path intact.
        File.WriteAllText(Private("launcher.json"), new JavaScriptSerializer().Serialize(merged));
        return merged;
    }

    public static int Int(Dictionary<string, object> s, string key, int fallback)
    {
        object v;
        try { return s.TryGetValue(key, out v) && v != null ? Convert.ToInt32(v, CultureInfo.InvariantCulture) : fallback; }
        catch (Exception) { return fallback; }
    }

    public static bool Bool(Dictionary<string, object> s, string key, bool fallback)
    {
        object v;
        return s.TryGetValue(key, out v) && v is bool ? (bool)v : fallback;
    }

    public static string Str(Dictionary<string, object> s, string key, string fallback)
    {
        object v;
        return s.TryGetValue(key, out v) && v is string ? (string)v : fallback;
    }

    // "4:3", "16:9", "16:10" or an ultrawide "W:H"; settings saved before
    // 16:10 hold a widescreen flag.
    public static string ScreenShape(Dictionary<string, object> s)
    {
        return Str(s, "screen", Bool(s, "widescreen", false) ? "16:9" : "4:3");
    }

    // The primary screen's own shape when it is wider than 16:9 (at most the
    // runtime's 4:1), else 21:9 (2560x1080).
    public static string UltrawideShape()
    {
        var bounds = Screen.PrimaryScreen.Bounds;
        return bounds.Width * 9 > bounds.Height * 16
            ? Math.Min(bounds.Width, bounds.Height * 4) + ":" + bounds.Height : "64:27";
    }

    public static string FirstLine(string path)
    {
        if (!File.Exists(path)) return null;
        string line = File.ReadLines(path).FirstOrDefault();
        return line == null ? null : line.Trim().TrimStart('\uFEFF');
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool CreateHardLink(string link, string target, IntPtr security);
    [DllImport("user32.dll")] static extern bool AllowSetForegroundWindow(int processId);

    // A hard-linked view of the extracted disc keeps the game's cache and saves
    // (.recomp-storage) out of the source disc. The first boots fill the cache.
    // The build records the disc it built from; copies cover other drives.
    static string PlayDisc(string folder)
    {
        string disc = Private(folder);
        if (Directory.Exists(disc)) return disc;
        string source = FirstLine(Private("disc-path.txt")) ?? Private(@"imported-disc\disc");
        // Keep one trailing separator so a drive root (a mounted disc) stays D:\ rather than D:.
        source = Path.GetFullPath(source).TrimEnd('\\') + "\\";
        if (!Directory.Exists(source)) throw new IOException("The extracted disc is missing: " + source + ". Build the game again.");
        // Fill a staging folder so an interrupted copy is never taken as complete.
        string staging = disc + ".tmp";
        if (Directory.Exists(staging)) Directory.Delete(staging, true);
        foreach (string file in Directory.EnumerateFiles(source, "*", SearchOption.AllDirectories))
        {
            string relative = file.Substring(source.Length);
            if (relative.StartsWith(@".recomp-storage\", StringComparison.OrdinalIgnoreCase)) continue;
            string target = Path.Combine(staging, relative);
            Directory.CreateDirectory(Path.GetDirectoryName(target));
            if (!CreateHardLink(target, file, IntPtr.Zero)) File.Copy(file, target);
        }
        Directory.Move(staging, disc);
        return disc;
    }

    public static bool IsDoaxbvImage(string path)
    {
        string name = Path.GetFileName(path).ToLowerInvariant();
        return name.EndsWith(".iso") && (name.Contains("xtreme") || name.Contains("doax") || name.Contains("beach"));
    }
    public static bool IsDoaxbvFolder(string path)
    {
        return File.Exists(Path.Combine(path, "datahdd.afs")) && File.Exists(Path.Combine(path, "datadvd.afs"));
    }

    // None chosen: a DOAXBV .iso or extracted folder (datahdd.afs and datadvd.afs) in private\,
    // or the disc of a doaxbv-re checkout beside this one.
    static string FindDoaxbv()
    {
        string priv = Path.Combine(Root, "private");
        string sister = Path.Combine(Path.GetDirectoryName(Root) ?? Root, @"doaxbv-re\private\disc");
        var folders = new List<string>();
        if (Directory.Exists(priv))
        {
            string image = Directory.EnumerateFiles(priv, "*.iso").FirstOrDefault(IsDoaxbvImage);
            if (image != null) return image;
            foreach (string d in Directory.GetDirectories(priv)) { folders.Add(d); folders.AddRange(Directory.GetDirectories(d)); }
        }
        if (Directory.Exists(sister)) { folders.Add(sister); folders.AddRange(Directory.GetDirectories(sister)); }
        return folders.FirstOrDefault(IsDoaxbvFolder);
    }

    // The swimsuit switch: DOAXBV swimsuits built from the player's DOAXBV disc
    // (an .iso or its extracted folder), remembered in private\doaxbv-path.txt.
    static void SwimsuitEnv(StringDictionary env, Dictionary<string, object> settings)
    {
        if (string.IsNullOrEmpty(env["RECOMP_DOAXBV_DISC"]))
        {
            string chosen = FirstLine(Private("doaxbv-path.txt"));
            if (chosen == null || !(File.Exists(chosen) || Directory.Exists(chosen)))
            {
                chosen = FindDoaxbv();
                if (chosen == null) return;
                File.WriteAllText(Private("doaxbv-path.txt"), chosen);
            }
            env["RECOMP_DOAXBV_DISC"] = chosen;
        }
        string packed = Path.Combine(Root, @"recipes\doaxbv-suits.pack.gz");
        if (!File.Exists(packed)) packed = Private("doaxbv-suits.pack.gz");
        if (!File.Exists(packed)) return;
        // The runtime reads the suit recipes unpacked, so unpack once into private\.
        // Record the archive SHA-256 in a sidecar stamp so any replacement archive
        // refreshes the cache regardless of mtime.
        string pack = Private("doaxbv-suits.pack");
        string stampFile = pack + ".stamp";
        string fingerprint;
        using (var sha = System.Security.Cryptography.SHA256.Create())
        using (var fs = File.OpenRead(packed))
            fingerprint = BitConverter.ToString(sha.ComputeHash(fs)).Replace("-", "").ToLowerInvariant();
        string cached = null;
        try { if (File.Exists(stampFile)) cached = File.ReadAllText(stampFile).Trim(); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        if (!File.Exists(pack) || cached != fingerprint)
        {
            using (var input = new GZipStream(File.OpenRead(packed), CompressionMode.Decompress))
            using (var output = File.Create(pack + ".tmp"))
                input.CopyTo(output);
            File.Delete(pack);
            File.Move(pack + ".tmp", pack);
            try
            {
                File.WriteAllText(stampFile + ".tmp", fingerprint);
                File.Delete(stampFile);
                File.Move(stampFile + ".tmp", stampFile);
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        env["RECOMP_COSTUME_PACK"] = pack;
        if (Bool(settings, "swimsuit_start_favorite", false)) env["RECOMP_COSTUME_START_FAVORITE"] = "1";
    }

    // Starts the chosen version with these settings; returns why it failed, or null.
    public static string Play(Dictionary<string, object> settings)
    {
        Install install = Chosen(settings);
        if (install == null) return "The game is not built yet. Build it in Launcher.exe.";
        string runner = Bool(settings, "vulkan", false) ? install.VulkanRunner : install.Runner;
        if (!File.Exists(runner)) return "This build has no Vulkan renderer. Build the game again in Launcher.exe, or choose Direct3D 11.";
        string keymap;
        string refused = KeyMap(out keymap);
        if (refused != null) return refused;
        string disc = PlayDisc(install.PlayDisc);
        var start = new ProcessStartInfo("cmd.exe") { UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = Root };
        var env = start.EnvironmentVariables;
        if (keymap.Length > 0 && string.IsNullOrEmpty(env["RECOMP_KEYMAP"])) env["RECOMP_KEYMAP"] = keymap;
        // The runner parses these with atof, so always write a '.' decimal point.
        env["RECOMP_D3D_SCALE"] = (Int(settings, "height", 480) / 480.0).ToString(CultureInfo.InvariantCulture);
        env["RECOMP_D3D_MSAA"] = Int(settings, "msaa", 1).ToString(CultureInfo.InvariantCulture);
        env["RECOMP_D3D_SMAA"] = Bool(settings, "smaa", false) ? "1" : "0";
        string shape = ScreenShape(settings);
        env["RECOMP_D3D_WIDESCREEN"] = shape == "4:3" ? "0" : shape;
        env["RECOMP_D3D_HUD_STRETCH"] = Bool(settings, "stretch_hud", false) ? "1" : "0";
        string displayMode = Str(settings, "display_mode", "auto");
        if (displayMode == "auto") env.Remove("RECOMP_D3D_DISPLAY_MODE");
        else env["RECOMP_D3D_DISPLAY_MODE"] = displayMode;
        int fps = Int(settings, "fps", 60);
        if (fps != 60 && fps != 120 && fps != 180 && fps != 240) fps = 60;
        env["RECOMP_D3D_FPS"] = fps.ToString(CultureInfo.InvariantCulture);
        env["RECOMP_D3D_VRR"] = Bool(settings, "vrr", false) ? "1" : "0";
        env["RECOMP_D3D_WATER"] = Bool(settings, "enhanced_water", true) ? "1" : "0";
        env["RECOMP_FREE_CAMERA"] = Bool(settings, "free_camera", false) ? "1" : "0";
        env["RECOMP_AUDIO_GAIN"] = (Int(settings, "volume", 100) / 100.0).ToString(CultureInfo.InvariantCulture);
        if (Bool(settings, "swimsuits", true)) SwimsuitEnv(env, settings);
        else { env.Remove("RECOMP_DOAXBV_DISC"); env.Remove("RECOMP_COSTUME_PACK"); env.Remove("RECOMP_COSTUME_START_FAVORITE"); }
        // Test-harness settings would speed the game up or stop it after a timeout.
        env.Remove("RECOMP_UNPACED");
        env.Remove("RECOMP_WATCHDOG_MS");
        string logs = Private("play-logs");
        Directory.CreateDirectory(logs);
        string log = Path.Combine(logs, DateTime.Now.ToString("yyyyMMdd-HHmmss", CultureInfo.InvariantCulture) + ".log");
        start.Arguments = string.Format("/c \"\"{0}\" --xbe \"{1}\" 2>\"{2}\" >\"{2}.out\"\"", runner, Path.Combine(disc, install.Xbe), log);
        // The launcher holds the foreground, so let the game's window take it: an
        // unfocused game window gets no pad input from Windows.
        try { AllowSetForegroundWindow(-1); } catch (EntryPointNotFoundException) { }
        using (var game = Process.Start(start))
        {
            // A runner gone within seconds failed to start.
            if (!game.WaitForExit(5000)) return null;
        }
        string tail = "";
        try { tail = string.Join("\n", File.ReadAllLines(log).Reverse().Take(20).Reverse()); } catch (IOException) { }
        return "The game exited during startup:\n\n" + tail + "\n\nFull log: " + log;
    }

    // The pad buttons and keys private\keyboard.json may bind, as in tools/run_game.py. The codes
    // are virtual keys; F10 is a Windows system key and F11 is reserved.
    static readonly string[] KeyActions = { "up", "down", "left", "right", "start", "back", "a", "b", "x", "y", "white", "black", "ltrig", "rtrig", "l3" };

    static Dictionary<string, int> KeyCodes()
    {
        var codes = new Dictionary<string, int> { { "BACKSPACE", 0x08 }, { "TAB", 0x09 }, { "ENTER", 0x0d }, { "SHIFT", 0x10 },
            { "CTRL", 0x11 }, { "ESC", 0x1b }, { "SPACE", 0x20 }, { "LEFT", 0x25 }, { "UP", 0x26 }, { "RIGHT", 0x27 }, { "DOWN", 0x28 } };
        for (char c = 'A'; c <= 'Z'; ++c) codes[c.ToString()] = c;
        for (char c = '0'; c <= '9'; ++c) codes[c.ToString()] = c;
        for (int n = 1; n <= 12; ++n) if (n != 10 && n != 11) codes["F" + n.ToString(CultureInfo.InvariantCulture)] = 0x6f + n;
        return codes;
    }

    // private\keyboard.json, e.g. {"a": "Space"}, as RECOMP_KEYMAP's "button=hexVK,..." ("" without
    // the file); returns why the file cannot be used, or null.
    static string KeyMap(out string keymap)
    {
        keymap = "";
        string path = Private("keyboard.json");
        if (!File.Exists(path)) return null;
        object parsed;
        try { parsed = new JavaScriptSerializer().DeserializeObject(File.ReadAllText(path)); }
        catch (Exception e) { return @"private\keyboard.json is not valid JSON: " + e.Message; }
        var bindings = parsed as Dictionary<string, object>;
        if (bindings == null) return @"private\keyboard.json must be an object such as {""a"": ""Space""}";
        var codes = KeyCodes();
        var entries = new List<string>();
        foreach (var binding in bindings)
        {
            string key = binding.Value as string;
            int code;
            if (Array.IndexOf(KeyActions, binding.Key) < 0 || key == null || !codes.TryGetValue(key.ToUpperInvariant(), out code))
                return @"private\keyboard.json: cannot bind """ + binding.Key + @""" to " + new JavaScriptSerializer().Serialize(binding.Value) +
                    "; buttons are " + string.Join(", ", KeyActions) +
                    "; keys are A-Z, 0-9, F1-F9, F12, Up, Down, Left, Right, Enter, Backspace, Space, Tab, Shift, Ctrl and Esc";
            entries.Add(binding.Key + "=" + code.ToString("x", CultureInfo.InvariantCulture));
        }
        keymap = string.Join(",", entries);
        return null;
    }
}

// Xbox controllers through XInput.
static class Pad
{
    [StructLayout(LayoutKind.Sequential)]
    struct State { public uint Packet; public ushort Buttons; public byte LT, RT; public short LX, LY, RX, RY; }
    [DllImport("xinput1_4.dll")] static extern int XInputGetState(int user, out State state);
    // Buttons of every connected controller, with the left stick folded into the D-pad bits.
    public static int Buttons()
    {
        int all = 0;
        for (int i = 0; i < 4; i++)
        {
            State s;
            if (XInputGetState(i, out s) != 0) continue;
            int b = s.Buttons;
            if (s.LY > 16000) b |= 1;
            if (s.LY < -16000) b |= 2;
            if (s.LX < -16000) b |= 4;
            if (s.LX > 16000) b |= 8;
            all |= b;
        }
        return all;
    }
}

// Gamepads (Xbox, PlayStation, Switch, etc.) through SDL3.dll beside the launcher.
// Reads buttons/axes directly so PlayStation controllers work natively without an XInput wrapper.
static class SdlPad
{
    // SDL_INIT_GAMEPAD, and SDL_GamepadType's PS3, PS4 and PS5 values (SDL_gamepad.h).
    const uint InitGamepad = 0x2000;
    const int TypePs3 = 4, TypePs4 = 5, TypePs5 = 6;
    // SDL_GamepadButton enum values (SDL_gamepad.h).
    const int BtnSouth = 0, BtnEast = 1, BtnWest = 2, BtnNorth = 3, BtnBack = 4, BtnStart = 6;
    const int BtnLeftShoulder = 9, BtnRightShoulder = 10;
    const int BtnDpadUp = 11, BtnDpadDown = 12, BtnDpadLeft = 13, BtnDpadRight = 14;
    // SDL_GamepadAxis enum values.
    const int AxisLeftX = 0, AxisLeftY = 1;

    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    static extern bool SDL_Init(uint flags);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern IntPtr SDL_GetGamepads(out int count);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern int SDL_GetGamepadTypeForID(int instanceId);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern IntPtr SDL_OpenGamepad(int instanceId);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern void SDL_CloseGamepad(IntPtr gamepad);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    static extern bool SDL_GetGamepadButton(IntPtr gamepad, int button);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern short SDL_GetGamepadAxis(IntPtr gamepad, int axis);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern void SDL_free(IntPtr memory);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern void SDL_UpdateGamepads();
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr LoadLibraryEx(string path, IntPtr file, uint flags);

    // LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32: SDL3.dll and what it imports come
    // from this launcher's folder and System32, never the current directory or PATH.
    static readonly bool Loaded = LoadLibraryEx(Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "SDL3.dll"),
        IntPtr.Zero, 0x00000100 | 0x00000800) != IntPtr.Zero;
    static bool started, broken;
    static readonly Dictionary<int, IntPtr> OpenPads = new Dictionary<int, IntPtr>();

    static bool EnsureStarted()
    {
        if (!Loaded || broken) return false;
        if (!started)
        {
            try { started = SDL_Init(InitGamepad); }
            catch (DllNotFoundException) { broken = true; return false; }
            catch (EntryPointNotFoundException) { broken = true; return false; }
        }
        return started;
    }

    // Polls SDL3 gamepads, keeping open handles synced with hotplugged/removed devices.
    // Returns button bitmask using XInput bit positions, plus whether any PlayStation pad is present.
    public static bool Poll(out int buttons, out bool playstation)
    {
        buttons = 0;
        playstation = false;
        if (!EnsureStarted()) return false;
        try
        {
            SDL_UpdateGamepads();
            int count;
            IntPtr ids = SDL_GetGamepads(out count);
            var current = new HashSet<int>();
            if (ids != IntPtr.Zero)
            {
                try
                {
                    for (int i = 0; i < count; i++)
                    {
                        int id = Marshal.ReadInt32(ids, i * sizeof(int));
                        current.Add(id);
                        int type = SDL_GetGamepadTypeForID(id);
                        if (type == TypePs3 || type == TypePs4 || type == TypePs5) playstation = true;
                        if (!OpenPads.ContainsKey(id))
                        {
                            IntPtr handle = SDL_OpenGamepad(id);
                            if (handle != IntPtr.Zero) OpenPads[id] = handle;
                        }
                    }
                }
                finally { SDL_free(ids); }
            }
            var removed = OpenPads.Keys.Where(k => !current.Contains(k)).ToList();
            foreach (int id in removed) { SDL_CloseGamepad(OpenPads[id]); OpenPads.Remove(id); }
            foreach (IntPtr pad in OpenPads.Values)
            {
                int b = 0;
                short lx = SDL_GetGamepadAxis(pad, AxisLeftX);
                short ly = SDL_GetGamepadAxis(pad, AxisLeftY);
                if (SDL_GetGamepadButton(pad, BtnDpadUp) || ly < -16000) b |= 0x1;
                if (SDL_GetGamepadButton(pad, BtnDpadDown) || ly > 16000) b |= 0x2;
                if (SDL_GetGamepadButton(pad, BtnDpadLeft) || lx < -16000) b |= 0x4;
                if (SDL_GetGamepadButton(pad, BtnDpadRight) || lx > 16000) b |= 0x8;
                if (SDL_GetGamepadButton(pad, BtnStart)) b |= 0x10;
                if (SDL_GetGamepadButton(pad, BtnBack)) b |= 0x20;
                if (SDL_GetGamepadButton(pad, BtnLeftShoulder)) b |= 0x100;
                if (SDL_GetGamepadButton(pad, BtnRightShoulder)) b |= 0x200;
                if (SDL_GetGamepadButton(pad, BtnSouth)) b |= 0x1000;
                if (SDL_GetGamepadButton(pad, BtnEast)) b |= 0x2000;
                if (SDL_GetGamepadButton(pad, BtnWest)) b |= 0x4000;
                if (SDL_GetGamepadButton(pad, BtnNorth)) b |= 0x8000;
                buttons |= b;
            }
            return true;
        }
        catch (DllNotFoundException) { broken = true; return false; }
        catch (EntryPointNotFoundException) { broken = true; return false; }
    }

    public static void Shutdown()
    {
        if (!started || broken) return;
        try
        {
            foreach (IntPtr pad in OpenPads.Values) SDL_CloseGamepad(pad);
            OpenPads.Clear();
        }
        catch (Exception) { }
    }
}

class Row
{
    // Section starts a titled group above the row; Detail is an action row's state beside its button.
    public string Label, Info, Action, Section, Detail;
    public string[] Names;
    public int Index, Default;
    public bool IsToggle;
}

class Page
{
    public string Name, Info;
    public Row[] Rows;
    public bool HasDefaults;
}

// The Updates page lives in tools/launcher_update.cs.
partial class LauncherForm : Form
{
    static readonly int[] Heights = { 480, 720, 1080, 1440, 2160 };
    static readonly int[] Samples = { 1, 2, 4, 8 };
    static readonly string[] Screens = { "4:3", "16:9", "16:10", "Ultrawide" };
    static readonly string[] DisplayModes = { "auto", "windowed", "borderless", "fullscreen" };
    static readonly int[] FrameRates = { 60, 120, 180, 240 };
    static readonly int[] Volumes = { 0, 25, 50, 75, 100 };
    // Game's rows: Start Game, Version, DOA3 Disc, Movies, Build.
    const int GamePage = 0, UpdatePage = 4, GameDiscRow = 2, GameBuildRow = 4;
    const string DiscordUrl = "https://discord.gg/dUdgUF4A";
    // The Discord mark in a 24-unit box: one outline of cubic Bezier segments, the eyes cut out below.
    static readonly float[] DiscordOutline = {
        20.32f, 4.37f, 18.8f, 3.66f, 17.15f, 3.14f, 15.43f, 2.85f, 15.2f, 3.2f, 14.97f, 3.7f, 14.74f, 4.14f,
        12.9f, 3.86f, 11.06f, 3.86f, 9.25f, 4.14f, 9.08f, 3.75f, 8.84f, 3.27f, 8.63f, 2.89f,
        6.9f, 3.18f, 5.26f, 3.7f, 3.67f, 4.4f, 0.53f, 9.05f, -0.32f, 13.58f, 0.1f, 18.06f,
        2.18f, 19.62f, 4.17f, 20.53f, 6.12f, 21.14f, 6.6f, 20.5f, 7.05f, 19.83f, 7.43f, 19.12f,
        6.78f, 18.87f, 6.15f, 18.57f, 5.55f, 18.23f, 5.68f, 18.1f, 5.82f, 17.9f, 5.95f, 17.7f,
        9.88f, 19.5f, 14.13f, 19.5f, 18.01f, 17.7f, 18.13f, 17.9f, 18.26f, 18.1f, 18.45f, 18.23f,
        17.85f, 18.57f, 17.22f, 18.87f, 16.58f, 19.12f, 16.94f, 19.82f, 17.35f, 20.48f, 17.8f, 21.12f,
        19.76f, 20.51f, 21.75f, 19.6f, 23.8f, 18.09f, 24.3f, 12.9f, 22.96f, 8.4f, 20.32f, 4.37f };
    // Sidebar and grouped rows on a 960x540 scene, scaled to the monitor's DPI and to fullscreen.
    const int W = 960, H = 540, TopH = 38, RailW = 208;
    const int ContentX = RailW + 28, ContentRight = W - 28, ContentW = ContentRight - ContentX;
    // The hero card is as tall as Game's five rows leave room for.
    const int HeaderY = TopH + 14, ListTopY = TopH + 62, GameHeroH = 188, GameListTopY = HeaderY + GameHeroH + 16;
    const int FooterY = H - 52, FooterH = 52, TaskBarH = 30, TaskBarY = FooterY - TaskBarH - 8;
    const int RowH = 32, RowGap = 2, GameRowH = 42, SectionH = 22, SectionGap = 8;

    readonly Row resolution, msaa, smaa, screen, hud, displayModeRow, frameRate, vrrRow, water, renderer, volume, freeCamera, swimsuits, startFavorite, chooseDisc, chooseGame, movies, chooseVersion, updateRow, checkAtStart;
    readonly Page[] pages;
    // The menu cursor picks a page, the row cursor a row on it; focus is on that row, or on the rail when not inPage.
    int menu, row;
    float scroll, maxScroll;
    bool inPage = true;
    int hoverCap = -1, hoverTab = -1, hoverRow = -1, hoverSeg = -1;
    bool hoverCancel, hoverPlay, hoverReset, hoverDiscord;
    // Reset Defaults takes a second press within a few seconds, so one misclick never wipes a page.
    int resetArmedPage = -1;
    DateTime resetArmedUntil = DateTime.MinValue;
    // A notice (a refused action, a result) replaces the information text until the next input;
    // a build's progress has its own strip.
    string notice, taskProgress;
    string gameSource;
    bool hasSource; // a DOA3 disc is chosen, or one was already extracted
    // The saved pick, kept while no version is installed.
    string savedVersion;
    readonly string savedShape; // a saved ultrawide "W:H", or null
    // The versions built here, most recently built last, as Game's Version row
    // lists them and private\launcher.json remembers the pick.
    List<Install> versions = new List<Install>();
    Process build;
    DateTime buildStart;
    readonly string buildLog = Game.Private("build.log");
    readonly string doaxbvFile = Game.Private("doaxbv-path.txt");
    readonly Timer timer = new Timer { Interval = 500 };
    readonly Timer padTimer = new Timer { Interval = 16 };
    int padHeld, padDirX, padDirY;
    DateTime padRepeat = DateTime.MaxValue;
    // The hints follow the last input used: keyboard and mouse, or an Xbox or PlayStation pad.
    bool gamepadMode, playstationPad;
    Point? drag;
    RectangleF[] tabs, rowRects = new RectangleF[0];
    RectangleF[][] segRects = new RectangleF[0][];
    RectangleF discord, cancelBtn, playBtn, resetBtn;
    // Caption buttons at the right of the top bar: minimize, fullscreen, close.
    RectangleF[] caps;
    // Fullscreen fills the screen with the scene scaled up, centred on black.
    bool fullscreen;
    Rectangle restoreBounds;
    // The window snaps fullscreen at once (without the pixel copy that would
    // park the old frame in the corner) and the scene zooms into place; easing
    // the bounds themselves fights the DWM's resize throttling near full size.
    readonly Timer animTimer = new Timer { Interval = 16 };
    DateTime animStart;
    float sceneScale = 1, animFrom, animTo;
    bool animMax;
    const int AnimMs = 200;

    [DllImport("user32.dll")]
    static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
    // SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOOWNERZORDER.
    void MoveWindowNoCopy(Rectangle r)
    {
        SetWindowPos(Handle, IntPtr.Zero, r.X, r.Y, r.Width, r.Height, 0x0004 | 0x0010 | 0x0100 | 0x0200);
    }

    readonly Bitmap background = new Bitmap(W, H);
    readonly Bitmap animFrame = new Bitmap(W, H);
    readonly Font titleFont = new Font("Segoe UI", 20, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font sectionFont = new Font("Segoe UI", 11.5f, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font rowFont = new Font("Segoe UI", 13.5f, FontStyle.Regular, GraphicsUnit.Pixel);
    readonly Font rowBoldFont = new Font("Segoe UI", 13.5f, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font ctrlFont = new Font("Segoe UI", 12, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font metaFont = new Font("Segoe UI", 12, FontStyle.Regular, GraphicsUnit.Pixel);
    readonly Font ctaFont = new Font("Segoe UI", 14, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font smallFont = new Font("Segoe UI", 11, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font logoFont = new Font("Arial Black", 26, FontStyle.Italic, GraphicsUnit.Pixel);
    readonly Font bigFont = new Font("Arial Black", 48, FontStyle.Italic, GraphicsUnit.Pixel);
    readonly StringFormat far = new StringFormat { Alignment = StringAlignment.Far, LineAlignment = StringAlignment.Center, FormatFlags = StringFormatFlags.NoWrap, Trimming = StringTrimming.EllipsisCharacter };
    readonly StringFormat near = new StringFormat { Alignment = StringAlignment.Near, LineAlignment = StringAlignment.Center, FormatFlags = StringFormatFlags.NoWrap, Trimming = StringTrimming.EllipsisCharacter };
    readonly StringFormat center = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center, FormatFlags = StringFormatFlags.NoWrap };
    readonly StringFormat wrap = new StringFormat { LineAlignment = StringAlignment.Center, Trimming = StringTrimming.EllipsisWord, FormatFlags = StringFormatFlags.LineLimit };

    static int Nearest(int h) { return Math.Max(0, Heights.Count(x => x <= h) - 1); }
    static Row Toggle(string label, string info, bool on, int fallback)
    {
        return new Row { Label = label, Info = info, Names = new[] { "Off", "On" }, Index = on ? 1 : 0, Default = fallback, IsToggle = true };
    }

    public LauncherForm(string disc)
    {
        var settings = Game.LoadSettings();
        int screenHeight = Screen.PrimaryScreen.Bounds.Height;
        resolution = new Row { Label = "Resolution", Section = "Display", Info = "Sets the render resolution. 480p opens in a window",
            Names = Heights.Select(h => h + "p").ToArray(), Index = Nearest(Game.Int(settings, "height", screenHeight)), Default = Nearest(screenHeight) };
        msaa = new Row { Label = "MSAA", Section = "Image Quality", Info = "Smooths polygon edges with multisampling", Names = new[] { "Off", "2x", "4x", "8x" },
            Index = Math.Max(0, Array.IndexOf(Samples, Game.Int(settings, "msaa", 1))) };
        smaa = Toggle("SMAA", "Smooths edges with a post-process filter", Game.Bool(settings, "smaa", false), 0);
        int savedScreen = Array.IndexOf(Screens, Game.ScreenShape(settings)); // -1: an ultrawide "W:H"
        screen = new Row { Label = "Screen", Info = "Wider 3D view. The HUD row shapes the HUD and menus", Names = Screens,
            Index = savedScreen >= 0 ? savedScreen : 3 };
        savedShape = savedScreen >= 0 ? null : Game.ScreenShape(settings);
        hud = new Row { Label = "HUD", Info = "On a wide screen, the HUD and menus keep 4:3 or stretch as on the Xbox",
            Names = new[] { "4:3", "Stretched" }, Index = Game.Bool(settings, "stretch_hud", false) ? 1 : 0 };
        displayModeRow = new Row { Label = "Display Mode", Info = "A window, borderless, or exclusive fullscreen. Auto keeps the window's own rule",
            Names = new[] { "Auto", "Windowed", "Borderless", "Fullscreen" },
            Index = Math.Max(0, Array.IndexOf(DisplayModes, Game.Str(settings, "display_mode", "auto"))) };
        frameRate = new Row { Label = "Frame Rate", Info = "Interpolates display frames past 60 Hz while game logic stays at 60 Hz",
            Names = FrameRates.Select(f => f + " fps").ToArray(),
            Index = Math.Max(0, Array.IndexOf(FrameRates, Game.Int(settings, "fps", 60))) };
        vrrRow = Toggle("Variable Refresh", "For G-SYNC and FreeSync displays", Game.Bool(settings, "vrr", false), 0);
        water = new Row { Label = "Water", Info = "The beach, the forest stream and wet floors. Original is the Xbox look",
            Names = new[] { "Original", "Enhanced" }, Index = Game.Bool(settings, "enhanced_water", true) ? 1 : 0, Default = 1 };
        renderer = new Row { Label = "Renderer", Info = "Vulkan may stutter less on some GPUs. SMAA needs Direct3D 11",
            Names = new[] { "Direct3D 11", "Vulkan" }, Index = Game.Bool(settings, "vulkan", false) ? 1 : 0 };
        int savedVolume = Array.IndexOf(Volumes, Game.Int(settings, "volume", 100));
        volume = new Row { Label = "Volume", Section = "Sound", Info = "Sets the master volume", Names = Volumes.Select(v => v + "%").ToArray(),
            Index = savedVolume < 0 ? Volumes.Length - 1 : savedVolume, Default = Volumes.Length - 1 };
        // In a fight: click L3, then LB / LT (Player 1) or RB / RT (Player 2); X or B marks a favorite.
        freeCamera = Toggle("Free Camera", "In game, F1 or a right-stick click flies the camera", Game.Bool(settings, "free_camera", false), 0);
        freeCamera.Section = "Camera";
        swimsuits = Toggle("Swimsuits", "In a fight, click L3: LB / LT P1, RB / RT P2, X / B favorite, Y favorites only", Game.Bool(settings, "swimsuits", true), 1);
        swimsuits.Section = "Costumes";
        startFavorite = Toggle("Start In Favorite", "Each fighter starts in her first favorite (L3 + X / B)", Game.Bool(settings, "swimsuit_start_favorite", false), 0);
        chooseDisc = new Row { Label = "DOAXBV Disc", Info = DiscName(), Action = "disc" };
        object source;
        gameSource = settings.TryGetValue("game_source", out source) ? source as string : null;
        chooseGame = new Row { Label = "DOA3 Disc", Info = "Choose or drop your DOA3 disc: an .iso, its extracted folder, or default.xbe", Action = "game" };
        RefreshSource();
        movies = Toggle("Movies", "Off saves 3.4 GB; the game then skips every movie", Game.Bool(settings, "movies", true), 1);
        chooseVersion = new Row { Label = "Version", Info = "The version Start Game plays; each keeps its own saves" };
        savedVersion = Game.Str(settings, "version", "");
        RefreshVersions(savedVersion);
        var buildRow = new Row { Label = "Build", Info = "Lifts and compiles the game; takes 10-20 minutes", Action = "build" };
        updateRow = new Row { Label = "Update", Section = "Release Updates", Action = "update" };
        checkAtStart = Toggle("Check At Start", "Looks for a newer release when the launcher opens", Game.Bool(settings, "check_updates", true), 1);
        pages = new[] {
            new Page { Name = "Game", Info = BuildStatus(), Rows = new[] {
                new Row { Label = "Start Game", Info = PlayInfo(), Action = "play" }, chooseVersion, chooseGame, movies, buildRow } },
            new Page { Name = "Video", HasDefaults = true, Info = "Resolution, display mode, frame rate, screen shape, renderer and anti-aliasing",
                Rows = new[] { resolution, displayModeRow, frameRate, vrrRow, screen, hud, renderer, msaa, smaa, water } },
            new Page { Name = "Audio", HasDefaults = true, Info = "The master volume", Rows = new[] { volume } },
            new Page { Name = "Gameplay", HasDefaults = true, Info = "In game, F4 (pad: hold Back, press Start) opens PC Settings",
                Rows = new[] { freeCamera, swimsuits, startFavorite, chooseDisc } },
            new Page { Name = "Updates", HasDefaults = true, Rows = new[] { updateRow, checkAtStart } },
        };
        RefreshUpdate();
        row = versions.Count > 0 ? 0 : GameDiscRow;

        Text = "Dead or Alive 3";
        // The exe's own icon, when the build embedded private\launcher-icon.ico, also marks the window and taskbar.
        // .NET Framework refuses a network-share path; the window then keeps the default icon.
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); }
        catch (ArgumentException) { }
        FormBorderStyle = FormBorderStyle.None;
        StartPosition = FormStartPosition.CenterScreen;
        KeyPreview = true;
        BackColor = Color.Black;
        ClientSize = InitialWindowSize();
        DoubleBuffered = true;
        AllowDrop = true;
        DrawBackground();
        timer.Tick += delegate { BuildTick(); };
        padTimer.Tick += delegate { PadTick(); };
        animTimer.Tick += delegate { AnimTick(); };
        // Buttons already down at start (the press that opened the launcher) wait for a release.
        padHeld = ReadPadButtons();
        padTimer.Start();
        shown = Kept();
        if (disc != null && DiscPath(disc) != null) UseDisc(disc);
    }

    static Size InitialWindowSize()
    {
        float dpiScale;
        using (Graphics g = Graphics.FromHwnd(IntPtr.Zero)) dpiScale = g.DpiX / 96f;
        Rectangle work = Screen.PrimaryScreen.WorkingArea;
        float fits = Math.Min(work.Width * 0.92f / W, work.Height * 0.92f / H);
        float s = Math.Max(1f, Math.Min(dpiScale, fits));
        return new Size((int)Math.Round(W * s), (int)Math.Round(H * s));
    }

    void UpdateSceneScale()
    {
        sceneScale = Math.Max(0.25f, Math.Min(ClientSize.Width / (float)W, ClientSize.Height / (float)H));
    }

    bool Built { get { return versions.Count > 0; } }
    // A build or an update's install; both show the progress strip, and only a build can be cancelled.
    bool Busy { get { return build != null || Installing; } }
    int ListStartY { get { return menu == GamePage ? GameListTopY : ListTopY; } }
    int ListBottom { get { return Busy ? TaskBarY - 6 : FooterY - 8; } }
    int CurrentRowH { get { return menu == GamePage ? GameRowH : RowH; } }

    // Each row's top within the list, sections included; returns the list's height.
    float RowTops(out float[] tops)
    {
        tops = new float[Rows.Length];
        float y = 0;
        for (int i = 0; i < Rows.Length; i++)
        {
            if (Rows[i].Section != null) y += (i > 0 ? SectionGap : 0) + SectionH;
            tops[i] = y;
            y += CurrentRowH + RowGap;
        }
        return y - RowGap;
    }

    // Keeps the scroll within the list, and with reveal the focused row (and its section title) in view.
    void ClampScroll(bool reveal)
    {
        float[] tops;
        float view = ListBottom - ListStartY;
        maxScroll = Math.Max(0, RowTops(out tops) - view);
        if (reveal)
        {
            float top = tops[row] - (Rows[row].Section != null ? SectionH : 0), bottom = tops[row] + CurrentRowH;
            scroll = Math.Max(Math.Min(scroll, top), bottom - view);
        }
        scroll = Math.Max(0, Math.Min(scroll, maxScroll));
    }

    string DiscName()
    {
        string path = Game.FirstLine(doaxbvFile);
        return path != null ? "Disc: " + Path.GetFileName(path.TrimEnd('\\')) : @"Found at start in private\ or doaxbv-re; or choose or drop it here";
    }
    // Whether a disc was already extracted (private\imported-disc*\receipt.json).
    static bool Extracted()
    {
        string priv = Path.Combine(Game.Root, "private");
        return Directory.Exists(priv) && Directory.GetDirectories(priv, "imported-disc*").Any(d => File.Exists(Path.Combine(d, "receipt.json")));
    }
    void RefreshSource()
    {
        bool chosen = !string.IsNullOrEmpty(gameSource);
        hasSource = chosen || Extracted();
        chooseGame.Detail = chosen ? Path.GetFileName(gameSource.TrimEnd('\\')) : hasSource ? "Already extracted" : "No disc chosen";
    }
    string BuildStatus()
    {
        string names = VersionNames();
        return names != null ? "Installed: " + names + ". Build again after an update or for another disc" : "Not built yet: choose your DOA3 disc (Japan 3.1, USA or Europe), then Build";
    }
    // Every installed version, most recently built last; null without one.
    string VersionNames() { return versions.Count > 0 ? string.Join(", ", versions.Select(v => v.Name)) : null; }
    // The version row's pick, saved as private\launcher.json's "version".
    string ChosenName { get { return versions.Count > 0 ? chooseVersion.Names[chooseVersion.Index] : null; } }
    Install Chosen { get { return versions.Count > 0 ? versions[Math.Min(chooseVersion.Index, versions.Count - 1)] : null; } }

    // The versions installed now, and the row that picks one: the remembered choice
    // while it is installed, else the one built last.
    void RefreshVersions(string remember)
    {
        versions = Game.Installed();
        // Before a build the row shows None, a value, rather than a button that does nothing.
        chooseVersion.Names = versions.Count > 0 ? versions.Select(v => v.Name).ToArray() : new[] { "None" };
        int index = versions.FindIndex(v => v.Name == remember);
        chooseVersion.Index = index >= 0 ? index : Math.Max(versions.Count - 1, 0);
    }

    string PlayInfo()
    {
        if (Chosen == null) return "Saves these settings and starts the game";
        return "Starts Dead or Alive 3 " + Chosen.Name + " with these settings";
    }

    public Dictionary<string, object> Settings()
    {
        return new Dictionary<string, object> {
            { "height", Heights[resolution.Index] }, { "msaa", Samples[msaa.Index] }, { "smaa", smaa.Index == 1 },
            { "screen", screen.Index == 3 ? Game.UltrawideShape() : Screens[screen.Index] },
            { "stretch_hud", hud.Index == 1 },
            { "display_mode", DisplayModes[displayModeRow.Index] },
            { "fps", FrameRates[frameRate.Index] },
            { "vrr", vrrRow.Index == 1 },
            { "enhanced_water", water.Index == 1 },
            { "vulkan", renderer.Index == 1 },
            { "volume", Volumes[volume.Index] },
            { "free_camera", freeCamera.Index == 1 },
            { "swimsuits", swimsuits.Index == 1 }, { "swimsuit_start_favorite", startFavorite.Index == 1 },
            { "game_source", gameSource }, { "movies", movies.Index == 1 }, { "check_updates", checkAtStart.Index == 1 },
            { "version", ChosenName ?? savedVersion } };
    }

    static Color Rgb(int r, int g, int b, int a = 255) { return Color.FromArgb(a, r, g, b); }
    string Verb(string action)
    {
        return action == "play" ? "Launch" : action == "build" ? "Build"
            : action == "update" ? (work != UpdateWork.Idle ? "Working..." : pending ? "Install" : "Check") : "Choose Disc";
    }

    // The generated beach stays a loose file: a large compressed
    // resource makes antivirus heuristics read the exe as packed (#57).
    void DrawBackground()
    {
        string file = Path.Combine(Game.Root, @"tools\launcher-background.jpg");
        using (var bg = Graphics.FromImage(background))
        {
            bg.InterpolationMode = InterpolationMode.HighQualityBicubic;
            bg.Clear(Rgb(16, 13, 12));
            if (File.Exists(file)) using (var image = Image.FromFile(file)) bg.DrawImage(image, 0, 0, W, H);
        }
    }

    // Brushed silver, as on the title logo. Caller disposes the returned brush.
    static LinearGradientBrush Chrome(float y, float h)
    {
        var brush = new LinearGradientBrush(new RectangleF(0, y, 10, h), Color.White, Color.Gray, 90f);
        brush.InterpolationColors = new ColorBlend {
            Colors = new[] { Rgb(251, 251, 249), Rgb(212, 215, 216), Rgb(138, 143, 146), Rgb(201, 204, 204), Rgb(240, 240, 238) },
            Positions = new[] { 0f, .38f, .52f, .7f, 1f } };
        return brush;
    }

    static void Shadowed(Graphics g, string text, Font font, Brush brush, RectangleF rect, StringFormat format, int d)
    {
        using (var shadow = new SolidBrush(Rgb(20, 14, 10, 230)))
            g.DrawString(text, font, shadow, new RectangleF(rect.X + d, rect.Y + d, rect.Width, rect.Height), format);
        g.DrawString(text, font, brush, rect, format);
    }

    static GraphicsPath RoundedRect(float x, float y, float w, float h, float r)
    {
        float d = Math.Min(r * 2f, Math.Min(w, h));
        var path = new GraphicsPath();
        if (d <= 0.5f) { path.AddRectangle(new RectangleF(x, y, w, h)); return path; }
        path.AddArc(x, y, d, d, 180, 90);
        path.AddArc(x + w - d, y, d, d, 270, 90);
        path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
        path.AddArc(x, y + h - d, d, d, 90, 90);
        path.CloseFigure();
        return path;
    }

    static GraphicsPath Pill(float x, float y, float w, float h)
    {
        return RoundedRect(x, y, w, h, h / 2f);
    }

    static GraphicsPath DiscordLogo(float x, float y, float size)
    {
        var points = new PointF[DiscordOutline.Length / 2];
        for (int i = 0; i < points.Length; i++) points[i] = new PointF(DiscordOutline[2 * i], DiscordOutline[2 * i + 1]);
        var path = new GraphicsPath(FillMode.Alternate);
        path.AddBeziers(points);
        path.CloseFigure();
        path.AddEllipse(5.86f, 10.49f, 4.32f, 4.84f);
        path.AddEllipse(13.83f, 10.49f, 4.32f, 4.84f);
        using (var m = new Matrix(size / 24, 0, 0, size / 24, x, y))
            path.Transform(m);
        return path;
    }

    void OpenDiscord()
    {
        try { Process.Start(DiscordUrl); }
        catch (Win32Exception) { notice = "No browser opened; visit " + DiscordUrl; }
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
        // Plain Bilinear upscaling is a slow GDI+ path (~250ms a frame at 2.7x); this one is not.
        g.InterpolationMode = InterpolationMode.HighQualityBilinear;
        if (animTimer.Enabled)
        {
            g.DrawImage(animFrame, (ClientSize.Width - W * sceneScale) / 2f, (ClientSize.Height - H * sceneScale) / 2f, W * sceneScale, H * sceneScale);
            return;
        }
        if (ClientSize.Width != W || ClientSize.Height != H)
        {
            g.TranslateTransform((ClientSize.Width - W * sceneScale) / 2f, (ClientSize.Height - H * sceneScale) / 2f);
            g.ScaleTransform(sceneScale, sceneScale);
        }
        PaintScene(g, true);
    }

    void PaintScene(Graphics g, bool updateHitBoxes)
    {
        Color gold = Rgb(229, 181, 123), goldHover = Rgb(240, 198, 145);
        Color ink = Rgb(243, 236, 228), inkSoft = Rgb(206, 196, 187), muted = Rgb(158, 147, 137), darkInk = Rgb(26, 19, 13);
        Color readyDot = Rgb(107, 203, 139), danger = Rgb(201, 77, 69), dangerHover = Rgb(222, 95, 86);

        // Softened atmospheric backdrop across the right workspace.
        g.DrawImage(background, 0, 0);
        using (var scrim = new LinearGradientBrush(new Rectangle(RailW, 0, W - RailW, H), Rgb(16, 13, 12, 236), Rgb(16, 13, 12, 212), 0f))
            g.FillRectangle(scrim, RailW, TopH, W - RailW, H - TopH);

        using (var inkBrush = new SolidBrush(ink))
        using (var softBrush = new SolidBrush(inkSoft))
        using (var mutedBrush = new SolidBrush(muted))
        using (var darkBrush = new SolidBrush(darkInk))
        using (var goldBrush = new SolidBrush(gold))
        using (var hairline = new Pen(Rgb(255, 255, 255, 18)))
        {
            // Left navigation rail.
            using (var railBg = new SolidBrush(Rgb(18, 15, 14, 248)))
                g.FillRectangle(railBg, 0, TopH, RailW, H - TopH);
            g.DrawLine(hairline, RailW, TopH, RailW, H);

            // Top window header bar.
            using (var topBg = new SolidBrush(Rgb(14, 12, 11, 248)))
                g.FillRectangle(topBg, 0, 0, W, TopH);
            g.DrawLine(hairline, 0, TopH, W, TopH);

            // Quiet brand wordmark + status indicator on the left of the header bar.
            string brand = "DEAD OR ALIVE 3";
            float brandW = g.MeasureString(brand, smallFont).Width;
            g.DrawString(brand, smallFont, softBrush, new RectangleF(18, 0, brandW + 4, TopH), near);
            float dotX = 18 + brandW + 14;
            using (var dotBrush = new SolidBrush(pending || !Built ? gold : readyDot))
                g.FillEllipse(dotBrush, dotX, TopH / 2f - 3.5f, 7, 7);
            string statusLabel = !Built ? "Not built yet" : pending ? "Update available" : "Ready to play";
            g.DrawString(statusLabel, metaFont, mutedBrush, new RectangleF(dotX + 12, 0, 220, TopH), near);

            // Minimal ghost window controls (minimize, fullscreen/restore, close).
            var newCaps = new RectangleF[3];
            float cx = W - 12;
            for (int c = 2; c >= 0; c--)
            {
                cx -= 34;
                if (c < 2) cx -= 4;
                newCaps[c] = new RectangleF(cx, 7, 34, 24);
                if (hoverCap == c)
                {
                    using (var p = RoundedRect(newCaps[c].X, newCaps[c].Y, newCaps[c].Width, newCaps[c].Height, 5))
                    using (var hb = new SolidBrush(c == 2 ? danger : Rgb(255, 255, 255, 24)))
                        g.FillPath(hb, p);
                }
                Color iconCol = hoverCap == c ? Color.White : inkSoft;
                using (var pen = new Pen(iconCol, 1.5f) { StartCap = LineCap.Round, EndCap = LineCap.Round })
                {
                    float px = newCaps[c].X + newCaps[c].Width / 2f, py = newCaps[c].Y + newCaps[c].Height / 2f;
                    if (c == 0) g.DrawLine(pen, px - 5, py + 3, px + 5, py + 3);
                    else if (c == 2) { g.DrawLine(pen, px - 4, py - 4, px + 4, py + 4); g.DrawLine(pen, px - 4, py + 4, px + 4, py - 4); }
                    else if (!fullscreen) g.DrawRectangle(pen, px - 4.5f, py - 4.5f, 9, 9);
                    else
                    {
                        g.DrawRectangle(pen, px - 5, py - 2.5f, 7.5f, 7.5f);
                        g.DrawLines(pen, new[] { new PointF(px - 2.5f, py - 2.5f), new PointF(px - 2.5f, py - 5), new PointF(px + 5, py - 5), new PointF(px + 5, py + 2.5f), new PointF(px + 2.5f, py + 2.5f) });
                    }
                }
            }
            if (updateHitBoxes) caps = newCaps;

            // Left navigation items.
            var newTabs = new RectangleF[pages.Length];
            float ny = TopH + 16;
            for (int m = 0; m < pages.Length; m++)
            {
                var nr = new RectangleF(12, ny, RailW - 24, 38);
                newTabs[m] = nr;
                bool active = m == menu;
                bool hovered = m == hoverTab;
                if (active)
                {
                    using (var p = RoundedRect(nr.X, nr.Y, nr.Width, nr.Height, 7))
                    using (var bg = new SolidBrush(inPage ? Rgb(229, 181, 123, 28) : Rgb(229, 181, 123, 52)))
                    using (var border = new Pen(inPage ? Rgb(229, 181, 123, 75) : gold, 1.25f))
                    {
                        g.FillPath(bg, p);
                        g.DrawPath(border, p);
                    }
                }
                else if (hovered)
                {
                    using (var p = RoundedRect(nr.X, nr.Y, nr.Width, nr.Height, 7))
                    using (var bg = new SolidBrush(Rgb(255, 255, 255, 14)))
                        g.FillPath(bg, p);
                }
                using (var tb = new SolidBrush(active ? ink : (hovered ? ink : inkSoft)))
                    g.DrawString(pages[m].Name, active ? rowBoldFont : rowFont, tb, new RectangleF(nr.X + 14, nr.Y, nr.Width - 36, nr.Height), near);
                if (active) g.FillEllipse(goldBrush, nr.Right - 18, nr.Y + nr.Height / 2f - 3, 6, 6);
                else if (m == UpdatePage && pending) g.FillEllipse(goldBrush, nr.Right - 18, nr.Y + nr.Height / 2f - 3, 6, 6);
                ny += 42;
            }
            if (updateHitBoxes) tabs = newTabs;

            // Bottom pinned section of left rail: primary Play/Build CTA + quiet Discord link.
            g.DrawLine(hairline, 16, H - 118, RailW - 16, H - 118);
            var newPlayBtn = new RectangleF(14, H - 104, RailW - 28, 42);
            using (var pp = RoundedRect(newPlayBtn.X, newPlayBtn.Y, newPlayBtn.Width, newPlayBtn.Height, 8))
            using (var pb = new SolidBrush(!Busy ? (hoverPlay ? goldHover : gold) : (hoverPlay ? Rgb(255, 255, 255, 28) : Rgb(255, 255, 255, 16))))
            {
                g.FillPath(pb, pp);
                if (Busy) using (var border = new Pen(Rgb(255, 255, 255, 36))) g.DrawPath(border, pp);
            }
            string ctaLabel = build != null ? "Building..." : Installing ? "Updating..." : Built ? "Play" : hasSource ? "Build" : "Choose Disc";
            g.DrawString(ctaLabel, ctaFont, !Busy ? darkBrush : inkBrush, newPlayBtn, center);
            if (Built && !Busy)
            {
                string keyTag = gamepadMode ? "START" : "F5";
                using (var hintBrush = new SolidBrush(Rgb(26, 19, 13, 150)))
                    g.DrawString(keyTag, smallFont, hintBrush, new RectangleF(newPlayBtn.X, newPlayBtn.Y, newPlayBtn.Width - 12, newPlayBtn.Height), far);
            }
            if (updateHitBoxes) playBtn = newPlayBtn;

            var newDiscord = new RectangleF(14, H - 50, RailW - 28, 32);
            if (hoverDiscord)
            {
                using (var dp = RoundedRect(newDiscord.X, newDiscord.Y, newDiscord.Width, newDiscord.Height, 6))
                using (var db = new SolidBrush(Rgb(88, 101, 242, 48)))
                    g.FillPath(db, dp);
            }
            using (var logoPath = DiscordLogo(newDiscord.X + 12, newDiscord.Y + 8, 16))
            using (var lb = new SolidBrush(hoverDiscord ? Rgb(148, 160, 255) : muted))
                g.FillPath(lb, logoPath);
            g.DrawString("Join Discord", metaFont, hoverDiscord ? inkBrush : mutedBrush, new RectangleF(newDiscord.X + 36, newDiscord.Y, newDiscord.Width - 42, newDiscord.Height), near);
            if (updateHitBoxes) discord = newDiscord;

            // Right workspace content.
            Page page = pages[menu];
            RectangleF newResetBtn = RectangleF.Empty;
            if (menu == GamePage)
            {
                // The hero card: the beach from the setting sun to the cliff, with the title logo over the cliff.
                var hero = new RectangleF(ContentX, HeaderY, ContentW, GameHeroH);
                using (var heroPath = RoundedRect(hero.X, hero.Y, hero.Width, hero.Height, 10))
                {
                    GraphicsState saved = g.Save();
                    g.SetClip(heroPath);
                    g.DrawImage(background, hero, new RectangleF(0, 38, W, W * GameHeroH / (float)ContentW), GraphicsUnit.Pixel);
                    using (var shade = new LinearGradientBrush(hero, Rgb(14, 11, 10, 18), Rgb(14, 11, 10, 232), 90f))
                    {
                        shade.InterpolationColors = new ColorBlend {
                            Colors = new[] { Rgb(14, 11, 10, 20), Rgb(14, 11, 10, 90), Rgb(14, 11, 10, 238) },
                            Positions = new[] { 0f, 0.55f, 1f } };
                        g.FillRectangle(shade, hero);
                    }
                    float logoRight = hero.Right - 22, three = g.MeasureString("3", bigFont).Width;
                    using (var chrome = Chrome(hero.Y + 14, 60)) Shadowed(g, "3", bigFont, chrome, new RectangleF(hero.X, hero.Y + 14, logoRight - hero.X, 60), far, 2);
                    using (var chrome = Chrome(hero.Y + 30, 38)) Shadowed(g, "DEAD OR ALIVE", logoFont, chrome, new RectangleF(hero.X, hero.Y + 30, logoRight - hero.X - three + 4, 38), far, 2);

                    string config = Built ? ChosenName + "  \u00B7  " + string.Join("  \u00B7  ", new[] { resolution, screen, renderer }.Select(r => r.Names[r.Index])) : chooseGame.Detail;
                    g.DrawString(Built ? "Ready to Fight" : "Build Required", titleFont, inkBrush, new RectangleF(hero.X + 20, hero.Bottom - 56, hero.Width - 40, 26), near);
                    g.DrawString(config, metaFont, softBrush, new RectangleF(hero.X + 20, hero.Bottom - 28, hero.Width - 40, 20), near);
                    g.Restore(saved);
                    using (var border = new Pen(Rgb(255, 255, 255, 28))) g.DrawPath(border, heroPath);
                }
            }
            else
            {
                // Clean page title, subtitle, and optional header Reset Defaults button.
                float headTextW = page.HasDefaults ? ContentW - 190 : ContentW;
                g.DrawString(page.Name, titleFont, inkBrush, new RectangleF(ContentX, HeaderY - 2, headTextW, 26), near);
                g.DrawString(page.Info, metaFont, mutedBrush, new RectangleF(ContentX, HeaderY + 21, headTextW, 18), near);
                if (page.HasDefaults)
                {
                    bool armed = resetArmedPage == menu && DateTime.UtcNow < resetArmedUntil;
                    string resetLabel = (armed ? "Confirm Reset?" : "Reset Defaults") + (!gamepadMode ? " (R)" : playstationPad ? " (Triangle)" : " (Y)");
                    float rw = g.MeasureString(resetLabel, ctrlFont).Width + 24;
                    newResetBtn = new RectangleF(ContentRight - rw, HeaderY + 4, rw, 28);
                    using (var rp = RoundedRect(newResetBtn.X, newResetBtn.Y, newResetBtn.Width, newResetBtn.Height, 6))
                    using (var rb = new SolidBrush(armed ? Rgb(229, 181, 123, 56) : (hoverReset ? Rgb(255, 255, 255, 24) : Rgb(255, 255, 255, 12))))
                    using (var rpen = new Pen(armed ? gold : (hoverReset ? Rgb(255, 255, 255, 50) : Rgb(255, 255, 255, 24))))
                    {
                        g.FillPath(rb, rp);
                        g.DrawPath(rpen, rp);
                    }
                    g.DrawString(resetLabel, ctrlFont, armed ? goldBrush : (hoverReset ? inkBrush : softBrush), newResetBtn, center);
                }
                g.DrawLine(hairline, ContentX, ListTopY - 8, ContentRight, ListTopY - 8);
            }
            if (updateHitBoxes) resetBtn = newResetBtn;

            // Scrollable grouped rows list.
            Row[] rows = Rows;
            ClampScroll(false);
            float[] yTops;
            float totalH = RowTops(out yTops);
            int listTop = ListStartY, listBot = ListBottom, rh = CurrentRowH;
            bool hasScroll = maxScroll > 0;
            float listRight = hasScroll ? ContentRight - 14 : ContentRight;

            var newRowRects = new RectangleF[rows.Length];
            var newSegRects = new RectangleF[rows.Length][];

            GraphicsState listClip = g.Save();
            g.SetClip(new RectangleF(ContentX - 2, listTop, ContentW + 4, Math.Max(1, listBot - listTop)));
            for (int i = 0; i < rows.Length; i++)
            {
                Row r = rows[i];
                float ry = listTop + yTops[i] - scroll;

                // Optional calm section header above the row.
                if (r.Section != null)
                {
                    float sy = ry - SectionH;
                    if (sy + SectionH >= listTop && sy <= listBot)
                    {
                        float sw = g.MeasureString(r.Section, sectionFont).Width;
                        g.DrawString(r.Section, sectionFont, mutedBrush, new RectangleF(ContentX + 2, sy, sw + 6, SectionH), near);
                        g.DrawLine(hairline, ContentX + sw + 14, sy + SectionH / 2f + 1, listRight, sy + SectionH / 2f + 1);
                    }
                }

                if (ry + rh < listTop || ry > listBot) continue;

                var rr = new RectangleF(ContentX, ry, listRight - ContentX, rh);
                newRowRects[i] = rr;
                bool selected = inPage && i == row;
                bool hovered = i == hoverRow;

                if (selected || hovered)
                {
                    using (var rp = RoundedRect(rr.X, rr.Y, rr.Width, rr.Height, 6))
                    using (var rb = new SolidBrush(selected ? Rgb(229, 181, 123, 24) : Rgb(255, 255, 255, 11)))
                    {
                        g.FillPath(rb, rp);
                        if (selected) using (var border = new Pen(Rgb(229, 181, 123, 72))) g.DrawPath(border, rp);
                    }
                }

                // Row label on the left.
                g.DrawString(r.Label, selected ? rowBoldFont : rowFont, selected ? inkBrush : softBrush,
                    new RectangleF(rr.X + 12, rr.Y, 210, rr.Height), near);

                if (r.Action != null)
                {
                    string verb = Verb(r.Action);
                    float bw = Math.Max(88f, g.MeasureString(verb, ctrlFont).Width + 26f);
                    var btn = new RectangleF(rr.Right - bw - 8, rr.Y + (rr.Height - 26) / 2f, bw, 26);
                    newSegRects[i] = new[] { btn };
                    bool hot = hovered;
                    Color fill = hot ? Rgb(229, 181, 123, 44) : (selected ? Rgb(255, 255, 255, 26) : Rgb(255, 255, 255, 16));
                    Color borderCol = hot ? Rgb(229, 181, 123, 150) : Rgb(255, 255, 255, 34);
                    using (var bp = RoundedRect(btn.X, btn.Y, btn.Width, btn.Height, 6))
                    using (var bb = new SolidBrush(fill))
                    using (var bpen = new Pen(borderCol))
                    {
                        g.FillPath(bb, bp);
                        g.DrawPath(bpen, bp);
                    }
                    g.DrawString(verb, ctrlFont, inkBrush, btn, center);
                    if (r.Detail != null)
                        g.DrawString(r.Detail, metaFont, mutedBrush, new RectangleF(rr.X + 190, rr.Y, Math.Max(20, btn.X - (rr.X + 204)), rr.Height), far);
                }
                else if (r.IsToggle)
                {
                    bool on = r.Index == 1;
                    float tw = 42, th = 22;
                    var track = new RectangleF(rr.Right - tw - 10, rr.Y + (rr.Height - th) / 2f, tw, th);
                    newSegRects[i] = new[] { track };
                    g.DrawString(on ? "On" : "Off", metaFont, on ? goldBrush : mutedBrush, new RectangleF(track.X - 46, rr.Y, 38, rr.Height), far);
                    using (var tp = Pill(track.X, track.Y, track.Width, track.Height))
                    using (var tb = new SolidBrush(on ? gold : Rgb(255, 255, 255, 20)))
                    using (var tpen = new Pen(on ? gold : Rgb(255, 255, 255, 42)))
                    {
                        g.FillPath(tb, tp);
                        g.DrawPath(tpen, tp);
                    }
                    float knob = 16, kx = on ? track.Right - knob - 3 : track.X + 3;
                    using (var kb = new SolidBrush(on ? darkInk : ink))
                        g.FillEllipse(kb, kx, track.Y + 3, knob, knob);
                }
                else
                {
                    // Segmented control: every option directly clickable in one click.
                    int n = r.Names.Length;
                    float[] sws = new float[n];
                    float totalSegW = 0;
                    for (int s = 0; s < n; s++)
                    {
                        sws[s] = Math.Max(46f, g.MeasureString(r.Names[s], ctrlFont).Width + 20f);
                        totalSegW += sws[s];
                    }
                    float trayH = 26, trayX = rr.Right - totalSegW - 8, trayY = rr.Y + (rr.Height - trayH) / 2f;
                    var segs = new RectangleF[n];
                    using (var trayPath = RoundedRect(trayX, trayY, totalSegW, trayH, 6))
                    using (var trayBg = new SolidBrush(Rgb(255, 255, 255, 11)))
                    using (var trayBorder = new Pen(Rgb(255, 255, 255, 24)))
                    {
                        g.FillPath(trayBg, trayPath);
                        float sx = trayX;
                        for (int s = 0; s < n; s++)
                        {
                            var sr = new RectangleF(sx, trayY, sws[s], trayH);
                            segs[s] = sr;
                            bool active = s == r.Index;
                            bool segHot = hovered && hoverSeg == s;
                            if (active)
                            {
                                using (var sp = RoundedRect(sr.X + 1.5f, sr.Y + 1.5f, sr.Width - 3f, sr.Height - 3f, 4.5f))
                                using (var sb = new SolidBrush(selected || segHot ? goldHover : gold))
                                    g.FillPath(sb, sp);
                            }
                            else if (segHot)
                            {
                                using (var sp = RoundedRect(sr.X + 1.5f, sr.Y + 1.5f, sr.Width - 3f, sr.Height - 3f, 4.5f))
                                using (var sb = new SolidBrush(Rgb(255, 255, 255, 22)))
                                    g.FillPath(sb, sp);
                            }
                            g.DrawString(r.Names[s], ctrlFont, active ? darkBrush : (segHot ? inkBrush : softBrush), sr, center);
                            sx += sws[s];
                        }
                        g.DrawPath(trayBorder, trayPath);
                    }
                    newSegRects[i] = segs;
                }
            }
            g.Restore(listClip);
            if (updateHitBoxes) { rowRects = newRowRects; segRects = newSegRects; }

            // Slim scrollbar when the rows do not all fit, as Game's do not beside the progress strip.
            if (hasScroll)
            {
                float trackX = ContentRight - 5;
                float viewH = Math.Max(40f, listBot - listTop);
                float thumbH = Math.Max(28f, viewH * viewH / Math.Max(viewH, totalH));
                float thumbY = listTop + (viewH - thumbH) * (scroll / maxScroll);
                using (var tb = new SolidBrush(Rgb(255, 255, 255, 20)))
                using (var thb = new SolidBrush(Rgb(229, 181, 123, 150)))
                using (var trackP = Pill(trackX, listTop, 4, viewH))
                using (var thumbP = Pill(trackX, thumbY, 4, thumbH))
                {
                    g.FillPath(tb, trackP);
                    g.FillPath(thb, thumbP);
                }
            }

            // Progress strip above the footer during a build or an update's install.
            RectangleF newCancelBtn = RectangleF.Empty;
            if (Busy)
            {
                var strip = new RectangleF(ContentX, TaskBarY, ContentW, TaskBarH);
                using (var sp = RoundedRect(strip.X, strip.Y, strip.Width, strip.Height, 6))
                using (var sb = new SolidBrush(Rgb(229, 181, 123, 28)))
                using (var spen = new Pen(Rgb(229, 181, 123, 85)))
                {
                    g.FillPath(sb, sp);
                    g.DrawPath(spen, sp);
                }
                float textRight = strip.Right - 10;
                if (build != null)
                {
                    float cw = Math.Max(68f, g.MeasureString("Cancel", ctrlFont).Width + 22f);
                    newCancelBtn = new RectangleF(strip.Right - cw - 4, strip.Y + 3, cw, strip.Height - 6);
                    using (var cp = RoundedRect(newCancelBtn.X, newCancelBtn.Y, newCancelBtn.Width, newCancelBtn.Height, 5))
                    using (var cb = new SolidBrush(hoverCancel ? dangerHover : danger))
                        g.FillPath(cb, cp);
                    g.DrawString("Cancel", ctrlFont, Brushes.White, newCancelBtn, center);
                    textRight = newCancelBtn.X - 8;
                }
                string barText = taskProgress ?? "Downloading the update";
                g.DrawString(barText, ctrlFont, goldBrush, new RectangleF(strip.X + 12, strip.Y, Math.Max(40, textRight - (strip.X + 12)), strip.Height), near);
            }
            if (updateHitBoxes) cancelBtn = newCancelBtn;

            // Calm footer: the focused row's information on the left, subtle adaptive hints on the right.
            using (var footBg = new SolidBrush(Rgb(14, 12, 11, 238)))
                g.FillRectangle(footBg, RailW + 1, FooterY, W - RailW - 1, FooterH);
            g.DrawLine(hairline, RailW + 1, FooterY, W, FooterY);

            string info = notice ?? (inPage ? rows[row].Info : page.Info);
            string hint = build != null
                ? (gamepadMode
                    ? (playstationPad ? "L1/R1 Tab  \u00B7  D-Pad Adjust  \u00B7  Square Cancel" : "LB/RB Tab  \u00B7  D-Pad Adjust  \u00B7  X Cancel")
                    : "Q/E Tab  \u00B7  Arrows Adjust  \u00B7  Ctrl+C Cancel")
                : (gamepadMode
                    ? (playstationPad ? "L1/R1 Tab  \u00B7  D-Pad Adjust  \u00B7  Start Play" : "LB/RB Tab  \u00B7  D-Pad Adjust  \u00B7  Start Play")
                    : "Q/E Tab  \u00B7  Arrows Adjust  \u00B7  F5 Play");
            float hintW = g.MeasureString(hint, smallFont).Width + 8;
            g.DrawString(hint, smallFont, mutedBrush, new RectangleF(ContentRight - hintW, FooterY, hintW, FooterH), far);
            g.DrawString(info, metaFont, notice != null ? goldBrush : softBrush,
                new RectangleF(ContentX, FooterY + 4, Math.Max(120, ContentRight - hintW - ContentX - 18), FooterH - 8), wrap);
        }
    }

    static readonly string BundledPython = Path.Combine(Game.Root, @"tools\python\python.exe");

    // The release ZIP's bundled Python, else Python 3.12 or newer through the py launcher or PATH.
    internal static string[] FindPython()
    {
        if (File.Exists(BundledPython)) return new[] { BundledPython };
        foreach (var python in new[] { new[] { "py", "-3" }, new[] { "python" } })
        {
            string args = string.Join(" ", python.Skip(1)) + " -c \"import sys; sys.exit(sys.version_info < (3, 12))\"";
            try
            {
                using (var check = Process.Start(new ProcessStartInfo(python[0], args) { UseShellExecute = false, CreateNoWindow = true }))
                    if (check.WaitForExit(30000) && check.ExitCode == 0) return python;
            }
            catch (Win32Exception) { }
        }
        return null;
    }

    // Python's environment for start; an installed Python's settings or user packages must not redirect the bundled one.
    internal static void SetPythonEnvironment(ProcessStartInfo start, string[] python)
    {
        start.EnvironmentVariables["PYTHONIOENCODING"] = "utf-8";
        if (python[0] != BundledPython) return;
        start.EnvironmentVariables.Remove("PYTHONHOME");
        start.EnvironmentVariables.Remove("PYTHONPATH");
        start.EnvironmentVariables["PYTHONNOUSERSITE"] = "1";
    }

    // A trailing backslash would escape the closing quote.
    static string Quote(string path) { return "\"" + (path.EndsWith("\\") ? path + "." : path) + "\""; }

    void StartBuild()
    {
        if (build != null) return;
        if (Installing) { notice = "Wait for the update to finish"; return; }
        if (!hasSource) { notice = "Choose your DOA3 ISO or disc folder first"; return; }
        string[] python = FindPython();
        if (python == null)
        {
            MessageBox.Show("Install Python 3.12 or newer from https://www.python.org/downloads/windows/ and add it to PATH, then build again.", "DOA3 launcher");
            return;
        }
        Save(Settings());
        var command = new List<string> { Quote(python[0]) }; // the bundled python.exe path may hold spaces
        command.AddRange(python.Skip(1));
        command.Add("-u");
        command.Add(Quote(Path.Combine(Game.Root, @"tools\build_game.py")));
        if (!string.IsNullOrEmpty(gameSource)) command.Add(Quote(gameSource));
        command.Add(movies.Index == 1 ? "--movies" : "--no-movies");
        command.Add(">" + Quote(buildLog));
        command.Add("2>" + Quote(buildLog + ".err"));
        var start = new ProcessStartInfo("cmd.exe", "/c \"" + string.Join(" ", command) + "\"")
            { UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = Game.Root };
        // Build tools print any character; the log is read back as UTF-8.
        SetPythonEnvironment(start, python);
        build = Process.Start(start);
        buildStart = DateTime.Now;
        taskProgress = "Starting the build";
        ClampScroll(true);
        timer.Start();
    }

    static string Tail(string path, int count)
    {
        try
        {
            using (var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            {
                stream.Seek(Math.Max(0, stream.Length - 8192), SeekOrigin.Begin);
                var lines = new StreamReader(stream, Encoding.UTF8).ReadToEnd().Split('\n').Select(l => l.Trim()).Where(l => l.Length > 0).ToArray();
                return string.Join("\n", lines.Skip(Math.Max(0, lines.Length - count)));
            }
        }
        catch (IOException) { return ""; }
    }

    void BuildTick()
    {
        taskProgress = "Building " + (DateTime.Now - buildStart).ToString(@"mm\:ss") + "  \u00B7  " + Tail(buildLog, 1);
        if (build.HasExited) FinishBuild();
        Invalidate();
    }

    void FinishBuild()
    {
        int code = build.ExitCode;
        EndBuild();
        if (code == 0)
        {
            notice = "Build complete. Press Play to start the game";
            // A player who moved on to the settings stays there.
            if (menu == GamePage) FocusGameRow(0);
            return;
        }
        notice = @"Build failed; see private\build.log";
        MessageBox.Show("The build failed:\n\n" + Tail(buildLog + ".err", 8) + "\n\nFull output: " + buildLog, "DOA3 launcher");
    }

    void EndBuild()
    {
        timer.Stop();
        build.Dispose();
        build = null;
        taskProgress = null;
        RefreshVersions(ChosenName ?? savedVersion);
        RefreshSource();
        pages[GamePage].Info = BuildStatus();
        pages[GamePage].Rows[0].Info = PlayInfo();
    }

    // False when the player lets the build go on. The build can finish while the question is open.
    bool CancelBuild(bool ask)
    {
        if (build == null) return true;
        if (ask && MessageBox.Show("Stop the build?", "DOA3 launcher", MessageBoxButtons.YesNo) != DialogResult.Yes) return false;
        if (build == null) return true;
        using (var kill = Process.Start(new ProcessStartInfo("taskkill", "/T /F /PID " + build.Id) { UseShellExecute = false, CreateNoWindow = true }))
            kill.WaitForExit();
        if (!build.WaitForExit(5000)) { notice = "The build did not stop. Try again"; return false; }
        EndBuild();
        notice = "Build cancelled";
        return true;
    }

    protected override void OnFormClosed(FormClosedEventArgs e)
    {
        base.OnFormClosed(e);
        padTimer.Stop();
        SdlPad.Shutdown(); // the game opens the pads next
    }

    protected override void OnFormClosing(FormClosingEventArgs e)
    {
        base.OnFormClosing(e);
        if (Installing) { notice = "Wait for the update to finish"; e.Cancel = true; Invalidate(); return; }
        if (!CancelBuild(true)) { e.Cancel = true; return; }
        KeepSettings();
    }

    // Settings hold after a plain exit too, so DOA3.exe plays with them. An exit keeps
    // the saved ultrawide shape; play sizes it to the current screen.
    void KeepSettings()
    {
        try { Save(Kept()); } catch (IOException) { } catch (UnauthorizedAccessException) { }
    }

    Dictionary<string, object> Kept()
    {
        var kept = Settings();
        if (screen.Index == 3 && savedShape != null) kept["screen"] = savedShape;
        return kept;
    }

    Dictionary<string, object> shown; // the rows at the last save, or when the launcher opened

    public Dictionary<string, object> Save(Dictionary<string, object> settings)
    {
        var saved = Game.SaveSettings(settings, shown);
        shown = settings;
        return saved;
    }

    static int Wrap(int value, int count) { return count <= 0 ? 0 : (value % count + count) % count; }
    Row[] Rows { get { return pages[menu].Rows; } }

    void OpenPage(int m, int r)
    {
        menu = m; row = r;
        scroll = 0;
        hoverRow = hoverSeg = -1;
        rowRects = new RectangleF[0]; // the last paint's rows belong to the old page
        resetArmedPage = -1;
    }

    void FocusGameRow(int r)
    {
        OpenPage(GamePage, r);
        inPage = true;
        ClampScroll(true);
    }

    // Keeps the focus where it is; a focused row moves to the new page's first.
    void SwitchPage(int delta) { OpenPage(Wrap(menu + delta, pages.Length), 0); }

    void ResetPageDefaults()
    {
        Page page = pages[menu];
        if (!page.HasDefaults) return;
        if (resetArmedPage != menu || DateTime.UtcNow >= resetArmedUntil)
        {
            resetArmedPage = menu;
            resetArmedUntil = DateTime.UtcNow.AddSeconds(4);
            notice = "Press Confirm Reset? to restore the defaults on " + page.Name;
            return;
        }
        foreach (Row each in page.Rows) if (each.Names != null) each.Index = each.Default;
        resetArmedPage = -1;
        notice = "Defaults restored on " + page.Name;
    }

    void SetValue(Row r, int index)
    {
        r.Index = index;
        if (r == chooseVersion) pages[GamePage].Rows[0].Info = PlayInfo();
    }

    static string Choose(string title, string filter)
    {
        using (var dialog = new OpenFileDialog { Title = title, Filter = filter })
            return dialog.ShowDialog() == DialogResult.OK ? dialog.FileName : null;
    }

    // Start Game, F5, and the pad's START from any page.
    void PlayGame()
    {
        if (Installing) notice = "Wait for the update to finish";
        else if (build != null) notice = "Wait for the build to finish";
        else if (!Built)
        {
            FocusGameRow(hasSource ? GameBuildRow : GameDiscRow);
            notice = "Build the game first";
        }
        else if (renderer.Index == 1 && !File.Exists(Chosen.VulkanRunner))
        {
            FocusGameRow(GameBuildRow);
            notice = "Build again to add Vulkan, or choose Direct3D 11";
        }
        else { Tag = "play"; Close(); }
    }

    // The rail's button plays, or does what a build needs next.
    void PressPrimary()
    {
        if (Busy || Built) { PlayGame(); return; }
        FocusGameRow(hasSource ? GameBuildRow : GameDiscRow);
        Accept();
    }

    void Accept()
    {
        if (!inPage) { inPage = true; row = 0; ClampScroll(true); return; }
        Row r = Rows[row];
        if (r.Names != null) SetValue(r, Wrap(r.Index + 1, r.Names.Length));
        else if (r.Action == "play") PlayGame();
        else if (r.Action == "disc")
        {
            string file = Choose("DOAXBV disc image (.iso), or datahdd.afs in its extracted folder", "DOAXBV disc|*.iso;datahdd.afs|All files|*.*");
            if (file != null)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(doaxbvFile));
                File.WriteAllText(doaxbvFile, file.EndsWith(".afs", StringComparison.OrdinalIgnoreCase) ? Path.GetDirectoryName(file) : file);
                r.Info = DiscName();
            }
        }
        else if (r.Action == "game")
        {
            string file = Choose("Dead or Alive 3 disc image (.iso), or default.xbe in its extracted folder", "DOA3 disc|*.iso;default.xbe|All files|*.*");
            if (file != null)
            {
                gameSource = file.EndsWith(".xbe", StringComparison.OrdinalIgnoreCase) ? Path.GetDirectoryName(file) : file;
                RefreshSource();
            }
        }
        else if (r.Action == "build") StartBuild();
        else if (r.Action == "update") Update(false);
    }

    void Back(bool canClose)
    {
        if (inPage) inPage = false;
        else if (canClose) Close();
    }

    // Up and Down move between rows, or pages while the rail has focus; Left and Right change a value or cross
    // between the rail and the page.
    void Press(Keys key, Keys modifiers, bool fromGamepad)
    {
        gamepadMode = fromGamepad;
        notice = null;
        bool control = (modifiers & Keys.Control) != 0, alt = (modifiers & Keys.Alt) != 0;
        if (key == Keys.F11 || (key == Keys.Return && alt)) ToggleFullscreen();
        else if (key == Keys.F5 || key == Keys.Play || (key == Keys.Return && control)) PlayGame(); // Play: the pad's START
        else if (key == Keys.Cancel || (key == Keys.C && control && !alt)) CancelBuild(!fromGamepad); // a pad cannot answer a dialog
        else if (!control && !alt) Navigate(key, (modifiers & Keys.Shift) != 0);
        Invalidate();
    }

    void Navigate(Keys key, bool shift)
    {
        switch (key)
        {
            case Keys.Left: case Keys.A: case Keys.Right: case Keys.D:
                int step = key == Keys.Left || key == Keys.A ? -1 : 1;
                Row r = Rows[row];
                if (!inPage) { if (step > 0) Accept(); }
                else if (r.Names != null) SetValue(r, Wrap(r.Index + step, r.Names.Length));
                else if (step < 0) inPage = false;
                break;
            case Keys.Q: case Keys.PageUp: SwitchPage(-1); break;
            case Keys.E: case Keys.PageDown: SwitchPage(1); break;
            case Keys.Tab: SwitchPage(shift ? -1 : 1); break;
            case Keys.Up: case Keys.W: MoveCursor(-1); break;
            case Keys.Down: case Keys.S: MoveCursor(1); break;
            case Keys.R: ResetPageDefaults(); break; // the pad's Y or Triangle too
            case Keys.Return: case Keys.Space: Accept(); break;
            case Keys.Escape: Back(true); break;
            case Keys.Back: Back(false); break; // never closes the launcher
        }
    }

    void MoveCursor(int step)
    {
        if (!inPage) { SwitchPage(step); return; }
        row = Wrap(row + step, Rows.Length);
        ClampScroll(true);
    }

    // A form without controls would otherwise spend the arrow and Tab keys on focus moves.
    protected override bool ProcessDialogKey(Keys keyData) { return false; }
    // A held key repeats (bit 30). Only moves may, or one long press would confirm its own prompt.
    static readonly Keys[] once = { Keys.R, Keys.C, Keys.Return, Keys.Space, Keys.Escape, Keys.F5, Keys.F11 };
    protected override bool ProcessCmdKey(ref Message m, Keys keyData)
    {
        return ((m.LParam.ToInt64() & 0x40000000) != 0 && once.Contains(keyData & Keys.KeyCode)) || base.ProcessCmdKey(ref m, keyData);
    }
    protected override void OnKeyDown(KeyEventArgs e) { base.OnKeyDown(e); if (e.KeyCode != Keys.Play) Press(e.KeyCode, e.Modifiers, false); }

    // A dropped DOAXBV disc (a folder with datahdd.afs, that file, or an ISO named for the game) becomes the
    // swimsuit disc; any other ISO, disc folder or default.xbe becomes the DOA3 disc and selects Build.
    static string DiscPath(string path)
    {
        return new[] { ".iso", ".xbe", ".afs" }.Any(e => path.EndsWith(e, StringComparison.OrdinalIgnoreCase)) || Directory.Exists(path) ? path : null;
    }
    static string DoaxbvPath(string path)
    {
        if (path.EndsWith(".afs", StringComparison.OrdinalIgnoreCase)) return Path.GetDirectoryName(path);
        if (File.Exists(Path.Combine(path, "datahdd.afs")) || Game.IsDoaxbvImage(path)) return path;
        return null;
    }

    void UseDisc(string path)
    {
        string doaxbv = DoaxbvPath(path);
        if (doaxbv != null)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(doaxbvFile));
            File.WriteAllText(doaxbvFile, doaxbv);
            chooseDisc.Info = DiscName();
            notice = "Swimsuits: " + DiscName();
            return;
        }
        if (build != null) { notice = "Wait for the build to finish"; return; }
        gameSource = path.EndsWith(".xbe", StringComparison.OrdinalIgnoreCase) ? Path.GetDirectoryName(path) : path;
        RefreshSource();
        FocusGameRow(GameBuildRow);
        notice = "Disc: " + chooseGame.Detail + ". Press Build";
    }

    static string Dropped(DragEventArgs e)
    {
        var files = e.Data.GetData(DataFormats.FileDrop) as string[];
        return files != null && files.Length > 0 ? DiscPath(files[0]) : null;
    }
    protected override void OnDragEnter(DragEventArgs e) { if (Dropped(e) != null) e.Effect = DragDropEffects.Copy; }
    protected override void OnDragDrop(DragEventArgs e)
    {
        string path = Dropped(e);
        if (path != null) { UseDisc(path); Activate(); Invalidate(); }
    }

    int ReadPadButtons()
    {
        int sdlButtons;
        bool ps;
        if (SdlPad.Poll(out sdlButtons, out ps))
        {
            if (ps != playstationPad) { playstationPad = ps; if (gamepadMode) Invalidate(); }
            return sdlButtons;
        }
        try { return Pad.Buttons(); }
        catch (DllNotFoundException) { return 0; }
    }

    // D-pad or left stick, A/Cross, START plays, B/Circle or BACK, X/Square cancels, Y/Triangle resets a page, LB/RB or L1/R1 switch pages.
    void PadTick()
    {
        int buttons = ReadPadButtons();
        // Keep padHeld current even while unfocused so returning from a dialog never fires stale edges.
        if (ActiveForm != this)
        {
            padHeld = buttons;
            padDirX = padDirY = 0;
            return;
        }
        int pressed = buttons & ~padHeld;
        padHeld = buttons;

        // Edge-triggered non-directional buttons (processed independently so simultaneous presses are never dropped).
        if ((pressed & 0x1000) != 0) Press(Keys.Return, Keys.None, true);
        if ((pressed & 0x10) != 0) Press(Keys.Play, Keys.None, true);
        if ((pressed & 0x2000) != 0 || (pressed & 0x20) != 0) Press(Keys.Escape, Keys.None, true);
        if ((pressed & 0x4000) != 0) Press(Keys.Cancel, Keys.None, true);
        if ((pressed & 0x8000) != 0) Press(Keys.R, Keys.None, true);
        if ((pressed & 0x100) != 0) Press(Keys.PageUp, Keys.None, true);
        if ((pressed & 0x200) != 0) Press(Keys.PageDown, Keys.None, true);

        // Directions with hold-repeat; diagonals prioritize horizontal (matching launcher_sdl.cpp).
        int dx = ((buttons & 0x8) != 0 ? 1 : 0) - ((buttons & 0x4) != 0 ? 1 : 0);
        int dy = ((buttons & 0x2) != 0 ? 1 : 0) - ((buttons & 0x1) != 0 ? 1 : 0);
        if (dx != 0) dy = 0;
        DateTime now = DateTime.UtcNow;
        if (dx != padDirX || dy != padDirY)
        {
            padDirX = dx; padDirY = dy;
            padRepeat = now.AddMilliseconds(350);
            if (dx != 0) Press(dx < 0 ? Keys.Left : Keys.Right, Keys.None, true);
            else if (dy != 0) Press(dy < 0 ? Keys.Up : Keys.Down, Keys.None, true);
        }
        else if ((dx != 0 || dy != 0) && now >= padRepeat)
        {
            padRepeat = now.AddMilliseconds(120);
            if (dx != 0) Press(dx < 0 ? Keys.Left : Keys.Right, Keys.None, true);
            else Press(dy < 0 ? Keys.Up : Keys.Down, Keys.None, true);
        }
    }

    // Maps any client pixel coordinate back into the 960x540 logical scene.
    PointF LayoutPoint(Point p)
    {
        return new PointF((p.X - (ClientSize.Width - W * sceneScale) / 2f) / sceneScale,
            (p.Y - (ClientSize.Height - H * sceneScale) / 2f) / sceneScale);
    }

    int HitCap(float x, float y)
    {
        if (caps == null) return -1;
        for (int c = 0; c < caps.Length; c++) if (caps[c].Contains(x, y)) return c;
        return -1;
    }

    void PressCap(int c)
    {
        if (c == 0 && animTimer.Enabled) return;
        if (c == 0) WindowState = FormWindowState.Minimized;
        else if (c == 1) ToggleFullscreen();
        else Close();
    }

    // A borderless window covering the whole monitor is fullscreen, taskbar included.
    void ToggleFullscreen()
    {
        if (animTimer.Enabled) return;
        if (!fullscreen)
        {
            fullscreen = true;
            restoreBounds = Bounds;
            Rectangle target = Screen.FromControl(this).Bounds;
            StartZoom(sceneScale, Math.Min(target.Width / (float)W, target.Height / (float)H), true);
            MoveWindowNoCopy(target);
        }
        else
        {
            float restoreScale = Math.Min(restoreBounds.Width / (float)W, restoreBounds.Height / (float)H);
            StartZoom(sceneScale, restoreScale, false);
        }
    }

    void StartZoom(float from, float to, bool enter)
    {
        // Render a clean 1x snapshot into animFrame without mutating fullscreen or hit-test rectangles.
        using (Graphics g = Graphics.FromImage(animFrame))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
            g.InterpolationMode = InterpolationMode.HighQualityBilinear;
            PaintScene(g, false);
        }
        animFrom = from; animTo = to; animMax = enter; animStart = DateTime.Now;
        animTimer.Start();
    }

    void AnimTick()
    {
        float t = (float)(DateTime.Now - animStart).TotalMilliseconds / AnimMs;
        if (t >= 1)
        {
            animTimer.Stop();
            if (!animMax) { fullscreen = false; MoveWindowNoCopy(restoreBounds); }
            UpdateSceneScale();
        }
        else sceneScale = animFrom + (animTo - animFrom) * (t * t * (3 - 2 * t));
        Invalidate();
    }

    int HitTab(float x, float y)
    {
        if (tabs == null) return -1;
        for (int m = 0; m < tabs.Length; m++) if (tabs[m].Contains(x, y)) return m;
        return -1;
    }

    int HitRow(float x, float y)
    {
        if (rowRects == null || y < ListStartY || y >= ListBottom) return -1;
        for (int i = 0; i < rowRects.Length; i++)
            if (!rowRects[i].IsEmpty && rowRects[i].Contains(x, y)) return i;
        return -1;
    }

    int HitSegment(int rowIndex, float x, float y)
    {
        if (segRects == null || rowIndex < 0 || rowIndex >= segRects.Length || segRects[rowIndex] == null) return -1;
        RectangleF[] segs = segRects[rowIndex];
        for (int s = 0; s < segs.Length; s++)
            if (segs[s].Contains(x, y)) return s;
        return -1;
    }

    protected override void OnMouseMove(MouseEventArgs e)
    {
        // Borderless window drag on left button only; drop drag if button was released outside.
        if (drag.HasValue)
        {
            if (fullscreen || (e.Button & MouseButtons.Left) == 0) { drag = null; return; }
            Location = new Point(Left + e.X - drag.Value.X, Top + e.Y - drag.Value.Y);
            return;
        }
        PointF p = LayoutPoint(e.Location);
        int cap = HitCap(p.X, p.Y);
        int m = HitTab(p.X, p.Y);
        int i = HitRow(p.X, p.Y);
        int seg = HitSegment(i, p.X, p.Y);
        bool overCancel = !cancelBtn.IsEmpty && cancelBtn.Contains(p);
        bool overPlay = !playBtn.IsEmpty && playBtn.Contains(p);
        bool overReset = !resetBtn.IsEmpty && resetBtn.Contains(p);
        bool overDiscord = discord.Contains(p);
        Cursor = (overDiscord || overCancel || overPlay || overReset || cap >= 0 || m >= 0 || i >= 0) ? Cursors.Hand : Cursors.Default;

        bool dirty = false;
        if (cap != hoverCap) { hoverCap = cap; dirty = true; }
        // Hovering a nav item highlights it visually without stealing the active page.
        if (m != hoverTab) { hoverTab = m; dirty = true; }
        if (overCancel != hoverCancel) { hoverCancel = overCancel; dirty = true; }
        if (overPlay != hoverPlay) { hoverPlay = overPlay; dirty = true; }
        if (overReset != hoverReset) { hoverReset = overReset; dirty = true; }
        if (overDiscord != hoverDiscord) { hoverDiscord = overDiscord; dirty = true; }
        if (i != hoverRow || seg != hoverSeg) { hoverRow = i; hoverSeg = seg; dirty = true; }
        if (i >= 0 && (!inPage || i != row)) { inPage = true; row = i; dirty = true; }
        if (dirty) Invalidate();
    }

    protected override void OnMouseDown(MouseEventArgs e)
    {
        if (gamepadMode) { gamepadMode = false; Invalidate(); }
        if (fullscreen || e.Button != MouseButtons.Left) return;
        PointF p = LayoutPoint(e.Location);
        if (p.Y < TopH && HitCap(p.X, p.Y) < 0) drag = e.Location;
    }

    protected override void OnMouseUp(MouseEventArgs e) { drag = null; }

    protected override void OnMouseDoubleClick(MouseEventArgs e)
    {
        if (e.Button != MouseButtons.Left) return;
        PointF p = LayoutPoint(e.Location);
        if (p.Y < TopH && HitCap(p.X, p.Y) < 0) ToggleFullscreen();
    }

    protected override void OnMouseWheel(MouseEventArgs e)
    {
        base.OnMouseWheel(e);
        scroll += e.Delta > 0 ? -48 : 48;
        ClampScroll(false);
        Invalidate();
    }

    protected override void OnMouseLeave(EventArgs e)
    {
        base.OnMouseLeave(e);
        if (hoverCap >= 0 || hoverTab >= 0 || hoverRow >= 0 || hoverCancel || hoverPlay || hoverReset || hoverDiscord)
        {
            hoverCap = hoverTab = hoverRow = hoverSeg = -1;
            hoverCancel = hoverPlay = hoverReset = hoverDiscord = false;
            Invalidate();
        }
    }

    protected override void OnResize(EventArgs e)
    {
        base.OnResize(e);
        if (!animTimer.Enabled) UpdateSceneScale();
        Invalidate();
    }

    protected override void OnMouseClick(MouseEventArgs e)
    {
        if (e.Button != MouseButtons.Left) return; // Right-click never closes the launcher.
        if (gamepadMode) gamepadMode = false;
        notice = null;
        PointF p = LayoutPoint(e.Location);
        if (HitCap(p.X, p.Y) >= 0) { PressCap(HitCap(p.X, p.Y)); return; }
        if (discord.Contains(p)) { OpenDiscord(); Invalidate(); return; }
        if (!playBtn.IsEmpty && playBtn.Contains(p)) { PressPrimary(); Invalidate(); return; }
        if (!resetBtn.IsEmpty && resetBtn.Contains(p)) { ResetPageDefaults(); Invalidate(); return; }
        if (!cancelBtn.IsEmpty && cancelBtn.Contains(p)) { CancelBuild(true); Invalidate(); return; }
        int m = HitTab(p.X, p.Y);
        if (m >= 0)
        {
            if (m != menu) OpenPage(m, 0);
            inPage = true;
            Invalidate();
            return;
        }
        int i = HitRow(p.X, p.Y);
        if (i < 0) return;
        Row[] rows = Rows;
        if (i >= rows.Length) return;
        inPage = true; row = i;
        Row r = rows[i];
        int seg = r.Names != null && !r.IsToggle ? HitSegment(i, p.X, p.Y) : -1;
        if (seg >= 0) SetValue(r, seg); else Accept();
        Invalidate();
    }
}

static class Program
{
    [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr value);

    [STAThread]
    static void Main(string[] args)
    {
        // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2; Windows before 10 1703 scales the window itself.
        try { SetProcessDpiAwarenessContext(new IntPtr(-4)); } catch (EntryPointNotFoundException) { }
        Application.EnableVisualStyles();
        try
        {
#if PLAY_ONLY
            if (Game.Chosen(Game.LoadSettings()) == null) { Process.Start(Path.Combine(Game.Root, "Launcher.exe")); return; }
            Dictionary<string, object> settings = Game.LoadSettings();
#else
            var form = new LauncherForm(args.Length > 0 ? args[0] : null);
            Application.Run(form);
            if (form.Tag as string != "play") return;
            Dictionary<string, object> settings = form.Save(form.Settings());
#endif
            string error = Game.Play(settings);
            if (error != null) MessageBox.Show(error, "Dead or Alive 3");
        }
        catch (Exception e) { MessageBox.Show(e.Message, "Dead or Alive 3"); }
    }
}
