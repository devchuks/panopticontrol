using System.Management;
using System.Security.Principal;
using Microsoft.Win32;
using System.Security;
using System.Text.Json;
using LibreHardwareMonitor.Hardware;

const int MaxReadings = 128;
var jsonOptions = new JsonSerializerOptions { PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower };

var computer = new Computer { IsCpuEnabled = true, IsGpuEnabled = true };
bool libraryAvailable;
try
{
    computer.Open();
    libraryAvailable = true;
}
catch (Exception error) when (IsReadFailure(error))
{
    libraryAvailable = false;
}

// Ryzen temperatures, clocks and power sit behind PCI config space, which only a kernel driver
// can read. The library uses the PawnIO driver for that, and PawnIO answers administrators only.
string cpuDriver = !PawnIoInstalled() ? "not_installed" : IsElevated() ? "ready" : "needs_admin";
using var nvidia = NvidiaClockEvents.Open();
long nextLenovo = 0;
var fans = new LenovoFans();
string? powerMode = null;
try
{
    // The parent sends one byte per poll. EOF is the normal shutdown signal.
    using var input = Console.OpenStandardInput();
    while (input.ReadByte() == 's')
    {
        // Fans first, so the 128-row cap never squeezes them out.
        var (fanRows, fanState) = fans.Latest(Environment.TickCount64);
        var readings = new List<SensorReading>(fanRows);
        if (libraryAvailable)
        {
            foreach (var device in computer.Hardware)
            {
                try
                {
                    ReadDevice(device, device, readings, 0);
                }
                catch (Exception error) when (IsReadFailure(error))
                {
                    // Continue with the other devices. A failed device has no fresh readings.
                }
            }
        }

        long now = Environment.TickCount64;
        if (now >= nextLenovo)
        {
            powerMode = ReadLenovoPowerMode();
            nextLenovo = now + 60_000;
        }
        var snapshot = new SensorSnapshot(DateTimeOffset.UtcNow.ToUnixTimeSeconds(),
            libraryAvailable, cpuDriver, readings, nvidia?.Read(), powerMode, fanState);
        Console.WriteLine(JsonSerializer.Serialize(snapshot, jsonOptions));
    }
}
finally
{
    if (libraryAvailable)
        computer.Close();
}

static void ReadDevice(IHardware device, IHardware root, List<SensorReading> readings, int depth)
{
    device.Update();
    foreach (var sensor in device.Sensors)
    {
        if (readings.Count >= MaxReadings)
            return;

        string? unit = sensor.SensorType switch
        {
            SensorType.Temperature => "celsius",
            SensorType.Clock => "mhz",
            SensorType.Fan => "rpm",
            SensorType.Load => "percent",
            SensorType.SmallData when root.HardwareType is HardwareType.GpuNvidia or HardwareType.GpuAmd => "mib",
            SensorType.Power => "watts",
            _ => null
        };
        // Without its ring-0 driver the library reports some temperatures it cannot read as 0.
        // A part that is running is never at or below 0 °C, so leave those out (unavailable).
        bool unread = sensor.SensorType == SensorType.Temperature && sensor.Value is <= 0;
        if (unit is not null && !unread && sensor.Value is float value && float.IsFinite(value))
        {
            readings.Add(new SensorReading(sensor.Identifier.ToString(), root.Identifier.ToString(),
                root.HardwareType.ToString(), root.Name, sensor.Name, unit, value));
        }
    }
    if (depth < 2)
    {
        foreach (var child in device.SubHardware)
            ReadDevice(child, root, readings, depth + 1);
    }
}

static bool PawnIoInstalled()
{
    try
    {
        // The same check the library makes: PawnIO's setup registers an uninstall entry.
        using var root = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry64);
        using var key = root.OpenSubKey(@"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\PawnIO");
        return key?.GetValue("DisplayVersion") is string version && version.Length > 0;
    }
    catch (Exception error) when (IsReadFailure(error))
    {
        return false;
    }
}

static bool IsElevated()
{
    using var identity = WindowsIdentity.GetCurrent();
    return new WindowsPrincipal(identity).IsInRole(WindowsBuiltInRole.Administrator);
}

static string? ReadLenovoPowerMode()
{
    try
    {
        var options = new System.Management.EnumerationOptions { ReturnImmediately = true, Timeout = TimeSpan.FromSeconds(2) };
        using var query = new ManagementObjectSearcher(
            new ManagementScope(@"root\WMI"), new ObjectQuery("SELECT * FROM LENOVO_GAMEZONE_DATA"), options);
        using var results = query.Get();
        foreach (ManagementObject device in results)
        {
            using (device)
            {
                if (InvokeLenovo(device, "IsSupportSmartFan") is not > 0)
                    continue;
                return InvokeLenovo(device, "GetSmartFanMode") switch
                {
                    1 => "quiet", 2 => "balanced", 3 => "performance", 255 => "custom", _ => null
                };
            }
        }
    }
    catch (Exception error) when (IsReadFailure(error))
    {
        // An unsupported, denied, or unavailable provider produces a missing value.
    }
    return null;
}

static int? InvokeLenovo(ManagementObject device, string method)
{
    var options = new InvokeMethodOptions { Timeout = TimeSpan.FromSeconds(2) };
    using var result = device.InvokeMethod(method, null, options);
    return result?.Properties["Data"]?.Value is object value ? Convert.ToInt32(value) : null;
}

static bool IsReadFailure(Exception error) => error is ManagementException or UnauthorizedAccessException
    or IOException or SecurityException or System.Runtime.InteropServices.COMException
    or InvalidOperationException or ArgumentException or NotSupportedException
    or TypeInitializationException or DllNotFoundException or EntryPointNotFoundException;

sealed record SensorReading(string Id, string DeviceId, string DeviceKind, string DeviceName,
    string Name, string Unit, float Value);

sealed record SensorSnapshot(long SampledAt, bool LibraryAvailable, string CpuDriver, List<SensorReading> Readings,
    List<ClockEvent>? NvidiaClockEvents, string? LenovoPowerMode, string? FanState);
