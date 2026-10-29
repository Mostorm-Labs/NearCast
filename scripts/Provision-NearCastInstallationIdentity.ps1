[CmdletBinding()]
param(
    [ValidateSet("Provision", "Reprovision", "SealGoldenImage")]
    [string]$Action = "Provision",

    [string]$NearCastExe = (Join-Path $env:ProgramFiles "NearCast\nearcast.exe"),

    [switch]$Confirm
)

$ErrorActionPreference = "Stop"

function Test-IsAdministrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

if (-not (Test-IsAdministrator)) {
    throw "Machine-wide NearCast identity maintenance requires an elevated Administrator PowerShell session."
}
if (-not (Test-Path -LiteralPath $NearCastExe -PathType Leaf)) {
    throw "nearcast.exe was not found: $NearCastExe"
}

$nearCastArguments = switch ($Action) {
    "Provision" { @("--identity-provision") }
    "Reprovision" {
        if (-not $Confirm) { throw "Reprovision rotates the machine identity; pass -Confirm explicitly." }
        @("--identity-reprovision", "--identity-confirm")
    }
    "SealGoldenImage" {
        if (-not $Confirm) { throw "Golden-image seal removes the machine identity; pass -Confirm explicitly." }
        @("--identity-seal-golden-image", "--identity-confirm")
    }
}

Write-Host "[identity] Running explicit $Action maintenance."
& $NearCastExe @nearCastArguments
exit $LASTEXITCODE
