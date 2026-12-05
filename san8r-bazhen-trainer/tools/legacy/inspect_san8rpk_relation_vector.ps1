param(
    [UInt64[]]$Bases = [UInt64[]]@(0x21F67BE7B00, 0x21F67FE7B20),
    [switch]$NameBuffer,
    [switch]$NoPointerRefs
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class ProcMemory {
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

    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern IntPtr OpenProcess(uint access, bool inherit, int processId);

    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern bool ReadProcessMemory(IntPtr process, UIntPtr address, byte[] buffer, UIntPtr size, out UIntPtr read);

    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern UIntPtr VirtualQueryEx(IntPtr process, UIntPtr address, out MEMORY_BASIC_INFORMATION info, UIntPtr length);

    [DllImport("kernel32.dll")]
    public static extern bool CloseHandle(IntPtr handle);

    public static byte[] Read(IntPtr process, ulong address, int length) {
        var buffer = new byte[length];
        UIntPtr read;
        if (!ReadProcessMemory(process, new UIntPtr(address), buffer, new UIntPtr((uint)length), out read) || read.ToUInt64() != (ulong)length)
            throw new Win32Exception(Marshal.GetLastWin32Error(), String.Format("ReadProcessMemory failed at 0x{0:X}", address));
        return buffer;
    }

    public static ulong[] FindPointer(IntPtr process, ulong value) {
        var result = new List<ulong>();
        byte[] needle = BitConverter.GetBytes(value);
        ulong address = 0;
        ulong maxAddress = 0x00007FFFFFFFFFFFUL;
        int mbiSize = Marshal.SizeOf(typeof(MEMORY_BASIC_INFORMATION));
        while (address < maxAddress) {
            MEMORY_BASIC_INFORMATION mbi;
            UIntPtr queried = VirtualQueryEx(process, new UIntPtr(address), out mbi, new UIntPtr((uint)mbiSize));
            if (queried == UIntPtr.Zero) break;
            ulong regionBase = mbi.BaseAddress.ToUInt64();
            ulong regionSize = mbi.RegionSize.ToUInt64();
            bool committed = mbi.State == 0x1000;
            uint p = mbi.Protect & 0xFF;
            bool readable = p == 0x02 || p == 0x04 || p == 0x20 || p == 0x40 || p == 0x08 || p == 0x80;
            bool guard = (mbi.Protect & 0x100) != 0;
            if (committed && readable && !guard && regionSize > 0 && regionSize <= Int32.MaxValue) {
                const int chunkSize = 4 * 1024 * 1024;
                ulong offset = 0;
                byte[] overlap = new byte[0];
                while (offset < regionSize) {
                    int take = (int)Math.Min((ulong)chunkSize, regionSize - offset);
                    var chunk = new byte[take];
                    UIntPtr got;
                    if (ReadProcessMemory(process, new UIntPtr(regionBase + offset), chunk, new UIntPtr((uint)take), out got) && got.ToUInt64() > 0) {
                        int n = (int)got.ToUInt64();
                        var scan = new byte[overlap.Length + n];
                        Buffer.BlockCopy(overlap, 0, scan, 0, overlap.Length);
                        Buffer.BlockCopy(chunk, 0, scan, overlap.Length, n);
                        for (int i = 0; i <= scan.Length - needle.Length; i++) {
                            bool match = true;
                            for (int j = 0; j < needle.Length; j++) if (scan[i+j] != needle[j]) { match = false; break; }
                            if (match) result.Add(regionBase + offset - (ulong)overlap.Length + (ulong)i);
                        }
                        int keep = Math.Min(needle.Length - 1, scan.Length);
                        overlap = new byte[keep];
                        Buffer.BlockCopy(scan, scan.Length - keep, overlap, 0, keep);
                    } else {
                        overlap = new byte[0];
                    }
                    offset += (ulong)take;
                }
            }
            ulong next = regionBase + regionSize;
            if (next <= address) break;
            address = next;
        }
        return result.ToArray();
    }
}
'@

$process = Get-Process -Name SAN8RPK -ErrorAction Stop
$handle = [ProcMemory]::OpenProcess(0x0410, $false, $process.Id)
if ($handle -eq [IntPtr]::Zero) { throw 'OpenProcess failed.' }

try {
    $bases = $Bases
    foreach ($base in $bases) {
        if ($NameBuffer) {
            $dumpStart = $base - 0x80
            $bytes = [ProcMemory]::Read($handle, $dumpStart, 0x200)
            "NAME_BUFFER=0x{0:X}" -f $base
            for ($i = 0; $i -lt $bytes.Length; $i += 16) {
                $hex = ($bytes[$i..([Math]::Min($i + 15, $bytes.Length - 1))] | ForEach-Object { $_.ToString('X2') }) -join ' '
                "  0x{0:X}: {1}" -f ($dumpStart + $i), $hex
            }
            if (-not $NoPointerRefs) {
                $baseRefs = [ProcMemory]::FindPointer($handle, $base)
                "  exact-pointer refs: {0}" -f (($baseRefs | ForEach-Object { '0x{0:X}' -f $_ }) -join ', ')
            }
            continue
        }
        $oldEnd = $base + 0x348
        $bytes = [ProcMemory]::Read($handle, $base + 0x320, 0x80)
        "BASE=0x{0:X} OLD_END=0x{1:X}" -f $base, $oldEnd
        for ($i = 0; $i -lt $bytes.Length; $i += 16) {
            $hex = ($bytes[$i..([Math]::Min($i + 15, $bytes.Length - 1))] | ForEach-Object { $_.ToString('X2') }) -join ' '
            "  0x{0:X}: {1}" -f ($base + 0x320 + $i), $hex
        }
        $baseRefs = [ProcMemory]::FindPointer($handle, $base)
        "  base-pointer refs: {0}" -f (($baseRefs | ForEach-Object { '0x{0:X}' -f $_ }) -join ', ')
        $endRefs = [ProcMemory]::FindPointer($handle, $oldEnd)
        "  end-pointer refs:  {0}" -f (($endRefs | ForEach-Object { '0x{0:X}' -f $_ }) -join ', ')
        foreach ($ref in $baseRefs) {
            try {
                $metaStart = if ($ref -ge 8) { $ref - 8 } else { $ref }
                $meta = [ProcMemory]::Read($handle, $metaStart, 40)
                $vals = for ($j = 0; $j -lt 40; $j += 8) { [BitConverter]::ToUInt64($meta, $j) }
                "    around ref 0x{0:X}: {1}" -f $ref, (($vals | ForEach-Object { '0x{0:X}' -f $_ }) -join ' | ')
            } catch { }
        }
    }
}
finally {
    [ProcMemory]::CloseHandle($handle) | Out-Null
}
