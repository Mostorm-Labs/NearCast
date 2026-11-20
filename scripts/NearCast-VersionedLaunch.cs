using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;

namespace NearCast.Tools
{
    public sealed class LaunchBundle
    {
        public string Root;
        public string Version;
        public bool Declared;
        public bool ReceiverOwnsSettings;
        public bool ReceiverOwnsControlEndpoint;
    }

    // Selects files, not receiver policy. Never probes an old EXE with a new switch.
    public static class VersionedLaunch
    {
        public static string NormalizeVersion(string version)
        {
            string value = (version ?? String.Empty).Trim();
            if (value.StartsWith("v", StringComparison.OrdinalIgnoreCase)) value = value.Substring(1);
            if (!Regex.IsMatch(value, @"^\d+\.\d+\.\d+(?:\.\d+)?(?:[-+][A-Za-z0-9.-]+)?$"))
                throw new InvalidOperationException("无法确定接收端版本；请使用带 VERSION.txt 的完整软件包。");
            return value;
        }
        private static Dictionary<string, object> Json(string path)
        {
            return new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(path, Encoding.UTF8));
        }
        private static string Hash(string path)
        {
            using (SHA256 hash = SHA256.Create()) using (Stream stream = File.OpenRead(path))
                return BitConverter.ToString(hash.ComputeHash(stream)).Replace("-", "").ToLowerInvariant();
        }
        public static string InstalledVersionFromReceipt(string root, string executable)
        {
            string path = Path.Combine(root, "nearcast-launch-package.json");
            if (!File.Exists(path)) return null;
            Dictionary<string, object> receipt = Json(path);
            object schema, version, expected;
            if (!receipt.TryGetValue("schemaVersion", out schema) || Convert.ToInt32(schema) != 1 ||
                !receipt.TryGetValue("packageVersion", out version) ||
                !receipt.TryGetValue("executableSha256", out expected) ||
                !String.Equals(Hash(executable), Convert.ToString(expected), StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("安装包版本信息与接收端 EXE 不匹配，请重新安装配套版本。 ");
            NormalizeVersion(Convert.ToString(version));
            return Convert.ToString(version);
        }
        public static void ValidateReceipt(string root, string version, string executable)
        {
            Dictionary<string, object> receipt = Json(Path.Combine(root, "nearcast-launch-package.json"));
            if (Convert.ToInt32(receipt["schemaVersion"]) != 1 || NormalizeVersion(Convert.ToString(receipt["packageVersion"])) != NormalizeVersion(version))
                throw new InvalidOperationException("启动工具与接收端版本不一致，未启动。");
            Dictionary<string, object> files = receipt["files"] as Dictionary<string, object>;
            foreach (string required in new [] { "Run-NearCast.bat", "Run-NearCast.ps1", "Run-nearcast-Diagnostics.ps1", "nearcast-launch-contract.json", "STARTUP_CONTRACT.md" }) {
                bool optionalReference = required == "nearcast-launch-contract.json" || required == "STARTUP_CONTRACT.md";
                if (files == null || !files.ContainsKey(required)) throw new InvalidOperationException("启动包声明不完整：" + required);
                if (optionalReference && !File.Exists(Path.Combine(root, required))) continue;
                if (!File.Exists(Path.Combine(root, required)) || Hash(Path.Combine(root, required)) != Convert.ToString(files[required]).ToLowerInvariant())
                    throw new InvalidOperationException("配套启动文件缺失或校验失败：" + required);
            }
            object expected;
            if (executable != null && receipt.TryGetValue("executableSha256", out expected) && Hash(executable) != Convert.ToString(expected).ToLowerInvariant())
                throw new InvalidOperationException("接收端 EXE 与启动包不匹配，未启动。");
        }
        public static LaunchBundle Resolve(string installRoot, string version, string executable, string cacheRoot, Func<string, string, string> fetchVerifiedZip)
        {
            version = NormalizeVersion(version);
            if (File.Exists(Path.Combine(installRoot, "nearcast-launch-package.json"))) {
                ValidateReceipt(installRoot, version, executable);
                return DescribeBundle(installRoot, version, true);
            }
            string versionRoot = Path.Combine(cacheRoot, version);
            if (Directory.Exists(versionRoot)) {
                List<string> cached = new List<string>();
                foreach (string candidate in Directory.GetDirectories(versionRoot))
                    if (File.Exists(Path.Combine(candidate, ".verified-bundle.json"))) cached.Add(candidate);
                if (cached.Count == 1) {
                    Dictionary<string, object> saved = Json(Path.Combine(cached[0], ".verified-bundle.json"));
                    if (NormalizeVersion(Convert.ToString(saved["version"])) != version || Path.GetFileName(cached[0]) != Convert.ToString(saved["zipSha256"]))
                        throw new InvalidOperationException("版本缓存身份不一致。");
                    ValidateCachedFiles(cached[0], saved);
                    string root = FindRunner(cached[0]); bool declared = File.Exists(Path.Combine(root, "nearcast-launch-contract.json"));
                    if (declared) ValidateReceipt(root, version, null);
                    return DescribeBundle(root, version, declared);
                }
                if (cached.Count > 1) throw new InvalidOperationException("同一版本存在不同脚本包，请先确认目标包。");
            }
            // Downloader validates the exact version's ZIP against its matching SHA256 asset.
            string downloads = Path.Combine(cacheRoot, version, "downloads"); Directory.CreateDirectory(downloads);
            string zip = fetchVerifiedZip(version, downloads);
            string digest = Hash(zip);
            string destination = Path.Combine(cacheRoot, version, digest);
            string marker = Path.Combine(destination, ".verified-bundle.json");
            if (File.Exists(marker)) {
                Dictionary<string, object> saved = Json(marker);
                if (NormalizeVersion(Convert.ToString(saved["version"])) != version || Convert.ToString(saved["zipSha256"]) != digest)
                    throw new InvalidOperationException("版本工具缓存标识不一致。");
                string cachedRoot = FindRunner(destination);
                ValidateCachedFiles(destination, saved);
                bool declared = File.Exists(Path.Combine(cachedRoot, "nearcast-launch-contract.json"));
                if (declared) ValidateReceipt(cachedRoot, version, null);
                return DescribeBundle(cachedRoot, version, declared);
            }
            string staging = destination + ".stage-" + Guid.NewGuid().ToString("N");
            Directory.CreateDirectory(staging);
            try {
                string prefix = Path.GetFullPath(staging) + Path.DirectorySeparatorChar;
                using (ZipArchive archive = ZipFile.OpenRead(zip)) foreach (ZipArchiveEntry entry in archive.Entries) {
                    string path = Path.GetFullPath(Path.Combine(staging, entry.FullName.Replace('/', Path.DirectorySeparatorChar)));
                    if (!path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)) throw new InvalidOperationException("script-tools ZIP 路径越界。");
                    if (entry.FullName.EndsWith("/")) { Directory.CreateDirectory(path); continue; }
                    Directory.CreateDirectory(Path.GetDirectoryName(path));
                    using (Stream source = entry.Open()) using (Stream target = new FileStream(path, FileMode.CreateNew)) source.CopyTo(target);
                }
                string root = FindRunner(staging);
                bool declared = File.Exists(Path.Combine(root, "nearcast-launch-contract.json"));
                if (declared) ValidateReceipt(root, version, null);
                Dictionary<string, string> hashes = new Dictionary<string, string>();
                foreach (string path in Directory.GetFiles(staging, "*", SearchOption.AllDirectories)) {
                    if (Array.IndexOf(new [] { ".bat", ".ps1", ".psm1", ".json" }, Path.GetExtension(path).ToLowerInvariant()) >= 0)
                        hashes.Add(path.Substring(staging.Length + 1), Hash(path));
                }
                File.WriteAllText(Path.Combine(staging, ".verified-bundle.json"), new JavaScriptSerializer().Serialize(new { version = version, zipSha256 = digest, files = hashes }), new UTF8Encoding(false));
                Directory.Move(staging, destination);
                return DescribeBundle(Path.Combine(destination, root.Substring(staging.Length).TrimStart('\\', '/')), version, declared);
            } finally {
                // Only our fresh, fixed-suffix staging directory can be removed here.
                if (Directory.Exists(staging) && Path.GetFullPath(staging).StartsWith(Path.GetFullPath(cacheRoot) + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase)) Directory.Delete(staging, true);
            }
        }
        private static LaunchBundle DescribeBundle(string root, string version, bool declared)
        {
            var receipt = declared ? Json(Path.Combine(root, "nearcast-launch-package.json")) : null;
            object owner;
            bool managed = receipt != null && receipt.TryGetValue("settingsOwner", out owner) &&
                String.Equals(Convert.ToString(owner), "receiver", StringComparison.Ordinal);
            object endpointOwner;
            bool managedEndpoint = managed && receipt.TryGetValue("controlEndpointOwner", out endpointOwner) &&
                Convert.ToString(endpointOwner) == "receiver";
            return new LaunchBundle { Root = root, Version = version, Declared = declared,
                ReceiverOwnsSettings = managed, ReceiverOwnsControlEndpoint = managedEndpoint };
        }
        private static void ValidateCachedFiles(string directory, Dictionary<string, object> marker)
        {
            Dictionary<string, object> files = marker["files"] as Dictionary<string, object>;
            if (files == null || files.Count == 0) throw new InvalidOperationException("启动缓存缺少校验信息。");
            foreach (KeyValuePair<string, object> item in files) {
                string path = Path.GetFullPath(Path.Combine(directory, item.Key));
                if (Array.IndexOf(new [] { ".bat", ".ps1", ".psm1", ".json" }, Path.GetExtension(path).ToLowerInvariant()) < 0) throw new InvalidOperationException("Unexpected cache file type.");
                if (!path.StartsWith(Path.GetFullPath(directory) + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase) || !File.Exists(path) || Hash(path) != Convert.ToString(item.Value))
                    throw new InvalidOperationException("已缓存的启动工具发生变化，未启动。");
            }
        }
        private static string FindRunner(string root)
        {
            string[] runners = Directory.GetFiles(root, "Run-NearCast.bat", SearchOption.AllDirectories);
            if (runners.Length != 1) throw new InvalidOperationException("配套工具必须恰好包含一个 Run-NearCast.bat。");
            return Path.GetDirectoryName(runners[0]);
        }
        public static string[] AdaptHistorical(string[] requested, out string warning)
        {
            List<string> accepted = new List<string>(), ignored = new List<string>();
            for (int i = 0; i < requested.Length; i++) {
                string key = requested[i];
                if (key == "--airplay-password" || key == "--log") accepted.Add(key);
                else if (key == "--airplay-name" || key == "--control-bind" || key == "--control-port") {
                    if (++i >= requested.Length) throw new ArgumentException("Missing value: " + key);
                    accepted.Add(key); accepted.Add(requested[i]);
                } else if (key == "--control-lan") { accepted.Add("--control-bind"); accepted.Add("0.0.0.0"); }
                else {
                    ignored.Add(key.Split('=')[0]);
                    if (key.IndexOf('=') < 0 && i + 1 < requested.Length && !requested[i + 1].StartsWith("-")) i++;
                }
            }
            warning = "Historical tools: activation/defaults are unverified. Not applied: " + String.Join(", ", ignored.ToArray()) + ".";
            return accepted.ToArray();
        }
        public static bool SelfTest()
        {
            string warning; string[] adapted = AdaptHistorical(new [] { "--profile", "unified", "--capacity", "4", "--airplay-password", "--airplay-name", "会议 & Room", "--control-lan" }, out warning);
            if (Array.IndexOf(adapted, "--capacity") >= 0 || Array.IndexOf(adapted, "会议 & Room") < 0 || Array.IndexOf(adapted, "--airplay-password") < 0 || !warning.Contains("--capacity")) return false;
            if (NormalizeVersion("v0.1.147") != "0.1.147" || NormalizeVersion("v1.0.11.234") != "1.0.11.234") return false;
            string temp = Path.Combine(Path.GetTempPath(), "nearcast-bundle-test-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(temp);
            try {
                string package = Path.Combine(temp, "package"); Directory.CreateDirectory(package);
                Dictionary<string, string> files = new Dictionary<string, string>();
                foreach (string name in new [] { "Run-NearCast.bat", "Run-NearCast.ps1", "Run-nearcast-Diagnostics.ps1", "nearcast-launch-contract.json", "STARTUP_CONTRACT.md" }) {
                    File.WriteAllText(Path.Combine(package, name), "fixture"); files.Add(name, Hash(Path.Combine(package, name)));
                }
                File.WriteAllText(Path.Combine(package, "nearcast-launch-package.json"), new JavaScriptSerializer().Serialize(new { schemaVersion = 1, packageVersion = "v0.1.147", files = files }));
                ValidateReceipt(package, "0.1.147", null);
                File.Delete(Path.Combine(package, "nearcast-launch-contract.json"));
                File.Delete(Path.Combine(package, "STARTUP_CONTRACT.md"));
                ValidateReceipt(package, "0.1.147", null);
                File.WriteAllText(Path.Combine(package, "nearcast-launch-contract.json"), "fixture");
                File.WriteAllText(Path.Combine(package, "STARTUP_CONTRACT.md"), "fixture");
                bool mismatch = false;
                try { ValidateReceipt(package, "0.1.149", null); } catch (InvalidOperationException) { mismatch = true; }
                if (!mismatch) return false;
                string zip = Path.Combine(temp, "tools.zip"); ZipFile.CreateFromDirectory(package, zip);
                string install = Path.Combine(temp, "installed"); Directory.CreateDirectory(install);
                int fetches = 0;
                Func<string, string, string> fetch = delegate(string v, string d) { if (v != "0.1.147") throw new Exception("Wrong requested version"); fetches++; return zip; };
                string cache = Path.Combine(temp, "cache");
                LaunchBundle resolved = Resolve(install, "0.1.147", null, cache, fetch);
                LaunchBundle offline = Resolve(install, "0.1.147", null, cache, delegate(string v, string d) { throw new Exception("Offline cache performed a download"); });
                if (!resolved.Declared || offline.Root != resolved.Root || fetches != 1) return false;
                File.AppendAllText(Path.Combine(resolved.Root, "Run-NearCast.ps1"), "tampered");
                bool changed = false;
                try { Resolve(install, "0.1.147", null, cache, fetch); } catch (InvalidOperationException) { changed = true; }
                if (!changed) return false;
                string unsafeZip = Path.Combine(temp, "unsafe.zip");
                using (ZipArchive archive = ZipFile.Open(unsafeZip, ZipArchiveMode.Create)) using (StreamWriter writer = new StreamWriter(archive.CreateEntry("../outside").Open())) writer.Write("bad");
                bool traversal = false;
                try { Resolve(install, "0.1.149", null, Path.Combine(temp, "other-cache"), delegate(string v, string d) { return unsafeZip; }); } catch (InvalidOperationException) { traversal = true; }
                return traversal && !File.Exists(Path.Combine(temp, "outside"));
            } finally { if (Directory.Exists(temp)) Directory.Delete(temp, true); }
        }
    }
}
