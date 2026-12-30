param(
    [string]$GameDir = ""
)

$ErrorActionPreference = "Stop"
try {
    [Console]::OutputEncoding = [System.Text.Encoding]::UTF8
} catch { }

$ExeRel = "TrashJet\Binaries\Win64\TrashJet-Win64-Shipping.exe"
$KitDir = Split-Path -Parent $PSScriptRoot
$Payload = Join-Path (Join-Path (Join-Path $KitDir "payload") "TrashJet") "Binaries\Win64"

function Normalize-GameDir {
    param([string]$Path)
    if (-not $Path) { return $null }
    $p = $Path.Trim().Trim('"')
    $list = New-Object System.Collections.Generic.List[string]
    $cur = $p
    for ($i = 0; $i -lt 6; $i++) {
        if (-not $cur) { break }
        $list.Add($cur)
        $parent = Split-Path -Parent $cur
        if (-not $parent -or $parent -eq $cur) { break }
        $cur = $parent
    }
    foreach ($cand in $list) {
        $exe = Join-Path $cand $ExeRel
        if (Test-Path -LiteralPath $exe) { return $cand }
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
Write-Host "  ALL PASSENGERS BUCKLE UP Demo · 存档工具安装"
Write-Host "=============================================="
Write-Host ""

if (-not (Test-Path -LiteralPath $Payload)) {
    Write-Host "[错误] 找不到 payload 文件夹：$Payload"
    Write-Host "请确认已完整解压 TrashJetSaveKit 文件夹，不要单独移动安装.bat。"
    exit 1
}

$resolved = $null
if ($GameDir) {
    $resolved = Normalize-GameDir $GameDir
}

if (-not $resolved) {
    Write-Host "正在通过 Steam 注册表与库目录查找游戏……"
    $found = Find-SteamGame
    if ($found) { $resolved = $found }
}

if (-not $resolved) {
    Write-Host "未能自动找到游戏，请在弹出的窗口中选择游戏根目录……"
    $chosen = Select-GameDirByDialog
    if ($chosen) { $resolved = Normalize-GameDir $chosen }
}

if (-not $resolved) {
    Write-Host ""
    Write-Host "[未找到游戏] 请把游戏根目录（包含 TrashJet 文件夹，例如："
    Write-Host "  E:\steam\steamapps\common\ALL PASSENGERS BUCKLE UP Demo）"
    Write-Host "拖进本窗口或粘贴路径后按回车："
    $manual = Read-Host "游戏根目录"
    if ($manual) { $resolved = Normalize-GameDir $manual }
}

if (-not $resolved) {
    Write-Host "[失败] 无法定位游戏目录（需要找到 $ExeRel）。安装已取消。"
    exit 1
}

$win64 = Join-Path (Join-Path (Join-Path $resolved "TrashJet") "Binaries") "Win64"
Write-Host "游戏目录：$resolved"

$proc = Get-Process -Name "TrashJet-Win64-Shipping" -ErrorAction SilentlyContinue
if ($proc) {
    Write-Host "[错误] 检测到游戏正在运行，请先完全退出游戏后再安装。"
    exit 1
}

$existingDwm = Join-Path $win64 "dwmapi.dll"
$existingUe4ss = Join-Path $win64 "ue4ss"
$hasExisting = (Test-Path -LiteralPath $existingDwm) -or (Test-Path -LiteralPath $existingUe4ss)
if ($hasExisting) {
    $isOurs = $false
    if ((Test-Path -LiteralPath $existingDwm) -and (Test-Path -LiteralPath (Join-Path (Join-Path (Join-Path $existingUe4ss "Mods") "TrashJetSaveKit") "dlls"))) {
        $h1 = (Get-FileHash -LiteralPath $existingDwm -Algorithm SHA256).Hash
        $h2 = (Get-FileHash -LiteralPath (Join-Path $Payload "dwmapi.dll") -Algorithm SHA256).Hash
        if ($h1 -eq $h2) { $isOurs = $true }
    }
    if ($isOurs) {
        Write-Host "检测到已安装旧版存档工具，正在覆盖更新（存档不受影响）……"
        if (Test-Path -LiteralPath $existingUe4ss) { Remove-Item -LiteralPath $existingUe4ss -Recurse -Force }
        if (Test-Path -LiteralPath $existingDwm) { Remove-Item -LiteralPath $existingDwm -Force }
    } else {
        $stamp = Get-Date -Format "yyyyMMdd_HHmmss"
        $backupRoot = Join-Path (Join-Path $KitDir "backup") ("conflict_" + $stamp)
        New-Item -ItemType Directory -Force -Path $backupRoot | Out-Null
        if (Test-Path -LiteralPath $existingDwm) {
            Move-Item -LiteralPath $existingDwm -Destination (Join-Path $backupRoot "dwmapi.dll") -Force
        }
        if (Test-Path -LiteralPath $existingUe4ss) {
            Move-Item -LiteralPath $existingUe4ss -Destination (Join-Path $backupRoot "ue4ss") -Force
        }
        Write-Host "[提示] 游戏目录里原本已有其他 Mod/UE4SS 文件。"
        Write-Host "       为避免冲突，已把它们完整备份到："
        Write-Host "       $backupRoot"
        Write-Host "       如果之后想换回原来的 Mod，可把备份内容复制回：$win64"
    }
}

Write-Host "正在复制文件到游戏目录……"
Copy-Item -Path (Join-Path $Payload "*") -Destination $win64 -Recurse -Force

$modFolder = Join-Path (Join-Path (Join-Path $win64 "ue4ss") "Mods") "TrashJetSaveKit"
$kitDirTxt = Join-Path $modFolder "kit_dir.txt"
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($kitDirTxt, $KitDir, $utf8NoBom)

New-Item -ItemType Directory -Force -Path (Join-Path $KitDir "saves") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path (Join-Path $KitDir "saves") "backup") | Out-Null
[System.IO.File]::WriteAllText((Join-Path $KitDir "installed_game.txt"), $resolved, $utf8NoBom)

Write-Host ""
Write-Host "=============================================="
Write-Host "  安装完成！"
Write-Host "=============================================="
Write-Host "1. 通过 Steam 正常启动游戏（首次加载 Mod 可能多等几秒）。"
Write-Host "2. 进入航站楼大厅后，按 F5 打开/关闭存档面板（Esc 也可关闭面板）。"
Write-Host "3. 存档目录：$(Join-Path $KitDir 'saves')"
Write-Host "   - 8 个手动档 + 8 个自动档；手动档保存时可自定义备注名。"
Write-Host "   - 读档前会自动备份到 saves\backup（保留最近 20 份）。"
Write-Host "   - 只有房主能存读档；读档后大厅与物品进度会同步给房间内其他玩家。"
Write-Host "4. 迁移/分享：把整个 TrashJetSaveKit 文件夹复制走即可带走存档与工具。"
Write-Host "5. 卸载：双击 TrashJetSaveKit 里的 卸载.bat（存档会保留）。"
Write-Host ""
Write-Host "如遇问题，可查看日志：$(Join-Path $KitDir 'savekit.log')"
exit 0