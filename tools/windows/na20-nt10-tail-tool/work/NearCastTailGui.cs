using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Reflection;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;

[assembly: AssemblyTitle("NA20-NT10 Tail Configuration Tool")]
[assembly: AssemblyProduct("NearCast Tail Configuration Tool")]
[assembly: AssemblyDescription("Reads NA20 AP credentials and writes them to NT10 tail.")]
[assembly: AssemblyVersion("1.0.0.0")]
[assembly: AssemblyFileVersion("1.0.0.0")]

namespace NearCastTailGui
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
        private readonly TextBox na20VidTextBox;
        private readonly TextBox na20PidTextBox;
        private readonly TextBox getApMethodTextBox;
        private readonly TextBox nt10VidTextBox;
        private readonly TextBox nt10PidTextBox;
        private readonly TextBox tailMethodTextBox;
        private readonly TextBox macTextBox;
        private readonly TextBox ipTextBox;
        private readonly TextBox pairTypeTextBox;
        private readonly TextBox commandPreviewTextBox;
        private readonly GroupBox na20Group;
        private readonly GroupBox nt10Group;
        private readonly Button startButton;
        private readonly ProgressBar progressBar;
        private readonly Label statusLabel;
        private readonly TextBox logTextBox;
        private string runtimeToolsDir;

        public MainForm()
        {
            Text = "NA20 -> NT10 Tail \u914D\u7F6E\u5DE5\u5177";
            Font = new Font("Segoe UI", 9F, FontStyle.Regular, GraphicsUnit.Point);
            StartPosition = FormStartPosition.CenterScreen;
            ClientSize = new Size(850, 700);
            MinimumSize = new Size(780, 680);
            BackColor = Color.FromArgb(245, 247, 250);

            var header = new Panel
            {
                Dock = DockStyle.Top,
                Height = 72,
                BackColor = Color.FromArgb(30, 75, 135)
            };
            Controls.Add(header);

            var title = new Label
            {
                AutoSize = true,
                Location = new Point(24, 14),
                Font = new Font("Microsoft YaHei UI", 16F, FontStyle.Bold),
                ForeColor = Color.White,
                Text = "NA20 -> NT10 Tail \u914D\u7F6E\u5DE5\u5177"
            };
            header.Controls.Add(title);

            var subtitle = new Label
            {
                AutoSize = true,
                Location = new Point(26, 46),
                Font = new Font("Microsoft YaHei UI", 9F),
                ForeColor = Color.FromArgb(220, 232, 247),
                Text = "\u6240\u6709\u53C2\u6570\u5747\u53EF\u4FEE\u6539\uFF0CSSID \u548C\u5BC6\u7801\u81EA\u52A8\u4ECE NA20 \u8BFB\u53D6"
            };
            header.Controls.Add(subtitle);

            na20Group = new GroupBox
            {
                Location = new Point(20, 82),
                Size = new Size(810, 100),
                Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
                Font = new Font("Microsoft YaHei UI", 9F, FontStyle.Bold),
                Text = "NA20 \u8BFB\u53D6\u53C2\u6570"
            };
            Controls.Add(na20Group);
            na20VidTextBox = AddField(na20Group, "VID", new Point(18, 28), new Point(55, 24), new Size(120, 25), "0x0581");
            na20PidTextBox = AddField(na20Group, "PID", new Point(195, 28), new Point(232, 24), new Size(120, 25), "0x2582");
            getApMethodTextBox = AddField(na20Group, "\u8BFB\u53D6\u65B9\u6CD5", new Point(375, 28), new Point(445, 24), new Size(330, 25), "network.getApConfig");
            na20Group.Controls.Add(new Label
            {
                AutoSize = true,
                Location = new Point(18, 65),
                Font = new Font("Microsoft YaHei UI", 8.5F),
                ForeColor = Color.FromArgb(90, 98, 108),
                Text = "\u8C03\u7528\u65B9\u5F0F\uFF1Aaxtpctl.exe -c <\u8BFB\u53D6\u65B9\u6CD5> --vid <VID> --pid <PID>"
            });

            nt10Group = new GroupBox
            {
                Location = new Point(20, 190),
                Size = new Size(810, 145),
                Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
                Font = new Font("Microsoft YaHei UI", 9F, FontStyle.Bold),
                Text = "NT10 \u5199\u5165\u53C2\u6570"
            };
            Controls.Add(nt10Group);
            nt10VidTextBox = AddField(nt10Group, "VID", new Point(18, 28), new Point(55, 24), new Size(120, 25), "0x0627");
            nt10PidTextBox = AddField(nt10Group, "PID", new Point(195, 28), new Point(232, 24), new Size(120, 25), "0xA6A0");
            tailMethodTextBox = AddField(nt10Group, "\u5199\u5165\u65B9\u6CD5", new Point(375, 28), new Point(445, 24), new Size(330, 25), "settailwifiinfo");
            macTextBox = AddField(nt10Group, "MAC\uFF08\u53EF\u9009\uFF09", new Point(18, 70), new Point(105, 66), new Size(190, 25), "");
            macTextBox.MaxLength = 17;
            ipTextBox = AddField(nt10Group, "IP \u5730\u5740", new Point(320, 70), new Point(380, 66), new Size(170, 25), "192.168.11.10");
            pairTypeTextBox = AddField(nt10Group, "\u914D\u5BF9\u7C7B\u578B", new Point(580, 70), new Point(660, 66), new Size(115, 25), "5");
            nt10Group.Controls.Add(new Label
            {
                AutoSize = true,
                Location = new Point(18, 108),
                Font = new Font("Microsoft YaHei UI", 8.5F),
                ForeColor = Color.FromArgb(90, 98, 108),
                Text = "-a \u53C2\u6570\u987A\u5E8F\uFF1A<NA20 SSID>  <NA20 \u5BC6\u7801>  <NT10 MAC>  <IP \u5730\u5740>  <\u914D\u5BF9\u7C7B\u578B>\uFF1B\u7A7A MAC \u4F20\u5165 \" \""
            });

            var previewGroup = new GroupBox
            {
                Location = new Point(20, 343),
                Size = new Size(810, 105),
                Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
                Font = new Font("Microsoft YaHei UI", 9F, FontStyle.Bold),
                Text = "\u5B9E\u9645\u547D\u4EE4\u9884\u89C8"
            };
            Controls.Add(previewGroup);
            commandPreviewTextBox = new TextBox
            {
                Dock = DockStyle.Fill,
                Multiline = true,
                ReadOnly = true,
                WordWrap = false,
                ScrollBars = ScrollBars.Horizontal,
                BackColor = Color.White,
                Font = new Font("Consolas", 9F),
                BorderStyle = BorderStyle.FixedSingle
            };
            previewGroup.Padding = new Padding(10, 22, 10, 10);
            previewGroup.Controls.Add(commandPreviewTextBox);

            startButton = new Button
            {
                Location = new Point(610, 458),
                Size = new Size(220, 38),
                Anchor = AnchorStyles.Top | AnchorStyles.Right,
                BackColor = Color.FromArgb(30, 120, 210),
                FlatStyle = FlatStyle.Flat,
                ForeColor = Color.White,
                Font = new Font("Microsoft YaHei UI", 10F, FontStyle.Bold),
                Text = "\u5F00\u59CB\u914D\u7F6E",
                UseVisualStyleBackColor = false
            };
            startButton.FlatAppearance.BorderSize = 0;
            startButton.Click += StartButton_Click;
            Controls.Add(startButton);

            progressBar = new ProgressBar
            {
                Location = new Point(20, 505),
                Size = new Size(810, 8),
                Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
                Style = ProgressBarStyle.Blocks
            };
            Controls.Add(progressBar);

            statusLabel = new Label
            {
                AutoSize = true,
                Location = new Point(20, 522),
                ForeColor = Color.FromArgb(90, 98, 108),
                Text = "\u51C6\u5907\u5C31\u7EEA\uFF0C\u8BF7\u8FDE\u63A5 NA20 \u548C NT10 \u540E\u70B9\u51FB\u5F00\u59CB\u914D\u7F6E\u3002"
            };
            Controls.Add(statusLabel);

            var logGroup = new GroupBox
            {
                Location = new Point(20, 545),
                Size = new Size(810, 120),
                Anchor = AnchorStyles.Top | AnchorStyles.Bottom | AnchorStyles.Left | AnchorStyles.Right,
                Font = new Font("Microsoft YaHei UI", 9F, FontStyle.Bold),
                Text = "\u8FD0\u884C\u65E5\u5FD7"
            };
            Controls.Add(logGroup);

            logTextBox = new TextBox
            {
                Dock = DockStyle.Fill,
                Multiline = true,
                ReadOnly = true,
                ScrollBars = ScrollBars.Vertical,
                BackColor = Color.White,
                Font = new Font("Consolas", 9.5F),
                BorderStyle = BorderStyle.FixedSingle
            };
            logGroup.Padding = new Padding(10, 22, 10, 10);
            logGroup.Controls.Add(logTextBox);

            var footer = new Label
            {
                AutoSize = true,
                Location = new Point(20, 678),
                Anchor = AnchorStyles.Bottom | AnchorStyles.Left,
                ForeColor = Color.FromArgb(120, 126, 135),
                Text = "SSID \u548C WiFi \u5BC6\u7801\u7531 NA20 \u81EA\u52A8\u8BFB\u53D6\uFF0C\u754C\u9762\u4E0D\u663E\u793A\u5BC6\u7801\u3002"
            };
            Controls.Add(footer);

            foreach (TextBox box in new[] { na20VidTextBox, na20PidTextBox, getApMethodTextBox,
                nt10VidTextBox, nt10PidTextBox, tailMethodTextBox, macTextBox, ipTextBox, pairTypeTextBox })
                box.TextChanged += delegate { UpdateCommandPreview(); };
            UpdateCommandPreview();
        }

        private static TextBox AddField(Control parent, string labelText, Point labelLocation,
            Point textLocation, Size textSize, string defaultValue)
        {
            parent.Controls.Add(new Label
            {
                AutoSize = true,
                Location = labelLocation,
                Font = new Font("Microsoft YaHei UI", 9F, FontStyle.Bold),
                Text = labelText
            });
            var box = new TextBox
            {
                Location = textLocation,
                Size = textSize,
                Font = new Font("Consolas", 9.5F),
                Text = defaultValue
            };
            parent.Controls.Add(box);
            return box;
        }

        private void UpdateCommandPreview()
        {
            string mac = String.IsNullOrWhiteSpace(macTextBox.Text) ? "\" \"" : "\"" + macTextBox.Text.Trim() + "\"";
            commandPreviewTextBox.Text =
                "axtpctl.exe -c " + getApMethodTextBox.Text.Trim() + " --vid " + na20VidTextBox.Text.Trim() + " --pid " + na20PidTextBox.Text.Trim() + Environment.NewLine +
                "axdptool.exe -v " + nt10VidTextBox.Text.Trim() + " -p " + nt10PidTextBox.Text.Trim() + " -m " + tailMethodTextBox.Text.Trim() +
                " -a <NA20_SSID> <NA20_PASSWORD> " + mac + " " + ipTextBox.Text.Trim() + " " + pairTypeTextBox.Text.Trim();
        }

        private async void StartButton_Click(object sender, EventArgs e)
        {
            UiParameters parameters;
            string validationError;
            Control invalidControl;
            if (!TryReadParameters(out parameters, out validationError, out invalidControl))
            {
                MessageBox.Show(this, validationError, "\u53C2\u6570\u683C\u5F0F\u9519\u8BEF",
                    MessageBoxButtons.OK, MessageBoxIcon.Warning);
                invalidControl.Focus();
                return;
            }

            SetBusy(true);
            logTextBox.Clear();
            AppendLog("开始执行配置...");

            try
            {
                ConfigResult result = await Task.Run(() => ConfigureDevice(parameters));
                statusLabel.ForeColor = Color.FromArgb(25, 130, 70);
                statusLabel.Text = "配置成功。";
                AppendLog("成功：NT10 Tail 已完成配置。");
                if (!String.IsNullOrWhiteSpace(result.Nt10Mac))
                    AppendLog("工具返回的 NT10 MAC：" + result.Nt10Mac);

                MessageBox.Show(this,
                    "配置成功。\r\n\r\nSSID：" + result.Ssid +
                    (String.IsNullOrWhiteSpace(result.Nt10Mac) ? "" : "\r\nNT10 MAC：" + result.Nt10Mac),
                    "配置成功", MessageBoxButtons.OK, MessageBoxIcon.Information);
            }
            catch (Exception ex)
            {
                statusLabel.ForeColor = Color.FromArgb(190, 45, 45);
                statusLabel.Text = "配置失败。";
                AppendLog("错误：" + ex.Message);
                MessageBox.Show(this, ex.Message, "配置失败",
                    MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
            finally
            {
                SetBusy(false);
            }
        }

        private bool TryReadParameters(out UiParameters parameters, out string error, out Control invalidControl)
        {
            parameters = null;
            error = "";
            invalidControl = na20VidTextBox;

            TextBox[] hexBoxes = { na20VidTextBox, na20PidTextBox, nt10VidTextBox, nt10PidTextBox };
            string[] hexNames = { "NA20 VID", "NA20 PID", "NT10 VID", "NT10 PID" };
            for (int i = 0; i < hexBoxes.Length; i++)
            {
                if (!Regex.IsMatch(hexBoxes[i].Text.Trim(), "^0[xX][0-9A-Fa-f]{1,4}$"))
                {
                    error = hexNames[i] + " \u5FC5\u987B\u4E3A 0x \u5F00\u5934\u7684\u5341\u516D\u8FDB\u5236\u6570\uFF0C\u4F8B\u5982 0x2582\u3002";
                    invalidControl = hexBoxes[i];
                    return false;
                }
            }

            if (String.IsNullOrWhiteSpace(getApMethodTextBox.Text))
            {
                error = "NA20 \u8BFB\u53D6\u65B9\u6CD5\u4E0D\u80FD\u4E3A\u7A7A\u3002";
                invalidControl = getApMethodTextBox;
                return false;
            }
            if (String.IsNullOrWhiteSpace(tailMethodTextBox.Text))
            {
                error = "NT10 \u5199\u5165\u65B9\u6CD5\u4E0D\u80FD\u4E3A\u7A7A\u3002";
                invalidControl = tailMethodTextBox;
                return false;
            }

            string mac = macTextBox.Text.Trim();
            if (mac.Length > 0 && !Regex.IsMatch(mac, "^([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}$"))
            {
                error = "\u8BF7\u8F93\u5165\u683C\u5F0F\u6B63\u786E\u7684 MAC \u5730\u5740\uFF0C\u4F8B\u5982 70:68:71:C0:92:A1\uFF1B\u4E5F\u53EF\u4EE5\u7559\u7A7A\u3002";
                invalidControl = macTextBox;
                return false;
            }

            IPAddress parsedIp;
            if (!IPAddress.TryParse(ipTextBox.Text.Trim(), out parsedIp) || parsedIp.AddressFamily != AddressFamily.InterNetwork)
            {
                error = "\u8BF7\u8F93\u5165\u6709\u6548\u7684 IPv4 \u5730\u5740\uFF0C\u4F8B\u5982 192.168.11.10\u3002";
                invalidControl = ipTextBox;
                return false;
            }

            int pairType;
            if (!Int32.TryParse(pairTypeTextBox.Text.Trim(), out pairType) || pairType < 0 || pairType > 255)
            {
                error = "\u914D\u5BF9\u7C7B\u578B\u5FC5\u987B\u662F 0 \u5230 255 \u4E4B\u95F4\u7684\u6574\u6570\u3002";
                invalidControl = pairTypeTextBox;
                return false;
            }

            parameters = new UiParameters
            {
                Na20Vid = na20VidTextBox.Text.Trim(),
                Na20Pid = na20PidTextBox.Text.Trim(),
                GetApMethod = getApMethodTextBox.Text.Trim(),
                Nt10Vid = nt10VidTextBox.Text.Trim(),
                Nt10Pid = nt10PidTextBox.Text.Trim(),
                TailMethod = tailMethodTextBox.Text.Trim(),
                MacAddress = mac,
                IpAddress = ipTextBox.Text.Trim(),
                PairType = pairType
            };
            return true;
        }

        private ConfigResult ConfigureDevice(UiParameters parameters)
        {
            string toolsDir = EnsureEmbeddedTools();
            string axtpctl = Path.Combine(toolsDir, "axtpctl.exe");
            string axdptool = Path.Combine(toolsDir, "axdptool.exe");
            string axdpDll = Path.Combine(toolsDir, "axdp.dll");

            RequireFile(axtpctl);
            RequireFile(axdptool);
            RequireFile(axdpDll);

            AppendLogSafe("正在读取 NA20 AP 配置...");
            ToolResult apRun = RunTool(axtpctl, new[]
            {
                "-c", parameters.GetApMethod,
                "--vid", parameters.Na20Vid, "--pid", parameters.Na20Pid,
                "--output", "json", "--no-log"
            }, 15000, "axtpctl");

            Dictionary<string, object> ap = ParseJson(apRun.StdOut, "axtpctl");
            string ssid = GetString(ap, "d", "result", "ssid");
            string password = GetString(ap, "d", "result", "credential", "value");
            if (String.IsNullOrWhiteSpace(ssid))
                throw new InvalidOperationException("NA20 AP response does not contain ssid.");
            if (String.IsNullOrWhiteSpace(password))
                throw new InvalidOperationException("NA20 AP response does not contain credential.value.");

            AppendLogSafe("已读取 SSID：" + ssid);
            AppendLogSafe("已读取 WiFi 密码（界面不显示）。");
            AppendLogSafe("正在将信息写入 NT10 Tail...");

            string macArgument = String.IsNullOrWhiteSpace(parameters.MacAddress) ? " " : parameters.MacAddress;
            ToolResult tailRun = RunTool(axdptool, new[]
            {
                "-v", parameters.Nt10Vid, "-p", parameters.Nt10Pid,
                "-m", parameters.TailMethod, "-a",
                ssid, password, macArgument, parameters.IpAddress, parameters.PairType.ToString()
            }, 20000, "axdptool");

            Dictionary<string, object> tail = ParseJson(tailRun.StdOut, "axdptool");
            int statusCode = GetInt(tail, "d", "status", "code");
            if (statusCode != 100)
                throw new InvalidOperationException("axdptool returned status code " + statusCode + ".");

            string returnedMac = GetStringOrEmpty(tail, "d", "result", "macAddr");
            return new ConfigResult { Ssid = ssid, Nt10Mac = returnedMac };
        }

        private string EnsureEmbeddedTools()
        {
            if (!String.IsNullOrWhiteSpace(runtimeToolsDir) && Directory.Exists(runtimeToolsDir))
                return runtimeToolsDir;

            string root = Path.Combine(Path.GetTempPath(), "NearCastTailTool", Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            try
            {
                ExtractResource("axtpctl.exe", Path.Combine(root, "axtpctl.exe"));
                ExtractResource("axdptool.exe", Path.Combine(root, "axdptool.exe"));
                ExtractResource("axdp.dll", Path.Combine(root, "axdp.dll"));
                runtimeToolsDir = root;
                return root;
            }
            catch
            {
                try { Directory.Delete(root, true); } catch { }
                throw;
            }
        }

        private static void ExtractResource(string resourceName, string destination)
        {
            Assembly assembly = Assembly.GetExecutingAssembly();
            using (Stream input = assembly.GetManifestResourceStream(resourceName))
            {
                if (input == null)
                    throw new InvalidOperationException("Embedded resource is missing: " + resourceName);
                using (var output = new FileStream(destination, FileMode.Create, FileAccess.Write, FileShare.None))
                    input.CopyTo(output);
            }
        }

        protected override void OnFormClosed(FormClosedEventArgs e)
        {
            base.OnFormClosed(e);
            if (!String.IsNullOrWhiteSpace(runtimeToolsDir))
            {
                try { Directory.Delete(runtimeToolsDir, true); } catch { }
            }
        }

        private static void RequireFile(string path)
        {
            if (!File.Exists(path))
                throw new FileNotFoundException("Required tool file not found: " + path);
        }

        private static ToolResult RunTool(string fileName, string[] args, int timeoutMs, string displayName)
        {
            var psi = new ProcessStartInfo
            {
                FileName = fileName,
                Arguments = BuildArgumentLine(args),
                WorkingDirectory = Path.GetDirectoryName(fileName),
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true,
                WindowStyle = ProcessWindowStyle.Hidden
            };

            using (var process = new Process { StartInfo = psi })
            {
                if (!process.Start())
                    throw new InvalidOperationException("Unable to start " + displayName + ".");

                Task<string> stdoutTask = process.StandardOutput.ReadToEndAsync();
                Task<string> stderrTask = process.StandardError.ReadToEndAsync();
                if (!process.WaitForExit(timeoutMs))
                {
                    try { process.Kill(); } catch { }
                    throw new TimeoutException(displayName + " timed out after " + timeoutMs + " ms.");
                }
                Task.WaitAll(stdoutTask, stderrTask);

                string stdout = stdoutTask.Result.Trim();
                string stderr = stderrTask.Result.Trim();
                if (process.ExitCode != 0)
                {
                    string detail = String.IsNullOrWhiteSpace(stderr) ? "No diagnostic output." : stderr;
                    throw new InvalidOperationException(displayName + " failed (exit code " + process.ExitCode + "). " + detail);
                }
                return new ToolResult { StdOut = stdout, StdErr = stderr, ExitCode = process.ExitCode };
            }
        }

        private static string BuildArgumentLine(IEnumerable<string> args)
        {
            var parts = new List<string>();
            foreach (string arg in args)
                parts.Add(QuoteArgument(arg ?? ""));
            return String.Join(" ", parts.ToArray());
        }

        // Windows command-line quoting compatible with CommandLineToArgvW.
        private static string QuoteArgument(string value)
        {
            var result = new StringBuilder();
            result.Append('"');
            int backslashes = 0;
            foreach (char c in value)
            {
                if (c == '\\')
                {
                    backslashes++;
                    continue;
                }
                if (c == '"')
                {
                    result.Append('\\', backslashes * 2 + 1);
                    result.Append('"');
                    backslashes = 0;
                    continue;
                }
                result.Append('\\', backslashes);
                backslashes = 0;
                result.Append(c);
            }
            result.Append('\\', backslashes * 2);
            result.Append('"');
            return result.ToString();
        }

        private static Dictionary<string, object> ParseJson(string text, string source)
        {
            if (String.IsNullOrWhiteSpace(text))
                throw new InvalidOperationException(source + " returned no output.");

            int first = text.IndexOf('{');
            int last = text.LastIndexOf('}');
            if (first < 0 || last <= first)
                throw new InvalidOperationException(source + " returned invalid JSON.");

            try
            {
                var serializer = new JavaScriptSerializer();
                var parsed = serializer.DeserializeObject(text.Substring(first, last - first + 1)) as Dictionary<string, object>;
                if (parsed == null)
                    throw new InvalidOperationException(source + " returned an unexpected JSON value.");
                return parsed;
            }
            catch (InvalidOperationException) { throw; }
            catch (Exception ex)
            {
                throw new InvalidOperationException("Unable to parse " + source + " JSON: " + ex.Message, ex);
            }
        }

        private static object GetPath(Dictionary<string, object> root, params string[] path)
        {
            object current = root;
            foreach (string key in path)
            {
                var dictionary = current as Dictionary<string, object>;
                if (dictionary == null || !dictionary.TryGetValue(key, out current))
                    throw new InvalidOperationException("Response is missing field: " + String.Join(".", path));
            }
            return current;
        }

        private static string GetString(Dictionary<string, object> root, params string[] path)
        {
            object value = GetPath(root, path);
            return value == null ? "" : Convert.ToString(value);
        }

        private static string GetStringOrEmpty(Dictionary<string, object> root, params string[] path)
        {
            try { return GetString(root, path); }
            catch { return ""; }
        }

        private static int GetInt(Dictionary<string, object> root, params string[] path)
        {
            return Convert.ToInt32(GetPath(root, path));
        }

        private void SetBusy(bool busy)
        {
            startButton.Enabled = !busy;
            na20Group.Enabled = !busy;
            nt10Group.Enabled = !busy;
            progressBar.Style = busy ? ProgressBarStyle.Marquee : ProgressBarStyle.Blocks;
            progressBar.MarqueeAnimationSpeed = busy ? 25 : 0;
            if (busy)
            {
                statusLabel.ForeColor = Color.FromArgb(30, 90, 160);
                statusLabel.Text = "正在执行，请稍候...";
            }
        }

        private void AppendLog(string message)
        {
            logTextBox.AppendText("[" + DateTime.Now.ToString("HH:mm:ss") + "] " + message + Environment.NewLine);
        }

        private void AppendLogSafe(string message)
        {
            if (IsDisposed) return;
            BeginInvoke(new Action<string>(AppendLog), message);
        }

        private sealed class UiParameters
        {
            public string Na20Vid { get; set; }
            public string Na20Pid { get; set; }
            public string GetApMethod { get; set; }
            public string Nt10Vid { get; set; }
            public string Nt10Pid { get; set; }
            public string TailMethod { get; set; }
            public string MacAddress { get; set; }
            public string IpAddress { get; set; }
            public int PairType { get; set; }
        }

        private sealed class ToolResult
        {
            public string StdOut { get; set; }
            public string StdErr { get; set; }
            public int ExitCode { get; set; }
        }

        private sealed class ConfigResult
        {
            public string Ssid { get; set; }
            public string Nt10Mac { get; set; }
        }
    }
}
