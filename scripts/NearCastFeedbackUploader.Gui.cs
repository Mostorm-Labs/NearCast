using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Reflection;
using System.Text;
using System.Windows.Forms;

[assembly: AssemblyTitle("NearHub Cast Feedback Uploader")]
[assembly: AssemblyProduct("NearHub Cast Feedback Uploader")]
[assembly: AssemblyCompany("Mostorm Labs")]
[assembly: AssemblyVersion("1.0.0.0")]
[assembly: AssemblyFileVersion("1.0.0.0")]

namespace NearCast.Tools
{
    internal sealed class FeedbackRequest
    {
        public string InstallDir;
        public string Email;
        public string Message;
        public bool DryRun;
    }

    internal sealed class FeedbackResult
    {
        public int ExitCode;
        public string Output;
        public string Error;
    }

    internal sealed class FeedbackForm : Form
    {
        private const string UploadScriptResource = "NearCast.UploadNearCastLogs.ps1";
        private readonly TextBox installDir = new TextBox();
        private readonly TextBox email = new TextBox();
        private readonly TextBox message = new TextBox();
        private readonly Button browseButton = new Button();
        private readonly Button uploadButton = new Button();
        private readonly Button dryRunButton = new Button();
        private readonly TextBox output = new TextBox();
        private readonly ProgressBar progress = new ProgressBar();
        private readonly Label status = new Label();
        private readonly BackgroundWorker worker = new BackgroundWorker();
        private bool busy;

        public FeedbackForm()
        {
            Text = "NearHub Cast 日志反馈上传";
            StartPosition = FormStartPosition.CenterScreen;
            MinimumSize = new Size(720, 500);
            Size = new Size(820, 590);
            Font = new Font("Segoe UI", 9F, FontStyle.Regular, GraphicsUnit.Point);
            BuildLayout();
            installDir.Text = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "NearCast");
            email.Text = "developer@auditoryworks.tech";
            message.Text = "NearHub Cast diagnostic log upload.";
            worker.DoWork += WorkerDoWork;
            worker.RunWorkerCompleted += WorkerCompleted;
            browseButton.Click += BrowseButtonClick;
            uploadButton.Click += delegate { Start(false); };
            dryRunButton.Click += delegate { Start(true); };
            UpdateControls();
        }

        private void BuildLayout()
        {
            TableLayoutPanel root = new TableLayoutPanel();
            root.Dock = DockStyle.Fill;
            root.Padding = new Padding(12);
            root.ColumnCount = 1;
            root.RowCount = 5;
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            root.RowStyles.Add(new RowStyle(SizeType.Percent, 100F));
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            Controls.Add(root);

            Label intro = new Label();
            intro.AutoSize = true;
            intro.Text = "收集 NearHub Cast 安装目录中的 nearcast-*.log，压缩后上传到 Mosapi feedback。默认不上传安装目录外的文件。";
            root.Controls.Add(intro, 0, 0);

            TableLayoutPanel fields = new TableLayoutPanel();
            fields.Dock = DockStyle.Top;
            fields.AutoSize = true;
            fields.ColumnCount = 3;
            fields.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            fields.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100F));
            fields.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            fields.Controls.Add(NewLabel("NearHub Cast 安装目录："), 0, 0);
            installDir.Dock = DockStyle.Fill;
            fields.Controls.Add(installDir, 1, 0);
            browseButton.Text = "浏览...";
            browseButton.AutoSize = true;
            fields.Controls.Add(browseButton, 2, 0);
            fields.Controls.Add(NewLabel("邮箱："), 0, 1);
            email.Dock = DockStyle.Fill;
            fields.Controls.Add(email, 1, 1);
            fields.SetColumnSpan(email, 2);
            root.Controls.Add(fields, 0, 1);

            GroupBox messageGroup = new GroupBox();
            messageGroup.Text = "反馈内容（可选）";
            messageGroup.Dock = DockStyle.Top;
            messageGroup.Height = 92;
            messageGroup.Padding = new Padding(8, 7, 8, 8);
            message.Multiline = true;
            message.ScrollBars = ScrollBars.Vertical;
            message.Dock = DockStyle.Fill;
            messageGroup.Controls.Add(message);
            root.Controls.Add(messageGroup, 0, 2);

            GroupBox outputGroup = new GroupBox();
            outputGroup.Text = "上传结果";
            outputGroup.Dock = DockStyle.Fill;
            outputGroup.Padding = new Padding(8, 7, 8, 8);
            output.Multiline = true;
            output.ReadOnly = true;
            output.ScrollBars = ScrollBars.Vertical;
            output.BackColor = SystemColors.Window;
            output.Dock = DockStyle.Fill;
            outputGroup.Controls.Add(output);
            root.Controls.Add(outputGroup, 0, 3);

            FlowLayoutPanel actions = new FlowLayoutPanel();
            actions.Dock = DockStyle.Fill;
            actions.FlowDirection = FlowDirection.RightToLeft;
            actions.WrapContents = false;
            uploadButton.Text = "上传日志";
            uploadButton.AutoSize = true;
            uploadButton.Padding = new Padding(10, 3, 10, 3);
            dryRunButton.Text = "仅生成 ZIP";
            dryRunButton.AutoSize = true;
            dryRunButton.Padding = new Padding(10, 3, 10, 3);
            status.AutoSize = true;
            status.Margin = new Padding(0, 8, 20, 0);
            actions.Controls.Add(uploadButton);
            actions.Controls.Add(dryRunButton);
            actions.Controls.Add(status);
            progress.Width = 140;
            progress.Height = 8;
            progress.Style = ProgressBarStyle.Blocks;
            progress.Margin = new Padding(0, 8, 12, 0);
            actions.Controls.Add(progress);
            root.Controls.Add(actions, 0, 4);
        }

        private static Label NewLabel(string value)
        {
            Label result = new Label();
            result.Text = value;
            result.AutoSize = true;
            result.Anchor = AnchorStyles.Left;
            result.Margin = new Padding(0, 5, 8, 4);
            return result;
        }

        private void BrowseButtonClick(object sender, EventArgs e)
        {
            using (FolderBrowserDialog dialog = new FolderBrowserDialog())
            {
                dialog.Description = "选择 NearHub Cast 安装目录";
                if (Directory.Exists(installDir.Text)) dialog.SelectedPath = installDir.Text;
                if (dialog.ShowDialog(this) == DialogResult.OK) installDir.Text = dialog.SelectedPath;
            }
        }

        private void Start(bool dryRun)
        {
            if (worker.IsBusy) return;
            if (!Directory.Exists(installDir.Text.Trim())) {
                MessageBox.Show(this, "NearHub Cast 安装目录不存在。", "无法上传", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            if (String.IsNullOrWhiteSpace(email.Text) || !System.Text.RegularExpressions.Regex.IsMatch(email.Text.Trim(), "^[^@\\s]+@[^@\\s]+\\.[^@\\s]+$")) {
                MessageBox.Show(this, "请输入有效邮箱地址。", "无法上传", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                email.Focus();
                return;
            }
            if (!dryRun && MessageBox.Show(this, "日志可能包含设备和运行诊断信息，将上传到 Mosapi。是否继续？", "确认上传", MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes) return;
            FeedbackRequest request = new FeedbackRequest {
                InstallDir = installDir.Text.Trim(), Email = email.Text.Trim(), Message = message.Text, DryRun = dryRun
            };
            busy = true;
            output.Clear();
            status.Text = dryRun ? "正在生成 ZIP..." : "正在上传日志...";
            progress.Style = ProgressBarStyle.Marquee;
            UpdateControls();
            worker.RunWorkerAsync(request);
        }

        private void UpdateControls()
        {
            bool enabled = !busy;
            installDir.Enabled = enabled;
            email.Enabled = enabled;
            message.Enabled = enabled;
            browseButton.Enabled = enabled;
            uploadButton.Enabled = enabled;
            dryRunButton.Enabled = enabled;
        }

        private void WorkerDoWork(object sender, DoWorkEventArgs e)
        {
            e.Result = RunScript((FeedbackRequest)e.Argument);
        }

        private void WorkerCompleted(object sender, RunWorkerCompletedEventArgs e)
        {
            busy = false;
            progress.Style = ProgressBarStyle.Blocks;
            UpdateControls();
            if (e.Error != null) {
                status.Text = "失败";
                output.Text = e.Error.Message;
                return;
            }
            FeedbackResult result = (FeedbackResult)e.Result;
            output.Text = (result.Output ?? String.Empty) + (String.IsNullOrWhiteSpace(result.Error) ? String.Empty : Environment.NewLine + result.Error);
            if (result.ExitCode == 0) {
                status.Text = "完成";
                MessageBox.Show(this, "日志处理完成。详细结果已显示在窗口中。", "NearHub Cast 日志", MessageBoxButtons.OK, MessageBoxIcon.Information);
            } else {
                status.Text = "失败";
                MessageBox.Show(this, "日志上传失败，请查看结果窗口。", "NearHub Cast 日志", MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        private static FeedbackResult RunScript(FeedbackRequest request)
        {
            string root = Path.Combine(Path.GetTempPath(), "NearCastFeedbackUploader", Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            try {
                string script = Path.Combine(root, "Upload-NearCastLogs.ps1");
                ExtractResource(UploadScriptResource, script);
                ListBuilder arguments = new ListBuilder();
                arguments.Add("-NoProfile");
                arguments.Add("-ExecutionPolicy");
                arguments.Add("Bypass");
                arguments.Add("-File");
                arguments.Add(script);
                arguments.Add("-InstallDir");
                arguments.Add(request.InstallDir);
                arguments.Add("-Email");
                arguments.Add(request.Email);
                arguments.Add("-Message");
                arguments.Add(request.Message ?? String.Empty);
                arguments.Add("-JsonOnly");
                arguments.Add("-NoProgress");
                if (request.DryRun) arguments.Add("-DryRun");
                ProcessStartInfo start = new ProcessStartInfo {
                    FileName = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "WindowsPowerShell", "v1.0", "powershell.exe"),
                    Arguments = arguments.ToCommandLine(), UseShellExecute = false, CreateNoWindow = true,
                    RedirectStandardOutput = true, RedirectStandardError = true,
                    StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8
                };
                using (Process process = Process.Start(start)) {
                    string stdout = process.StandardOutput.ReadToEnd();
                    string stderr = process.StandardError.ReadToEnd();
                    process.WaitForExit();
                    return new FeedbackResult { ExitCode = process.ExitCode, Output = stdout, Error = stderr };
                }
            } finally {
                try { Directory.Delete(root, true); } catch { }
            }
        }

        private static void ExtractResource(string name, string path)
        {
            using (Stream input = Assembly.GetExecutingAssembly().GetManifestResourceStream(name)) {
                if (input == null) throw new InvalidOperationException("EXE 中缺少资源：" + name);
                using (FileStream output = File.Create(path)) input.CopyTo(output);
            }
        }

        internal static bool EmbeddedResourcesAreValid()
        {
            using (Stream input = Assembly.GetExecutingAssembly().GetManifestResourceStream(UploadScriptResource)) {
                if (input == null) return false;
                using (StreamReader reader = new StreamReader(input, Encoding.UTF8, true)) return reader.ReadToEnd().Contains("Invoke-MosapiUpload");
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
                using (Bitmap bitmap = new Bitmap(Width, Height)) {
                    DrawToBitmap(bitmap, new Rectangle(Point.Empty, Size));
                    bitmap.Save(path, System.Drawing.Imaging.ImageFormat.Png);
                }
            } finally { Hide(); }
        }
    }

    internal sealed class ListBuilder
    {
        private readonly System.Collections.Generic.List<string> values = new System.Collections.Generic.List<string>();
        public void Add(string value) { values.Add(value ?? String.Empty); }
        public string ToCommandLine()
        {
            StringBuilder result = new StringBuilder();
            foreach (string value in values) {
                if (result.Length > 0) result.Append(' ');
                result.Append(Quote(value));
            }
            return result.ToString();
        }
        private static string Quote(string value)
        {
            if (value.Length > 0 && value.IndexOfAny(new[] { ' ', '\t', '\n', '"' }) < 0) return value;
            StringBuilder result = new StringBuilder("\"");
            int slashes = 0;
            foreach (char ch in value) {
                if (ch == '\\') slashes++;
                else if (ch == '"') { result.Append('\\', slashes * 2 + 1); result.Append('"'); slashes = 0; }
                else { result.Append('\\', slashes); result.Append(ch); slashes = 0; }
            }
            result.Append('\\', slashes * 2);
            result.Append('"');
            return result.ToString();
        }
    }

    internal static class Program
    {
        [STAThread]
        private static int Main(string[] args)
        {
            if (args.Length == 1 && String.Equals(args[0], "--self-test", StringComparison.OrdinalIgnoreCase)) return FeedbackForm.EmbeddedResourcesAreValid() ? 0 : 3;
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            if (args.Length == 2 && String.Equals(args[0], "--render-preview", StringComparison.OrdinalIgnoreCase)) {
                using (FeedbackForm form = new FeedbackForm()) form.RenderPreview(Path.GetFullPath(args[1]));
                return 0;
            }
            Application.Run(new FeedbackForm());
            return 0;
        }
    }
}
