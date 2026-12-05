$ErrorActionPreference = 'Stop'

$gameData = 'D:\game\XD9034\v1.1.0\SAN8R\0010_PK\fixdata.bin'
$saveData = 'C:\Users\gravi\Documents\KoeiTecmo\SAN8R\SAVE_DATA\savedataPK01SC.bin'
$backupRoot = 'C:\Users\gravi\Documents\KoeiTecmo\SAN8R\Codex_Backup_20260829_remove_hatred'
$patchedData = Join-Path $backupRoot 'fixdata.guan_lu_friendly.patched.bin'

if (-not (Test-Path -LiteralPath $gameData -PathType Leaf)) {
    throw "Game data not found: $gameData"
}
if (-not (Test-Path -LiteralPath $saveData -PathType Leaf)) {
    throw "Save data not found: $saveData"
}

$expectedGameRoot = [IO.Path]::GetFullPath('D:\game\XD9034\v1.1.0\SAN8R\0010_PK')
$resolvedGameData = [IO.Path]::GetFullPath($gameData)
if (-not $resolvedGameData.StartsWith($expectedGameRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing unexpected game-data path: $resolvedGameData"
}

[IO.Directory]::CreateDirectory($backupRoot) | Out-Null
$originalBackup = Join-Path $backupRoot 'fixdata.original.bin'
$saveBackup = Join-Path $backupRoot 'savedataPK01SC.before_relation_patch.bin'
Copy-Item -LiteralPath $gameData -Destination $originalBackup -Force
Copy-Item -LiteralPath $saveData -Destination $saveBackup -Force

$original = [IO.File]::ReadAllBytes($gameData)
if ($original.Length -lt 24) {
    throw 'fixdata.bin is unexpectedly short.'
}
$declaredLength = [BitConverter]::ToInt32($original, 16)
if ($declaredLength -ne 612131) {
    throw "Unexpected decompressed length in header: $declaredLength"
}

$compressed = New-Object byte[] ($original.Length - 20)
[Array]::Copy($original, 20, $compressed, 0, $compressed.Length)
$inputStream = [IO.MemoryStream]::new($compressed, $false)
$zlib = [IO.Compression.ZLibStream]::new($inputStream, [IO.Compression.CompressionMode]::Decompress)
$decodedStream = [IO.MemoryStream]::new()
$zlib.CopyTo($decodedStream)
$zlib.Dispose()
$inputStream.Dispose()
$decoded = $decodedStream.ToArray()
$decodedStream.Dispose()

if ($decoded.Length -ne $declaredLength) {
    throw "Decoded length mismatch: $($decoded.Length)"
}

$relationOffset = 0x24256
$expectedRecord = [byte[]](0x01, 0x93, 0x00, 0xDB, 0x03)
for ($i = 0; $i -lt $expectedRecord.Length; $i++) {
    if ($decoded[$relationOffset + $i] -ne $expectedRecord[$i]) {
        throw ('Unexpected Guan Yu -> Lu Bu record at 0x{0:X}: {1:X2}' -f ($relationOffset + $i), $decoded[$relationOffset + $i])
    }
}

$decoded[$relationOffset] = 0x02

$payloadStream = [IO.MemoryStream]::new()
$encoder = [IO.Compression.ZLibStream]::new($payloadStream, [IO.Compression.CompressionLevel]::Optimal, $true)
$encoder.Write($decoded, 0, $decoded.Length)
$encoder.Dispose()
$newPayload = $payloadStream.ToArray()
$payloadStream.Dispose()

$patched = New-Object byte[] (20 + $newPayload.Length)
[Array]::Copy($original, 0, $patched, 0, 20)
[Array]::Copy($newPayload, 0, $patched, 20, $newPayload.Length)
[IO.File]::WriteAllBytes($patchedData, $patched)

# Verify the generated archive can be decompressed and differs at exactly one byte.
$verifyInput = [IO.MemoryStream]::new($newPayload, $false)
$verifyZlib = [IO.Compression.ZLibStream]::new($verifyInput, [IO.Compression.CompressionMode]::Decompress)
$verifyOutput = [IO.MemoryStream]::new()
$verifyZlib.CopyTo($verifyOutput)
$verifyZlib.Dispose()
$verifyInput.Dispose()
$verified = $verifyOutput.ToArray()
$verifyOutput.Dispose()

if ($verified.Length -ne $decoded.Length) {
    throw 'Patched archive failed decoded-length verification.'
}
$differenceCount = 0
$differenceOffset = -1
for ($i = 0; $i -lt $verified.Length; $i++) {
    $expected = if ($i -eq $relationOffset) { [byte]0x02 } else {
        if ($i -eq $relationOffset) { [byte]0x02 } else { $decoded[$i] }
    }
    if ($verified[$i] -ne $expected) {
        $differenceCount++
        $differenceOffset = $i
    }
}
if ($differenceCount -ne 0) {
    throw "Patched archive verification failed at decoded offset 0x$($differenceOffset.ToString('X'))."
}
if ($verified[$relationOffset] -ne 0x02) {
    throw 'The relationship byte was not changed to friendly (02).'
}

$hashes = Get-FileHash -Algorithm SHA256 -LiteralPath $gameData, $originalBackup, $saveData, $saveBackup, $patchedData
$hashes | Select-Object Path, Hash

