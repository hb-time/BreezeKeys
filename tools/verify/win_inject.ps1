<#
.SYNOPSIS
    Test helper: injects keyboard / mouse input on this Windows desktop with
    SendInput, so the `wifihid-sender capture --allow-injected` pipeline can be
    exercised without a human at the keyboard.

.DESCRIPTION
    Marked events arrive at the low-level keyboard hook / Raw Input exactly
    like real hardware (the keyboard hook sees LLKHF_INJECTED, which capture
    only accepts with --allow-injected). x64 Windows layout (INPUT = 40 bytes).

.EXAMPLE
    # type the US scan codes for "nihao"
    .\win_inject.ps1 -Scan "31,17,23,1E,18"
    # hold 'a' (scan 1E), later release it
    .\win_inject.ps1 -KeyDown 1E
    .\win_inject.ps1 -KeyUp 1E
    # tight burst: 40 moves of (50,-30) with no delay (coalescer test)
    .\win_inject.ps1 -Burst "50,-30" -BurstCount 40
    # left click / wheel / back button
    .\win_inject.ps1 -ButtonDown left; Start-Sleep -Milliseconds 40; .\win_inject.ps1 -ButtonUp left
    .\win_inject.ps1 -Wheel 1
    .\win_inject.ps1 -ButtonDown back; .\win_inject.ps1 -ButtonUp back
#>
[CmdletBinding()]
param(
    [string]$Scan = "",
    [string]$KeyDown = "",
    [string]$KeyUp = "",
    [string]$MouseMove = "",
    [int]$Repeat = 1,
    [int]$IntervalMs = 0,
    # Tight burst of relative moves with no sleep between them ("dx,dy")
    [string]$Burst = "",
    [int]$BurstCount = 0,
    [ValidateSet("", "left", "right", "middle", "back", "forward")]
    [string]$ButtonDown = "",
    [ValidateSet("", "left", "right", "middle", "back", "forward")]
    [string]$ButtonUp = "",
    [int]$Wheel = 0,
    [int]$WheelH = 0
)

$ErrorActionPreference = "Stop"

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Threading;

public static class WifiHidInject
{
    [StructLayout(LayoutKind.Explicit, Size = 40)]
    private struct INPUT_KEY
    {
        [FieldOffset(0)] public uint type;
        [FieldOffset(8)] public ushort wVk;
        [FieldOffset(10)] public ushort wScan;
        [FieldOffset(12)] public uint dwFlags;
        [FieldOffset(16)] public uint time;
        [FieldOffset(24)] public IntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Explicit, Size = 40)]
    private struct INPUT_MOUSE
    {
        [FieldOffset(0)] public uint type;
        [FieldOffset(8)] public int dx;
        [FieldOffset(12)] public int dy;
        [FieldOffset(16)] public uint mouseData;
        [FieldOffset(20)] public uint dwFlags;
        [FieldOffset(24)] public uint time;
        [FieldOffset(32)] public IntPtr dwExtraInfo;
    }

    [DllImport("user32.dll", SetLastError = true)]
    private static extern uint SendInput(uint nInputs, ref INPUT_KEY pInputs, int cbSize);
    [DllImport("user32.dll", SetLastError = true)]
    private static extern uint SendInput(uint nInputs, ref INPUT_MOUSE pInputs, int cbSize);

    private const uint INPUT_MOUSE_TYPE = 0;
    private const uint INPUT_KEYBOARD_TYPE = 1;
    private const uint KEYEVENTF_KEYUP = 0x0002;
    private const uint KEYEVENTF_SCANCODE = 0x0008;
    private const uint MOUSEEVENTF_MOVE = 0x0001;
    private const uint MOUSEEVENTF_LEFTDOWN = 0x0002;
    private const uint MOUSEEVENTF_LEFTUP = 0x0004;
    private const uint MOUSEEVENTF_RIGHTDOWN = 0x0008;
    private const uint MOUSEEVENTF_RIGHTUP = 0x0010;
    private const uint MOUSEEVENTF_MIDDLEDOWN = 0x0020;
    private const uint MOUSEEVENTF_MIDDLEUP = 0x0040;
    private const uint MOUSEEVENTF_XDOWN = 0x0080;
    private const uint MOUSEEVENTF_XUP = 0x0100;
    private const uint MOUSEEVENTF_WHEEL = 0x0800;
    private const uint MOUSEEVENTF_HWHEEL = 0x1000;
    private const uint XBUTTON1 = 0x0001;
    private const uint XBUTTON2 = 0x0002;

    private static void Key(ushort scan, bool up)
    {
        INPUT_KEY input = new INPUT_KEY();
        input.type = INPUT_KEYBOARD_TYPE;
        input.wScan = scan;
        input.dwFlags = KEYEVENTF_SCANCODE | (up ? KEYEVENTF_KEYUP : 0);
        if (SendInput(1, ref input, Marshal.SizeOf(typeof(INPUT_KEY))) != 1)
            throw new Exception("SendInput(key) failed: " + Marshal.GetLastWin32Error());
    }

    public static void KeyDown(ushort scan) { Key(scan, false); }
    public static void KeyUp(ushort scan) { Key(scan, true); }

    public static void Tap(ushort scan)
    {
        Key(scan, false);
        Thread.Sleep(25);
        Key(scan, true);
        Thread.Sleep(25);
    }

    private static void Mouse(int dx, int dy, uint flags, uint data)
    {
        INPUT_MOUSE input = new INPUT_MOUSE();
        input.type = INPUT_MOUSE_TYPE;
        input.dx = dx;
        input.dy = dy;
        input.mouseData = data;
        input.dwFlags = flags;
        if (SendInput(1, ref input, Marshal.SizeOf(typeof(INPUT_MOUSE))) != 1)
            throw new Exception("SendInput(mouse) failed: " + Marshal.GetLastWin32Error());
    }

    public static void Move(int dx, int dy) { Mouse(dx, dy, MOUSEEVENTF_MOVE, 0); }

    public static void Burst(int dx, int dy, int count)
    {
        for (int i = 0; i < count; i++) { Mouse(dx, dy, MOUSEEVENTF_MOVE, 0); }
    }

    private static void ButtonFlags(string name, bool down, out uint flags, out uint data)
    {
        data = 0;
        switch (name)
        {
            case "left": flags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; break;
            case "right": flags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP; break;
            case "middle": flags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP; break;
            case "back": flags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP; data = XBUTTON1; break;
            case "forward": flags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP; data = XBUTTON2; break;
            default: throw new ArgumentException("unknown button " + name);
        }
    }

    public static void Button(string name, bool down)
    {
        uint flags, data;
        ButtonFlags(name, down, out flags, out data);
        Mouse(0, 0, flags, data);
    }

    public static void Wheel(int clicks) { Mouse(0, 0, MOUSEEVENTF_WHEEL, unchecked((uint)(clicks * 120))); }
    public static void WheelH(int clicks) { Mouse(0, 0, MOUSEEVENTF_HWHEEL, unchecked((uint)(clicks * 120))); }
}
"@

if ($Scan) {
    foreach ($part in $Scan.Split(",")) {
        $code = [Convert]::ToUInt16($part.Trim(), 16)
        [WifiHidInject]::Tap($code)
    }
}
if ($KeyDown) { [WifiHidInject]::KeyDown([Convert]::ToUInt16($KeyDown.Trim(), 16)) }
if ($KeyUp) { [WifiHidInject]::KeyUp([Convert]::ToUInt16($KeyUp.Trim(), 16)) }
if ($MouseMove) {
    $xy = $MouseMove.Split(",")
    $dx = [int]$xy[0]; $dy = [int]$xy[1]
    for ($i = 0; $i -lt [Math]::Max(1, $Repeat); $i++) {
        [WifiHidInject]::Move($dx, $dy)
        if ($IntervalMs -gt 0) { Start-Sleep -Milliseconds $IntervalMs }
    }
}
if ($Burst) {
    $xy = $Burst.Split(",")
    [WifiHidInject]::Burst([int]$xy[0], [int]$xy[1], [Math]::Max(1, $BurstCount))
}
if ($ButtonDown) { [WifiHidInject]::Button($ButtonDown, $true) }
if ($ButtonUp) { [WifiHidInject]::Button($ButtonUp, $false) }
if ($Wheel -ne 0) { [WifiHidInject]::Wheel($Wheel) }
if ($WheelH -ne 0) { [WifiHidInject]::WheelH($WheelH) }
