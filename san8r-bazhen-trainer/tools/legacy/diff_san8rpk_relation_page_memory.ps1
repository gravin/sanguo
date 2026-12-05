param(
    [string]$ArchivePath,
    [switch]$ArchiveOnly
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class RelationPageMemoryDiff {
    [StructLayout(LayoutKind.Sequential)]
    public struct MEMORY_BASIC_INFORMATION {
        public UIntPtr BaseAddress;
        public UIntPtr AllocationBase;
        public uint AllocationProtect;
        public UIntPtr RegionSize;
        public uint State;
        public uint Protect;
        public uint Type;
    }
    [DllImport("kernel32.dll", SetLastError=true)] public static extern IntPtr OpenProcess(uint access, bool inherit, int processId);
    [DllImport("kernel32.dll", SetLastError=true)] public static extern bool ReadProcessMemory(IntPtr process, UIntPtr address, byte[] buffer, UIntPtr size, out UIntPtr read);
    [DllImport("kernel32.dll", SetLastError=true)] public static extern UIntPtr VirtualQueryEx(IntPtr process, UIntPtr address, out MEMORY_BASIC_INFORMATION info, UIntPtr length);
    [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr handle);

    public static uint Hash(byte[] data, int length) {
        uint hash = 2166136261U;
        for (int i = 0; i < length; i++) { hash ^= data[i]; hash *= 16777619U; }
        return hash;
    }

    public static Dictionary<ulong,uint> SnapshotHashes(IntPtr process) {
        var result = new Dictionary<ulong,uint>();
        Walk(process, delegate(ulong address, byte[] page, int length) { result[address] = Hash(page, length); });
        return result;
    }

    public static Dictionary<ulong,byte[]> CaptureChanged(IntPtr process, Dictionary<ulong,uint> baseline) {
        var result = new Dictionary<ulong,byte[]>();
        Walk(process, delegate(ulong address, byte[] page, int length) {
            uint oldHash;
            uint now = Hash(page, length);
            if (baseline.TryGetValue(address, out oldHash) && oldHash != now) {
                var copy = new byte[length];
                Buffer.BlockCopy(page, 0, copy, 0, length);
                result[address] = copy;
            }
        });
        return result;
    }

    delegate void PageVisitor(ulong address, byte[] page, int length);

    static void Walk(IntPtr process, PageVisitor visitor) {
        ulong address = 0, maxAddress = 0x00007FFFFFFFFFFFUL;
        int mbiSize = Marshal.SizeOf(typeof(MEMORY_BASIC_INFORMATION));
        while (address < maxAddress) {
            MEMORY_BASIC_INFORMATION mbi;
            if (VirtualQueryEx(process, new UIntPtr(address), out mbi, new UIntPtr((uint)mbiSize)) == UIntPtr.Zero) break;
            ulong regionBase = mbi.BaseAddress.ToUInt64(), regionSize = mbi.RegionSize.ToUInt64();
            uint p = mbi.Protect & 0xFF;
            bool readable = p == 0x02 || p == 0x04 || p == 0x08 || p == 0x20 || p == 0x40 || p == 0x80;
            if (mbi.State == 0x1000 && mbi.Type == 0x20000 && readable && (mbi.Protect & 0x100) == 0 && regionSize > 0) {
                const int chunkSize = 8 * 1024 * 1024;
                for (ulong off = 0; off < regionSize; off += chunkSize) {
                    int want = (int)Math.Min((ulong)chunkSize, regionSize - off);
                    var chunk = new byte[want];
                    UIntPtr got;
                    if (!ReadProcessMemory(process, new UIntPtr(regionBase + off), chunk, new UIntPtr((uint)want), out got) || got.ToUInt64() == 0) continue;
                    int n = (int)got.ToUInt64();
                    for (int pos = 0; pos < n; pos += 4096) {
                        int length = Math.Min(4096, n - pos);
                        var page = new byte[length];
                        Buffer.BlockCopy(chunk, pos, page, 0, length);
                        visitor(regionBase + off + (ulong)pos, page, length);
                    }
                }
            }
            ulong next = regionBase + regionSize;
            if (next <= address) break;
            address = next;
        }
    }

    public static byte[] Read(IntPtr process, ulong address, int length) {
        var buffer = new byte[length];
        UIntPtr read;
        if (!ReadProcessMemory(process, new UIntPtr(address), buffer, new UIntPtr((uint)length), out read) || read.ToUInt64() != (ulong)length)
            throw new Win32Exception(Marshal.GetLastWin32Error(), String.Format("Read failed at 0x{0:X}", address));
        return buffer;
    }
}
'@

$process = Get-Process -Name SAN8RPK -ErrorAction Stop
$handle = [RelationPageMemoryDiff]::OpenProcess(0x0410, $false, $process.Id)
if ($handle -eq [IntPtr]::Zero) { throw 'OpenProcess failed.' }
try {
    $luHashes = [RelationPageMemoryDiff]::SnapshotHashes($handle)
    'LU_BASELINE_READY PAGES={0}' -f $luHashes.Count
    'Switch to Guan Yu on the same Relations page, then press Enter.'
    [Console]::ReadLine() | Out-Null

    $guanChanged = [RelationPageMemoryDiff]::CaptureChanged($handle, $luHashes)
    'GUAN_CAPTURE_READY CHANGED_PAGES={0}' -f $guanChanged.Count
    'Switch back to Lu Bu on the same Relations page, then press Enter.'
    [Console]::ReadLine() | Out-Null

    $stablePages = 0
    $runs = [System.Collections.Generic.List[string]]::new()
    $pointerDiffs = [System.Collections.Generic.List[string]]::new()
    $scalarDiffs = [System.Collections.Generic.List[string]]::new()
    $archiveStream = $null
    $archiveWriter = $null
    if ($ArchivePath) {
        $resolvedArchivePath = [IO.Path]::GetFullPath($ArchivePath)
        $archiveStream = [IO.File]::Open($resolvedArchivePath, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::Read)
        $archiveWriter = [IO.BinaryWriter]::new($archiveStream)
        $archiveWriter.Write([Text.Encoding]::ASCII.GetBytes('S8RDIFF1'))
    }
    foreach ($entry in $guanChanged.GetEnumerator()) {
        $address = [UInt64]$entry.Key
        [byte[]]$guan = $entry.Value
        try { $lu = [RelationPageMemoryDiff]::Read($handle, $address, $guan.Length) } catch { continue }
        if ([RelationPageMemoryDiff]::Hash($lu, $lu.Length) -ne $luHashes[$address]) { continue }
        $stablePages++
        if ($archiveWriter) {
            $archiveWriter.Write([UInt64]$address)
            $archiveWriter.Write([Int32]$guan.Length)
            $archiveWriter.Write($guan)
            $archiveWriter.Write($lu)
        }
        if ($ArchiveOnly) { continue }
        for ($q = 0; $q + 7 -lt $guan.Length; $q += 8) {
            $gq = [BitConverter]::ToUInt64($guan, $q)
            $lq = [BitConverter]::ToUInt64($lu, $q)
            if ($gq -eq $lq) { continue }
            $gPointer = (($gq -ge 0x0000020000000000 -and $gq -lt 0x0000030000000000) -or ($gq -ge 0x00007F0000000000 -and $gq -lt 0x0000800000000000))
            $lPointer = (($lq -ge 0x0000020000000000 -and $lq -lt 0x0000030000000000) -or ($lq -ge 0x00007F0000000000 -and $lq -lt 0x0000800000000000))
            if ($gPointer -and $lPointer) {
                $pointerDiffs.Add(('0x{0:X} GUAN_PTR=0x{1:X} LU_PTR=0x{2:X}' -f ($address + $q), $gq, $lq))
            }
        }
        for ($q = 0; $q + 3 -lt $guan.Length; $q += 4) {
            $gv = [BitConverter]::ToUInt32($guan, $q)
            $lv = [BitConverter]::ToUInt32($lu, $q)
            if ($gv -ne $lv -and $gv -le 10000 -and $lv -le 10000) {
                $scalarDiffs.Add(('0x{0:X} GUAN_U32={1} LU_U32={2}' -f ($address + $q), $gv, $lv))
            }
        }
        $i = 0
        while ($i -lt $guan.Length) {
            if ($guan[$i] -eq $lu[$i]) { $i++; continue }
            $start = $i
            while ($i -lt $guan.Length -and $guan[$i] -ne $lu[$i]) { $i++ }
            $length = $i - $start
            if ($length -le 64) {
                $ghex = ($guan[$start..($i-1)] | ForEach-Object { $_.ToString('X2') }) -join '-'
                $lhex = ($lu[$start..($i-1)] | ForEach-Object { $_.ToString('X2') }) -join '-'
                $runs.Add(('0x{0:X} len={1} GUAN={2} LU={3}' -f ($address + $start), $length, $ghex, $lhex))
            }
        }
    }
    if ($archiveWriter) { $archiveWriter.Dispose(); $archiveWriter = $null; $archiveStream = $null }
    'STABLE_DIFF_READY PAGES={0} RUNS={1} POINTERS={2} SCALARS={3}' -f $stablePages, $runs.Count, $pointerDiffs.Count, $scalarDiffs.Count
    if ($ArchivePath) { 'ARCHIVE_READY PATH={0}' -f ([IO.Path]::GetFullPath($ArchivePath)) }
    if ($ArchiveOnly) { return }
    '--- POINTER CANDIDATES ---'
    $pointerDiffs | Select-Object -First 1000
    '--- SMALL SCALAR CANDIDATES ---'
    $scalarDiffs | Select-Object -First 1000
}
finally {
    if ($archiveWriter) { $archiveWriter.Dispose() }
    elseif ($archiveStream) { $archiveStream.Dispose() }
    [RelationPageMemoryDiff]::CloseHandle($handle) | Out-Null
}
