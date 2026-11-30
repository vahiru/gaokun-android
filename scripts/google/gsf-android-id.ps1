#Requires -Version 5.1
<#
取出本机的 Google Services Framework Android ID —— 注册"未认证设备"要用它。
注意：这个 ID 是设备标识，与账号绑定，不要写进公开仓库。本脚本只打印，不落盘。

用法：
  .\gsf-android-id.ps1 [adb-serial]
  powershell -ExecutionPolicy Bypass -File .\gsf-android-id.ps1 [adb-serial]
#>

param(
    [Parameter(Position = 0)]
    [string]$Ser = $(if ($env:SER) { $env:SER } else { "gaokun3" })
)

$ErrorActionPreference = "Continue"

function Invoke-Adb {
    param([string[]]$Arguments)
    & adb -s $Ser @Arguments
}

function Invoke-AdbShell {
    param([string[]]$Arguments)
    & adb -s $Ser shell @Arguments
}

function Die {
    param([string]$Message)
    [Console]::Error.WriteLine("✗ $Message")
    exit 1
}

function Get-Uid {
    $out = (Invoke-AdbShell @("id", "-u") 2>$null) -join ""
    return $out.Trim()
}

# 1. 检查 adb 连接
$null = Invoke-AdbShell @("true") 2>$null
if ($LASTEXITCODE -ne 0) {
    Die "adb 连不上 $Ser"
}

# 2. 尝试 adb root
$null = Invoke-Adb @("root") 2>$null
if ((Get-Uid) -ne "0") {
    $null = Invoke-AdbShell @("setprop", "service.adb.root", "1") 2>$null
    $null = Invoke-Adb @("root") 2>$null
}

$Checkin = "/data/data/com.google.android.gms/shared_prefs/Checkin.xml"

# 3. 确定以 root 执行命令的方式
$UseSu = $false
if ((Get-Uid) -eq "0") {
    $UseSu = $false
} elseif ((((Invoke-AdbShell @("su -c 'id -u'") 2>$null) -join "").Trim()) -eq "0") {
    $UseSu = $true
} else {
    Die "需要 root。开发构建：adb root（本机要先 adb shell setprop service.adb.root 1 && adb root）；发布构建（ro.debuggable=0，B1）：装 ReSukiSU 管理器，给 Shell（com.android.shell）授 root 后重跑"
}

function Invoke-RootCmd {
    param([string]$Cmd)
    if ($UseSu) {
        & adb -s $Ser exec-out "su -c '$Cmd'"
    } else {
        & adb -s $Ser exec-out $Cmd
    }
}

# 4. 整份 XML 拿回本机、本机解析。只留在变量里，不落盘。
$XmlLines = Invoke-RootCmd "cat $Checkin 2>/dev/null"
$Xml = ($XmlLines -join "`n").Replace("`r", "")

$Id = ""
if ($Xml -match 'name="android_id"\s*>([0-9]+)<') {
    $Id = $Matches[1]
}

if ([string]::IsNullOrEmpty($Id)) {
    Write-Host "✗ 没读到 android_id。可能的原因："
    Write-Host "   * 还没登录 Google 账号，或 GMS 还没完成一次 checkin（联网后等几分钟）"
    Write-Host "   * 刚恢复出厂设置 —— checkin 之后 ID 会变，要重新登记"
    $LsOut = Invoke-RootCmd "ls $Checkin 2>&1"
    foreach ($line in $LsOut) {
        Write-Host ("   " + $line.Replace("`r", ""))
    }
    exit 1
}

$Last = ""
if ($Xml -match 'CheckinService_lastCheckinSuccessTime"\s+value="([0-9]+)"') {
    $Last = $Matches[1]
}

Write-Host "Android ID : $Id"
if (-not [string]::IsNullOrEmpty($Last)) {
    try {
        $dt = [DateTimeOffset]::FromUnixTimeMilliseconds([int64]$Last).ToLocalTime()
        Write-Host ("上次 checkin : " + $dt.ToString("yyyy-MM-dd HH:mm:ss zzz"))
    } catch {
        Write-Host "上次 checkin : $Last ms"
    }
}

Write-Host @"

去这里登记（用这台机器上登录的那个 Google 账号）：
    https://www.google.com/android/uncertified/

登记后一般几分钟到几小时生效；之后清一次 Play 商店数据再开：
    adb -s $Ser shell pm clear com.android.vending

⚠️ 恢复出厂设置 / 清 GMS 数据之后 ID 会变，要重新登记。
⚠️ 这只解决"设备未经 Play 保护机制认证"。**Play Integrity（银行类应用的强校验）
   仍然过不了** —— 那要求 bootloader 上锁 + Google 签名的系统，本机做不到。
"@
