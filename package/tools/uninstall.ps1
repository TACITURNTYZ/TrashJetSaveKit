param(
    [string]$GameDir = ""
)

$ErrorActionPreference = "Stop"
try {
    [Console]::OutputEncoding = [System.Text.Encoding]::UTF8
} catch { }

$ExeRel = "TrashJet\Binaries\Win64\TrashJet-Win64-Shipping.exe"
$KitDir = Split-Path -Parent $PSScriptRoot
$PayloadDwm = Join-Path (Join-Path (Join-Path (Join-Path (Join-Path $KitDir "payload") "TrashJet") "Binaries") "Win64") "dwmapi.dll"

function Normalize-GameDir {
    param([string]$Path)
    if (-not $Path) { return $null }
    $p = $Path.Trim().Trim('"')
    $cur = $p
    for ($i = 0; $i -lt 6; $i++) {
        if (-not $cur) { break }
        if (Test-Path -LiteralPath (Join-Path $cur $ExeRel)) { return $cur }
        $parent = Split-Path -Parent $cur
        if (-not $parent -or $parent -eq $cur) { break }
        $cur = $parent
    }
    return $null
}

function Find-SteamGame {
    $roots = New-Object System.Collections.Generic.List[string]
    $regs = @(
        "HKCU:\Software\Valve\Steam",
        "HKLM:\SOFTWARE\WOW6432Node\Valve\Steam",
        "HKLM:\SOFTWARE\Valve\Steam"
    )
    foreach ($reg in $regs) {
        try {
            $item = Get-ItemProperty -Path $reg -ErrorAction Stop
            foreach ($name in @("SteamPath", "InstallPath")) {
                $v = $item.$name
                if ($v -and (Test-Path -LiteralPath $v)) {
                    $v = $v -replace '/', '\'
                    if (-not $roots.Contains($v)) { $roots.Add($v) }
                }
            }
        } catch { }
    }
    foreach ($d in @("C:\Program Files (x86)\Steam", "D:\Steam", "E:\Steam", "F:\Steam", "G:\Steam", "D:\Program Files (x86)\Steam", "E:\Program Files (x86)\Steam")) {
        if ((Test-Path -LiteralPath $d) -and -not $roots.Contains($d)) { $roots.Add($d) }
    }
    $libs = New-Object System.Collections.Generic.List[string]
    foreach ($r in $roots) {
        if (-not $libs.Contains($r)) { $libs.Add($r) }
        $vdflist = @(
            (Join-Path (Join-Path $r "steamapps") "libraryfolders.vdf"),
            (Join-Path (Join-Path $r "config") "libraryfolders.vdf")
        )
        foreach ($vdf in $vdflist) {
            if (Test-Path -LiteralPath $vdf) {
                try {
                    $txt = Get-Content -LiteralPath $vdf -Raw -ErrorAction Stop
                    $ms = [regex]::Matches($txt, '"path"\s+"([^"]+)"')
                    foreach ($m in $ms) {
                        $lp = $m.Groups[1].Value -replace '\\\\', '\'
                        if ($lp -and (Test-Path -LiteralPath $lp) -and -not $libs.Contains($lp)) { $libs.Add($lp) }
                    }
                } catch { }
            }
        }
    }
    foreach ($l in $libs) {
        $g = Join-Path (Join-Path (Join-Path $l "steamapps") "common") "ALL PASSENGERS BUCKLE UP Demo"
        if (Test-Path -LiteralPath (Join-Path $g $ExeRel)) { return $g }
    }
    return $null
}

function Select-GameDirByDialog {
    try {
        Add-Type -AssemblyName System.Windows.Forms
        $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
        $dlg.Description = "请选择游戏根目录：ALL PASSENGERS BUCKLE UP Demo（里面应有 TrashJet 文件夹）"
        $dlg.ShowNewFolderButton = $false
        if ($dlg.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) {
            return $dlg.SelectedPath
        }
    } catch { }
    return $null
}

Write-Host "=============================================="
Write-Host "  ALL PASSENGERS BUCKLE UP Demo · 存档工具卸载"
Write-Host "=============================================="
Write-Host ""

$resolved = $null
if ($GameDir) { $resolved = Normalize-GameDir $GameDir }

if (-not $resolved) {
    $recordFile = Join-Path $KitDir "installed_game.txt"
    if (Test-Path -LiteralPath $recordFile) {
        try {
            $rec = Get-Content -LiteralPath $recordFile -Raw -ErrorAction Stop
            $resolved = Normalize-GameDir $rec
        } catch { }
    }
}
if (-not $resolved) { $resolved = Find-SteamGame }
if (-not $resolved) {
    Write-Host "未能自动找到游戏，请在弹出的窗口中选择游戏根目录……"
    $chosen = Select-GameDirByDialog
    if ($chosen) { $resolved = Normalize-GameDir $chosen }
}
if (-not $resolved) {
    Write-Host "[失败] 无法定位游戏目录，卸载已取消。可手动删除游戏 Win64 目录下的 dwmapi.dll 与 ue4ss 文件夹。"
    exit 1
}

$proc = Get-Process -Name "TrashJet-Win64-Shipping" -ErrorAction SilentlyContinue
if ($proc) {
    Write-Host "[错误] 检测到游戏正在运行，请先完全退出游戏后再卸载。"
    exit 1
}

$win64 = Join-Path (Join-Path (Join-Path $resolved "TrashJet") "Binaries") "Win64"
Write-Host "游戏目录：$resolved"

$dwm = Join-Path $win64 "dwmapi.dll"
$ue4ss = Join-Path $win64 "ue4ss"
$modFolder = Join-Path (Join-Path (Join-Path $ue4ss "Mods") "TrashJetSaveKit") "dlls"

$removedAnything = $false

if (Test-Path -LiteralPath $dwm) {
    $ours = $false
    if (Test-Path -LiteralPath $PayloadDwm) {
        $h1 = (Get-FileHash -LiteralPath $dwm -Algorithm SHA256).Hash
        $h2 = (Get-FileHash -LiteralPath $PayloadDwm -Algorithm SHA256).Hash
        if ($h1 -eq $h2) { $ours = $true }
    }
    if ($ours) {
        Remove-Item -LiteralPath $dwm -Force
        Write-Host "已删除：dwmapi.dll"
        $removedAnything = $true
    } else {
        Write-Host "[提示] $dwm 不是本工具安装的文件，已保留不动。"
    }
}

if (Test-Path -LiteralPath $ue4ss) {
    $modsTxt = Join-Path (Join-Path $ue4ss "Mods") "mods.txt"
    $onlyOurs = $false
    if (Test-Path -LiteralPath $modsTxt) {
        $lines = Get-Content -LiteralPath $modsTxt -ErrorAction SilentlyContinue
        $other = $false
        foreach ($ln in $lines) {
            $t = $ln.Trim()
            if (-not $t) { continue }
            if ($t.StartsWith(";")) { continue }
            if (-not $t.StartsWith("TrashJetSaveKit")) { $other = $true }
        }
        if (-not $other) { $onlyOurs = $true }
    }
    # 如果目录里没有其它 Mod 文件夹（只有共享/我们的），可以整体删除 ue4ss
    if ($onlyOurs) {
        Remove-Item -LiteralPath $ue4ss -Recurse -Force
        Write-Host "已删除：ue4ss 文件夹（仅包含本工具）"
        $removedAnything = $true
    } else {
        if (Test-Path -LiteralPath (Join-Path (Join-Path $ue4ss "Mods") "TrashJetSaveKit")) {
            Remove-Item -LiteralPath (Join-Path (Join-Path $ue4ss "Mods") "TrashJetSaveKit") -Recurse -Force
            Write-Host "已删除：ue4ss\Mods\TrashJetSaveKit（检测到 ue4ss 里还有其它 Mod，已保留 ue4ss 其余内容）"
            $removedAnything = $true
        }
        Write-Host "[提示] ue4ss 文件夹中还有其它 Mod，未整体删除。"
    }
}

$recordFile = Join-Path $KitDir "installed_game.txt"
if (Test-Path -LiteralPath $recordFile) { Remove-Item -LiteralPath $recordFile -Force }

Write-Host ""
if ($removedAnything) {
    Write-Host "卸载完成。游戏目录已恢复原状。"
} else {
    Write-Host "没有找到本工具安装的文件（可能已经卸载过）。"
}
Write-Host "你的存档仍然保留在：$(Join-Path $KitDir 'saves')"
Write-Host "如果安装时备份过其它 Mod，备份位于：$(Join-Path $KitDir 'backup')"
Write-Host "如需换回原来的 Mod，可把对应备份文件夹里的内容复制回：$win64"
exit 0