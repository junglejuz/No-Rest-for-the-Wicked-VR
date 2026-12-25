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
        $exe = [IO.Path]::Combine($dir, "NoRestForTheWicked.exe")
        $ga  = [IO.Path]::Combine($dir, "GameAssembly.dll")
        return (Test-Path -LiteralPath $exe) -and (Test-Path -LiteralPath $ga)
    } catch {
        return $false
    }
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

function Pick-GameFolder {
    Add-Type -AssemblyName System.Windows.Forms
    $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
    $dlg.Description = "Select your No Rest for the Wicked game folder (the folder containing NoRestForTheWicked.exe)"
    $dlg.ShowNewFolderButton = $false
    if ($dlg.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) {
        return $dlg.SelectedPath
    }
    return $null
}

function Test-IsOurWinhttp([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return $false }
    try {
        $bytes = [IO.File]::ReadAllBytes($path)
        $ascii = [Text.Encoding]::ASCII.GetString($bytes)
        return $ascii.Contains("NrtwVRNative.dll")
    } catch {
        return $false
    }
}

Write-Host ""
Write-Info "============================================"
Write-Info "  No Rest for the Wicked VR 0.1.0 - Installer"
Write-Info "============================================"
Write-Host ""

# 1. Refuse while No Rest for the Wicked is running
if (Get-Process -Name "NoRestForTheWicked" -ErrorAction SilentlyContinue) {
    Write-Err "No Rest for the Wicked is currently running. Please close the game first, then run this installer again."
    exit 1
}

# 2. Locate package files next to this script
$scriptDir = [IO.Path]::GetDirectoryName($MyInvocation.MyCommand.Path)
$filesDir  = [IO.Path]::Combine($scriptDir, "files")
$srcProxy  = [IO.Path]::Combine($filesDir, "winhttp.dll")
$srcNative = [IO.Path]::Combine($filesDir, "NrtwVR", "NrtwVRNative.dll")
$srcLoader = [IO.Path]::Combine($filesDir, "NrtwVR", "openxr_loader.dll")
$srcLaunch = [IO.Path]::Combine($filesDir, "NrtwVR-Launch-VR.bat")
$srcIni    = [IO.Path]::Combine($filesDir, "NrtwVR", "NrtwVR.ini")
$srcUnBat  = [IO.Path]::Combine($scriptDir, "Uninstall-NrtwVR.bat")
$srcUnPs1  = [IO.Path]::Combine($scriptDir, "Uninstall-NrtwVR.ps1")

foreach ($req in @($srcProxy, $srcNative, $srcLoader, $srcIni, $srcLaunch)) {
    if (-not (Test-Path -LiteralPath $req)) {
        Write-Err "Missing package file: $req"
        Write-Err "Please unpack the entire zip before running Install-NrtwVR.bat."
        exit 1
    }
}

# 3. Find game folder
if ([string]::IsNullOrWhiteSpace($GameDir)) {
    $GameDir = Find-GameSteamDir
}
if (-not (Test-IsGameDir $GameDir)) {
    if ($Yes) {
        Write-Err "Could not find No Rest for the Wicked in: $GameDir"
        exit 1
    }
    Write-Warn "No Rest for the Wicked was not found automatically in Steam libraries."
    Write-Host "Please choose the folder containing NoRestForTheWicked.exe..."
    $GameDir = Pick-GameFolder
    if (-not (Test-IsGameDir $GameDir)) {
        Write-Err "Selected folder does not contain NoRestForTheWicked.exe and GameAssembly.dll. Cancelled."
        exit 1
    }
}

Write-Info "Game folder: $GameDir"

if (-not $Yes) {
    $ans = Read-Host "Install No Rest for the Wicked VR here? [Y/n]"
    if ($ans -and $ans.Trim().ToLower() -notin @("y", "yes")) {
        Write-Host "Cancelled."
        exit 0
    }
}

# 4. Handle any pre-existing third-party winhttp.dll by chaining it as winhttp_chain.dll
$dstProxy = [IO.Path]::Combine($GameDir, "winhttp.dll")
$dstChain = [IO.Path]::Combine($GameDir, "winhttp_chain.dll")
if ((Test-Path -LiteralPath $dstProxy) -and (-not (Test-IsOurWinhttp $dstProxy))) {
    if (-not (Test-Path -LiteralPath $dstChain)) {
        Write-Warn "Another mod's winhttp.dll was found. Chaining it as winhttp_chain.dll so both keep working."
        Move-Item -LiteralPath $dstProxy -Destination $dstChain
    } else {
        Write-Err "Two other mods' files are in the way (winhttp.dll and winhttp_chain.dll). Nothing was changed."
        Write-Err "Remove or rename one of them, then run this installer again."
        exit 1
    }
}

# 5. Copy mod files
$dstModDir = [IO.Path]::Combine($GameDir, "NrtwVR")
New-Item -ItemType Directory -Force -Path $dstModDir | Out-Null

Copy-Item -LiteralPath $srcProxy  -Destination $dstProxy -Force
Copy-Item -LiteralPath $srcNative -Destination ([IO.Path]::Combine($dstModDir, "NrtwVRNative.dll")) -Force
Copy-Item -LiteralPath $srcLoader -Destination ([IO.Path]::Combine($dstModDir, "openxr_loader.dll")) -Force

Copy-Item -LiteralPath $srcLaunch -Destination ([IO.Path]::Combine($GameDir, "NrtwVR-Launch-VR.bat")) -Force

# First install only: never overwrite an existing player settings file
$dstIni = [IO.Path]::Combine($dstModDir, "NrtwVR.ini")
if (-not (Test-Path -LiteralPath $dstIni)) {
    Copy-Item -LiteralPath $srcIni -Destination $dstIni
    Write-Ok "Created default settings: NrtwVR\NrtwVR.ini"
} else {
    Write-Info "Kept your existing settings: NrtwVR\NrtwVR.ini"
}

# Copy uninstaller & notices into game folder
if (Test-Path -LiteralPath $srcUnBat) { Copy-Item -LiteralPath $srcUnBat -Destination ([IO.Path]::Combine($GameDir, "Uninstall-NrtwVR.bat")) -Force }
if (Test-Path -LiteralPath $srcUnPs1) { Copy-Item -LiteralPath $srcUnPs1 -Destination ([IO.Path]::Combine($GameDir, "Uninstall-NrtwVR.ps1")) -Force }
foreach ($doc in @("README.md", "LICENSE", "THIRD-PARTY-NOTICES.txt")) {
    $sp = [IO.Path]::Combine($scriptDir, $doc)
    if (Test-Path -LiteralPath $sp) {
        Copy-Item -LiteralPath $sp -Destination ([IO.Path]::Combine($dstModDir, $doc)) -Force
    }
}

$licDir = [IO.Path]::Combine($scriptDir, "licenses")
if (Test-Path -LiteralPath $licDir) { Copy-Item -LiteralPath $licDir -Destination $dstModDir -Recurse -Force }

# 6. Start Menu shortcuts: play in VR, uninstall (best-effort)
try {
    $startPrograms = [Environment]::GetFolderPath('Programs')
    if ($startPrograms) {
        $smDir = [IO.Path]::Combine($startPrograms, "No Rest for the Wicked VR")
        New-Item -ItemType Directory -Force -Path $smDir | Out-Null
        $wsh = New-Object -ComObject WScript.Shell
        $sc = $wsh.CreateShortcut([IO.Path]::Combine($smDir, "Uninstall No Rest for the Wicked VR.lnk"))
        $sc.TargetPath = [IO.Path]::Combine($GameDir, "Uninstall-NrtwVR.bat")
        $sc.WorkingDirectory = $GameDir
        $sc.Description = "Uninstall No Rest for the Wicked VR mod"
        $sc.Save()
        $sc = $wsh.CreateShortcut([IO.Path]::Combine($smDir, "Play No Rest for the Wicked VR.lnk"))
        $sc.TargetPath = [IO.Path]::Combine($GameDir, "NrtwVR-Launch-VR.bat")
        $sc.WorkingDirectory = $GameDir
        $sc.IconLocation = [IO.Path]::Combine($GameDir, "NoRestForTheWicked.exe") + ",0"
        $sc.Save()
    }
} catch {}

Write-Host ""
Write-Ok "No Rest for the Wicked VR 0.1.0 is installed."
Write-Host ""
Write-Host "How to play:"
Write-Host "  1. Start your headset software (Virtual Desktop, SteamVR, ...) and connect the headset."
Write-Host "  2. Start the game with 'Play No Rest for the Wicked VR' in the Start menu,"
Write-Host "     or NrtwVR-Launch-VR.bat in the game folder."
Write-Host "  3. Hold both thumbsticks for half a second (or press Insert / F10) to open the VR settings."
Write-Host "  Starting the game from Steam as usual plays it flat, without VR."
Write-Host ""
