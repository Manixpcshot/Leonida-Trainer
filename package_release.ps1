# Bundles the release: dist/LeonidaTrainer-v<version>-win64.zip plus, when the setup has been
# built, dist/LeonidaTrainer-Setup-v<version>.exe. SHA256SUMS.txt covers everything shipped.
param(
    [string]$Version,
    [string]$SetupExe
)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
if (-not $Version) {
    $header = Get-Content (Join-Path $root "build/gen/version.h") -Raw
    if ($header -notmatch 'LEONIDATRAINER_VERSION_STRING "([^"]+)"') { throw "No version in build/gen/version.h (configure the build first)" }
    $Version = "v" + $Matches[1]
}
# The license files travel with the binary, as the GPL and the MIT terms require.
$files = @(
    (Join-Path $root "build/Release/LeonidaTrainer.asi"),
    (Join-Path $root "LICENSE"),
    (Join-Path $root "THIRD_PARTY_NOTICES.md")
)
foreach ($f in $files) {
    if (-not (Test-Path $f)) { throw "Missing required file: $f (run the Release build first)" }
}

$dist = Join-Path $root "dist"
New-Item -ItemType Directory -Force $dist | Out-Null
$zip = Join-Path $dist "LeonidaTrainer-$Version-win64.zip"
Compress-Archive -Path $files -DestinationPath $zip -Force

$shipped = @($zip, $files[1])
if ($SetupExe) {
    if (-not (Test-Path $SetupExe)) { throw "Missing setup exe: $SetupExe" }
    $setup = Join-Path $dist "LeonidaTrainer-Setup-$Version.exe"
    Copy-Item $SetupExe $setup -Force
    $shipped += $setup
}

$sumsPath = Join-Path $dist "SHA256SUMS.txt"
# LICENSE is listed too, so the extracted copy can be checked against the release.
$shipped | ForEach-Object { "{0}  {1}" -f (Get-FileHash $_ -Algorithm SHA256).Hash.ToLower(), (Split-Path $_ -Leaf) } |
    Set-Content -Encoding ascii $sumsPath
Write-Host "Created $zip"
Get-Content $sumsPath | ForEach-Object { Write-Host $_ }
