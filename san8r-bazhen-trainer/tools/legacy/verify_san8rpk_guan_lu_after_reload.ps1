$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class VerifyLiveMemory {
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern IntPtr OpenProcess(uint access, bool inherit, int processId);

    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern bool ReadProcessMemory(IntPtr process, UIntPtr address, byte[] buffer, UIntPtr size, out UIntPtr read);

    [DllImport("kernel32.dll")]
    public static extern bool CloseHandle(IntPtr handle);

    public static byte[] Read(IntPtr process, ulong address, int length) {
        var buffer = new byte[length];
        UIntPtr read;
        if (!ReadProcessMemory(process, new UIntPtr(address), buffer, new UIntPtr((uint)length), out read) || read.ToUInt64() != (ulong)length)
            throw new Win32Exception(Marshal.GetLastWin32Error(), String.Format("ReadProcessMemory failed at 0x{0:X}", address));
        return buffer;
    }
}
'@

function Test-BytesEqual([byte[]]$actual, [byte[]]$expected) {
    if ($actual.Length -ne $expected.Length) { return $false }
    for ($i = 0; $i -lt $actual.Length; $i++) {
        if ($actual[$i] -ne $expected[$i]) { return $false }
    }
    return $true
}

$savePath = 'C:\Users\gravi\Documents\KoeiTecmo\SAN8R\SAVE_DATA\savedataPK01SC.bin'
$saveItem = Get-Item -LiteralPath $savePath -ErrorAction Stop
$saveHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $savePath).Hash
$file = [IO.File]::ReadAllBytes($savePath)
$zlibOffset = 0x1DC
if ($file.Length -le $zlibOffset) { throw 'Save is too short.' }
$payload = New-Object byte[] ($file.Length - $zlibOffset)
[Array]::Copy($file, $zlibOffset, $payload, 0, $payload.Length)
$input = [IO.MemoryStream]::new($payload, $false)
$decoder = [IO.Compression.ZLibStream]::new($input, [IO.Compression.CompressionMode]::Decompress)
$output = [IO.MemoryStream]::new()
$decoder.CopyTo($output)
$decoder.Dispose()
$input.Dispose()
$decoded = $output.ToArray()
$output.Dispose()

$relationStart = 0x3458
$friendlyPairs = [System.Collections.Generic.List[string]]::new()
$hatePairs = [System.Collections.Generic.List[string]]::new()
$guanLuFriendlyCount = 0
$guanLuHateCount = 0
$liuLuCount = 0
$zhangLuCount = 0
$recordCount = 0

for ($offset = $relationStart; $offset + 6 -lt $decoded.Length; $offset += 7) {
    $type = $decoded[$offset]
    if ($type -eq 0) { break }
    if ($type -notin 1, 2) { throw ('Unexpected relation type {0} at decoded offset 0x{1:X}' -f $type, $offset) }
    $source = [BitConverter]::ToUInt16($decoded, $offset + 1)
    $target = [BitConverter]::ToUInt16($decoded, $offset + 3)
    $f1 = $decoded[$offset + 5]
    $f2 = $decoded[$offset + 6]
    $recordCount++
    $desc = 'type={0} {1}->{2} flags={3},{4} offset=0x{5:X}' -f $type, $source, $target, $f1, $f2, $offset
    if ($type -eq 1) { $hatePairs.Add($desc) } else { $friendlyPairs.Add($desc) }
    if ($source -eq 147 -and $target -eq 987) {
        if ($type -eq 2) { $guanLuFriendlyCount++ } else { $guanLuHateCount++ }
    }
    if (($source -eq 952 -and $target -eq 987) -or ($source -eq 987 -and $target -eq 952)) { $liuLuCount++ }
    if (($source -eq 656 -and $target -eq 987) -or ($source -eq 987 -and $target -eq 656)) { $zhangLuCount++ }
}

$process = Get-Process -Name SAN8RPK -ErrorAction Stop
$handle = [VerifyLiveMemory]::OpenProcess(0x0010, $false, $process.Id)
if ($handle -eq [IntPtr]::Zero) { throw 'OpenProcess failed.' }
$liveCopies = 0
$liveHateCopies = 0
$liveRecordCounts = [System.Collections.Generic.List[int]]::new()
try {
    $bases = [UInt64[]]@(0x21F67BE7B00, 0x21F67FE7B20)
    foreach ($base in $bases) {
        $bytes = [VerifyLiveMemory]::Read($handle, $base, 0x700)
        $count = 0
        for ($i = 0; $i + 6 -lt $bytes.Length; $i += 7) {
            $type = $bytes[$i]
            if ($type -eq 0) { break }
            if ($type -notin 1, 2) { throw ('Unexpected live relation type {0} at 0x{1:X}' -f $type, ($base + $i)) }
            $source = [BitConverter]::ToUInt16($bytes, $i + 1)
            $target = [BitConverter]::ToUInt16($bytes, $i + 3)
            $count++
            if ($source -eq 147 -and $target -eq 987) {
                if ($type -eq 2) { $liveCopies++ } else { $liveHateCopies++ }
            }
        }
        $liveRecordCounts.Add($count)
    }
}
finally {
    [VerifyLiveMemory]::CloseHandle($handle) | Out-Null
}

if ($guanLuFriendlyCount -ne 1) { throw "Expected exactly one persisted Guan-Lu friendly record, found $guanLuFriendlyCount." }
if ($guanLuHateCount -ne 0) { throw "Persisted Guan-Lu hate record still exists: $guanLuHateCount." }
if ($liuLuCount -ne 0) { throw "Unexpected persisted Liu-Lu relationship record count: $liuLuCount." }
if ($zhangLuCount -ne 0) { throw "Unexpected persisted Zhang-Lu relationship record count: $zhangLuCount." }
'VERIFY_OK'
'  save_time={0:yyyy-MM-dd HH:mm:ss}' -f $saveItem.LastWriteTime
'  save_hash={0}' -f $saveHash
'  relation_records={0}' -f $recordCount
'  persisted Guan(147)-Lu(987): friendly={0}, hate={1}' -f $guanLuFriendlyCount, $guanLuHateCount
'  persisted Liu(952)-Lu(987): records={0}' -f $liuLuCount
'  persisted Zhang(656)-Lu(987): records={0}' -f $zhangLuCount
'  live relation counts={0}' -f ($liveRecordCounts -join ',')
'  live Guan-Lu friendly copies={0}/2, hate copies={1}/2, PID={2}' -f $liveCopies, $liveHateCopies, $process.Id
