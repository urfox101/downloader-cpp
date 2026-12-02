#Requires -Version 7.0
param(
    [Parameter(Mandatory)][string]$Installer,
    [Parameter(Mandatory)][string]$OutputDir
)

$ErrorActionPreference = 'Stop'
if (-not $IsWindows -or $env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted') {
    throw 'Run the wizard inspection only on the disposable GitHub-hosted Windows runner.'
}
New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
$session = [Diagnostics.Process]::GetCurrentProcess().SessionId
"UserInteractive=$([Environment]::UserInteractive) SessionId=$session" | Set-Content (Join-Path $OutputDir 'desktop.txt')
if (-not [Environment]::UserInteractive -or $session -eq 0) {
    throw 'The GitHub runner has no interactive Win32 desktop.'
}

Add-Type -AssemblyName System.Drawing.Common
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public static class InstallerWindow
{
    private delegate bool EnumWindow(IntPtr window, IntPtr state);
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int Left, Top, Right, Bottom; }

    [DllImport("user32.dll")] private static extern bool EnumWindows(EnumWindow callback, IntPtr state);
    [DllImport("user32.dll")] private static extern bool EnumChildWindows(IntPtr window, EnumWindow callback, IntPtr state);
    [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] private static extern int GetWindowThreadProcessId(IntPtr window, out int processId);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetWindowText(IntPtr window, StringBuilder text, int size);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr SendMessageTimeout(IntPtr window, uint message, IntPtr size, StringBuilder text,
                                                    uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window, out Rect rect);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr window, IntPtr device, uint flags);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();

    public static int ProcessId(IntPtr window)
    {
        GetWindowThreadProcessId(window, out int processId);
        return processId;
    }

    public static string Title(IntPtr window)
    {
        var text = new StringBuilder(512);
        GetWindowText(window, text, text.Capacity);
        return text.ToString();
    }

    public static IntPtr Find(string titlePart)
    {
        IntPtr match = IntPtr.Zero;
        EnumWindows((window, _) => {
            if (!IsWindowVisible(window) || !Title(window).Contains(titlePart)) return true;
            match = window;
            return false;
        }, IntPtr.Zero);
        return match;
    }

    public static string[] VisibleControlText(IntPtr parent)
    {
        var items = new List<string>();
        EnumChildWindows(parent, (window, _) => {
            if (IsWindowVisible(window)) {
                const uint getText = 0x000D;
                const uint abortIfHung = 0x0002;
                var text = new StringBuilder(8192);
                SendMessageTimeout(window, getText, (IntPtr)text.Capacity, text, abortIfHung, 300, out _);
                if (text.Length > 0) items.Add(text.ToString());
            }
            return true;
        }, IntPtr.Zero);
        return items.ToArray();
    }
}
'@

function Save-WizardScreenshot([IntPtr]$Window, [string]$Destination) {
    $rect = [InstallerWindow+Rect]::new()
    if (-not [InstallerWindow]::GetWindowRect($Window, [ref]$rect)) { throw 'Could not read wizard window dimensions.' }
    $width = $rect.Right - $rect.Left
    $height = $rect.Bottom - $rect.Top
    if ($width -lt 300 -or $height -lt 240) { throw "Unexpected wizard size ${width}x${height}." }

    $bitmap = [Drawing.Bitmap]::new($width, $height, [Drawing.Imaging.PixelFormat]::Format24bppRgb)
    try {
        $graphics = [Drawing.Graphics]::FromImage($bitmap)
        try {
            $device = $graphics.GetHdc()
            try {
                if (-not [InstallerWindow]::PrintWindow($Window, $device, 2)) {
                    throw 'Windows could not capture the wizard window.'
                }
            } finally { $graphics.ReleaseHdc($device) }
        } finally { $graphics.Dispose() }

        $colors = [Collections.Generic.HashSet[int]]::new()
        for ($x = 0; $x -lt $width; $x += 7) {
            for ($y = 0; $y -lt $height; $y += 7) { $null = $colors.Add($bitmap.GetPixel($x, $y).ToArgb()) }
        }
        if ($colors.Count -lt 8) { throw 'The captured wizard window appears blank.' }
        $bitmap.Save($Destination, [Drawing.Imaging.ImageFormat]::Png)
        Write-Host "Captured $Destination (${width}x${height})."
    } finally { $bitmap.Dispose() }
}

$null = [InstallerWindow]::SetProcessDPIAware()
$exeInfo = (Get-Item -LiteralPath $Installer).VersionInfo
$titlePart = "Downloader C++ $($exeInfo.FileMajorPart).$($exeInfo.FileMinorPart).$($exeInfo.FileBuildPart)"
foreach ($locale in @(
    @{ Name = 'english'; File = 'en-US'; Title = 'Setup'; Heading = 'License Agreement'; FilePath = '../../LICENSE'; Commercial = 'paid written license' },
    @{ Name = 'chinesetraditional'; File = 'zh-TW'; Title = '安裝程式'; Heading = '授權合約'; FilePath = '../../installer/LICENSE.zh-TW.txt'; Commercial = '付費書面授權' }
)) {
    $licenseText = Get-Content -LiteralPath (Join-Path $PSScriptRoot $locale.FilePath) -TotalCount 1
    $log = Join-Path $OutputDir "$($locale.File)-startup.log"
    $setup = Start-Process -FilePath $Installer -ArgumentList @('/SP-', "/LANG=$($locale.Name)", ('/LOG="{0}"' -f $log)) -PassThru
    $wizard = $null
    try {
        $timeout = [Diagnostics.Stopwatch]::StartNew()
        do {
            Start-Sleep -Milliseconds 250
            $window = [InstallerWindow]::Find($titlePart)
            if ($window -ne [IntPtr]::Zero) {
                $wizard = [Diagnostics.Process]::GetProcessById([InstallerWindow]::ProcessId($window))
                $text = [InstallerWindow]::VisibleControlText($window) -join "`n"
            }
        } until (($window -ne [IntPtr]::Zero -and $text.Contains($licenseText)) -or
            $setup.HasExited -or $timeout.Elapsed.TotalSeconds -ge 25)

        if ($window -eq [IntPtr]::Zero) { throw "No visible $($locale.File) setup wizard in session $session." }
        $title = [InstallerWindow]::Title($window)
        Save-WizardScreenshot $window (Join-Path $OutputDir "$($locale.File).png")
        @($title, $text) | Set-Content (Join-Path $OutputDir "$($locale.File)-controls.txt")
        if (-not $title.Contains($locale.Title) -or -not $text.Contains($locale.Heading) -or -not $text.Contains($licenseText) -or -not $text.Contains($locale.Commercial)) {
            throw "The visible $($locale.File) wizard did not expose the expected localized title, heading, and license text."
        }
        Write-Host "Verified $title and $($locale.Heading) in session $session."
    } finally {
        # End the installer before accepting its license or changing any install settings.
        if (-not $setup.HasExited) { $setup.Kill($true) }
        if ($null -ne $wizard -and -not $wizard.HasExited) { $wizard.Kill($true) }
        if ($null -ne $wizard -and -not $wizard.WaitForExit(5000)) { throw 'Wizard did not exit.' }
        if (-not $setup.WaitForExit(5000)) { throw 'Setup process did not exit.' }
    }
}
