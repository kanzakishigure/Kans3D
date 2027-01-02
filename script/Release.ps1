# Windows PowerShell 5.1. Use -Step to repeat a stage with its existing inputs.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^\d+\.\d+\.\d+$')][string]$Version,
    [string]$Out = ".codex-tmp\release",
    [string]$Previous,
    [string]$Components,
    [string]$NativeAOT,
    [string]$Samples,
    [string]$Key = $env:KANS_RELEASE_KEY,
    [switch]$AllowDirty,
    [ValidateSet('All','Check','Build','Tests','Distribution','Packages','Artifacts','Notes','Catalog','Upgrade','Finish')]
    [string]$Step = 'All'
)
$ErrorActionPreference = 'Stop'
$root = (Get-Item -LiteralPath "$PSScriptRoot\..").FullName
# All stages use the same isolated tree. A clean build must never remove daily binaries.
$build = "$root\build\kansrel"
function Full-Path($path) {
    $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($path)
}
$Out = (Full-Path $Out).TrimEnd('\')
if (!$Components) { $Components = Join-Path $root '..\tools\dist-deps' }
$Components = Full-Path $Components
if ($Previous) { $Previous = Full-Path $Previous }
if ($Key) { $Key = Full-Path $Key }
if ($NativeAOT) { $NativeAOT = Full-Path $NativeAOT }
if ($Samples) { $Samples = Full-Path $Samples }
$work = "$root\.codex-tmp\in6-$Version"
$engine = "$work\engine"
$packages = "$work\packages"
$utf8 = [Text.UTF8Encoding]::new($false)
$timer = [Diagnostics.Stopwatch]::StartNew()
$times = [ordered]@{}
$tool = "$build\KansHub\Release\KansHubKey.exe"
$environment = @{}
function Set-LocalVariable($name,$value) {
    if (!$environment.ContainsKey($name)) { $environment[$name] = [Environment]::GetEnvironmentVariable($name) }
    [Environment]::SetEnvironmentVariable($name,$value)
}
function Write-Text($file,$text) { [IO.File]::WriteAllText($file,$text,$utf8) }
function Read-Json($file) { [IO.File]::ReadAllText($file) | ConvertFrom-Json }
function Get-Digest($file) { (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant() }
function Assert-Space {
    foreach ($path in @($work,$Out)) {
        $drive = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($path))
        if ($drive.AvailableFreeSpace -lt 10GB) { throw "Less than 10 GB free on $drive" }
    }
}
function Reset-Stage($path) {
    if ([IO.Path]::GetDirectoryName($path) -ne $work) { throw "Unexpected stage $path" }
    if ([IO.Directory]::Exists($path)) { [IO.Directory]::Delete($path,$true) }
}
function Invoke-Stage($name,[scriptblock]$action) {
    if ($Step -notin 'All',$name) { return }
    Assert-Space
    Write-Host "Starting $name"
    $watch = [Diagnostics.Stopwatch]::StartNew()
    try {
        & $action
        $times[$name] = [math]::Round($watch.Elapsed.TotalSeconds,2)
        if ($name -ne 'Finish') {
            Write-Text "$work\times.json" (@{build=$revision;release=$mark;seconds=$times} | ConvertTo-Json)
        }
        Write-Host "$name took $($times[$name]) s"
    } catch { throw "$name failed at line $($_.InvocationInfo.ScriptLineNumber). $($_.Exception.Message)" }
}
function Invoke-BuildTool($log,[string[]]$arguments) {
    $ErrorActionPreference = 'Continue'
    & $cmake @arguments *> "$work\$log.log"
    if ($LASTEXITCODE) {
        if ($log -eq 'configure') { Get-Content -LiteralPath "$work\$log.log" -Tail 20 | Write-Host }
        throw "CMake $log exited $LASTEXITCODE. See $work\$log.log"
    }
}
function Invoke-Filters($groups) {
    for ($index = 0; $index -lt $groups.Count; $index += 3) {
        $jobs = @()
        try {
            foreach ($group in ($groups | Select-Object -Skip $index -First 3)) {
                $dir = "$work\$($group.name)"
                Reset-Stage $dir
                $null = [IO.Directory]::CreateDirectory($dir)
                foreach ($name in 'TEMP','TMP','APPDATA','LOCALAPPDATA','DOTNET_CLI_HOME') {
                    $null = [IO.Directory]::CreateDirectory("$dir\$name")
                    Set-LocalVariable $name "$dir\$name"
                }
                Set-LocalVariable KANS_TEST_DISTRIBUTION $group.distribution
                Set-LocalVariable KANS_SETUP_ARTIFACTS $group.artifacts
                $program = "$build\test\$($group.program).exe"
                $process = Start-Process -FilePath $program -ArgumentList "--gtest_filter=$($group.filter)" -PassThru -WindowStyle Hidden -WorkingDirectory $dir -RedirectStandardOutput "$dir\tests.log" -RedirectStandardError "$dir\errors.log"
                $null = $process.Handle
                $jobs += @{process=$process;dir=$dir}
            }
        } finally {
            foreach ($job in $jobs) { $job.process.WaitForExit() }
            foreach ($name in 'TEMP','TMP') { Set-LocalVariable $name $work }
            foreach ($name in 'APPDATA','LOCALAPPDATA','DOTNET_CLI_HOME','KANS_TEST_DISTRIBUTION','KANS_SETUP_ARTIFACTS') {
                Set-LocalVariable $name $environment[$name]
            }
        }
        $failures = @()
        foreach ($job in $jobs) {
            $log = "$($job.dir)\tests.log"
            if ($job.process.ExitCode -or !(Select-String -LiteralPath $log -Pattern '^\[  PASSED  \] [1-9]' -Quiet) -or
                (Select-String -LiteralPath $log -Pattern '^\[\s+(FAILED|SKIPPED)\s+\]' -Quiet)) { $failures += $log }
            $job.process.Dispose()
        }
        if ($failures.Count) { throw "Check test logs $failures" }
    }
}
function Get-ReleaseNotes {
    $tag = git tag --merged HEAD | Where-Object {
        $_ -match '^v?\d+\.\d+\.\d+$' -and [version]($_.TrimStart('v')) -lt [version]$Version
    } | Sort-Object { [version]($_.TrimStart('v')) } -Descending | Select-Object -First 1
    if ($LASTEXITCODE) { throw 'Cannot read release tags' }
    $range = if ($tag) { "$tag..HEAD" } else { 'HEAD' }
    $subjects = @(git log $range --no-merges --format=%s)
    if ($LASTEXITCODE) { throw 'Cannot read release commits' }
    # Use a fixed vocabulary. Never publish an author, ticket, path or free-form message.
    $topics = [ordered]@{
        'The editor shows a new loading window and opens once the start scene is complete.' = 'new loading window'
        'The editor and the tools it starts no longer open a console window.' = 'no console windows'
        'The world axes and the grid no longer flicker with TAA.' = 'grid stays still under TAA'
        'Closing the Hub window keeps the Hub in the notification area and downloads continue.' = 'keeps the Hub in the notification area'
        'Plugins can announce their pipelines, which are then built while the game loads.' = 'plugins announce their pipelines'
        'Windows setup supports offline installs, repair and removal.' = '^(?=.*Windows)(?=.*offline)(?=.*setup)(?=.*repair)(?=.*removal)'
        'The Hub installs multiple engine versions side by side and resumes downloads.' = '^(?=.*side by side)(?=.*downloads that resume)'
        'Projects retain their engine version when opened from the Hub.' = 'projects keep their engine version'
        'The portable engine includes its own .NET SDK.' = 'engine folder.*own .NET SDK'
        'The 2D editor supports grid and pixel snapping.' = '2D view.*grid and pixel snapping'
        'Tilemaps support brushes, collision and lighting.' = 'tilemaps.*brushes.*collision.*light'
        '2D physics reports events to C# scripts.' = '2D physics.*C# events'
        'The exported player loads later levels in the background.' = 'exported games.*later levels.*background'
        'Reading the playback clock no longer waits for the audio thread.' = 'playback clock.*never waits.*audio thread'
    }
    $areas = @{}
    foreach ($subject in $subjects) {
        $area = 'Other changes'
        if ($subject -match '^\w+\((hub|editor|engine|render|audio|physics|2d|3d|script|player|cli|build|ui|export|assets|plugins|animation|tests?)\)') {
            $area = $Matches[1].ToLowerInvariant()
        }
        if (!$areas.ContainsKey($area)) { $areas[$area] = @{feat=0;fix=0;other=0} }
        $kind = if ($subject -match '^(feat|fix)\b') { $Matches[1] } else { 'other' }
        $areas[$area][$kind]++
    }
    "Kans3D $Version $mark"
    if ($tag) { "Changes since $tag" } else { 'Changes through the first release' }
    foreach ($topic in $topics.GetEnumerator()) {
        if ($subjects -match $topic.Value) { "- $($topic.Key)" }
    }
    ""
    "Commit history ($($subjects.Count) non-merge commits)"
    "Area                 Features   Fixes   Other"
    foreach ($area in ($areas.Keys | Sort-Object)) {
        $counts = $areas[$area]
        '{0,-20} {1,8} {2,7} {3,7}' -f $area,$counts.feat,$counts.fix,$counts.other
    }
}
. "$PSScriptRoot\ReleaseInputs.ps1"
function Assert-Build {
    Assert-BuildIdentity
    $before = $env:LOCALAPPDATA
    $roaming = $env:APPDATA
    try {
        $env:APPDATA = $work
        $env:LOCALAPPDATA = $work
        $identity = & "$build\KansCLI\Release\KansCLI.exe" --version | ConvertFrom-Json
        if ($LASTEXITCODE -or $identity.version -cne $Version -or $identity.build -cne $revision) { throw 'CLI build or version mismatch' }
        foreach ($program in 'KansEditor','KansPlayer','KansHub') {
            $folder = if ($program -eq 'KansHub') { 'KansEditor' } else { $program }
            $label = & "$build\$folder\Release\$program.exe" --version | Select-Object -Last 1
            if ($LASTEXITCODE -or !$label -or $label.Trim() -cne "$Version ($revision)") { throw "$program build or version mismatch" }
        }
    } finally {
        $env:LOCALAPPDATA = $before
        $env:APPDATA = $roaming
    }
}
function Assert-Distribution {
    $info = Read-Json "$engine\version"
    if (!$info.complete -or $info.version -cne $Version -or $info.build -cne $revision -or $info.release -cne $mark) {
        throw 'Distribution build, version or release mark mismatch'
    }
}
Push-Location $root
try {
    $header = [IO.File]::ReadAllText("$root\Kans3D\src\Kans3D\Core\Engine.h")
    if ($header -notmatch 'EngineVersion\s*=\s*"([^"]+)"' -or $Matches[1] -cne $Version) { throw 'Engine version mismatch' }
    Set-LocalVariable KANS_RELEASE_KEY $null
    $changes = @(git status --porcelain --ignore-submodules=none)
    if ($LASTEXITCODE) { throw 'Cannot check the working tree' }
    if ($changes.Count -and !$AllowDirty) { throw 'Dirty working tree. Use -AllowDirty only for a trial.' }
    $revision = git rev-parse --verify HEAD
    if ($LASTEXITCODE) { throw 'Cannot read the build revision' }
    if ($Key -and (![IO.File]::Exists($Key) -or $Key.StartsWith("$root\",[StringComparison]::OrdinalIgnoreCase))) {
        throw 'Use an existing signing key outside the repository'
    }
    if ($Key) {
        foreach ($source in $Samples,$Components,$NativeAOT) {
            if ($source -and $Key.StartsWith($source.TrimEnd('\') + '\',[StringComparison]::OrdinalIgnoreCase)) {
                throw 'Keep the signing key outside package inputs'
            }
        }
    }
    $mark = if (!$Key) { 'TEST' } else { 'RELEASE' }
    if ($changes.Count) { $mark += '-DIRTY' }
    Write-Host "Kans3D $Version $mark"
    if ($Step -eq 'Check') { return }
    if ($Step -in 'All','Finish' -and (Test-Path -LiteralPath $Out)) { throw "Choose a new release folder. $Out already exists." }
    $null = [IO.Directory]::CreateDirectory($work)
    if ($Step -ne 'All' -and [IO.File]::Exists("$work\times.json")) {
        $saved = Read-Json "$work\times.json"
        if ($saved.build -eq $revision -and $saved.release -eq $mark) {
            foreach ($entry in $saved.seconds.PSObject.Properties) { $times[$entry.Name] = $entry.Value }
        }
    }
    foreach ($name in 'TEMP','TMP') { Set-LocalVariable $name $work }
    foreach ($name in 'VK_DRIVER_FILES','VK_ICD_FILENAMES','KANS_RELEASE_KEY') { Set-LocalVariable $name $null }
    Set-LocalVariable KANS_AUDIO_NULL '1'
    Invoke-Stage Build {
        if ([IO.Directory]::Exists($build)) {
            if ([IO.File]::GetAttributes($build) -band [IO.FileAttributes]::ReparsePoint) {
                throw "Linked release build folder $build"
            }
            [IO.File]::Delete("$build\release-build.json")
        }
        $cmake = 'cmake'
        $configure = @('-S',$root,'-B',$build)
        # Reuse the daily toolchain and project options, never its generated paths or outputs.
        $daily = "$root\build\kansdev\CMakeCache.txt"
        if ([IO.File]::Exists($daily)) {
            switch -Regex ([IO.File]::ReadAllLines($daily)) {
                '^CMAKE_COMMAND:INTERNAL=(.+)$' { $cmake = $Matches[1] }
                '^CMAKE_GENERATOR:INTERNAL=(.+)$' { $configure += '-G',$Matches[1] }
                '^CMAKE_GENERATOR_PLATFORM:INTERNAL=(.+)$' { $configure += '-A',$Matches[1] }
                '^CMAKE_GENERATOR_TOOLSET:INTERNAL=(.+)$' { $configure += '-T',$Matches[1] }
                '^CMAKE_GENERATOR_INSTANCE:INTERNAL=(.+)$' { $configure += "-DCMAKE_GENERATOR_INSTANCE=$($Matches[1])" }
                '^(KANS_\w+|DOTNET|CMAKE_TOOLCHAIN_FILE):(BOOL|STRING|FILEPATH|PATH)=' { $configure += "-D$_" }
            }
        }
        $configure += '-DKANS_RELEASE_IPO:BOOL=ON','-DKANS_BUILD_TESTS:BOOL=ON','-DKANS_BUILD_HUB:BOOL=ON','-DKANS_BUILD_CLI:BOOL=ON'
        $configure += '-DKANS_REQUIRE_RELEASE_COMPONENTS:BOOL=ON','-DKANS_STEAM_AUDIO_MODE:STRING=ON',
                      '-DKANS_VIDEO_FFMPEG:BOOL=ON','-DKANS_ENABLE_SCRIPTING:BOOL=ON'
        Invoke-BuildTool configure $configure
        Clear-ReleaseInputs
        Invoke-BuildTool build @('--build',$build,'--config','Release','--clean-first','--target','KansHubTests','KansHubKey','KansCliTests','KansPlayer','--','/m:1','/nr:false')
        Save-BuildIdentity
        Assert-Build
    }
    Invoke-Stage Tests {
        Assert-Build
        # This test checks WindowFromPoint and must own the foreground.
        Invoke-Filters @(@{name='Pointer';program='KansHub\Release\KansHubTests';filter='HubDownload.PointerInstallAfterRemovalAtHighDpi'})
        # ProjectInput moves the real cursor and needs focus. Setup windows can steal it.
        Invoke-Filters @(
            @{name='Hub';program='KansHub\Release\KansHubTests';filter='Hub*.*:ProjectInput.*:LauncherModel.*-HubDownload.PointerInstallAfterRemovalAtHighDpi'}
        )
        Invoke-Filters @(
            @{name='Setup';program='KansHub\Release\KansHubTests';filter='WindowsSetup.*:ReleaseCommand.*'},
            @{name='CLI';program='Release\KansCliTests';filter='KansCLI.ProjectVersion*:KansCLI.NoProjectStartsHub:KansCLI.*Export*'}
        )
    }
    Invoke-Stage Distribution {
        Assert-Build
        $sdk = @(Get-ChildItem "$Components\dotnet\sdk" -Directory -Filter '10.0.*')
        $runtime = @(Get-ChildItem "$Components\dotnet\host\fxr" -Directory -Filter '10.0.*')
        if ($sdk.Count -ne 1 -or $runtime.Count -ne 1) { throw 'Supply one SDK and runtime in the components folder' }
        $vc = (Get-Item "$Components\vcredist-x64\vcruntime140.dll").VersionInfo.FileVersion
        $options = @{Components=$Components;SdkVersion=$sdk[0].Name;RuntimeVersion=$runtime[0].Name;VCVersion=$vc}
        if ($NativeAOT) { $options.NativeAOT = $NativeAOT }
        if ($Samples) { $options.Samples = $Samples }
        Write-Text "$work\vc-notice.txt" "Microsoft Visual C++ Redistributable. Copyright (c) Microsoft Corporation. All rights reserved. Microsoft Software License Terms apply. https://visualstudio.microsoft.com/license-terms/"
        Reset-Stage "$work\distribution.partial"
        & "$PSScriptRoot\Distribute.ps1" @options -Symbols -PluginSDK -VCNotice "$work\vc-notice.txt" -ReleaseMark $mark -Destination "$work\distribution.partial" -Build $build
        Reset-Stage $engine
        [IO.Directory]::Move("$work\distribution.partial",$engine)
        Assert-Distribution
        Invoke-Filters @(@{name='Portable';program='Release\KansCliTests';filter='KansCLI.PortableExport';distribution=$engine})
    }
    Invoke-Stage Packages {
        Assert-BuildIdentity
        Assert-Distribution
        . "$PSScriptRoot\SetupPackages.ps1"
        Reset-Stage "$work\packages.partial"
        New-KansPackages "$work\packages.partial" "$build\KansHub\Release\KansSetup.exe" $engine $Version -ReleaseMark $mark
        Save-PackageInventory "$work\packages.partial"
        Reset-Stage $packages
        [IO.Directory]::Move("$work\packages.partial",$packages)
    }
    Invoke-Stage Artifacts {
        $filter = 'SetupArtifacts.ReleaseFiles:SetupArtifacts.PluginTeam'
        $manifest = Read-Json "$packages\versions.json"
        if ($manifest.versions[0].components.nativeaot) {
            $vs = [IO.File]::ReadAllLines("$build\KansEditor\Release\KansSource.paths")[2]
            # NativeAOT uses the x64 platform linker and SDK from the build host.
            $before = [Environment]::GetEnvironmentVariables()
            try {
                & "$vs\Common7\Tools\Launch-VsDevShell.ps1" -SkipAutomaticLocation -Arch amd64 -HostArch amd64 | Out-Null
                if (!(Get-Command link.exe -ErrorAction SilentlyContinue)) { throw 'Visual Studio x64 linker is missing' }
                Invoke-Filters @(@{name='Native';program='KansHub\Release\KansHubTests';filter='SetupArtifacts.NativeExport';artifacts=$packages})
            } finally {
                foreach ($item in [Environment]::GetEnvironmentVariables().Keys) {
                    if ($before[$item] -cne [Environment]::GetEnvironmentVariable($item)) {
                        [Environment]::SetEnvironmentVariable($item,$before[$item])
                    }
                }
            }
        }
        Invoke-Filters @(@{name='Artifacts';program='KansHub\Release\KansHubTests';filter=$filter;artifacts=$packages})
    }
    Invoke-Stage Notes {
        Write-Text "$work\ReleaseNotes.txt" ((Get-ReleaseNotes) -join [Environment]::NewLine)
    }
    if ($Step -notin 'All','Catalog','Upgrade','Finish') { return }
    . "$PSScriptRoot\ReleaseFiles.ps1"
    Invoke-Stage Catalog { New-ReleaseCatalog }
    if ($Previous -or $Step -eq 'Upgrade') {
        Invoke-Stage Upgrade {
            if (!$Previous) { throw 'Supply -Previous for the upgrade check' }
            & "$PSScriptRoot\ReleaseTrial.ps1" -Target "$work\upgrade" -Files $packages -Previous $Previous
        }
    }
    Invoke-Stage Finish { Complete-Release }
} finally {
    foreach ($name in $environment.Keys) { [Environment]::SetEnvironmentVariable($name,$environment[$name]) }
    Pop-Location
}
