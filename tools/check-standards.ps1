# Mechanical half of the code review: the three findings a machine can catch.
# Judgement calls stay with a reviewer.
#   1. src/gfx.cpp backdrop enum literals must equal the DWMSBT_* value the
#      comment names (the review caught 4 = TABBEDWINDOW labelled TRANSIENTWINDOW).
#   2. The product name in prose is interpolated from constants.h, never typed
#      (the review caught "to open tapir." in tray.cpp).
#   3. `tapir: ... failed` log lines carry ` - <reason>` (AGENTS.md 4.1).
# Exit code 0 means every check held; each violation prints "FAIL file:line ...".
param(
    [string]$SourceDir = (Join-Path $PSScriptRoot '..\src')
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $SourceDir)) { throw "Source dir not found: $SourceDir" }

$script:failures = 0
function Fail([string]$file, [int]$line, [string]$message) {
    Write-Output ("FAIL {0}:{1} {2}" -f $file, $line, $message)
    ++$script:failures
}

# 1. Backdrop enum literals. Values from the Windows SDK dwmapi.h
#    (DWM_SYSTEMBACKDROP_TYPE): AUTO=0, NONE=1, MAINWINDOW=2, TRANSIENTWINDOW=3,
#    TABBEDWINDOW=4.
$dwmsbt = @{
    'DWMSBT_AUTO'            = 0
    'DWMSBT_NONE'            = 1
    'DWMSBT_MAINWINDOW'      = 2
    'DWMSBT_TRANSIENTWINDOW'  = 3
    'DWMSBT_TABBEDWINDOW'    = 4
}
$gfx = Join-Path $SourceDir 'gfx.cpp'
if (Test-Path -LiteralPath $gfx) {
    $lineNo = 0
    foreach ($line in Get-Content -LiteralPath $gfx) {
        ++$lineNo
        if ($line -match 'kBackdrop\w+\s*=\s*(\d+);\s*//\s*(DWMSBT_\w+)') {
            $literal = [int]$Matches[1]
            $name = $Matches[2]
            if (-not $dwmsbt.ContainsKey($name)) {
                Fail $gfx $lineNo "unknown backdrop enum $name"
            } elseif ($dwmsbt[$name] -ne $literal) {
                Fail $gfx $lineNo "$name is $($dwmsbt[$name]) but the literal is $literal"
            }
        }
    }
}

# 2 and 3. String-literal hygiene, checked line by line.
foreach ($file in Get-ChildItem -LiteralPath $SourceDir -Recurse -File |
                  Where-Object { $_.Extension -in '.cpp', '.h' }) {
    $lineNo = 0
    foreach ($line in Get-Content -LiteralPath $file.FullName) {
        ++$lineNo
        # Comments are prose about the code, not text the app shows.
        if ($line.TrimStart() -match '^(//|/\*|\*)') { continue }
        foreach ($match in [regex]::Matches($line, '"([^"]*)"')) {
            $literal = $match.Groups[1].Value
            # A space before lowercase "tapir" is prose (the log prefix
            # "tapir: ", the file "tapir.log" and paths like "/tapir" are not).
            if ($literal -match '\stapir(?![:\w])') {
                Fail $file.FullName $lineNo "product name in prose (""$literal""); interpolate kAppName"
            }
            if ($literal -match 'tapir: .*failed' -and $literal -notmatch 'failed - ') {
                Fail $file.FullName $lineNo "log line needs ""failed - <reason>"" (""$literal"")"
            }
        }
    }
}

if ($script:failures -gt 0) {
    Write-Output ("{0} standards violation(s)" -f $script:failures)
    exit 1
}
Write-Output 'standards check passed'
