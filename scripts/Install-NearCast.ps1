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
    Write-Host "  Install-NearCast.bat -default 0.1.51 [extra Install-NearCastMsi.ps1 args]"
    Write-Host "  Install-NearCast.bat -latest [extra Install-LatestNearCast.ps1 args]"
    Write-Host "  Install-NearCast.bat -list [extra Install-LatestNearCast.ps1 args]"
    Write-Host "  Install-NearCast.bat -version 0.1.51 [extra Install-LatestNearCast.ps1 args]"
    Write-Host ""
    Write-Host "Examples:"
    Write-Host "  Install-NearCast.bat -default 0.1.51"
    Write-Host "  Install-NearCast.bat -latest"
    Write-Host "  Install-NearCast.bat -list -ListLimit 20"
    Write-Host "  Install-NearCast.bat -version 0.1.51"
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
    '^--?default$' {
        if ($remaining.Count -eq 0 -or [string]::IsNullOrWhiteSpace($remaining[0])) {
            Write-Error "Missing version for -default. Example: Install-NearCast.bat -default 0.1.51"
            exit 1
        }
        $version = $remaining[0]
        $extra = @()
        if ($remaining.Count -gt 1) {
            $extra = @($remaining[1..($remaining.Count - 1)])
        }
        $scriptArguments = @("-Default", $version)
        $scriptArguments += $extra
        Invoke-InstallerScript -ScriptName "Install-NearCastMsi.ps1" -ScriptArguments $scriptArguments
    }
    '^--?latest$' {
        $scriptArguments = @("-Source", "Mosapi", "-DownloadDir", (Get-Location).ProviderPath)
        $scriptArguments += $remaining
        Invoke-InstallerScript -ScriptName "Install-LatestNearCast.ps1" -ScriptArguments $scriptArguments
    }
    '^--?(version|online|remote)$' {
        if ($remaining.Count -eq 0 -or [string]::IsNullOrWhiteSpace($remaining[0])) {
            Write-Error "Missing version for -version. Example: Install-NearCast.bat -version 0.1.51"
            exit 1
        }
        $version = $remaining[0]
        $extra = @()
        if ($remaining.Count -gt 1) {
            $extra = @($remaining[1..($remaining.Count - 1)])
        }
        $scriptArguments = @("-Source", "Mosapi", "-DownloadDir", (Get-Location).ProviderPath, "-Version", $version)
        $scriptArguments += $extra
        Invoke-InstallerScript -ScriptName "Install-LatestNearCast.ps1" -ScriptArguments $scriptArguments
    }
    '^--?list$' {
        $scriptArguments = @("-Source", "Mosapi", "-List")
        $scriptArguments += $remaining
        Invoke-InstallerScript -ScriptName "Install-LatestNearCast.ps1" -ScriptArguments $scriptArguments
    }
    '^--?help$' {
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
