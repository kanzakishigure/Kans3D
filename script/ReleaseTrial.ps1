# Run from the release folder with Windows PowerShell 5.1.
# .\ReleaseTrial.ps1 -Target D:\Trial
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Target,
    [string]$Files,
    [string]$Previous
)
$ErrorActionPreference = 'Stop'
if (!$Files) { $Files = $PSScriptRoot }
$Files = (Get-Item -LiteralPath $Files).FullName
$Target = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Target)
$null = [IO.Directory]::CreateDirectory($Target)
$report = "$Target\ReleaseTrial.txt"
if ([IO.File]::Exists($report)) { $report = "$Target\ReleaseTrial-$([guid]::NewGuid()).txt" }
$trial = Join-Path $Target ([guid]::NewGuid().ToString('N').Substring(0,12))
$utf8 = [Text.UTF8Encoding]::new($false)
$clock = [Diagnostics.Stopwatch]::StartNew()
$stateFile = "$trial\Home\hub.json"
$preferences = "$trial\Home\preferences.json"
$project = "$trial\Game"
$setupLog = "$trial\setup.log"
$priorRegistry = $null
$failure = $null
$variables = @{
    KANS_SETUP_TEST_ROOT=$trial
    KANS_AUDIO_NULL='1'
    VK_DRIVER_FILES=''
    VK_ICD_FILENAMES=''
    DOTNET_CLI_TELEMETRY_OPTOUT='1'
    DOTNET_SKIP_FIRST_TIME_EXPERIENCE='1'
    DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE='1'
    DOTNET_MULTILEVEL_LOOKUP='0'
    MSBUILDDISABLENODEREUSE='1'
    UseSharedCompilation='false'
    NuGetAudit='false'
    KANS_RELEASE_KEY=''
}
function Add-Report([string]$message) {
    $line = '{0,7:N1} s  {1}' -f $clock.Elapsed.TotalSeconds,$message
    [IO.File]::AppendAllText($report,$line + [Environment]::NewLine,$utf8)
    Write-Host $line
}
function Read-State { [IO.File]::ReadAllText($stateFile) | ConvertFrom-Json }
function Get-Hash([string]$path) { (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash }
function Find-Setup([string]$folder) {
    $items = @(Get-ChildItem -LiteralPath $folder -Filter 'Kans3D-*-Setup.exe' -File)
    if ($items.Count -ne 1 -or $items[0].Name -notmatch '^Kans3D-(\d+\.\d+\.\d+)(?:-[A-Z-]+)?-Setup.exe$') {
        throw "Expected one offline setup in $folder"
    }
    return @{file=$items[0].FullName;version=$Matches[1]}
}
function Invoke-Program([string]$label,[string]$program,[string[]]$arguments) {
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = $current.file
    $start.WorkingDirectory = $trial
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.StandardOutputEncoding = $utf8
    $start.StandardErrorEncoding = $utf8
    foreach ($name in $variables.Keys) {
        if ($variables[$name]) { $start.EnvironmentVariables[$name] = $variables[$name] }
        else { $start.EnvironmentVariables.Remove($name) }
    }
    $quoted = foreach ($argument in (@($program) + $arguments)) {
        '"' + ($argument -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
    }
    $start.Arguments = '--trial-run ' + ($quoted -join ' ')
    $process = [Diagnostics.Process]::Start($start)
    try {
        $outTask = $process.StandardOutput.ReadToEndAsync()
        $errTask = $process.StandardError.ReadToEndAsync()
        if (!$process.WaitForExit(1800000)) { throw "$label did not finish in 30 minutes" }
        if (![Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]@($outTask,$errTask),10000)) {
            throw "$label did not close its output"
        }
        if ($process.ExitCode -eq 125) { throw "Could not start $label in a Windows job" }
        if ($process.ExitCode -eq 126) { throw "$label left a child process running" }
        $stdout = $outTask.GetAwaiter().GetResult()
        $stderr = $errTask.GetAwaiter().GetResult()
        if ($process.ExitCode) {
            $details = ($stdout + $stderr).Trim()
            if ($program -like '*Setup.exe' -and [IO.File]::Exists($setupLog)) { $details += (Get-Content -LiteralPath $setupLog -Tail 6) -join ' ' }
            throw "$label exited $($process.ExitCode). $details"
        }
        Add-Report "OK  $label"
        return $stdout.Trim()
    } finally {
        if (!$process.HasExited) {
            $process.Kill()
            if (!$process.WaitForExit(10000)) { throw "Could not stop $label" }
        }
        $process.Dispose()
    }
}
function Invoke-Setup($media,$label,[string[]]$arguments) {
    $null = Invoke-Program $label $media.file (@('/quiet','/log',$setupLog) + $arguments)
}
function Install-Engine($media) {
    Invoke-Setup $media "Install $($media.version)" @('/components','engine')
    $state = Read-State
    $folder = $state.versions.($media.version).folder
    if (!$folder -or $state.hub.hubVersion -ne $media.version) { throw 'Installed version mismatch' }
    $id = Invoke-Program 'Check installed CLI' "$folder\KansCLI.exe" @('--version') | ConvertFrom-Json
    if ($id.version -ne $media.version) { throw 'CLI version mismatch' }
    return $folder
}
function New-TrialProject($folder) {
    $created = Invoke-Program 'Create project from Blank' "$folder\KansCLI.exe" @('project','create',$project) | ConvertFrom-Json
    if (![IO.File]::Exists($created.project)) { throw 'Template did not create a project' }
    return $created.project
}
function Test-Upgrade($older) {
    $oldEngine = Install-Engine $older
    $file = New-TrialProject $oldEngine
    $before = Get-Hash $file
    [IO.File]::WriteAllText($preferences,'{"list":true,"name":true}',$utf8)
    $settings = Get-Hash $preferences
    $result = Install-Engine $current
    $state = Read-State
    if ($state.versions.($older.version).folder -ne $oldEngine -or (Get-Hash $file) -ne $before -or
        (Get-Hash $preferences) -ne $settings) { throw 'Upgrade changed the old engine, project or settings' }
    $check = Invoke-Program 'Old engine reads the existing project' "$oldEngine\KansCLI.exe" @('project','check',$file) | ConvertFrom-Json
    if ($check.error -or $check.version -ne $older.version) { throw 'Old project is no longer usable' }
    $null = Invoke-Program 'Old engine opens project' "$oldEngine\KansCLI.exe" @('project','info',$file)
    Add-Report 'OK  Original project and settings unchanged'
    return @{folder=$result;project=$file;old=$oldEngine}
}

function Show-Computer {
    $dotnet = @()
    foreach ($place in @("$env:ProgramFiles\dotnet\shared\Microsoft.NETCore.App","$env:ProgramFiles\dotnet\sdk")) {
        if ([IO.Directory]::Exists($place)) { $dotnet += (Get-ChildItem -LiteralPath $place -Directory).Name }
    }
    $vs = @()
    $locator = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if ([IO.File]::Exists($locator)) {
        $versions = Invoke-Program 'Check Visual Studio' $locator @('-all','-prerelease','-products','*','-property','installationVersion')
        if ($versions) { $vs = @($versions -split '\r?\n') }
    }
    $vc = @()
    foreach ($file in 'msvcp140.dll','vcruntime140.dll','vcruntime140_1.dll') {
        $path = "$env:SystemRoot\System32\$file"
        if ([IO.File]::Exists($path)) { $vc += "$file $((Get-Item -LiteralPath $path).VersionInfo.FileVersion)" }
    }
    $video = @()
    $class = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}'
    foreach ($key in (Get-Item -LiteralPath $class).GetSubKeyNames()) {
        if ($key -notmatch '^\d+$') { continue }
        $adapter = Get-ItemProperty -LiteralPath "$class\$key"
        if ($adapter.DriverDesc) { $video += "$($adapter.DriverDesc) $($adapter.DriverVersion)" }
    }
    $loader = [IO.File]::Exists("$env:SystemRoot\System32\vulkan-1.dll")
    foreach ($entry in ([ordered]@{'.NET runtime and SDK'=$dotnet;'Visual Studio'=$vs;'VC runtime'=$vc;'Display drivers'=$video}).GetEnumerator()) {
        $value = if ($entry.Value.Count) { $entry.Value -join ', ' } else { 'not detected' }
        Add-Report "$($entry.Key)  $value"
    }
    Add-Report "Vulkan loader present  $loader"
}

try {
    $current = Find-Setup $Files
    $catalog = [IO.File]::ReadAllText("$Files\versions.json") | ConvertFrom-Json
    Add-Report "Kans3D $($current.version) $($catalog.release)"
    if ($catalog.versions[0].id -ne $current.version) { throw 'Setup and catalog version mismatch' }
    if ($catalog.files -and (Get-Hash $current.file) -ne $catalog.files.([IO.Path]::GetFileName($current.file))) {
        throw 'Offline setup does not match the catalog'
    }
    $null = [IO.Directory]::CreateDirectory("$trial\Home")
    foreach ($name in 'APPDATA','LOCALAPPDATA','TEMP','TMP','USERPROFILE','DOTNET_CLI_HOME','NUGET_PACKAGES','NUGET_HTTP_CACHE_PATH','RestoreSources') {
        $variables[$name] = "$trial\$name"
        $null = [IO.Directory]::CreateDirectory($variables[$name])
    }
    [IO.File]::WriteAllText("$trial\.setup-test",'trial',$utf8)
    [IO.File]::WriteAllText("$trial\.private-registry",'trial',$utf8)
    [IO.File]::WriteAllText("$trial\NuGet.Config",'<configuration><packageSources><clear/></packageSources></configuration>',$utf8)
    [IO.File]::WriteAllText($stateFile,'{"versions":{},"base":"http://127.0.0.1:1"}',$utf8)
    Show-Computer
    if ($Previous) {
        $older = Find-Setup $Previous
        if ([version]$older.version -ge [version]$current.version) { throw 'Previous setup must be an older release' }
        # IN3 used a unique redirected test key before file-backed registration.
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $id = [BitConverter]::ToString($sha.ComputeHash($utf8.GetBytes($trial))).Replace('-','').ToLowerInvariant() }
        finally { $sha.Dispose() }
        $branch = "Software\KansSetupTests\$id"
        if (Test-Path -LiteralPath "HKCU:\$branch") { throw 'Trial registry folder already exists' }
        $priorRegistry = $branch
        $upgrade = Test-Upgrade $older
        $engine = $upgrade.folder
        $file = $upgrade.project
    } else {
        $engine = Install-Engine $current
        $file = New-TrialProject $engine
    }
    $hub = (Read-State).hub.folder
    $label = Invoke-Program 'Check Hub version' "$hub\KansHub.exe" @('--version')
    if ($label -ne "$($current.version) ($($catalog.build))") { throw "Wrong Hub build $label" }
    $loaded = Invoke-Program 'Hub frame' "$hub\KansHub.exe" @('--one-frame') | ConvertFrom-Json
    if ($loaded.versions.($current.version) -ne $engine) { throw 'Hub did not load the installed engine' }
    if ($Previous) {
        if ($loaded.list -ne $true -or $loaded.name -ne $true -or $loaded.versions.($older.version) -ne $upgrade.old) {
            throw 'Hub did not load the saved view or previous engine'
        }
        Add-Report 'OK  Hub loaded the saved view and both engines'
    }
    if (!$Previous) {
        $cli = "$engine\KansCLI.exe"
        $info = Invoke-Program 'Read project' $cli @('project','info',$file) | ConvertFrom-Json
        if (!$info.adapter.name) { throw "Vulkan device unavailable $($info.adapter.error)" }
        Add-Report "Vulkan device  $($info.adapter.name)"
        $steps = @(@{type='openProject';path=$file},@{type='waitFrames';n=1})
        [IO.File]::WriteAllText("$trial\frame.json",($steps | ConvertTo-Json),$utf8)
        $null = Invoke-Program 'Editor frame' "$engine\KansEditor.exe" @('--capture-script',"$trial\frame.json",'--capture-out',"$trial\frame")
        $operations = '[{"name":"script_new","args":{"name":"Trial"}},{"name":"script_build"}]'
        $build = Invoke-Program 'Compile C# script' $cli @('operations',$file,$operations,'--access','all','--headless') | ConvertFrom-Json
        if (!$build.results[1].compiled) { throw 'Script did not compile' }
        $export = Invoke-Program 'Export game' $cli @('export',$file,'--out','../Export','--configuration','Development','--scripts','CoreCLR','--no-encryption') | ConvertFrom-Json
        if ($export.status -ne 'succeeded') { throw 'Game export failed' }
        $run = Invoke-Program 'Run exported game' $cli @('export','check',"$trial\Export",'--frames','3') | ConvertFrom-Json
        if ($run.frames -ne 3) { throw 'Game did not render three frames' }
        $original = Get-Hash "$engine\KansEditor.ini"
        [IO.File]::WriteAllText("$engine\KansEditor.ini",'damaged',$utf8)
        Invoke-Setup $current 'Repair damaged editor settings' @('/repair','/engine',$current.version)
        $restored = (Read-State).versions.($current.version).folder
        if ((Get-Hash "$restored\KansEditor.ini") -ne $original) { throw 'Repair did not restore the original file' }
        Add-Report 'OK  Repaired file matches its original SHA-256'
    }
    Invoke-Setup $current 'Uninstall engine' @('/uninstall','/engine',$current.version)
    if ($Previous) { Invoke-Setup $current 'Uninstall previous engine' @('/uninstall','/engine',$older.version) }
    Invoke-Setup $current 'Uninstall Hub' @('/uninstall')
    $final = Read-State
    if ($final.hub -or @($final.versions.PSObject.Properties | Where-Object Name).Count) { throw 'Install records remain' }
    foreach ($folder in 'Local','Home','Programs','Desktop','Registry','APPDATA','LOCALAPPDATA','TEMP','TMP') {
        $base = "$trial\$folder"
        $left = @()
        if ([IO.Directory]::Exists($base)) {
            $left = @(Get-ChildItem -LiteralPath $base -Force -Recurse -File | ForEach-Object { $_.FullName.Substring($base.Length + 1) })
        }
        Add-Report "Remaining in $folder  $($left.Count) file(s)"
        foreach ($group in ($left | Group-Object { [IO.Path]::GetDirectoryName($_) })) {
            if ($group.Name -match '(^|\\)Cache(\\|$)' -and $group.Count -gt 1) {
                Add-Report "    $($group.Name)  $($group.Count) cached files"
            } else {
                foreach ($item in $group.Group) { Add-Report "    $item" }
            }
        }
        if ($folder -in 'Programs','Desktop','Registry' -and $left.Count) { throw "Unexpected files in $folder" }
        if ($folder -eq 'Local' -and ($left -match '^Kans3D\\Setup\\')) { throw 'Cached setup parts remain' }
    }
    if (![IO.File]::Exists($file)) { throw 'Uninstall removed the project' }
    Add-Report 'The project and trial output survived uninstall.'
} catch {
    $failure = $_.Exception.Message
    Add-Report "FAIL at line $($_.InvocationInfo.ScriptLineNumber)  $failure"
} finally {
    try {
        if ($priorRegistry) { [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree($priorRegistry,$false) }
        if ([IO.Directory]::Exists($trial) -and [IO.Path]::GetDirectoryName($trial) -eq $Target.TrimEnd('\')) {
            [IO.Directory]::Delete($trial,$true)
        }
        if ([IO.Directory]::Exists($trial)) { throw 'Trial folder still exists' }
        Add-Report 'Cleaned up trial files.'
    } catch {
        Add-Report "Cleanup failed  $($_.Exception.Message)"
        if (!$failure) { $failure = $_.Exception.Message }
    }
}
if ($failure) { throw $failure }
Add-Report 'PASS'

