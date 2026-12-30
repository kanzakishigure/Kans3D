# Run after building KansEditor, KansHubApp, KansCLI and KansPlayer in Release.
# .\script\Distribute.ps1 -Destination 'D:\Engine' -Components 'D:\dist-deps' -SdkVersion <10.0.x> -RuntimeVersion <10.0.x> -VCVersion <14.x.x.x>
# Or pass -Dotnet and -VCRedist directly. Supply -VCLicense if it is separate from the DLLs.
# -EngineOnly makes a preview without script compilation. -RuntimeGame can supply runtime files.
[CmdletBinding(DefaultParameterSetName='Complete')]
param(
    [Parameter(Mandatory)][string]$Destination,
    [Parameter(Mandatory,ParameterSetName='Complete')][string]$Components,
    [Parameter(Mandatory,ParameterSetName='Separate')][Alias('Sdk')][string]$Dotnet,
    [Parameter(Mandatory,ParameterSetName='Separate')][Alias('VC')][string]$VCRedist,
    [Parameter(Mandatory,ParameterSetName='Complete')][Parameter(Mandatory,ParameterSetName='Separate')]
    [ValidatePattern('^10\.0\.\d+$')][string]$SdkVersion,
    [Parameter(Mandatory,ParameterSetName='Complete')][Parameter(Mandatory,ParameterSetName='Separate')]
    [ValidatePattern('^10\.0\.\d+$')][string]$RuntimeVersion,
    [Parameter(Mandatory,ParameterSetName='Complete')][Parameter(Mandatory,ParameterSetName='Separate')]
    [ValidatePattern('^14\.\d+\.\d+\.\d+$')][string]$VCVersion,
    [string]$VCLicense,
    [Parameter(Mandatory,ParameterSetName='Preview')][switch]$EngineOnly,
    [Parameter(ParameterSetName='Preview')][string]$RuntimeGame,
    [string]$Build = 'build\kansdev'
)
. "$PSScriptRoot\DistributionInputs.ps1"
$ErrorActionPreference = 'Stop'
$root = (Get-Item -LiteralPath "$PSScriptRoot\..").FullName
$buildRoot = (Get-Item -LiteralPath $Build).FullName
$editor = "$buildRoot\KansEditor\Release"
$vendor = "$root\Kans3D\vendor"
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
$identity = & "$buildRoot\KansCLI\Release\KansCLI.exe" --version | ConvertFrom-Json
if ($LASTEXITCODE -or !$identity.build -or $identity.build -eq 'unknown') { throw 'Build the Release tools from a Git checkout first' }
$utf8 = [Text.UTF8Encoding]::new($false)
$binary = [Text.Encoding]::GetEncoding(28591)
$paths = [IO.File]::ReadAllLines("$editor\KansSource.paths")
$roots = @($root, $buildRoot, $paths[2], $paths[3], $env:VULKAN_SDK, $env:USERPROFILE)
if (!$EngineOnly) {
    if ($Components) {
        $Dotnet = Join-Path $Components 'dotnet'
        $VCRedist = Join-Path $Components 'vcredist-x64'
    }
    $sdk = (Get-Item -LiteralPath $Dotnet).FullName
    $vc = (Get-Item -LiteralPath $VCRedist).FullName
    $roots += @($sdk, $vc)
    $version = $SdkVersion
    $runtime = $RuntimeVersion
    Assert-DistributionFiles $sdk $vc $version $runtime
    Assert-DistributionVersions $sdk $vc $version $runtime $VCVersion
    if (!$VCLicense -and [IO.File]::Exists("$vc\license.txt")) { $VCLicense = "$vc\license.txt" }
}
if ($VCLicense) { $VCLicense = (Get-Item -LiteralPath $VCLicense).FullName }
else { Write-Warning 'Missing Visual C++ redistribution licence. This folder is incomplete.' }
if (Test-Path -LiteralPath $destination) { throw 'Choose a new destination' }
$null = [IO.Directory]::CreateDirectory($destination)
function Copy-EngineFile([string]$source,[string]$name) {
    $target = Join-Path $destination $name
    $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
    [IO.File]::Copy($source, $target)
}
function Copy-EngineTree([string]$source,[string]$name) {
    foreach ($item in Get-ChildItem -LiteralPath $source -Force) {
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Link in package input $item" }
        $relative = "$name\$($item.Name)"
        if ($item.PSIsContainer) {
            if ($relative -notin @('Resources\Scripts','Resources\Cache') -and $item.Name -ne '.git') {
                Copy-EngineTree $item.FullName $relative
            }
        } elseif ($item.Extension -notin @('.pdb','.ilk','.exp','.lib')) {
            Copy-EngineFile $item.FullName $relative
        }
    }
}
foreach ($program in @('KansCLI','KansPlayer','KansEditor')) {
    Copy-EngineFile "$buildRoot\$program\Release\$program.exe" "$program.exe"
}
foreach ($dll in Get-ChildItem -LiteralPath $editor -Filter '*.dll') {
    if ($dll.Name -ne 'nethost.dll' -or $EngineOnly) {
        Copy-EngineFile $dll.FullName $dll.Name
    }
}
Copy-EngineFile "$editor\KansHub.exe" 'KansHub.exe'
foreach ($resource in @('KanslogoW.png','Fonts\Fluent\Fluent.ttf','Fonts\Fluent\LICENSE',
                        'Fonts\Roboto\Roboto-Regular.ttf','Fonts\Roboto\Roboto-Bold.ttf',
                        'Fonts\NotoSansCJK\NotoSansCJK-Regular.ttc')) {
    Copy-EngineFile "$editor\HubResources\$resource" "HubResources\$resource"
}
Copy-EngineFile "$editor\KansEditor.ini" 'KansEditor.ini'
foreach ($name in @('Resources','Templates','Plugins')) { Copy-EngineTree "$editor\$name" $name }
Copy-EngineTree "$buildRoot\KansScriptCore\Release" 'Resources\Scripts'
foreach ($dir in @('Resources\Scripts','Resources\Scripts\Game')) {
    foreach ($name in @('ScriptCore.dll','ScriptCore.runtimeconfig.json','KansScriptCore.Generators.dll')) {
        if (![IO.File]::Exists("$destination\$dir\$name")) { throw "Missing $dir\$name" }
    }
}
Copy-EngineFile "$root\LICENSE" 'Licenses\Kans3D.txt'
foreach ($dir in Get-ChildItem $vendor -Directory) {
    foreach ($file in Get-ChildItem $dir.FullName -File | Where-Object Name -Match '^(LICENSE|COPYING|NOTICE|THIRDPARTY)') {
        Copy-EngineFile $file.FullName "Licenses\$($dir.Name)\$($file.Name)"
    }
}
Copy-EngineTree "$vendor\json\LICENSES" 'Licenses\json\LICENSES'
$stb = [IO.File]::ReadAllText("$vendor\stb_image\stb_image.h")
[IO.File]::WriteAllText("$destination\Licenses\stb_image.txt",$stb.Substring($stb.LastIndexOf('This software is available under 2 licenses')), $utf8)
$mit = [IO.File]::ReadAllText("$vendor\json\LICENSES\MIT.txt")
[IO.File]::WriteAllText("$destination\Licenses\spdlog.txt",$mit.Replace('<year> <copyright holders>', '2015-present, Gabi Melman & spdlog contributors'),$utf8)
if (!$EngineOnly) {
    foreach ($name in @('dotnet.exe','LICENSE.txt','ThirdPartyNotices.txt')) { Copy-EngineFile "$sdk\$name" "dotnet\$name" }
    foreach ($name in @("sdk\$version","host\fxr\$runtime","shared\Microsoft.NETCore.App\$runtime",
        "packs\Microsoft.NETCore.App.Host.win-x64\$runtime","packs\Microsoft.NETCore.App.Ref\$runtime")) {
        Copy-EngineTree "$sdk\$name" "dotnet\$name"
    }
    foreach ($file in Get-ChildItem -LiteralPath $vc -File -Filter '*.dll') { Copy-EngineFile $file.FullName $file.Name }
    Copy-EngineFile "$sdk\packs\Microsoft.NETCore.App.Host.win-x64\$runtime\runtimes\win-x64\native\nethost.dll" 'nethost.dll'
} elseif ($RuntimeGame) {
    $game = (Get-Item -LiteralPath $RuntimeGame).FullName
    $manifest = [IO.File]::ReadAllText("$game\.kans-export.json") | ConvertFrom-Json
    if ($manifest.engineBuild -ne $identity.build) { throw 'Use a game exported with this build' }
    foreach ($record in $manifest.files.PSObject.Properties) {
        if ($null -ne $record.Value -and $record.Name -match '^(dotnet/|(?:vcruntime|msvcp|concrt|vcomp)14[0-9_]+\.dll$|Licenses/Dotnet(?:ThirdParty)?\.txt$)') {
            $name = $record.Name
            if ($name.Contains('..') -or $name.Contains(':')) { throw "Invalid export name $name" }
            $path = "$game\$name"
            if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $record.Value.sha256) {
                throw "Export file changed: $name"
            }
            Copy-EngineFile $path $name
        }
    }
    if (![IO.Directory]::Exists("$destination\dotnet\host\fxr")) { throw 'This export has no .NET runtime' }
}
if ($VCLicense) { Copy-EngineFile $VCLicense 'Licenses\VisualC++.txt' }
foreach ($library in @('SPIRV-Cross','SPIRV-Tools','Vulkan-Loader')) {
    Copy-EngineFile "$vendor\json\LICENSES\Apache-2.0.txt" "Licenses\$library.txt"
}
# Inventory linked dependencies explicitly, including ones whose licences are nested.
foreach ($notice in @('assimp/LICENSE','bc7enc_rdo/LICENSE','entt/LICENSE','ffmpeg-bin/LICENSE.txt',
    'FidelityFX-FSR3/LICENSE.txt','GLFW/LICENSE.md','glm/copying.txt','harfbuzz/COPYING',
    'imgui/LICENSE.txt','json/LICENSE.MIT','meshoptimizer/LICENSE.md','miniaudio/LICENSE',
    'msdfgen/LICENSE.txt','PhysX/LICENSE.md','shaderc/LICENSE','spdlog.txt','stb_image.txt',
    'tracy/LICENSE','VulkanMemoryAllocator/LICENSE.txt','yaml-cpp/LICENSE',
    'SPIRV-Cross.txt','SPIRV-Tools.txt','Vulkan-Loader.txt')) {
    if (![IO.File]::Exists("$destination\Licenses\$notice")) { throw "Missing licence $notice" }
}
$patterns = Get-DistributionPatterns $roots
$inventory = [Collections.Generic.List[object]]::new()
$sizes = [ordered]@{}
function Add-EngineRecord([string]$name) {
    $file = "$destination\$name"
    $bytes = [IO.File]::ReadAllBytes($file)
    if ($name -match '^(Kans(Editor|Hub|Player|CLI)\.exe|Resources/Scripts/.*\.dll)$') {
        # MSVC profiling strings have explicit lengths. Preserve byte counts, PE offsets and PDB identifiers.
        $text = $binary.GetString($bytes)
        foreach ($spelling in @($root,$root.Replace('\','/'))) {
            $prefix = $binary.GetString($utf8.GetBytes($spelling))
            $text = $text.Replace($prefix, ('.' + ('/' * ($prefix.Length - 1))))
        }
        $bytes = $binary.GetBytes($text)
        [IO.File]::WriteAllBytes($file, $bytes)
    }
    $hash = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant()
    $verified = $false
    if (!$EngineOnly -and $name -match '^dotnet/sdk/[^/]+/(?:.*/)?Microsoft\.Build(?:\.resources)?\.dll$') {
        $original = Join-Path $sdk $name.Substring('dotnet/'.Length)
        $assembly = [Reflection.AssemblyName]::GetAssemblyName($original)
        $token = [BitConverter]::ToString($assembly.GetPublicKeyToken()).Replace('-','')
        $verified = $assembly.Name -in @('Microsoft.Build','Microsoft.Build.resources') -and
                    $token -eq 'b03f5f7f11d50a3a' -and
                    $hash -eq (Get-FileHash -LiteralPath $original -Algorithm SHA256).Hash
    }
    Assert-DistributionPaths $name $bytes $patterns -VerifiedMSBuild:$verified
    $inventory.Add([ordered]@{file=$name; bytes=$bytes.LongLength; sha256=$hash})
    $part = $name.Split('/')[0]
    if ($part -eq $name) { $part = 'Programs' }
    $sizes[$part] += $bytes.LongLength
}
$names = [string[]]@(Get-ChildItem -LiteralPath $destination -Recurse -File -Force |
    ForEach-Object { $_.FullName.Substring($destination.Length + 1).Replace('\','/') })
[Array]::Sort($names, [StringComparer]::Ordinal)
foreach ($name in $names) { Add-EngineRecord $name }
$info = [ordered]@{version=$identity.version; build=$identity.build; complete=(!$EngineOnly -and !!$VCLicense); componentBytes=$sizes}
if ($EngineOnly) { $info['missing'] = @('.NET 10 SDK') }
else { $info['components'] = [ordered]@{sdk=$version; runtime=$runtime; visualCpp=$VCVersion} }
if (!$VCLicense) { $info['missing'] = @($info['missing'] + @('Visual C++ redistribution licence')) }
if ($EngineOnly -and !$RuntimeGame) { $info['missing'] += 'Visual C++ runtime' }
[IO.File]::WriteAllText("$destination\version", ($info | ConvertTo-Json),$utf8)
Add-EngineRecord 'version'
[IO.File]::WriteAllText("$destination\files.json", (ConvertTo-Json -InputObject $inventory -Depth 4),$utf8)
Write-Output "Packaged $($inventory.Count) files in $destination"
