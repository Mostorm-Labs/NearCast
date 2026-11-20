using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Web.Script.Serialization;

namespace NearCast.Tools
{
    // Keeps launch presets for historical receivers and process options.
    public sealed class LaunchOptions
    {
        public int SchemaVersion = 2;
        public string Profile = "unified";
        public string Protocols = "hid,airplay";
        public int Capacity = 1;
        public string Layout = "auto-fit-content";
        public string AudioControl = "manual";
        public string AudioMix = "exclusive";
        public bool LanControl = false;
        public int ControlPort = 7020;
        public bool RandomAirPlayPassword = true;
        public string AirPlayName = String.Empty;
        public string SettingsFile = String.Empty; // Retired v1 preference, never forwarded.
        public bool PresentationEnabled = true;
        public string PresentationMode = "automatic";
        public string PresentationSidebar = "right";
        public bool PresentationAudioFollow = true;
        public bool PresentationFocusOnDoubleClick = true;
        public bool PresentationSplitOnDoubleClick = false;

        public static string PreferencePath { get { return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "NearHubCastDebugger", "launch-options.json"); } }
        public static LaunchOptions Load()
        {
            if (File.Exists(PreferencePath)) return LoadFrom(PreferencePath);
            return LoadFrom(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "NearCastToolsManager", "launch-options.json"));
        }
        public static LaunchOptions FromJson(string json)
        {
            LaunchOptions value = new JavaScriptSerializer().Deserialize<LaunchOptions>(json);
            if (value == null) throw new ArgumentException("Missing launch options.");
            value.Arguments(String.Empty);
            return value;
        }
        private static LaunchOptions LoadFrom(string path)
        {
            if (!File.Exists(path)) return new LaunchOptions();
            try {
                LaunchOptions value = new JavaScriptSerializer().Deserialize<LaunchOptions>(File.ReadAllText(path, Encoding.UTF8));
                if (value == null || (value.SchemaVersion != 1 && value.SchemaVersion != 2)) return new LaunchOptions();
                value.SchemaVersion = 2;
                if (value.Capacity == 0) value.Capacity = 1;
                if (value.Protocols == null) value.Protocols = "hid,airplay";
                if (String.IsNullOrEmpty(value.Layout)) value.Layout = "auto-fit-content";
                if (String.IsNullOrEmpty(value.AudioControl)) value.AudioControl = "manual";
                if (String.IsNullOrEmpty(value.AudioMix)) value.AudioMix = "exclusive";
                value.Arguments(String.Empty); return value;
            } catch { return new LaunchOptions(); }
        }
        public void Save()
        {
            SaveTo(PreferencePath);
        }
        private void SaveTo(string path)
        {
            Arguments(String.Empty);
            string directory = Path.GetDirectoryName(path);
            Directory.CreateDirectory(directory);
            string temporary = Path.Combine(directory, "launch-" + Guid.NewGuid().ToString("N") + ".tmp");
            try {
                File.WriteAllText(temporary, new JavaScriptSerializer().Serialize(this), new UTF8Encoding(false));
                if (File.Exists(path)) File.Replace(temporary, path, null);
                else File.Move(temporary, path);
            } finally { if (File.Exists(temporary)) File.Delete(temporary); }
        }
        public string[] Arguments(string extra, bool receiverOwnsSettings = false, bool receiverOwnsControlEndpoint = false)
        {
            if (Profile != "unified" && Profile != "legacy") throw new ArgumentException("请选择 Unified 或 Legacy。");
            if (Array.IndexOf(new int[] { 0, 1, 2, 4, 9, 16 }, Capacity) < 0 || ControlPort < 1 || ControlPort > 65535) throw new ArgumentException("容量可选 1、2、4、9、16，端口范围为 1–65535。");
            List<string> values = new List<string>();
            values.Add("--profile"); values.Add(Profile);
            bool useLaunchPresets = !receiverOwnsSettings || Profile == "legacy";
            if (Profile == "unified" && useLaunchPresets) {
                if (Protocols != null) {
                    string[] protocols = Protocols.Split(',');
                    HashSet<string> unique = new HashSet<string>(StringComparer.Ordinal);
                    foreach (string protocol in protocols) if (!unique.Add(protocol) || (protocol != "hid" && protocol != "airplay" && protocol != "webcast" && protocol != "none")) throw new ArgumentException("投屏协议选择无效。");
                    if (unique.Contains("none") && unique.Count != 1) throw new ArgumentException("none 不能与其他协议同时使用。");
                    Add(values, "--protocols", Protocols);
                }
                if (Capacity != 0) Add(values, "--capacity", Capacity.ToString(CultureInfo.InvariantCulture));
                Choice(values, "--layout", Layout, new string[] { "fixed-ratio", "auto-fit-content" });
                Choice(values, "--audio-control", AudioControl, new string[] { "automatic", "manual" });
                Choice(values, "--audio-mix", AudioMix, new string[] { "exclusive", "mix" });
                Choice(values, "--presentation-mode", PresentationMode, new string[] { "manual", "automatic" });
                Choice(values, "--presentation-sidebar", PresentationSidebar, new string[] { "left", "right" });
                Add(values, "--presentation-audio-follow", PresentationAudioFollow ? "true" : "false");
                Add(values, "--presentation-focus-on-double-click", PresentationFocusOnDoubleClick ? "true" : "false");
                Add(values, "--presentation-split-on-double-click", PresentationSplitOnDoubleClick ? "true" : "false");
            }
            if (Profile == "legacy" || !receiverOwnsControlEndpoint) {
                values.Add(LanControl ? "--control-lan" : "--control-bind");
                if (!LanControl) values.Add("127.0.0.1");
                Add(values, "--control-port", ControlPort.ToString(CultureInfo.InvariantCulture));
            }
            if (useLaunchPresets) {
                if (RandomAirPlayPassword) values.Add("--airplay-password");
                if (!String.IsNullOrWhiteSpace(AirPlayName)) Add(values, "--airplay-name", AirPlayName.Trim());
            }

            HashSet<string> reserved = new HashSet<string>(new string[] { "--profile", "--presentation-profile", "--protocols", "--capacity", "--presentation-capacity", "--layout", "--presentation-layout", "--audio-control", "--presentation-audio-control", "--audio-mix", "--presentation-audio-mix", "--control-bind", "--control-lan", "--control-port", "--airplay-password", "--airplay-name", "--presentation-enabled", "--presentation-auto-enter", "--presentation-mode", "--presentation-sidebar", "--presentation-audio-follow", "--presentation-focus-on-double-click", "--presentation-split-on-double-click", "--presentation-grid-on-double-click", "--content-adaptation", "--path", "--settings-file", "--presentation-settings-file", "-legacy", "-unified", "-protocols", "-lan", "-path", "-r", "-d" }, StringComparer.OrdinalIgnoreCase);
            if (extra != null && (extra.IndexOf('\r') >= 0 || extra.IndexOf('\n') >= 0 || extra.IndexOf('\0') >= 0))
                throw new ArgumentException("Launch arguments must be on one line.");
            foreach (string arg in SplitCommandLine(extra)) {
                string key = arg.Split('=')[0];
                if (reserved.Contains(key)) throw new ArgumentException("附加参数与配置项重复，请在上方修改：" + key);
                values.Add(arg);
            }
            foreach (string value in values) if (value.IndexOfAny(new char[] { '\r', '\n', '\0' }) >= 0)
                throw new ArgumentException("启动参数不能包含换行或空字符。");
            return values.ToArray();
        }
        public string CommandLine(string extra, bool receiverOwnsSettings = false, bool receiverOwnsControlEndpoint = false)
        {
            return String.Join(" ", Array.ConvertAll(Arguments(extra, receiverOwnsSettings, receiverOwnsControlEndpoint), Quote));
        }
        private static void Add(List<string> args, string key, string value) { args.Add(key); args.Add(value); }
        private static void Choice(List<string> args, string key, string value, string[] choices)
        {
            if (String.IsNullOrEmpty(value)) return;
            if (Array.IndexOf(choices, value) < 0) throw new ArgumentException("配置项无效：" + key);
            Add(args, key, value);
        }
        private static string Quote(string value)
        {
            if (value.Length != 0 && value.IndexOfAny(new char[] { ' ', '\t', '"' }) < 0) return value;
            StringBuilder result = new StringBuilder("\""); int slashes = 0;
            foreach (char c in value) {
                if (c == '\\') { slashes++; continue; }
                if (c == '"') { result.Append('\\', slashes * 2 + 1); result.Append(c); }
                else { result.Append('\\', slashes); result.Append(c); }
                slashes = 0;
            }
            result.Append('\\', slashes * 2); return result.Append('"').ToString();
        }
                private static string[] SplitCommandLine(string commandLine)
        {
            if (String.IsNullOrWhiteSpace(commandLine)) {
                return new string[0];
            }
            int count;
            IntPtr argv = CommandLineToArgvW("nearcast.exe " + commandLine, out count);
            if (argv == IntPtr.Zero) {
                throw new InvalidOperationException("无法解析 NearHub Cast 启动参数。" );
            }
            try {
                List<string> values = new List<string>();
                for (int index = 1; index < count; ++index) {
                    IntPtr item = Marshal.ReadIntPtr(argv, index * IntPtr.Size);
                    values.Add(Marshal.PtrToStringUni(item));
                }
                return values.ToArray();
            } finally {
                LocalFree(argv);
            }
        }

        [DllImport("shell32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        private static extern IntPtr CommandLineToArgvW(string commandLine, out int argumentCount);

        [DllImport("kernel32.dll")]
        private static extern IntPtr LocalFree(IntPtr memory);

        public static bool SelfTest()
        {
            LaunchOptions saved = new LaunchOptions();
            string[] defaults = saved.Arguments(String.Empty);
            if (Array.IndexOf(defaults, "--capacity") < 0 || Array.IndexOf(defaults, "hid,airplay") < 0 || Array.IndexOf(defaults, "--presentation-mode") < 0) return false;
            saved.Capacity = 4; saved.Protocols = "airplay,webcast"; saved.Layout = "auto-fit-content"; saved.AudioControl = "manual"; saved.AudioMix = "mix"; saved.LanControl = true;
            saved.AirPlayName = "Meeting \"A\" & B"; saved.SettingsFile = "C:\\Test Space\\会议配置.json";
            string[] expected = saved.Arguments("--webcast-local-port 19720");
            string[] parsed = SplitCommandLine(saved.CommandLine("--webcast-local-port 19720"));
            if (expected.Length != parsed.Length) return false;
            for (int i = 0; i < expected.Length; i++) if (expected[i] != parsed[i]) return false;
            if (Array.IndexOf(parsed, "4") < 0 || Array.IndexOf(parsed, "--control-lan") < 0 || Array.IndexOf(parsed, "airplay,webcast") < 0) return false;
            string[] managed = saved.Arguments("--internal-debug", true);
            if (String.Join(" ", managed) != "--profile unified --control-lan --control-port 7020 --internal-debug") return false;
            saved.Protocols = "none"; if (Array.IndexOf(saved.Arguments(String.Empty), "none") < 0) return false;
            saved.Profile = "legacy"; string[] legacy = saved.Arguments(String.Empty);
            if (Array.IndexOf(legacy, "--capacity") >= 0 || Array.IndexOf(legacy, "--protocols") >= 0) return false;
            foreach (string extra in new string[] { "--capacity 2", "--presentation-capacity 2", "--control-bind=0.0.0.0", "-legacy" }) {
                try { saved.Arguments(extra); return false; } catch (ArgumentException) { }
            }
            string directory = Path.Combine(Path.GetTempPath(), "nearcast-launch-options-" + Guid.NewGuid().ToString("N"));
            string file = Path.Combine(directory, "options.json");
            try {
                saved.SaveTo(file); saved.Capacity = 9; saved.SaveTo(file);
                LaunchOptions loaded = LoadFrom(file);
                if (loaded.Capacity != 9 || loaded.AirPlayName != saved.AirPlayName || loaded.SettingsFile != saved.SettingsFile) return false;
                if (File.ReadAllText(file).Contains("--webcast-local-port")) return false;
                File.WriteAllText(file, "invalid JSON");
                if (LoadFrom(file).Capacity != 1 || File.ReadAllText(file) != "invalid JSON") return false;
            } finally { if (File.Exists(file)) File.Delete(file); if (Directory.Exists(directory)) Directory.Delete(directory); }
            return true;
        }
    }
}
