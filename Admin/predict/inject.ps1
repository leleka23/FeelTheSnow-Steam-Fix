param(
    [switch]$All,
    [switch]$NoLaunch,
    [int[]]$ProcessId
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$dll  = Join-Path $here 'fst_predict.dll'
$inj  = Join-Path $here 'inject32.exe'

if (-not (Test-Path -LiteralPath $dll)) { Write-Host "DLL not found: $dll"; exit 1 }
if (-not (Test-Path -LiteralPath $inj)) { Write-Host "Injector not found: $inj"; exit 1 }

function Get-Games {
    @(Get-Process FeelTheSnow -ErrorAction SilentlyContinue)
}

$games = Get-Games
if (-not $games -and -not $NoLaunch) {
    $patch = Join-Path (Split-Path -Parent $here) 'tools\patch_ftsn.ps1'
    if (-not (Test-Path -LiteralPath $patch)) {
        Write-Host 'Feel The Snow is not running.'
        Write-Host 'Start the game first, then run this file again.'
        exit 1
    }
    Write-Host 'Starting patched Feel The Snow...'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $patch -Launch
    for ($i = 0; $i -lt 120; $i++) {
        Start-Sleep -Milliseconds 500
        $games = Get-Games
        if ($games) { break }
    }
}

if (-not $games) {
    Write-Host 'Feel The Snow process not found.'
    exit 1
}

# Wait until the window exists so the engine has mapped its modules.
for ($i = 0; $i -lt 120; $i++) {
    $ready = @($games | Where-Object { $_.MainWindowHandle -ne 0 })
    if ($ready.Count -gt 0) { break }
    Start-Sleep -Milliseconds 500
    $games = Get-Games
}

if ($ProcessId -and $ProcessId.Count -gt 0) {
    $targets = @($games | Where-Object { $ProcessId -contains $_.Id } | Sort-Object Id)
    if ($targets.Count -eq 0) {
        Write-Host 'The requested Feel The Snow process is not running.'
        exit 1
    }
} elseif ($All) {
    $targets = @($games | Sort-Object Id)
} else {
    $targets = @($games | Sort-Object StartTime -Descending | Select-Object -First 1)
}

$ok = 0
foreach ($g in $targets) {
    Write-Host ("Injecting into Feel The Snow (pid " + $g.Id + ")...")
    & $inj $g.Id $dll
    if ($LASTEXITCODE -eq 0) { $ok++ }
}

if ($ok -eq 0) {
    Write-Host 'Injection failed. Try running this file as administrator.'
    exit 1
}

Write-Host ''
Write-Host 'Done. The local player prediction is active.'
Write-Host 'The same file works on the host PC: there it switches itself off.'
exit 0
