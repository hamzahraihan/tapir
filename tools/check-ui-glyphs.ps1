param(
    [string]$RenderFile = (Join-Path $PSScriptRoot '..\src\render.cpp')
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $RenderFile)) { throw "Render file not found: $RenderFile" }

$lines = Get-Content -LiteralPath $RenderFile
$start = -1
for ($i = 0; $i -lt $lines.Count; ++$i) {
    if ($lines[$i] -match '^void\s+drawKindGlyph\s*\(') { $start = $i; break }
}
if ($start -lt 0) { throw 'drawKindGlyph not found' }

$depth = 0
$body = @()
for ($i = $start; $i -lt $lines.Count; ++$i) {
    $line = $lines[$i]
    $body += $line
    foreach ($ch in $line.ToCharArray()) {
        if ($ch -eq '{') { ++$depth }
        elseif ($ch -eq '}') { --$depth }
    }
    if ($depth -eq 0 -and $i -gt $start) { break }
}
if ($depth -ne 0) { throw 'Unbalanced drawKindGlyph body' }

$text = $body -join "`n"
$forbidden = 'FillRectangle|DrawLine|DrawRectangle|FillEllipse|DrawRoundedRectangle'
$required = 'kindGlyph|drawSegmentCustom'

$hits = [regex]::Matches($text, $forbidden)
if ($hits.Count -gt 0) {
    [Console]::Error.WriteLine("drawKindGlyph uses D2D geometry instead of font glyphs: $($hits[0].Value)")
    exit 1
}
if ($text -notmatch $required) {
    [Console]::Error.WriteLine('drawKindGlyph does not route through the font-glyph helper')
    exit 1
}
Write-Output 'UI glyph check passed'
exit 0
