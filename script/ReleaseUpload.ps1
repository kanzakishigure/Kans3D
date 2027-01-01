[CmdletBinding()]
param([Parameter(Mandatory)][string]$Files,[switch]$DryRun)
$ErrorActionPreference = 'Stop'
$folder = (Get-Item -LiteralPath $Files).FullName
$path = "$folder\versions.json"
$catalog = [IO.File]::ReadAllText($path) | ConvertFrom-Json
if ($catalog.release -cne 'RELEASE' -or $catalog.testPublicKey) { throw 'Cannot upload a TEST or DIRTY release' }
$version = $catalog.versions[0].id
if ($version -notmatch '^\d+\.\d+\.\d+$' -or $catalog.build -notmatch '^[a-f0-9]{40}$') { throw 'Invalid release identity' }
& "$PSScriptRoot\..\build\kansrel\KansHub\Release\KansHubKey.exe" verify-release $path
if ($LASTEXITCODE) { throw 'Invalid production signature' }
foreach ($required in "Kans3D-$version-Setup.exe","KansHubSetup-$version.exe",'ReleaseTrial.ps1','ReleaseNotes.txt') {
    if (!$catalog.files.$required) { throw "Missing release asset $required" }
}
$portable = "Kans3D-$version-portable.zip"
if (!$catalog.files.$portable -and !$catalog.files.("$portable.json")) { throw "Missing release asset $portable" }
$assets = @('versions.json','versions.json.sig','Summary.txt')
foreach ($file in $catalog.files.PSObject.Properties) {
    $name = $file.Name
    if ($name -notmatch '^[A-Za-z0-9][A-Za-z0-9._-]+$' -or $name -match 'TEST|DIRTY' -or
        (Get-FileHash -LiteralPath "$folder\$name" -Algorithm SHA256).Hash -ne $file.Value) { throw "Invalid release asset $name" }
    $assets += $name
}
$expected = foreach ($name in ($assets | Sort-Object)) {
    "$((Get-FileHash -LiteralPath "$folder\$name" -Algorithm SHA256).Hash.ToLowerInvariant())  $name"
}
if (Compare-Object $expected ([IO.File]::ReadAllLines("$folder\SHA256SUMS.txt"))) { throw 'Invalid release checksums' }
$assets += 'SHA256SUMS.txt'
$arguments = @('release','create',"v$version",'--draft','--target',$catalog.build,'--title',"Kans3D $version",'--notes-file',"$folder\ReleaseNotes.txt")
foreach ($name in ($assets | Sort-Object)) { $arguments += "$folder\$name" }
Write-Host ('gh ' + (($arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '))
if ($DryRun) { return }
if ((Read-Host "Type DRAFT to send these files to a GitHub draft for v$version") -cne 'DRAFT') { throw 'Draft cancelled' }
Push-Location "$PSScriptRoot\.."
try {
    & gh.exe @arguments
    if ($LASTEXITCODE) { throw "gh failed with exit code $LASTEXITCODE" }
} finally { Pop-Location }
