# Shared by the Release packager and the distribution regression tests.
function Assert-DistributionFiles($sdk, $vc, $version, $runtime) {
    $shared = "$sdk\shared\Microsoft.NETCore.App\$runtime"
    $hostPack = "$sdk\packs\Microsoft.NETCore.App.Host.win-x64\$runtime\runtimes\win-x64\native"
    foreach ($file in @("$sdk\dotnet.exe", "$sdk\LICENSE.txt", "$sdk\ThirdPartyNotices.txt",
        "$sdk\sdk\$version\dotnet.dll", "$sdk\sdk\$version\MSBuild.dll",
        "$sdk\sdk\$version\Microsoft.NETCoreSdk.BundledVersions.props",
        "$sdk\sdk\$version\Sdks\Microsoft.NET.Sdk\Sdk\Sdk.props",
        "$sdk\sdk\$version\Roslyn\bincore\csc.dll", "$sdk\host\fxr\$runtime\hostfxr.dll",
        "$shared\coreclr.dll", "$shared\hostpolicy.dll", "$shared\System.Private.CoreLib.dll",
        "$sdk\packs\Microsoft.NETCore.App.Ref\$runtime\ref\net10.0\System.Runtime.dll",
        "$hostPack\nethost.dll", "$hostPack\apphost.exe",
        "$vc\msvcp140.dll", "$vc\msvcp140_1.dll", "$vc\vcruntime140.dll", "$vc\vcruntime140_1.dll")) {
        if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing $file" }
    }
}

function Assert-X64File([string]$file) {
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($file))
    try {
        if ($reader.ReadUInt16() -ne 0x5a4d) { throw "Expected a Windows binary in $file" }
        $reader.BaseStream.Position = 0x3c
        $reader.BaseStream.Position = $reader.ReadUInt32()
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0x8664) {
            throw "Expected Windows x64 in $file"
        }
    } finally { $reader.Dispose() }
}

function Assert-DistributionVersions($sdk, $vc, $version, $runtime, $vcVersion) {
    $sdkDir = "$sdk\sdk\$version"
    $shared = "$sdk\shared\Microsoft.NETCore.App\$runtime"
    $native = "$sdk\packs\Microsoft.NETCore.App.Host.win-x64\$runtime\runtimes\win-x64\native"
    foreach ($file in @("$sdkDir\Roslyn\bincore\csc.runtimeconfig.json", "$sdkDir\Roslyn\bincore\csc.deps.json",
        "$sdkDir\Roslyn\bincore\Microsoft.CodeAnalysis.dll", "$sdkDir\Roslyn\bincore\Microsoft.CodeAnalysis.CSharp.dll",
        "$sdkDir\Sdks\Microsoft.NET.Sdk\Sdk\Sdk.targets", "$shared\Microsoft.NETCore.App.runtimeconfig.json")) {
        if (![IO.File]::Exists($file)) { throw "Missing $file" }
    }
    $pack = "$sdk\packs\Microsoft.NETCore.App.Ref\$runtime"
    $framework = [xml][IO.File]::ReadAllText("$pack\data\FrameworkList.xml")
    foreach ($entry in $framework.FileList.File) {
        if ($entry.Path -like 'ref/*' -and ![IO.File]::Exists("$pack\$($entry.Path)")) {
            throw "Missing reference assembly $($entry.Path)"
        }
    }
    $props = [IO.File]::ReadAllText("$sdkDir\Microsoft.NETCoreSdk.BundledVersions.props")
    $bundled = [regex]::Match($props, 'LatestRuntimeFrameworkVersion="(10\.0\.\d+)"').Groups[1].Value
    if ($runtime -ne $bundled -or $version -notin [IO.File]::ReadAllLines("$sdkDir\.version")) {
        throw "Expected SDK $version with runtime $runtime"
    }
    $deps = [IO.File]::ReadAllText("$shared\Microsoft.NETCore.App.deps.json") | ConvertFrom-Json
    $library = $deps.targets.($deps.runtimeTarget.name)."Microsoft.NETCore.App.Runtime.win-x64/$runtime"
    if (!$library) { throw "Expected the Windows x64 .NET runtime $runtime" }
    foreach ($group in @('runtime','native')) {
        foreach ($file in $library.$group.PSObject.Properties.Name) {
            if (![IO.File]::Exists("$shared\$file")) { throw "Missing runtime file $file" }
        }
    }
    foreach ($file in @("$sdk\dotnet.exe", "$sdk\host\fxr\$runtime\hostfxr.dll", "$native\nethost.dll",
        "$native\apphost.exe", "$shared\coreclr.dll", "$shared\hostpolicy.dll")) {
        Assert-X64File $file
    }
    foreach ($file in Get-ChildItem -LiteralPath $vc -File -Filter '*.dll') {
        Assert-X64File $file.FullName
        if ([version]$file.VersionInfo.FileVersion -ne [version]$vcVersion) {
            throw "Expected Visual C++ $vcVersion in $($file.Name), found $($file.VersionInfo.FileVersion)"
        }
    }
}

function Get-DistributionPatterns([string[]]$roots) {
    $binary = [Text.Encoding]::GetEncoding(28591)
    foreach ($folder in ($roots | Where-Object { $_ } | Sort-Object -Unique)) {
        foreach ($spelling in @($folder.Replace('/','\'),$folder.Replace('\','/'))) {
            foreach ($encoding in @([Text.Encoding]::UTF8,[Text.Encoding]::Unicode)) {
                $binary.GetString($encoding.GetBytes($spelling))
            }
        }
    }
}

function Assert-DistributionPaths($name, [byte[]]$bytes, $patterns, [switch]$VerifiedMSBuild) {
    $binary = [Text.Encoding]::GetEncoding(28591)
    $text = $binary.GetString($bytes)
    if ($VerifiedMSBuild) {
        # MSBuild's localized help includes this literal example. Ignore only the example, never
        # the file, and only after matching the original Microsoft assembly in the selected SDK.
        foreach ($encoding in @([Text.Encoding]::UTF8,[Text.Encoding]::Unicode)) {
            $example = $binary.GetString($encoding.GetBytes('C:\Program Files\dotnet\dotnet.exe'))
            $text = $text.Replace($example, '')
        }
    }
    foreach ($pattern in $patterns) {
        if ($text.IndexOf($pattern,[StringComparison]::OrdinalIgnoreCase) -ge 0) { throw "Build path in $name" }
    }
}
