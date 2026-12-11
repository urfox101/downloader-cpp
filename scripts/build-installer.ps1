#Requires -Version 5.1
<#
.SYNOPSIS
    建置 Downloader C++20 Windows x64 Inno Setup 安裝程式。
#>
param(
    [string]$AppVersion = "0.12.1",
    [string]$SrcDir = "",
    [string]$OutputDir = "",
    [string]$IsccPath = ""
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($SrcDir)) {
    $SrcDir = Join-Path $RepoRoot "build-release-win64"
}
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $RepoRoot "dist"
}

$PayloadDir = Get-Item -LiteralPath $SrcDir -ErrorAction SilentlyContinue
if (-not $PayloadDir -or -not $PayloadDir.PSIsContainer) {
    throw "找不到 Release 建置目錄：$SrcDir。請先建置 Release 執行檔，或以 -SrcDir 指定建置目錄。"
}
foreach ($Name in @("downloader-gui.exe", "dlx.exe", "dlxctl.exe", "downloader-host.exe")) {
    $Payload = Get-Item -LiteralPath (Join-Path $PayloadDir.FullName $Name) -ErrorAction SilentlyContinue
    if (-not $Payload -or $Payload.PSIsContainer -or $Payload.Length -eq 0) {
        throw "Release 建置目錄缺少執行檔：$Name"
    }
}

if ([string]::IsNullOrWhiteSpace($IsccPath)) {
    $IsccPath = @(
        (Get-Command ISCC.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source),
        "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe",
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
        "${env:ProgramFiles}\Inno Setup 6\ISCC.exe"
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } | Select-Object -First 1
}
if (-not $IsccPath -or -not (Test-Path -LiteralPath $IsccPath -PathType Leaf)) {
    throw "找不到 Inno Setup 6 (ISCC.exe)。請安裝 Inno Setup 6.5 或更新的 6.x 版本，或以 -IsccPath 指定編譯器。"
}

$Compiler = (Get-Item -LiteralPath $IsccPath).FullName
$OutputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
$IssPath = Join-Path $RepoRoot "installer\downloader-cpp.iss"
Write-Host "使用 $Compiler 建置安裝程式 (v$AppVersion, SrcDir=$($PayloadDir.FullName))..." -ForegroundColor Cyan
& $Compiler "/DAppVersion=$AppVersion" "/DSrcDir=$($PayloadDir.FullName)" "/O$OutputPath" $IssPath
if ($LASTEXITCODE -ne 0) {
    throw "ISCC 建置失敗，退出碼: $LASTEXITCODE"
}
Get-Item -LiteralPath (Join-Path $OutputPath "downloader-cpp-setup-windows-x64.exe")
