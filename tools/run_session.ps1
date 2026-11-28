param(
    [ValidateSet('kobuz', 'rust', 'both')]
    [string]$Client = 'kobuz',
    [int]$Seconds = 30,
    [string]$OutDir = 'captures\auto',
    [switch]$Reuse,
    [int]$ReuseSeconds = 120,
    [switch]$Play,
    [switch]$FreeTier,
    [switch]$NoRustTrace,
    [int]$MaxAttempts = 4
)

# Jedna komenda: token -> kolejka -> handoff -> klient. Zadnych powrotow
# do agenta w trakcie, bo opoznienie AI zabija seat.
# 'Stop' przerylby potok przy pierwszym eprintln! z binarki Rust.
$ErrorActionPreference = 'Continue'
$root = 'C:\Users\Laptop\Desktop\Kestrel'
$toolsState = Join-Path $root 'tools\clauncher\state'
$probeState = Join-Path $root 'probe_kit\state'
$appDataAuth = 'C:\Users\Laptop\AppData\Local\gfn_launcher\auth'
$rustHelper = 'C:\Users\Laptop\Desktop\N3350Now\tools\python\gfn-session-kit\helper.py'
$rustBinary = 'C:\Users\Laptop\Desktop\N3350Now\target\release\stream_probe.exe'
$handoff = Join-Path $toolsState 'handoff.json'

function Stamp([string]$message) {
    Write-Host ("[{0}] {1}" -f (Get-Date -Format 'HH:mm:ss'), $message)
}

# Sciezka musi byc bezwzgledna: ponizej robimy Push-Location do probe_kit.
$OutDir = [System.IO.Path]::GetFullPath((Join-Path $root $OutDir))
if (-not (Test-Path -LiteralPath $OutDir)) {
    New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
}

# 0. Wznowienie. gfn-session-kit uzywa resume_max_age_s=1800 (30 min), ale
# seat streamowy wygasa znacznie szybciej - zmierzone okno to ok. 5 min.
# Jesli handoff jest swiezy, podlaczamy sie do utraconej sesji bez nowej
# kolejki i bez odswiezania tokenu (token w handoffie jest wazny).
$reuseFresh = $false
if ($Reuse -and (Test-Path -LiteralPath $handoff)) {
    $ageSeconds = ((Get-Date) - (Get-Item -LiteralPath $handoff).LastWriteTime).TotalSeconds
    if ($ageSeconds -le $ReuseSeconds) {
        Stamp ("uzywam swiezego handoffu (wiek {0:N0} s)" -f $ageSeconds)
        $reuseFresh = $true
    } else {
        Stamp ("handoff za stary ({0:N0} s) - tworze nowa sesje" -f $ageSeconds)
    }
}

if (-not $reuseFresh) {
# 1. Ciche odswiezenie tokenu (client_token z konta Rust).
Stamp 'odswiezam token'
$env:GFN_SESSION_AUTH_DIR = $appDataAuth
$refresh = '{"cmd":"ensure_token","args":{"interactive":false}}' |
    python $rustHelper 2>$null
if ($LASTEXITCODE -ne 0 -or $refresh -notmatch '"ok"\s*:\s*true') {
    throw "Ciche odswiezenie tokenu nie udalo sie: $refresh"
}
foreach ($name in @('token.json', 'device.json')) {
    Copy-Item -LiteralPath (Join-Path $appDataAuth $name) `
              -Destination (Join-Path $toolsState $name) -Force
    Copy-Item -LiteralPath (Join-Path $appDataAuth $name) `
              -Destination (Join-Path $probeState $name) -Force
}
Stamp 'token OK'

# 2. Kolejka + reklamy + RESUME + handoff. Martwe seaty sa wykrywane szybko,
# wiec mozna bezpiecznie powtarzac proby w jednym biegu (bez AI w petli).
$env:GFN_SESSION_AUTH_DIR = $toolsState
$gotHandoff = $false
for ($attempt = 1; $attempt -le $MaxAttempts -and -not $gotHandoff; ++$attempt) {
    Stamp "tworze seat / kolejka (proba $attempt/$MaxAttempts)"
    & python (Join-Path $root 'tools\run_clauncher.py') run --game endfield --seconds 120 --no-launch
    if ($LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath $handoff)) {
        $gotHandoff = $true
        break
    }
    # RESUME tego wlasnie utworzonego seatu (session.json zapisywany od razu).
    Stamp 'kolejka nie wydala seatu - probuje RESUME'
    & python (Join-Path $root 'tools\run_clauncher.py') resume
    if ($LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath $handoff)) {
        $gotHandoff = $true
        break
    }
    if ($attempt -lt $MaxAttempts) { Start-Sleep -Seconds 3 }
}
if (-not $gotHandoff) { throw 'Nie udalo sie uzyskac handoffu (kolejka/token/resume)' }
Stamp 'handoff gotowy, uruchamiam klienta'
}

# 3. Natychmiastowe uruchomienie wlasciwego klienta.
if ($Client -in @('kobuz', 'both')) {
    $video = Join-Path $OutDir 'kobuz.264'
    if ($Play) {
        $playArgs = @('--play', $handoff, $Seconds)
        if ($FreeTier) { $playArgs += '--free-tier' }
        & (Join-Path $root 'build\src\kobuz.exe') @playArgs 2>&1 |
            Tee-Object (Join-Path $OutDir 'kobuz.log')
    } else {
        & (Join-Path $root 'build\src\kobuz.exe') --stream $handoff $Seconds $video 2>&1 |
            Tee-Object (Join-Path $OutDir 'kobuz.log')
    }
    Stamp "kobuz zakonczony (rc=$LASTEXITCODE)"
}

if ($Client -in @('rust', 'both')) {
    $log = Join-Path $OutDir 'rust_probe.log'
    $env:GFN_SESSION_AUTH_DIR = $probeState
    if ($NoRustTrace) {
        Remove-Item Env:OPENNOW_NVST_TRACE -ErrorAction SilentlyContinue
    } else {
        $env:OPENNOW_NVST_TRACE = '1'
    }
    $handoffText = Get-Content -LiteralPath $handoff -Raw
    Push-Location (Join-Path $root 'probe_kit')
    try {
        $handoffText | & $rustBinary --attach --game 107057914 --seconds $Seconds 2>&1 |
            Tee-Object $log
    } finally {
        Pop-Location
    }
    Stamp "rust probe zakonczony (rc=$LASTEXITCODE)"
}
