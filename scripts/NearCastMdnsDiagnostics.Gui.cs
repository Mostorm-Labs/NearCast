using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Reflection;
using System.Text;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;

[assembly: AssemblyTitle("NearCast mDNS Diagnostics")]
[assembly: AssemblyProduct("NearCast mDNS Diagnostics")]
[assembly: AssemblyDescription("Read-only Windows Bonjour and mDNS evidence collector.")]
[assembly: AssemblyVersion("1.1.0.0")]
[assembly: AssemblyFileVersion("1.1.0.0")]

namespace NearCastMdnsDiagnostics
{
    internal static class Program
    {
        [STAThread]
        private static void Main()
        {
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new MainForm());
        }
    }

    internal sealed class MainForm : Form
    {
        private readonly ListView stagesView;
        private readonly TextBox detailTextBox;
        private readonly Label statusLabel;
        private readonly Label evidenceHint;
        private readonly Label titleLabel;
        private readonly Label subtitleLabel;
        private readonly GroupBox detailGroup;
        private readonly ProgressBar progressBar;
        private readonly Button runButton;
        private readonly Button exportButton;
        private readonly ComboBox languageCombo;
        private readonly Dictionary<string, Dictionary<string, object>> stageData = new Dictionary<string, Dictionary<string, object>>();
        private string extractedScriptPath;
        private string reportPath;
        private bool running;
        private bool chinese;

        private static readonly string[] StageIds = { "preserve", "bonjour-service", "udp5353", "network", "firewall-vpn", "nearcast", "capture-readiness" };
        private static readonly string[] EnglishStages = { "Preserve live evidence", "Bonjour service and events", "UDP 5353 endpoints and process", "Adapters, addresses and network profile", "Firewall, VPN and virtual adapters", "NearCast ports and log clues", "Packet-capture readiness" };
        private static readonly string[] ChineseStages = { "现场保护", "Bonjour 服务与服务事件", "UDP 5353 端点与进程", "网络适配器、地址与网络配置", "防火墙、VPN 与虚拟网卡", "NearCast 端口与日志线索", "抓包与后续验证准备" };

        public MainForm()
        {
            Text = "NearCast mDNS Diagnostics";
            Font = new Font("Segoe UI", 9F);
            StartPosition = FormStartPosition.CenterScreen;
            ClientSize = new Size(1060, 720);
            MinimumSize = new Size(900, 600);
            BackColor = Color.FromArgb(245, 247, 250);

            var header = new Panel { Dock = DockStyle.Top, Height = 82, BackColor = Color.FromArgb(24, 69, 122) };
            Controls.Add(header);
            titleLabel = new Label { AutoSize = true, Location = new Point(24, 14), ForeColor = Color.White, Font = new Font("Segoe UI", 17F, FontStyle.Bold) };
            subtitleLabel = new Label { AutoSize = true, Location = new Point(26, 49), ForeColor = Color.FromArgb(218, 232, 247), Font = new Font("Segoe UI", 9F) };
            header.Controls.Add(titleLabel);
            header.Controls.Add(subtitleLabel);

            languageCombo = new ComboBox { Location = new Point(650, 28), Size = new Size(125, 28), Anchor = AnchorStyles.Top | AnchorStyles.Right, DropDownStyle = ComboBoxStyle.DropDownList };
            languageCombo.Items.AddRange(new object[] { "English", "中文" });
            languageCombo.SelectedIndex = 0;
            languageCombo.SelectedIndexChanged += delegate { chinese = languageCombo.SelectedIndex == 1; ApplyLanguage(); };
            header.Controls.Add(languageCombo);

            runButton = new Button { Location = new Point(790, 22), Size = new Size(110, 36), Anchor = AnchorStyles.Top | AnchorStyles.Right, BackColor = Color.FromArgb(36, 143, 221), ForeColor = Color.White, FlatStyle = FlatStyle.Flat, Font = new Font("Segoe UI", 10F, FontStyle.Bold) };
            runButton.FlatAppearance.BorderSize = 0;
            runButton.Click += delegate { RunDiagnostics(); };
            header.Controls.Add(runButton);
            exportButton = new Button { Location = new Point(914, 22), Size = new Size(110, 36), Anchor = AnchorStyles.Top | AnchorStyles.Right, Enabled = false, BackColor = Color.White, ForeColor = Color.FromArgb(24, 69, 122), FlatStyle = FlatStyle.Flat, Font = new Font("Segoe UI", 10F, FontStyle.Bold) };
            exportButton.Click += delegate { ExportReport(); };
            header.Controls.Add(exportButton);

            stagesView = new ListView { Location = new Point(20, 105), Size = new Size(470, 520), Anchor = AnchorStyles.Top | AnchorStyles.Bottom | AnchorStyles.Left, View = View.Details, FullRowSelect = true, GridLines = true, HideSelection = false, MultiSelect = false, BackColor = Color.White };
            stagesView.Columns.Add("Stage", 190);
            stagesView.Columns.Add("Status", 90);
            stagesView.Columns.Add("Summary", 360);
            stagesView.ItemSelectionChanged += delegate { ShowSelectedStage(); };
            Controls.Add(stagesView);

            detailGroup = new GroupBox { Location = new Point(510, 105), Size = new Size(530, 520), Anchor = AnchorStyles.Top | AnchorStyles.Bottom | AnchorStyles.Left | AnchorStyles.Right, Font = new Font("Segoe UI", 9F, FontStyle.Bold) };
            Controls.Add(detailGroup);
            detailTextBox = new TextBox { Dock = DockStyle.Fill, Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Both, WordWrap = false, BackColor = Color.White, Font = new Font("Consolas", 9.5F), BorderStyle = BorderStyle.FixedSingle };
            detailGroup.Padding = new Padding(10, 24, 10, 10);
            detailGroup.Controls.Add(detailTextBox);

            progressBar = new ProgressBar { Location = new Point(20, 642), Size = new Size(1020, 10), Anchor = AnchorStyles.Bottom | AnchorStyles.Left | AnchorStyles.Right };
            Controls.Add(progressBar);
            statusLabel = new Label { AutoSize = true, Location = new Point(20, 660), Anchor = AnchorStyles.Bottom | AnchorStyles.Left, ForeColor = Color.FromArgb(80, 90, 105) };
            Controls.Add(statusLabel);
            evidenceHint = new Label { AutoSize = true, Location = new Point(20, 685), Anchor = AnchorStyles.Bottom | AnchorStyles.Left, ForeColor = Color.FromArgb(110, 118, 128) };
            Controls.Add(evidenceHint);

            ApplyLanguage();
            ResetStageRows("待检测");
        }

        private void ApplyLanguage()
        {
            Text = chinese ? "NearCast mDNS 检测工具" : "NearCast mDNS Diagnostics";
            titleLabel.Text = chinese ? "NearCast mDNS 检测工具" : "NearCast mDNS Diagnostics";
            subtitleLabel.Text = chinese ? "只读采集 Windows Bonjour、UDP 5353、网卡、防火墙和日志证据；不会重启或修改现场" : "Read-only Windows Bonjour, UDP 5353, adapter, firewall and log evidence; no restart or live-state changes";
            runButton.Text = chinese ? "开始检测" : "Run diagnostics";
            exportButton.Text = chinese ? "导出报告" : "Export report";
            stagesView.Columns[0].Text = chinese ? "检测阶段" : "Stage";
            stagesView.Columns[1].Text = chinese ? "状态" : "Status";
            stagesView.Columns[2].Text = chinese ? "摘要" : "Summary";
            detailGroup.Text = chinese ? "阶段过程、证据与异常原因" : "Stage process, evidence and cause";
            statusLabel.Text = chinese ? "准备就绪。建议问题发生后立即运行，不要先重启 NearCast。" : "Ready. Run immediately after the issue; do not restart NearCast first.";
            evidenceHint.Text = chinese ? "抓包阶段只检查工具是否存在；如需 pktmon/Wireshark 抓包，请按阶段说明手动执行。" : "Capture readiness only checks available tools; follow the stage instructions to capture with pktmon/Wireshark.";
            ResetStageRows(chinese ? "待检测" : "Pending");
        }

        private void ResetStageRows(string status)
        {
            stagesView.Items.Clear();
            string[] names = chinese ? ChineseStages : EnglishStages;
            for (int i = 0; i < StageIds.Length; ++i) stagesView.Items.Add(new ListViewItem(new[] { names[i], status, "" }) { Name = StageIds[i] });
        }

        private void RunDiagnostics()
        {
            if (running) return;
            running = true;
            runButton.Enabled = false;
            exportButton.Enabled = false;
            ResetStageRows(chinese ? "等待" : "Waiting");
            stageData.Clear();
            progressBar.Value = 0;
            progressBar.Maximum = StageIds.Length + 1;
            statusLabel.ForeColor = Color.FromArgb(30, 90, 160);
            statusLabel.Text = chinese ? "正在只读采集，请保持 NearCast 和设备名称不变…" : "Collecting read-only evidence; keep NearCast and its name unchanged…";
            detailTextBox.Clear();
            try
            {
                extractedScriptPath = ExtractScript();
                reportPath = Path.Combine(Path.GetTempPath(), "NearCastMdnsDiagnostics", Guid.NewGuid().ToString("N") + ".json");
                Directory.CreateDirectory(Path.GetDirectoryName(reportPath));
                Task.Run(delegate { RunProcess(); });
            }
            catch (Exception ex)
            {
                running = false;
                runButton.Enabled = true;
                statusLabel.ForeColor = Color.Firebrick;
                statusLabel.Text = (chinese ? "无法启动检测：" : "Unable to start diagnostics: ") + ex.Message;
            }
        }

        private void RunProcess()
        {
            string language = chinese ? "zh" : "en";
            var info = new ProcessStartInfo { FileName = "powershell.exe", WorkingDirectory = Path.GetDirectoryName(extractedScriptPath), UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true, CreateNoWindow = true, Arguments = "-NoProfile -ExecutionPolicy Bypass -File " + Quote(extractedScriptPath) + " -JsonLines -Language " + language + " -OutputPath " + Quote(reportPath), StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8 };
            try
            {
                using (var process = new Process { StartInfo = info })
                {
                    if (!process.Start()) throw new InvalidOperationException("PowerShell process could not start.");
                    bool timedOut = false;
                    Task watchdog = Task.Run(delegate { if (!process.WaitForExit(120000)) { timedOut = true; try { process.Kill(); } catch { } } });
                    string line;
                    while ((line = process.StandardOutput.ReadLine()) != null) if (!String.IsNullOrWhiteSpace(line)) BeginInvoke(new Action<string>(HandleJsonLine), line);
                    string error = process.StandardError.ReadToEnd();
                    process.WaitForExit();
                    watchdog.Wait(5000);
                    if (timedOut) error = (chinese ? "检测超过 120 秒，已停止 PowerShell 查询。" : "Diagnostics exceeded 120 seconds; PowerShell queries were stopped.") + (String.IsNullOrWhiteSpace(error) ? "" : "\r\n" + error);
                    BeginInvoke(new Action<int, string>(DiagnosticsCompleted), process.ExitCode, error);
                }
            }
            catch (Exception ex) { BeginInvoke(new Action<int, string>(DiagnosticsCompleted), -1, ex.ToString()); }
        }

        private void HandleJsonLine(string line)
        {
            Dictionary<string, object> data;
            try { data = new JavaScriptSerializer().DeserializeObject(line) as Dictionary<string, object>; } catch { return; }
            if (data == null) return;
            string type = Get(data, "type");
            string id = Get(data, "id");
            ListViewItem item = stagesView.Items[id];
            if (type == "stage-start")
            {
                if (item != null) { item.SubItems[1].Text = chinese ? "进行中" : "Running"; item.SubItems[2].Text = chinese ? "正在读取系统证据…" : "Reading system evidence…"; item.ForeColor = Color.FromArgb(30, 90, 160); item.Selected = true; }
                statusLabel.Text = (chinese ? "正在检测：" : "Running: ") + Get(data, "name");
            }
            else if (type == "stage")
            {
                stageData[id] = data;
                if (item != null) { item.SubItems[1].Text = DisplayStatus(Get(data, "status")); item.SubItems[2].Text = Get(data, "summary"); item.ForeColor = StatusColor(Get(data, "status")); item.Selected = true; }
                progressBar.Value = Math.Min(progressBar.Maximum, progressBar.Value + 1);
                statusLabel.Text = (chinese ? "已完成阶段：" : "Completed: ") + Get(data, "name");
            }
            else if (type == "summary") { progressBar.Value = progressBar.Maximum; statusLabel.Text = (chinese ? "检测完成：" : "Diagnostics complete: ") + DisplayStatus(Get(data, "status")) + (chinese ? "（失败 " : " (failed ") + Get(data, "failedCount") + (chinese ? "，警告 " : ", warnings ") + Get(data, "warningCount") + (chinese ? "）" : ")"); }
        }

        private void DiagnosticsCompleted(int exitCode, string error)
        {
            running = false;
            runButton.Enabled = true;
            exportButton.Enabled = File.Exists(reportPath);
            if (exitCode != 0) { statusLabel.ForeColor = Color.Firebrick; statusLabel.Text = (chinese ? "检测进程异常退出：" : "Diagnostics exited unexpectedly: ") + (String.IsNullOrWhiteSpace(error) ? "exit code " + exitCode : error.Trim()); }
            else statusLabel.ForeColor = Color.FromArgb(25, 120, 70);
        }

        private void ShowSelectedStage()
        {
            if (stagesView.SelectedItems.Count == 0) return;
            Dictionary<string, object> data;
            if (!stageData.TryGetValue(stagesView.SelectedItems[0].Name, out data)) { detailTextBox.Text = chinese ? "该阶段尚未完成。" : "This stage has not completed."; return; }
            var builder = new StringBuilder();
            builder.AppendLine((chinese ? "阶段：" : "Stage: ") + Get(data, "name"));
            builder.AppendLine((chinese ? "状态：" : "Status: ") + DisplayStatus(Get(data, "status")));
            builder.AppendLine((chinese ? "摘要：" : "Summary: ") + Get(data, "summary"));
            builder.AppendLine((chinese ? "异常原因/解释：" : "Cause / explanation: ") + Get(data, "reason"));
            builder.AppendLine();
            builder.AppendLine(chinese ? "证据：" : "Evidence:");
            object[] evidence = data.ContainsKey("evidence") ? data["evidence"] as object[] : null;
            if (evidence != null) foreach (object line in evidence) builder.AppendLine("  " + Convert.ToString(line));
            detailTextBox.Text = builder.ToString();
        }

        private void ExportReport()
        {
            if (!File.Exists(reportPath)) return;
            using (var dialog = new SaveFileDialog { Filter = chinese ? "JSON 报告|*.json|文本报告|*.txt" : "JSON report|*.json|Text report|*.txt", FileName = "nearcast-mdns-diagnostic-" + DateTime.Now.ToString("yyyyMMdd-HHmmss") + ".json" })
            {
                if (dialog.ShowDialog(this) != DialogResult.OK) return;
                File.Copy(reportPath, dialog.FileName, true);
                statusLabel.Text = (chinese ? "报告已保存：" : "Report saved: ") + dialog.FileName;
            }
        }

        private string ExtractScript()
        {
            string path = Path.Combine(Path.GetTempPath(), "NearCastMdnsDiagnostics", Guid.NewGuid().ToString("N") + ".ps1");
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            using (Stream input = Assembly.GetExecutingAssembly().GetManifestResourceStream("NearCast.InvokeNearCastMdnsDiagnostics.ps1"))
            {
                if (input == null) throw new InvalidOperationException(chinese ? "检测脚本资源缺失。" : "Diagnostics script resource is missing.");
                using (var output = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.Read)) input.CopyTo(output);
            }
            return path;
        }

        private static string Get(Dictionary<string, object> data, string key) { object value; return data.TryGetValue(key, out value) && value != null ? Convert.ToString(value) : ""; }
        private static Color StatusColor(string status) { return status == "Passed" ? Color.FromArgb(25, 120, 70) : status == "Warning" ? Color.DarkOrange : status == "Failed" ? Color.Firebrick : Color.Black; }
        private string DisplayStatus(string status) { return chinese ? (status == "Passed" ? "通过" : status == "Warning" ? "警告" : status == "Failed" ? "失败" : status) : status; }
        private static string Quote(string value) { return "\"" + value.Replace("\"", "\\\"") + "\""; }

        protected override void OnFormClosed(FormClosedEventArgs e)
        {
            base.OnFormClosed(e);
            try { if (!String.IsNullOrWhiteSpace(extractedScriptPath)) File.Delete(extractedScriptPath); } catch { }
        }
    }
}
