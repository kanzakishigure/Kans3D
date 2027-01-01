# Run after building KansEditor, KansSetup, KansHubApp, KansCLI and KansPlayer in Release.
# .\script\Distribute.ps1 -Destination 'D:\Engine' -Components 'D:\dist-deps' -SdkVersion <10.0.x> -RuntimeVersion <10.0.x> -VCVersion <14.x.x.x>
# Or pass -Dotnet and -VCRedist directly. Supply -VCLicense if it is separate from the DLLs.
# -Packages writes both installers and the portable ZIP. -VCNotice supplies the Microsoft runtime terms.
# -NativeAOT accepts a restored NuGet packages directory. Only the matching win-x64 tools are copied.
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
    [string]$VCNotice,
    [string]$Packages,
    [string]$Samples,
    [string]$NativeAOT,
    [switch]$Symbols,
    [switch]$PluginSDK,
    [string]$ReleaseMark,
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
elseif ($VCNotice) {
    $noticeText = [IO.File]::ReadAllText((Get-Item -LiteralPath $VCNotice).FullName)
    if (!$noticeText.Trim()) { throw 'The Visual C++ notice is empty' }
} else { Write-Warning 'Missing Visual C++ redistribution notice. This folder is incomplete.' }
if (Test-Path -LiteralPath $destination) { throw 'Choose a new destination' }
$null = [IO.Directory]::CreateDirectory($destination)
function Copy-EngineFile([string]$source,[string]$name) {
    $target = Join-Path $destination $name
    $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
    [IO.File]::Copy($source, $target)
}
function Copy-EngineTree([string]$source,[string]$name,[switch]$AllFiles) {
    foreach ($item in Get-ChildItem -LiteralPath $source -Force) {
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Link in package input $item" }
        $relative = "$name\$($item.Name)"
        if ($item.PSIsContainer) {
            if ($relative -match '^Plugins\\[^\\]+\\Source$') { continue }
            if ($relative -notin @('Resources\Scripts','Resources\Cache') -and $item.Name -ne '.git' -and
                $relative -notmatch '^Templates\\[^\\]+\\Cache$') {
                Copy-EngineTree $item.FullName $relative -AllFiles:$AllFiles
            }
        } elseif ($AllFiles -or $item.Extension -notin @('.pdb','.ilk','.exp','.lib')) {
            Copy-EngineFile $item.FullName $relative
        }
    }
}
foreach ($program in @('KansCLI','KansPlayer','KansEditor')) {
    Copy-EngineFile "$buildRoot\$program\Release\$program.exe" "$program.exe"
    if ($Symbols) { Copy-EngineFile "$buildRoot\$program\Release\$program.pdb" "$program.pdb" }
}
foreach ($library in @('Kans3D','KansEditorCore')) {
    if (![IO.File]::Exists("$editor\$library.dll")) { throw "Missing $library.dll" }
    if ($Symbols) { Copy-EngineFile "$buildRoot\$library\Release\$library.pdb" "$library.pdb" }
}
$cache = "$buildRoot\CMakeCache.txt"
if ([IO.File]::Exists($cache) -and (Select-String -LiteralPath $cache -Pattern '^KANS_PLAYER_PROJECT:BOOL=OFF$' -Quiet)) {
    Copy-EngineFile "$buildRoot\KansPlayer\Release\KansCooked.dll" "KansCooked.dll"
    if ($Symbols) { Copy-EngineFile "$buildRoot\Kans3D\cooked\Release\KansCooked.pdb" "KansCooked.pdb" }
}
foreach ($dll in Get-ChildItem -LiteralPath $editor -Filter '*.dll') {
    if ($dll.Name -ne 'nethost.dll' -or $EngineOnly) {
        Copy-EngineFile $dll.FullName $dll.Name
    }
}
Copy-EngineFile "$editor\KansHub.exe" 'KansHub.exe'
foreach ($resource in @('KansTitlebar.png','Fonts\Fluent\Fluent.ttf','Fonts\Fluent\LICENSE',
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
    # Offline restore resolves the framework references even for CoreCLR games.
    foreach ($ref in @('Microsoft.WindowsDesktop.App.Ref','Microsoft.AspNetCore.App.Ref')) {
        Copy-EngineTree "$sdk\packs\$ref\$runtime" "dotnet\packs\$ref\$runtime"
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
elseif ($VCNotice) {
    [IO.File]::WriteAllText("$destination\Licenses\VisualC++.txt",
        "Microsoft Visual C++ Runtime $VCVersion (x64) - Microsoft Corporation`r`n`r`n$noticeText",$utf8)
}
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
if ($Samples) { Copy-EngineTree (Get-Item -LiteralPath $Samples).FullName 'Samples' }
if ($NativeAOT) {
    $NativeAOT = (Get-Item -LiteralPath $NativeAOT).FullName
    if ($EngineOnly) { throw 'NativeAOT requires the bundled SDK' }
    $tools = @{
        'microsoft.dotnet.ilcompiler' = 'build\Microsoft.NETCore.Native.targets'
        'runtime.win-x64.microsoft.dotnet.ilcompiler' = 'tools\ilc.exe'
        'microsoft.netcore.app.runtime.win-x64' = 'data\RuntimeList.xml'
        'microsoft.netcore.app.runtime.nativeaot.win-x64' = 'data\RuntimeList.xml'
        'microsoft.windowsdesktop.app.runtime.win-x64' = 'data\RuntimeList.xml'
        'microsoft.aspnetcore.app.runtime.win-x64' = 'data\RuntimeList.xml'
        'microsoft.net.illink.tasks' = 'build\Microsoft.NET.ILLink.targets'
    }
    foreach ($id in $tools.Keys) {
        $pack = "$NativeAOT\$id\$runtime"
        foreach ($file in @($tools[$id],'.nupkg.metadata',"$id.$runtime.nupkg.sha512","$id.nuspec")) {
            if (![IO.File]::Exists("$pack\$file")) { throw "Missing NativeAOT file $pack\$file" }
        }
        Copy-EngineTree $pack "dotnet\nativeaot\$id\$runtime" -AllFiles
    }
}
$patterns = Get-DistributionPatterns $roots
if ($PluginSDK) {
    $cmake = (Select-String '^CMAKE_COMMAND:INTERNAL=' $cache).Line.Split('=')[1]
    & $cmake --install $buildRoot --config Release --component SDK --prefix $destination
    if ($LASTEXITCODE) { throw 'Could not install the C++ plugin SDK' }
    if (![IO.File]::ReadAllText("$destination\SDK\include\KansBuild.h").Contains($identity.build)) {
        throw 'Plugin SDK and engine build differ'
    }
}
$inventory = [Collections.Generic.List[object]]::new()
$sizes = [ordered]@{}
function Add-EngineRecord([string]$name) {
    $file = "$destination\$name"
    $length = [IO.FileInfo]::new($file).Length
    # Keep CodeView offsets and the PDB identity intact. Rewrite only staged
    # copies, carrying the tail across blocks for paths split at a boundary.
    if ($name -match '^Kans(3D|Cooked|EditorCore|Editor|Player|CLI)\.pdb$') {
        $stream = [IO.File]::Open($file, 'Open', 'ReadWrite')
        try {
            $buffer = [byte[]]::new(16MB)
            $overlap = ($patterns | Measure-Object -Property Length -Maximum).Maximum
            $tail = ''
            while ($stream.Position -lt $length) {
                $start = $stream.Position
                $count = $stream.Read($buffer,0,$buffer.Length)
                if (!$count) { throw "Short read $file" }
                $text = $tail + $binary.GetString($buffer,0,$count)
                foreach ($pattern in $patterns) {
                    if ($text.IndexOf($pattern,[StringComparison]::OrdinalIgnoreCase) -lt 0) { continue }
                    $wide = $pattern.Contains([char]0)
                    $replacement = if ($wide) { $binary.GetString([Text.Encoding]::Unicode.GetBytes(('.' + '/' * ($pattern.Length / 2 - 1)))) }
                                   else { '.' + '/' * ($pattern.Length - 1) }
                    $text = $text.Replace($pattern,$replacement).Replace($pattern.ToUpperInvariant(),$replacement)
                }
                $end = $stream.Position
                $take = if ($end -eq $length) { $text.Length } else { $text.Length - $overlap }
                $stream.Position = $start - $tail.Length
                $stream.Write($binary.GetBytes($text),0,$take)
                $tail = $text.Substring($take)
                $stream.Position = $end
            }
        } finally { $stream.Dispose() }
    }
    # Scan large inputs in overlapping windows. A build path may straddle a boundary.
    if ($length -ge 512MB -or $name -match '\.pdb$') {
        $stream = [IO.File]::OpenRead($file)
        try {
            $buffer = [byte[]]::new(8MB)
            $overlap = ($patterns | Measure-Object -Property Length -Maximum).Maximum
            while ($stream.Position -lt $length) {
                $count = $stream.Read($buffer,0,$buffer.Length)
                if (!$count) { throw "Short read $file" }
                if ($count -lt $buffer.Length) { [Array]::Clear($buffer,$count,$buffer.Length-$count) }
                Assert-DistributionPaths $name $buffer $patterns
                if ($stream.Position -lt $length) { $stream.Position -= $overlap }
            }
        } finally { $stream.Dispose() }
        $bytes = $null
    } else { $bytes = [IO.File]::ReadAllBytes($file) }
    if ($null -ne $bytes -and $name -match '^(Kans(Editor|Hub|Player|CLI)\.exe|Kans(3D|Cooked|EditorCore)\.dll|Resources/Scripts/.*\.dll)$') {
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
    if ($null -ne $bytes) { Assert-DistributionPaths $name $bytes $patterns -VerifiedMSBuild:$verified }
    $inventory.Add([ordered]@{file=$name; bytes=$length; sha256=$hash})
    $part = $name.Split('/')[0]
    if ($part -eq $name) { $part = 'Programs' }
    $sizes[$part] += $length
}
$names = [string[]]@(Get-ChildItem -LiteralPath $destination -Recurse -File -Force |
    ForEach-Object { $_.FullName.Substring($destination.Length + 1).Replace('\','/') })
[Array]::Sort($names, [StringComparer]::Ordinal)
foreach ($name in $names) { Add-EngineRecord $name }
$info = [ordered]@{version=$identity.version; build=$identity.build; complete=(!$EngineOnly -and (!!$VCLicense -or !!$VCNotice)); componentBytes=$sizes}
if ($ReleaseMark) { $info.release = $ReleaseMark }
if ($EngineOnly) { $info['missing'] = @('.NET 10 SDK') }
else { $info['components'] = [ordered]@{sdk=$version; runtime=$runtime; visualCpp=$VCVersion} }
if (!$VCLicense -and !$VCNotice) { $info['missing'] = @($info['missing'] + @('Visual C++ redistribution licence')) }
if ($EngineOnly -and !$RuntimeGame) { $info['missing'] += 'Visual C++ runtime' }
[IO.File]::WriteAllText("$destination\version", ($info | ConvertTo-Json),$utf8)
Add-EngineRecord 'version'
[IO.File]::WriteAllText("$destination\files.json", (ConvertTo-Json -InputObject $inventory -Depth 4),$utf8)
Write-Output "Packaged $($inventory.Count) files in $destination"

if ($Packages) {
    if (!$info.complete) { throw 'Setup requires a complete engine folder' }
    . "$PSScriptRoot\SetupPackages.ps1"
    New-KansPackages $Packages "$buildRoot\KansHub\Release\KansSetup.exe" $destination $identity.version
}
