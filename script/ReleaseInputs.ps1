# Only generated distribution inputs belong here. Keep other targets, logs
# and the build system itself intact.
function Clear-ReleaseInputs {
    $editor = "$build\KansEditor\Release"
    $managed = "$build\KansScriptCore\Release"
    $dirs = @("$editor\Plugins","$editor\Resources","$editor\Templates","$editor\HubResources",$managed)
    foreach ($dir in $dirs) {
        for ($path = $dir; $path -ne $root; $path = [IO.Path]::GetDirectoryName($path)) {
            if (!$path -or !$path.StartsWith("$root\",[StringComparison]::OrdinalIgnoreCase)) {
                throw 'Expected the local build folder'
            }
            if ([IO.Directory]::Exists($path) -and ([IO.File]::GetAttributes($path) -band [IO.FileAttributes]::ReparsePoint)) {
                throw "Linked build folder $path"
            }
        }
    }
    foreach ($dir in $dirs) {
        if ([IO.Directory]::Exists($dir)) { [IO.Directory]::Delete($dir,$true) }
    }
    if ([IO.Directory]::Exists($editor)) {
        foreach ($dll in [IO.Directory]::GetFiles($editor,'*.dll')) { [IO.File]::Delete($dll) }
    }
}

function Get-ProgramHashes {
    $hashes = [ordered]@{}
    foreach ($file in 'KansCLI\Release\KansCLI.exe','KansEditor\Release\KansEditor.exe','KansEditor\Release\KansHub.exe',
                      'KansEditor\Release\Kans3D.dll','KansEditor\Release\KansEditorCore.dll',
                      'KansPlayer\Release\KansPlayer.exe','KansHub\Release\KansSetup.exe','KansHub\Release\KansHubKey.exe') {
        $hashes[$file] = Get-Digest "$build\$file"
    }
    $cache = "$build\CMakeCache.txt"
    if ([IO.File]::Exists($cache) -and (Select-String -LiteralPath $cache -Pattern '^KANS_PLAYER_PROJECT:BOOL=OFF$' -Quiet)) {
        $file = 'KansPlayer\Release\KansCooked.dll'
        $hashes[$file] = Get-Digest "$build\$file"
    }
    return $hashes
}

function Save-BuildIdentity {
    $identity = @{version=$Version;build=$revision;dirty=[bool]$changes.Count;programs=(Get-ProgramHashes)}
    Write-Text "$build\release-build.json" ($identity | ConvertTo-Json)
}

function Assert-BuildIdentity {
    $path = "$build\release-build.json"
    if (![IO.File]::Exists($path)) { throw 'Run the release Build step first' }
    $identity = Read-Json $path
    if ($identity.version -cne $Version -or $identity.build -cne $revision -or
        $identity.dirty -isnot [bool] -or $identity.dirty -ne [bool]$changes.Count) {
        throw 'Build identity changed. Run the release Build step again.'
    }
    foreach ($file in (Get-ProgramHashes).GetEnumerator()) {
        if ($identity.programs.($file.Key) -cne $file.Value) { throw "Rebuild the changed program $($file.Key)" }
    }
}

function Save-PackageInventory($directory) {
    $files = [ordered]@{}
    foreach ($file in Get-ChildItem -LiteralPath $directory -Force -File | Sort-Object Name) {
        $files[$file.Name] = Get-Digest $file.FullName
    }
    $receipt = @{version=$Version;build=$revision;release=$mark;files=$files}
    Write-Text "$work\package-inventory.json" ($receipt | ConvertTo-Json)
}

function Assert-PackageInventory {
    $record = Read-Json "$work\package-inventory.json"
    if ($record.version -cne $Version -or $record.build -cne $revision -or $record.release -cne $mark) {
        throw 'Package inventory does not match this release'
    }
    $suffix = if ($mark -ne 'RELEASE') { "-$mark" } else { '' }
    foreach ($name in "Kans3D-$Version$suffix-Setup.exe","KansHubSetup-$Version$suffix.exe",'versions.json') {
        if (!$record.files.$name) { throw "Missing package $name" }
    }
    $portable = "Kans3D-$Version$suffix-portable.zip"
    if (!$record.files.$portable -and !$record.files.("$portable.json")) { throw "Missing package $portable" }
    $items = @(Get-ChildItem -LiteralPath $packages -Force)
    if ($items.Count -ne @($record.files.PSObject.Properties).Count) { throw 'Package inventory changed' }
    foreach ($item in $items) {
        if ($item.PSIsContainer -or $item.Name -cnotin $record.files.PSObject.Properties.Name -or
            $record.files.($item.Name) -cne (Get-Digest $item.FullName)) { throw "Package inventory changed at $($item.Name)" }
    }
    return $record.files
}
