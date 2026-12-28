param(
    [Parameter(Mandatory = $true)][string]$Bundle,
    [Parameter(Mandatory = $true)][ValidatePattern('^[A-Za-z]$')][string]$DataDrive,
    [Parameter(Mandatory = $true)][Guid]$EspId,
    [Parameter(Mandatory = $true)][ValidatePattern('^[0-9a-f]{7,40}$')][string]$Revision,
    [switch]$EnableDataJournal
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$partition = Get-Partition -DriveLetter $DataDrive
$disk = Get-Disk -Number $partition.DiskNumber
$volume = Get-Volume -DriveLetter $DataDrive
$espRoot = '\\?\Volume{' + $EspId.ToString() + '}\'
$esp = @(Get-Partition -DiskNumber $disk.Number | Where-Object { $_.AccessPaths -contains $espRoot })
$espVolume = @(Get-Volume | Where-Object Path -eq $espRoot)
if ($disk.BusType -ne 'USB' -or $disk.IsBoot -or $disk.IsSystem -or $disk.LogicalSectorSize -ne 512 -or
    $volume.FileSystem -ne 'exFAT' -or $esp.Count -ne 1 -or $espVolume.Count -ne 1 -or
    $esp[0].IsBoot -or $esp[0].IsSystem -or $esp[0].GptType -ne '{c12a7328-f81f-11d2-ba4b-00a0c93ec93b}' -or
    $espVolume[0].FileSystem -ne 'FAT32') {
    throw 'Expected the Yoga USB exFAT data partition and its FAT32 EFI partition on the same external disk.'
}

$media = "${DataDrive}:\UniXNU\macos-27.3-26C5035r"
$layout = Get-Content -Raw -LiteralPath (Join-Path $media 'usb-media-layout.json') | ConvertFrom-Json
$root = Join-Path $media 'root-windows.img'
$length = (Get-Item -LiteralPath $root).Length
$clusterBytes = [uint64]$volume.AllocationUnitSize

function Get-ContiguousCluster([string]$Path, [uint64]$Length) {
    $extents = fsutil.exe file queryextents $Path | Out-String
    $records = [regex]::Matches($extents, '(?im)^\s*VCN:\s*0x([0-9a-f]+)[^\r\n]*?0x([0-9a-f]+)\s+LCN:\s*0x([0-9a-f]+)')
    # fsutil returns 1 on exFAT even when it prints full retrieval pointers.
    if ($records.Count -ne 1 -or $records[0].Groups[1].Value -ne '0' -or
        $Length -gt ([Convert]::ToUInt64($records[0].Groups[2].Value, 16) * $clusterBytes)) {
        throw "The file must occupy a single contiguous USB extent: $Path"
    }
    [Convert]::ToUInt64($records[0].Groups[3].Value, 16)
}

$lcn = Get-ContiguousCluster $root $length
$sectors = [uint64]($length / 512)
if ($clusterBytes -lt 4096 -or $length % 4096 -or
    $layout.partition_offset -ne $partition.Offset -or $layout.root.sectors -ne $sectors -or $layout.root.bytes -ne $length) {
    throw 'The live root image extent differs from the verified media layout.'
}

$header = New-Object byte[] 4096
$stream = [IO.File]::OpenRead($root)
try {
    if ($stream.Read($header, 0, $header.Length) -ne $header.Length) { throw 'Short root manifest read.' }
} finally { $stream.Dispose() }
$sha256 = [Security.Cryptography.SHA256]::Create()
try {
    $headerHash = [BitConverter]::ToString($sha256.ComputeHash($header, 0, 4064)).Replace('-', '')
} finally { $sha256.Dispose() }
if ([Text.Encoding]::ASCII.GetString($header, 0, 8) -ne 'SHNGROOT' -or
    [BitConverter]::ToUInt64($header, 16) -ne $length -or
    [BitConverter]::ToString($header, 4064, 32).Replace('-', '') -ne $headerHash -or
    $headerHash -ne $layout.root.manifest_sha256) {
    throw 'USB root manifest readback failed.'
}

Add-Type -Namespace UniXnuYoga -Name ExternalMedia -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet=System.Runtime.InteropServices.CharSet.Unicode, SetLastError=true)]
public static extern Microsoft.Win32.SafeHandles.SafeFileHandle CreateFile(string name, uint access, uint sharing,
    System.IntPtr security, uint disposition, uint flags, System.IntPtr template);
[System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet=System.Runtime.InteropServices.CharSet.Unicode, SetLastError=true)]
public static extern bool MoveFileEx(string source, string destination, uint flags);
'@
$handle = [UniXnuYoga.ExternalMedia]::CreateFile(('\\.\PhysicalDrive' + $disk.Number), 2147483648, 3,
    [IntPtr]::Zero, 3, 0, [IntPtr]::Zero)
if ($handle.IsInvalid) { throw 'Could not open the identified external USB disk for read-only verification.' }
$raw = [IO.FileStream]::new($handle, [IO.FileAccess]::Read, 4096, $false)
try {
    $null = $raw.Seek($partition.Offset, [IO.SeekOrigin]::Begin)
    $exfat = New-Object byte[] 512
    if ($raw.Read($exfat, 0, $exfat.Length) -ne $exfat.Length -or
        [Text.Encoding]::ASCII.GetString($exfat, 3, 8) -cne 'EXFAT   ' -or $exfat[108] -ne 9 -or
        $exfat[109] -gt 16 -or (512 -shl $exfat[109]) -ne $clusterBytes) {
        throw 'External USB exFAT geometry readback failed.'
    }
    $heap = [uint64][BitConverter]::ToUInt32($exfat, 88) * 512
    $offset = [uint64]($partition.Offset + $heap + $lcn * $clusterBytes)
    $lba = [uint64]($offset / 512)
    if ($offset % 4096 -or $offset + $length -gt $partition.Offset + $partition.Size -or
        $lba -ne $layout.root.start_lba) { throw 'External USB root LBA changed.' }
    $null = $raw.Seek([int64]$offset, [IO.SeekOrigin]::Begin)
    $first = New-Object byte[] 4096
    if ($raw.Read($first, 0, $first.Length) -ne $first.Length -or
        [Convert]::ToBase64String($first) -cne [Convert]::ToBase64String($header)) {
        throw 'Raw external USB read does not match the root image file.'
    }

    $logPath = Join-Path $media 'kernel-boot-log.bin'
    $logBlocks = 1027
    $logLength = $logBlocks * 4096
    if (-not [IO.File]::Exists($logPath)) {
        $initial = New-Object byte[] $logLength
        [Text.Encoding]::ASCII.GetBytes('YOGALOG1').CopyTo($initial, 0)
        [Guid]::NewGuid().ToByteArray().CopyTo($initial, 8)
        [BitConverter]::GetBytes([uint32]$logBlocks).CopyTo($initial, 24)
        $file = [IO.FileStream]::new($logPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
        try {
            $file.Write($initial, 0, $initial.Length)
            $file.Flush($true)
        } finally { $file.Dispose() }
    }
    if ((Get-Item -LiteralPath $logPath).Length -ne $logLength) { throw 'Unexpected log file size.' }
    $logHeader = New-Object byte[] 4096
    $file = [IO.File]::OpenRead($logPath)
    try {
        if ($file.Read($logHeader, 0, $logHeader.Length) -ne $logHeader.Length -or
            [Text.Encoding]::ASCII.GetString($logHeader, 0, 8) -cne 'YOGALOG1' -or
            [BitConverter]::ToUInt32($logHeader, 24) -ne $logBlocks) { throw 'Invalid USB log file header.' }
    } finally { $file.Dispose() }
    $logCluster = Get-ContiguousCluster $logPath $logLength
    $logOffset = [uint64]($partition.Offset + $heap + $logCluster * $clusterBytes)
    if ($logOffset % 4096 -or $logOffset + $logLength -gt $partition.Offset + $partition.Size -or
        ($logOffset -lt $offset + $length -and $offset -lt $logOffset + $logLength)) {
        throw 'USB log extent exceeds its partition or overlaps the root image.'
    }
    $null = $raw.Seek([int64]$logOffset, [IO.SeekOrigin]::Begin)
    if ($raw.Read($first, 0, $first.Length) -ne $first.Length -or
        [Convert]::ToBase64String($first) -cne [Convert]::ToBase64String($logHeader)) {
        throw 'Raw external USB read does not match the log file header.'
    }
    $logLba = [uint64]($logOffset / 512)
    $logId = [BitConverter]::ToString($logHeader, 8, 16).Replace('-', '').ToLowerInvariant()
    if ($EnableDataJournal) {
        $dataPath = Join-Path $media "data-journal-$Revision.bin"
        $dataBlocks = 1048576
        $dataLength = [int64]$dataBlocks * 4096L
        $anchor = New-Object byte[] 4096
        if (-not [IO.File]::Exists($dataPath)) {
            [Text.Encoding]::ASCII.GetBytes('YOGADAT1').CopyTo($anchor, 0)
            [Guid]::NewGuid().ToByteArray().CopyTo($anchor, 8)
            [BitConverter]::GetBytes([uint32]$dataBlocks).CopyTo($anchor, 24)
            $pads = @()
            try {
                for ($attempt = 0; $attempt -lt 16; $attempt++) {
                    $file = [IO.FileStream]::new($dataPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
                    try {
                        $file.SetLength($dataLength)
                        $file.Flush($true)
                    } finally { $file.Dispose() }
                    $extents = fsutil.exe file queryextents $dataPath | Out-String
                    $records = [regex]::Matches($extents, '(?im)^\s*VCN:\s*0x([0-9a-f]+)[^\r\n]*?0x([0-9a-f]+)\s+LCN:\s*0x([0-9a-f]+)')
                    if ($records.Count -eq 1 -and $records[0].Groups[1].Value -eq '0' -and
                        [uint64]$dataLength -le ([Convert]::ToUInt64($records[0].Groups[2].Value, 16) * $clusterBytes)) {
                        break
                    }
                    $pad = "$dataPath.pad$attempt.tmp"
                    [IO.File]::Move($dataPath, $pad)
                    $pads += $pad
                    if ($records.Count -ge 1) {
                        $firstClusters = [Convert]::ToUInt64($records[0].Groups[2].Value, 16)
                        $firstBytes = [int64]($firstClusters * $clusterBytes)
                        if ($firstBytes -gt 0 -and $firstBytes -lt $dataLength) {
                            $pf = [IO.FileStream]::new($pad, [IO.FileMode]::Open, [IO.FileAccess]::Write)
                            try { $pf.SetLength($firstBytes); $pf.Flush($true) } finally { $pf.Dispose() }
                        }
                    }
                }
            } finally {
                foreach ($p in $pads) {
                    if ([IO.File]::Exists($p)) { [IO.File]::Delete($p) }
                }
            }
            if (-not [IO.File]::Exists($dataPath)) {
                throw "Could not allocate a single contiguous 4 GiB USB extent for $dataPath."
            }
            $file = [IO.FileStream]::new($dataPath, [IO.FileMode]::Open, [IO.FileAccess]::Write)
            try {
                $zero = New-Object byte[] 1048576
                $null = $file.Seek(0, [IO.SeekOrigin]::Begin)
                $file.Write($anchor, 0, 4096)
                for ($remaining = $dataLength - 8192L; $remaining -gt 0; $remaining -= $zero.Length) {
                    $file.Write($zero, 0, [int][Math]::Min([int64]$remaining, [int64]$zero.Length))
                }
                $file.Write($anchor, 0, 4096)
                $file.Flush($true)
            } finally { $file.Dispose() }
        }
        $file = [IO.File]::OpenRead($dataPath)
        try {
            if ($file.Length -ne $dataLength -or $file.Read($anchor, 0, 4096) -ne 4096 -or
                [Text.Encoding]::ASCII.GetString($anchor, 0, 8) -cne 'YOGADAT1' -or
                [BitConverter]::ToUInt32($anchor, 24) -ne $dataBlocks) { throw 'Invalid Data journal.' }
        } finally { $file.Dispose() }
        $dataCluster = Get-ContiguousCluster $dataPath $dataLength
        $dataOffset = [uint64]($partition.Offset + $heap + $dataCluster * $clusterBytes)
        if ($dataOffset % 4096 -or $dataOffset + $dataLength -gt $partition.Offset + $partition.Size -or
            ($dataOffset -lt $offset + $length -and $offset -lt $dataOffset + $dataLength) -or
            ($dataOffset -lt $logOffset + $logLength -and $logOffset -lt $dataOffset + $dataLength)) {
            throw 'Unsafe Data journal extent.'
        }
        foreach ($pos in @($dataOffset, ($dataOffset + $dataLength - 4096))) {
            $null = $raw.Seek([int64]$pos, [IO.SeekOrigin]::Begin)
            if ($raw.Read($first, 0, 4096) -ne 4096 -or
                [Convert]::ToBase64String($first) -cne [Convert]::ToBase64String($anchor)) {
                throw 'Data journal anchor mismatch.'
            }
        }
        $dataLba = [uint64]($dataOffset / 512)
        $dataId = [BitConverter]::ToString($anchor, 8, 16).Replace('-', '').ToLowerInvariant()
        Write-Output "Verified external 4 GiB Data journal for $Revision."
    }
    $zapLba = [uint64]0
    $zapBytes = [uint32]0
    $zapPath = Join-Path $media 'yoga-zap-83ed.bin'
    $zapSlotBytes = 16384
    if (-not [IO.File]::Exists($zapPath)) {
        $drvZap = Get-ChildItem -Path 'C:\Windows\System32\DriverStore\FileRepository' -Filter 'qcdxkmsuc8380.mbn' -Recurse -File -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($drvZap -and $drvZap.Length -ge 52 -and $drvZap.Length -le $zapSlotBytes) {
            $rawZap = [IO.File]::ReadAllBytes($drvZap.FullName)
            if ($rawZap[0] -eq 0x7f -and $rawZap[1] -eq 0x45 -and $rawZap[2] -eq 0x4c -and $rawZap[3] -eq 0x46 -and $rawZap[4] -eq 1) {
                $padded = New-Object byte[] $zapSlotBytes
                [Array]::Copy($rawZap, 0, $padded, 0, $rawZap.Length)
                [BitConverter]::GetBytes([uint32]$rawZap.Length).CopyTo($padded, $zapSlotBytes - 4)
                [IO.File]::WriteAllBytes($zapPath, $padded)
                Write-Output "Staged local Yoga 83ED ZAP shader ($($rawZap.Length) bytes) to $zapPath."
            }
        }
    }
    if ([IO.File]::Exists($zapPath) -and (Get-Item -LiteralPath $zapPath).Length -eq $zapSlotBytes) {
        $zapImg = [IO.File]::ReadAllBytes($zapPath)
        $zLen = [BitConverter]::ToUInt32($zapImg, $zapSlotBytes - 4)
        if ($zapImg[0] -eq 0x7f -and $zapImg[1] -eq 0x45 -and $zapImg[2] -eq 0x4c -and $zapImg[3] -eq 0x46 -and
            $zapImg[4] -eq 1 -and $zLen -ge 52 -and $zLen -le ($zapSlotBytes - 4)) {
            $zapCluster = Get-ContiguousCluster $zapPath $zapSlotBytes
            $zapOffset = [uint64]($partition.Offset + $heap + $zapCluster * $clusterBytes)
            if ($zapOffset % 4096 -eq 0 -and $zapOffset + $zapSlotBytes -le $partition.Offset + $partition.Size -and
                -not ($zapOffset -lt $offset + $length -and $offset -lt $zapOffset + $zapSlotBytes) -and
                -not ($zapOffset -lt $logOffset + $logLength -and $logOffset -lt $zapOffset + $zapSlotBytes) -and
                (-not $EnableDataJournal -or -not ($zapOffset -lt $dataOffset + $dataLength -and $dataOffset -lt $zapOffset + $zapSlotBytes))) {
                $null = $raw.Seek([int64]$zapOffset, [IO.SeekOrigin]::Begin)
                $zapFirst = New-Object byte[] 4096
                if ($raw.Read($zapFirst, 0, 4096) -eq 4096 -and
                    [Convert]::ToBase64String($zapFirst) -ceq [Convert]::ToBase64String($zapImg, 0, 4096)) {
                    $zapLba = [uint64]($zapOffset / 512)
                    $zapBytes = $zLen
                    Write-Output "Verified external Yoga 83ED ZAP shader at LBA $zapLba ($zapBytes bytes)."
                }
            }
        }
    }
} finally { $raw.Dispose() }

$bundleRoot = (Resolve-Path -LiteralPath $Bundle).ProviderPath
$manifest = Get-Content -Raw -LiteralPath (Join-Path $bundleRoot 'manifest.json') | ConvertFrom-Json
if (-not $manifest.usb_root_extent_required) { throw 'Expected a verified USB root ESP bundle.' }
$deployment = 'Payloads\UsbRoot-' + $Revision
$installed = $espRoot + 'EFI\UniXNU\' + $deployment
$source = Join-Path $bundleRoot 'esp\EFI\UniXNU\Payloads'
$configSource = Join-Path $bundleRoot 'esp\EFI\UniXNU\unixnu.toml'
$files = @('DarwinBoot.efi', 'kernel.macho', 'kernel.macho.adt', 'kernel.macho.trustcache', 'kernel.macho.crypto-hmac.json',
           'kernel.macho.vroot', 'scratch-data.img')
$hasGpuAddon = $null -ne $manifest.sha256.PSObject.Properties['esp/EFI/UniXNU/Payloads/kernel.macho.gpuaddon']
if ($hasGpuAddon) {
    $files += 'kernel.macho.gpuaddon'
}
foreach ($name in $files) {
    $property = $manifest.sha256.PSObject.Properties["esp/EFI/UniXNU/Payloads/$name"]
    if (-not $hasGpuAddon -and $name -eq 'kernel.macho.trustcache' -and
        $property.Value -ne '6598cbb01d2b66d29b30556fdea481334a02919b507db08c08dcdf0d405b64a1') {
        throw 'Expected the unchanged 26C91 Static, System and App trust caches.'
    }
    if (-not $property -or (Get-FileHash -LiteralPath (Join-Path $source $name)).Hash -ne $property.Value) {
        throw "CI artifact digest mismatch for $name."
    }
}
$configDigest = $manifest.sha256.PSObject.Properties['esp/EFI/UniXNU/unixnu.toml'].Value
if ((Get-FileHash -LiteralPath $configSource).Hash -ne $configDigest) { throw 'CI menu digest mismatch.' }

$config = [IO.File]::ReadAllText($configSource)
$config = $config.Replace('Payloads/', ($deployment.Replace('\', '/') + '/'))
$arg = 'args = "' + $manifest.boot_args + '"'
if ([regex]::Matches($config, [regex]::Escape($arg)).Count -ne 1) { throw 'Unexpected CI boot arguments.' }
$storageArgs = "yoga-usb-root-lba=$lba yoga-usb-root-sectors=$sectors yoga-usb-log-lba=$logLba yoga-usb-log-id=$logId"
if ($EnableDataJournal) { $storageArgs += " yoga-data-lba=$dataLba yoga-data-id=$dataId" }
if ($zapLba -gt 0 -and $zapBytes -gt 0) { $storageArgs += " yoga-zap-lba=$zapLba yoga-zap-bytes=$zapBytes" }
$config = $config.Replace($arg, ('args = "' + $manifest.boot_args + ' ' + $storageArgs + '"'))

$null = [IO.Directory]::CreateDirectory($installed)
foreach ($name in $files) {
    $from = Join-Path $source $name
    $to = $installed + '\' + $name
    [IO.File]::Copy($from, $to, $true)
    $verify = [IO.File]::OpenRead($to)
    try { $copied = (Get-FileHash -InputStream $verify).Hash } finally { $verify.Dispose() }
    if ($copied -ne $manifest.sha256.PSObject.Properties["esp/EFI/UniXNU/Payloads/$name"].Value) {
        throw "External EFI readback mismatch for $name."
    }
    Write-Output "Verified $name"
}

$menu = $espRoot + 'EFI\UniXNU\unixnu.toml'
$backup = $installed + '\previous-unixnu.toml'
$next = $espRoot + 'EFI\UniXNU\unixnu.' + $Revision + '.toml.new'
if (-not [IO.File]::Exists($backup)) { [IO.File]::Copy($menu, $backup) }
[IO.File]::WriteAllText($next, $config, (New-Object Text.UTF8Encoding($false)))
if ([IO.File]::ReadAllText($next) -cne $config) { throw 'External EFI menu staging readback failed.' }

if (-not [UniXnuYoga.ExternalMedia]::MoveFileEx($next, $menu, 0x9)) {
    throw (New-Object ComponentModel.Win32Exception([Runtime.InteropServices.Marshal]::GetLastWin32Error()))
}
if ([IO.File]::ReadAllText($menu) -cne $config) { throw 'External EFI menu readback failed.' }
Write-Output "Verified activated boot entry $Revision on USB disk $($disk.Number), root LBA $lba for $sectors sectors."
Write-Output "Verified kernel-boot-log.bin at external USB LBA $logLba."
