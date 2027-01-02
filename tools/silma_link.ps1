# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
<#
.SYNOPSIS
How a Silma monitor sees this computer's cable, read over DDC/CI (spec/ddcci/README.md "Status codes").
.DESCRIPTION
It only reads, through the Monitor Configuration API of Windows (dxva2.dll): no driver library, no administrator rights.
Start it in a terminal:  powershell -ExecutionPolicy Bypass -File silma_link.ps1
Not tried on a Windows computer yet.
.PARAMETER Raw
Print the codes as they came, for a report.
.PARAMETER Decode
No monitor: explain codes that -Raw printed, for example "60=000F E0=0001 E1=0001 ...".
#>
param([switch]$Raw, [string]$Decode)
$ErrorActionPreference = 'Stop'

# the same lists as in tools/silma_link.py
$Inputs = @{ 0x01 = 'VGA'; 0x0F = 'USB-C'; 0x11 = 'HDMI'; 0x12 = 'Mini HDMI' }
$Reasons = @{ 0 = 'no reason given'; 1 = 'its line rate is too low'; 2 = 'too many lines in all'; 3 = 'its lines are too long in all'
    4 = 'the picture is too large'; 5 = 'it has no blanking'; 6 = 'its frames are too long'; 7 = 'its refresh rate is too low'
    8 = 'its refresh rate is too high'; 9 = 'the picture does not fit the panel timing'; 10 = 'it is interlaced'
    11 = 'the description of the stream makes no sense'; 12 = 'the link is too slow for it' }
$Rates = @{ 0x06 = '1.62 Gb/s'; 0x0A = '2.7 Gb/s'; 0x14 = '5.4 Gb/s'; 0x1E = '8.1 Gb/s' }
$States = @{ 0 = 'no link'; 1 = 'the link is being trained'; 2 = 'link up, no picture on it'; 3 = 'link up, a picture on it' }
$Colours = @{ 0 = 'RGB'; 1 = 'YCbCr 4:2:2'; 2 = 'YCbCr 4:4:4'; 3 = 'grey only'; 4 = 'unknown' }
$Hdrs = @{ 0 = 'SDR'; 1 = 'HDR (PQ)'; 2 = 'HDR (HLG)' }

function Name($table, [int]$n) { if ($table.ContainsKey($n)) { $table[$n] } else { "code $n" } }
function Row($what, $text) { '{0,-11} {1}' -f $what, $text }
function Many([int]$n) { if ($n -eq 255) { '255 or more' } else { "$n" } }

function Show($v) {
    $inv = [Globalization.CultureInfo]::InvariantCulture
    $size = ''
    if ($v[0xE2]) { $size = [string]::Format($inv, '{0} x {1} at {2:F2} Hz', $v[0xE2], $v[0xE3], $v[0xE4] / 100.0) }
    switch ($v[0xE1] -band 0xFF) {
        0 { $pic = 'no signal' }
        1 { $pic = if ($size) { $size } else { 'a picture' } }
        default {
            $pic = 'refused: ' + (Name $Reasons ($v[0xE1] -shr 8))
            if ($size) { $pic += " ($size)" }
        }
    }
    Row 'Input' (Name $Inputs $v[0x60])
    Row 'Picture' $pic
    $link = $v[0xE6] -band 0xFF
    if (-not ($link -band 0x80)) { Row 'USB-C' 'nothing is plugged in'; return }
    $state = ($link -shr 4) -band 7
    $text = Name $States $state
    $lanes = $link -band 15
    if ($state) { $text += ", $lanes lane" + $(if ($lanes -ne 1) { 's' }) + ' of ' + (Name $Rates ($v[0xE6] -shr 8)) }
    Row 'USB-C' $text
    Row 'Video mode' ('DisplayPort over USB-C is ' + $(if ($v[0xE8] -band 2) { 'on' } else { 'off' }))
    if ($state -eq 3) {
        $f = $v[0xE5] -band 0xFF
        $bits = $v[0xE5] -shr 8
        if (-not $bits) { $bits = 'unknown' }
        Row 'Format' ((Name $Colours ($f -band 15)) + ", $bits bits a colour, " + (Name $Hdrs (($f -shr 4) -band 3)) +
            $(if ($f -band 0x40) { ', interlaced' }))
    }
    Row 'EDID' ('the computer has ' + $(if (-not ($v[0xE8] -band 1)) { 'not ' }) + 'read it since it was plugged in')
    Row 'Links' ((Many ($v[0xE7] -shr 8)) + ' trained, ' + (Many ($v[0xE7] -band 0xFF)) + ' lost since the monitor started')
}

if ($Decode) {
    $v = @{}
    foreach ($w in -split $Decode) { $c, $x = $w -split '='; $v[[Convert]::ToInt32($c, 16)] = [Convert]::ToInt32($x, 16) }
    Show $v
    return
}

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class SilmaDdc {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct Physical {
        public IntPtr Handle;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string Description;
    }
    delegate bool EnumProc(IntPtr monitor, IntPtr dc, IntPtr rect, IntPtr data);
    [DllImport("user32.dll")] static extern bool EnumDisplayMonitors(IntPtr dc, IntPtr clip, EnumProc proc, IntPtr data);
    [DllImport("dxva2.dll", SetLastError = true)] static extern bool GetNumberOfPhysicalMonitorsFromHMONITOR(IntPtr monitor, out uint count);
    [DllImport("dxva2.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool GetPhysicalMonitorsFromHMONITOR(IntPtr monitor, uint count, [Out] Physical[] list);
    [DllImport("dxva2.dll")] static extern bool DestroyPhysicalMonitor(IntPtr monitor);
    [DllImport("dxva2.dll", SetLastError = true)]
    static extern bool GetVCPFeatureAndVCPFeatureReply(IntPtr monitor, byte code, out uint type, out uint current, out uint maximum);
    public static List<Physical> All() {
        var handles = new List<IntPtr>();
        EnumDisplayMonitors(IntPtr.Zero, IntPtr.Zero, (m, dc, r, d) => { handles.Add(m); return true; }, IntPtr.Zero);
        var all = new List<Physical>();
        foreach (var h in handles) {
            uint n;
            if (!GetNumberOfPhysicalMonitorsFromHMONITOR(h, out n) || n == 0) continue;
            var list = new Physical[n];
            if (GetPhysicalMonitorsFromHMONITOR(h, n, list)) all.AddRange(list);
        }
        return all;
    }
    // the value, or -1: the monitor has no such code, or did not answer
    public static int Get(IntPtr monitor, byte code) {
        uint type, current, maximum;
        for (int i = 0; i < 4; i++) {
            if (GetVCPFeatureAndVCPFeatureReply(monitor, code, out type, out current, out maximum)) return (int)(current & 0xFFFF);
            System.Threading.Thread.Sleep(60);
        }
        return -1;
    }
    public static void Close(IntPtr monitor) { DestroyPhysicalMonitor(monitor); }
}
'@

$found = $false
foreach ($m in [SilmaDdc]::All()) {
    try {
        $version = [SilmaDdc]::Get($m.Handle, 0xE0)
        # another maker may use the same code: our answer is the version, and the picture code has one of three values
        if ($version -ne 1) { "$($m.Description): no Silma status codes (answer $version)"; continue }
        $v = @{ 0xE0 = $version; 0x60 = [SilmaDdc]::Get($m.Handle, 0x60) }
        foreach ($c in 0xE1..0xE8) { $v[$c] = [SilmaDdc]::Get($m.Handle, $c) }
        if ($v.Values -contains -1) { "$($m.Description): a code was not answered, try again"; continue }
        $found = $true
        "$($m.Description):"
        if ($Raw) { ($v.Keys | Sort-Object | ForEach-Object { '{0:X2}={1:X4}' -f $_, $v[$_] }) -join ' ' } else { Show $v }
    } finally { [SilmaDdc]::Close($m.Handle) }
}
if (-not $found) { 'No Silma monitor answered. A monitor behind a dock or an adapter may not pass these messages.'; exit 1 }
