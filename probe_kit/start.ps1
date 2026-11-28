param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$LauncherArgs
)

$Kit = $PSScriptRoot
$env:GFN_SESSION_AUTH_DIR = Join-Path $Kit 'state'
$env:CLUNCHER_HTTP_TRACE_FILE = Join-Path $Kit 'state\http_trace.jsonl'
$env:N3350_PROBE = Join-Path $Kit 'stream_probe.exe'

$Python = Join-Path $Kit '..\tools\python\.venv\Scripts\python.exe'
if (-not (Test-Path $Python)) { $Python = 'python' }

$Subcommands = @('login', 'games', 'token-info', 'status', 'release', 'handoff', '--help', '-h')
$Prefix = @()
if ($LauncherArgs.Count -eq 0 -or $Subcommands -notcontains $LauncherArgs[0]) {
    $Prefix = @('run')
}

Set-Location $Kit
& $Python (Join-Path $Kit 'run_clauncher.py') @Prefix @LauncherArgs
exit $LASTEXITCODE
