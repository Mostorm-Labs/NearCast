[CmdletBinding()]
param()
$ErrorActionPreference='Stop'
$repo=Split-Path $PSScriptRoot -Parent
$fixture=Join-Path ([IO.Path]::GetTempPath()) ('nearcast-version-generation-'+[guid]::NewGuid().ToString('N'))
function Assert($condition,$message){if(!$condition){throw $message}}
try{
    New-Item -ItemType Directory (Join-Path $fixture 'scripts'),(Join-Path $fixture 'src') -Force|Out-Null
    Copy-Item (Join-Path $repo 'scripts/build-version.mjs') (Join-Path $fixture 'scripts/build-version.mjs')
    Copy-Item (Join-Path $repo 'scripts/release-git-read.mjs') (Join-Path $fixture 'scripts/release-git-read.mjs')
    Copy-Item (Join-Path $repo 'src/nearcast.rc.in') (Join-Path $fixture 'src/nearcast.rc.in')
    [IO.File]::WriteAllText((Join-Path $fixture 'build-version.json'),'{"logicalVersion":"1.0.12","build":154}',[Text.UTF8Encoding]::new($false))
    $node=(Get-Command node).Source;$generator=Join-Path $repo 'cmake/UpdateBuildVersion.cmake';$binary=Join-Path $fixture 'out'
    function Generate([bool]$allocate,[string]$assigned=''){
        $flag=if($allocate){'ON'}else{'OFF'}
        & cmake "-DSOURCE_ROOT=$fixture" "-DBINARY_ROOT=$binary" "-DNODE_EXECUTABLE=$node" "-DALLOCATE=$flag" "-DASSIGNED_VERSION=$assigned" -P $generator
        if($LASTEXITCODE -ne 0){throw 'Generation rejected'}
    }
    Generate $false
    Assert ((Get-Content (Join-Path $fixture 'build-version.json') -Raw|ConvertFrom-Json).build -eq 154) 'Configure must not allocate'
    Generate $true
    Assert ((Get-Content (Join-Path $fixture 'build-version.json') -Raw|ConvertFrom-Json).build -eq 155) 'Application build must allocate'
    Assert ((Get-Content (Join-Path $binary 'generated/nearcast.rc') -Raw).Contains('FILEVERSION 1,0,12,155')) 'RC counter mismatch'
    Assert ((Get-Content (Join-Path $binary 'generated/nearcast-build-version.h') -Raw).Contains('1.0.12.155')) 'Header counter mismatch'
    Generate $true '1.0.12.155'
    Assert ((Get-Content (Join-Path $fixture 'build-version.json') -Raw|ConvertFrom-Json).build -eq 155) 'Reserved build must not allocate twice'
    $failed=$false;try{Generate $true '1.0.12.154'}catch{$failed=$true};Assert $failed 'Stale reserved version must fail'
    Generate $true
    Assert ((Get-Content (Join-Path $binary 'generated/build-version.json') -Raw|ConvertFrom-Json).build -eq 156) 'Repeated build must increment'
    $global:LASTEXITCODE=0
    Write-Host 'Application counter, configure/read-only, reserved batch and RC/header version checks passed.'
}finally{
    $resolved=[IO.Path]::GetFullPath($fixture);$temp=[IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')+'\'
    if(!$resolved.StartsWith($temp,[StringComparison]::OrdinalIgnoreCase) -or (Split-Path $resolved -Leaf) -notlike 'nearcast-version-generation-*'){throw 'Unsafe fixture cleanup'}
    if(Test-Path -LiteralPath $resolved){Remove-Item -LiteralPath $resolved -Recurse -Force}
}
