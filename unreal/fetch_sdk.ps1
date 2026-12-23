# Downloads the Steam Audio SDK binaries (Win64) that the Unreal plugin links against.
# They are not in git; run this once after cloning, and again after SDK version bumps.
# Usage: powershell -ExecutionPolicy Bypass -File unreal/fetch_sdk.ps1 [-Force]
param([switch]$Force)
$ErrorActionPreference = 'Stop'

$Sdk    = Join-Path $PSScriptRoot 'src/SteamAudioUnreal/Plugins/SteamAudio/Source/SteamAudioSDK'
$OutDir = Join-Path $Sdk 'lib/windows-x64'
$Files  = 'phonon.dll', 'phonon.lib', 'TrueAudioNext.dll', 'GPUUtilities.dll'

# The binaries must match the committed headers.
$Header  = Get-Content (Join-Path $Sdk 'include/phonon_version.h') -Raw
$Version = ('MAJOR', 'MINOR', 'PATCH' | ForEach-Object {
    if ($Header -notmatch "STEAMAUDIO_VERSION_$_\s+(\d+)") { throw "STEAMAUDIO_VERSION_$_ not found in phonon_version.h" }
    $Matches[1]
}) -join '.'

# SHA-256 of steamaudio_unreal_<version>.zip. Add a line when bumping the SDK.
$Pinned = @{
    '4.8.1' = 'bab5119fcd27630f8356682fafe83d96adf2a998bcbf0fcb2351245dac7e8f6b'
}
if (-not $Pinned.ContainsKey($Version)) { throw "No pinned hash for Steam Audio $Version; add it to $PSCommandPath." }

$Stamp   = Join-Path $OutDir 'VERSION'
$Missing = $Files | Where-Object { -not (Test-Path (Join-Path $OutDir $_)) }
if (-not $Force -and -not $Missing -and (Test-Path $Stamp) -and ((Get-Content $Stamp -Raw).Trim() -eq $Version)) {
    Write-Host "Steam Audio SDK $Version already present in $OutDir"
    exit 0
}

$Zip = Join-Path ([System.IO.Path]::GetTempPath()) ("steamaudio-" + [guid]::NewGuid() + ".zip")
try {
    $Url = "https://github.com/ValveSoftware/steam-audio/releases/download/v$Version/steamaudio_unreal_$Version.zip"
    Write-Host "Downloading $Url (about 230 MB)"
    $ProgressPreference = 'SilentlyContinue'
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    Invoke-WebRequest -Uri $Url -OutFile $Zip -UseBasicParsing
    $Hash = (Get-FileHash $Zip -Algorithm SHA256).Hash.ToLower()
    if ($Hash -ne $Pinned[$Version]) { throw "Hash mismatch for $Url`n  got      $Hash`n  expected $($Pinned[$Version])" }

    # Extract only what we need: the archive holds every platform and has paths too long for Expand-Archive.
    New-Item -ItemType Directory -Force $OutDir | Out-Null
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $Archive = [System.IO.Compression.ZipFile]::OpenRead($Zip)
    try {
        foreach ($f in $Files) {
            $Name  = "steamaudio_unreal/unreal/SteamAudio/Source/SteamAudioSDK/lib/windows-x64/$f"
            $Entry = $Archive.Entries | Where-Object { $_.FullName.Replace('\', '/') -eq $Name }
            if (-not $Entry) { throw "$Name not found in the archive" }
            [System.IO.Compression.ZipFileExtensions]::ExtractToFile($Entry, (Join-Path $OutDir $f), $true)
        }
    }
    finally { $Archive.Dispose() }
    Set-Content -Path $Stamp -Value $Version -Encoding ascii
    Write-Host "Steam Audio SDK $Version installed in $OutDir"
}
finally {
    Remove-Item -Force $Zip -ErrorAction SilentlyContinue
}
