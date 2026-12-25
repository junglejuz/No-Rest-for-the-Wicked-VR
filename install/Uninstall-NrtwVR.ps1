param(
    [string]$GameDir = "",
    [switch]$Yes
)

$ErrorActionPreference = 'Stop'

function Write-Info($msg) { Write-Host $msg -ForegroundColor Cyan }
function Write-Ok($msg)   { Write-Host $msg -ForegroundColor Green }
function Write-Warn($msg) { Write-Host $msg -ForegroundColor Yellow }
function Write-Err($msg)  { Write-Host $msg -ForegroundColor Red }

function Test-IsGameDir([string]$dir) {
    if ([string]::IsNullOrWhiteSpace($dir)) { return $false }
    try {
        return (Test-Path -LiteralPath ([IO.Path]::Combine($dir, "NoRestForTheWicked.exe")))
    } catch { return $false }
}

function Test-IsOurWinhttp([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return $false }
    try {
        $bytes = [IO.File]::ReadAllBytes($path)
        return [Text.Encoding]::ASCII.GetString($bytes).Contains("NrtwVRNative.dll")
    } catch { return $false }
}

function Find-GameSteamDir {
    $roots = @()
    foreach ($regPath in @(
        "HKCU:\Software\Valve\Steam",
        "HKLM:\SOFTWARE\WOW6432Node\Valve\Steam",
        "HKLM:\SOFTWARE\Valve\Steam"
    )) {
        try {
            $v = (Get-ItemProperty -Path $regPath -ErrorAction SilentlyContinue).SteamPath
            if (-not $v) { $v = (Get-ItemProperty -Path $regPath -ErrorAction SilentlyContinue).InstallPath }
            if ($v) { $roots += ($v -replace '/', '\') }
        } catch {}
    }
    $libs = New-Object System.Collections.Generic.List[string]
    foreach ($r in ($roots | Select-Object -Unique)) {
        $libs.Add($r)
        $vdf = [IO.Path]::Combine($r, "steamapps", "libraryfolders.vdf")
        if (Test-Path -LiteralPath $vdf) {
            foreach ($line in (Get-Content -LiteralPath $vdf -ErrorAction SilentlyContinue)) {
                if ($line -match '"path"\s+"([^"]+)"') {
                    $p = $Matches[1] -replace '\\\\', '\'
                    if (-not $libs.Contains($p)) { $libs.Add($p) }
                }
            }
        }
    }
    foreach ($lib in $libs) {
        $folders = @("No Rest for the Wicked", "NoRestForTheWicked")
        $acf = [IO.Path]::Combine($lib, "steamapps", "appmanifest_1371980.acf")
        if (Test-Path -LiteralPath $acf) {
            foreach ($line in (Get-Content -LiteralPath $acf -ErrorAction SilentlyContinue)) {
                if ($line -match '"installdir"\s+"([^"]+)"') { $folders = @($Matches[1]) + $folders }
            }
        }
        foreach ($folder in $folders) {
            $cand = [IO.Path]::Combine($lib, "steamapps", "common", $folder)
            if (Test-IsGameDir $cand) { return $cand }
        }
    }
    return $null
}

Write-Host ""
Write-Info "============================================"
Write-Info "  No Rest for the Wicked VR - Uninstaller"
Write-Info "============================================"
Write-Host ""

if (Get-Process -Name "NoRestForTheWicked" -ErrorAction SilentlyContinue) {
    Write-Err "No Rest for the Wicked is currently running. Please close the game first."
    exit 1
}

$scriptPath = $MyInvocation.MyCommand.Path
$scriptDir  = [IO.Path]::GetDirectoryName($scriptPath)

if ([string]::IsNullOrWhiteSpace($GameDir)) {
    if (Test-IsGameDir $scriptDir) {
        $GameDir = $scriptDir
    } else {
        $GameDir = Find-GameSteamDir
    }
}

if (-not (Test-IsGameDir $GameDir)) {
    if ($Yes) { Write-Err "Could not locate No Rest for the Wicked folder."; exit 1 }
    Add-Type -AssemblyName System.Windows.Forms
    $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
    $dlg.Description = "Select your No Rest for the Wicked game folder"
    if ($dlg.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) { $GameDir = $dlg.SelectedPath }
    if (-not (Test-IsGameDir $GameDir)) { Write-Err "Cancelled."; exit 1 }
}

Write-Info "Game folder: $GameDir"

if (-not $Yes) {
    $ans = Read-Host "Remove No Rest for the Wicked VR from this folder? [Y/n]"
    if ($ans -and $ans.Trim().ToLower() -notin @("y", "yes")) {
        Write-Host "Cancelled."
        exit 0
    }
}

# 1. Remove our winhttp.dll ONLY if it contains our marker string; restore chained winhttp_chain.dll if present
$proxyPath = [IO.Path]::Combine($GameDir, "winhttp.dll")
$chainPath = [IO.Path]::Combine($GameDir, "winhttp_chain.dll")
if (Test-Path -LiteralPath $proxyPath) {
    if (Test-IsOurWinhttp $proxyPath) {
        Remove-Item -LiteralPath $proxyPath -Force
        Write-Ok "Removed No Rest for the Wicked VR winhttp.dll"
        if (Test-Path -LiteralPath $chainPath) {
            Move-Item -LiteralPath $chainPath -Destination $proxyPath -Force
            Write-Ok "Restored original winhttp_chain.dll -> winhttp.dll"
        }
    } else {
        Write-Warn "winhttp.dll does not belong to No Rest for the Wicked VR; left untouched."
    }
}

$launch = [IO.Path]::Combine($GameDir, "NrtwVR-Launch-VR.bat")
if (Test-Path -LiteralPath $launch) { Remove-Item -LiteralPath $launch -Force }

# 2. Remove NrtwVR folder (ours: mod files, settings, log)
$modDir = [IO.Path]::Combine($GameDir, "NrtwVR")
if (Test-Path -LiteralPath $modDir) {
    Remove-Item -LiteralPath $modDir -Recurse -Force
    Write-Ok "Removed NrtwVR folder"
}

# 3. Remove Start Menu shortcut
try {
    $startPrograms = [Environment]::GetFolderPath('Programs')
    if ($startPrograms) {
        $smDir = [IO.Path]::Combine($startPrograms, "No Rest for the Wicked VR")
        if (Test-Path -LiteralPath $smDir) {
            Remove-Item -LiteralPath $smDir -Recurse -Force
        }
    }
} catch {}

# 4. If running from inside the game folder, remove the uninstaller script itself (.bat cleans itself up)
$inGameUninstallPs1 = [IO.Path]::Combine($GameDir, "Uninstall-NrtwVR.ps1")
$inGameUninstallBat = [IO.Path]::Combine($GameDir, "Uninstall-NrtwVR.bat")
if ($scriptDir.TrimEnd('\') -ieq $GameDir.TrimEnd('\')) {
    Remove-Item -LiteralPath $scriptPath -Force -ErrorAction SilentlyContinue
} else {
    if (Test-Path -LiteralPath $inGameUninstallPs1) { Remove-Item -LiteralPath $inGameUninstallPs1 -Force -ErrorAction SilentlyContinue }
    if (Test-Path -LiteralPath $inGameUninstallBat) { Remove-Item -LiteralPath $inGameUninstallBat -Force -ErrorAction SilentlyContinue }
}

Write-Host ""
Write-Ok "No Rest for the Wicked VR has been removed."
Write-Host ""
