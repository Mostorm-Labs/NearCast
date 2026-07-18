using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Reflection;
using System.Text;
using System.Web.Script.Serialization;
using System.Windows.Forms;

[assembly: AssemblyTitle("NearCast Script Tools Downloader")]
[assembly: AssemblyProduct("NearCast Script Tools Downloader")]
[assembly: AssemblyCompany("Mostorm Labs")]
[assembly: AssemblyVersion("1.0.0.0")]
[assembly: AssemblyFileVersion("1.0.0.0")]

namespace NearCast.Tools
{
    internal sealed class ScriptResult
    {
        public int ExitCode;
        public string StandardOutput;
        public string StandardError;
    }

    internal sealed class ScriptRequest
    {
        public string Mode;
        public string Version;
        public string DownloadDirectory;
        public int ListLimit;
        public bool Force;
    }

    internal sealed class DownloaderForm : Form
    {
        private const string EmbeddedScriptName = "NearCast.DownloadScriptTools.ps1";

        private readonly RadioButton listMode = new RadioButton();
        private readonly RadioButton latestMode = new RadioButton();
        private readonly RadioButton versionMode = new RadioButton();
        private readonly TextBox versionText = new TextBox();
        private readonly NumericUpDown listLimit = new NumericUpDown();
        private readonly TextBox downloadDirectory = new TextBox();
        private readonly Button browseButton = new Button();
        private readonly CheckBox forceCheck = new CheckBox();
        private readonly Button executeButton = new Button();
        private readonly Button openFolderButton = new Button();
        private readonly DataGridView releasesGrid = new DataGridView();
        private readonly TextBox logText = new TextBox();
        private readonly ProgressBar progress = new ProgressBar();
        private readonly ToolStripStatusLabel statusLabel = new ToolStripStatusLabel();
        private readonly BackgroundWorker worker = new BackgroundWorker();
        private bool populatingReleaseGrid;

        public DownloaderForm()
        {
            Text = "NearCast Script Tools Downloader";
            StartPosition = FormStartPosition.CenterScreen;
            MinimumSize = new Size(820, 590);
            Size = new Size(930, 680);
            Font = new Font("Segoe UI", 9F, FontStyle.Regular, GraphicsUnit.Point);

            BuildLayout();
            WireEvents();

            latestMode.Checked = true;
            string downloads = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.UserProfile),
                "Downloads");
            downloadDirectory.Text = Directory.Exists(downloads)
                ? downloads
                : Environment.CurrentDirectory;
            UpdateModeControls();
        }

        private void BuildLayout()
        {
            TableLayoutPanel root = new TableLayoutPanel();
            root.Dock = DockStyle.Fill;
            root.Padding = new Padding(12, 10, 12, 8);
            root.ColumnCount = 1;
            root.RowCount = 5;
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            root.RowStyles.Add(new RowStyle(SizeType.Percent, 100F));
            root.RowStyles.Add(new RowStyle(SizeType.Absolute, 132F));
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            Controls.Add(root);

            GroupBox options = new GroupBox();
            options.Text = "下载选项";
            options.Dock = DockStyle.Top;
            options.AutoSize = true;
            options.Padding = new Padding(10, 8, 10, 10);
            root.Controls.Add(options, 0, 0);

            TableLayoutPanel optionGrid = new TableLayoutPanel();
            optionGrid.Dock = DockStyle.Top;
            optionGrid.AutoSize = true;
            optionGrid.ColumnCount = 5;
            optionGrid.RowCount = 3;
            optionGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            optionGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 160F));
            optionGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            optionGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100F));
            optionGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            options.Controls.Add(optionGrid);

            FlowLayoutPanel modes = new FlowLayoutPanel();
            modes.AutoSize = true;
            modes.WrapContents = false;
            modes.Margin = new Padding(0, 0, 12, 4);
            listMode.Text = "列出版本";
            listMode.AutoSize = true;
            latestMode.Text = "下载最新版";
            latestMode.AutoSize = true;
            versionMode.Text = "下载指定版本";
            versionMode.AutoSize = true;
            modes.Controls.Add(listMode);
            modes.Controls.Add(latestMode);
            modes.Controls.Add(versionMode);
            optionGrid.Controls.Add(modes, 0, 0);
            optionGrid.SetColumnSpan(modes, 2);

            Label versionLabel = new Label();
            versionLabel.Text = "指定版本：";
            versionLabel.AutoSize = true;
            versionLabel.Anchor = AnchorStyles.Left;
            optionGrid.Controls.Add(versionLabel, 2, 0);
            versionText.Dock = DockStyle.Fill;
            optionGrid.Controls.Add(versionText, 3, 0);

            FlowLayoutPanel limitPanel = new FlowLayoutPanel();
            limitPanel.AutoSize = true;
            limitPanel.WrapContents = false;
            limitPanel.Anchor = AnchorStyles.Right;
            limitPanel.Margin = new Padding(8, 0, 0, 0);
            Label limitLabel = new Label();
            limitLabel.Text = "列表数量：";
            limitLabel.AutoSize = true;
            limitLabel.Margin = new Padding(0, 5, 3, 0);
            listLimit.Minimum = 1;
            listLimit.Maximum = 100;
            listLimit.Value = 10;
            listLimit.Width = 60;
            limitPanel.Controls.Add(limitLabel);
            limitPanel.Controls.Add(listLimit);
            optionGrid.Controls.Add(limitPanel, 4, 0);

            Label folderLabel = new Label();
            folderLabel.Text = "保存到：";
            folderLabel.AutoSize = true;
            folderLabel.Anchor = AnchorStyles.Left;
            optionGrid.Controls.Add(folderLabel, 0, 1);
            downloadDirectory.Dock = DockStyle.Fill;
            optionGrid.Controls.Add(downloadDirectory, 1, 1);
            optionGrid.SetColumnSpan(downloadDirectory, 3);
            browseButton.Text = "浏览...";
            browseButton.AutoSize = true;
            optionGrid.Controls.Add(browseButton, 4, 1);

            forceCheck.Text = "文件不一致时强制重新下载";
            forceCheck.AutoSize = true;
            forceCheck.Margin = new Padding(0, 8, 0, 0);
            optionGrid.Controls.Add(forceCheck, 0, 2);
            optionGrid.SetColumnSpan(forceCheck, 3);

            FlowLayoutPanel actions = new FlowLayoutPanel();
            actions.AutoSize = true;
            actions.WrapContents = false;
            actions.FlowDirection = FlowDirection.RightToLeft;
            actions.Anchor = AnchorStyles.Right;
            executeButton.Text = "下载最新版";
            executeButton.AutoSize = true;
            executeButton.Padding = new Padding(12, 2, 12, 2);
            openFolderButton.Text = "打开下载目录";
            openFolderButton.AutoSize = true;
            openFolderButton.Padding = new Padding(8, 2, 8, 2);
            actions.Controls.Add(executeButton);
            actions.Controls.Add(openFolderButton);
            optionGrid.Controls.Add(actions, 3, 2);
            optionGrid.SetColumnSpan(actions, 2);

            releasesGrid.Dock = DockStyle.Fill;
            releasesGrid.Margin = new Padding(0, 10, 0, 8);
            releasesGrid.AllowUserToAddRows = false;
            releasesGrid.AllowUserToDeleteRows = false;
            releasesGrid.AllowUserToResizeRows = false;
            releasesGrid.AutoSizeColumnsMode = DataGridViewAutoSizeColumnsMode.Fill;
            releasesGrid.BackgroundColor = SystemColors.Window;
            releasesGrid.BorderStyle = BorderStyle.Fixed3D;
            releasesGrid.MultiSelect = false;
            releasesGrid.ReadOnly = true;
            releasesGrid.RowHeadersVisible = false;
            releasesGrid.SelectionMode = DataGridViewSelectionMode.FullRowSelect;
            releasesGrid.Columns.Add("Version", "版本");
            releasesGrid.Columns.Add("State", "状态");
            releasesGrid.Columns.Add("Type", "类型");
            releasesGrid.Columns.Add("File", "文件名");
            releasesGrid.Columns.Add("Hash", "SHA-256");
            releasesGrid.Columns[0].FillWeight = 55;
            releasesGrid.Columns[1].FillWeight = 55;
            releasesGrid.Columns[2].FillWeight = 65;
            releasesGrid.Columns[3].FillWeight = 190;
            releasesGrid.Columns[4].FillWeight = 55;
            root.Controls.Add(releasesGrid, 0, 1);

            GroupBox logGroup = new GroupBox();
            logGroup.Text = "运行日志";
            logGroup.Dock = DockStyle.Fill;
            logGroup.Padding = new Padding(8, 7, 8, 8);
            logText.Dock = DockStyle.Fill;
            logText.Multiline = true;
            logText.ReadOnly = true;
            logText.ScrollBars = ScrollBars.Vertical;
            logText.BackColor = SystemColors.Window;
            logGroup.Controls.Add(logText);
            root.Controls.Add(logGroup, 0, 2);

            progress.Dock = DockStyle.Fill;
            progress.Height = 6;
            progress.Style = ProgressBarStyle.Marquee;
            progress.MarqueeAnimationSpeed = 0;
            root.Controls.Add(progress, 0, 3);

            StatusStrip status = new StatusStrip();
            status.SizingGrip = false;
            statusLabel.Text = "就绪";
            status.Items.Add(statusLabel);
            root.Controls.Add(status, 0, 4);
        }

        private void WireEvents()
        {
            listMode.CheckedChanged += delegate { UpdateModeControls(); };
            latestMode.CheckedChanged += delegate { UpdateModeControls(); };
            versionMode.CheckedChanged += delegate { UpdateModeControls(); };
            browseButton.Click += BrowseButtonClick;
            openFolderButton.Click += OpenFolderButtonClick;
            executeButton.Click += ExecuteButtonClick;
            releasesGrid.CellDoubleClick += ReleasesGridCellDoubleClick;
            releasesGrid.SelectionChanged += ReleasesGridSelectionChanged;
            worker.DoWork += WorkerDoWork;
            worker.RunWorkerCompleted += WorkerCompleted;
        }

        private void UpdateModeControls()
        {
            versionText.Enabled = versionMode.Checked;
            listLimit.Enabled = listMode.Checked;
            downloadDirectory.Enabled = !listMode.Checked;
            browseButton.Enabled = !listMode.Checked;
            forceCheck.Enabled = !listMode.Checked;
            openFolderButton.Enabled = !listMode.Checked;
            executeButton.Text = listMode.Checked
                ? "查询版本"
                : (versionMode.Checked ? "下载指定版本" : "下载最新版");
            AcceptButton = executeButton;
        }

        private void BrowseButtonClick(object sender, EventArgs e)
        {
            using (FolderBrowserDialog dialog = new FolderBrowserDialog())
            {
                dialog.Description = "选择 script-tools ZIP 的保存目录";
                dialog.ShowNewFolderButton = true;
                if (Directory.Exists(downloadDirectory.Text)) {
                    dialog.SelectedPath = downloadDirectory.Text;
                }
                if (dialog.ShowDialog(this) == DialogResult.OK) {
                    downloadDirectory.Text = dialog.SelectedPath;
                }
            }
        }

        private void OpenFolderButtonClick(object sender, EventArgs e)
        {
            string directory = downloadDirectory.Text.Trim();
            try {
                if (!Directory.Exists(directory)) {
                    Directory.CreateDirectory(directory);
                }
                Process.Start(new ProcessStartInfo(directory) { UseShellExecute = true });
            } catch (Exception ex) {
                MessageBox.Show(this, ex.Message, "无法打开目录", MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        private void ReleasesGridCellDoubleClick(object sender, DataGridViewCellEventArgs e)
        {
            if (e.RowIndex < 0) {
                return;
            }
            object value = releasesGrid.Rows[e.RowIndex].Cells[0].Value;
            if (value != null) {
                versionMode.Checked = true;
                versionText.Text = Convert.ToString(value);
            }
        }

        private void ReleasesGridSelectionChanged(object sender, EventArgs e)
        {
            if (populatingReleaseGrid || releasesGrid.SelectedRows.Count != 1) {
                return;
            }
            object value = releasesGrid.SelectedRows[0].Cells[0].Value;
            if (value == null || String.IsNullOrWhiteSpace(Convert.ToString(value))) {
                return;
            }
            versionMode.Checked = true;
            versionText.Text = Convert.ToString(value);
        }

        private void ExecuteButtonClick(object sender, EventArgs e)
        {
            if (worker.IsBusy) {
                return;
            }

            ScriptRequest request = new ScriptRequest();
            request.Mode = listMode.Checked ? "list" : (versionMode.Checked ? "version" : "latest");
            request.Version = versionText.Text.Trim();
            request.DownloadDirectory = downloadDirectory.Text.Trim();
            request.ListLimit = Decimal.ToInt32(listLimit.Value);
            request.Force = forceCheck.Checked;

            if (request.Mode == "version" && String.IsNullOrWhiteSpace(request.Version)) {
                MessageBox.Show(this, "请输入要下载的版本，例如 0.1.76。", "缺少版本", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                versionText.Focus();
                return;
            }
            if (request.Mode != "list" && String.IsNullOrWhiteSpace(request.DownloadDirectory)) {
                MessageBox.Show(this, "请选择下载目录。", "缺少目录", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                downloadDirectory.Focus();
                return;
            }

            SetBusy(true, request.Mode == "list" ? "正在查询 Mosapi..." : "正在下载并校验...");
            AppendLog(request.Mode == "list"
                ? "开始查询可用版本。"
                : "开始处理 script-tools 下载。完整性校验通过前不会替换现有文件。");
            worker.RunWorkerAsync(request);
        }

        private void WorkerDoWork(object sender, DoWorkEventArgs e)
        {
            e.Result = RunEmbeddedScript((ScriptRequest)e.Argument);
        }

        private void WorkerCompleted(object sender, RunWorkerCompletedEventArgs e)
        {
            SetBusy(false, "就绪");
            if (e.Error != null) {
                ShowError(e.Error.Message);
                return;
            }

            ScriptResult result = (ScriptResult)e.Result;
            if (result.ExitCode != 0) {
                string error = String.IsNullOrWhiteSpace(result.StandardError)
                    ? result.StandardOutput
                    : result.StandardError;
                ShowError(error.Trim());
                return;
            }

            try {
                Dictionary<string, object> root = ParseJsonObject(result.StandardOutput);
                if (root.ContainsKey("versions")) {
                    PopulateReleaseGrid(root);
                    AppendLog(String.Format("查询完成，共显示 {0} 个版本。", releasesGrid.Rows.Count));
                    statusLabel.Text = "版本查询完成";
                } else {
                    string path = GetString(root, "zipPath");
                    string version = GetString(root, "version");
                    bool skipped = GetBoolean(root, "downloadSkipped");
                    AppendLog(skipped
                        ? "本地文件 SHA-256 正确，已直接复用：" + path
                        : "下载及 SHA-256 校验完成：" + path);
                    statusLabel.Text = String.Format("NearCast {0} 下载完成", version);
                    MessageBox.Show(
                        this,
                        (skipped ? "文件已经存在且校验正确：\r\n" : "下载完成：\r\n") + path,
                        "NearCast script-tools",
                        MessageBoxButtons.OK,
                        MessageBoxIcon.Information);
                }
            } catch (Exception ex) {
                ShowError("无法解析下载脚本返回结果：" + ex.Message + "\r\n" + result.StandardOutput);
            }
        }

        private void SetBusy(bool busy, string status)
        {
            executeButton.Enabled = !busy;
            listMode.Enabled = !busy;
            latestMode.Enabled = !busy;
            versionMode.Enabled = !busy;
            progress.MarqueeAnimationSpeed = busy ? 30 : 0;
            progress.Style = busy ? ProgressBarStyle.Marquee : ProgressBarStyle.Blocks;
            progress.Value = 0;
            statusLabel.Text = status;
            if (!busy) {
                UpdateModeControls();
            }
        }

        private void AppendLog(string message)
        {
            string line = String.Format("[{0}] {1}", DateTime.Now.ToString("HH:mm:ss"), message);
            if (logText.TextLength > 0) {
                logText.AppendText(Environment.NewLine);
            }
            logText.AppendText(line);
            logText.SelectionStart = logText.TextLength;
            logText.ScrollToCaret();
        }

        private void ShowError(string message)
        {
            if (String.IsNullOrWhiteSpace(message)) {
                message = "未知错误。";
            }
            AppendLog("失败：" + message);
            statusLabel.Text = "操作失败";
            MessageBox.Show(this, message, "NearCast script-tools 下载失败", MessageBoxButtons.OK, MessageBoxIcon.Error);
        }

        private void PopulateReleaseGrid(Dictionary<string, object> root)
        {
            populatingReleaseGrid = true;
            try {
                releasesGrid.Rows.Clear();
                object versionsValue;
                if (!root.TryGetValue("versions", out versionsValue)) {
                    return;
                }
                object[] versions = versionsValue as object[];
                if (versions == null) {
                    return;
                }
                foreach (object item in versions) {
                    Dictionary<string, object> release = item as Dictionary<string, object>;
                    if (release == null) {
                        continue;
                    }
                    releasesGrid.Rows.Add(
                        GetString(release, "version"),
                        GetString(release, "state"),
                        GetString(release, "type"),
                        GetString(release, "zipName"),
                        GetBoolean(release, "hasSha256") ? "可用" : "缺失");
                }
                releasesGrid.ClearSelection();
            } finally {
                populatingReleaseGrid = false;
            }
        }

        private static Dictionary<string, object> ParseJsonObject(string json)
        {
            JavaScriptSerializer serializer = new JavaScriptSerializer();
            serializer.MaxJsonLength = Int32.MaxValue;
            Dictionary<string, object> value = serializer.DeserializeObject(json.Trim()) as Dictionary<string, object>;
            if (value == null) {
                throw new InvalidDataException("返回内容不是 JSON 对象。" );
            }
            return value;
        }

        private static string GetString(Dictionary<string, object> value, string key)
        {
            object item;
            return value.TryGetValue(key, out item) && item != null ? Convert.ToString(item) : String.Empty;
        }

        private static bool GetBoolean(Dictionary<string, object> value, string key)
        {
            object item;
            if (!value.TryGetValue(key, out item) || item == null) {
                return false;
            }
            bool parsed;
            return item is bool ? (bool)item : Boolean.TryParse(Convert.ToString(item), out parsed) && parsed;
        }

        internal static ScriptResult RunEmbeddedScript(ScriptRequest request)
        {
            string tempRoot = Path.Combine(Path.GetTempPath(), "NearCastScriptToolsDownloader");
            Directory.CreateDirectory(tempRoot);
            string scriptPath = Path.Combine(
                tempRoot,
                String.Format("Download-NearCastScriptTools-{0}-{1}.ps1", Process.GetCurrentProcess().Id, Guid.NewGuid().ToString("N")));

            try {
                ExtractEmbeddedScript(scriptPath);
                List<string> arguments = new List<string>();
                arguments.Add("-NoProfile");
                arguments.Add("-ExecutionPolicy");
                arguments.Add("Bypass");
                arguments.Add("-File");
                arguments.Add(scriptPath);
                if (request.Mode == "list") {
                    arguments.Add("-List");
                    arguments.Add("-ListLimit");
                    arguments.Add(Convert.ToString(request.ListLimit));
                } else if (request.Mode == "version") {
                    arguments.Add("-Version");
                    arguments.Add(request.Version);
                    arguments.Add("-DownloadDir");
                    arguments.Add(request.DownloadDirectory);
                } else {
                    arguments.Add("-Latest");
                    arguments.Add("-DownloadDir");
                    arguments.Add(request.DownloadDirectory);
                }
                if (request.Force && request.Mode != "list") {
                    arguments.Add("-Force");
                }
                arguments.Add("-JsonOnly");
                arguments.Add("-NoProgress");

                string powershell = Path.Combine(
                    Environment.GetFolderPath(Environment.SpecialFolder.System),
                    "WindowsPowerShell",
                    "v1.0",
                    "powershell.exe");
                ProcessStartInfo start = new ProcessStartInfo();
                start.FileName = powershell;
                start.Arguments = JoinArguments(arguments);
                start.UseShellExecute = false;
                start.CreateNoWindow = true;
                start.RedirectStandardOutput = true;
                start.RedirectStandardError = true;
                start.StandardOutputEncoding = Encoding.UTF8;
                start.StandardErrorEncoding = Encoding.UTF8;
                start.EnvironmentVariables["NEARCAST_SCRIPT_TOOLS_GUI_UTF8"] = "1";

                using (Process process = Process.Start(start))
                {
                    string stdout = process.StandardOutput.ReadToEnd();
                    string stderr = process.StandardError.ReadToEnd();
                    process.WaitForExit();
                    return new ScriptResult {
                        ExitCode = process.ExitCode,
                        StandardOutput = stdout,
                        StandardError = stderr
                    };
                }
            } finally {
                try {
                    if (File.Exists(scriptPath)) {
                        File.Delete(scriptPath);
                    }
                } catch {
                }
            }
        }

        private static void ExtractEmbeddedScript(string path)
        {
            Assembly assembly = Assembly.GetExecutingAssembly();
            using (Stream input = assembly.GetManifestResourceStream(EmbeddedScriptName))
            {
                if (input == null) {
                    throw new InvalidOperationException("EXE 中缺少嵌入的下载脚本。" );
                }
                using (FileStream output = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.Read))
                {
                    input.CopyTo(output);
                }
            }
        }

        private static string JoinArguments(IEnumerable<string> arguments)
        {
            StringBuilder result = new StringBuilder();
            foreach (string argument in arguments) {
                if (result.Length > 0) {
                    result.Append(' ');
                }
                result.Append(QuoteArgument(argument));
            }
            return result.ToString();
        }

        private static string QuoteArgument(string argument)
        {
            if (argument.Length > 0 && argument.IndexOfAny(new[] { ' ', '\t', '\n', '\v', '"' }) < 0) {
                return argument;
            }
            StringBuilder quoted = new StringBuilder();
            quoted.Append('"');
            int backslashes = 0;
            foreach (char character in argument) {
                if (character == '\\') {
                    backslashes++;
                } else if (character == '"') {
                    quoted.Append('\\', backslashes * 2 + 1);
                    quoted.Append('"');
                    backslashes = 0;
                } else {
                    quoted.Append('\\', backslashes);
                    quoted.Append(character);
                    backslashes = 0;
                }
            }
            quoted.Append('\\', backslashes * 2);
            quoted.Append('"');
            return quoted.ToString();
        }

        internal static bool EmbeddedScriptIsValid()
        {
            using (Stream input = Assembly.GetExecutingAssembly().GetManifestResourceStream(EmbeddedScriptName))
            {
                if (input == null) {
                    return false;
                }
                using (StreamReader reader = new StreamReader(input, Encoding.UTF8, true))
                {
                    string content = reader.ReadToEnd();
                    return content.Contains("Get-AvailableScriptToolsReleases") &&
                        content.Contains("Save-ScriptToolsRelease") &&
                        content.Contains("-script-tools\\.zip");
                }
            }
        }

        internal void RenderPreview(string path)
        {
            ShowInTaskbar = false;
            Opacity = 0D;
            Show();
            try {
                PerformLayout();
                Application.DoEvents();
                using (Bitmap bitmap = new Bitmap(Width, Height))
                {
                    DrawToBitmap(bitmap, new Rectangle(Point.Empty, Size));
                    bitmap.Save(path, System.Drawing.Imaging.ImageFormat.Png);
                }
            } finally {
                Hide();
            }
        }

        internal bool VersionSelectionBindingIsValid()
        {
            populatingReleaseGrid = true;
            releasesGrid.Rows.Clear();
            releasesGrid.Rows.Add("0.1.76", "alpha", "optional", "NearCast-v0.1.76-script-tools.zip", "可用");
            releasesGrid.ClearSelection();
            populatingReleaseGrid = false;
            releasesGrid.Rows[0].Selected = true;
            Application.DoEvents();
            return versionMode.Checked && versionText.Text == "0.1.76" && versionText.Enabled;
        }
    }

    internal static class Program
    {
        [STAThread]
        private static int Main(string[] args)
        {
            if (args.Length == 1 && String.Equals(args[0], "--self-test", StringComparison.OrdinalIgnoreCase)) {
                return DownloaderForm.EmbeddedScriptIsValid() ? 0 : 3;
            }

            if (args.Length == 1 && String.Equals(args[0], "--self-test-mosapi", StringComparison.OrdinalIgnoreCase)) {
                if (!DownloaderForm.EmbeddedScriptIsValid()) {
                    return 3;
                }
                ScriptResult result = DownloaderForm.RunEmbeddedScript(new ScriptRequest {
                    Mode = "list",
                    Version = String.Empty,
                    DownloadDirectory = String.Empty,
                    ListLimit = 2,
                    Force = false
                });
                return result.ExitCode == 0 &&
                    result.StandardOutput.Contains("\"versions\"") &&
                    result.StandardOutput.Contains("script-tools.zip") ? 0 : 4;
            }

            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            if (args.Length == 1 && String.Equals(args[0], "--self-test-ui", StringComparison.OrdinalIgnoreCase)) {
                using (DownloaderForm testForm = new DownloaderForm()) {
                    return testForm.VersionSelectionBindingIsValid() ? 0 : 5;
                }
            }
            if (args.Length == 2 && String.Equals(args[0], "--render-preview", StringComparison.OrdinalIgnoreCase)) {
                using (DownloaderForm preview = new DownloaderForm()) {
                    preview.RenderPreview(Path.GetFullPath(args[1]));
                }
                return 0;
            }
            Application.Run(new DownloaderForm());
            return 0;
        }
    }
}
