#Requires -Version 5.1
<#
读取本机的Google Services Framework Android ID，用于登记“未认证设备”。
注意：该ID是与账号绑定的设备标识，请勿写入公开仓库。本脚本仅打印至终端，不写入磁盘。

用法：
  powershell -ExecutionPolicy Bypass -File .\scripts\google\gsf-android-id.ps1 [adb-serial]
  .\scripts\google\gsf-android-id.ps1 [adb-serial]
#>

param(
    [Parameter(Position = 0)]
    [string]$Ser = $(if ($env:SER) { $env:SER } else { "" })
)

$ErrorActionPreference = "Continue"

function Die {
    param([string]$Message)
    [Console]::Error.WriteLine("错误：$Message")
    exit 1
}

if (-not (Get-Command adb -ErrorAction SilentlyContinue)) {
    Die "未找到adb，请先安装Android SDK Platform Tools并将其加入PATH"
}

$AdbPrefix = if ([string]::IsNullOrEmpty($Ser)) { @() } else { @("-s", $Ser) }
$AdbCmdText = if ([string]::IsNullOrEmpty($Ser)) { "adb" } else { "adb -s $Ser" }

function Invoke-Adb {
    param([string[]]$Arguments)
    & adb @AdbPrefix @Arguments
}

function Invoke-AdbShell {
    param([string[]]$Arguments)
    & adb @AdbPrefix shell @Arguments
}

function Get-Uid {
    $out = (Invoke-AdbShell @("id", "-u") 2>$null) -join ""
    return $out.Trim()
}

# 1. 检查adb连接
$ConnOut = Invoke-AdbShell @("true") 2>&1
if ($LASTEXITCODE -ne 0) {
    if ([string]::IsNullOrEmpty($Ser)) {
        [Console]::Error.WriteLine("错误：无法通过adb连接设备")
    } else {
        [Console]::Error.WriteLine("错误：无法通过adb连接设备（序列号：$Ser）")
    }
    foreach ($item in $ConnOut) {
        $line = $item.ToString().Replace("`r", "").Trim()
        if (-not [string]::IsNullOrEmpty($line)) {
            [Console]::Error.WriteLine("  $line")
        }
    }
    exit 1
}

# 2. 尝试adb root
$null = Invoke-Adb @("root") 2>$null
if ((Get-Uid) -ne "0") {
    $null = Invoke-AdbShell @("setprop", "service.adb.root", "1") 2>$null
    $null = Invoke-Adb @("root") 2>$null
}

$Checkin = "/data/data/com.google.android.gms/shared_prefs/Checkin.xml"

# 3. 确定以root权限执行命令的方式
$UseSu = $false
if ((Get-Uid) -eq "0") {
    $UseSu = $false
} elseif ((((Invoke-AdbShell @("su -c 'id -u'") 2>$null) -join "").Trim()) -eq "0") {
    $UseSu = $true
} else {
    Die "需要root权限。发布构建（ro.debuggable=0）：请先安装ReSukiSU管理器，为Shell（com.android.shell）授予root权限后重试；开发构建：请先执行adb root（或adb shell setprop service.adb.root 1 && adb root）"
}

function Invoke-RootCmd {
    param([string]$Cmd)
    if ($UseSu) {
        & adb @AdbPrefix exec-out "su -c '$Cmd'"
    } else {
        & adb @AdbPrefix exec-out $Cmd
    }
}

# 4. 整份XML读取至内存后在本机解析，不写入磁盘。
$XmlLines = Invoke-RootCmd "cat $Checkin 2>/dev/null"
$Xml = ($XmlLines -join "`n").Replace("`r", "")

$Id = ""
if ($Xml -match 'name="android_id"\s*>([0-9]+)<') {
    $Id = $Matches[1]
}

if ([string]::IsNullOrEmpty($Id)) {
    [Console]::Error.WriteLine("错误：无法读取android_id。可能的原因：")
    [Console]::Error.WriteLine("  - 尚未登录Google账号，或Google Play服务尚未完成首次checkin（联网后请等待数分钟）")
    [Console]::Error.WriteLine("  - 刚执行过恢复出厂设置，checkin完成后Android ID会变更，需重新登记")
    $LsOut = Invoke-RootCmd "ls $Checkin 2>&1"
    foreach ($line in $LsOut) {
        [Console]::Error.WriteLine("  " + $line.Replace("`r", ""))
    }
    exit 1
}

$Last = ""
if ($Xml -match 'CheckinService_lastCheckinSuccessTime"\s+value="([0-9]+)"') {
    $Last = $Matches[1]
}

Write-Host "Android ID：$Id"
if (-not [string]::IsNullOrEmpty($Last)) {
    try {
        $dt = [DateTimeOffset]::FromUnixTimeMilliseconds([int64]$Last).ToLocalTime()
        Write-Host ("上次checkin：" + $dt.ToString("yyyy-MM-dd HH:mm:ss zzz"))
    } catch {
        Write-Host "上次checkin：$Last ms"
    }
}

Write-Host @"

请使用该设备上登录的同一Google账号访问以下页面进行登记：
    https://www.google.com/android/uncertified/

登记后通常需数分钟至数小时生效；随后请清除Google Play商店的存储数据并重新打开：
    $AdbCmdText shell pm clear com.android.vending

注意：
  - 恢复出厂设置或清除Google Play服务数据后，Android ID会变更，需重新登记。
  - 该登记仅解决“此设备未经Play保护机制认证”提示；Play Integrity（部分银行和支付应用使用的强校验）要求锁定的bootloader与Google签名的系统，本设备无法满足。
"@
