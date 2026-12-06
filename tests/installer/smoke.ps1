#Requires -Version 7.0
param(
    [Parameter(Mandatory)][string]$Installer,
    [Parameter(Mandatory)][string]$PayloadDir,
    [Parameter(Mandatory)][string]$Version
)

$ErrorActionPreference = 'Stop'
if (-not $IsWindows -or $env:GITHUB_ACTIONS -ne 'true' -or -not $env:RUNNER_TEMP) {
    throw 'Run this installer smoke test on the disposable GitHub-hosted Windows runner.'
}

$root = Join-Path $env:RUNNER_TEMP "downloader-installer-$([guid]::NewGuid())"
$logs = New-Item -ItemType Directory -Path (Join-Path $root 'logs')
$silent = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART')
$pathOwnerKey = 'HKCU:\Software\urfox101\Downloader C++ Setup'
$uninstallKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{6C1F7E52-0B7A-4C2E-9E3B-5B8D2A41D7C4}_is1'
$pathKey = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
$registryOptions = [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames
$originalPath = $pathKey.GetValue('Path', $null, $registryOptions)
$originalKind = if ($null -ne $originalPath) { $pathKey.GetValueKind('Path') }
$sentinel = Join-Path $root 'Unrelated Path Entry'
$testPath = if ($originalPath) { "$originalPath;$sentinel" } else { $sentinel }
$cliVersion = "$Version-cpp"
$payloadFiles = @('downloader-gui.exe', 'dlx.exe', 'dlxctl.exe', 'downloader-host.exe')

function Invoke-Inno([string]$Executable, [string[]]$Arguments) {
    $process = Start-Process -FilePath $Executable -ArgumentList $Arguments -Wait -PassThru
    if ($process.ExitCode -ne 0) {
        throw "$Executable failed with exit code $($process.ExitCode). Logs are in $logs."
    }
}

function Assert-UserPath($Expected, $ExpectedKind, [string]$Phase) {
    $actualPath = $pathKey.GetValue('Path', $null, $registryOptions)
    if ($actualPath -cne $Expected) {
        throw "User PATH differs from the expected registry value after $Phase."
    }
    if ($null -ne $Expected -and $pathKey.GetValueKind('Path') -ne $ExpectedKind) {
        throw "User PATH registry type differs from the expected $ExpectedKind after $Phase."
    }
}

try {
    if ((Test-Path -LiteralPath $uninstallKey) -or (Test-Path -LiteralPath $pathOwnerKey)) {
        throw 'The disposable runner already has a Downloader C++ installation or PATH ownership record.'
    }

    foreach ($scenario in @('opt-out', 'opt-in', 'pre-existing', 'path-absent', 'literal-path')) {
        $installDir = Join-Path $root "Installed App $scenario"
        $uninstaller = Join-Path $installDir 'unins000.exe'
        $before = switch ($scenario) {
            'pre-existing' { "$testPath;$installDir" }
            'path-absent' { $null }
            'literal-path' { '%USERPROFILE%\Literal Path;' + $testPath }
            default { $testPath }
        }
        $afterInstall = switch ($scenario) {
            'opt-in' { "$before;$installDir" }
            'literal-path' { "$before;$installDir" }
            'path-absent' { $installDir }
            default { $before }
        }
        $pathKind = if ($scenario -eq 'literal-path') {
            [Microsoft.Win32.RegistryValueKind]::String
        } else {
            [Microsoft.Win32.RegistryValueKind]::ExpandString
        }
        if ($null -eq $before) {
            $pathKey.DeleteValue('Path', $false)
        } else {
            $pathKey.SetValue('Path', $before, $pathKind)
        }
        $taskArgs = @()
        if ($scenario -ne 'opt-out') { $taskArgs += '/TASKS=addtopath' }
        $installLog = Join-Path $logs.FullName "$scenario-install.log"
        $uninstallLog = Join-Path $logs.FullName "$scenario-uninstall.log"

        try {
            $language = if ($scenario -eq 'opt-in') { 'chinesetraditional' } else { 'english' }
            Invoke-Inno $Installer ($silent + $taskArgs + @('/CURRENTUSER', "/LANG=$language",
                    ('/DIR="{0}"' -f $installDir), ('/LOG="{0}"' -f $installLog)))
            Assert-UserPath $afterInstall $pathKind "$scenario install"
            $registeredVersion = Get-ItemPropertyValue -LiteralPath $uninstallKey -Name DisplayVersion
            if ($registeredVersion -ne $Version) {
                throw "Unexpected installed version $registeredVersion (expected $Version)."
            }

            foreach ($name in $payloadFiles) {
                $installedHash = (Get-FileHash -LiteralPath (Join-Path $installDir $name)).Hash
                $builtHash = (Get-FileHash -LiteralPath (Join-Path $PayloadDir $name)).Hash
                if ($installedHash -ne $builtHash) { throw "Installed payload differs from build for $name." }
            }
            foreach ($name in @('README.md', 'LICENSE.txt', 'LICENSE.zh-TW.txt', 'THIRD-PARTY-NOTICES.txt', 'LICENSE-Inno-Setup.txt',
                    'extension\background.js', 'extension\_locales\zh_TW\messages.json')) {
                if (-not (Test-Path -LiteralPath (Join-Path $installDir $name) -PathType Leaf)) {
                    throw "Installed payload is missing $name."
                }
            }
            $manifest = Get-Content -Raw -LiteralPath (Join-Path $installDir 'extension\manifest.json') | ConvertFrom-Json
            if ($manifest.version -ne $Version) { throw "Unexpected installed extension version $($manifest.version)." }

            $schema = & (Join-Path $installDir 'dlx.exe') --schema
            if ($LASTEXITCODE -ne 0) { throw "Installed dlx.exe failed with exit code $LASTEXITCODE." }
            if (($schema | ConvertFrom-Json).version -ne $cliVersion) { throw 'Unexpected installed dlx.exe version.' }
            $control = & (Join-Path $installDir 'dlxctl.exe') --help | Out-String
            if ($LASTEXITCODE -ne 0) { throw "Installed dlxctl.exe failed with exit code $LASTEXITCODE." }
            if ($control -notmatch "(?m)^dlxctl $([regex]::Escape($cliVersion)) ") { throw 'Unexpected installed dlxctl.exe version.' }

            if (-not (Test-Path -LiteralPath $uninstaller -PathType Leaf)) { throw 'Installed uninstaller is missing.' }
        } finally {
            if (Test-Path -LiteralPath $uninstaller -PathType Leaf) {
                Invoke-Inno $uninstaller ($silent + ('/LOG="{0}"' -f $uninstallLog))
            }
        }

        if ((Test-Path -LiteralPath $installDir) -or (Test-Path -LiteralPath $uninstallKey) -or
            (Test-Path -LiteralPath $pathOwnerKey)) {
            throw "Uninstall cleanup is incomplete after $scenario."
        }
        Assert-UserPath $before $pathKind "$scenario uninstall"
        Write-Host "Verified install, uninstall, and PATH lifecycle for $scenario."
    }

    # Releases up to 0.10.0 installed into "Downloader C++"; an upgrade without /DIR
    # must move to the default "Downloader" folder and remove the old copy.
    $pathKey.SetValue('Path', $testPath, [Microsoft.Win32.RegistryValueKind]::ExpandString)
    $legacyDir = Join-Path $root 'Downloader C++'
    $defaultDir = Join-Path $env:LOCALAPPDATA 'Programs\Downloader'
    if (Test-Path -LiteralPath $defaultDir) { throw "The runner already has $defaultDir." }
    try {
        # Select the PATH task both times: the old uninstaller must finish removing its
        # PATH entry before the upgrade adds the new folder.
        Invoke-Inno $Installer ($silent + @('/CURRENTUSER', '/LANG=english', '/TASKS=addtopath', ('/DIR="{0}"' -f $legacyDir),
                ('/LOG="{0}"' -f (Join-Path $logs.FullName 'legacy-install.log'))))
        Assert-UserPath "$testPath;$legacyDir" ([Microsoft.Win32.RegistryValueKind]::ExpandString) 'legacy install'
        Invoke-Inno $Installer ($silent + @('/CURRENTUSER', '/LANG=english', '/TASKS=addtopath',
                ('/LOG="{0}"' -f (Join-Path $logs.FullName 'legacy-upgrade.log'))))
        Assert-UserPath "$testPath;$defaultDir" ([Microsoft.Win32.RegistryValueKind]::ExpandString) 'legacy upgrade'
        if (Test-Path -LiteralPath $legacyDir) { throw 'The legacy "Downloader C++" folder was not removed on upgrade.' }
        if (-not (Test-Path -LiteralPath (Join-Path $defaultDir 'downloader-gui.exe') -PathType Leaf)) {
            throw "The upgrade did not install into $defaultDir."
        }
        $appPath = Get-ItemPropertyValue -LiteralPath $uninstallKey -Name 'Inno Setup: App Path'
        if ($appPath -ne $defaultDir) { throw "Unexpected registered install folder $appPath." }
    } finally {
        foreach ($dir in @($defaultDir, $legacyDir)) {
            $uninstaller = Join-Path $dir 'unins000.exe'
            if (Test-Path -LiteralPath $uninstaller -PathType Leaf) {
                Invoke-Inno $uninstaller ($silent + ('/LOG="{0}"' -f (Join-Path $logs.FullName 'legacy-uninstall.log')))
            }
        }
    }
    if ((Test-Path -LiteralPath $defaultDir) -or (Test-Path -LiteralPath $uninstallKey) -or
        (Test-Path -LiteralPath $pathOwnerKey)) {
        throw 'Uninstall cleanup is incomplete after the legacy upgrade.'
    }
    Assert-UserPath $testPath ([Microsoft.Win32.RegistryValueKind]::ExpandString) 'legacy uninstall'
    Write-Host 'Verified the upgrade from the legacy "Downloader C++" folder.'
} finally {
    if ($null -eq $originalPath) {
        $pathKey.DeleteValue('Path', $false)
    } else {
        $pathKey.SetValue('Path', $originalPath, $originalKind)
    }
    $pathKey.Dispose()
}
