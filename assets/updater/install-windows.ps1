param([string]$Package, [string]$Target, [int]$ParentId, [string]$Work)
$ErrorActionPreference = 'Stop'
Start-Transcript -Path (Join-Path $Work 'install.log') | Out-Null
$backup = Join-Path $Work 'previous'
$stage = Join-Path $Work 'unpacked'
$changed = [System.Collections.Generic.List[object]]::new()
try {
    Expand-Archive -LiteralPath $Package -DestinationPath $stage
    $apps = @(Get-ChildItem -LiteralPath $stage -Filter Velix.exe -Recurse -File)
    if ($apps.Count -ne 1) { throw 'Package must contain exactly one Velix.exe' }
    $source = $apps[0].Directory.FullName
    if (!(Test-Path -LiteralPath (Join-Path $source 'Qt6Core.dll'))) { throw 'Incomplete application package' }
    $files = @(Get-ChildItem -LiteralPath $source -Recurse -File)
    $old = Get-Process -Id $ParentId -ErrorAction SilentlyContinue
    if ($old -and !$old.WaitForExit(120000)) { throw 'Old process is still running' }
    # Only replace package files; preserve unrelated user files in the application folder.
    foreach ($file in $files) {
        $relative = $file.FullName.Substring($source.Length + 1)
        $dest = Join-Path $Target $relative
        $saved = Join-Path $backup $relative
        $record = [pscustomobject]@{ Dest = $dest; Saved = $saved; BackedUp = $false; Installed = $false }
        $changed.Add($record)
        [System.IO.Directory]::CreateDirectory((Split-Path $dest -Parent)) | Out-Null
        if (Test-Path -LiteralPath $dest) {
            [System.IO.Directory]::CreateDirectory((Split-Path $saved -Parent)) | Out-Null
            Move-Item -LiteralPath $dest -Destination $saved
            $record.BackedUp = $true
        }
        $record.Installed = $true
        Copy-Item -LiteralPath $file.FullName -Destination $dest
    }
    Start-Process -FilePath (Join-Path $Target 'Velix.exe') -WorkingDirectory $Target
} catch {
    Write-Output $_
    $rollbackErrors = @()
    for ($i = $changed.Count - 1; $i -ge 0; $i--) {
        $record = $changed[$i]
        try {
            if ($record.Installed -and (Test-Path -LiteralPath $record.Dest)) {
                Remove-Item -LiteralPath $record.Dest -Force
            }
            if ($record.BackedUp) { Move-Item -LiteralPath $record.Saved -Destination $record.Dest }
        } catch { $rollbackErrors += $_ }
    }
    Write-Output $rollbackErrors
    Start-Process -FilePath (Join-Path $Target 'Velix.exe') -WorkingDirectory $Target -ErrorAction Continue
    Add-Type -AssemblyName PresentationFramework
    [System.Windows.MessageBox]::Show('更新未完成，已尝试恢复旧版本。请查看更新缓存中的 install.log，或手动安装。', 'Velix') | Out-Null
} finally {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
    Stop-Transcript | Out-Null
}
