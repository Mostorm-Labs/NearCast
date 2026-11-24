[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$bootstrap = Join-Path $repo '.github/actions/prepare-nearcast-signing-tools/tools.ps1'
$temp = (Resolve-Path -LiteralPath ([IO.Path]::GetTempPath())).Path.TrimEnd('\')
$root = (New-Item -ItemType Directory -Path (Join-Path $temp ('nearcast-signing-test-' + [guid]::NewGuid()))).FullName
try {
    $env:ProgramW6432 = Join-Path $root 'Program Files'
    $env:ProgramFiles = $env:ProgramW6432
    $env:USERPROFILE = Join-Path $root 'Runner'
    $env:LOCALAPPDATA = Join-Path $env:USERPROFILE 'AppData/Local'
    $env:DOTNET_ROOT = Join-Path $root 'PowerShellRuntime'
    $env:DOTNET_ROOT_X64 = $env:DOTNET_ROOT
    $env:PATH = $env:DOTNET_ROOT
    $env:NEARCAST_TEST_PACKAGE_COMMANDS = Join-Path $root 'package-commands.log'
    $env:NEARCAST_TEST_EXTENSIONS = Join-Path $root 'extensions.txt'

    $source = Join-Path $root 'FakeSigningTools.cs'
    $tool = Join-Path $root 'SigningTools.exe'
    @'
using System;
using System.IO;

public static class FakeSigningTools
{
    public static int Main(string[] args)
    {
        string exe = typeof(FakeSigningTools).Assembly.Location;
        string root = Path.GetDirectoryName(exe);
        bool dotnet = Path.GetFileName(exe) == "dotnet.exe";
        string extensions = Environment.GetEnvironmentVariable("NEARCAST_TEST_EXTENSIONS");
        string log = Environment.GetEnvironmentVariable("NEARCAST_TEST_PACKAGE_COMMANDS");
        if (dotnet && args[0] == "--info")
        {
            Console.WriteLine("  Architecture: " + (File.Exists(Path.Combine(root, "x86")) ? "x86" : "x64"));
            if (!File.Exists(Path.Combine(root, "runtime-only"))) Console.WriteLine("  8.0.428 [" + root + "\\sdk]");
            Console.WriteLine("  Microsoft.NETCore.App 8.0.28 [" + root + "\\shared]");
            return 0;
        }
        if (!dotnet && args[0] == "--version")
        {
            Console.WriteLine(File.Exists(Path.Combine(root, "other-version")) ? "4.0.6+test" : "4.0.5+test");
            return 0;
        }
        if (!dotnet && args[0] == "extension" && args[1] == "list")
        {
            if (!File.Exists(extensions)) return 2;
            Console.Write(File.ReadAllText(extensions));
            return 0;
        }
        File.AppendAllText(log, String.Join(" ", args) + Environment.NewLine);
        if (Environment.GetEnvironmentVariable("NEARCAST_TEST_ALLOW_INSTALL") != "1") return 1;
        if (dotnet && args[0] == "tool" && args[1] == "install" && args[2] == "--tool-path")
        {
            Directory.CreateDirectory(args[3]);
            File.Copy(exe, Path.Combine(args[3], "wix.exe"));
            return 0;
        }
        if (!dotnet && args[0] == "extension" && args[1] == "add" && args[2] == "-g")
        {
            File.AppendAllText(extensions, args[3].Replace('/', ' ') + Environment.NewLine);
            return 0;
        }
        return 1;
    }
}
'@ | Set-Content -LiteralPath $source -Encoding UTF8
    $compiler = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    & $compiler /nologo /nowarn:1668 /target:exe "/out:$tool" $source
    if ($LASTEXITCODE -ne 0) { throw 'The signing tool fixture failed to build.' }

    $systemSdk = (New-Item -ItemType Directory -Force -Path (Join-Path $env:ProgramW6432 'dotnet')).FullName
    $globalWix = (New-Item -ItemType Directory -Force -Path (Join-Path $env:USERPROFILE '.dotnet/tools')).FullName
    Copy-Item -LiteralPath $tool -Destination (Join-Path $systemSdk 'dotnet.exe')
    Copy-Item -LiteralPath $tool -Destination (Join-Path $globalWix 'wix.exe')
    New-Item -ItemType Directory -Path $env:DOTNET_ROOT | Out-Null
    Copy-Item -LiteralPath $tool -Destination (Join-Path $env:DOTNET_ROOT 'dotnet.exe')
    New-Item -ItemType File -Path (Join-Path $env:DOTNET_ROOT 'runtime-only') | Out-Null
    @('WixToolset.Util.wixext 4.0.5', 'WixToolset.Firewall.wixext 4.0.5') |
        Set-Content -LiteralPath $env:NEARCAST_TEST_EXTENSIONS

    $probe = & $bootstrap -Phase Probe
    if ($probe.DotnetRoot -ne $systemSdk) { throw 'An installed x64 .NET 8 SDK should be selected.' }
    $tools = & $bootstrap -Phase Prepare -DotnetRoot $probe.DotnetRoot
    if ($tools.WixRoot -ne $globalWix -or (Test-Path -LiteralPath $env:NEARCAST_TEST_PACKAGE_COMMANDS)) {
        throw 'A complete preinstallation should be reused without package commands.'
    }

    New-Item -ItemType File -Path (Join-Path $systemSdk 'x86') | Out-Null
    $probe = & $bootstrap -Phase Probe
    if ($probe.DotnetRoot) { throw 'Neither the x86 SDK nor the PowerShell runtime can supply the x64 signing SDK.' }
    $cachedSdk = (New-Item -ItemType Directory -Force -Path $probe.SdkInstallRoot).FullName
    Copy-Item -LiteralPath $tool -Destination (Join-Path $cachedSdk 'dotnet.exe')
    $probe = & $bootstrap -Phase Probe
    if ($probe.DotnetRoot -ne $cachedSdk) { throw 'A compatible cached SDK should be selected.' }

    New-Item -ItemType File -Path (Join-Path $globalWix 'other-version') | Out-Null
    'WixToolset.Util.wixext 4.0.5' | Set-Content -LiteralPath $env:NEARCAST_TEST_EXTENSIONS
    $env:NEARCAST_TEST_ALLOW_INSTALL = '1'
    $tools = & $bootstrap -Phase Prepare -DotnetRoot $probe.DotnetRoot
    $commands = @(Get-Content -LiteralPath $env:NEARCAST_TEST_PACKAGE_COMMANDS)
    if ($tools.WixRoot -eq $globalWix -or $commands.Count -ne 2 -or
        $commands[0] -notmatch 'tool install --tool-path .+ wix --version 4\.0\.5$' -or
        $commands[1] -ne 'extension add -g WixToolset.Firewall.wixext/4.0.5') {
        throw 'Fallback must install the pinned WiX package and only the missing extension.'
    }
    $env:NEARCAST_TEST_ALLOW_INSTALL = '0'
    $again = & $bootstrap -Phase Prepare -DotnetRoot $probe.DotnetRoot
    if ($again.WixRoot -ne $tools.WixRoot -or
        @(Get-Content -LiteralPath $env:NEARCAST_TEST_PACKAGE_COMMANDS).Count -ne 2 -or
        $env:DOTNET_ROOT -ne (Join-Path $root 'PowerShellRuntime') -or $env:DOTNET_ROOT_X64 -ne $env:DOTNET_ROOT) {
        throw 'A later execution should reuse the cache and keep the PowerShell host runtime.'
    }
    Write-Host 'Signing toolchain preinstallation, fallback and repeat-run checks passed.'
} finally {
    if ([IO.Path]::GetDirectoryName($root) -eq $temp) {
        Remove-Item -LiteralPath $root -Recurse -Force
    }
}
