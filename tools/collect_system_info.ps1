# Zbiera dane systemowe do jednego pliku tekstowego dla testow live.
# Uzycie: powershell -NoProfile -ExecutionPolicy Bypass -File tools\collect_system_info.ps1
$root = 'C:\Users\Laptop\Desktop\Kestrel'
$outDir = Join-Path $root ('captures\system_info_' + (Get-Date -Format 'yyyyMMdd_HHmmss'))
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$out = Join-Path $outDir 'system.txt'
$lines = New-Object System.Collections.Generic.List[string]
function Add-Section([string]$name, [scriptblock]$body) {
    $lines.Add("=== $name ===")
    try { $lines.Add(($body.Invoke() | Out-String -Width 200)) }
    catch { $lines.Add("BLAD: $($_.Exception.Message)") }
}
Add-Section 'DATA' { Get-Date -Format 'o' }
Add-Section 'WINDOWS' { Get-CimInstance Win32_OperatingSystem | Select-Object Caption, Version, BuildNumber, OSArchitecture, LastBootUpTime }
Add-Section 'CPU' { Get-CimInstance Win32_Processor | Select-Object Name, Manufacturer, NumberOfCores, NumberOfLogicalProcessors, MaxClockSpeed, CurrentClockSpeed }
Add-Section 'GPU' { Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion, DriverDate, VideoProcessor }
Add-Section 'POWER_PLAN' { powercfg /getactivescheme }
Add-Section 'BATTERY' {
    $b = Get-CimInstance Win32_Battery -ErrorAction SilentlyContinue
    if ($b) { $b | Select-Object Name, BatteryStatus, EstimatedChargeRemaining }
    else { 'brak baterii (zasilacz?)' }
}
Add-Section 'THERMAL' {
    Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature -ErrorAction SilentlyContinue |
        Select-Object InstanceName, CurrentTemperature
}
Add-Section 'INTERRUPT_DPC' {
    Get-Counter -Counter '\Processor(_Total)\% Interrupt Time','\Processor(_Total)\% DPC Time' `
        -SampleInterval 1 -MaxSamples 3 -ErrorAction SilentlyContinue |
        ForEach-Object { $_.CounterSamples | ForEach-Object { "$($_.Path)=$([math]::Round($_.CookedValue,2))" } }
}
Add-Section 'ACTIVE_WINDOWS' {
    Get-Process | Where-Object { $_.MainWindowTitle -ne '' } |
        Select-Object ProcessName, Id, MainWindowTitle, CPU, WorkingSet64
}
Add-Section 'SCREENSHOT_HINT' {
    'Zrob recznie zrzut ekranu taskmgr (Wydajność -> CPU) i ustawien zasilania Windows.'
    'Zapisz je w tym samym folderze obok system.txt.'
}
[System.IO.File]::WriteAllLines($out, $lines, [System.Text.UTF8Encoding]::new($false))
Write-Host "Zapisano: $out"
