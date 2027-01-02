function New-ReleaseCatalog {
    Assert-BuildIdentity
    Assert-Distribution
    $inventory = Assert-PackageInventory
    $catalog = Read-Json "$packages\versions.json"
    if ($catalog.versions.Count -ne 1 -or $catalog.versions[0].id -cne $Version -or
        $catalog.release -cne $mark -or $catalog.build -cne $revision) { throw 'Package version or build mismatch' }
    foreach ($group in $catalog.versions[0].components.PSObject.Properties) {
        foreach ($part in $group.Value) {
            if ($part.url -ne [IO.Path]::GetFileName($part.url) -or (Get-Digest "$packages\$($part.url)") -ne $part.sha256) {
                throw "Changed package $($part.url)"
            }
        }
    }
    $notes = [IO.File]::ReadAllText("$work\ReleaseNotes.txt")
    if (!$notes.StartsWith("Kans3D $Version $mark")) { throw 'Release notes do not match the build' }
    $catalog.versions[0].notes = $notes
    $files = [ordered]@{}
    foreach ($file in $inventory.PSObject.Properties) {
        if ($file.Name -ne 'versions.json') { $files[$file.Name] = $file.Value }
    }
    $files['ReleaseNotes.txt'] = Get-Digest "$work\ReleaseNotes.txt"
    $trial = [IO.File]::ReadAllText("$PSScriptRoot\ReleaseTrial.ps1")
    Write-Text "$work\ReleaseTrial.ps1" ("# Kans3D $Version $mark" + [Environment]::NewLine + $trial)
    $files['ReleaseTrial.ps1'] = Get-Digest "$work\ReleaseTrial.ps1"
    $catalog | Add-Member -NotePropertyName files -NotePropertyValue $files
    Write-Text "$work\catalog.partial" ($catalog | ConvertTo-Json -Depth 12)
    try {
        if ($Key) { Set-LocalVariable KANS_RELEASE_KEY $Key }
        & $tool release "$work\catalog.partial"
        if ($LASTEXITCODE) { throw 'Cannot sign the catalog with the configured Hub key' }
    } finally { Set-LocalVariable KANS_RELEASE_KEY $null }
    foreach ($suffix in '.sig','') { [IO.File]::Copy("$work\catalog.partial$suffix","$work\versions.json$suffix",$true) }
}

function Complete-Release {
    Assert-BuildIdentity
    $inventory = Assert-PackageInventory
    $catalog = Read-Json "$work\versions.json"
    if ($catalog.release -cne $mark -or $catalog.versions[0].id -cne $Version -or $catalog.build -cne $revision) {
        throw 'Catalog version or build mismatch'
    }
    foreach ($file in $inventory.PSObject.Properties) {
        if ($file.Name -ne 'versions.json' -and $catalog.files.($file.Name) -cne $file.Value) {
            throw 'Catalog and package inventory differ'
        }
    }
    & $tool verify-catalog "$work\versions.json"
    if ($LASTEXITCODE) { throw 'Invalid catalog signature' }
    $stage = "$work\release.partial"
    Reset-Stage $stage
    $null = [IO.Directory]::CreateDirectory($stage)
    foreach ($file in $catalog.files.PSObject.Properties) {
        $name = $file.Name
        if ($name -ne [IO.Path]::GetFileName($name)) { throw 'Invalid asset name' }
        $source = if ($name -in 'ReleaseTrial.ps1','ReleaseNotes.txt') { "$work\$name" } else { "$packages\$name" }
        [IO.File]::Copy($source,"$stage\$name")
        if ((Get-Digest "$stage\$name") -ne $file.Value) { throw "Changed asset $name" }
    }
    foreach ($name in 'versions.json','versions.json.sig') { [IO.File]::Copy("$work\$name","$stage\$name") }
    $report = @("Kans3D $Version $mark","Build $revision")
    foreach ($item in $times.GetEnumerator()) { $report += "$($item.Key) $($item.Value) s" }
    foreach ($item in Get-ChildItem -LiteralPath $stage -File | Sort-Object Name) {
        $report += "$($item.Name) $($item.Length) bytes"
    }
    $report += "This command took $([math]::Round($timer.Elapsed.TotalSeconds,2)) s before checksums."
    Write-Text "$stage\Summary.txt" ($report -join [Environment]::NewLine)
    $sums = foreach ($file in Get-ChildItem -LiteralPath $stage -File | Sort-Object Name) {
        "$(Get-Digest $file.FullName)  $($file.Name)"
    }
    Write-Text "$stage\SHA256SUMS.txt" (($sums -join [Environment]::NewLine) + [Environment]::NewLine)
    Assert-Space
    $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Out))
    if ([IO.Path]::GetPathRoot($Out) -ne [IO.Path]::GetPathRoot($stage)) {
        $transfer = "$Out.$([guid]::NewGuid()).partial"
        Copy-Item -LiteralPath $stage -Destination $transfer -Recurse
        $stage = $transfer
    }
    [IO.Directory]::Move($stage,$Out)
    $report
}
