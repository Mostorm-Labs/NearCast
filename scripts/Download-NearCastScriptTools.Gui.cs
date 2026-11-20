using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Web.Script.Serialization;
using System.Windows.Forms;

[assembly: AssemblyTitle("NearHub Cast Tools Manager")]
[assembly: AssemblyProduct("NearHub Cast Tools Manager")]
[assembly: AssemblyCompany("Mostorm Labs")]
[assembly: AssemblyVersion("1.5.3.0")]
[assembly: AssemblyFileVersion("1.5.3.0")]

namespace NearCast.Tools
{
    internal sealed class ScriptResult
    {
        public int ExitCode;
        public string Operation;
        public string StandardOutput;
        public string StandardError;
        public string JsonOutput;
    }

    internal sealed class OperationRequest
    {
        public string Operation;
        public string Version;
        public string DownloadDirectory;
        public string NearCastTarget;
        public string RunArguments;
        public string ReceiverManagedRunArguments;
        public string FeedbackEmail;
        public string FeedbackMessage;
        public int ListLimit;
        public string ReleaseFilter;
        public bool Force;
        public bool UseSystemProxy = true;
    }

    internal sealed class OperationProgress
    {
        public string Type;
        public string Path;
        public int Percent;
        public long ReceivedBytes;
        public long TotalBytes;
        public bool Reused;
    }

    internal sealed class InstalledVersionInfo
    {
        public bool Installed;
        public string Version;
        public string Source;
        public string InstallDirectory;
        public string ExecutablePath;
    }

    internal sealed class RunningNearCastInfo
    {
        public int ProcessCount;
        public int InaccessiblePathCount;
        public string[] ProcessDescriptions;
    }

    internal enum ProcessStageState
    {
        Pending,
        Running,
        Success,
        Warning,
        Failed,
        Skipped
    }

    internal sealed class ProcessStageRow
    {
        public Label Indicator;
        public Label Detail;
    }

    internal sealed class DownloaderForm : Form
    {
        private const string ProgressEventPrefix = "__NEARCAST_PROGRESS__";
        private const string DownloadScriptResource = "NearCast.DownloadScriptTools.ps1";
        private const string InstallScriptResource = "NearCast.InstallLatest.ps1";
        private const string InstallPrerequisitesResource = "NearCast.InstallPrerequisites.psm1";
        private const string RunBatchResource = "NearCast.RunNearCast.bat";
        private const string RunnerResource = "NearCast.RunNearCast.ps1";
        private const string ContractResource = "NearCast.LaunchContract.json";
        private const string DiagnosticsResource = "NearCast.RunDiagnostics.ps1";
        private const string StopScriptResource = "NearCast.StopNearCast.ps1";
        private const string UploadLogsResource = "NearCast.UploadNearCastLogs.ps1";

        private readonly RadioButton latestMode = new RadioButton();
        private readonly RadioButton versionMode = new RadioButton();
        private readonly TextBox versionText = new TextBox();
        private readonly NumericUpDown listLimit = new NumericUpDown();
        private readonly ComboBox releaseFilter = new ComboBox();
        private readonly Button queryButton = new Button();
        private readonly TextBox downloadDirectory = new TextBox();
        private readonly Button browseDownloadButton = new Button();
        private readonly CheckBox forceCheck = new CheckBox();
        private readonly CheckBox useSystemProxyCheck = new CheckBox();
        private readonly Button downloadToolsButton = new Button();
        private readonly Button downloadMsiButton = new Button();
        private readonly Button installMsiButton = new Button();
        private readonly Button installRunButton = new Button();
        private readonly Button openFolderButton = new Button();
        private readonly DataGridView releasesGrid = new DataGridView();
        private readonly TextBox nearCastTarget = new TextBox();
        private readonly Button browseNearCastButton = new Button();
        private readonly TextBox installedVersionText = new TextBox();
        private readonly Button refreshInstalledVersionButton = new Button();
        private readonly Label runningStatusIndicator = new Label();
        private readonly Label runningStatusText = new Label();
        private readonly TextBox runningPathsText = new TextBox();
        private readonly Button refreshRunningStatusButton = new Button();
        private readonly TextBox runArguments = new TextBox();
        private readonly Button configureLaunchButton = new Button();
        private LaunchOptions launchOptions = LaunchOptions.Load();
        private string extraRunArguments = String.Empty;
        private readonly Button runNearCastButton = new Button();
        private readonly Button stopNearCastButton = new Button();
        private readonly TextBox feedbackEmail = new TextBox();
        private readonly TextBox feedbackMessage = new TextBox();
        private readonly Button uploadLogsButton = new Button();
        private readonly TextBox logText = new TextBox();
        private readonly ProgressBar progress = new ProgressBar();
        private readonly ToolStripStatusLabel statusLabel = new ToolStripStatusLabel();
        private readonly BackgroundWorker worker = new BackgroundWorker();
        private ProcessStageRow installStage;
        private ProcessStageRow vcRuntimeStage;
        private ProcessStageRow gstreamerStage;
        private ProcessStageRow launchStage;
        private ProcessStageRow stopStage;
        private bool populatingReleaseGrid;
        private bool busy;
        private string activeOperation = String.Empty;

        public DownloaderForm()
        {
            Text = "NearHub Cast Tools Manager";
            StartPosition = FormStartPosition.CenterScreen;
            MinimumSize = new Size(900, 760);
            Size = new Size(1080, 900);
            Font = new Font("Segoe UI", 9F, FontStyle.Regular, GraphicsUnit.Point);

            BuildLayout();
            worker.WorkerReportsProgress = true;
            WireEvents();

            latestMode.Checked = true;
            string downloads = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.UserProfile),
                "Downloads");
            downloadDirectory.Text = Directory.Exists(downloads) ? downloads : Environment.CurrentDirectory;
            nearCastTarget.Text = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles),
                "NearCast");
            feedbackEmail.Text = "developer@auditoryworks.tech";
            feedbackMessage.Text = "NearHub Cast diagnostic log upload.";
            runArguments.Text = launchOptions.CommandLine(extraRunArguments);
            configureLaunchButton.Click += delegate {
                using (LaunchOptionsDialog dialog = new LaunchOptionsDialog(launchOptions, extraRunArguments)) {
                    if (dialog.ShowDialog(this) != DialogResult.OK) return;
                    launchOptions = dialog.Selected; extraRunArguments = dialog.ExtraArguments;
                    runArguments.Text = launchOptions.CommandLine(extraRunArguments);
                    try { launchOptions.Save(); }
                    catch (Exception error) { MessageBox.Show(this, "本次配置已更新，但无法记忆启动配置：" + error.Message, "NearHub Cast", MessageBoxButtons.OK, MessageBoxIcon.Information); }
                }
            };
            RefreshInstalledVersion(false);
            RefreshRunningStatus(false);
            UpdateControls();
        }

        private void BuildLayout()
        {
            TableLayoutPanel root = new TableLayoutPanel();
            root.Dock = DockStyle.Fill;
            root.Padding = new Padding(12, 10, 12, 8);
            root.ColumnCount = 1;
            root.RowCount = 5;
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            root.RowStyles.Add(new RowStyle(SizeType.Percent, 32F));
            root.RowStyles.Add(new RowStyle(SizeType.Percent, 68F));
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            root.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            Controls.Add(root);

            GroupBox onlineGroup = new GroupBox();
            onlineGroup.Text = "在线版本、下载与安装";
            onlineGroup.Dock = DockStyle.Top;
            onlineGroup.AutoSize = true;
            onlineGroup.Padding = new Padding(10, 8, 10, 10);
            root.Controls.Add(onlineGroup, 0, 0);

            TableLayoutPanel onlineGrid = new TableLayoutPanel();
            onlineGrid.Dock = DockStyle.Top;
            onlineGrid.AutoSize = true;
            onlineGrid.ColumnCount = 6;
            onlineGrid.RowCount = 3;
            onlineGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            onlineGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 150F));
            onlineGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            onlineGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100F));
            onlineGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            onlineGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            onlineGroup.Controls.Add(onlineGrid);

            FlowLayoutPanel modes = new FlowLayoutPanel();
            modes.AutoSize = true;
            modes.WrapContents = false;
            modes.Margin = new Padding(0, 0, 12, 4);
            latestMode.Text = "最新版本";
            latestMode.AutoSize = true;
            versionMode.Text = "指定版本";
            versionMode.AutoSize = true;
            modes.Controls.Add(latestMode);
            modes.Controls.Add(versionMode);
            onlineGrid.Controls.Add(modes, 0, 0);
            onlineGrid.SetColumnSpan(modes, 2);

            Label versionLabel = NewLabel("指定版本：");
            onlineGrid.Controls.Add(versionLabel, 2, 0);
            versionText.Dock = DockStyle.Fill;
            onlineGrid.Controls.Add(versionText, 3, 0);

            FlowLayoutPanel limitPanel = new FlowLayoutPanel();
            limitPanel.AutoSize = true;
            limitPanel.WrapContents = false;
            limitPanel.Anchor = AnchorStyles.Right;
            limitPanel.Margin = new Padding(8, 0, 4, 0);
            Label limitLabel = NewLabel("列表数量：");
            limitLabel.Margin = new Padding(0, 5, 3, 0);
            listLimit.Minimum = 1;
            listLimit.Maximum = 1000;
            listLimit.Value = 100;
            listLimit.Width = 60;
            limitPanel.Controls.Add(limitLabel);
            limitPanel.Controls.Add(listLimit);
            releaseFilter.DropDownStyle = ComboBoxStyle.DropDownList;
            releaseFilter.Items.AddRange(new object[] { "all", "release", "alpha", "beta" });
            releaseFilter.SelectedIndex = 0;
            releaseFilter.Width = 78;
            limitPanel.Controls.Add(releaseFilter);
            onlineGrid.Controls.Add(limitPanel, 4, 0);

            queryButton.Text = "查询线上版本";
            queryButton.AutoSize = false;
            queryButton.Size = new Size(106, 27);
            queryButton.Padding = new Padding(6, 2, 6, 2);
            onlineGrid.Controls.Add(queryButton, 5, 0);

            onlineGrid.Controls.Add(NewLabel("下载目录："), 0, 1);
            downloadDirectory.Dock = DockStyle.Fill;
            onlineGrid.Controls.Add(downloadDirectory, 1, 1);
            onlineGrid.SetColumnSpan(downloadDirectory, 4);
            browseDownloadButton.Text = "浏览...";
            browseDownloadButton.AutoSize = false;
            browseDownloadButton.Size = new Size(106, 27);
            onlineGrid.Controls.Add(browseDownloadButton, 5, 1);

            forceCheck.Text = "文件不一致时强制重新下载";
            forceCheck.AutoSize = true;
            forceCheck.Margin = new Padding(0, 0, 12, 0);
            useSystemProxyCheck.Text = "使用系统代理";
            useSystemProxyCheck.AutoSize = true;
            useSystemProxyCheck.Checked = true;
            useSystemProxyCheck.Margin = Padding.Empty;
            FlowLayoutPanel downloadOptions = new FlowLayoutPanel();
            downloadOptions.AutoSize = true;
            downloadOptions.WrapContents = false;
            downloadOptions.Anchor = AnchorStyles.Left;
            downloadOptions.Margin = new Padding(0, 8, 0, 0);
            downloadOptions.Controls.Add(forceCheck);
            downloadOptions.Controls.Add(useSystemProxyCheck);
            onlineGrid.Controls.Add(downloadOptions, 0, 2);
            onlineGrid.SetColumnSpan(downloadOptions, 2);

            FlowLayoutPanel onlineActions = new FlowLayoutPanel();
            onlineActions.AutoSize = true;
            onlineActions.WrapContents = false;
            onlineActions.FlowDirection = FlowDirection.RightToLeft;
            onlineActions.Anchor = AnchorStyles.Right;
            ConfigureActionButton(installRunButton, "安装并运行");
            installRunButton.AutoSize = false;
            installRunButton.Size = new Size(106, 27);
            installRunButton.Margin = Padding.Empty;
            ConfigureActionButton(installMsiButton, "安装 MSI");
            installMsiButton.AutoSize = false;
            installMsiButton.Size = new Size(82, 27);
            installMsiButton.Margin = new Padding(3, 0, 3, 0);
            ConfigureActionButton(downloadMsiButton, "下载 MSI");
            ConfigureActionButton(downloadToolsButton, "下载 script-tools");
            ConfigureActionButton(openFolderButton, "打开下载目录");
            onlineActions.Controls.Add(installRunButton);
            onlineActions.Controls.Add(installMsiButton);
            onlineActions.Controls.Add(downloadMsiButton);
            onlineActions.Controls.Add(downloadToolsButton);
            onlineActions.Controls.Add(openFolderButton);
            onlineGrid.Controls.Add(onlineActions, 2, 2);
            onlineGrid.SetColumnSpan(onlineActions, 4);

            ConfigureReleaseGrid();
            root.Controls.Add(releasesGrid, 0, 1);

            TableLayoutPanel activitySplit = new TableLayoutPanel();
            activitySplit.Dock = DockStyle.Fill;
            activitySplit.ColumnCount = 2;
            activitySplit.RowCount = 1;
            activitySplit.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 66F));
            activitySplit.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 34F));
            root.Controls.Add(activitySplit, 0, 2);

            TableLayoutPanel activityLeft = new TableLayoutPanel();
            activityLeft.Dock = DockStyle.Fill;
            activityLeft.ColumnCount = 1;
            activityLeft.RowCount = 2;
            activityLeft.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            activityLeft.RowStyles.Add(new RowStyle(SizeType.Percent, 100F));
            activityLeft.Margin = new Padding(0, 0, 4, 0);
            activitySplit.Controls.Add(activityLeft, 0, 0);

            TableLayoutPanel activityRight = new TableLayoutPanel();
            activityRight.Dock = DockStyle.Fill;
            activityRight.ColumnCount = 1;
            activityRight.RowCount = 2;
            activityRight.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            activityRight.RowStyles.Add(new RowStyle(SizeType.Percent, 100F));
            activityRight.Margin = new Padding(4, 0, 0, 0);
            activitySplit.Controls.Add(activityRight, 1, 0);

            GroupBox localGroup = new GroupBox();
            localGroup.Text = "本机 NearHub Cast 控制";
            localGroup.Dock = DockStyle.Top;
            localGroup.AutoSize = true;
            localGroup.Padding = new Padding(10, 8, 10, 10);
            activityLeft.Controls.Add(localGroup, 0, 0);

            TableLayoutPanel localGrid = new TableLayoutPanel();
            localGrid.Dock = DockStyle.Top;
            localGrid.AutoSize = true;
            localGrid.ColumnCount = 5;
            localGrid.RowCount = 5;
            localGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            localGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100F));
            localGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            localGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            localGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            localGroup.Controls.Add(localGrid);

            localGrid.Controls.Add(NewLabel("安装/运行路径："), 0, 0);
            nearCastTarget.Dock = DockStyle.Fill;
            localGrid.Controls.Add(nearCastTarget, 1, 0);
            localGrid.SetColumnSpan(nearCastTarget, 3);
            browseNearCastButton.Text = "选择接收端程序（nearcast.exe）...";
            ConfigureCompactActionButton(browseNearCastButton, "选择接收端程序（nearcast.exe）...");
            browseNearCastButton.AutoSize = false;
            browseNearCastButton.Width = 128;
            browseNearCastButton.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            browseNearCastButton.Margin = new Padding(3, 0, 3, 0);
            localGrid.Controls.Add(browseNearCastButton, 4, 0);

            localGrid.Controls.Add(NewLabel("当前已安装版本："), 0, 1);
            installedVersionText.Dock = DockStyle.Fill;
            installedVersionText.ReadOnly = true;
            installedVersionText.TabStop = false;
            installedVersionText.BackColor = SystemColors.Window;
            installedVersionText.Text = "尚未检测";
            localGrid.Controls.Add(installedVersionText, 1, 1);
            localGrid.SetColumnSpan(installedVersionText, 3);
            ConfigureCompactActionButton(refreshInstalledVersionButton, "刷新已安装版本");
            refreshInstalledVersionButton.AutoSize = false;
            refreshInstalledVersionButton.Width = 128;
            refreshInstalledVersionButton.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            refreshInstalledVersionButton.Margin = new Padding(3, 0, 3, 0);
            localGrid.Controls.Add(refreshInstalledVersionButton, 4, 1);

            localGrid.Controls.Add(NewLabel("启动预览："), 0, 2);
            runArguments.Dock = DockStyle.Fill;
            runArguments.ReadOnly = true;
            runArguments.BackColor = SystemColors.Window;
            localGrid.Controls.Add(runArguments, 1, 2);
            ConfigureCompactActionButton(configureLaunchButton, "启动配置…");
            localGrid.Controls.Add(configureLaunchButton, 2, 2);
            ConfigureCompactActionButton(runNearCastButton, "运行 NearHub Cast");
            ConfigureCompactActionButton(stopNearCastButton, "停止 NearHub Cast");
            FlowLayoutPanel runActions = new FlowLayoutPanel();
            runActions.AutoSize = true;
            runActions.WrapContents = false;
            runActions.Anchor = AnchorStyles.Right;
            runActions.Margin = new Padding(0, 0, 3, 0);
            runActions.Controls.Add(runNearCastButton);
            runActions.Controls.Add(stopNearCastButton);
            localGrid.Controls.Add(runActions, 3, 2);
            localGrid.SetColumnSpan(runActions, 2);

            localGrid.Controls.Add(NewLabel("反馈邮箱："), 0, 3);
            feedbackEmail.Dock = DockStyle.Fill;
            localGrid.Controls.Add(feedbackEmail, 1, 3);
            localGrid.SetColumnSpan(feedbackEmail, 3);
            ConfigureCompactActionButton(uploadLogsButton, "上传日志和配置");
            uploadLogsButton.Margin = new Padding(3, 0, 3, 0);
            localGrid.Controls.Add(uploadLogsButton, 4, 3);

            localGrid.Controls.Add(NewLabel("反馈内容："), 0, 4);
            feedbackMessage.Dock = DockStyle.Fill;
            feedbackMessage.Multiline = false;
            feedbackMessage.ScrollBars = ScrollBars.None;
            localGrid.Controls.Add(feedbackMessage, 1, 4);
            localGrid.SetColumnSpan(feedbackMessage, 4);

            GroupBox runningGroup = new GroupBox();
            runningGroup.Text = "当前运行状态";
            runningGroup.Dock = DockStyle.Top;
            runningGroup.AutoSize = true;
            runningGroup.Padding = new Padding(9, 7, 9, 9);
            activityRight.Controls.Add(runningGroup, 0, 0);

            TableLayoutPanel runningGrid = new TableLayoutPanel();
            runningGrid.Dock = DockStyle.Top;
            runningGrid.AutoSize = true;
            runningGrid.ColumnCount = 3;
            runningGrid.RowCount = 2;
            runningGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 27F));
            runningGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100F));
            runningGrid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            runningGroup.Controls.Add(runningGrid);

            runningStatusIndicator.Text = "○";
            runningStatusIndicator.Font = new Font("Segoe UI", 12F, FontStyle.Bold, GraphicsUnit.Point);
            runningStatusIndicator.TextAlign = ContentAlignment.MiddleCenter;
            runningStatusIndicator.Dock = DockStyle.Fill;
            runningGrid.Controls.Add(runningStatusIndicator, 0, 0);
            runningStatusText.Text = "尚未查询";
            runningStatusText.Font = new Font("Segoe UI", 9F, FontStyle.Bold, GraphicsUnit.Point);
            runningStatusText.AutoSize = true;
            runningStatusText.Anchor = AnchorStyles.Left;
            runningGrid.Controls.Add(runningStatusText, 1, 0);
            ConfigureActionButton(refreshRunningStatusButton, "刷新");
            refreshRunningStatusButton.Padding = new Padding(4, 0, 4, 0);
            runningGrid.Controls.Add(refreshRunningStatusButton, 2, 0);

            runningPathsText.Dock = DockStyle.Fill;
            runningPathsText.Multiline = true;
            runningPathsText.ReadOnly = true;
            runningPathsText.WordWrap = false;
            runningPathsText.ScrollBars = ScrollBars.Both;
            runningPathsText.BackColor = SystemColors.Window;
            runningPathsText.Height = 66;
            runningGrid.Controls.Add(runningPathsText, 0, 1);
            runningGrid.SetColumnSpan(runningPathsText, 3);

            GroupBox processGroup = new GroupBox();
            processGroup.Text = "NearHub Cast 过程状态";
            processGroup.Dock = DockStyle.Fill;
            processGroup.Padding = new Padding(9, 7, 9, 8);
            processGroup.Margin = new Padding(0, 6, 0, 0);
            activityRight.Controls.Add(processGroup, 0, 1);

            TableLayoutPanel processGrid = new TableLayoutPanel();
            processGrid.Dock = DockStyle.Top;
            processGrid.AutoSize = true;
            processGrid.ColumnCount = 3;
            processGrid.RowCount = 5;
            processGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 30F));
            processGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 112F));
            processGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100F));
            processGroup.Controls.Add(processGrid);

            installStage = AddProcessStage(processGrid, 0, "NearHub Cast 安装");
            vcRuntimeStage = AddProcessStage(processGrid, 1, "VC Runtime");
            gstreamerStage = AddProcessStage(processGrid, 2, "GStreamer");
            launchStage = AddProcessStage(processGrid, 3, "启动");
            stopStage = AddProcessStage(processGrid, 4, "停止");
            ResetProcessStages();

            GroupBox logGroup = new GroupBox();
            logGroup.Text = "详细运行日志";
            logGroup.Dock = DockStyle.Fill;
            logGroup.Padding = new Padding(8, 7, 8, 8);
            logText.Dock = DockStyle.Fill;
            logText.Multiline = true;
            logText.ReadOnly = true;
            logText.ScrollBars = ScrollBars.Vertical;
            logText.BackColor = SystemColors.Window;
            logGroup.Controls.Add(logText);
            activityLeft.Controls.Add(logGroup, 0, 1);

            progress.Dock = DockStyle.Fill;
            progress.Height = 6;
            progress.Style = ProgressBarStyle.Blocks;
            progress.MarqueeAnimationSpeed = 0;
            root.Controls.Add(progress, 0, 3);

            StatusStrip status = new StatusStrip();
            status.SizingGrip = false;
            statusLabel.Text = "就绪";
            status.Items.Add(statusLabel);
            root.Controls.Add(status, 0, 4);
        }

        private static Label NewLabel(string text)
        {
            Label label = new Label();
            label.Text = text;
            label.AutoSize = true;
            label.Anchor = AnchorStyles.Left;
            return label;
        }

        private static void ConfigureActionButton(Button button, string text)
        {
            button.Text = text;
            button.AutoSize = true;
            button.Padding = new Padding(7, 2, 7, 2);
        }

        private static void ConfigureCompactActionButton(Button button, string text)
        {
            button.Text = text;
            button.AutoSize = true;
            button.AutoSizeMode = AutoSizeMode.GrowAndShrink;
            button.Padding = new Padding(5, 0, 5, 0);
            button.Margin = new Padding(3, 0, 0, 0);
            button.MinimumSize = new Size(0, 23);
        }

        private static ProcessStageRow AddProcessStage(TableLayoutPanel grid, int row, string title)
        {
            Label indicator = new Label();
            indicator.Text = "●";
            indicator.TextAlign = ContentAlignment.MiddleCenter;
            indicator.Dock = DockStyle.Fill;
            indicator.Font = new Font("Segoe UI", 12F, FontStyle.Bold, GraphicsUnit.Point);
            grid.Controls.Add(indicator, 0, row);

            Label name = NewLabel(title);
            name.Font = new Font("Segoe UI", 9F, FontStyle.Bold, GraphicsUnit.Point);
            name.Margin = new Padding(0, 4, 8, 3);
            grid.Controls.Add(name, 1, row);

            Label detail = NewLabel(String.Empty);
            detail.Dock = DockStyle.Fill;
            detail.AutoEllipsis = true;
            detail.Margin = new Padding(0, 4, 0, 3);
            grid.Controls.Add(detail, 2, row);
            return new ProcessStageRow { Indicator = indicator, Detail = detail };
        }

        private static void SetProcessStage(ProcessStageRow row, ProcessStageState state, string detail)
        {
            if (row == null) {
                return;
            }
            string marker;
            Color color;
            string stateText;
            switch (state) {
            case ProcessStageState.Running:
                marker = "…";
                color = Color.FromArgb(0, 120, 215);
                stateText = "进行中";
                break;
            case ProcessStageState.Success:
                marker = "✓";
                color = Color.FromArgb(0, 150, 70);
                stateText = "通过";
                break;
            case ProcessStageState.Warning:
                marker = "!";
                color = Color.FromArgb(210, 125, 0);
                stateText = "注意";
                break;
            case ProcessStageState.Failed:
                marker = "×";
                color = Color.FromArgb(200, 40, 40);
                stateText = "失败";
                break;
            case ProcessStageState.Skipped:
                marker = "–";
                color = Color.Gray;
                stateText = "不适用";
                break;
            default:
                marker = "○";
                color = Color.LightGray;
                stateText = "待执行";
                break;
            }
            row.Indicator.Text = marker;
            row.Indicator.ForeColor = color;
            row.Detail.Text = String.IsNullOrWhiteSpace(detail) ? stateText : stateText + "：" + detail;
            row.Detail.ForeColor = state == ProcessStageState.Failed ? color : SystemColors.ControlText;
        }

        private void ResetProcessStages()
        {
            SetProcessStage(installStage, ProcessStageState.Pending, "等待操作");
            SetProcessStage(vcRuntimeStage, ProcessStageState.Pending, "等待安装检测");
            SetProcessStage(gstreamerStage, ProcessStageState.Pending, "等待插件检测");
            SetProcessStage(launchStage, ProcessStageState.Pending, "等待启动");
            SetProcessStage(stopStage, ProcessStageState.Pending, "等待停止");
        }

        private void PrepareProcessStages(string operation)
        {
            ResetProcessStages();
            activeOperation = operation ?? String.Empty;
            if (operation == "msi-install" || operation == "msi-install-run") {
                SetProcessStage(installStage, ProcessStageState.Running, "正在执行 MSI");
                SetProcessStage(vcRuntimeStage, ProcessStageState.Pending, "等待 MSI 完成");
                SetProcessStage(gstreamerStage, ProcessStageState.Pending, "等待 VC Runtime 通过");
                if (operation == "msi-install") {
                    SetProcessStage(launchStage, ProcessStageState.Skipped, "未请求启动");
                }
            } else if (operation == "run") {
                SetProcessStage(installStage, ProcessStageState.Skipped, "未执行安装");
                SetProcessStage(vcRuntimeStage, ProcessStageState.Skipped, "由 NearHub Cast 启动时检查");
                SetProcessStage(gstreamerStage, ProcessStageState.Skipped, "由 NearHub Cast 启动时检查");
                SetProcessStage(launchStage, ProcessStageState.Running, "正在运行启动诊断");
            } else if (operation == "stop") {
                SetProcessStage(installStage, ProcessStageState.Skipped, "未执行安装");
                SetProcessStage(vcRuntimeStage, ProcessStageState.Skipped, "不适用");
                SetProcessStage(gstreamerStage, ProcessStageState.Skipped, "不适用");
                SetProcessStage(launchStage, ProcessStageState.Skipped, "未请求启动");
                SetProcessStage(stopStage, ProcessStageState.Running, "正在停止进程");
            } else {
                SetProcessStage(installStage, ProcessStageState.Skipped, "不适用");
                SetProcessStage(vcRuntimeStage, ProcessStageState.Skipped, "不适用");
                SetProcessStage(gstreamerStage, ProcessStageState.Skipped, "不适用");
                SetProcessStage(launchStage, ProcessStageState.Skipped, "不适用");
                SetProcessStage(stopStage, ProcessStageState.Skipped, "不适用");
            }
        }

        private void ConfigureReleaseGrid()
        {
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
            releasesGrid.Columns.Add("MsiFile", "MSI 文件");
            releasesGrid.Columns.Add("MsiHash", "MSI SHA");
            releasesGrid.Columns.Add("ToolsFile", "script-tools 文件");
            releasesGrid.Columns.Add("ToolsHash", "ZIP SHA");
            releasesGrid.Columns[0].FillWeight = 48;
            releasesGrid.Columns[1].FillWeight = 45;
            releasesGrid.Columns[2].FillWeight = 55;
            releasesGrid.Columns[3].FillWeight = 155;
            releasesGrid.Columns[4].FillWeight = 48;
            releasesGrid.Columns[5].FillWeight = 165;
            releasesGrid.Columns[6].FillWeight = 48;
        }

        private void WireEvents()
        {
            latestMode.CheckedChanged += delegate { UpdateControls(); };
            versionMode.CheckedChanged += delegate { UpdateControls(); };
            queryButton.Click += delegate { StartOperation("list"); };
            browseDownloadButton.Click += BrowseDownloadButtonClick;
            openFolderButton.Click += OpenFolderButtonClick;
            browseNearCastButton.Click += BrowseNearCastButtonClick;
            refreshInstalledVersionButton.Click += delegate { RefreshInstalledVersion(true); };
            refreshRunningStatusButton.Click += delegate { RefreshRunningStatus(true); };
            nearCastTarget.TextChanged += delegate {
                if (!busy) {
                    installedVersionText.Text = "路径已更改，待检测";
                }
            };
            downloadToolsButton.Click += delegate { StartOperation("script-tools"); };
            downloadMsiButton.Click += delegate { StartOperation("msi-download"); };
            installMsiButton.Click += InstallMsiButtonClick;
            installRunButton.Click += InstallRunButtonClick;
            runNearCastButton.Click += delegate { StartOperation("run"); };
            stopNearCastButton.Click += StopNearCastButtonClick;
            uploadLogsButton.Click += delegate { StartOperation("upload-logs"); };
            releasesGrid.SelectionChanged += ReleasesGridSelectionChanged;
            worker.DoWork += WorkerDoWork;
            worker.ProgressChanged += WorkerProgressChanged;
            worker.RunWorkerCompleted += WorkerCompleted;
        }

        private void UpdateControls()
        {
            bool enabled = !busy;
            latestMode.Enabled = enabled;
            versionMode.Enabled = enabled;
            versionText.Enabled = enabled && versionMode.Checked;
            listLimit.Enabled = enabled;
            releaseFilter.Enabled = enabled;
            queryButton.Enabled = enabled;
            downloadDirectory.Enabled = enabled;
            browseDownloadButton.Enabled = enabled;
            forceCheck.Enabled = enabled;
            useSystemProxyCheck.Enabled = enabled;
            downloadToolsButton.Enabled = enabled;
            downloadMsiButton.Enabled = enabled;
            installMsiButton.Enabled = enabled;
            installRunButton.Enabled = enabled;
            openFolderButton.Enabled = enabled;
            nearCastTarget.Enabled = enabled;
            browseNearCastButton.Enabled = enabled;
            refreshInstalledVersionButton.Enabled = enabled;
            refreshRunningStatusButton.Enabled = enabled;
            runArguments.Enabled = enabled;
            configureLaunchButton.Enabled = enabled;
            runNearCastButton.Enabled = enabled;
            stopNearCastButton.Enabled = enabled;
            feedbackEmail.Enabled = enabled;
            feedbackMessage.Enabled = enabled;
            uploadLogsButton.Enabled = enabled;
            AcceptButton = queryButton;
        }

        private void BrowseDownloadButtonClick(object sender, EventArgs e)
        {
            using (FolderBrowserDialog dialog = new FolderBrowserDialog())
            {
                dialog.Description = "选择下载文件的保存目录";
                dialog.ShowNewFolderButton = true;
                if (Directory.Exists(downloadDirectory.Text)) {
                    dialog.SelectedPath = downloadDirectory.Text;
                }
                if (dialog.ShowDialog(this) == DialogResult.OK) {
                    downloadDirectory.Text = dialog.SelectedPath;
                }
            }
        }

        private void BrowseNearCastButtonClick(object sender, EventArgs e)
        {
            using (OpenFileDialog dialog = new OpenFileDialog())
            {
                dialog.Title = "选择接收端程序（nearcast.exe）";
                dialog.Filter = "NearHub Cast receiver|nearcast.exe|Executable files|*.exe|All files|*.*";
                dialog.CheckFileExists = true;
                string current = ResolveNearCastExecutable(nearCastTarget.Text.Trim());
                if (File.Exists(current)) {
                    dialog.InitialDirectory = Path.GetDirectoryName(current);
                    dialog.FileName = current;
                }
                if (dialog.ShowDialog(this) == DialogResult.OK) {
                    nearCastTarget.Text = dialog.FileName;
                    RefreshInstalledVersion(true);
                }
            }
        }

        private void RefreshInstalledVersion(bool writeLog)
        {
            try {
                InstalledVersionInfo info = DetectInstalledVersion(nearCastTarget.Text.Trim());
                if (!info.Installed) {
                    installedVersionText.Text = "未安装";
                    if (writeLog) {
                        AppendLog("未在指定路径检测到 NearHub Cast：" + info.InstallDirectory);
                        statusLabel.Text = "未检测到已安装 NearHub Cast";
                    }
                    return;
                }

                installedVersionText.Text = String.IsNullOrWhiteSpace(info.Version)
                    ? "已安装（版本未知）"
                    : info.Version + "  ·  " + info.Source;
                if (writeLog) {
                    AppendLog(String.IsNullOrWhiteSpace(info.Version)
                        ? "已检测到接收端程序，但无法读取版本：" + info.ExecutablePath
                        : "当前已安装 NearHub Cast 版本：" + info.Version + "（" + info.Source + "）");
                    statusLabel.Text = String.IsNullOrWhiteSpace(info.Version)
                        ? "NearHub Cast 版本未知"
                        : "已安装 NearHub Cast " + info.Version;
                }
            } catch (Exception ex) {
                installedVersionText.Text = "检测失败";
                if (writeLog) {
                    ShowError("无法读取已安装 NearHub Cast 版本：" + ex.Message);
                }
            }
        }

        private void RefreshRunningStatus(bool writeLog)
        {
            try {
                RunningNearCastInfo info = DetectRunningNearCastProcesses("nearcast");
                if (info.ProcessCount == 0) {
                    runningStatusIndicator.Text = "○";
                    runningStatusIndicator.ForeColor = Color.Gray;
                    runningStatusText.Text = "未运行";
                    runningStatusText.ForeColor = SystemColors.ControlText;
                    runningPathsText.Text = "没有检测到接收端进程。";
                    if (writeLog) {
                        AppendLog("运行状态刷新完成：NearHub Cast 未运行。");
                        statusLabel.Text = "NearHub Cast 未运行";
                    }
                    return;
                }

                runningStatusIndicator.Text = "✓";
                runningStatusIndicator.ForeColor = Color.FromArgb(0, 150, 70);
                runningStatusText.Text = String.Format("正在运行（{0} 个进程）", info.ProcessCount);
                runningStatusText.ForeColor = Color.FromArgb(0, 120, 55);
                runningPathsText.Lines = info.ProcessDescriptions ?? new string[0];
                if (writeLog) {
                    AppendLog(String.Format(
                        "运行状态刷新完成：检测到 {0} 个接收端进程{1}。",
                        info.ProcessCount,
                        info.InaccessiblePathCount > 0
                            ? String.Format("，其中 {0} 个路径不可访问", info.InaccessiblePathCount)
                            : String.Empty));
                    statusLabel.Text = "NearHub Cast 正在运行";
                }
            } catch (Exception ex) {
                runningStatusIndicator.Text = "!";
                runningStatusIndicator.ForeColor = Color.FromArgb(210, 125, 0);
                runningStatusText.Text = "查询失败";
                runningStatusText.ForeColor = Color.FromArgb(170, 90, 0);
                runningPathsText.Text = ex.Message;
                if (writeLog) {
                    AppendLog("运行状态查询失败：" + ex.Message);
                    statusLabel.Text = "运行状态查询失败";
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

        private void InstallMsiButtonClick(object sender, EventArgs e)
        {
            if (ConfirmInstall(false)) {
                StartOperation("msi-install");
            }
        }

        private void InstallRunButtonClick(object sender, EventArgs e)
        {
            if (ConfirmInstall(true)) {
                StartOperation("msi-install-run");
            }
        }

        private bool ConfirmInstall(bool runAfterInstall)
        {
            string version = versionMode.Checked ? versionText.Text.Trim() : "最新版本";
            string message = String.Format(
                "即将下载并安装 NearHub Cast {0}。安装过程会请求管理员权限并停止正在运行的接收端。{1}\r\n\r\n是否继续？",
                version,
                runAfterInstall ? "安装成功后会按下方参数启动 NearHub Cast。" : String.Empty);
            return MessageBox.Show(
                this,
                message,
                "确认安装 NearHub Cast",
                MessageBoxButtons.YesNo,
                MessageBoxIcon.Warning,
                MessageBoxDefaultButton.Button2) == DialogResult.Yes;
        }

        private void StopNearCastButtonClick(object sender, EventArgs e)
        {
            if (MessageBox.Show(
                this,
                "将强制停止本机所有 nearcast.exe 进程。是否继续？",
                "确认停止 NearHub Cast",
                MessageBoxButtons.YesNo,
                MessageBoxIcon.Warning,
                MessageBoxDefaultButton.Button2) == DialogResult.Yes) {
                StartOperation("stop");
            }
        }

        private void StartOperation(string operation)
        {
            if (worker.IsBusy) {
                return;
            }

            OperationRequest request = new OperationRequest();
            request.Operation = operation;
            request.Version = versionMode.Checked ? versionText.Text.Trim() : String.Empty;
            request.DownloadDirectory = downloadDirectory.Text.Trim();
            request.NearCastTarget = nearCastTarget.Text.Trim();
            request.RunArguments = runArguments.Text;
            request.ReceiverManagedRunArguments = launchOptions.CommandLine(extraRunArguments, true);
            request.FeedbackEmail = feedbackEmail.Text.Trim();
            request.FeedbackMessage = feedbackMessage.Text;
            request.ListLimit = Decimal.ToInt32(listLimit.Value);
            request.ReleaseFilter = Convert.ToString(releaseFilter.SelectedItem);
            request.Force = forceCheck.Checked;
            request.UseSystemProxy = useSystemProxyCheck.Checked;

            if (versionMode.Checked && String.IsNullOrWhiteSpace(request.Version) &&
                operation != "list" && operation != "run" && operation != "stop") {
                MessageBox.Show(this, "请输入指定版本，例如 0.1.76。", "缺少版本", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                versionText.Focus();
                return;
            }
            if (RequiresDownloadDirectory(operation) && String.IsNullOrWhiteSpace(request.DownloadDirectory)) {
                MessageBox.Show(this, "请选择下载目录。", "缺少下载目录", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                downloadDirectory.Focus();
                return;
            }
            if ((operation == "run" || operation == "msi-install" || operation == "msi-install-run") &&
                String.IsNullOrWhiteSpace(request.NearCastTarget)) {
                MessageBox.Show(this, "请填写 NearHub Cast 安装或运行路径。", "缺少 NearHub Cast 路径", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                nearCastTarget.Focus();
                return;
            }
            if (operation == "upload-logs" &&
                (String.IsNullOrWhiteSpace(request.FeedbackEmail) ||
                 !System.Text.RegularExpressions.Regex.IsMatch(request.FeedbackEmail, "^[^@\\s]+@[^@\\s]+\\.[^@\\s]+$"))) {
                MessageBox.Show(this, "请输入有效的反馈邮箱。", "缺少有效邮箱", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                feedbackEmail.Focus();
                return;
            }
            if (operation == "run" && !File.Exists(ResolveNearCastExecutable(request.NearCastTarget))) {
                MessageBox.Show(this, "没有找到 nearcast.exe：\r\n" + ResolveNearCastExecutable(request.NearCastTarget), "无法运行", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }

            string description = OperationDescription(operation);
            PrepareProcessStages(operation);
            SetBusy(true, "正在" + description + "...");
            AppendLog("开始" + description + "。" );
            worker.RunWorkerAsync(request);
        }

        private static bool RequiresDownloadDirectory(string operation)
        {
            return operation == "script-tools" || operation == "msi-download" ||
                operation == "msi-install" || operation == "msi-install-run";
        }

        private static string OperationDescription(string operation)
        {
            switch (operation) {
            case "list": return "查询线上版本";
            case "script-tools": return "下载 script-tools";
            case "msi-download": return "下载 MSI";
            case "msi-install": return "安装 MSI";
            case "msi-install-run": return "安装并运行 NearHub Cast";
            case "run": return "运行 NearHub Cast";
            case "stop": return "停止 NearHub Cast";
            case "upload-logs": return "上传 NearHub Cast 日志";
            default: return "执行操作";
            }
        }

        private void WorkerDoWork(object sender, DoWorkEventArgs e)
        {
            e.Result = RunOperation((OperationRequest)e.Argument, delegate(OperationProgress update) {
                worker.ReportProgress(update.Percent, update);
            });
        }

        private void WorkerProgressChanged(object sender, ProgressChangedEventArgs e)
        {
            OperationProgress update = e.UserState as OperationProgress;
            if (update == null) {
                return;
            }

            if (update.Type == "download-start") {
                progress.MarqueeAnimationSpeed = update.TotalBytes > 0 ? 0 : 30;
                progress.Style = update.TotalBytes > 0 ? ProgressBarStyle.Continuous : ProgressBarStyle.Marquee;
                progress.Value = 0;
                statusLabel.Text = "正在下载 NearHub Cast MSI：0%";
                SetProcessStage(installStage, ProcessStageState.Running, "正在下载 MSI");
                return;
            }
            if (update.Type == "download-progress") {
                if (update.TotalBytes > 0) {
                    progress.MarqueeAnimationSpeed = 0;
                    progress.Style = ProgressBarStyle.Continuous;
                    progress.Value = Math.Max(0, Math.Min(100, update.Percent));
                    statusLabel.Text = String.Format(
                        "正在下载 NearHub Cast MSI：{0}%（{1} / {2}）",
                        progress.Value,
                        FormatByteCount(update.ReceivedBytes),
                        FormatByteCount(update.TotalBytes));
                    SetProcessStage(installStage, ProcessStageState.Running,
                        String.Format("正在下载 MSI：{0}%", progress.Value));
                } else {
                    statusLabel.Text = "正在下载 NearHub Cast MSI：" + FormatByteCount(update.ReceivedBytes);
                }
                return;
            }
            if (update.Type == "download-reused") {
                progress.MarqueeAnimationSpeed = 0;
                progress.Style = ProgressBarStyle.Continuous;
                progress.Value = 100;
                statusLabel.Text = "NearHub Cast MSI 已下载完成，正在校验...";
                SetProcessStage(installStage, ProcessStageState.Running, "MSI 已下载完成，正在校验");
                AppendLog("本地 MSI 已下载完成，直接复用：" + update.Path);
                return;
            }
            if (update.Type == "download-complete") {
                progress.MarqueeAnimationSpeed = 0;
                progress.Style = ProgressBarStyle.Continuous;
                progress.Value = 100;
                statusLabel.Text = "NearHub Cast MSI 下载完成，正在校验...";
                SetProcessStage(installStage, ProcessStageState.Running, "MSI 下载完成，正在校验");
                AppendLog("NearHub Cast MSI 下载完成：" + update.Path);
                return;
            }
            if (update.Type == "download-ready") {
                progress.MarqueeAnimationSpeed = 0;
                progress.Style = ProgressBarStyle.Continuous;
                progress.Value = 100;
                statusLabel.Text = update.Reused
                    ? "已下载的 MSI 校验通过，正在安装..."
                    : "MSI 下载和校验完成，正在安装...";
                SetProcessStage(installStage, ProcessStageState.Running,
                    update.Reused ? "已下载的 MSI 校验通过，正在安装" : "MSI 下载和校验完成，正在安装");
            }
        }

        private static string FormatByteCount(long bytes)
        {
            if (bytes < 1024) {
                return bytes.ToString(CultureInfo.InvariantCulture) + " B";
            }
            if (bytes < 1024L * 1024L) {
                return (bytes / 1024.0).ToString("0.0", CultureInfo.InvariantCulture) + " KB";
            }
            return (bytes / (1024.0 * 1024.0)).ToString("0.0", CultureInfo.InvariantCulture) + " MB";
        }

        private void WorkerCompleted(object sender, RunWorkerCompletedEventArgs e)
        {
            SetBusy(false, "就绪");
            if (e.Error != null) {
                MarkActiveOperationFailed(e.Error.Message);
                ShowError(e.Error.Message);
                return;
            }

            ScriptResult result = (ScriptResult)e.Result;
            if (result.ExitCode != 0) {
                if (result.Operation == "msi-install" || result.Operation == "msi-install-run") {
                    RefreshInstalledVersion(true);
                    RefreshRunningStatus(false);
                }
                UpdateProcessStagesFromResult(result, false);
                ShowError(DescribeFailure(result));
                return;
            }

            try {
                if (result.Operation == "list") {
                    Dictionary<string, object> listRoot = ParseJsonObject(result.JsonOutput);
                    PopulateReleaseGrid(listRoot);
                    AppendLog(String.Format("线上版本查询完成，共显示 {0} 个版本。", releasesGrid.Rows.Count));
                    statusLabel.Text = "线上版本查询完成";
                    return;
                }

                if (result.Operation == "script-tools" || result.Operation == "msi-download") {
                    Dictionary<string, object> root = ParseJsonObject(result.JsonOutput);
                    string pathKey = result.Operation == "script-tools" ? "zipPath" : "msiPath";
                    string path = GetString(root, pathKey);
                    string version = GetString(root, "version");
                    bool skipped = GetBoolean(root, "downloadSkipped");
                    AppendLog(skipped
                        ? "本地文件校验正确，已直接复用：" + path
                        : "下载及 SHA-256 校验完成：" + path);
                    statusLabel.Text = String.Format("NearHub Cast {0} 下载完成", version);
                    MessageBox.Show(
                        this,
                        (skipped ? "文件已经存在且校验正确：\r\n" : "下载完成：\r\n") + path,
                        "NearHub Cast 下载完成",
                        MessageBoxButtons.OK,
                        MessageBoxIcon.Information);
                    return;
                }

                if (result.Operation == "msi-install" || result.Operation == "msi-install-run") {
                    Dictionary<string, object> root = ParseJsonObject(result.JsonOutput);
                    UpdateProcessStagesFromResult(result, true);
                    string version = GetString(root, "version");
                    bool reusedDownload = GetBoolean(root, "downloadSkipped");
                    AppendOutput(result.StandardOutput);
                    bool startupWarning = result.Operation == "msi-install-run" && (result.StandardOutput.Contains("Not applied") || result.StandardOutput.Contains("activation/defaults are unverified"));
                    if (startupWarning) SetProcessStage(launchStage, ProcessStageState.Warning, "启动参数存在未生效或未验证项");
                    if (reusedDownload) {
                        AppendLog("检测到 MSI 已下载完成且校验正确，本次安装直接复用本地文件。");
                    }
                    AppendLog(result.Operation == "msi-install-run"
                        ? "NearHub Cast " + version + " 安装成功并已启动。"
                        : "NearHub Cast " + version + " 安装成功。" );
                    RefreshInstalledVersion(true);
                    RefreshRunningStatus(false);
                    statusLabel.Text = startupWarning ? "安装完成，启动配置有提示" : result.Operation == "msi-install-run" ? "安装并启动完成" : "安装完成";
                    MessageBox.Show(
                        this,
                        (reusedDownload ? "检测到 MSI 已下载完成且校验正确，本次直接复用。\r\n\r\n" : String.Empty) +
                            (startupWarning ? "NearHub Cast 安装成功，启动命令已执行。部分参数未生效或未验证，请查看日志。" : result.Operation == "msi-install-run" ? "NearHub Cast 安装成功并已启动。" : "NearHub Cast 安装成功。"),
                        "NearHub Cast 安装完成",
                        MessageBoxButtons.OK,
                        MessageBoxIcon.Information);
                    return;
                }

                if (result.Operation == "upload-logs") {
                    Dictionary<string, object> root = ParseJsonObject(result.JsonOutput);
                    bool dryRun = GetBoolean(root, "dryRun");
                    string archivePath = GetString(root, "archivePath");
                    string uploadId = GetString(root, "uploadId");
                    AppendLog(dryRun
                        ? "日志 ZIP 已生成：" + archivePath
                        : "日志已上传，Mosapi 文件 ID：" + uploadId);
                    statusLabel.Text = dryRun ? "日志 ZIP 已生成" : "NearHub Cast 日志上传完成";
                    MessageBox.Show(
                        this,
                        dryRun ? "日志 ZIP 已生成：\r\n" + archivePath : "NearHub Cast 日志已上传到 Mosapi。\r\n文件 ID：" + uploadId,
                        "NearHub Cast 日志",
                        MessageBoxButtons.OK,
                        MessageBoxIcon.Information);
                    return;
                }

                AppendOutput(result.StandardOutput);
                if (result.Operation == "run") {
                    bool unverified = result.StandardOutput.Contains("activation/defaults are unverified");
                    bool notApplied = unverified || result.StandardOutput.Contains("Not applied:") || result.StandardOutput.Contains("Not applied");
                    SetProcessStage(launchStage, notApplied ? ProcessStageState.Warning : ProcessStageState.Success, notApplied ? "存在未生效/未验证参数" : "控制服务已启动");
                    AppendLog(notApplied ? "请查看日志中的未生效/未验证项；未宣称请求配置全部生效。" : "NearHub Cast 控制服务已启动。媒体状态请通过控制面查看。");
                    statusLabel.Text = notApplied ? "启动完成，配置有提示" : "NearHub Cast 已启动";
                } else if (result.Operation == "stop") {
                    SetProcessStage(stopStage, ProcessStageState.Success, "进程已停止");
                    AppendLog("NearHub Cast 停止操作完成。" );
                    statusLabel.Text = "NearHub Cast 已停止";
                }
                if (result.Operation == "run" || result.Operation == "stop") {
                    RefreshRunningStatus(false);
                }
            } catch (Exception ex) {
                ShowError("无法解析操作结果：" + ex.Message + "\r\n" + result.JsonOutput);
            }
        }

        private void SetBusy(bool value, string status)
        {
            busy = value;
            progress.MarqueeAnimationSpeed = value ? 30 : 0;
            progress.Style = value ? ProgressBarStyle.Marquee : ProgressBarStyle.Blocks;
            progress.Value = 0;
            statusLabel.Text = status;
            UpdateControls();
        }

        private void MarkActiveOperationFailed(string detail)
        {
            if (activeOperation == "run") {
                SetProcessStage(launchStage, ProcessStageState.Failed, detail);
            } else if (activeOperation == "stop") {
                SetProcessStage(stopStage, ProcessStageState.Failed, detail);
            } else if (activeOperation == "msi-install" || activeOperation == "msi-install-run") {
                SetProcessStage(installStage, ProcessStageState.Failed, detail);
                SetProcessStage(vcRuntimeStage, ProcessStageState.Failed, "未能完成依赖检查");
                SetProcessStage(gstreamerStage, ProcessStageState.Failed, "未能完成插件检查");
                if (activeOperation == "msi-install-run") {
                    SetProcessStage(launchStage, ProcessStageState.Skipped, "安装未通过，未启动");
                }
            }
        }

        private void UpdateProcessStagesFromResult(ScriptResult result, bool processSucceeded)
        {
            if (result == null) {
                MarkActiveOperationFailed("没有收到操作结果");
                return;
            }
            if (result.Operation == "run") {
                SetProcessStage(launchStage, processSucceeded ? ProcessStageState.Success : ProcessStageState.Failed,
                    processSucceeded ? "启动诊断通过" : DescribeFailure(result));
                return;
            }
            if (result.Operation == "stop") {
                SetProcessStage(stopStage, processSucceeded ? ProcessStageState.Success : ProcessStageState.Failed,
                    processSucceeded ? "进程已停止" : DescribeFailure(result));
                return;
            }
            if (result.Operation != "msi-install" && result.Operation != "msi-install-run") {
                return;
            }

            Dictionary<string, object> root = null;
            try {
                if (!String.IsNullOrWhiteSpace(result.JsonOutput)) {
                    root = ParseJsonObject(result.JsonOutput);
                }
            } catch {
            }
            if (root == null) {
                MarkActiveOperationFailed(DescribeFailure(result));
                return;
            }

            bool installed = GetBoolean(root, "nearCastInstalled");
            SetProcessStage(installStage, installed
                ? ProcessStageState.Success
                : ProcessStageState.Failed,
                installed ? "MSI 安装完成" : GetString(root, "reason"));

            object vcValue;
            Dictionary<string, object> vc = root.TryGetValue("vcRuntime", out vcValue)
                ? vcValue as Dictionary<string, object> : null;
            if (vc == null) {
                SetProcessStage(vcRuntimeStage, ProcessStageState.Warning, "旧流程，启动时再检查");
            } else {
                bool vcSuccess = GetBoolean(vc, "success");
                bool reboot = GetBoolean(vc, "rebootRequired");
                SetProcessStage(vcRuntimeStage,
                    vcSuccess ? (reboot ? ProcessStageState.Warning : ProcessStageState.Success) : ProcessStageState.Failed,
                    vcSuccess ? (reboot ? "版本通过，重启后生效" : "版本满足要求") : GetString(vc, "reason"));
            }

            object gstValue;
            Dictionary<string, object> gst = root.TryGetValue("gstreamer", out gstValue)
                ? gstValue as Dictionary<string, object> : null;
            if (gst == null) {
                SetProcessStage(gstreamerStage, ProcessStageState.Warning, "旧流程，启动时再检查");
            } else {
                bool gstSuccess = GetBoolean(gst, "success");
                SetProcessStage(gstreamerStage, gstSuccess ? ProcessStageState.Success : ProcessStageState.Failed,
                    gstSuccess ? (GetString(gst, "reason") == "ReadyAfterRegistryRefresh" ? "刷新缓存后通过" : "D3D11 插件通过") : GetString(gst, "reason"));
            }

            bool dependenciesReady;
            object dependenciesValue;
            if (root.TryGetValue("dependenciesReady", out dependenciesValue) && dependenciesValue != null &&
                Boolean.TryParse(Convert.ToString(dependenciesValue), out dependenciesReady) && !dependenciesReady) {
                if (result.Operation == "msi-install-run") {
                    SetProcessStage(launchStage, ProcessStageState.Skipped, "依赖未通过，未启动");
                }
            }
            if (result.Operation == "msi-install") {
                SetProcessStage(launchStage, ProcessStageState.Skipped, "未请求启动");
            } else {
                SetProcessStage(launchStage, processSucceeded ? ProcessStageState.Success : ProcessStageState.Failed,
                    processSucceeded ? "NearHub Cast 已启动" : "安装完成但启动失败");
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

        private void AppendOutput(string output)
        {
            if (!String.IsNullOrWhiteSpace(output)) {
                AppendLog(output.Trim());
            }
        }

        private void ShowError(string message)
        {
            if (String.IsNullOrWhiteSpace(message)) {
                message = "未知错误。";
            }
            AppendLog("失败：" + message);
            statusLabel.Text = "操作失败";
            MessageBox.Show(this, message, "NearHub Cast 操作失败", MessageBoxButtons.OK, MessageBoxIcon.Error);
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
                        GetString(release, "msiName"),
                        GetBoolean(release, "hasMsiSha256") ? "可用" : "缺失",
                        GetString(release, "zipName"),
                        GetBoolean(release, "hasSha256") ? "可用" : "缺失");
                }
                releasesGrid.ClearSelection();
            } finally {
                populatingReleaseGrid = false;
            }
        }

        private static string DescribeFailure(ScriptResult result)
        {
            if (result.Operation == "msi-install-run") {
                if (!String.IsNullOrWhiteSpace(result.StandardError)) {
                    return "MSI 安装成功，但 NearHub Cast 启动失败：" + result.StandardError.Trim();
                }
                if (!String.IsNullOrWhiteSpace(result.StandardOutput)) {
                    return "MSI 安装成功，但 NearHub Cast 启动失败：" + result.StandardOutput.Trim();
                }
            }
            if (!String.IsNullOrWhiteSpace(result.JsonOutput)) {
                try {
                    Dictionary<string, object> root = ParseJsonObject(result.JsonOutput);
                    string error = GetString(root, "error");
                    string reason = GetString(root, "reason");
                    object installValue;
                    if (root.TryGetValue("installResult", out installValue)) {
                        Dictionary<string, object> install = installValue as Dictionary<string, object>;
                        if (install != null) {
                            if (String.IsNullOrWhiteSpace(error)) {
                                error = GetString(install, "error");
                            }
                            if (String.IsNullOrWhiteSpace(reason)) {
                                reason = GetString(install, "reason");
                            }
                        }
                    }
                    if (!String.IsNullOrWhiteSpace(error)) {
                        return String.IsNullOrWhiteSpace(reason) ? error : reason + ": " + error;
                    }
                    if (!String.IsNullOrWhiteSpace(reason)) {
                        return reason;
                    }
                } catch {
                }
            }
            if (!String.IsNullOrWhiteSpace(result.StandardError)) {
                return result.StandardError.Trim();
            }
            if (!String.IsNullOrWhiteSpace(result.StandardOutput)) {
                return result.StandardOutput.Trim();
            }
            return "操作失败，退出码 " + result.ExitCode;
        }

        private static Dictionary<string, object> ParseJsonObject(string json)
        {
            JavaScriptSerializer serializer = new JavaScriptSerializer();
            serializer.MaxJsonLength = Int32.MaxValue;
            Dictionary<string, object> value = serializer.DeserializeObject((json ?? String.Empty).Trim()) as Dictionary<string, object>;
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

        internal static ScriptResult RunOperation(OperationRequest request)
        {
            return RunOperation(request, null);
        }

        private static ScriptResult RunOperation(OperationRequest request, Action<OperationProgress> progressCallback)
        {
            if (request.Operation == "list" || request.Operation == "script-tools") {
                return RunDownloader(request);
            }
            if (request.Operation == "msi-download" || request.Operation == "msi-install" ||
                request.Operation == "msi-install-run") {
                ScriptResult install = RunInstaller(request, progressCallback);
                if (install.ExitCode != 0 || request.Operation != "msi-install-run") {
                    return install;
                }
                ScriptResult run = RunNearCast(request);
                run.Operation = "msi-install-run";
                run.JsonOutput = install.JsonOutput;
                return run;
            }
            if (request.Operation == "run") {
                return RunNearCast(request);
            }
            if (request.Operation == "stop") {
                return RunStop(false);
            }
            if (request.Operation == "upload-logs") {
                return RunUploadLogs(request);
            }
            throw new InvalidOperationException("Unknown operation: " + request.Operation);
        }

        private static ScriptResult RunDownloader(OperationRequest request)
        {
            string root = CreateOperationDirectory();
            try {
                string script = Path.Combine(root, "Download-NearCastScriptTools.ps1");
                ExtractResource(DownloadScriptResource, script);
                List<string> arguments = NewPowerShellArguments(script);
                if (request.Operation == "list") {
                    arguments.Add("-List");
                    arguments.Add("-ListLimit");
                    arguments.Add(Convert.ToString(request.ListLimit));
                } else if (!String.IsNullOrWhiteSpace(request.Version)) {
                    arguments.Add("-Version");
                    arguments.Add(request.Version);
                    arguments.Add("-DownloadDir");
                    arguments.Add(request.DownloadDirectory);
                } else {
                    arguments.Add("-Latest");
                    arguments.Add("-DownloadDir");
                    arguments.Add(request.DownloadDirectory);
                }
                arguments.Add("-ReleaseFilter");
                arguments.Add(String.IsNullOrWhiteSpace(request.ReleaseFilter) ? "all" : request.ReleaseFilter);
                if (!request.UseSystemProxy) {
                    arguments.Add("-NoSystemProxy");
                }
                if (request.Force && request.Operation != "list") {
                    arguments.Add("-Force");
                }
                arguments.Add("-JsonOnly");
                arguments.Add("-NoProgress");
                ScriptResult result = RunPowerShell(arguments, request.Operation);
                result.JsonOutput = result.StandardOutput;
                return result;
            } finally {
                DeleteOperationDirectory(root);
            }
        }

        private static ScriptResult RunInstaller(OperationRequest request, Action<OperationProgress> progressCallback)
        {
            string root = CreateOperationDirectory();
            try {
                string script = Path.Combine(root, "Install-LatestNearCast.ps1");
                ExtractResource(InstallScriptResource, script);
                ExtractResource(
                    InstallPrerequisitesResource,
                    Path.Combine(root, "NearCast-InstallPrerequisites.psm1"));
                List<string> arguments = NewPowerShellArguments(script);
                arguments.Add("-Source");
                arguments.Add("Mosapi");
                arguments.Add("-DownloadDir");
                arguments.Add(request.DownloadDirectory);
                if (!String.IsNullOrWhiteSpace(request.Version)) {
                    arguments.Add("-Version");
                    arguments.Add(request.Version);
                }
                arguments.Add("-ReleaseFilter");
                arguments.Add(String.IsNullOrWhiteSpace(request.ReleaseFilter) ? "all" : request.ReleaseFilter);
                if (!request.UseSystemProxy) {
                    arguments.Add("-NoSystemProxy");
                }
                if (request.Force) {
                    arguments.Add("-ForceDownload");
                }
                if (request.Operation == "msi-download") {
                    arguments.Add("-DownloadOnly");
                } else {
                    arguments.Add("-Elevate");
                    arguments.Add("-InstallDir");
                    arguments.Add(ResolveInstallDirectory(request.NearCastTarget));
                }
                arguments.Add("-ResultPath");
                arguments.Add(Path.Combine(root, "nearcast-gui-" + request.Operation + ".result.json"));
                arguments.Add("-JsonOnly");
                arguments.Add("-NoProgress");
                arguments.Add("-ProgressEvents");
                ScriptResult result = RunPowerShell(arguments, request.Operation, progressCallback);
                result.JsonOutput = result.StandardOutput;
                result.StandardOutput = String.Empty;
                return result;
            } finally {
                DeleteOperationDirectory(root);
            }
        }

        private static ScriptResult RunNearCast(OperationRequest request)
        {
            string root = CreateOperationDirectory();
            try {
                InstalledVersionInfo installed = DetectInstalledVersion(request.NearCastTarget);
                if (!installed.Installed) throw new InvalidOperationException("未找到目标接收端。");
                string cache = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "NearCastToolsManager", "version-tools");
                LaunchBundle bundle = VersionedLaunch.Resolve(installed.InstallDirectory, installed.Version, installed.ExecutablePath, cache,
                    delegate(string version, string directory) {
                        ScriptResult download = RunDownloader(new OperationRequest { Operation = "script-tools", Version = version,
                            DownloadDirectory = directory, ReleaseFilter = "all", UseSystemProxy = request.UseSystemProxy });
                        if (download.ExitCode != 0) throw new InvalidOperationException("无法取得目标版本配套脚本：" + download.StandardError);
                        Dictionary<string, object> facts = ParseJsonObject(download.JsonOutput);
                        if (VersionedLaunch.NormalizeVersion(Convert.ToString(facts["version"])) != version) throw new InvalidOperationException("下载脚本版本不一致。");
                        return Convert.ToString(facts["zipPath"]);
                    });
                string runBatch = Path.Combine(bundle.Root, "Run-NearCast.bat");
                string userArgsFile = Path.Combine(root, "gui-user-args.txt");
                string[] nativeArguments = SplitCommandLine(bundle.ReceiverOwnsSettings ? request.ReceiverManagedRunArguments : request.RunArguments);
                string warning = String.Empty;
                if (!bundle.Declared) nativeArguments = VersionedLaunch.AdaptHistorical(nativeArguments, out warning);
                else if (bundle.ReceiverOwnsSettings) warning = "新版接收端自行保存配置。通过 WS 控制面修改接收偏好。";
                File.WriteAllLines(userArgsFile, nativeArguments, new UTF8Encoding(false));
                string launchResultPath = Path.Combine(root, "launch-result.json");
                ProcessStartInfo start = new ProcessStartInfo();
                start.FileName = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "cmd.exe");
                start.Arguments = "/d /s /c \"\"" + runBatch + "\" -r\"";
                start.UseShellExecute = false;
                start.CreateNoWindow = true;
                start.RedirectStandardOutput = true;
                start.RedirectStandardError = true;
                Encoding outputEncoding = bundle.Declared ? new UTF8Encoding(false) : Encoding.GetEncoding(CultureInfo.CurrentCulture.TextInfo.OEMCodePage);
                start.StandardOutputEncoding = outputEncoding; start.StandardErrorEncoding = outputEncoding;
                start.EnvironmentVariables["NEARCAST_GUI_TARGET_PATH"] = installed.ExecutablePath;
                start.EnvironmentVariables["NEARCAST_GUI_USER_ARGS_FILE"] = userArgsFile;
                start.EnvironmentVariables["NEARCAST_GUI_ARGS_UTF8"] = "1";
                start.EnvironmentVariables["NEARCAST_LAUNCH_RESULT_PATH"] = launchResultPath;
                ScriptResult result = ExecuteProcess(start, request.Operation);
                if (File.Exists(launchResultPath)) result.StandardOutput += "\r\n" + File.ReadAllText(launchResultPath, Encoding.UTF8);
                result.StandardOutput = "Matched script-tools: " + bundle.Version + " (" + bundle.Root + ")\r\n" + warning + "\r\n" + result.StandardOutput;
                return result;
            } finally {
                DeleteOperationDirectory(root);
            }
        }

        private static ScriptResult RunStop(bool dryRun)
        {
            string root = CreateOperationDirectory();
            try {
                string script = Path.Combine(root, "Stop-NearCast.ps1");
                ExtractResource(StopScriptResource, script);
                List<string> arguments = NewPowerShellArguments(script);
                arguments.Add("-TimeoutSeconds");
                arguments.Add("5");
                if (dryRun) {
                    arguments.Add("-DryRun");
                }
                return RunPowerShell(arguments, "stop");
            } finally {
                DeleteOperationDirectory(root);
            }
        }

        private static ScriptResult RunUploadLogs(OperationRequest request)
        {
            string root = CreateOperationDirectory();
            try {
                string script = Path.Combine(root, "Upload-NearCastLogs.ps1");
                ExtractResource(UploadLogsResource, script);
                List<string> arguments = NewPowerShellArguments(script);
                arguments.Add("-InstallDir");
                arguments.Add(ResolveInstallDirectory(request.NearCastTarget));
                arguments.Add("-Email");
                arguments.Add(request.FeedbackEmail);
                arguments.Add("-Message");
                arguments.Add(request.FeedbackMessage ?? String.Empty);
                arguments.Add("-JsonOnly");
                arguments.Add("-NoProgress");
                ScriptResult result = RunPowerShell(arguments, request.Operation);
                result.JsonOutput = result.StandardOutput;
                return result;
            } finally {
                DeleteOperationDirectory(root);
            }
        }

        private static List<string> NewPowerShellArguments(string scriptPath)
        {
            return new List<string>(new[] {
                "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", scriptPath
            });
        }

        private static ScriptResult RunPowerShell(List<string> arguments, string operation)
        {
            return RunPowerShell(arguments, operation, null);
        }

        private static ScriptResult RunPowerShell(
            List<string> arguments,
            string operation,
            Action<OperationProgress> progressCallback)
        {
            ProcessStartInfo start = new ProcessStartInfo();
            start.FileName = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.System),
                "WindowsPowerShell",
                "v1.0",
                "powershell.exe");
            start.Arguments = JoinArguments(arguments);
            start.UseShellExecute = false;
            start.CreateNoWindow = true;
            start.RedirectStandardOutput = true;
            start.RedirectStandardError = true;
            start.StandardOutputEncoding = Encoding.UTF8;
            start.StandardErrorEncoding = Encoding.UTF8;
            start.EnvironmentVariables["NEARCAST_SCRIPT_TOOLS_GUI_UTF8"] = "1";
            return ExecuteProcess(start, operation, progressCallback);
        }

        private static ScriptResult ExecuteProcess(ProcessStartInfo start, string operation)
        {
            return ExecuteProcess(start, operation, null);
        }

        private static ScriptResult ExecuteProcess(
            ProcessStartInfo start,
            string operation,
            Action<OperationProgress> progressCallback)
        {
            PrepareChildEnvironment(start);
            StringBuilder stdout = new StringBuilder();
            StringBuilder stderr = new StringBuilder();
            object outputLock = new object();
            object errorLock = new object();
            using (Process process = new Process())
            {
                process.StartInfo = start;
                process.OutputDataReceived += delegate(object sender, DataReceivedEventArgs e) {
                    if (e.Data != null) {
                        lock (outputLock) { stdout.AppendLine(e.Data); }
                    }
                };
                process.ErrorDataReceived += delegate(object sender, DataReceivedEventArgs e) {
                    if (e.Data != null) {
                        OperationProgress update;
                        if (TryParseProgressEvent(e.Data, out update)) {
                            if (progressCallback != null) {
                                progressCallback(update);
                            }
                        } else {
                            lock (errorLock) { stderr.AppendLine(e.Data); }
                        }
                    }
                };
                process.Start();
                process.BeginOutputReadLine();
                process.BeginErrorReadLine();
                process.WaitForExit();
                process.WaitForExit();
                return new ScriptResult {
                    ExitCode = process.ExitCode,
                    Operation = operation,
                    StandardOutput = stdout.ToString(),
                    StandardError = stderr.ToString(),
                    JsonOutput = String.Empty
                };
            }
        }

        private static void PrepareChildEnvironment(ProcessStartInfo start)
        {
            // A manager started by PowerShell 7 may inherit its module paths,
            // but all script children run in Windows PowerShell 5.1. Resolve
            // the matching built-in modules first (not the host's v7 Utility).
            string nativeModules = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System),
                "WindowsPowerShell", "v1.0", "Modules");
            if (Directory.Exists(nativeModules)) {
                string inheritedModules = start.EnvironmentVariables["PSModulePath"];
                List<string> modules = new List<string>();
                modules.Add(nativeModules);
                foreach (string entry in (inheritedModules ?? String.Empty).Split(';')) {
                    if (!String.IsNullOrWhiteSpace(entry) && !String.Equals(entry.Trim().Trim('"'),
                        nativeModules, StringComparison.OrdinalIgnoreCase)) modules.Add(entry);
                }
                start.EnvironmentVariables["PSModulePath"] = String.Join(";", modules.ToArray());
            }
            // Historical version-matched runners also compile their process
            // helper with Add-Type. Clean only their inherited environment;
            // never rewrite an installed runner or the user's global LIB.
            string inherited = start.EnvironmentVariables["LIB"];
            if (String.IsNullOrEmpty(inherited)) return;
            List<string> existing = new List<string>();
            foreach (string entry in inherited.Split(';')) {
                string path = entry.Trim().Trim('"');
                if (path.Length > 0 && Directory.Exists(Environment.ExpandEnvironmentVariables(path)))
                    existing.Add(entry);
            }
            if (existing.Count == 0) start.EnvironmentVariables.Remove("LIB");
            else start.EnvironmentVariables["LIB"] = String.Join(";", existing.ToArray());
        }

        internal static int RunChildEnvironmentSelfTest()
        {
            string root = CreateOperationDirectory();
            string original = Environment.GetEnvironmentVariable("LIB");
            string originalModules = Environment.GetEnvironmentVariable("PSModulePath");
            try {
                string valid = Path.Combine(root, "existing SDK lib");
                Directory.CreateDirectory(valid);
                string missing = Path.Combine(root, "missing SDK lib");
                string shadowModules = Path.Combine(root, "host-modules");
                string shadowUtility = Path.Combine(shadowModules, "Microsoft.PowerShell.Utility");
                Directory.CreateDirectory(shadowUtility);
                File.WriteAllText(Path.Combine(shadowUtility, "Microsoft.PowerShell.Utility.psd1"),
                    "@{ModuleVersion='7.0.0';PowerShellVersion='99.0';FunctionsToExport=@('Get-FileHash')}",
                    new UTF8Encoding(false));
                File.WriteAllText(Path.Combine(root, "hash-fixture.txt"), "abc", new UTF8Encoding(false));
                string script = Path.Combine(root, "compile-helper.ps1");
                File.WriteAllText(script,
                    "$ErrorActionPreference='Stop'\r\n" +
                    "Add-Type -TypeDefinition 'public static class ManagerEnvironmentFixture { public static int Value=42; }'\r\n" +
                    "if([ManagerEnvironmentFixture]::Value -ne 42){exit 1}\r\n" +
                    "$hash=Get-FileHash -LiteralPath (Join-Path $PSScriptRoot 'hash-fixture.txt') -Algorithm SHA256\r\n" +
                    "if($hash.Hash -ne 'BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD'){exit 2}\r\n" +
                    "Write-Output $env:LIB\r\n", new UTF8Encoding(false));
                ProcessStartInfo start = new ProcessStartInfo();
                start.FileName = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System),
                    "WindowsPowerShell", "v1.0", "powershell.exe");
                start.Arguments = JoinArguments(NewPowerShellArguments(script));
                start.UseShellExecute = false; start.CreateNoWindow = true;
                start.RedirectStandardOutput = true; start.RedirectStandardError = true;
                start.EnvironmentVariables["LIB"] = missing + ";" + valid;
                start.EnvironmentVariables["PSModulePath"] = shadowModules + ";" + originalModules;
                ScriptResult result = ExecuteProcess(start, "environment-self-test");
                if (result.ExitCode != 0 || result.StandardOutput.Trim() != valid ||
                    !String.IsNullOrWhiteSpace(result.StandardError)) return 11;
                start.EnvironmentVariables["LIB"] = missing;
                result = ExecuteProcess(start, "environment-self-test");
                return result.ExitCode == 0 && String.IsNullOrWhiteSpace(result.StandardOutput) &&
                    String.IsNullOrWhiteSpace(result.StandardError) &&
                    Environment.GetEnvironmentVariable("LIB") == original &&
                    Environment.GetEnvironmentVariable("PSModulePath") == originalModules ? 0 : 12;
            } finally { DeleteOperationDirectory(root); }
        }

        internal static bool TryParseProgressEvent(string line, out OperationProgress update)
        {
            update = null;
            if (String.IsNullOrWhiteSpace(line) ||
                !line.StartsWith(ProgressEventPrefix, StringComparison.Ordinal)) {
                return false;
            }

            try {
                Dictionary<string, object> value = ParseJsonObject(line.Substring(ProgressEventPrefix.Length));
                OperationProgress parsed = new OperationProgress();
                parsed.Type = GetString(value, "type");
                parsed.Path = GetString(value, "path");
                parsed.Percent = GetInteger(value, "percent");
                parsed.ReceivedBytes = GetLong(value, "receivedBytes");
                parsed.TotalBytes = GetLong(value, "totalBytes");
                parsed.Reused = GetBoolean(value, "reused");
                if (String.IsNullOrWhiteSpace(parsed.Type)) {
                    return false;
                }
                update = parsed;
                return true;
            } catch {
                return false;
            }
        }

        internal static bool DownloadProgressProtocolIsValid()
        {
            OperationProgress update;
            bool progressValid = TryParseProgressEvent(
                ProgressEventPrefix + "{\"type\":\"download-progress\",\"path\":\"C:\\\\NearCast.msi\",\"percent\":42,\"receivedBytes\":44040192,\"totalBytes\":104857600}",
                out update);
            return progressValid &&
                update != null &&
                update.Type == "download-progress" &&
                update.Path == "C:\\NearCast.msi" &&
                update.Percent == 42 &&
                update.ReceivedBytes == 44040192L &&
                update.TotalBytes == 104857600L &&
                !TryParseProgressEvent("ordinary error output", out update) &&
                !TryParseProgressEvent(ProgressEventPrefix + "not-json", out update);
        }

        private static int GetInteger(Dictionary<string, object> value, string key)
        {
            object item;
            int parsed;
            return value.TryGetValue(key, out item) && item != null &&
                Int32.TryParse(Convert.ToString(item, CultureInfo.InvariantCulture), out parsed) ? parsed : 0;
        }

        private static long GetLong(Dictionary<string, object> value, string key)
        {
            object item;
            long parsed;
            return value.TryGetValue(key, out item) && item != null &&
                Int64.TryParse(Convert.ToString(item, CultureInfo.InvariantCulture), out parsed) ? parsed : 0;
        }

        private static string CreateOperationDirectory()
        {
            string root = Path.Combine(
                Path.GetTempPath(),
                "NearCastToolsManager",
                Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            return root;
        }

        private static void DeleteOperationDirectory(string root)
        {
            try {
                if (Directory.Exists(root)) {
                    Directory.Delete(root, true);
                }
            } catch {
            }
        }

        private static void ExtractResource(string resourceName, string path)
        {
            using (Stream input = Assembly.GetExecutingAssembly().GetManifestResourceStream(resourceName))
            {
                if (input == null) {
                    throw new InvalidOperationException("EXE 中缺少嵌入资源：" + resourceName);
                }
                using (FileStream output = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.Read))
                {
                    input.CopyTo(output);
                }
            }
        }

        private static string ResolveInstallDirectory(string target)
        {
            string full = Path.GetFullPath(Environment.ExpandEnvironmentVariables(target));
            return String.Equals(Path.GetExtension(full), ".exe", StringComparison.OrdinalIgnoreCase)
                ? Path.GetDirectoryName(full)
                : full;
        }

        private static string ResolveNearCastExecutable(string target)
        {
            if (String.IsNullOrWhiteSpace(target)) {
                return String.Empty;
            }
            string full = Path.GetFullPath(Environment.ExpandEnvironmentVariables(target));
            return String.Equals(Path.GetExtension(full), ".exe", StringComparison.OrdinalIgnoreCase)
                ? full
                : Path.Combine(full, "nearcast.exe");
        }

        internal static InstalledVersionInfo DetectInstalledVersion(string target)
        {
            InstalledVersionInfo result = new InstalledVersionInfo();
            result.Version = String.Empty;
            result.Source = String.Empty;
            result.InstallDirectory = String.Empty;
            result.ExecutablePath = String.Empty;
            if (String.IsNullOrWhiteSpace(target)) {
                return result;
            }

            result.InstallDirectory = ResolveInstallDirectory(target);
            result.ExecutablePath = ResolveNearCastExecutable(target);
            string versionPath = Path.Combine(result.InstallDirectory, "VERSION.txt");
            result.Installed = File.Exists(result.ExecutablePath);
            if (!result.Installed) {
                return result;
            }

            string receiptVersion = VersionedLaunch.InstalledVersionFromReceipt(result.InstallDirectory, result.ExecutablePath);
            if (receiptVersion != null) {
                result.Version = receiptVersion;
                result.Source = "nearcast-launch-package.json (EXE verified)";
                return result;
            }

            if (File.Exists(versionPath)) {
                string contents = File.ReadAllText(versionPath, Encoding.UTF8).Trim();
                string[] lines = contents.Split(new[] { "\r\n", "\n", "\r" }, StringSplitOptions.None);
                foreach (string line in lines) {
                    int equals = line.IndexOf('=');
                    if (equals > 0 && String.Equals(
                        line.Substring(0, equals).Trim(),
                        "version",
                        StringComparison.OrdinalIgnoreCase)) {
                        string value = line.Substring(equals + 1).Trim();
                        if (!String.IsNullOrWhiteSpace(value)) {
                            result.Version = value;
                            result.Source = "VERSION.txt";
                            return result;
                        }
                    }
                }
                if (lines.Length == 1 && !String.IsNullOrWhiteSpace(contents)) {
                    result.Version = contents;
                    result.Source = "VERSION.txt";
                    return result;
                }
            }

            if (File.Exists(result.ExecutablePath)) {
                FileVersionInfo executableVersion = FileVersionInfo.GetVersionInfo(result.ExecutablePath);
                result.Version = !String.IsNullOrWhiteSpace(executableVersion.ProductVersion)
                    ? executableVersion.ProductVersion.Trim()
                    : (executableVersion.FileVersion ?? String.Empty).Trim();
                if (!String.IsNullOrWhiteSpace(result.Version)) {
                    result.Source = "nearcast.exe";
                }
            }
            return result;
        }

        internal static RunningNearCastInfo DetectRunningNearCastProcesses(string processName)
        {
            string normalizedName = String.IsNullOrWhiteSpace(processName) ? "nearcast" : processName.Trim();
            if (normalizedName.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)) {
                normalizedName = Path.GetFileNameWithoutExtension(normalizedName);
            }

            Process[] processes = Process.GetProcessesByName(normalizedName);
            List<string> descriptions = new List<string>();
            int inaccessiblePathCount = 0;
            try {
                foreach (Process process in processes) {
                    try {
                        string executablePath = process.MainModule == null
                            ? String.Empty
                            : process.MainModule.FileName;
                        if (String.IsNullOrWhiteSpace(executablePath)) {
                            inaccessiblePathCount++;
                            descriptions.Add(String.Format("PID {0}  ·  路径不可访问", process.Id));
                        } else {
                            descriptions.Add(String.Format("PID {0}  ·  {1}", process.Id, executablePath));
                        }
                    } catch (Win32Exception) {
                        inaccessiblePathCount++;
                        descriptions.Add(String.Format("PID {0}  ·  路径不可访问（权限不足）", process.Id));
                    } catch (InvalidOperationException) {
                        descriptions.Add(String.Format("PID {0}  ·  查询时进程已退出", process.Id));
                    }
                }
            } finally {
                foreach (Process process in processes) {
                    process.Dispose();
                }
            }

            descriptions.Sort(StringComparer.CurrentCultureIgnoreCase);
            return new RunningNearCastInfo {
                ProcessCount = processes.Length,
                InaccessiblePathCount = inaccessiblePathCount,
                ProcessDescriptions = descriptions.ToArray()
            };
        }

        internal static string[] SplitCommandLine(string commandLine)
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

        internal static bool EmbeddedResourcesAreValid()
        {
            return ResourceContains(DownloadScriptResource, "Get-AvailableNearCastReleases") &&
                ResourceContains(DownloadScriptResource, "NoSystemProxy") &&
                ResourceContains(DownloadScriptResource, "Save-ScriptToolsRelease") &&
                ResourceContains(InstallScriptResource, "DownloadOnly") &&
                ResourceContains(InstallScriptResource, "NoSystemProxy") &&
                ResourceContains(InstallScriptResource, "Invoke-NearCastMsiInstall") &&
                ResourceContains(InstallScriptResource, "Invoke-NearCastInstalledPrerequisites") &&
                ResourceContains(InstallPrerequisitesResource, "Install-NearCastVcRuntimePrerequisite") &&
                ResourceContains(InstallPrerequisitesResource, "Test-NearCastGStreamerPrerequisite") &&
                ResourceContains(RunBatchResource, "Run-NearCast.ps1") &&
                ResourceContains(RunnerResource, "NEARCAST_GUI_TARGET_PATH") &&
                ResourceContains(ContractResource, "launchApiVersion") &&
                ResourceDoesNotContain(RunBatchResource, "--hid-timeout-ms") &&
                ResourceDoesNotContain(RunBatchResource, "--hid-silent-audio-policy") &&
                ResourceDoesNotContain(RunBatchResource, "--hid-dump-dir") &&
                ResourceContains(DiagnosticsResource, "AppArgsFile") &&
                ResourceContains(StopScriptResource, "Get-NearCastProcessSnapshot") &&
                ResourceContains(UploadLogsResource, "Invoke-MosapiUpload");
        }

        private static bool ResourceContains(string resourceName, string marker)
        {
            using (Stream input = Assembly.GetExecutingAssembly().GetManifestResourceStream(resourceName))
            {
                if (input == null) {
                    return false;
                }
                using (StreamReader reader = new StreamReader(input, Encoding.UTF8, true))
                {
                    return reader.ReadToEnd().Contains(marker);
                }
            }
        }

        private static bool ResourceDoesNotContain(string resourceName, string marker)
        {
            return !ResourceContains(resourceName, marker);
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
            releasesGrid.Rows.Add(
                "0.1.76", "alpha", "optional",
                "NearCast-0.1.76-windows-x64.msi", "可用",
                "NearCast-v0.1.76-script-tools.zip", "可用");
            releasesGrid.ClearSelection();
            populatingReleaseGrid = false;
            releasesGrid.Rows[0].Selected = true;
            Application.DoEvents();
            return versionMode.Checked && versionText.Text == "0.1.76" && versionText.Enabled;
        }

        internal static bool RunArgumentParserIsValid()
        {
            string[] values = SplitCommandLine("--airplay-name \"Room A\" --source hid");
            return values.Length == 4 && values[0] == "--airplay-name" &&
                values[1] == "Room A" && values[2] == "--source" && values[3] == "hid";
        }

        internal static int RunBatchHelpSelfTest()
        {
            string root = CreateOperationDirectory();
            try {
                string runBatch = Path.Combine(root, "Run-NearCast.bat");
                string diagnostics = Path.Combine(root, "Run-nearcast-Diagnostics.ps1");
                ExtractResource(RunBatchResource, runBatch);
                ExtractResource(DiagnosticsResource, diagnostics);
                ExtractResource(RunnerResource, Path.Combine(root, "Run-NearCast.ps1"));
                ExtractResource(ContractResource, Path.Combine(root, "nearcast-launch-contract.json"));
                ProcessStartInfo start = new ProcessStartInfo();
                start.FileName = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "cmd.exe");
                start.Arguments = "/d /s /c \"\"" + runBatch + "\" -h\"";
                start.UseShellExecute = false;
                start.CreateNoWindow = true;
                start.RedirectStandardOutput = true;
                start.RedirectStandardError = true;
                Encoding oem = Encoding.GetEncoding(CultureInfo.CurrentCulture.TextInfo.OEMCodePage);
                start.StandardOutputEncoding = oem;
                start.StandardErrorEncoding = oem;
                ScriptResult result = ExecuteProcess(start, "run-help");
                return result.ExitCode == 0 && result.StandardOutput.Contains("Run-NearCast.bat -r") ? 0 : 8;
            } finally {
                DeleteOperationDirectory(root);
            }
        }

        internal static int RunStopDryRunSelfTest()
        {
            ScriptResult result = RunStop(true);
            return result.ExitCode;
        }

        internal static int RunInstalledVersionDetectionSelfTest()
        {
            string root = Path.Combine(
                Path.GetTempPath(),
                "NearCastToolsManager-version-test-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            try {
                string versionPath = Path.Combine(root, "VERSION.txt");
                File.WriteAllBytes(Path.Combine(root, "nearcast.exe"), new byte[0]);
                File.WriteAllText(
                    versionPath,
                    "name=NearCast\r\npackageName=NearCast-v9.8.7-windows-x64\r\nversion=v9.8.7\r\ngit=0123456\r\n",
                    Encoding.UTF8);
                InstalledVersionInfo manifest = DetectInstalledVersion(root);
                if (!manifest.Installed || manifest.Version != "v9.8.7" || manifest.Source != "VERSION.txt") {
                    return 91;
                }

                string fixtureExe = Path.Combine(root, "nearcast.exe");
                string fixtureHash;
                using (System.Security.Cryptography.SHA256 hash = System.Security.Cryptography.SHA256.Create())
                using (Stream input = File.OpenRead(fixtureExe))
                    fixtureHash = BitConverter.ToString(hash.ComputeHash(input)).Replace("-", "").ToLowerInvariant();
                File.WriteAllText(Path.Combine(root, "nearcast-launch-package.json"),
                    new JavaScriptSerializer().Serialize(new { schemaVersion = 1, packageVersion = "v9.8.8", executableSha256 = fixtureHash }));
                InstalledVersionInfo receipt = DetectInstalledVersion(root);
                if (receipt.Version != "v9.8.8" || receipt.Source != "nearcast-launch-package.json (EXE verified)") return 94;
                File.AppendAllText(fixtureExe, "changed");
                bool rejected = false;
                try { DetectInstalledVersion(root); } catch (InvalidOperationException) { rejected = true; }
                if (!rejected) return 95;
                File.Delete(Path.Combine(root, "nearcast-launch-package.json"));
                File.Delete(versionPath);
                InstalledVersionInfo fallback = DetectInstalledVersion(Assembly.GetExecutingAssembly().Location);
                string expectedVersion = Assembly.GetExecutingAssembly().GetName().Version.ToString();
                if (!fallback.Installed || fallback.Version != expectedVersion || fallback.Source != "nearcast.exe") {
                    return 92;
                }

                InstalledVersionInfo missing = DetectInstalledVersion(Path.Combine(root, "missing"));
                return !missing.Installed && String.IsNullOrWhiteSpace(missing.Version) ? 0 : 93;
            } finally {
                DeleteOperationDirectory(root);
            }
        }

        internal static int RunRunningProcessDetectionSelfTest()
        {
            using (Process current = Process.GetCurrentProcess())
            {
                RunningNearCastInfo result = DetectRunningNearCastProcesses(current.ProcessName);
                string pidMarker = "PID " + current.Id;
                if (result.ProcessCount < 1 || result.ProcessDescriptions == null) {
                    return 94;
                }
                foreach (string description in result.ProcessDescriptions) {
                    if (!String.IsNullOrWhiteSpace(description) && description.Contains(pidMarker)) {
                        return 0;
                    }
                }
                return 95;
            }
        }

        internal bool RunningStatusViewIsValid()
        {
            RefreshRunningStatus(false);
            return !String.IsNullOrWhiteSpace(runningStatusText.Text) &&
                !String.IsNullOrWhiteSpace(runningPathsText.Text) &&
                refreshRunningStatusButton.Text == "刷新";
        }

        internal bool CompactButtonAlignmentIsValid()
        {
            return queryButton.Width == browseDownloadButton.Width &&
                queryButton.Width == installRunButton.Width &&
                queryButton.Height == browseDownloadButton.Height &&
                queryButton.Height == installRunButton.Height &&
                installMsiButton.Height == installRunButton.Height &&
                installMsiButton.Top == installRunButton.Top &&
                installMsiButton.Bottom == installRunButton.Bottom &&
                installMsiButton.Text == "安装 MSI" &&
                browseNearCastButton.Width == refreshInstalledVersionButton.Width &&
                browseNearCastButton.Right == refreshInstalledVersionButton.Right &&
                browseNearCastButton.Right == feedbackMessage.Right &&
                !feedbackMessage.Multiline;
        }

        internal bool SystemProxyOptionIsValid()
        {
            return useSystemProxyCheck.Checked &&
                useSystemProxyCheck.Text == "使用系统代理" &&
                useSystemProxyCheck.Enabled;
        }
    }

    internal static class Program
    {
        [STAThread]
        private static int Main(string[] args)
        {
            if (args.Length == 1 && String.Equals(args[0], "--self-test", StringComparison.OrdinalIgnoreCase)) {
                return DownloaderForm.EmbeddedResourcesAreValid() ? 0 : 3;
            }
            if (args.Length == 1 && String.Equals(args[0], "--self-test-mosapi", StringComparison.OrdinalIgnoreCase)) {
                if (!DownloaderForm.EmbeddedResourcesAreValid()) {
                    return 3;
                }
                ScriptResult result = DownloaderForm.RunOperation(new OperationRequest {
                    Operation = "list",
                    Version = String.Empty,
                    DownloadDirectory = String.Empty,
                    NearCastTarget = String.Empty,
                    RunArguments = String.Empty,
                    ListLimit = 2,
                    Force = false
                });
                return result.ExitCode == 0 && result.JsonOutput.Contains("\"msiName\"") &&
                    result.JsonOutput.Contains("script-tools.zip") ? 0 : 4;
            }
            if (args.Length == 1 && String.Equals(args[0], "--self-test-stop", StringComparison.OrdinalIgnoreCase)) {
                return DownloaderForm.RunStopDryRunSelfTest();
            }
            if (args.Length == 3 && String.Equals(args[0], "--self-test-msi-download", StringComparison.OrdinalIgnoreCase)) {
                ScriptResult result = DownloaderForm.RunOperation(new OperationRequest {
                    Operation = "msi-download",
                    Version = args[2],
                    DownloadDirectory = Path.GetFullPath(args[1]),
                    NearCastTarget = String.Empty,
                    RunArguments = String.Empty,
                    ListLimit = 1,
                    Force = false
                });
                return result.ExitCode == 0 && result.JsonOutput.Contains("Downloaded") ? 0 : 7;
            }
            if (args.Length == 1 && String.Equals(args[0], "--self-test-run-args", StringComparison.OrdinalIgnoreCase)) {
                return DownloaderForm.RunArgumentParserIsValid() ? 0 : 6;
            }
            if (args.Length == 1 && String.Equals(args[0], "--self-test-run-script", StringComparison.OrdinalIgnoreCase)) {
                return DownloaderForm.RunBatchHelpSelfTest();
            }
            if (args.Length == 1 && String.Equals(args[0], "--self-test-installed-version", StringComparison.OrdinalIgnoreCase)) {
                return DownloaderForm.RunInstalledVersionDetectionSelfTest();
            }
            if (args.Length == 1 && String.Equals(args[0], "--self-test-running-status", StringComparison.OrdinalIgnoreCase)) {
                return DownloaderForm.RunRunningProcessDetectionSelfTest();
            }
            if (args.Length == 1 && String.Equals(args[0], "--self-test-download-progress", StringComparison.OrdinalIgnoreCase)) {
                return DownloaderForm.DownloadProgressProtocolIsValid() ? 0 : 8;
            }
            if (args.Length == 1 && String.Equals(args[0], "--self-test-run-environment", StringComparison.OrdinalIgnoreCase)) {
                return DownloaderForm.RunChildEnvironmentSelfTest();
            }

            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            if (args.Length == 1 && String.Equals(args[0], "--self-test-launch-options", StringComparison.OrdinalIgnoreCase)) {
                return LaunchOptions.SelfTest() && LaunchOptionsDialog.UiSelfTest() && VersionedLaunch.SelfTest() ? 0 : 10;
            }
            if (args.Length == 2 && String.Equals(args[0], "--render-launch-preview", StringComparison.OrdinalIgnoreCase)) {
                using (LaunchOptionsDialog preview = new LaunchOptionsDialog(new LaunchOptions { Capacity = 4, Protocols = "hid,airplay,webcast", LanControl = true }, String.Empty)) {
                    preview.RenderPreview(Path.GetFullPath(args[1]));
                }
                return 0;
            }
            if (args.Length == 1 && String.Equals(args[0], "--self-test-ui", StringComparison.OrdinalIgnoreCase)) {
                using (DownloaderForm testForm = new DownloaderForm()) {
                    if (!testForm.VersionSelectionBindingIsValid()) return 51;
                    if (!testForm.RunningStatusViewIsValid()) return 52;
                    if (!testForm.CompactButtonAlignmentIsValid()) return 53;
                    if (!testForm.SystemProxyOptionIsValid()) return 54;
                    return 0;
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
