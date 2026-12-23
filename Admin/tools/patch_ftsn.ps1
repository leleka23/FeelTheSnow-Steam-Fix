param(
    [switch]$Restore,
    [switch]$Status,
    [switch]$Launch,
    [switch]$NoPause,
    [string]$Exe = '',
    # client-side smoothing of player positions: 0.05 (original) .. 1.0 (snap to server)
    [double]$Lerp = 0.4
)

$ErrorActionPreference = 'Stop'

# --- make Cyrillic text show up correctly in the console ---
try {
    [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
    $OutputEncoding = [Console]::OutputEncoding
} catch { }

$script:Version = '2.0'
$script:Root = Split-Path -Parent $PSScriptRoot

# =====================================================================
#  helpers
# =====================================================================

function Write-Banner {
    Write-Host ''
    Write-Host '============================================================' -ForegroundColor DarkCyan
    Write-Host ('   Feel The Snow  -  Co-op latency fix   (v' + $script:Version + ')') -ForegroundColor Cyan
    Write-Host '============================================================' -ForegroundColor DarkCyan
    Write-Host ''
}

function Write-Step([string]$t) { Write-Host ('   ' + $t) }
function Write-OK([string]$t)   { Write-Host ('   [ OK ] ' + $t) -ForegroundColor Green }
function Write-Warn([string]$t) { Write-Host ('   [!]    ' + $t) -ForegroundColor Yellow }
function Write-Err([string]$t)  { Write-Host ('   [X]    ' + $t) -ForegroundColor Red }

function Pause-Exit([int]$code) {
    if (-not $NoPause -and -not $Launch) {
        Write-Host ''
        Read-Host 'Нажмите Enter, чтобы закрыть окно'
    }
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

function Test-Bytes([object[]]$cur, [byte[]]$expected) {
    if ($cur.Length -ne $expected.Length) { return $false }
    for ($i = 0; $i -lt $expected.Length; $i++) {
        if ([byte]$cur[$i] -ne $expected[$i]) { return $false }
    }
    return $true
}

function Backup-File([string]$p) {
    if ((Test-Path -LiteralPath $p) -and -not (Test-Path -LiteralPath ($p + '.bak'))) {
        Copy-Item -LiteralPath $p -Destination ($p + '.bak') -Force
    }
}

# The game stores the smoothing factor as a double.  The patch sites point at
# the HIGH dword of that double, so we only need those 4 bytes.
function Get-LerpBytes([double]$v) {
    $b = [BitConverter]::GetBytes($v)
    return [byte[]]($b[4], $b[5], $b[6], $b[7])
}

function Get-LerpDouble([byte[]]$bytes, [int]$off) {
    if ($off -lt 4 -or ($off + 4) -gt $bytes.Length) { return -1.0 }
    $lo = [uint32][BitConverter]::ToUInt32($bytes, $off - 4)
    $hi = [uint32][BitConverter]::ToUInt32($bytes, $off)
    $bits = [int64]$hi
    $bits = $bits -shl 32
    $bits = $bits -bor [int64]$lo
    return [BitConverter]::Int64BitsToDouble($bits)
}

function Ensure-Writable([string]$exePath, [string]$extraArg) {
    if (Test-Writable $exePath) { return $true }
    if (-not (Test-Admin)) {
        Write-Warn 'Нужны права администратора — запрашиваю...'
        $a = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $PSCommandPath + '"'), '-Exe', ('"' + $exePath + '"'))
        if ($extraArg) { $a += $extraArg }
        Start-Process -FilePath 'powershell.exe' -ArgumentList $a -Verb RunAs
        exit 0
    }
    return $false
}

# =====================================================================
#  locating the game
# =====================================================================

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

function Resolve-GameExe {
    param([string]$Explicit)

    if ($Explicit) {
        $q = $Explicit.Trim().Trim('"')
        if (-not (Test-Path -LiteralPath $q)) { throw ('Файл не найден: ' + $q) }
        return (Resolve-Path -LiteralPath $q).Path
    }

    $cands = New-Object System.Collections.Generic.List[string]
    $cands.Add((Join-Path $script:Root 'Feel The Snow\FeelTheSnow.exe'))
    $cands.Add((Join-Path $script:Root 'FeelTheSnow.exe'))
    $cands.Add((Join-Path (Split-Path -Parent $script:Root) 'FeelTheSnow.exe'))
    foreach ($lib in (Get-SteamRoots)) {
        $cands.Add((Join-Path $lib 'steamapps\common\Feel The Snow\FeelTheSnow.exe'))
    }
    $cands.Add('C:\Program Files (x86)\Steam\steamapps\common\Feel The Snow\FeelTheSnow.exe')

    $found = @()
    foreach ($c in $cands) {
        if ($c -and (Test-Path -LiteralPath $c)) {
            $full = (Resolve-Path -LiteralPath $c).Path
            if ($found -notcontains $full) { $found += $full }
        }
    }

    if ($found.Count -eq 0) {
        Write-Warn 'Игра не найдена автоматически.'
        Write-Host ''
        Write-Host '   Перетащите файл  FeelTheSnow.exe  в это окно и нажмите Enter,'
        Write-Host '   либо вставьте полный путь к нему:'
        while ($true) {
            $ans = Read-Host '   Путь'
            $ans = $ans.Trim().Trim('"')
            if ($ans -and (Test-Path -LiteralPath $ans)) { return (Resolve-Path -LiteralPath $ans).Path }
            Write-Warn 'Не найдено. Попробуйте ещё раз.'
        }
    }

    if ($found.Count -eq 1) { return $found[0] }

    Write-Host '   Найдено несколько копий игры:'
    for ($i = 0; $i -lt $found.Count; $i++) {
        Write-Host ('     [{0}] {1}' -f ($i + 1), $found[$i])
    }
    while ($true) {
        $ans = Read-Host '   Выберите номер'
        if ($ans -match '^\d+$' -and [int]$ans -ge 1 -and [int]$ans -le $found.Count) {
            return $found[[int]$ans - 1]
        }
    }
}

# =====================================================================
#  the patch itself
#  offset in file | original bytes | patched bytes
# =====================================================================

$script:Patches = @(
    [pscustomobject]@{
        Name = 'Сервер: рассылка позиций каждый кадр (было ~3 Гц)'
        Off  = 0x95B98F
        Old  = [byte[]](0x0F, 0x82, 0xB2, 0x00, 0x00, 0x00)
        New  = [byte[]](0x90, 0x90, 0x90, 0x90, 0x90, 0x90)
        Kind = 'Exact'
    }
    [pscustomobject]@{
        Name = ('Клиент: сглаживание позиций 0.05 -> ' + $Lerp.ToString('0.00') + ' (X)')
        Off  = 0x8A9AD9
        Old  = [byte[]](0x99, 0x99, 0xA9, 0x3F)
        New  = (Get-LerpBytes $Lerp)
        Kind = 'Lerp'
    }
    [pscustomobject]@{
        Name = ('Клиент: сглаживание позиций 0.05 -> ' + $Lerp.ToString('0.00') + ' (Y)')
        Off  = 0x8A9FCD
        Old  = [byte[]](0x99, 0x99, 0xA9, 0x3F)
        New  = (Get-LerpBytes $Lerp)
        Kind = 'Lerp'
    }
)

function Get-PatchState([string]$exePath, $patches) {
    $bytes = [System.IO.File]::ReadAllBytes($exePath)
    $res = @()
    foreach ($p in $patches) {
        if (($p.Off + 4) -gt $bytes.Length) { $res += 'unknown'; continue }
        if ($p.Kind -eq 'Lerp') {
            $cur = Get-LerpDouble $bytes $p.Off
            if ([Math]::Abs($cur - 0.05) -lt 0.0001) { $res += 'original' }
            elseif ($cur -gt 0.05 -and $cur -le 1.5) { $res += 'patched' }
            else { $res += 'unknown' }
            continue
        }
        $cur = New-Object byte[] $p.Old.Length
        [Array]::Copy($bytes, $p.Off, $cur, 0, $p.Old.Length)
        if (Test-Bytes $cur $p.Old) { $res += 'original' }
        elseif (Test-Bytes $cur $p.New) { $res += 'patched' }
        else { $res += 'unknown' }
    }
    , $res
}

# =====================================================================
#  options.ini  (SleepMargin 10 -> 1)
# =====================================================================

function Get-SleepMargin([string]$gameDir) {
    $ini = Join-Path $gameDir 'options.ini'
    if (-not (Test-Path -LiteralPath $ini)) { return $null }
    $raw = [System.IO.File]::ReadAllText($ini)
    $m = [regex]::Match($raw, '(?im)^\s*SleepMargin\s*=\s*(\d+)')
    if ($m.Success) { return [int]$m.Groups[1].Value }
    return $null
}

function Set-SleepMarginOne([string]$gameDir) {
    $ini = Join-Path $gameDir 'options.ini'
    $enc = New-Object System.Text.UTF8Encoding($false)

    if (-not (Test-Path -LiteralPath $ini)) {
        [System.IO.File]::WriteAllText($ini, "[Windows]`r`nSleepMargin=1`r`n", $enc)
        return 'создан новый options.ini'
    }

    $lines = New-Object System.Collections.Generic.List[string]
    foreach ($l in [System.IO.File]::ReadAllLines($ini)) { $lines.Add($l) }

    $smIdx = -1
    $winIdx = -1
    for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($winIdx -lt 0 -and $lines[$i] -match '^\s*\[Windows\]\s*$') { $winIdx = $i }
        if ($smIdx -lt 0 -and $lines[$i] -match '^\s*SleepMargin\s*=') { $smIdx = $i }
    }

    if ($smIdx -ge 0) {
        $cur = 0
        if ($lines[$smIdx] -match '(\d+)') { $cur = [int]$Matches[1] }
        if ($cur -ge 1 -and $cur -le 2) { return ('уже ' + $cur) }
        Backup-File $ini
        $lines[$smIdx] = 'SleepMargin=1'
        [System.IO.File]::WriteAllLines($ini, $lines, $enc)
        return ($cur.ToString() + ' -> 1')
    }

    Backup-File $ini
    if ($winIdx -ge 0) {
        $lines.Insert($winIdx + 1, 'SleepMargin=1')
        [System.IO.File]::WriteAllLines($ini, $lines, $enc)
        return 'добавлен (10 -> 1)'
    }
    $lines.Add('[Windows]')
    $lines.Add('SleepMargin=1')
    [System.IO.File]::WriteAllLines($ini, $lines, $enc)
    return 'добавлен раздел [Windows]'
}

# =====================================================================
#  actions
# =====================================================================

function Invoke-Patch([string]$exePath) {
    $gameDir = Split-Path -Parent $exePath
    Write-Host '   Цель: ' -NoNewline
    Write-Host $exePath -ForegroundColor White
    Write-Host ''

    if (Get-Process -Name 'FeelTheSnow' -ErrorAction SilentlyContinue) {
        Write-Err 'Игра запущена. Закройте её и запустите этот файл снова.'
        Pause-Exit 1
    }

    if (-not (Ensure-Writable $exePath '')) {
        Write-Err 'Нет прав на запись в папку игры. Запустите от имени администратора.'
        Pause-Exit 1
    }

    $states = Get-PatchState $exePath $script:Patches
    if (@($states | Where-Object { $_ -eq 'unknown' }).Count -gt 0) {
        Write-Err 'Версия игры не совпадает с той, для которой сделан патч.'
        Write-Step 'Скорее всего игра обновилась. Ничего не изменено.'
        Pause-Exit 2
    }

    $bytes = [System.IO.File]::ReadAllBytes($exePath)
    $needWrite = $false
    for ($i = 0; $i -lt $script:Patches.Count; $i++) {
        $p = $script:Patches[$i]
        if ($states[$i] -eq 'original') { $needWrite = $true; continue }
        if ($p.Kind -eq 'Lerp') {
            $cur = Get-LerpDouble $bytes $p.Off
            if ([Math]::Abs($cur - $Lerp) -gt 0.0001) { $needWrite = $true }
        }
    }

    if (-not $needWrite) {
        Write-OK 'Патч уже установлен.'
        if (($states | Where-Object { $_ -eq 'patched' }).Count -eq $script:Patches.Count) {
            Write-Step ('Сглаживание сейчас: ' + $Lerp.ToString('0.00'))
        }
    }
    else {
        Backup-File $exePath
        for ($i = 0; $i -lt $script:Patches.Count; $i++) {
            $p = $script:Patches[$i]
            for ($j = 0; $j -lt $p.New.Length; $j++) { $bytes[$p.Off + $j] = $p.New[$j] }
        }
        [System.IO.File]::WriteAllBytes($exePath, $bytes)
        Write-Host ''
        foreach ($p in $script:Patches) { Write-OK $p.Name }
        Write-Host ''
        Write-OK 'Патч записан в exe. Рядом лежит резервная копия .bak.'
    }

    $sm = Set-SleepMarginOne $gameDir
    Write-OK ('SleepMargin: ' + $sm)

    Write-Host ''
    Write-Host '   Готово. Теперь запускайте игру через  "START.cmd"' -ForegroundColor Cyan
    Write-Host '   (он же включит предсказание) или обычным способом — патч уже внутри exe.' -ForegroundColor Cyan
    Write-Host ''
    Write-Host '   ВАЖНО: патч нужно поставить на ОБОИХ компьютерах.' -ForegroundColor Yellow
    Pause-Exit 0
}

function Invoke-Restore([string]$exePath) {
    $gameDir = Split-Path -Parent $exePath
    Write-Host '   Цель: ' -NoNewline
    Write-Host $exePath -ForegroundColor White
    Write-Host ''

    if (Get-Process -Name 'FeelTheSnow' -ErrorAction SilentlyContinue) {
        Write-Err 'Игра запущена. Закройте её и запустите этот файл снова.'
        Pause-Exit 1
    }

    $bak = $exePath + '.bak'
    if (-not (Test-Path -LiteralPath $bak)) {
        Write-Warn 'Резервной копии exe (.bak) нет — откатывать нечего.'
    }
    else {
        if (-not (Ensure-Writable $exePath '-Restore')) {
            Write-Err 'Нет прав на запись. Запустите от имени администратора.'
            Pause-Exit 1
        }
        Copy-Item -LiteralPath $bak -Destination $exePath -Force
        Write-OK 'Оригинальный exe восстановлен из .bak.'
    }

    $iniBak = Join-Path $gameDir 'options.ini.bak'
    if (Test-Path -LiteralPath $iniBak) {
        Copy-Item -LiteralPath $iniBak -Destination (Join-Path $gameDir 'options.ini') -Force
        Write-OK 'options.ini (SleepMargin) восстановлен.'
    }

    Write-Host ''
    Write-Host '   Игра снова в оригинальном состоянии.' -ForegroundColor Green
    Pause-Exit 0
}

function Invoke-Status([string]$exePath) {
    $gameDir = Split-Path -Parent $exePath
    Write-Host '   Цель: ' -NoNewline
    Write-Host $exePath -ForegroundColor White
    Write-Host ''

    $states = Get-PatchState $exePath $script:Patches
    $bytes = [System.IO.File]::ReadAllBytes($exePath)
    $bad = 0
    for ($i = 0; $i -lt $script:Patches.Count; $i++) {
        $p = $script:Patches[$i]
        $s = $states[$i]
        if ($s -eq 'patched') {
            if ($p.Kind -eq 'Lerp') {
                $cur = Get-LerpDouble $bytes $p.Off
                $side = if ($p.Name -match '\(X\)$') { 'X' } else { 'Y' }
                Write-OK ('Клиент: сглаживание ' + $cur.ToString('0.00') + ' (' + $side + ')  —  ПАТЧ ЕСТЬ')
            }
            else { Write-OK ($p.Name + '  —  ПАТЧ ЕСТЬ') }
        }
        elseif ($s -eq 'original') { Write-Warn ($p.Name + '  —  нет (оригинал)'); $bad++ }
        else { Write-Err ($p.Name + '  —  неизвестные байты'); $bad++ }
    }

    $sm = Get-SleepMargin $gameDir
    Write-Host ''
    if ($null -eq $sm) { Write-Warn 'SleepMargin: не задан (по умолчанию 10)' }
    elseif ($sm -le 2) { Write-OK ('SleepMargin: ' + $sm + '  —  оптимизация включена') }
    else { Write-Warn ('SleepMargin: ' + $sm + '  —  можно улучшить до 1') }

    Write-Host ''
    if ($bad -eq 0) { Write-OK 'ИТОГ: всё установлено, можно играть.' -ForegroundColor Green }
    else { Write-Warn 'ИТОГ: патч установлен не полностью. Запустите START.cmd ещё раз.' }
    Pause-Exit 0
}

function Invoke-Launch([string]$exePath) {
    $states = Get-PatchState $exePath $script:Patches
    if (@($states | Where-Object { $_ -ne 'patched' }).Count -gt 0) {
        Write-Warn 'Патч не установлен. Сначала запустите START.cmd.'
        Write-Step 'Игра запустится без фикса.'
        Start-Sleep -Seconds 3
    }

    Write-Host '   Запуск: ' -NoNewline
    Write-Host $exePath -ForegroundColor White
    Start-Process -FilePath $exePath -ArgumentList '-novb', '-sleepmargin', '1' `
        -WorkingDirectory (Split-Path -Parent $exePath) | Out-Null
    Write-OK 'Игра запущена (vsync off, SleepMargin 1).'
    exit 0
}

# =====================================================================
#  main
# =====================================================================

Write-Banner

if ($Lerp -lt 0.05 -or $Lerp -gt 1.0) {
    Write-Err ('Параметр -Lerp должен быть от 0.05 до 1.00 (сейчас ' + $Lerp + ')')
    Pause-Exit 2
}

try {
    $target = Resolve-GameExe $Exe
} catch {
    Write-Err $_.Exception.Message
    Pause-Exit 1
}

if ($Launch)  { Invoke-Launch  $target }
if ($Status)  { Invoke-Status  $target }
if ($Restore) { Invoke-Restore $target }
Invoke-Patch $target
