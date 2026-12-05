# Probe the icon loader's cold-shell resolve times for the first k visible rows.
# Usage:  pwsh -File tools/probe-icons.ps1 [-Key code] [-K 5] [-Cold] [-ConfigDir <dir>]
#
# Runs build\Release\tapir.exe --demo --probe --demo-query=<Key> with
# TAPIR_ICON_PROBE=1, TAPIR_PROBE_KEYS=<K>, and (optionally)
# TAPIR_CONFIG_DIR pointing at a directory holding a realistic index.cache.
# A "cold" run deletes any IconCache state (index.cache + history.dat +
# launches.dat are untouched; only the OS icon cache is cold by process exit).
param(
  [string]$Key = "code",
  [int]$K = 5,
  [switch]$Cold,
  [string]$ConfigDir = (Join-Path $env:USERPROFILE ".config\tapir")
)
$ErrorActionPreference = "Stop"
$exe = "C:\cpp-projects\tapir\build\Release\tapir.exe"
if (-not (Test-Path $exe)) { throw "tapir.exe not found at $exe; build it first" }

$env:TAPIR_ICON_PROBE = "1"
$env:TAPIR_PROBE_KEYS = "$K"
$env:TAPIR_CONFIG_DIR = $ConfigDir
if ($Cold) {
  # Force a re-enumeration of the shell by wiping the index cache so the
  # demo LoadCached() falls through to LoadDemo() (the demo branch prefers
  # a cached index when one is present, so "cold" for icon purposes just
  # means a fresh process with no warm HBITMAPs from a previous run).
  $cache = Join-Path $ConfigDir "index.cache"
  if (Test-Path $cache) { Rename-Item $cache "$cache.bak-probe" }
}

$proc = Start-Process -FilePath $exe -ArgumentList @(
  "--demo", "--probe", "--demo-query=$Key", "--demo-mode=apps-expanded"
) -PassThru -WindowStyle Hidden
# Give the process time to boot, build the snapshot, resolve icons and exit.
Start-Sleep -Seconds 4
if (-not $proc.HasExited) { $proc | Stop-Process -Force }

$restore = $env:USERPROFILE + "\.config\tapir\index.cache.bak-probe"
if (Test-Path $restore) {
  # A cold run that crashed before this point may have left the cache
  # renamed; restore it so a subsequent warm run (or the next tapir launch)
  # sees a valid index.
  $cache = Join-Path $ConfigDir "index.cache"
  if (-not (Test-Path $cache)) { Move-Item $restore $cache }
}

$log = Join-Path $ConfigDir "tapir.log"
if (Test-Path $log) {
  Write-Host "=== $log ==="
  Get-Content $log
} else {
  Write-Host "no tapir.log at $log"
}
