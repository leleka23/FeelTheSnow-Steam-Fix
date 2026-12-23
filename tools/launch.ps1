param(
    [string]$Exe = '',
    [switch]$InjectOnly,
    [switch]$NoPause
)

# One-click launcher for Feel The Snow co-op fix.
#   1. If the game is already running -> inject the prediction module.
#   2. Otherwise check/apply the exe patches, start the game and inject.
# Host and client are handled by the same file: the module turns itself off
# on the host.

$ErrorActionPreference = 'Stop'

try {
    [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
    $OutputEncoding = [Console]::OutputEncoding
} catch { }

$script:Version     = '3.6'
$script:Root        = Split-Path -Parent $PSScriptRoot
$script:PatchPs1    = Join-Path $PSScriptRoot 'patch_ftsn.ps1'
$script:InjectPs1   = Join-Path $script:Root 'predict\inject.ps1'
$script:Dll         = Join-Path $script:Root 'predict\fst_predict.dll'
$script:Injector    = Join-Path $script:Root 'predict\inject32.exe'
$script:SupportedExeSize = 23651840
$script:RateOff     = 0x95B98F
$script:LerpOffX    = 0x8A9AD9
$script:LerpOffY    = 0x8A9FCD
$script:LerpWanted  = 0.40

function Write-Head {
    Write-Host ''
    Write-Host '============================================================' -ForegroundColor DarkCyan
    Write-Host ('   Feel The Snow  -  Co-op fix + prediction   (v' + $script:Version + ')') -ForegroundColor Cyan
    Write-Host '============================================================' -ForegroundColor DarkCyan
    Write-Host ''
}
function Say([string]$t)  { Write-Host ('   ' + $t) }
function Ok([string]$t)   { Write-Host ('   [ OK ] ' + $t) -ForegroundColor Green }
function Warn([string]$t) { Write-Host ('   [!]    ' + $t) -ForegroundColor Yellow }
function Bad([string]$t)  { Write-Host ('   [X]    ' + $t) -ForegroundColor Red }

function Fail([string]$t, [int]$code = 1) {
    Write-Host ''
    Bad $t
    Write-Host ''
    if (-not $NoPause) { Read-Host 'Нажмите Enter, чтобы закрыть окно' | Out-Null }
    exit $code
}

function Test-Admin {
    try {
        return ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    } catch { return $false }
}

function Test-Writable([string]$path) {
    try {
        $fs = [System.IO.File]::Open($path, 'Open', 'ReadWrite', 'None')
        $fs.Close()
        return $true
    } catch { return $false }
}

function Get-SteamRoots {
    $roots = New-Object System.Collections.Generic.List[string]
    $keys = @('HKCU:\Software\Valve\Steam', 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam', 'HKLM:\SOFTWARE\Valve\Steam')
    foreach ($k in $keys) {
        try {
            $p = Get-ItemProperty -Path $k -ErrorAction Stop
            foreach ($prop in @('SteamPath', 'InstallPath')) {
                $v = $p.$prop
                if ($v) { $roots.Add(($v -replace '/', '\')) }
            }
        } catch { }
    }
    $libs = New-Object System.Collections.Generic.List[string]
    foreach ($r in $roots) {
        if (Test-Path -LiteralPath $r) { $libs.Add($r) }
        $vdf = Join-Path $r 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf) {
            try {
                $txt = Get-Content -LiteralPath $vdf -Raw
                foreach ($m in [regex]::Matches($txt, '"path"\s+"([^"]+)"')) {
                    $libs.Add(($m.Groups[1].Value -replace '\\\\', '\'))
                }
            } catch { }
        }
    }
    return $libs
}

function Resolve-Game {
    if ($Exe) {
        $q = $Exe.Trim().Trim('"')
        if (-not (Test-Path -LiteralPath $q)) { Fail ('Файл игры не найден: ' + $q) }
        return (Resolve-Path -LiteralPath $q).Path
    }

    # The copy shipped next to this launcher wins: it is the tested build.
    # Also accept the "fix unpacked into the game folder" layouts.
    $localCands = @(
        (Join-Path $script:Root 'Feel The Snow\FeelTheSnow.exe'),
        (Join-Path $script:Root 'FeelTheSnow.exe'),
        (Join-Path (Split-Path -Parent $script:Root) 'FeelTheSnow.exe')
    )
    foreach ($local in $localCands) {
        if (Test-Path -LiteralPath $local) { return (Resolve-Path -LiteralPath $local).Path }
    }

    $cands = New-Object System.Collections.Generic.List[string]
    foreach ($lib in (Get-SteamRoots)) {
        $cands.Add((Join-Path $lib 'steamapps\common\Feel The Snow\FeelTheSnow.exe'))
    }
    $cands.Add('C:\Program Files (x86)\Steam\steamapps\common\Feel The Snow\FeelTheSnow.exe')

    foreach ($c in $cands) {
        if ($c -and (Test-Path -LiteralPath $c)) {
            return (Resolve-Path -LiteralPath $c).Path
        }
    }

    Warn 'Игра не найдена автоматически.'
    Write-Host ''
    Write-Host '   Перетащите файл FeelTheSnow.exe в это окно и нажмите Enter,'
    Write-Host '   либо вставьте полный путь к нему:'
    while ($true) {
        $ans = (Read-Host '   Путь').Trim().Trim('"')
        if ($ans -and (Test-Path -LiteralPath $ans)) { return (Resolve-Path -LiteralPath $ans).Path }
        Warn 'Не найдено. Попробуйте ещё раз.'
    }
}

function Get-LerpAt([byte[]]$b, [int]$off) {
    return [BitConverter]::Int64BitsToDouble([BitConverter]::ToInt64($b, $off - 4))
}

# Returns: 'patched' | 'original' | 'other' | 'unknown'
function Get-PatchState([string]$path) {
    try {
        $b = [System.IO.File]::ReadAllBytes($path)
    } catch {
        return 'unknown'
    }
    if (($script:RateOff + 6) -gt $b.Length) { return 'unknown' }

    $rate = New-Object byte[] 6
    [Array]::Copy($b, $script:RateOff, $rate, 0, 6)
    $ratePatched  = (($rate -join ',') -eq '144,144,144,144,144,144')
    $rateOriginal = (($rate -join ',') -eq '15,130,178,0,0,0')
    if (-not $ratePatched -and -not $rateOriginal) { return 'unknown' }

    $state = if ($ratePatched) { 'patched' } else { 'original' }
    foreach ($off in @($script:LerpOffX, $script:LerpOffY)) {
        if (($off + 4) -gt $b.Length) { return 'unknown' }
        $v = Get-LerpAt $b $off
        if ([Math]::Abs($v - 0.05) -lt 0.0001) {
            if ($state -eq 'patched') { $state = 'other' }
        } elseif ([Math]::Abs($v - $script:LerpWanted) -lt 0.0001) {
            # expected value
        } elseif ($v -gt 0.05 -and $v -le 1.5) {
            $state = 'other'
        } else {
            return 'unknown'
        }
    }
    return $state
}

function Get-GamePath($proc) {
    try { if ($proc.Path) { return $proc.Path } } catch { }
    try { return $proc.MainModule.FileName } catch { }
    return ''
}

# =====================================================================
#  main
# =====================================================================

Write-Head

if (-not (Test-Path -LiteralPath $script:Dll))     { Fail ('Не найден модуль: ' + $script:Dll) }
if (-not (Test-Path -LiteralPath $script:Injector)) { Fail ('Не найден инжектор: ' + $script:Injector) }

$games = @(Get-Process -Name 'FeelTheSnow' -ErrorAction SilentlyContinue)
if ($games.Count -gt 0) {
    Say ('Игра уже запущена (процессов: ' + $games.Count + ').')
    $valid = @()
    foreach ($g in $games) {
        $path = Get-GamePath $g
        if (-not $path) { Warn ('Не удалось определить файл процесса ' + $g.Id + ' — пропускаю.'); continue }
        $len = 0
        try { $len = (Get-Item -LiteralPath $path).Length } catch { }
        if ($len -ne $script:SupportedExeSize) {
            Warn ('Процесс ' + $g.Id + ' — другая версия игры (' + $len + ' байт). Пропускаю.')
            continue
        }
        $st = Get-PatchState $path
        if ($st -eq 'unknown') {
            Warn ('Процесс ' + $g.Id + ' — неизвестная версия exe. Пропускаю.')
            continue
        }
        if ($st -ne 'patched') {
            Warn ('Процесс ' + $g.Id + ' запущен без сетевого патча.')
            continue
        }
        $valid += $g
    }
    if ($valid.Count -eq 0) {
        Fail 'Запущенная игра не подходит: закройте её и запустите этот файл снова, чтобы он сам всё подготовил.'
    }

    if (-not (Test-Path -LiteralPath $script:InjectPs1)) { Fail ('Не найден скрипт: ' + $script:InjectPs1) }
    Say 'Внедряю предсказание в запущенную игру...'
    $ids = (@($valid | ForEach-Object { [int]$_.Id }) -join ',')
    & powershell -NoProfile -ExecutionPolicy Bypass -File $script:InjectPs1 -NoLaunch -ProcessId $ids
    if ($LASTEXITCODE -ne 0) {
        Fail 'Не удалось внедрить модуль. Закройте игру и запустите этот файл ещё раз (можно от имени администратора).'
    }
    Write-Host ''
    Ok 'Готово. Предсказание включено (на хосте оно отключается само).'
    Write-Host ''
    Start-Sleep -Seconds 3
    exit 0
}

if ($InjectOnly) {
    Fail 'Запущенная игра не найдена — некуда внедрять модуль.'
}

$target = Resolve-Game
Say ('Игра: ' + $target)

$len = 0
try { $len = (Get-Item -LiteralPath $target).Length } catch { }
if ($len -ne $script:SupportedExeSize) {
    Fail ('Версия FeelTheSnow.exe не совпадает с проверенной (размер ' + $len + ' вместо ' + $script:SupportedExeSize + '). Патч и предсказание не ставятся, чтобы не сломать игру.')
}

$state = Get-PatchState $target
if ($state -eq 'unknown') {
    Fail 'Версия exe не совпадает с той, для которой сделан патч. Ничего не изменено.'
}

if ($state -ne 'patched') {
    if (-not (Test-Writable $target)) {
        if (-not (Test-Admin)) {
            Warn 'Нужны права администратора для записи патча — запрашиваю...'
            $a = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $PSCommandPath + '"'), '-Exe', ('"' + $target + '"'))
            Start-Process -FilePath 'powershell.exe' -ArgumentList $a -Verb RunAs | Out-Null
            exit 0
        }
        Fail 'Нет прав на запись в папку игры. Запустите файл от имени администратора.'
    }

    Say 'Ставлю сетевые патчи (один раз, с резервной копией .bak)...'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $script:PatchPs1 -Exe $target -NoPause
    if ($LASTEXITCODE -ne 0) { Fail 'Не удалось поставить патч. Подробности выше.' }

    $state = Get-PatchState $target
    if ($state -ne 'patched') { Fail 'Патч не установился (проверьте сообщения выше).' }
    Ok 'Сетевые патчи установлены.'
} else {
    Ok 'Сетевые патчи уже стоят.'
}

Say 'Запускаю игру...'
Start-Process -FilePath $target -ArgumentList '-novb', '-sleepmargin', '1' `
    -WorkingDirectory (Split-Path -Parent $target) | Out-Null

$game = $null
for ($i = 0; $i -lt 240; $i++) {
    Start-Sleep -Milliseconds 250
    $list = @(Get-Process -Name 'FeelTheSnow' -ErrorAction SilentlyContinue)
    if ($list.Count -gt 0) {
        $ready = @($list | Where-Object { $_.MainWindowHandle -ne 0 })
        if ($ready.Count -gt 0) { $game = $ready[0]; break }
        if (-not $game) { $game = $list[0] }
    }
}
if (-not $game) {
    Fail 'Игра не запустилась за 60 секунд. Попробуйте открыть её вручную и запустить этот файл ещё раз.'
}
Ok ('Игра запущена (pid ' + $game.Id + ').')

Start-Sleep -Milliseconds 400
Say 'Внедряю предсказание...'
& powershell -NoProfile -ExecutionPolicy Bypass -File $script:InjectPs1 -All -NoLaunch
if ($LASTEXITCODE -ne 0) {
    Fail 'Игра запущена, но модуль не внедрился. Закройте игру и запустите файл ещё раз от имени администратора.'
}

Write-Host ''
Ok 'Готово. Предсказание активно — можно играть.'
Write-Host ''
Say 'Повторный запуск этого файла при уже открытой игре просто включает модуль ещё раз.'
Start-Sleep -Seconds 4
exit 0
