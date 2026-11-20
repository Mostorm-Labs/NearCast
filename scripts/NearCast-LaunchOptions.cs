using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Text;
using System.Web.Script.Serialization;
using System.Windows.Forms;

namespace NearCast.Tools
{
    // Keeps launch presets for historical receivers and process options.
    internal sealed class LaunchOptions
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

        public static string PreferencePath { get { return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "NearCastToolsManager", "launch-options.json"); } }
        public static LaunchOptions Load()
        {
            return LoadFrom(PreferencePath);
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
        public string[] Arguments(string extra, bool receiverOwnsSettings = false)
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
            values.Add(LanControl ? "--control-lan" : "--control-bind");
            if (!LanControl) values.Add("127.0.0.1");
            Add(values, "--control-port", ControlPort.ToString(CultureInfo.InvariantCulture));
            if (useLaunchPresets) {
                if (RandomAirPlayPassword) values.Add("--airplay-password");
                if (!String.IsNullOrWhiteSpace(AirPlayName)) Add(values, "--airplay-name", AirPlayName.Trim());
            }

            HashSet<string> reserved = new HashSet<string>(new string[] { "--profile", "--presentation-profile", "--protocols", "--capacity", "--presentation-capacity", "--layout", "--presentation-layout", "--audio-control", "--presentation-audio-control", "--audio-mix", "--presentation-audio-mix", "--control-bind", "--control-lan", "--control-port", "--airplay-password", "--airplay-name", "--presentation-enabled", "--presentation-auto-enter", "--presentation-mode", "--presentation-sidebar", "--presentation-audio-follow", "--presentation-focus-on-double-click", "--presentation-split-on-double-click", "--presentation-grid-on-double-click", "--content-adaptation", "-legacy", "-unified", "-protocols", "-lan", "-path", "-r", "-d" }, StringComparer.OrdinalIgnoreCase);
            foreach (string arg in DownloaderForm.SplitCommandLine(extra)) {
                string key = arg.Split('=')[0];
                if (reserved.Contains(key)) throw new ArgumentException("附加参数与配置项重复，请在上方修改：" + key);
                values.Add(arg);
            }
            foreach (string value in values) if (value.IndexOfAny(new char[] { '\r', '\n', '\0' }) >= 0)
                throw new ArgumentException("启动参数不能包含换行或空字符。");
            return values.ToArray();
        }
        public string CommandLine(string extra, bool receiverOwnsSettings = false)
        {
            return String.Join(" ", Array.ConvertAll(Arguments(extra, receiverOwnsSettings), Quote));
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
        internal static bool SelfTest()
        {
            LaunchOptions saved = new LaunchOptions();
            string[] defaults = saved.Arguments(String.Empty);
            if (Array.IndexOf(defaults, "--capacity") < 0 || Array.IndexOf(defaults, "hid,airplay") < 0 || Array.IndexOf(defaults, "--presentation-mode") < 0) return false;
            saved.Capacity = 4; saved.Protocols = "airplay,webcast"; saved.Layout = "auto-fit-content"; saved.AudioControl = "manual"; saved.AudioMix = "mix"; saved.LanControl = true;
            saved.AirPlayName = "Meeting \"A\" & B"; saved.SettingsFile = "C:\\Test Space\\会议配置.json";
            string[] expected = saved.Arguments("--webcast-local-port 19720");
            string[] parsed = DownloaderForm.SplitCommandLine(saved.CommandLine("--webcast-local-port 19720"));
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

    internal sealed class LaunchOptionsDialog : Form
    {
        private readonly ComboBox profile = Choices(new string[] { "unified", "legacy" }, false);
        private readonly CheckBox savedProtocols = new CheckBox { Text = "使用标准协议（HID + AirPlay）", AutoSize = true };
        private readonly CheckedListBox protocols = new CheckedListBox { CheckOnClick = true, Height = 65, BorderStyle = BorderStyle.FixedSingle };
        private readonly CheckBox capacityOverride = new CheckBox { Text = "指定容量", AutoSize = true };
        private readonly ComboBox capacity = Choices(new string[] { "1", "2", "4", "9", "16" }, false);
        private readonly ComboBox layout = Choices(new string[] { "auto-fit-content", "fixed-ratio" }, true);
        private readonly ComboBox audioControl = Choices(new string[] { "manual", "automatic" }, true);
        private readonly ComboBox audioMix = Choices(new string[] { "exclusive", "mix" }, true);
        private readonly CheckBox lan = new CheckBox { Text = "允许其他电脑通过局域网控制", AutoSize = true };
        private readonly NumericUpDown port = new NumericUpDown { Minimum = 1, Maximum = 65535, Value = 7020, Width = 100 };
        private readonly CheckBox password = new CheckBox { Text = "AirPlay 每次连接使用随机密码", AutoSize = true };
        private readonly TextBox name = new TextBox();
        private readonly CheckBox meetingEnabled = new CheckBox { Text = "允许 Presentation 交互（兼容参数）", AutoSize = true };
        private readonly ComboBox meetingMode = Choices(new string[] { "manual", "automatic" }, false);
        private readonly ComboBox meetingSidebar = Choices(new string[] { "right", "left" }, false);
        private readonly CheckBox meetingFollow = new CheckBox { Text = "声音跟随主画面", AutoSize = true };
        private readonly CheckBox meetingFocus = new CheckBox { Text = "双击进入 Focus", AutoSize = true };
        private readonly CheckBox meetingSplit = new CheckBox { Text = "双击循环包含 Grid", AutoSize = true };
        private readonly TextBox extra = new TextBox();
        private readonly TextBox preview = new TextBox { ReadOnly = true, Multiline = true, ScrollBars = ScrollBars.Vertical, Height = 82 };
        private readonly Label hint = new Label { AutoSize = true, ForeColor = Color.FromArgb(80, 100, 120) };
        private readonly Button apply = new Button { Text = "保存启动配置", AutoSize = true, BackColor = Color.FromArgb(38, 119, 186), ForeColor = Color.White, FlatStyle = FlatStyle.Flat };
        private readonly Control[] unifiedControls;
        public LaunchOptions Selected { get; private set; }
        public string ExtraArguments { get { return extra.Text; } }
        public LaunchOptionsDialog(LaunchOptions value, string extraArguments)
        {
            Text = "NearCast · 启动配置"; StartPosition = FormStartPosition.CenterParent;
            Size = new Size(790, 675); MinimumSize = new Size(700, 620); Font = new Font("Segoe UI", 9F); AutoScaleMode = AutoScaleMode.Dpi;
            TableLayoutPanel root = new TableLayoutPanel { Dock = DockStyle.Fill, Padding = new Padding(20), ColumnCount = 1, RowCount = 5 };
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize)); root.RowStyles.Add(new RowStyle(SizeType.Percent, 100)); root.RowStyles.Add(new RowStyle(SizeType.Absolute, 90)); root.RowStyles.Add(new RowStyle(SizeType.AutoSize)); root.RowStyles.Add(new RowStyle(SizeType.AutoSize)); Controls.Add(root);
            Label intro = new Label { Text = "配置仅在“运行”或“安装后运行”时生效，不修改正在运行的接收端。\n启动配置只由本管理器记忆；接收端窗口内修改仅本次生效。", AutoSize = true, Margin = new Padding(0, 0, 0, 14) }; root.Controls.Add(intro, 0, 0);
            TabControl tabs = new TabControl { Dock = DockStyle.Fill }; root.Controls.Add(tabs, 0, 1);
            TabPage sharing = new TabPage("投屏与声音"), presentation = new TabPage("Presentation"), connection = new TabPage("连接与高级");
            tabs.TabPages.Add(sharing); tabs.TabPages.Add(presentation); tabs.TabPages.Add(connection);
            TableLayoutPanel grid = Grid(sharing), meetingGrid = Grid(presentation), network = Grid(connection);
            Row(grid, "启动方案", profile); protocols.Items.AddRange(new object[] { "HID", "AirPlay", "WebCast" });
            FlowLayoutPanel protocolGroup = new FlowLayoutPanel { AutoSize = true, FlowDirection = FlowDirection.TopDown, WrapContents = false }; protocolGroup.Controls.Add(savedProtocols); protocolGroup.Controls.Add(protocols); Row(grid, "启用投屏协议", protocolGroup);
            FlowLayoutPanel capacityGroup = new FlowLayoutPanel { AutoSize = true, WrapContents = false }; capacityGroup.Controls.Add(capacityOverride); capacityGroup.Controls.Add(capacity); Row(grid, "同时上屏数量", capacityGroup);
            Row(grid, "内容适配模式", layout); Row(grid, "音频选择", audioControl); Row(grid, "音频输出", audioMix);
            Label meeting = new Label { Text = "所有选项均按最新版本能力展示。运行旧版本时会提示未生效或未验证项，不会把降级当作已经生效。", AutoSize = true, MaximumSize = new Size(470, 0), ForeColor = Color.FromArgb(80, 100, 120) }; Row(meetingGrid, "能力与兼容", meeting);
            Row(meetingGrid, "主对象选择", meetingMode); Row(meetingGrid, "预览列表", meetingSidebar);
            Row(meetingGrid, "Presentation 音频", meetingFollow); Row(meetingGrid, "Focus 交互", meetingFocus); Row(meetingGrid, "Grid 交互", meetingSplit);
            Row(network, "控制范围", lan); Row(network, "WebSocket 端口", port); Row(network, "AirPlay 验证", password); Row(network, "AirPlay 名称（可选）", name); Row(network, "高级附加参数", extra);
            Label advice = new Label { Text = "本机控制默认仅监听 127.0.0.1。局域网连接请填写接收端电脑 IP，端口默认 7020。附加参数不能重复上方管理的配置项，且不会被记忆。", AutoSize = true, MaximumSize = new Size(470, 0), ForeColor = Color.FromArgb(80, 100, 120) }; Row(network, "说明", advice);
            preview.Dock = DockStyle.Fill; root.Controls.Add(preview, 0, 2); root.Controls.Add(hint, 0, 3);
            FlowLayoutPanel actions = new FlowLayoutPanel { AutoSize = true, FlowDirection = FlowDirection.RightToLeft, Dock = DockStyle.Fill, Margin = new Padding(0, 10, 0, 0) };
            Button cancel = new Button { Text = "取消", DialogResult = DialogResult.Cancel, AutoSize = true }; actions.Controls.Add(apply); actions.Controls.Add(cancel); root.Controls.Add(actions, 0, 4); CancelButton = cancel; AcceptButton = apply;
            unifiedControls = new Control[] { savedProtocols, protocols, capacityOverride, capacity, layout, audioControl, audioMix, meetingEnabled, meetingMode, meetingSidebar, meetingFollow, meetingFocus, meetingSplit };
            profile.SelectedItem = value.Profile; savedProtocols.Checked = value.Protocols == null;
            string[] selected = (value.Protocols ?? "hid,airplay").Split(','); for (int i = 0; i < 3; i++) protocols.SetItemChecked(i, Array.IndexOf(selected, new string[] { "hid", "airplay", "webcast" }[i]) >= 0);
            capacityOverride.Checked = value.Capacity != 0; capacity.SelectedItem = (value.Capacity == 0 ? 1 : value.Capacity).ToString(CultureInfo.InvariantCulture);
            layout.SelectedIndex = Index(layout, value.Layout); audioControl.SelectedIndex = Index(audioControl, value.AudioControl); audioMix.SelectedIndex = Index(audioMix, value.AudioMix);
            lan.Checked = value.LanControl; port.Value = value.ControlPort; password.Checked = value.RandomAirPlayPassword; name.Text = value.AirPlayName; meetingEnabled.Checked = value.PresentationEnabled; meetingMode.SelectedItem = value.PresentationMode;
            meetingSidebar.SelectedItem = value.PresentationSidebar; meetingFollow.Checked = value.PresentationAudioFollow;
            meetingFocus.Checked = value.PresentationFocusOnDoubleClick; meetingSplit.Checked = value.PresentationSplitOnDoubleClick; extra.Text = extraArguments;
            foreach (Control control in new Control[] { profile, savedProtocols, capacityOverride, capacity, layout, audioControl, audioMix, lan, port, password, name, meetingEnabled, meetingMode, meetingSidebar, meetingFollow, meetingFocus, meetingSplit, extra }) {
                ComboBox combo = control as ComboBox; CheckBox check = control as CheckBox; NumericUpDown numeric = control as NumericUpDown;
                if (combo != null) combo.SelectedIndexChanged += delegate { RefreshPreview(); };
                else if (check != null) check.CheckedChanged += delegate { RefreshPreview(); };
                else if (numeric != null) numeric.ValueChanged += delegate { RefreshPreview(); };
                else control.TextChanged += delegate { RefreshPreview(); };
            }
            protocols.ItemCheck += delegate { BeginInvoke(new Action(RefreshPreview)); };
            apply.Click += delegate { RefreshPreview(); if (apply.Enabled) { DialogResult = DialogResult.OK; Close(); } };
            RefreshPreview();
        }
        private static ComboBox Choices(string[] values, bool inherit)
        {
            ComboBox control = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Dock = DockStyle.Fill };
            if (inherit) control.Items.Add("使用 EXE 默认值"); control.Items.AddRange(values); control.SelectedIndex = 0; return control;
        }
        private static int Index(ComboBox control, string value) { return String.IsNullOrEmpty(value) ? 0 : Math.Max(0, control.Items.IndexOf(value)); }
        private static TableLayoutPanel Grid(TabPage page)
        {
            page.AutoScroll = true; TableLayoutPanel grid = new TableLayoutPanel { Dock = DockStyle.Top, AutoSize = true, ColumnCount = 2, Padding = new Padding(14) };
            grid.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 155)); grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100)); page.Controls.Add(grid); return grid;
        }
        private static void Row(TableLayoutPanel grid, string label, Control control)
        {
            int row = grid.RowCount++; grid.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            grid.Controls.Add(new Label { Text = label, AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(0, 8, 10, 8) }, 0, row);
            control.Margin = new Padding(0, 5, 0, 5); if (!(control is FlowLayoutPanel) && !(control is CheckBox) && !(control is NumericUpDown)) control.Dock = DockStyle.Fill; grid.Controls.Add(control, 1, row);
        }
        private LaunchOptions Read()
        {
            List<string> choices = new List<string>(); for (int i = 0; i < 3; i++) if (protocols.GetItemChecked(i)) choices.Add(new string[] { "hid", "airplay", "webcast" }[i]);
            return new LaunchOptions { Profile = Convert.ToString(profile.SelectedItem), Protocols = savedProtocols.Checked ? null : choices.Count == 0 ? "none" : String.Join(",", choices), Capacity = capacityOverride.Checked ? Int32.Parse(Convert.ToString(capacity.SelectedItem), CultureInfo.InvariantCulture) : 0,
                Layout = layout.SelectedIndex == 0 ? null : Convert.ToString(layout.SelectedItem), AudioControl = audioControl.SelectedIndex == 0 ? null : Convert.ToString(audioControl.SelectedItem), AudioMix = audioMix.SelectedIndex == 0 ? null : Convert.ToString(audioMix.SelectedItem),
                LanControl = lan.Checked, ControlPort = Decimal.ToInt32(port.Value), RandomAirPlayPassword = password.Checked, AirPlayName = name.Text, PresentationEnabled = meetingEnabled.Checked, PresentationMode = Convert.ToString(meetingMode.SelectedItem), PresentationSidebar = Convert.ToString(meetingSidebar.SelectedItem),
                PresentationAudioFollow = meetingFollow.Checked, PresentationFocusOnDoubleClick = meetingFocus.Checked, PresentationSplitOnDoubleClick = meetingSplit.Checked };
        }
        private void RefreshPreview()
        {
            bool unified = Convert.ToString(profile.SelectedItem) == "unified";
            foreach (Control control in unifiedControls) control.Enabled = unified;
            protocols.Enabled = unified && !savedProtocols.Checked; capacity.Enabled = unified && capacityOverride.Checked;
            try { Selected = Read(); preview.Text = Selected.CommandLine(extra.Text); apply.Enabled = true; hint.Text = "仅记忆非敏感配置；高级附加参数不保存。"; hint.ForeColor = Color.FromArgb(80, 100, 120); }
            catch (ArgumentException error) { apply.Enabled = false; hint.Text = error.Message; hint.ForeColor = Color.Firebrick; }
        }
        internal static bool UiSelfTest()
        {
            using (LaunchOptionsDialog dialog = new LaunchOptionsDialog(new LaunchOptions(), String.Empty)) {
                if (dialog.savedProtocols.Checked || !dialog.protocols.Enabled || !dialog.capacity.Enabled || !dialog.apply.Enabled || dialog.profile.Text != "unified" || dialog.layout.SelectedIndex != 1 || !dialog.meetingEnabled.Checked) return false;
                dialog.capacityOverride.Checked = true; dialog.capacity.SelectedItem = "4"; dialog.lan.Checked = true; dialog.RefreshPreview();
                if (dialog.Selected.Capacity != 4 || !dialog.Selected.LanControl || !dialog.capacity.Enabled) return false;
                dialog.profile.SelectedItem = "legacy"; dialog.RefreshPreview();
                if (dialog.capacity.Enabled || dialog.protocols.Enabled || dialog.preview.Text.Contains("--capacity")) return false;
                dialog.extra.Text = "--capacity 2"; dialog.RefreshPreview(); if (dialog.apply.Enabled) return false;
            }
            return true;
        }
        private static void DrawPreviewSelections(Control root, Graphics graphics, Point origin)
        {
            foreach (Control child in root.Controls) {
                ComboBox combo = child as ComboBox;
                if (combo != null && combo.Visible) {
                    Point screen = combo.PointToScreen(Point.Empty);
                    Rectangle box = new Rectangle(screen.X - origin.X + 3, screen.Y - origin.Y + 2, Math.Max(0, combo.Width - 25), Math.Max(0, combo.Height - 4));
                    using (Brush back = new SolidBrush(combo.BackColor)) graphics.FillRectangle(back, box);
                    using (Brush ink = new SolidBrush(combo.Enabled ? combo.ForeColor : SystemColors.GrayText))
                    using (StringFormat format = new StringFormat { LineAlignment = StringAlignment.Center }) graphics.DrawString(combo.Text, combo.Font, ink, box, format);
                }
                if (child.Visible) DrawPreviewSelections(child, graphics, origin);
            }
        }
        internal void RenderPreview(string path)
        {
            CreateControl(); Show(); Application.DoEvents();
            using (Bitmap bitmap = new Bitmap(Width, Height)) {
                DrawToBitmap(bitmap, new Rectangle(Point.Empty, Size));
                // Native ComboBox does not print selection text through WM_PRINT.
                // Composite its actual text in this test-only preview, not desktop pixels.
                using (Graphics graphics = Graphics.FromImage(bitmap)) DrawPreviewSelections(this, graphics, Bounds.Location);
                bitmap.Save(path, System.Drawing.Imaging.ImageFormat.Png);
            } Hide();
        }
    }
}
