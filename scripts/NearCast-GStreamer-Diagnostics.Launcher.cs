using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Text;
using System.Windows.Forms;

[assembly: AssemblyTitle("NearHub Cast GStreamer Diagnostics")]
[assembly: AssemblyProduct("NearHub Cast GStreamer Diagnostics")]
[assembly: AssemblyCompany("Mostorm Labs")]
[assembly: AssemblyVersion("1.0.0.0")]
[assembly: AssemblyFileVersion("1.0.0.0")]

namespace NearCast.Tools
{
    internal static class Program
    {
        private const string DiagnosticScriptResource = "NearCast.GStreamerDiagnostics.ps1";
        private const string CheckScriptResource = "NearCast.CheckGStreamer.ps1";

        [STAThread]
        private static int Main(string[] args)
        {
            string baseDirectory = AppDomain.CurrentDomain.BaseDirectory;
            string powershellPath = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.System),
                @"WindowsPowerShell\v1.0\powershell.exe");
            if (!File.Exists(powershellPath))
            {
                powershellPath = "powershell.exe";
            }

            string temporaryDirectory = Path.Combine(
                Path.GetTempPath(),
                "nearcast-gst-diagnostics-" + Guid.NewGuid().ToString("N"));
            try
            {
                Directory.CreateDirectory(temporaryDirectory);
                string scriptPath = Path.Combine(temporaryDirectory, "NearCast-GStreamer-Diagnostics.ps1");
                string checkScriptPath = Path.Combine(temporaryDirectory, "Check-NearCastGStreamer.ps1");
                ExtractResource(DiagnosticScriptResource, scriptPath);
                ExtractResource(CheckScriptResource, checkScriptPath);

                List<string> arguments = new List<string>
                {
                    "-NoProfile",
                    "-ExecutionPolicy",
                    "Bypass",
                    "-STA",
                    "-File",
                    scriptPath
                };
                string installDirectory = FindInstallDirectory(baseDirectory);
                if (!ContainsInstallDirectoryArgument(args) && !string.IsNullOrEmpty(installDirectory))
                {
                    arguments.Add("-InstallDir");
                    arguments.Add(installDirectory);
                }
                if (args != null)
                {
                    arguments.AddRange(args);
                }

                ProcessStartInfo startInfo = new ProcessStartInfo
                {
                    FileName = powershellPath,
                    Arguments = JoinArguments(arguments),
                    WorkingDirectory = baseDirectory,
                    UseShellExecute = false,
                    CreateNoWindow = true,
                    WindowStyle = ProcessWindowStyle.Hidden
                };

                using (Process process = Process.Start(startInfo))
                {
                    process.WaitForExit();
                    return process.ExitCode;
                }
            }
            catch (Exception exception)
            {
                MessageBox.Show(
                    exception.Message,
                    "NearHub Cast GStreamer Diagnostics",
                    MessageBoxButtons.OK,
                    MessageBoxIcon.Error);
                return 1;
            }
            finally
            {
                try
                {
                    if (Directory.Exists(temporaryDirectory))
                    {
                        Directory.Delete(temporaryDirectory, true);
                    }
                }
                catch
                {
                    // The temporary directory is only a cleanup concern.
                }
            }
        }

        private static void ExtractResource(string resourceName, string destinationPath)
        {
            Assembly assembly = Assembly.GetExecutingAssembly();
            using (Stream input = assembly.GetManifestResourceStream(resourceName))
            {
                if (input == null)
                {
                    throw new InvalidOperationException("Embedded diagnostic resource is missing: " + resourceName);
                }
                using (FileStream output = File.Create(destinationPath))
                {
                    input.CopyTo(output);
                }
            }
        }

        private static bool ContainsInstallDirectoryArgument(string[] args)
        {
            if (args == null)
            {
                return false;
            }
            foreach (string argument in args)
            {
                if (string.Equals(argument, "-InstallDir", StringComparison.OrdinalIgnoreCase) ||
                    argument.StartsWith("-InstallDir:", StringComparison.OrdinalIgnoreCase))
                {
                    return true;
                }
            }
            return false;
        }

        private static string FindInstallDirectory(string baseDirectory)
        {
            string cursor = baseDirectory;
            for (int level = 0; level < 4 && !string.IsNullOrEmpty(cursor); level++)
            {
                if (LooksLikeNearCastInstall(cursor))
                {
                    return cursor.TrimEnd('\\', '/');
                }
                string parent = Path.GetDirectoryName(cursor);
                if (string.Equals(parent, cursor, StringComparison.OrdinalIgnoreCase))
                {
                    break;
                }
                cursor = parent;
            }
            return null;
        }

        private static bool LooksLikeNearCastInstall(string directory)
        {
            return File.Exists(Path.Combine(directory, "nearcast.exe")) ||
                File.Exists(Path.Combine(directory, @"runtime\gstreamer\bin\gst-inspect-1.0.exe"));
        }

        private static string JoinArguments(IEnumerable<string> arguments)
        {
            StringBuilder builder = new StringBuilder();
            foreach (string argument in arguments)
            {
                if (builder.Length > 0)
                {
                    builder.Append(' ');
                }
                builder.Append(QuoteArgument(argument));
            }
            return builder.ToString();
        }

        private static string QuoteArgument(string value)
        {
            if (value == null)
            {
                return "\"\"";
            }

            StringBuilder builder = new StringBuilder();
            builder.Append('"');
            int backslashes = 0;
            foreach (char character in value)
            {
                if (character == '\\')
                {
                    backslashes++;
                    continue;
                }
                if (character == '"')
                {
                    builder.Append(new string('\\', backslashes * 2 + 1));
                    builder.Append('"');
                    backslashes = 0;
                    continue;
                }
                if (backslashes > 0)
                {
                    builder.Append(new string('\\', backslashes));
                    backslashes = 0;
                }
                builder.Append(character);
            }
            if (backslashes > 0)
            {
                builder.Append(new string('\\', backslashes * 2));
            }
            builder.Append('"');
            return builder.ToString();
        }
    }
}
