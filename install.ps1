<#
.SYNOPSIS
    Download and install tapir from GitHub Releases.

.DESCRIPTION
    One-time, user-invoked download script. tapir.exe itself contains no
    network code and no updater (see docs/adr/0004-support-surfaces.md);
    this script is the PowerShell equivalent of clicking the release
    download link in a browser.

    Default mode downloads tapir-setup.exe from the latest stable release
    and runs it (per-user install, no administrator rights), then starts
    tapir. -Portable instead copies tapir.exe + update.toml directly into
    the destination. -Version pins a specific release tag or nightly.
    -NoLaunch skips starting tapir after install.

    The script never touches %USERPROFILE%\.config\tapir; tapir creates
    its config on first launch. Works on Windows PowerShell 5.1 and
    PowerShell 7, Windows 10/11 x64 only.

.EXAMPLE
    irm https://github.com/hamzahraihan/tapir/releases/latest/download/install.ps1 | iex

.EXAMPLE
    .\install.ps1 -Version v0.2.0 -NoLaunch -Silent

.EXAMPLE
    .\install.ps1 -Portable -Destination "$env:LOCALAPPDATA\Programs\tapir"
#>
[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [string]$Version = 'latest',
    [string]$Destination = (Join-Path $env:LOCALAPPDATA 'Programs\tapir'),
    [switch]$Portable,
    [switch]$Silent,
    [switch]$NoLaunch,
    [switch]$NoShortcut
)

$ErrorActionPreference = 'Stop'
$repo = 'hamzahraihan/tapir'
$releaseBase = "https://github.com/$repo/releases"

# Windows PowerShell 5.1 does not enable TLS 1.2 by default; GitHub requires it.
if ($PSVersionTable.PSVersion.Major -lt 6) {
    [Net.ServicePointManager]::SecurityProtocol =
        [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
}

function Get-ReleaseTag {
    param([string]$Requested)
    if ($Requested -in @('latest', 'nightly')) { return $Requested }
    if ($Requested -match '^v?\d+(\.\d+){1,3}$') {
        if ($Requested.StartsWith('v')) { return $Requested }
        return "v$Requested"
    }
    throw "Invalid -Version '$Requested'. Use 'latest', 'nightly', or a tag like v0.2.0."
}

function Get-AssetUrl {
    param([string]$Tag, [string]$Asset)
    if ($Tag -eq 'latest') { return "$releaseBase/latest/download/$Asset" }
    return "$releaseBase/download/$Tag/$Asset"
}

function Invoke-Download {
    param([string]$Url, [string]$OutFile)
    try {
        Invoke-WebRequest -Uri $Url -OutFile $OutFile -UseBasicParsing
    } catch {
        throw "Download failed: $Url`n$($_.Exception.Message)"
    }
    $item = Get-Item -LiteralPath $OutFile -ErrorAction Stop
    if ($item.Length -eq 0) { throw "Downloaded file is empty: $Url" }
}

function Assert-AssetDigest {
    param([string]$Tag, [string]$Asset, [string]$Path)
    # Best-effort SHA256 check against the digest GitHub publishes per
    # asset. The download URL works without the API (unauthenticated
    # rate limit), so an API failure only warns; a mismatch always aborts.
    $api = if ($Tag -eq 'latest') {
        "https://api.github.com/repos/$repo/releases/latest"
    } else {
        "https://api.github.com/repos/$repo/releases/tags/$Tag"
    }
    try {
        $release = Invoke-RestMethod -Uri $api -Headers @{ 'User-Agent' = 'tapir-install' }
    } catch {
        Write-Warning "Could not fetch release digest from $api; skipping checksum verification."
        return
    }
    $releaseAsset = $release.assets | Where-Object { $_.name -eq $Asset } | Select-Object -First 1
    if ((-not $releaseAsset) -or (-not $releaseAsset.digest) -or ($releaseAsset.digest -notlike 'sha256:*')) {
        Write-Warning "No published SHA256 digest for $Asset; skipping checksum verification."
        return
    }
    $expected = $releaseAsset.digest.Substring('sha256:'.Length).ToLowerInvariant()
    $actual = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $expected) {
        throw "Checksum mismatch for $Asset (expected sha256:$expected, got sha256:$actual). Nothing was installed."
    }
    Write-Host "Verified SHA256 for $Asset."
}

if (-not [Environment]::Is64BitOperatingSystem) {
    throw 'tapir is x64 only; this machine reports a 32-bit OS.'
}

$tag = Get-ReleaseTag -Requested $Version
$mode = if ($Portable) { 'portable' } else { 'setup' }
$assets = if ($Portable) { @('tapir.exe', 'update.toml') } else { @('tapir-setup.exe') }
$urls = @{}
foreach ($asset in $assets) { $urls[$asset] = Get-AssetUrl -Tag $tag -Asset $asset }

if ($WhatIfPreference) {
    Write-Host "What if: mode=$mode version=$tag destination=$Destination"
    foreach ($asset in $assets) { Write-Host "What if: download $($urls[$asset])" }
    if (-not $Portable) {
        $setupArgs = "/DIR=`"$Destination`""
        if ($Silent) { $setupArgs = "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART $setupArgs" }
        Write-Host "What if: run tapir-setup.exe $setupArgs"
    }
    if (-not $NoLaunch) { Write-Host "What if: start $(Join-Path $Destination 'tapir.exe')" }
    return
}

$running = Get-Process -Name 'tapir' -ErrorAction SilentlyContinue
if ($running) {
    throw 'tapir is already running. Quit it from the tray icon, then run this script again.'
}

$staging = Join-Path $env:TEMP ("tapir-install-" + [Guid]::NewGuid().ToString('N'))
$installedExe = Join-Path $Destination 'tapir.exe'
try {
    New-Item -ItemType Directory -Path $staging -Force | Out-Null

    foreach ($asset in $assets) {
        $target = Join-Path $staging $asset
        Invoke-Download -Url $urls[$asset] -OutFile $target
        Assert-AssetDigest -Tag $tag -Asset $asset -Path $target
    }

    if ($Portable) {
        New-Item -ItemType Directory -Path $Destination -Force | Out-Null
        foreach ($asset in $assets) {
            Move-Item -LiteralPath (Join-Path $staging $asset) -Destination (Join-Path $Destination $asset) -Force
        }
        Unblock-File -LiteralPath $installedExe -ErrorAction SilentlyContinue
        if (-not $NoShortcut) {
            $programs = Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs'
            $shortcutPath = Join-Path $programs 'tapir.lnk'
            $shell = New-Object -ComObject WScript.Shell
            $shortcut = $shell.CreateShortcut($shortcutPath)
            $shortcut.TargetPath = $installedExe
            $shortcut.WorkingDirectory = $Destination
            $shortcut.Save()
        }
    } else {
        $setupExe = Join-Path $staging 'tapir-setup.exe'
        $setupArgs = "/DIR=`"$Destination`""
        if ($Silent) { $setupArgs = "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART $setupArgs" }
        Write-Host "Running tapir-setup.exe ($tag) ..."
        $process = Start-Process -FilePath $setupExe -ArgumentList $setupArgs -Wait -PassThru
        if ($process.ExitCode -ne 0) {
            throw "tapir-setup.exe exited with code $($process.ExitCode); nothing was launched. Re-run without -Silent to see the installer error."
        }
    }

    if (-not (Test-Path -LiteralPath $installedExe)) {
        throw "Install finished but $installedExe was not found."
    }

    $installedVersion = $tag
    $manifest = Join-Path $Destination 'update.toml'
    if (Test-Path -LiteralPath $manifest) {
        $text = Get-Content -LiteralPath $manifest -Raw
        if ($text -match '(?m)^version\s*=\s*"([^"]+)"') { $installedVersion = $Matches[1] }
    }
    Write-Host "tapir $installedVersion installed to $Destination"

    if (-not $NoLaunch) {
        Start-Process -FilePath $installedExe
        Write-Host 'tapir started. Press Ctrl+Space to show the popup.'
    } else {
        Write-Host 'Start tapir from the Start menu, or press Ctrl+Space after launching it yourself.'
    }
} finally {
    Remove-Item -LiteralPath $staging -Recurse -Force -ErrorAction SilentlyContinue
}
