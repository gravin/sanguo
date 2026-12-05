param(
    [switch]$InteractiveNameDiff,
    [switch]$RelationOnly,
    [switch]$FastPairOnly
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public static class RelationPatternScan {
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

    static int IndexOf(byte[] data, int length, byte[] pattern, int start) {
        byte first = pattern[0];
        int limit = length - pattern.Length;
        for (int i = start; i <= limit; i++) {
            if (data[i] != first) continue;
            bool ok = true;
            for (int j = 1; j < pattern.Length; j++) if (data[i+j] != pattern[j]) { ok = false; break; }
            if (ok) return i;
        }
        return -1;
    }

    public static Dictionary<string,List<ulong>> Scan(IntPtr process, Dictionary<string,byte[]> patterns) {
        var hits = new Dictionary<string,List<ulong>>();
        foreach (var kv in patterns) hits[kv.Key] = new List<ulong>();
        int maxPattern = 1;
        foreach (var kv in patterns) maxPattern = Math.Max(maxPattern, kv.Value.Length);
        ulong address = 0, maxAddress = 0x00007FFFFFFFFFFFUL;
        int mbiSize = Marshal.SizeOf(typeof(MEMORY_BASIC_INFORMATION));
        while (address < maxAddress) {
            MEMORY_BASIC_INFORMATION mbi;
            if (VirtualQueryEx(process, new UIntPtr(address), out mbi, new UIntPtr((uint)mbiSize)) == UIntPtr.Zero) break;
            ulong regionBase = mbi.BaseAddress.ToUInt64(), regionSize = mbi.RegionSize.ToUInt64();
            uint p = mbi.Protect & 0xFF;
            bool readable = p == 0x02 || p == 0x04 || p == 0x08 || p == 0x20 || p == 0x40 || p == 0x80;
            if (mbi.State == 0x1000 && readable && mbi.Type == 0x20000 && (mbi.Protect & 0x100) == 0 && regionSize > 0) {
                const int chunkSize = 4 * 1024 * 1024;
                byte[] overlap = new byte[0];
                for (ulong off = 0; off < regionSize; off += chunkSize) {
                    int want = (int)Math.Min((ulong)chunkSize, regionSize - off);
                    var chunk = new byte[want];
                    UIntPtr got;
                    if (!ReadProcessMemory(process, new UIntPtr(regionBase + off), chunk, new UIntPtr((uint)want), out got) || got.ToUInt64() == 0) { overlap = new byte[0]; continue; }
                    int n = (int)got.ToUInt64();
                    var scan = new byte[overlap.Length + n];
                    Buffer.BlockCopy(overlap, 0, scan, 0, overlap.Length);
                    Buffer.BlockCopy(chunk, 0, scan, overlap.Length, n);
                    foreach (var kv in patterns) {
                        int from = 0;
                        while (true) {
                            int found = IndexOf(scan, scan.Length, kv.Value, from);
                            if (found < 0) break;
                            hits[kv.Key].Add(regionBase + off - (ulong)overlap.Length + (ulong)found);
                            from = found + 1;
                        }
                    }
                    int keep = Math.Min(maxPattern - 1, scan.Length);
                    overlap = new byte[keep];
                    Buffer.BlockCopy(scan, scan.Length - keep, overlap, 0, keep);
                }
            }
            ulong next = regionBase + regionSize;
            if (next <= address) break;
            address = next;
        }
        return hits;
    }
}
'@

function B([int[]]$values) { return [byte[]]$values }

$patterns = [System.Collections.Generic.Dictionary[string,byte[]]]::new()
$patterns['raw_5byte_records'] = B @(
    2,0x93,0,0x90,2, 2,0x93,0,0xB8,3, 1,0x93,0,0xDB,3,
    2,0x93,0,0xE0,7, 2,0x93,0,0x17,8, 2,0x93,0,0x18,8)
$patterns['targets_u16_all'] = B @(0x90,2, 0xB8,3, 0xDB,3, 0xE0,7, 0x17,8, 0x18,8)
$patterns['targets_u16_likes'] = B @(0x90,2, 0xB8,3, 0xE0,7, 0x17,8, 0x18,8)
$patterns['type_u8_target_u16'] = B @(2,0x90,2, 2,0xB8,3, 1,0xDB,3, 2,0xE0,7, 2,0x17,8, 2,0x18,8)
$patterns['target_u16_type_u8'] = B @(0x90,2,2, 0xB8,3,2, 0xDB,3,1, 0xE0,7,2, 0x17,8,2, 0x18,8,2)
$patterns['targets_u32_all'] = B @(0x90,2,0,0, 0xB8,3,0,0, 0xDB,3,0,0, 0xE0,7,0,0, 0x17,8,0,0, 0x18,8,0,0)
$patterns['targets_u32_likes'] = B @(0x90,2,0,0, 0xB8,3,0,0, 0xE0,7,0,0, 0x17,8,0,0, 0x18,8,0,0)
$patterns['target_u16_type_u16'] = B @(0x90,2,2,0, 0xB8,3,2,0, 0xDB,3,1,0, 0xE0,7,2,0, 0x17,8,2,0, 0x18,8,2,0)
$patterns['pair_u16_guan_lu'] = B @(0x93,0,0xDB,3)
$patterns['pair_u16_lu_guan'] = B @(0xDB,3,0x93,0)
$patterns['pair_u32_guan_lu'] = B @(0x93,0,0,0,0xDB,3,0,0)
$patterns['pair_u32_lu_guan'] = B @(0xDB,3,0,0,0x93,0,0,0)
$patterns['pair_u16_type_after'] = B @(0x93,0,0xDB,3,1)
$patterns['type_before_pair_u16'] = B @(1,0x93,0,0xDB,3)
$patterns['pair_u32_type_after'] = B @(0x93,0,0,0,0xDB,3,0,0,1,0,0,0)
$patterns['type_before_pair_u32'] = B @(1,0,0,0,0x93,0,0,0,0xDB,3,0,0)
$patterns['guan_like_bitset_le'] = B @(0x01,0,0,0,0,0,0x80,0x01)
$patterns['guan_like_bitset_be'] = B @(0x80,0,0,0,0,0,0x01,0x80)
$patterns['guan_2bit_value1_le'] = B @(0x01,0,0,0,0,0,0,0,0,0,0,0,0,0x40,0x01)
$patterns['guan_2bit_value2_le'] = B @(0x02,0,0,0,0,0,0,0,0,0,0,0,0,0x80,0x02)
$patterns['guan_2bit_value1_be'] = B @(0x40,0,0,0,0,0,0,0,0,0,0,0,0,0x01,0x40)
$patterns['guan_2bit_value2_be'] = B @(0x80,0,0,0,0,0,0,0,0,0,0,0,0,0x02,0x80)
$patterns['pair_u16_zero_based'] = B @(0x92,0,0xDA,3)
$patterns['pair_u32_zero_based'] = B @(0x92,0,0,0,0xDA,3,0,0)
$patterns['targets_u16_all_zero_based'] = B @(0x8F,2, 0xB7,3, 0xDA,3, 0xDF,7, 0x16,8, 0x17,8)
$patterns['targets_u32_all_zero_based'] = B @(0x8F,2,0,0, 0xB7,3,0,0, 0xDA,3,0,0, 0xDF,7,0,0, 0x16,8,0,0, 0x17,8,0,0)
$patterns['name_guan_simp_utf16'] = [Text.Encoding]::Unicode.GetBytes('关羽')
$patterns['name_lu_simp_utf16'] = [Text.Encoding]::Unicode.GetBytes('吕布')
$patterns['name_guan_jp_utf16'] = [Text.Encoding]::Unicode.GetBytes('関羽')
$patterns['name_lu_trad_utf16'] = [Text.Encoding]::Unicode.GetBytes('呂布')
$patterns['name_guan_simp_utf8'] = [Text.Encoding]::UTF8.GetBytes('关羽')
$patterns['name_lu_simp_utf8'] = [Text.Encoding]::UTF8.GetBytes('吕布')
$patterns['known_live_relation_anchor'] = B @(2,0x93,0,0x90,2,1,0, 2,0x93,0,0xB8,3,1,0)

# Candidate structure-of-arrays layouts derived from the fixed relation table.
$fixPath = 'D:\game\XD9034\v1.1.0\SAN8R\0010_PK\fixdata.bin'
$fixFile = [IO.File]::ReadAllBytes($fixPath)
$fixPayload = New-Object byte[] ($fixFile.Length - 20)
[Array]::Copy($fixFile, 20, $fixPayload, 0, $fixPayload.Length)
$fixInput = [IO.MemoryStream]::new($fixPayload, $false)
$fixZlib = [IO.Compression.ZLibStream]::new($fixInput, [IO.Compression.CompressionMode]::Decompress)
$fixOutput = [IO.MemoryStream]::new()
$fixZlib.CopyTo($fixOutput)
$fixZlib.Dispose(); $fixInput.Dispose()
$fixDecoded = $fixOutput.ToArray(); $fixOutput.Dispose()
$types = [System.Collections.Generic.List[byte]]::new()
$sources16 = [System.Collections.Generic.List[byte]]::new()
$targets16 = [System.Collections.Generic.List[byte]]::new()
$sources32 = [System.Collections.Generic.List[byte]]::new()
$targets32 = [System.Collections.Generic.List[byte]]::new()
for ($n = 0; $n -lt 196; $n++) {
    $o = 0x241BB + 5 * $n
    $types.Add($fixDecoded[$o])
    $s = [BitConverter]::ToUInt16($fixDecoded, $o + 1)
    $t = [BitConverter]::ToUInt16($fixDecoded, $o + 3)
    $sources16.AddRange([BitConverter]::GetBytes($s)); $targets16.AddRange([BitConverter]::GetBytes($t))
    $sources32.AddRange([BitConverter]::GetBytes([UInt32]$s)); $targets32.AddRange([BitConverter]::GetBytes([UInt32]$t))
}
$patterns['soa_types_first64'] = [byte[]]$types.GetRange(0, 64).ToArray()
$patterns['soa_sources_u16_first32'] = [byte[]]$sources16.GetRange(0, 64).ToArray()
$patterns['soa_targets_u16_first32'] = [byte[]]$targets16.GetRange(0, 64).ToArray()
$patterns['soa_sources_u32_first24'] = [byte[]]$sources32.GetRange(0, 96).ToArray()
$patterns['soa_targets_u32_first24'] = [byte[]]$targets32.GetRange(0, 96).ToArray()
$patterns['fixdata_compressed_prefix64'] = [byte[]]$fixPayload[0..63]

# Common expanded AoS layouts used when the packed 5-byte fixed table is parsed
# into runtime structures.  Six records are enough to avoid false positives.
function New-RelationLayoutPattern([object[]]$records, [int]$stride, [string]$layout) {
    $bytes = New-Object byte[] ($records.Count * $stride)
    for ($i = 0; $i -lt $records.Count; $i++) {
        $base = $i * $stride
        $r = $records[$i]
        switch ($layout) {
            'type32_s16_t16' {
                [Array]::Copy([BitConverter]::GetBytes([UInt32]$r.Type), 0, $bytes, $base, 4)
                [Array]::Copy([BitConverter]::GetBytes([UInt16]$r.S), 0, $bytes, $base + 4, 2)
                [Array]::Copy([BitConverter]::GetBytes([UInt16]$r.T), 0, $bytes, $base + 6, 2)
            }
            's16_t16_type32' {
                [Array]::Copy([BitConverter]::GetBytes([UInt16]$r.S), 0, $bytes, $base, 2)
                [Array]::Copy([BitConverter]::GetBytes([UInt16]$r.T), 0, $bytes, $base + 2, 2)
                [Array]::Copy([BitConverter]::GetBytes([UInt32]$r.Type), 0, $bytes, $base + 4, 4)
            }
            'type32_s32_t32' {
                [Array]::Copy([BitConverter]::GetBytes([UInt32]$r.Type), 0, $bytes, $base, 4)
                [Array]::Copy([BitConverter]::GetBytes([UInt32]$r.S), 0, $bytes, $base + 4, 4)
                [Array]::Copy([BitConverter]::GetBytes([UInt32]$r.T), 0, $bytes, $base + 8, 4)
            }
            's32_t32_type32' {
                [Array]::Copy([BitConverter]::GetBytes([UInt32]$r.S), 0, $bytes, $base, 4)
                [Array]::Copy([BitConverter]::GetBytes([UInt32]$r.T), 0, $bytes, $base + 4, 4)
                [Array]::Copy([BitConverter]::GetBytes([UInt32]$r.Type), 0, $bytes, $base + 8, 4)
            }
        }
    }
    return [byte[]]$bytes
}
$firstRuntimeRecords = @()
for ($i = 0; $i -lt 6; $i++) {
    $o = 0x241BB + 5 * $i
    $firstRuntimeRecords += [pscustomobject]@{ Type=$fixDecoded[$o]; S=[BitConverter]::ToUInt16($fixDecoded,$o+1); T=[BitConverter]::ToUInt16($fixDecoded,$o+3) }
}
$patterns['aos8_type32_s16_t16'] = New-RelationLayoutPattern $firstRuntimeRecords 8 'type32_s16_t16'
$patterns['aos8_s16_t16_type32'] = New-RelationLayoutPattern $firstRuntimeRecords 8 's16_t16_type32'
$patterns['aos12_type32_s32_t32'] = New-RelationLayoutPattern $firstRuntimeRecords 12 'type32_s32_t32'
$patterns['aos12_s32_t32_type32'] = New-RelationLayoutPattern $firstRuntimeRecords 12 's32_t32_type32'
$patterns['aos16_type32_s32_t32'] = New-RelationLayoutPattern $firstRuntimeRecords 16 'type32_s32_t32'
$patterns['aos16_s32_t32_type32'] = New-RelationLayoutPattern $firstRuntimeRecords 16 's32_t32_type32'

$keepPatterns = @(
    'known_live_relation_anchor',
    'fixdata_compressed_prefix64',
    'name_guan_simp_utf16',
    'name_lu_simp_utf16',
    'name_guan_jp_utf16',
    'name_lu_trad_utf16',
    'name_guan_simp_utf8',
    'name_lu_simp_utf8',
    'aos8_type32_s16_t16',
    'aos8_s16_t16_type32',
    'aos12_type32_s32_t32',
    'aos12_s32_t32_type32',
    'aos16_type32_s32_t32',
    'aos16_s32_t32_type32'
)
if ($InteractiveNameDiff) {
    $keepPatterns = @('name_guan_simp_utf16', 'name_lu_simp_utf16')
}
if ($RelationOnly) {
    $keepPatterns = @(
        'raw_5byte_records',
        'targets_u16_all',
        'type_u8_target_u16',
        'targets_u32_all',
        'target_u16_type_u16',
        'pair_u16_guan_lu',
        'pair_u32_guan_lu',
        'known_live_relation_anchor',
        'soa_types_first64',
        'soa_sources_u16_first32',
        'soa_targets_u16_first32',
        'soa_sources_u32_first24',
        'soa_targets_u32_first24',
        'aos8_type32_s16_t16',
        'aos8_s16_t16_type32',
        'aos12_type32_s32_t32',
        'aos12_s32_t32_type32',
        'aos16_type32_s32_t32',
        'aos16_s32_t32_type32'
    )
}
if ($FastPairOnly) {
    $keepPatterns = @(
        'raw_5byte_records',
        'pair_u16_guan_lu',
        'pair_u16_lu_guan',
        'pair_u32_guan_lu',
        'pair_u32_lu_guan',
        'known_live_relation_anchor'
    )
}
foreach ($key in @($patterns.Keys)) {
    if ($key -notin $keepPatterns) { $patterns.Remove($key) | Out-Null }
}

$process = Get-Process -Name SAN8RPK -ErrorAction Stop
$handle = [RelationPatternScan]::OpenProcess(0x0410, $false, $process.Id)
if ($handle -eq [IntPtr]::Zero) { throw 'OpenProcess failed.' }
try {
    $hits = [RelationPatternScan]::Scan($handle, $patterns)
    foreach ($name in $patterns.Keys) {
        $items = $hits[$name]
        '{0}: count={1} {2}' -f $name, $items.Count, (($items | Select-Object -First 20 | ForEach-Object { '0x{0:X}' -f $_ }) -join ', ')
    }
    if ($InteractiveNameDiff) {
        'LU_NAME_BASELINE_READY; switch to Guan Yu on the same page, then signal Codex.'
        [Console]::ReadLine() | Out-Null
        $after = [RelationPatternScan]::Scan($handle, $patterns)
        $beforeLu = [System.Collections.Generic.HashSet[UInt64]]::new([UInt64[]]$hits['name_lu_simp_utf16'])
        $beforeGuan = [System.Collections.Generic.HashSet[UInt64]]::new([UInt64[]]$hits['name_guan_simp_utf16'])
        $afterLu = [System.Collections.Generic.HashSet[UInt64]]::new([UInt64[]]$after['name_lu_simp_utf16'])
        $afterGuan = [System.Collections.Generic.HashSet[UInt64]]::new([UInt64[]]$after['name_guan_simp_utf16'])
        $luToGuan = [System.Collections.Generic.List[UInt64]]::new()
        foreach ($address in $beforeLu) {
            if ($afterGuan.Contains($address) -and -not $beforeGuan.Contains($address)) { $luToGuan.Add($address) }
        }
        $guanToLu = [System.Collections.Generic.List[UInt64]]::new()
        foreach ($address in $beforeGuan) {
            if ($afterLu.Contains($address) -and -not $afterGuan.Contains($address)) { $guanToLu.Add($address) }
        }
        'NAME_DIFF_READY LU_TO_GUAN={0} GUAN_TO_LU={1}' -f $luToGuan.Count, $guanToLu.Count
        'LU_TO_GUAN_ADDRS={0}' -f (($luToGuan | ForEach-Object { '0x{0:X}' -f $_ }) -join ',')
        'GUAN_TO_LU_ADDRS={0}' -f (($guanToLu | ForEach-Object { '0x{0:X}' -f $_ }) -join ',')
    }
}
finally { [RelationPatternScan]::CloseHandle($handle) | Out-Null }
