[CmdletBinding()]
param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$Arguments
)

$ErrorActionPreference = "Stop"

function Show-Usage {
    Write-Host "NearCast installer helper"
    Write-Host ""
    Write-Host "Usage:"
    Write-Host "  Install-NearCast.bat -local <path-to-msi> [extra Install-NearCastMsi.ps1 args]"
    Write-Host "  Install-NearCast.bat -latest [extra Install-LatestNearCast.ps1 args]"
    Write-Host "  Install-NearCast.bat -list [extra Install-LatestNearCast.ps1 args]"
    Write-Host "  Install-NearCast.bat -version 0.1.51 [extra Install-LatestNearCast.ps1 args]"
    Write-Host ""
    Write-Host "Examples:"
    Write-Host "  Install-NearCast.bat -local .\NearCast-0.1.51-windows-x64.msi"
    Write-Host "  Install-NearCast.bat -latest"
    Write-Host "  Install-NearCast.bat -list -ListLimit 20"
    Write-Host "  Install-NearCast.bat -version 0.1.51"
}

function Get-TrailingArguments {
    param(
        [string[]]$Values,
        [int]$StartIndex
    )

    if ($Values.Count -le $StartIndex) {
        return @()
    }
    return @($Values[$StartIndex..($Values.Count - 1)])
}

function Test-ArgumentHasOption {
    param(
        [string[]]$Values,
        [string[]]$Names
    )

    foreach ($value in $Values) {
        $normalized = $value.TrimStart("-", "/")
        foreach ($name in $Names) {
            if ($normalized -ieq $name) {
                return $true
            }
        }
    }
    return $false
}

function Invoke-InstallerScript {
    param(
        [string]$ScriptName,
        [string[]]$ScriptArguments
    )

    $scriptPath = Join-Path $PSScriptRoot $ScriptName
    if (-not (Test-Path -LiteralPath $scriptPath -PathType Leaf)) {
        throw "Installer helper script was not found: $scriptPath"
    }

    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $scriptPath @ScriptArguments
    exit $LASTEXITCODE
}

if ($Arguments.Count -eq 0) {
    Show-Usage
    exit 1
}

$command = [string]$Arguments[0]
$remaining = @()
if ($Arguments.Count -gt 1) {
    $remaining = @($Arguments[1..($Arguments.Count - 1)])
}

switch -Regex ($command.ToLowerInvariant()) {
    '^--?local$' {
        if ($remaining.Count -eq 0 -or [string]::IsNullOrWhiteSpace($remaining[0])) {
            Write-Error "Missing MSI path for -local. Example: Install-NearCast.bat -local .\NearCast-0.1.51-windows-x64.msi"
            exit 1
        }
        $msiPath = $remaining[0]
        $extra = Get-TrailingArguments -Values $remaining -StartIndex 1
        $scriptArguments = @("-MsiPath", $msiPath)
        if (-not (Test-ArgumentHasOption -Values $extra -Names @("LogPath"))) {
            $scriptArguments += @("-LogPath", (Join-Path (Get-Location).ProviderPath "nearcast-upgrade.log"))
        }
        if (-not (Test-ArgumentHasOption -Values $extra -Names @("ResultPath"))) {
            $scriptArguments += @("-ResultPath", (Join-Path (Get-Location).ProviderPath "nearcast-upgrade.result.json"))
        }
        if (-not (Test-ArgumentHasOption -Values $extra -Names @("Elevate"))) {
            $scriptArguments += "-Elevate"
        }
        $scriptArguments += $extra
        Invoke-InstallerScript -ScriptName "Install-NearCastMsi.ps1" -ScriptArguments $scriptArguments
    }
    '^--?latest$' {
        $scriptArguments = @("-Source", "Mosapi", "-DownloadDir", (Get-Location).ProviderPath)
        if (-not (Test-ArgumentHasOption -Values $remaining -Names @("Elevate", "DownloadOnly"))) {
            $scriptArguments += "-Elevate"
        }
        $scriptArguments += $remaining
        Invoke-InstallerScript -ScriptName "Install-LatestNearCast.ps1" -ScriptArguments $scriptArguments
    }
    '^--?(version|online|remote)$' {
        if ($remaining.Count -eq 0 -or [string]::IsNullOrWhiteSpace($remaining[0])) {
            Write-Error "Missing version for -version. Example: Install-NearCast.bat -version 0.1.51"
            exit 1
        }
        $version = $remaining[0]
        $extra = Get-TrailingArguments -Values $remaining -StartIndex 1
        $scriptArguments = @("-Source", "Mosapi", "-DownloadDir", (Get-Location).ProviderPath, "-Version", $version)
        if (-not (Test-ArgumentHasOption -Values $extra -Names @("Elevate", "DownloadOnly"))) {
            $scriptArguments += "-Elevate"
        }
        $scriptArguments += $extra
        Invoke-InstallerScript -ScriptName "Install-LatestNearCast.ps1" -ScriptArguments $scriptArguments
    }
    '^--?list$' {
        $scriptArguments = @("-Source", "Mosapi", "-List")
        $scriptArguments += $remaining
        Invoke-InstallerScript -ScriptName "Install-LatestNearCast.ps1" -ScriptArguments $scriptArguments
    }
    '^--?(h|help)$' {
        Show-Usage
        exit 0
    }
    '^/\?$' {
        Show-Usage
        exit 0
    }
    default {
        Write-Error "Unknown command: $command"
        Show-Usage
        exit 1
    }
}
