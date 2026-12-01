<#
.SYNOPSIS
    ESP32-S3 网络收音机 —— 烧录后验收测试脚本

.DESCRIPTION
    自动完成「固件完整性校验 → (可选)烧录 → 芯片识别 → 串口启动日志断言 → 人工检查清单」，
    最后输出 Markdown 验收报告与退出码（0=通过，1=不通过）。

    自动判定的项目：
      1. merged.bin 存在且 SHA256 与交付版本一致
      2. esptool 能识别到 ESP32-S3、Flash 为 16MB
      3. 串口日志出现 stations: 1635
      4. 串口日志出现 WiFi 连接成功，或进入配网热点
      5. 串口日志出现音频解码信息
      6. 无 panic / Guru Meditation / 反复重启

    人工确认的项目（-NonInteractive 时标记为 SKIP）：
      背光画面、配色、音量旋钮、选台、分组、繁体字、断电记忆、音质

.PARAMETER Port
    串口号，如 COM3。不填则自动查找（优先 COM3，其次名称含 USB 串行的端口）。

.PARAMETER Flash
    测试前先烧录 build\ESP32S3_WebRadio.ino.merged.bin。
    注意：整片镜像会覆盖 NVS，烧录后需重新配网（WiFi 与音量记忆会清空）。

.PARAMETER WatchSeconds
    串口日志采集时长，默认 30 秒。

.PARAMETER NonInteractive
    跳过人工检查清单，只做自动项。

.EXAMPLE
    .\验收测试.ps1

.EXAMPLE
    .\验收测试.ps1 -Port COM3 -Flash

.EXAMPLE
    .\验收测试.ps1 -NonInteractive -WatchSeconds 40
#>

param(
    [string]$Port = "",
    [int]$Baud = 115200,
    [switch]$Flash,
    [int]$WatchSeconds = 30,
    [switch]$NonInteractive
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$BinDir = Join-Path $Root "build"
$Merged = Join-Path $BinDir "ESP32S3_WebRadio.ino.merged.bin"
$AppBin = Join-Path $BinDir "ESP32S3_WebRadio.ino.bin"
$ExpectedMergedSha = "A97CA59D1B22AA915719C37C783B7A6408D870E1782521B342896FCE474F2221"
$ExpectedAppSha = "1831B7DFEAF9709A3CD5F461156A36ABE49AE5801D60BC5D3F140C851AC4B4E9"
$Results = New-Object System.Collections.ArrayList
$SerialLog = ""
$MacText = "-"
$ChipText = "-"

function Say($msg, $color = "Gray") { Write-Host $msg -ForegroundColor $color }
function Step($msg) { Write-Host ""; Write-Host "== $msg ==" -ForegroundColor Cyan }
function Add-Result($name, $pass, $detail) {
    [void]$Results.Add([pscustomobject]@{ Name = $name; Pass = $pass; Detail = $detail })
    if ($pass -eq $true)  { Write-Host ("  [PASS] {0}  {1}" -f $name, $detail) -ForegroundColor Green }
    elseif ($pass -eq $false) { Write-Host ("  [FAIL] {0}  {1}" -f $name, $detail) -ForegroundColor Red }
    else { Write-Host ("  [SKIP] {0}  {1}" -f $name, $detail) -ForegroundColor Yellow }
}

function Find-Esptool {
    $base = Join-Path $env:LOCALAPPDATA "Arduino15\packages\esp32\tools\esptool_py"
    if (Test-Path $base) {
        $f = Get-ChildItem $base -Recurse -Filter "esptool.exe" -ErrorAction SilentlyContinue |
             Sort-Object FullName -Descending | Select-Object -First 1
        if ($f) { return $f.FullName }
    }
    $cmd = Get-Command esptool.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return $null
}

function Find-Port {
    $ports = [System.IO.Ports.SerialPort]::GetPortNames()
    if ($ports -contains "COM3") { return "COM3" }
    if ($ports.Count -gt 0) {
        try {
            $usb = Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue |
                   Where-Object { $_.Name -match "\((COM\d+)\)" -and $_.Name -match "USB|CH34|CP210|FTDI" }
            if ($usb) {
                $m = [regex]::Match($usb[0].Name, "\((COM\d+)\)")
                if ($m.Success) { return $m.Groups[1].Value }
            }
        } catch { }
        return ($ports | Sort-Object { [int]($_ -replace "COM", "") })[-1]
    }
    # USB CDC 端口有时不出现在 .NET 列表里，改从注册表枚举
    try {
        $rk = Get-ItemProperty "HKLM:\HARDWARE\DEVICEMAP\SERIALCOMM" -ErrorAction Stop
        $coms = @($rk.PSObject.Properties | Where-Object { $_.Value -match "^COM\d+$" } | ForEach-Object { $_.Value })
        if ($coms.Count -gt 0) {
            if ($coms -contains "COM3") { return "COM3" }
            return ($coms | Sort-Object { [int]($_ -replace "COM", "") })[-1]
        }
    } catch { }
    return ""
}

function Invoke-Esp($esp, [string[]]$argList) {
    $out = & $esp @argList 2>&1 | Out-String
    return [pscustomobject]@{ Code = $LASTEXITCODE; Out = $out }
}

function Read-SerialLog([string]$com, [int]$seconds) {
    $sp = New-Object System.IO.Ports.SerialPort
    $sp.PortName = $com
    $sp.BaudRate = $Baud
    $sp.Parity = [System.IO.Ports.Parity]::None
    $sp.DataBits = 8
    $sp.StopBits = [System.IO.Ports.StopBits]::One
    $sp.DtrEnable = $true
    $sp.RtsEnable = $false
    $sp.ReadTimeout = 500
    $sp.Open()
    $all = New-Object System.Text.StringBuilder
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.Elapsed.TotalSeconds -lt $seconds) {
        try {
            $chunk = $sp.ReadExisting()
            if ($chunk -and $chunk.Length -gt 0) {
                [void]$all.Append($chunk)
                Write-Host $chunk -NoNewline
            }
        } catch { }
        Start-Sleep -Milliseconds 100
    }
    $sp.Close()
    $sp.Dispose()
    return $all.ToString()
}

Write-Host "ESP32-S3 网络收音机 · 烧录后验收测试" -ForegroundColor White
Write-Host ("工程目录: {0}" -f $Root) -ForegroundColor DarkGray
Write-Host ("时间: {0}" -f (Get-Date -Format "yyyy-MM-dd HH:mm:ss")) -ForegroundColor DarkGray

# ---------------- 1. 固件文件校验 ----------------
Step "1/5 固件文件完整性"
if (Test-Path $Merged) {
    $len = (Get-Item $Merged).Length
    if ($len -gt 4MB) { Add-Result "merged.bin 存在且大小正常" $true ("{0:N0} 字节" -f $len) }
    else { Add-Result "merged.bin 存在且大小正常" $false ("仅 {0:N0} 字节" -f $len) }

    $sha = (Get-FileHash $Merged -Algorithm SHA256).Hash
    if ($sha -eq $ExpectedMergedSha) { Add-Result "merged.bin 哈希匹配交付版本" $true "SHA256 一致" }
    else { Add-Result "merged.bin 哈希匹配交付版本" $false ("实际 {0}，预期 {1}" -f $sha, $ExpectedMergedSha) }
} else {
    Add-Result "merged.bin 存在且大小正常" $false "未找到 $Merged"
}

if (Test-Path $AppBin) {
    $sha2 = (Get-FileHash $AppBin -Algorithm SHA256).Hash
    if ($sha2 -eq $ExpectedAppSha) { Add-Result "应用固件哈希匹配交付版本" $true "SHA256 一致" }
    else { Add-Result "应用固件哈希匹配交付版本" $false ("实际 {0}" -f $sha2) }
} else {
    Add-Result "应用固件哈希匹配交付版本" $false "未找到 $AppBin"
}

# ---------------- 2. 环境准备 ----------------
Step "2/5 串口与工具"
$esp = Find-Esptool
if ($esp) { Add-Result "找到 esptool" $true $esp }
else {
    Add-Result "找到 esptool" $false "未找到 esptool.exe，请检查 Arduino ESP32 支持包"
    Write-Host "无法继续，退出。" -ForegroundColor Red
    exit 1
}

if ([string]::IsNullOrWhiteSpace($Port)) { $Port = Find-Port }
if ([string]::IsNullOrWhiteSpace($Port)) {
    Add-Result "找到可用串口" $false "未检测到串口"
    Say "当前系统识别到的串口 / 串行设备：" "Yellow"
    $devs = @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue |
              Where-Object { $_.Name -match "COM\d+|USB 串行设备|USB Serial" })
    if ($devs.Count -gt 0) { $devs | ForEach-Object { Write-Host ("  - " + $_.Name) } }
    else { Write-Host "  （无）" }
    Say "请检查：① 用能传数据的 USB 线；② 接板子的 USB 口（不是 UART 口）；③ 或手动指定 -Port COM3" "Yellow"
    exit 1
}
Add-Result "找到可用串口" $true $Port

# 端口被占用时直接提示退出，避免读不到日志
try {
    $probe = New-Object System.IO.Ports.SerialPort $Port, $Baud
    $probe.Open()
    $probe.Close()
    $probe.Dispose()
} catch {
    Add-Result "串口可打开" $false "被占用，请关闭 Arduino IDE 串口监视器后重试"
    exit 1
}
Add-Result "串口可打开" $true $Port

# ---------------- 3. 烧录（可选） ----------------
Step "3/5 烧录（可选）"
if ($Flash) {
    Say "写入整片镜像到 $Port ..." "Yellow"
    $r = Invoke-Esp $esp @("--chip","esp32s3","-p",$Port,"-b","921600","--after","hard-reset","write-flash","0x0",$Merged)
    if ($r.Code -eq 0 -and $r.Out -match "Hash of data verified") {
        Add-Result "烧录并校验通过" $true "merged.bin -> 0x0"
    } else {
        Add-Result "烧录并校验通过" $false "esptool 返回 $($r.Code)，请检查接线/端口"
    }
} else {
    Add-Result "烧录并校验通过" $null "未指定 -Flash，跳过烧录"
}

# ---------------- 4. 芯片识别 + 串口日志 ----------------
Step "4/5 芯片识别与启动日志"
$chip = Invoke-Esp $esp @("--chip","esp32s3","-p",$Port,"--after","no-reset","flash-id")
if ($chip.Code -eq 0) {
    $isS3 = $chip.Out -match "ESP32-S3"
    $is16 = $chip.Out -match "Detected flash size:\s*16MB"
    if ($isS3 -and $is16) { Add-Result "芯片与 Flash 识别" $true "ESP32-S3 / 16MB" }
    elseif ($isS3) { Add-Result "芯片与 Flash 识别" $false "识别到 ESP32-S3，但 Flash 不是 16MB" }
    else { Add-Result "芯片与 Flash 识别" $false "未识别为 ESP32-S3" }
    $macM = [regex]::Match($chip.Out, "MAC:\s*([0-9a-fA-F:]{17})")
    if ($macM.Success) { $MacText = $macM.Groups[1].Value }
    $ChipText = "ESP32-S3 / 16MB"
} else {
    Add-Result "芯片与 Flash 识别" $false "esptool flash-id 失败，请确认端口未被占用"
}

# 复位后采集启动日志
Say "复位设备并采集 $WatchSeconds 秒串口日志 ..." "Yellow"
[void](Invoke-Esp $esp @("--chip","esp32s3","-p",$Port,"--after","hard-reset","read-mac"))
Start-Sleep -Milliseconds 400
try {
    $SerialLog = Read-SerialLog $Port $WatchSeconds
} catch {
    Add-Result "串口日志采集" $false ("打开 {0} 失败：{1}" -f $Port, $_.Exception.Message)
}

if ($SerialLog.Length -gt 0) {
    Add-Result "串口日志采集" $true ("{0} 字符" -f $SerialLog.Length)
    if ($SerialLog -match "stations:\s*1635") { Add-Result "电台总数 1635" $true "日志匹配 stations: 1635" }
    else { Add-Result "电台总数 1635" $false "未在日志中找到 stations: 1635" }

    if ($SerialLog -match "\[wifi\] ok") { Add-Result "WiFi 连接成功" $true ([regex]::Match($SerialLog, "\[wifi\] ok:[^\r\n]*").Value) }
    elseif ($SerialLog -match "\[portal\]") { Add-Result "WiFi 连接成功" $false "未连上已知 WiFi，已进入配网热点（请配网后重测）" }
    else { Add-Result "WiFi 连接成功" $false "日志中无 WiFi 结果" }

    if ($SerialLog -match "\[audio\]") { Add-Result "音频流已开始解码" $true ([regex]::Match($SerialLog, "\[audio\][^\r\n]*").Value) }
    else { Add-Result "音频流已开始解码" $false "无 [audio] 日志，检查网络或电台可用性" }

    if ($SerialLog -match "Guru Meditation|abort\(\)|assert failed|panic") {
        Add-Result "无崩溃 / 断言" $false "检测到 panic 类日志"
    } else {
        Add-Result "无崩溃 / 断言" $true "未出现 panic"
    }

    $rst = [regex]::Matches($SerialLog, "rst:0x").Count
    if ($rst -le 2) { Add-Result "无反复重启" $true ("复位次数 {0}" -f $rst) }
    else { Add-Result "无反复重启" $false ("检测到 {0} 次复位，疑似重启循环" -f $rst) }
} else {
    Add-Result "串口日志采集" $false "没有收到任何日志（波特率/端口/CDC 设置不对）"
}

# ---------------- 5. 人工检查 ----------------
Step "5/5 人工检查清单"
$manual = @(
    @{ Name = "背光点亮，无花屏/偏移/翻转"; Hint = "上电 1 秒内亮屏，画面完整" },
    @{ Name = "纯黑底白字，无紫/蓝偏色"; Hint = "对比设计稿" },
    @{ Name = "旋转编码器可调音量，音量条变化"; Hint = "顺/逆时针各转几下" },
    @{ Name = "短按进入选台列表，旋转可翻台"; Hint = "快速旋转应加速" },
    @{ Name = "短按确认后能出声，长按可取消"; Hint = "确认后 3 秒内出声" },
    @{ Name = "播放界面长按可切换分组"; Hint = "港澳台 → 国内 → 国际 循环" },
    @{ Name = "港澳台台名显示繁体，无方块"; Hint = "如「臺北流行音樂」" },
    @{ Name = "断电重启后 WiFi/音量/电台保留"; Hint = "拔电 5 秒再上电" },
    @{ Name = "音量足够且无明显爆音"; Hint = "音量 21 时听感" }
)

if ($NonInteractive) {
    foreach ($m in $manual) { Add-Result $m.Name $null "未启用交互，需人工确认" }
} else {
    Say "请对着设备逐项确认，直接回车=通过，输入 n=不通过：" "Yellow"
    foreach ($m in $manual) {
        $ans = Read-Host ("  {0}（{1}）[Y/n]" -f $m.Name, $m.Hint)
        if ($ans -match "^[nN]") { Add-Result $m.Name $false "人工判定不通过" }
        else { Add-Result $m.Name $true "人工确认通过" }
    }
}

# ---------------- 汇总与报告 ----------------
$failed = @($Results | Where-Object { $_.Pass -eq $false })
$skipped = @($Results | Where-Object { $null -eq $_.Pass })
$passed = @($Results | Where-Object { $_.Pass -eq $true })
$verdict = "PASS"
if ($failed.Count -gt 0) { $verdict = "FAIL" }

Write-Host ""
Write-Host ("总计 {0} 项：通过 {1}，失败 {2}，跳过 {3}" -f $Results.Count, $passed.Count, $failed.Count, $skipped.Count) -ForegroundColor White
if ($verdict -eq "PASS") { Write-Host "验收结论：PASS" -ForegroundColor Green }
else { Write-Host "验收结论：FAIL" -ForegroundColor Red }

$stamp = Get-Date -Format "yyyyMMdd_HHmmss"
$report = Join-Path $Root ("验收报告_{0}.md" -f $stamp)
$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine("# ESP32-S3 网络收音机 · 验收报告")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("- 时间：$(Get-Date -Format "yyyy-MM-dd HH:mm:ss")")
[void]$sb.AppendLine("- 串口：$Port @ $Baud")
[void]$sb.AppendLine("- 芯片：$ChipText")
[void]$sb.AppendLine("- MAC：$MacText")
[void]$sb.AppendLine("- 镜像：merged.bin（$ExpectedMergedSha）")
[void]$sb.AppendLine("- 结论：**$verdict**")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("## 测试项")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("| # | 项目 | 结果 | 说明 |")
[void]$sb.AppendLine("|---|------|------|------|")
$i = 1
foreach ($r in $Results) {
    $mark = "SKIP"
    if ($r.Pass -eq $true) { $mark = "PASS" }
    elseif ($r.Pass -eq $false) { $mark = "FAIL" }
    [void]$sb.AppendLine(("| {0} | {1} | {2} | {3} |" -f $i, $r.Name, $mark, ($r.Detail -replace "\|", "/")))
    $i++
}
[void]$sb.AppendLine("")
[void]$sb.AppendLine("## 失败项")
[void]$sb.AppendLine("")
if ($failed.Count -eq 0) {
    [void]$sb.AppendLine("无。")
} else {
    foreach ($f in $failed) { [void]$sb.AppendLine("- $($f.Name)：$($f.Detail)") }
}
[void]$sb.AppendLine("")
[void]$sb.AppendLine("## 串口日志（节选）")
[void]$sb.AppendLine("")
[void]$sb.AppendLine('```')
$lines = $SerialLog -split "`r?`n"
$take = $lines
if ($lines.Count -gt 120) { $take = $lines[($lines.Count - 120)..($lines.Count - 1)] }
[void]$sb.AppendLine(($take -join "`n"))
[void]$sb.AppendLine('```')
[void]$sb.AppendLine("")
[void]$sb.AppendLine("---")
[void]$sb.AppendLine("开发者：杨东风　|　由 验收测试.ps1 自动生成")

[System.IO.File]::WriteAllText($report, $sb.ToString(), (New-Object System.Text.UTF8Encoding $true))
Write-Host ""
Write-Host ("验收报告已生成：{0}" -f $report) -ForegroundColor Cyan

if ($verdict -eq "PASS") { exit 0 } else { exit 1 }
