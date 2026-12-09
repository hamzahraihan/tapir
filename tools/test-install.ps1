<#
.SYNOPSIS
    Sandbox smoke test for ..\install.ps1.

.DESCRIPTION
    Runs install.ps1 against throwaway destinations under $env:TEMP only:
    -WhatIf URL resolution, an invalid-version rejection, a silent setup
    install (run twice for idempotence), and a portable install with its
    Start-menu shortcut. Any pre-existing tapir.lnk is backed up first and
    restored in `finally`; sandbox destinations are deleted afterwards.
    The real install in %LOCALAPPDATA%\Programs\tapir and the real config
    directory are never touched. tapir must not be running (install.ps1
    refuses to overwrite a running app).
#>
param(
    [string]$Destination = (Join-Path $env:TEMP 'tapir-install-test')
)

$ErrorActionPreference = 'Stop'
$installPs1 = Join-Path $PSScriptRoot '..\install.ps1'
$portableDestination = Join-Path $env:TEMP 'tapir-install-test-portable'
$shortcutPath = Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs\tapir.lnk'
$shortcutBackup = $null

function Assert-True {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) { throw "FAIL: $Message" }
    Write-Host "ok: $Message"
}

$tempRoot = [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\') + '\'
foreach ($dest in @($Destination, $portableDestination)) {
    if (-not ([IO.Path]::GetFullPath($dest).StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase))) {
        throw "Refusing to run against a destination outside TEMP: $dest"
    }
}
if (Get-Process -Name 'tapir' -ErrorAction SilentlyContinue) {
    throw 'tapir is running. Quit it from the tray first (install.ps1 refuses to overwrite it).'
}
if (-not (Test-Path -LiteralPath $installPs1)) { throw "install.ps1 not found at $installPs1" }

try {
    if (Test-Path -LiteralPath $shortcutPath) {
        $shortcutBackup = Join-Path $env:TEMP ("tapir.lnk.bak-" + [Guid]::NewGuid().ToString('N'))
        Copy-Item -LiteralPath $shortcutPath -Destination $shortcutBackup
    }
    foreach ($dest in @($Destination, $portableDestination)) {
        if (Test-Path -LiteralPath $dest) { Remove-Item -LiteralPath $dest -Recurse -Force }
    }

    # -WhatIf: URL resolution only, nothing downloaded or installed.
    $out = & $installPs1 -WhatIf *>&1 | Out-String
    Assert-True ($out -like '*releases/latest/download/tapir-setup.exe*') 'WhatIf latest resolves the setup asset'
    Assert-True ($out -like '*start*') 'WhatIf shows the default auto-launch'

    $out = & $installPs1 -Version v0.2.0 -Portable -WhatIf *>&1 | Out-String
    Assert-True ($out -like '*releases/download/v0.2.0/tapir.exe*') 'WhatIf pinned version resolves the portable asset'

    $out = & $installPs1 -Version nightly -WhatIf *>&1 | Out-String
    Assert-True ($out -like '*releases/download/nightly/tapir-setup.exe*') 'WhatIf nightly resolves the setup asset'

    # Invalid and nonexistent versions fail before touching the destination.
    $failed = $false
    try { & $installPs1 -Version 'bogus!!' -WhatIf *>&1 | Out-Null } catch { $failed = $true }
    Assert-True $failed 'invalid -Version is rejected'

    $failed = $false
    try { & $installPs1 -Version v9.9.9 -Silent -NoLaunch -Destination $Destination *>&1 | Out-Null } catch { $failed = $true }
    Assert-True $failed 'nonexistent release version fails'
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $Destination 'tapir.exe'))) 'failed install leaves no exe behind'

    # Default setup mode, silent in the sandbox, tapir auto-launch disabled for the test.
    & $installPs1 -Destination $Destination -Silent -NoLaunch
    $exe = Join-Path $Destination 'tapir.exe'
    $manifest = Join-Path $Destination 'update.toml'
    Assert-True (Test-Path -LiteralPath $exe) 'setup install produced tapir.exe in the sandbox'
    Assert-True (Test-Path -LiteralPath $manifest) 'setup install produced update.toml beside the exe'
    $text = Get-Content -LiteralPath $manifest -Raw
    Assert-True ($text -match '(?m)^version\s*=\s*"[^"]+"') 'update.toml carries a version'

    # Re-running over the same destination is an in-place upgrade, not an error.
    & $installPs1 -Destination $Destination -Silent -NoLaunch
    Assert-True (Test-Path -LiteralPath $exe) 'second setup install still produced tapir.exe'

    # Portable mode copies the pair directly and creates the shortcut.
    & $installPs1 -Portable -NoLaunch -Destination $portableDestination
    Assert-True (Test-Path -LiteralPath (Join-Path $portableDestination 'tapir.exe')) 'portable install produced tapir.exe'
    Assert-True (Test-Path -LiteralPath (Join-Path $portableDestination 'update.toml')) 'portable install produced update.toml'
    Assert-True (Test-Path -LiteralPath $shortcutPath) 'portable install created the Start-menu shortcut'
    if (Test-Path -LiteralPath $shortcutPath) {
        $target = (New-Object -ComObject WScript.Shell).CreateShortcut($shortcutPath).TargetPath
        Assert-True ($target -eq (Join-Path $portableDestination 'tapir.exe')) "shortcut points at the portable exe (got $target)"
    }

    $sandboxProcesses = Get-Process -Name 'tapir' -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -like "$Destination*" -or $_.Path -like "$portableDestination*" }
    Assert-True (-not $sandboxProcesses) '-NoLaunch left no sandbox tapir process running'

    Write-Host 'PASS: install.ps1 sandbox test'
} finally {
    if ($shortcutBackup -and (Test-Path -LiteralPath $shortcutBackup)) {
        Copy-Item -LiteralPath $shortcutBackup -Destination $shortcutPath -Force
        Remove-Item -LiteralPath $shortcutBackup -Force -ErrorAction SilentlyContinue
    } elseif (Test-Path -LiteralPath $shortcutPath) {
        $target = (New-Object -ComObject WScript.Shell).CreateShortcut($shortcutPath).TargetPath
        if ($target -like "$Destination*" -or $target -like "$portableDestination*") {
            Remove-Item -LiteralPath $shortcutPath -Force -ErrorAction SilentlyContinue
        }
    }
    foreach ($dest in @($Destination, $portableDestination)) {
        if (Test-Path -LiteralPath $dest) { Remove-Item -LiteralPath $dest -Recurse -Force -ErrorAction SilentlyContinue }
    }
}
