$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class SelectedOfficerDiff {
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

    public static HashSet<ulong> FindU16(IntPtr process, ushort value) {
        var result = new HashSet<ulong>();
        byte lo = (byte)value, hi = (byte)(value >> 8);
        ulong address = 0, maxAddress = 0x00007FFFFFFFFFFFUL;
        int mbiSize = Marshal.SizeOf(typeof(MEMORY_BASIC_INFORMATION));
        while (address < maxAddress) {
            MEMORY_BASIC_INFORMATION mbi;
            if (VirtualQueryEx(process, new UIntPtr(address), out mbi, new UIntPtr((uint)mbiSize)) == UIntPtr.Zero) break;
            ulong regionBase = mbi.BaseAddress.ToUInt64(), regionSize = mbi.RegionSize.ToUInt64();
            uint p = mbi.Protect & 0xFF;
            bool readable = p == 0x02 || p == 0x04 || p == 0x08 || p == 0x20 || p == 0x40 || p == 0x80;
            bool privateMemory = mbi.Type == 0x20000;
            if (mbi.State == 0x1000 && readable && privateMemory && (mbi.Protect & 0x100) == 0 && regionSize > 0) {
                const int chunkSize = 8 * 1024 * 1024;
                byte previous = 0;
                bool havePrevious = false;
                for (ulong off = 0; off < regionSize; off += chunkSize) {
                    int want = (int)Math.Min((ulong)chunkSize, regionSize - off);
                    var chunk = new byte[want];
                    UIntPtr got;
                    if (!ReadProcessMemory(process, new UIntPtr(regionBase + off), chunk, new UIntPtr((uint)want), out got) || got.ToUInt64() == 0) { havePrevious = false; continue; }
                    int n = (int)got.ToUInt64();
                    if (havePrevious && previous == lo && chunk[0] == hi) result.Add(regionBase + off - 1);
                    for (int i = 0; i + 1 < n; i++) if (chunk[i] == lo && chunk[i+1] == hi) result.Add(regionBase + off + (ulong)i);
                    previous = chunk[n-1];
                    havePrevious = true;
                }
            }
            ulong next = regionBase + regionSize;
            if (next <= address) break;
            address = next;
        }
        return result;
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
$handle = [SelectedOfficerDiff]::OpenProcess(0x0410, $false, $process.Id)
if ($handle -eq [IntPtr]::Zero) { throw 'OpenProcess failed.' }
try {
    # Current page: Guan Yu. Test both one-based ID 147 and zero-based ID 146.
    $guanOne = [SelectedOfficerDiff]::FindU16($handle, 147)
    $guanZero = [SelectedOfficerDiff]::FindU16($handle, 146)
    'SNAPSHOT_READY PID={0} GUAN_ONE_CANDIDATES={1} GUAN_ZERO_CANDIDATES={2}' -f $process.Id, $guanOne.Count, $guanZero.Count
    'Switch to Lu Bu on the same Relations page, then press Enter.'
    [Console]::ReadLine() | Out-Null

    $luOne = [SelectedOfficerDiff]::FindU16($handle, 987)
    $luZero = [SelectedOfficerDiff]::FindU16($handle, 986)
    $oneChanged = [System.Collections.Generic.List[UInt64]]::new()
    $zeroChanged = [System.Collections.Generic.List[UInt64]]::new()
    foreach ($address in $guanOne) { if ($luOne.Contains($address)) { $oneChanged.Add($address) } }
    foreach ($address in $guanZero) { if ($luZero.Contains($address)) { $zeroChanged.Add($address) } }
    'DIFF_READY ONE_BASED_CHANGED={0} ZERO_BASED_CHANGED={1}' -f $oneChanged.Count, $zeroChanged.Count
    foreach ($address in ($oneChanged | Select-Object -First 200)) {
        try {
            $start = if ($address -ge 16) { $address - 16 } else { $address }
            $bytes = [SelectedOfficerDiff]::Read($handle, $start, 40)
            $hex = ($bytes | ForEach-Object { $_.ToString('X2') }) -join ' '
            'ONE 0x{0:X} CONTEXT@0x{1:X} {2}' -f $address, $start, $hex
        } catch { }
    }
    foreach ($address in ($zeroChanged | Select-Object -First 200)) {
        try {
            $start = if ($address -ge 16) { $address - 16 } else { $address }
            $bytes = [SelectedOfficerDiff]::Read($handle, $start, 40)
            $hex = ($bytes | ForEach-Object { $_.ToString('X2') }) -join ' '
            'ZERO 0x{0:X} CONTEXT@0x{1:X} {2}' -f $address, $start, $hex
        } catch { }
    }
}
finally { [SelectedOfficerDiff]::CloseHandle($handle) | Out-Null }
