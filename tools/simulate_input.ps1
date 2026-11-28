param(
    [int]$Seconds = 30,
    [int]$MouseStepPx = 3,
    [switch]$Keys
)

# Emuluje prawdziwy input (SendInput) do aktywnego okna. Sluzy do testow
# Raw Input bez obecnosci gracza. UWAGA: mysz musi byc nad oknem strumienia.

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class KobuzInput {
    [StructLayout(LayoutKind.Sequential)]
    public struct MOUSEINPUT {
        public int dx, dy;
        public uint mouseData, dwFlags, time;
        public IntPtr dwExtraInfo;
    }
    [StructLayout(LayoutKind.Sequential)]
    public struct KEYBDINPUT {
        public ushort wVk, wScan;
        public uint dwFlags, time;
        public IntPtr dwExtraInfo;
    }
    [StructLayout(LayoutKind.Explicit)]
    public struct INPUT {
        [FieldOffset(0)] public uint type;
        [FieldOffset(8)] public MOUSEINPUT mi;
        [FieldOffset(8)] public KEYBDINPUT ki;
    }
    [DllImport("user32.dll", SetLastError = true)]
    public static extern uint SendInput(uint nInputs, INPUT[] pInputs, int cbSize);
    public const uint INPUT_MOUSE = 0, INPUT_KEYBOARD = 1;
    public const uint MOUSEEVENTF_MOVE = 0x0001;
    public const uint KEYEVENTF_KEYUP = 0x0002;
    public const uint KEYEVENTF_SCANCODE = 0x0008;

    public static void Mouse(int dx, int dy) {
        var i = new INPUT[1];
        i[0].type = INPUT_MOUSE;
        i[0].mi.dx = dx; i[0].mi.dy = dy;
        i[0].mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, i, Marshal.SizeOf(typeof(INPUT)));
    }
    public static void Key(ushort vk, bool down) {
        var i = new INPUT[1];
        i[0].type = INPUT_KEYBOARD;
        i[0].ki.wVk = vk;
        i[0].ki.dwFlags = down ? 0u : KEYEVENTF_KEYUP;
        SendInput(1, i, Marshal.SizeOf(typeof(INPUT)));
    }
}
'@

Write-Host "emulacja inputu przez $Seconds s (ESC przerywa)"
$stopwatch = [System.Diagnostics.Stopwatch]::StartNew()
$keys = @(0x57, 0x41, 0x53, 0x44, 0x20)  # W A S D spacja
$i = 0
while ($stopwatch.Elapsed.TotalSeconds -lt $Seconds) {
    [KobuzInput]::Mouse($MouseStepPx, 0)
    Start-Sleep -Milliseconds 12
    [KobuzInput]::Mouse((-1 * $MouseStepPx), 0)
    Start-Sleep -Milliseconds 12
    if ($Keys -and ($i % 20 -eq 0)) {
        $vk = $keys[($i / 20) % $keys.Count]
        [KobuzInput]::Key($vk, $true)
        Start-Sleep -Milliseconds 40
        [KobuzInput]::Key($vk, $false)
    }
    ++$i
}
Write-Host "gotowe"
