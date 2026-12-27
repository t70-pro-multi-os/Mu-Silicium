# SPDX-License-Identifier: BSD-2-Clause-Patent
# Runs only on the exchange volume of the disposable Windows test card.
$ErrorActionPreference = 'Stop'
$drive = [IO.DriveInfo]::new($PSScriptRoot.Substring(0,3))
if ($drive.VolumeLabel -ne 'T70X' -or !(Test-Path "$env:SystemDrive\t70\agent.cmd")) {
    throw 'Expected the T70 Windows test agent and its exchange volume.'
}

# Keep this guest running across each edge. The base card is read-only.
foreach ($mode in '/setacvalueindex','/setdcvalueindex') {
    powercfg.exe $mode SCHEME_CURRENT SUB_BUTTONS LIDACTION 0
    if ($LASTEXITCODE) { throw "Cannot set the guest lid action ($mode)." }
}
powercfg.exe /setactive SCHEME_CURRENT
if ($LASTEXITCODE) { throw 'Cannot activate the guest power plan.' }

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class T70LidMonitor {
    [StructLayout(LayoutKind.Sequential)]
    struct Subscription { public IntPtr Function, Context; }
    delegate uint Callback(IntPtr context, uint kind, IntPtr data);
    [DllImport("powrprof.dll")]
    static extern uint PowerSettingRegisterNotification(ref Guid setting, uint flags,
        ref Subscription sub, out IntPtr handle);
    [DllImport("powrprof.dll")]
    static extern uint PowerSettingUnregisterNotification(IntPtr handle);

    static Guid lid = new Guid("BA3E0F4D-B817-4094-A2D1-D56379E6A0F3");
    static Callback callback = Record;
    static IntPtr handle;
    static object gate = new object();
    static string events = "";

    static uint Record(IntPtr context, uint kind, IntPtr data) {
        if (kind == 0x8013 && data != IntPtr.Zero &&
            Marshal.ReadInt32(data, 16) == 4 &&
            (Guid)Marshal.PtrToStructure(data, typeof(Guid)) == lid) {
            int level = Marshal.ReadInt32(data, 20);
            char c = level == 0 ? '0' : level == 1 ? '1' : '?';
            lock (gate) {
                if (events.Length < 6 && (events.Length == 0 || events[events.Length-1] != c))
                    events += c;
            }
        }
        return 0;
    }
    public static string Levels() { lock (gate) return events; }
    public static uint Start() {
        var sub = new Subscription { Function = Marshal.GetFunctionPointerForDelegate(callback) };
        return PowerSettingRegisterNotification(ref lid, 2, ref sub, out handle);
    }
    public static uint Stop() { return PowerSettingUnregisterNotification(handle); }
}
'@

$result = [T70LidMonitor]::Start()
if ($result) { throw "Register lid callback failed ($result)." }
$timer = [Diagnostics.Stopwatch]::StartNew()
$previous = ''
try {
    while ($timer.Elapsed.TotalSeconds -lt 240) {
        $levels = [T70LidMonitor]::Levels()
        if ($levels -ne $previous) {
            Set-Content -LiteralPath "$PSScriptRoot\out\lid.txt" -Value $levels -Encoding Ascii
            Write-VolumeCache -DriveLetter $PSScriptRoot[0] -ErrorAction SilentlyContinue
            if (-not ('10101'.StartsWith($levels))) { throw "Unexpected lid events $levels" }
            if ($levels -eq '10101') { return }
            $previous = $levels
        }
        Start-Sleep -Milliseconds 250
    }
    throw "Missing Windows lid notification after '$previous'."
} finally {
    if ([T70LidMonitor]::Stop()) { throw 'Cannot release lid callback.' }
}
