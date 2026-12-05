$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class LiveMemoryPatch {
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern IntPtr OpenProcess(uint access, bool inherit, int processId);

    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern bool ReadProcessMemory(IntPtr process, UIntPtr address, byte[] buffer, UIntPtr size, out UIntPtr read);

    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern bool WriteProcessMemory(IntPtr process, UIntPtr address, byte[] buffer, UIntPtr size, out UIntPtr written);

    [DllImport("kernel32.dll")]
    public static extern bool CloseHandle(IntPtr handle);

    public static byte[] Read(IntPtr process, ulong address, int length) {
        var buffer = new byte[length];
        UIntPtr read;
        if (!ReadProcessMemory(process, new UIntPtr(address), buffer, new UIntPtr((uint)length), out read) || read.ToUInt64() != (ulong)length)
            throw new Win32Exception(Marshal.GetLastWin32Error(), String.Format("ReadProcessMemory failed at 0x{0:X}", address));
        return buffer;
    }

    public static void Write(IntPtr process, ulong address, byte[] buffer) {
        UIntPtr written;
        if (!WriteProcessMemory(process, new UIntPtr(address), buffer, new UIntPtr((uint)buffer.Length), out written) || written.ToUInt64() != (ulong)buffer.Length)
            throw new Win32Exception(Marshal.GetLastWin32Error(), String.Format("WriteProcessMemory failed at 0x{0:X}", address));
    }
}
'@

function Assert-BytesEqual([byte[]]$actual, [byte[]]$expected, [string]$label) {
    if ($actual.Length -ne $expected.Length) { throw "$label length mismatch." }
    for ($i = 0; $i -lt $actual.Length; $i++) {
        if ($actual[$i] -ne $expected[$i]) {
            throw ('{0} mismatch at +0x{1:X}: expected {2:X2}, got {3:X2}' -f $label, $i, $expected[$i], $actual[$i])
        }
    }
}

$process = Get-Process -Name SAN8RPK -ErrorAction Stop
if ($process.Id -ne 24568) { throw "SAN8RPK PID changed unexpectedly: $($process.Id)" }

$handle = [LiveMemoryPatch]::OpenProcess(0x0038, $false, $process.Id)
if ($handle -eq [IntPtr]::Zero) { throw 'OpenProcess failed.' }

$bases = [UInt64[]]@(0x21F67BE7B00, 0x21F67FE7B20)
$relationInsertOffset = 0xE0
$oldEndOffset = 0x348
$newRecord = [byte[]](0x02, 0x93, 0x00, 0xDB, 0x03, 0x01, 0x01)
$expectedPrefix = [byte[]](
    0x02, 0x93, 0x00, 0xE0, 0x07, 0x01, 0x01,
    0x02, 0x93, 0x00, 0x17, 0x08, 0x01, 0x01,
    0x02, 0x93, 0x00, 0x18, 0x08, 0x01, 0x01
)
$expectedEmptySlot = [byte[]](0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00)
$originalBlocks = @{}
$patchedBases = [System.Collections.Generic.List[UInt64]]::new()

try {
    # Validate both copies completely before changing either one.
    foreach ($base in $bases) {
        $prefix = [LiveMemoryPatch]::Read($handle, $base + $relationInsertOffset, $expectedPrefix.Length)
        Assert-BytesEqual $prefix $expectedPrefix ('relation prefix at 0x{0:X}' -f $base)

        $empty = [LiveMemoryPatch]::Read($handle, $base + $oldEndOffset, 7)
        Assert-BytesEqual $empty $expectedEmptySlot ('empty relation slot at 0x{0:X}' -f ($base + $oldEndOffset))

        $originalBlocks[$base] = [LiveMemoryPatch]::Read($handle, $base + $relationInsertOffset, ($oldEndOffset - $relationInsertOffset + 7))
    }

    foreach ($base in $bases) {
        [byte[]]$oldBlock = $originalBlocks[$base]
        $existingLength = $oldEndOffset - $relationInsertOffset
        $patched = New-Object byte[] ($existingLength + 7)
        [Array]::Copy($newRecord, 0, $patched, 0, 7)
        [Array]::Copy($oldBlock, 0, $patched, 7, $existingLength)
        [LiveMemoryPatch]::Write($handle, $base + $relationInsertOffset, $patched)
        $patchedBases.Add($base)
    }

    foreach ($base in $bases) {
        $verify = [LiveMemoryPatch]::Read($handle, $base + $relationInsertOffset, 7)
        Assert-BytesEqual $verify $newRecord ('new Guan-Lu friendly relation at 0x{0:X}' -f ($base + $relationInsertOffset))

        $shiftedPrefix = [LiveMemoryPatch]::Read($handle, $base + $relationInsertOffset + 7, $expectedPrefix.Length)
        Assert-BytesEqual $shiftedPrefix $expectedPrefix ('preserved shifted relations at 0x{0:X}' -f ($base + $relationInsertOffset + 7))

        $nextEmpty = [LiveMemoryPatch]::Read($handle, $base + $oldEndOffset + 7, 7)
        Assert-BytesEqual $nextEmpty $expectedEmptySlot ('next empty relation slot at 0x{0:X}' -f ($base + $oldEndOffset + 7))
    }

    'PATCH_OK PID={0} COPIES={1} RECORD=02-93-00-DB-03-01-01' -f $process.Id, $bases.Count
    foreach ($base in $bases) { '  relation array 0x{0:X}, inserted at 0x{1:X}' -f $base, ($base + $relationInsertOffset) }
}
catch {
    foreach ($base in $patchedBases) {
        try { [LiveMemoryPatch]::Write($handle, $base + $relationInsertOffset, [byte[]]$originalBlocks[$base]) } catch { }
    }
    throw
}
finally {
    [LiveMemoryPatch]::CloseHandle($handle) | Out-Null
}
