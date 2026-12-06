param(
    [string]$Version = ""
)

$ErrorActionPreference = "Stop"

$RootDir = Split-Path -Parent $PSScriptRoot
$XmakeLua = Join-Path $RootDir "xmake.lua"

if ([string]::IsNullOrWhiteSpace($Version)) {
    if (-not (Test-Path $XmakeLua)) {
        throw "xmake.lua not found at $XmakeLua"
    }
    $xmakeContent = Get-Content -Raw $XmakeLua
    if ($xmakeContent -match 'set_version\("([^"]+)"\)') {
        $Version = $Matches[1]
    } else {
        throw "Could not parse set_version(...) from $XmakeLua"
    }
}

$SevenZip = "C:\Program Files\7-Zip\7z.exe"
if (-not (Test-Path $SevenZip)) {
    throw "7-Zip not found at $SevenZip"
}

$NgDllPath     = Join-Path $RootDir "build\release\ng\DynamicHelmetHair.dll"
$IniPath       = Join-Path $RootDir "config\DynamicHelmetHair.ini"
$LicensePath   = Join-Path $RootDir "LICENSE"
$LicenseTxt    = Join-Path $RootDir "LICENSE.txt"
$ExceptPath    = Join-Path $RootDir "EXCEPTIONS.md"
$ReadmeTxt     = Join-Path $RootDir "README.txt"
$ReadmeMd      = Join-Path $RootDir "README.md"
$FomodInfo     = Join-Path $RootDir "fomod\info.xml"
$FomodConfig   = Join-Path $RootDir "fomod\ModuleConfig.xml"
$McmConfig     = Join-Path $RootDir "mcm\MCM\Config\DynamicHelmetHair\config.json"
$McmSettings   = Join-Path $RootDir "mcm\MCM\Config\DynamicHelmetHair\settings.ini"
$McmEsp        = Join-Path $RootDir "mcm\DynamicHelmetHair.esp"

foreach ($req in @($NgDllPath, $IniPath, $LicensePath, $LicenseTxt, $ExceptPath, $ReadmeTxt, $ReadmeMd, $FomodInfo, $FomodConfig, $McmConfig, $McmSettings, $McmEsp)) {
    if (-not (Test-Path $req)) {
        throw "Required file missing: $req"
    }
}

$FinalDir = Join-Path $RootDir "final"
if (-not (Test-Path $FinalDir)) {
    New-Item -ItemType Directory -Path $FinalDir | Out-Null
}

function Write-IniPreset {
    param(
        [string]$BaseContent,
        [string]$DestPath,
        [string]$EnableNPCs,
        [string]$FollowersOnly,
        [string]$EnableSMFMenu = "false"
    )
    $updated = $BaseContent -replace '(?m)^bEnableNPCs\s*=.*$', "bEnableNPCs = $EnableNPCs"
    $updated = $updated -replace '(?m)^bFollowersOnly\s*=.*$', "bFollowersOnly = $FollowersOnly"
    $updated = $updated -replace '(?m)^bEnableSMFMenu\s*=.*$', "bEnableSMFMenu = $EnableSMFMenu"
    Set-Content -Path $DestPath -Value $updated -Encoding UTF8 -NoNewline
}

function Write-McmSettingsPreset {
    param(
        [string]$DestPath,
        [int]$EnableNPCs,
        [int]$FollowersOnly
    )
    $content = "[General]`r`nbEnabled = 1`r`nbEnableNPCs = $EnableNPCs`r`nbFollowersOnly = $FollowersOnly`r`n"
    Set-Content -Path $DestPath -Value $content -Encoding UTF8 -NoNewline
}

$baseIniContent = Get-Content -Raw $IniPath

$Targets = @(
    @{ Label = ""; Dll = $NgDllPath }
)

$CreatedArchives = @()

foreach ($t in $Targets) {
    $label = $t.Label
    $dll   = $t.Dll
    $suffix = if ($label) { " - $label" } else { "" }
    $archivePath = Join-Path $FinalDir "Dynamic Helmet Hair v$Version$suffix.7z"
    $stageDir    = Join-Path $RootDir ("build\pkg_" + $(if ($label) { $label -replace '[^A-Za-z0-9]', '_' } else { "ng" }))

    if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
    if (Test-Path $archivePath) { Remove-Item -Force $archivePath }

    $dirs = @(
        "fomod",
        "00 Core\SKSE\Plugins",
        "01 Preset - Player Only\SKSE\Plugins",
        "02 Preset - Followers Only\SKSE\Plugins",
        "03 Preset - All NPCs\SKSE\Plugins",
        "04 Optional MCM\MCM\Config\DynamicHelmetHair",
        "05 MCM Settings - Player Only\MCM\Config\DynamicHelmetHair",
        "06 MCM Settings - Followers Only\MCM\Config\DynamicHelmetHair",
        "07 MCM Settings - All NPCs\MCM\Config\DynamicHelmetHair",
        "08 SMF Preset - Player Only\SKSE\Plugins",
        "09 SMF Preset - Followers Only\SKSE\Plugins",
        "10 SMF Preset - All NPCs\SKSE\Plugins"
    )
    foreach ($d in $dirs) {
        New-Item -ItemType Directory -Path (Join-Path $stageDir $d) | Out-Null
    }

    $infoXml = Get-Content -Raw $FomodInfo
    $infoXml = $infoXml -replace '<Version>[^<]*</Version>', "<Version>$Version</Version>"
    if ($label) {
        $infoXml = $infoXml -replace '<Name>Dynamic Helmet Hair</Name>', "<Name>Dynamic Helmet Hair ($label)</Name>"
    }
    Set-Content -Path (Join-Path $stageDir "fomod\info.xml") -Value $infoXml -Encoding UTF8 -NoNewline
    Copy-Item -Force $FomodConfig (Join-Path $stageDir "fomod\ModuleConfig.xml")
    Copy-Item -Force $LicensePath (Join-Path $stageDir "LICENSE")
    Copy-Item -Force $LicenseTxt  (Join-Path $stageDir "LICENSE.txt")
    Copy-Item -Force $ExceptPath  (Join-Path $stageDir "EXCEPTIONS.md")
    Copy-Item -Force $ReadmeTxt   (Join-Path $stageDir "README.txt")

    Copy-Item -Force $dll (Join-Path $stageDir "00 Core\SKSE\Plugins\DynamicHelmetHair.dll")

    Write-IniPreset -BaseContent $baseIniContent -DestPath (Join-Path $stageDir "01 Preset - Player Only\SKSE\Plugins\DynamicHelmetHair.ini")    -EnableNPCs "false" -FollowersOnly "false" -EnableSMFMenu "false"
    Write-IniPreset -BaseContent $baseIniContent -DestPath (Join-Path $stageDir "02 Preset - Followers Only\SKSE\Plugins\DynamicHelmetHair.ini") -EnableNPCs "true"  -FollowersOnly "true"  -EnableSMFMenu "false"
    Write-IniPreset -BaseContent $baseIniContent -DestPath (Join-Path $stageDir "03 Preset - All NPCs\SKSE\Plugins\DynamicHelmetHair.ini")       -EnableNPCs "true"  -FollowersOnly "false" -EnableSMFMenu "false"

    Copy-Item -Force $McmEsp    (Join-Path $stageDir "04 Optional MCM\DynamicHelmetHair.esp")
    Copy-Item -Force $McmConfig (Join-Path $stageDir "04 Optional MCM\MCM\Config\DynamicHelmetHair\config.json")

    Write-McmSettingsPreset -DestPath (Join-Path $stageDir "05 MCM Settings - Player Only\MCM\Config\DynamicHelmetHair\settings.ini")    -EnableNPCs 0 -FollowersOnly 0
    Write-McmSettingsPreset -DestPath (Join-Path $stageDir "06 MCM Settings - Followers Only\MCM\Config\DynamicHelmetHair\settings.ini") -EnableNPCs 1 -FollowersOnly 1
    Write-McmSettingsPreset -DestPath (Join-Path $stageDir "07 MCM Settings - All NPCs\MCM\Config\DynamicHelmetHair\settings.ini")       -EnableNPCs 1 -FollowersOnly 0

    Write-IniPreset -BaseContent $baseIniContent -DestPath (Join-Path $stageDir "08 SMF Preset - Player Only\SKSE\Plugins\DynamicHelmetHair.ini")    -EnableNPCs "false" -FollowersOnly "false" -EnableSMFMenu "true"
    Write-IniPreset -BaseContent $baseIniContent -DestPath (Join-Path $stageDir "09 SMF Preset - Followers Only\SKSE\Plugins\DynamicHelmetHair.ini") -EnableNPCs "true"  -FollowersOnly "true"  -EnableSMFMenu "true"
    Write-IniPreset -BaseContent $baseIniContent -DestPath (Join-Path $stageDir "10 SMF Preset - All NPCs\SKSE\Plugins\DynamicHelmetHair.ini")       -EnableNPCs "true"  -FollowersOnly "false" -EnableSMFMenu "true"

    $packItems = @(
        "fomod",
        "00 Core",
        "01 Preset - Player Only",
        "02 Preset - Followers Only",
        "03 Preset - All NPCs",
        "04 Optional MCM",
        "05 MCM Settings - Player Only",
        "06 MCM Settings - Followers Only",
        "07 MCM Settings - All NPCs",
        "08 SMF Preset - Player Only",
        "09 SMF Preset - Followers Only",
        "10 SMF Preset - All NPCs",
        "LICENSE",
        "LICENSE.txt",
        "EXCEPTIONS.md",
        "README.txt"
    )

    Push-Location $stageDir
    try {
        & $SevenZip a -t7z -mx=9 $archivePath $packItems | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "7z failed creating $archivePath" }
    } finally {
        Pop-Location
    }

    Remove-Item -Recurse -Force $stageDir
    $CreatedArchives += $archivePath
}

# Clean Source ZIP
$SourceArchive = Join-Path $FinalDir "Dynamic Helmet Hair v$Version - Source.zip"
$StageSrc      = Join-Path $RootDir "build\pkg_source"
if (Test-Path $StageSrc) { Remove-Item -Recurse -Force $StageSrc }
if (Test-Path $SourceArchive) { Remove-Item -Force $SourceArchive }

New-Item -ItemType Directory -Path $StageSrc | Out-Null
Copy-Item -Recurse -Force (Join-Path $RootDir "src")     (Join-Path $StageSrc "src")
Copy-Item -Recurse -Force (Join-Path $RootDir "config")  (Join-Path $StageSrc "config")
Copy-Item -Recurse -Force (Join-Path $RootDir "fomod")   (Join-Path $StageSrc "fomod")
Copy-Item -Recurse -Force (Join-Path $RootDir "mcm")     (Join-Path $StageSrc "mcm")
Copy-Item -Recurse -Force (Join-Path $RootDir "scripts") (Join-Path $StageSrc "scripts")
Copy-Item -Force $XmakeLua    (Join-Path $StageSrc "xmake.lua")
Copy-Item -Force $LicensePath (Join-Path $StageSrc "LICENSE")
Copy-Item -Force $LicenseTxt  (Join-Path $StageSrc "LICENSE.txt")
Copy-Item -Force $ExceptPath  (Join-Path $StageSrc "EXCEPTIONS.md")
Copy-Item -Force $ReadmeTxt   (Join-Path $StageSrc "README.txt")
Copy-Item -Force $ReadmeMd    (Join-Path $StageSrc "README.md")

Push-Location $StageSrc
try {
    & $SevenZip a -tzip -mx=9 $SourceArchive "src" "config" "fomod" "mcm" "scripts" "xmake.lua" "LICENSE" "LICENSE.txt" "EXCEPTIONS.md" "README.txt" "README.md" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "7z failed creating $SourceArchive" }
} finally {
    Pop-Location
}

Remove-Item -Recurse -Force $StageSrc
$CreatedArchives += $SourceArchive

Write-Host "`n=== Archive Verification ==="
foreach ($arc in $CreatedArchives) {
    & $SevenZip l $arc | Out-Host
}
