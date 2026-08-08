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
[assembly: AssemblyVersion("1.0.0.0")]
[assembly: AssemblyFileVersion("1.0.0.0")]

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
        private readonly ProgressBar progressBar;
        private readonly Button runButton;
        private readonly Button exportButton;
        private readonly Label evidenceHint;
        private readonly Dictionary<string, Dictionary<string, object>> stageData = new Dictionary<string, Dictionary<string, object>>();
        private readonly List<string> jsonLines = new List<string>();
        private string extractedScriptPath;
        private string reportPath;
        private bool running;

        private static readonly string[] StageIds = { "preserve", "bonjour-service", "udp5353", "network", "firewall-vpn", "nearcast", "capture-readiness" };
        private static readonly string[] StageNames = { "现场保护", "Bonjour 服务与服务事件", "UDP 5353 端点与进程", "网络适配器、地址与网络配置", "防火墙、VPN 与虚拟网卡", "NearCast 端口与日志线索", "抓包与后续验证准备" };

        public MainForm()
        {
            Text = "NearCast mDNS 检测工具";
            Font = new Font("Segoe UI", 9F);
            StartPosition = FormStartPosition.CenterScreen;
            ClientSize = new Size(1060, 720);
            MinimumSize = new Size(900, 600);
            BackColor = Color.FromArgb(245, 247, 250);

            var header = new Panel { Dock = DockStyle.Top, Height = 82, BackColor = Color.FromArgb(24, 69, 122) };
            Controls.Add(header);
            header.Controls.Add(new Label { AutoSize = true, Location = new Point(24, 14), ForeColor = Color.White, Font = new Font("Microsoft YaHei UI", 17F, FontStyle.Bold), Text = "NearCast mDNS 检测工具" });
            header.Controls.Add(new Label { AutoSize = true, Location = new Point(26, 49), ForeColor = Color.FromArgb(218, 232, 247), Font = new Font("Microsoft YaHei UI", 9F), Text = "只读采集 Windows Bonjour、UDP 5353、网卡、防火墙和日志证据；不会重启或修改现场" });

            runButton = new Button { Text = "开始检测", Location = new Point(790, 22), Size = new Size(110, 36), Anchor = AnchorStyles.Top | AnchorStyles.Right, BackColor = Color.FromArgb(36, 143, 221), ForeColor = Color.White, FlatStyle = FlatStyle.Flat, Font = new Font("Microsoft YaHei UI", 10F, FontStyle.Bold) };
            runButton.FlatAppearance.BorderSize = 0;
            runButton.Click += delegate { RunDiagnostics(); };
            header.Controls.Add(runButton);
            exportButton = new Button { Text = "导出报告", Location = new Point(914, 22), Size = new Size(110, 36), Anchor = AnchorStyles.Top | AnchorStyles.Right, Enabled = false, BackColor = Color.White, ForeColor = Color.FromArgb(24, 69, 122), FlatStyle = FlatStyle.Flat, Font = new Font("Microsoft YaHei UI", 10F, FontStyle.Bold) };
            exportButton.Click += delegate { ExportReport(); };
            header.Controls.Add(exportButton);

            stagesView = new ListView { Location = new Point(20, 105), Size = new Size(470, 520), Anchor = AnchorStyles.Top | AnchorStyles.Bottom | AnchorStyles.Left, View = View.Details, FullRowSelect = true, GridLines = true, HideSelection = false, MultiSelect = false, BackColor = Color.White };
            stagesView.Columns.Add("检测阶段", 190);
            stagesView.Columns.Add("状态", 90);
            stagesView.Columns.Add("摘要", 360);
            stagesView.ItemSelectionChanged += delegate { ShowSelectedStage(); };
            Controls.Add(stagesView);
            for (int i = 0; i < StageIds.Length; ++i) stagesView.Items.Add(new ListViewItem(new[] { StageNames[i], "待检测", "" }) { Name = StageIds[i] });

            var detailGroup = new GroupBox { Text = "阶段过程、证据与异常原因", Location = new Point(510, 105), Size = new Size(530, 520), Anchor = AnchorStyles.Top | AnchorStyles.Bottom | AnchorStyles.Left | AnchorStyles.Right, Font = new Font("Microsoft YaHei UI", 9F, FontStyle.Bold) };
            Controls.Add(detailGroup);
            detailTextBox = new TextBox { Dock = DockStyle.Fill, Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Both, WordWrap = false, BackColor = Color.White, Font = new Font("Consolas", 9.5F), BorderStyle = BorderStyle.FixedSingle };
            detailGroup.Padding = new Padding(10, 24, 10, 10);
            detailGroup.Controls.Add(detailTextBox);

            progressBar = new ProgressBar { Location = new Point(20, 642), Size = new Size(1020, 10), Anchor = AnchorStyles.Bottom | AnchorStyles.Left | AnchorStyles.Right };
            Controls.Add(progressBar);
            statusLabel = new Label { AutoSize = true, Location = new Point(20, 660), Anchor = AnchorStyles.Bottom | AnchorStyles.Left, ForeColor = Color.FromArgb(80, 90, 105), Text = "准备就绪。建议问题发生后立即运行，不要先重启 NearCast。" };
            Controls.Add(statusLabel);
            evidenceHint = new Label { AutoSize = true, Location = new Point(20, 685), Anchor = AnchorStyles.Bottom | AnchorStyles.Left, ForeColor = Color.FromArgb(110, 118, 128), Text = "抓包阶段只检查工具是否存在；如需 pktmon/Wireshark 抓包，请按阶段说明手动执行。" };
            Controls.Add(evidenceHint);
        }

        private void RunDiagnostics()
        {
            if (running) return;
            running = true;
            runButton.Enabled = false;
            exportButton.Enabled = false;
            stagesView.Items.Clear();
            for (int i = 0; i < StageIds.Length; ++i) stagesView.Items.Add(new ListViewItem(new[] { StageNames[i], "等待", "" }) { Name = StageIds[i] });
            stageData.Clear();
            jsonLines.Clear();
            progressBar.Value = 0;
            progressBar.Maximum = StageIds.Length + 1;
            statusLabel.ForeColor = Color.FromArgb(30, 90, 160);
            statusLabel.Text = "正在只读采集，请保持 NearCast 和设备名称不变…";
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
                statusLabel.Text = "无法启动检测：" + ex.Message;
            }
        }

        private void RunProcess()
        {
            var info = new ProcessStartInfo { FileName = "powershell.exe", WorkingDirectory = Path.GetDirectoryName(extractedScriptPath), UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true, CreateNoWindow = true, Arguments = "-NoProfile -ExecutionPolicy Bypass -File " + Quote(extractedScriptPath) + " -JsonLines -OutputPath " + Quote(reportPath), StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8 };
            try
            {
                using (var process = new Process { StartInfo = info })
                {
                    if (!process.Start()) throw new InvalidOperationException("PowerShell 进程未能启动。");
                    bool timedOut = false;
                    Task watchdog = Task.Run(delegate
                    {
                        if (!process.WaitForExit(120000))
                        {
                            timedOut = true;
                            try { process.Kill(); } catch { }
                        }
                    });
                    string line;
                    while ((line = process.StandardOutput.ReadLine()) != null)
                    {
                        if (!string.IsNullOrWhiteSpace(line)) BeginInvoke(new Action<string>(HandleJsonLine), line);
                    }
                    string error = process.StandardError.ReadToEnd();
                    process.WaitForExit();
                    watchdog.Wait(5000);
                    if (timedOut) error = "检测超过 120 秒，已停止 PowerShell 查询。" + (String.IsNullOrWhiteSpace(error) ? "" : "\r\n" + error);
                    BeginInvoke(new Action<int, string>(DiagnosticsCompleted), process.ExitCode, error);
                }
            }
            catch (Exception ex) { BeginInvoke(new Action<int, string>(DiagnosticsCompleted), -1, ex.ToString()); }
        }

        private void HandleJsonLine(string line)
        {
            jsonLines.Add(line);
            Dictionary<string, object> data;
            try { data = new JavaScriptSerializer().DeserializeObject(line) as Dictionary<string, object>; } catch { return; }
            if (data == null) return;
            string type = Get(data, "type");
            if (type == "stage-start")
            {
                string id = Get(data, "id");
                ListViewItem item = stagesView.Items[id];
                if (item != null) { item.SubItems[1].Text = "进行中"; item.SubItems[2].Text = "正在读取系统证据…"; item.ForeColor = Color.FromArgb(30, 90, 160); item.Selected = true; }
                statusLabel.Text = "正在检测：" + Get(data, "name");
            }
            else if (type == "stage")
            {
                string id = Get(data, "id");
                stageData[id] = data;
                ListViewItem item = stagesView.Items[id];
                if (item != null) { item.SubItems[1].Text = DisplayStatus(Get(data, "status")); item.SubItems[2].Text = Get(data, "summary"); item.ForeColor = StatusColor(Get(data, "status")); }
                progressBar.Value = Math.Min(progressBar.Maximum, progressBar.Value + 1);
                stagesView.Items[id].Selected = true;
                statusLabel.Text = "已完成阶段：" + Get(data, "name");
            }
            else if (type == "summary") { progressBar.Value = progressBar.Maximum; statusLabel.Text = "检测完成：" + DisplayStatus(Get(data, "status")) + "（失败 " + Get(data, "failedCount") + "，警告 " + Get(data, "warningCount") + "）"; }
        }

        private void DiagnosticsCompleted(int exitCode, string error)
        {
            running = false;
            runButton.Enabled = true;
            exportButton.Enabled = File.Exists(reportPath);
            if (exitCode != 0)
            {
                statusLabel.ForeColor = Color.Firebrick;
                statusLabel.Text = "检测进程异常退出：" + (String.IsNullOrWhiteSpace(error) ? "exit code " + exitCode : error.Trim());
            }
            else if (statusLabel.Text.StartsWith("检测完成", StringComparison.Ordinal)) statusLabel.ForeColor = Color.FromArgb(25, 120, 70);
        }

        private void ShowSelectedStage()
        {
            if (stagesView.SelectedItems.Count == 0) return;
            Dictionary<string, object> data;
            if (!stageData.TryGetValue(stagesView.SelectedItems[0].Name, out data)) { detailTextBox.Text = "该阶段尚未完成。"; return; }
            var builder = new StringBuilder();
            builder.AppendLine("阶段：" + Get(data, "name"));
            builder.AppendLine("状态：" + DisplayStatus(Get(data, "status")));
            builder.AppendLine("摘要：" + Get(data, "summary"));
            builder.AppendLine("异常原因/解释：" + Get(data, "reason"));
            builder.AppendLine();
            builder.AppendLine("证据：");
            object[] evidence = data.ContainsKey("evidence") ? data["evidence"] as object[] : null;
            if (evidence != null) foreach (object line in evidence) builder.AppendLine("  " + Convert.ToString(line));
            detailTextBox.Text = builder.ToString();
        }

        private void ExportReport()
        {
            if (!File.Exists(reportPath)) return;
            using (var dialog = new SaveFileDialog { Filter = "JSON 报告|*.json|文本报告|*.txt", FileName = "nearcast-mdns-diagnostic-" + DateTime.Now.ToString("yyyyMMdd-HHmmss") + ".json" })
            {
                if (dialog.ShowDialog(this) != DialogResult.OK) return;
                File.Copy(reportPath, dialog.FileName, true);
                statusLabel.Text = "报告已保存：" + dialog.FileName;
            }
        }

        private string ExtractScript()
        {
            string path = Path.Combine(Path.GetTempPath(), "NearCastMdnsDiagnostics", Guid.NewGuid().ToString("N") + ".ps1");
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            using (Stream input = Assembly.GetExecutingAssembly().GetManifestResourceStream("NearCast.InvokeNearCastMdnsDiagnostics.ps1"))
            {
                if (input == null) throw new InvalidOperationException("检测脚本资源缺失。");
                using (var output = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.Read)) input.CopyTo(output);
            }
            return path;
        }

        private static string Get(Dictionary<string, object> data, string key) { object value; return data.TryGetValue(key, out value) && value != null ? Convert.ToString(value) : ""; }
        private static Color StatusColor(string status) { return status == "Passed" ? Color.FromArgb(25, 120, 70) : status == "Warning" ? Color.DarkOrange : status == "Failed" ? Color.Firebrick : Color.Black; }
        private static string DisplayStatus(string status) { return status == "Passed" ? "通过" : status == "Warning" ? "警告" : status == "Failed" ? "失败" : status; }
        private static string Quote(string value) { return "\"" + value.Replace("\"", "\\\"") + "\""; }

        protected override void OnFormClosed(FormClosedEventArgs e)
        {
            base.OnFormClosed(e);
            try { if (!String.IsNullOrWhiteSpace(extractedScriptPath)) File.Delete(extractedScriptPath); } catch { }
        }
    }
}
