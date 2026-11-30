param(
    [string]$Exe = (Join-Path $PSScriptRoot '..\build\Release\tapir.exe'),
    [string]$AssetsDir = (Join-Path $PSScriptRoot '..\assets'),
    [double]$MaxChangedRatio = 0.01
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
if (-not (Test-Path -LiteralPath $Exe)) { throw "Executable not found: $Exe" }
if (-not (Test-Path -LiteralPath $AssetsDir)) { throw "Assets directory not found: $AssetsDir" }

$root = Join-Path ([System.IO.Path]::GetTempPath()) ("tapir-assets-verify-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $root -Force | Out-Null
try {
    & (Join-Path $PSScriptRoot 'capture.ps1') -Exe $Exe -OutDir $root -Scale 2 -Fps 10 -DurationSeconds 3.0 | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "capture.ps1 failed with exit $LASTEXITCODE" }

    $names = @('screenshots/apps-code.png', 'screenshots/apps-chr.png', 'screenshots/clipboard.png')
    $mismatches = @()
    if (-not (Test-Path -LiteralPath (Join-Path $AssetsDir 'hero.gif'))) { $mismatches += 'hero.gif missing' }
    foreach ($name in $names) {
        $expected = Join-Path $AssetsDir $name
        $actual = Join-Path $root $name
        if (-not (Test-Path -LiteralPath $expected) -or -not (Test-Path -LiteralPath $actual)) {
            $mismatches += "$name missing"
            continue
        }
        $a = [System.Drawing.Bitmap]::FromFile($expected)
        $b = [System.Drawing.Bitmap]::FromFile($actual)
        try {
            if ($a.Width -ne $b.Width -or $a.Height -ne $b.Height) {
                $mismatches += "$name dimensions differ"
                continue
            }
            $changed = 0
            $total = 0
            for ($y = 0; $y -lt $a.Height; $y += 8) {
                for ($x = 0; $x -lt $a.Width; $x += 8) {
                    $c1 = $a.GetPixel($x, $y)
                    $c2 = $b.GetPixel($x, $y)
                    $delta = [Math]::Abs($c1.R - $c2.R) + [Math]::Abs($c1.G - $c2.G) + [Math]::Abs($c1.B - $c2.B)
                    if ($delta -gt 24) { [void]($changed++) }
                    [void]($total++)
                }
            }
            $ratio = $changed / [double]$total
            if ($ratio -gt $MaxChangedRatio) { $mismatches += "$name differs on $([Math]::Round($ratio, 4)) of sampled pixels" }
            else { Write-Output "$name MATCH changed=$([Math]::Round($ratio, 4))" }
        } finally {
            $a.Dispose()
            $b.Dispose()
        }
    }
    if ($mismatches.Count -gt 0) {
        [Console]::Error.WriteLine("Stale assets: $($mismatches -join '; ')")
        exit 1
    }
    Write-Output 'Shipped assets match the current build'
    exit 0
} finally {
    if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}
