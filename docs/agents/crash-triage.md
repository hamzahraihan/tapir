# Crash triage

Windows tapir crash triage, command first. Run elevated if `C:\ProgramData\Microsoft\Windows\WER\ReportArchive` is access denied.

## Latest WER report

```powershell
$werRoot = 'C:\ProgramData\Microsoft\Windows\WER\ReportArchive'
$reportDir = Get-ChildItem -LiteralPath $werRoot -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -match 'tapir' } |
    Sort-Object LastWriteTime -Descending |
    Select-Object -First 1
if ($null -eq $reportDir) { throw "No tapir report under $werRoot" }

$report = Join-Path $reportDir.FullName 'Report.wer'
Write-Output "ReportDir=$($reportDir.FullName)"
Write-Output "Report=$report"
Get-Content -LiteralPath $report |
    Select-String -Pattern 'AppPath|Application Name|Fault.*Module|Faulting.*Module|Exception|Sig\[|LoadedModule\[0\]|UI\[2\]'
```

Read `AppPath` (event log) / `LoadedModule[0]` (WER app image), `ExceptionCode`, and `ModuleName` / `Fault Module Name`. In WER `Sig[*].Name` + `Sig[*].Value`, `Fault Module Name`, `Exception Code`, and `Exception Offset` carry the facts; `ExceptionCode` names in event log are `ExceptionCode`. If folder names do not contain `tapir`, grep `Report.wer` for `tapir` instead.

## Application Error (event id 1000)

```powershell
$xpath = '*[System[Provider[@Name="Application Error"] and EventID=1000]]'
$evt = Get-WinEvent -LogName Application -FilterXPath $xpath -MaxEvents 100 |
    Where-Object { $_.Message -match 'tapir' } |
    Select-Object -First 1
if ($null -eq $evt) { throw 'No matching Application Error event for tapir.' }
$evt | Format-List TimeCreated, ProviderName, Id, Message
$xml = [xml]$evt.ToXml()
$xml.Event.EventData.Data |
    Where-Object { $_.Name -in 'AppName','AppPath','ModuleName','ModulePath','ExceptionCode','FaultingOffset' } |
    ForEach-Object { "{0}={1}" -f $_.Name, $_.InnerText }
```

## Application Hang (event id 1002)

```powershell
$xpath = '*[System[Provider[@Name="Application Hang"] and EventID=1002]]'
Get-WinEvent -LogName Application -FilterXPath $xpath -MaxEvents 100 |
    Where-Object { $_.Message -match 'tapir' } |
    Select-Object -First 5 |
    Format-List TimeCreated, ProviderName, Id, Message
```

## Known pattern

A hung COM/UIA provider shows up as **APPCRASH in `combase.dll`**, not just an Application Hang; check `EventType=APPCRASH`, faulting module `combase.dll`, app `tapir.exe`, and the WER `Report.wer` beside the matching `AppCrash_tapir*` / `AppHang_tapir*` report directory.
