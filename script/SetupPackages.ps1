# Build from the checked inventory. ZIP entry names are always relative UTF-8 paths.
function New-KansPackages([string]$outputFolder, [string]$stub, [string]$engine, [string]$release) {
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $limit = 2GB - 1
    $outputFolder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($outputFolder)
    $null = [IO.Directory]::CreateDirectory($outputFolder)
    $working = Join-Path $outputFolder ([guid]::NewGuid().ToString())
    $null = [IO.Directory]::CreateDirectory($working)
    $prefix = "Kans3D-$release"
    $hub = [ordered]@{}
    $groups = [ordered]@{engine=[ordered]@{}}
    $portable = [ordered]@{}
    $assets = [Collections.Generic.List[string]]::new()
    function Write-Zip([string]$path, $entries) {
        $zip = [IO.Compression.ZipFile]::Open($path,[IO.Compression.ZipArchiveMode]::Create,[Text.Encoding]::UTF8)
        try {
            foreach ($entry in $entries.GetEnumerator()) {
                $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $entry.Value, $entry.Key,
                    [IO.Compression.CompressionLevel]::Fastest)
            }
        } finally { $zip.Dispose() }
    }
    function Add-FileBytes($stream, $path) {
        $inputFile = [IO.File]::OpenRead($path)
        try { $inputFile.CopyTo($stream) } finally { $inputFile.Dispose() }
    }
    function Split-Archive([string]$name) {
        $source = [IO.File]::OpenRead("$working\$name")
        $buffer = [byte[]]::new(1MB)
        try {
            $number = 1
            while ($source.Position -lt $source.Length) {
                $part = '{0}.{1:000}' -f $name,$number
                $assets.Add($part)
                $target = [IO.File]::Create("$working\$part")
                try {
                    while ($target.Length -lt 1900MB -and ($n=$source.Read($buffer,0,$buffer.Length))) {
                        $target.Write($buffer,0,$n)
                    }
                } finally { $target.Dispose() }
                $number++
            }
        } finally { $source.Dispose() }
        return ($number - 1)
    }
    function New-Installer([string]$name, $parts) {
        $file = "$working\$name"
        $assets.Add($name)
        $stream = [IO.File]::Create($file)
        try {
            Add-FileBytes $stream $stub
            $index = [ordered]@{version=$release; components=[ordered]@{}}
            foreach ($part in $parts) {
                $record = [ordered]@{size=$part.Size; unpacked=$part.Bytes; sha256=$part.Hash}
                if ($stream.Length + $part.Size + $hubReserve -le $limit) {
                    $record.offset = $stream.Length
                    Add-FileBytes $stream $part.Path
                } else {
                    $record.file = [IO.Path]::GetFileName($part.Path)
                    if ($part.Size -gt $limit) { $record.parts = Split-Archive $record.file }
                    else { $assets.Add($record.file) }
                }
                if (!$index.components.Contains($part.Group)) { $index.components[$part.Group] = @() }
                $index.components[$part.Group] += @($record)
            }
            $hub['package.json'] = "$working\package.json"
            [IO.File]::WriteAllText($hub['package.json'],($index | ConvertTo-Json -Depth 8),$utf8)
            $zipFile = "$file.zip"
            Write-Zip $zipFile $hub
            $start = $stream.Length
            Add-FileBytes $stream $zipFile
            $size = $stream.Length - $start
            $stream.Write([BitConverter]::GetBytes([long]$start),0,8)
            $stream.Write([BitConverter]::GetBytes([long]$size),0,8)
            $sha = [Security.Cryptography.SHA256]::Create()
            $inputFile = [IO.File]::OpenRead($zipFile)
            try { $stream.Write($sha.ComputeHash($inputFile),0,32) } finally { $inputFile.Dispose(); $sha.Dispose() }
        } finally { $stream.Dispose() }
    }
    try {
        foreach ($item in Get-ChildItem -LiteralPath $engine -File -Recurse -Force) {
            $name = $item.FullName.Substring($engine.Length+1).Replace('\','/')
            if ($name -match '^(KansHub\.exe$|HubResources/|Licenses/|(?:vcruntime|msvcp|concrt|vccorlib).*\.dll$)') {
                $hub[$name] = $item.FullName
            }
            if ($name -match '^(KansHub\.exe$|HubResources/|files\.json$)') { continue }
            $group = switch -Regex ($name) {
                '^dotnet/(?:nativeaot|packs/Microsoft\.(WindowsDesktop|AspNetCore)\.App\.Ref)/' { 'nativeaot'; break }
                '\.pdb$' { 'symbols'; break }
                '^Samples/' { 'samples'; break }
                default { 'engine' }
            }
            if (!$groups.Contains($group)) { $groups[$group] = [ordered]@{} }
            $groups[$group][$name] = $item.FullName
            $portable[$name] = $item.FullName
        }
        if ($Symbols) {
            $groups['symbols'] = [ordered]@{}
            foreach ($program in @('KansEditor','KansPlayer','KansCLI')) {
                $groups.symbols["$program.pdb"] = (Get-Item "$buildRoot\$program\Release\$program.pdb").FullName
            }
        }
        # Keep each inventory and the size breakdown consistent with its archive.
        function Write-Inventory($entries, $rows, [string]$stem) {
            $info = [IO.File]::ReadAllText("$engine\version") | ConvertFrom-Json
            $selected = @($rows | Where-Object { $entries.Contains($_.file) -and $_.file -ne 'version' })
            $sizes = [ordered]@{}
            foreach ($row in $selected) {
                $part = $row.file.Split('/')[0]
                if ($part -eq $row.file) { $part = 'Programs' }
                $sizes[$part] += $row.bytes
            }
            $info.componentBytes = $sizes
            $versionFile = "$working\$stem-version"
            [IO.File]::WriteAllText($versionFile,($info | ConvertTo-Json),$utf8)
            $selected += [ordered]@{file='version';bytes=[IO.FileInfo]::new($versionFile).Length
                sha256=(Get-FileHash -LiteralPath $versionFile -Algorithm SHA256).Hash.ToLowerInvariant()}
            $entries['version'] = $versionFile
            $entries['files.json'] = "$working\$stem-files.json"
            [IO.File]::WriteAllText($entries['files.json'],(ConvertTo-Json -InputObject $selected -Depth 4),$utf8)
        }
        $rows = [IO.File]::ReadAllText("$engine\files.json") | ConvertFrom-Json
        Write-Inventory $portable $rows 'portable'
        Write-Inventory $groups.engine $rows 'engine'
        $hubReserve = 0
        New-Installer 'KansHubSetup.exe' @()
        $hubReserve = [IO.FileInfo]::new("$working\KansHubSetup.exe").Length + 1MB
        $parts = [Collections.Generic.List[object]]::new()
        function Add-ComponentPart($group,$entries) {
            $path = "$working\$prefix-$group-$($parts.Count).zip"
            Write-Zip $path $entries
            $bytes = [long]0
            foreach ($entry in $entries.Values) { $bytes += [IO.FileInfo]::new($entry).Length }
            $parts.Add(@{Group=$group;Path=$path;Size=[IO.FileInfo]::new($path).Length;Bytes=$bytes;
                Hash=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()})
        }
        foreach ($group in $groups.Keys) {
            $chunk = [ordered]@{}
            $sum = [long]0
            foreach ($entry in $groups[$group].GetEnumerator()) {
                $length = [IO.FileInfo]::new($entry.Value).Length + 1024
                if ($sum + $length -gt 1900MB -and $chunk.Count) {
                    Add-ComponentPart $group $chunk
                    $chunk = [ordered]@{}
                    $sum = 0
                }
                $chunk[$entry.Key]=$entry.Value
                $sum += $length
            }
            Add-ComponentPart $group $chunk
        }
        New-Installer "$prefix-Setup.exe" $parts
        $name = "$prefix-portable.zip"
        Write-Zip "$working\$name" $portable
        if ([IO.FileInfo]::new("$working\$name").Length -le $limit) {
            $assets.Add($name)
        } else {
            $number = Split-Archive $name
            $info = @{parts=$number; size=[IO.FileInfo]::new("$working\$name").Length
                sha256=(Get-FileHash -LiteralPath "$working\$name" -Algorithm SHA256).Hash.ToLowerInvariant()}
            [IO.File]::WriteAllText("$working\$name.json",($info | ConvertTo-Json),$utf8)
            $assets.Add("$name.json")
        }
        foreach ($asset in $assets) {
            if ([IO.FileInfo]::new("$working\$asset").Length -gt $limit) { throw "Release asset too large $asset" }
            if ([IO.File]::Exists("$outputFolder\$asset")) { throw "File exists $asset" }
        }
        foreach ($asset in $assets) {
            [IO.File]::Move("$working\$asset","$outputFolder\$asset")
            Write-Output "$asset $([IO.FileInfo]::new("$outputFolder\$asset").Length) bytes"
        }
    } finally {
        if ([IO.Path]::GetDirectoryName($working) -eq $outputFolder.TrimEnd('\')) {
            [IO.Directory]::Delete($working,$true)
        }
    }
}
