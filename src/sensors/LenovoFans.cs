using System.Management;

// Lenovo laptop fan speeds, read through the firmware's WMI interface (namespace root\WMI).
// Read-only: only Get methods are called, never a Set method. The firmware answers
// administrators only, so a normal-user run reports "access_denied".
//
// One read runs at a time on the thread pool, so a slow or stuck WMI provider never delays
// the helper's reply. Results older than StaleMs are dropped rather than shown as current.
sealed class LenovoFans
{
    const int PollMs = 5_000;
    const int FirstRetryMs = 60_000;
    const int MaxRetryMs = 300_000;
    const int StaleMs = 15_000;
    const int MaxRpm = 10_000;
    const int MaxFans = 2;
    // Capability IDs for "current fan speed" on newer models, in fan order (CPU fan, then GPU fan).
    static readonly uint[] FeatureIds = [0x04030001, 0x04030002];
    static readonly TimeSpan CallTimeout = TimeSpan.FromSeconds(2);

    Task<FanRead>? pending;
    FanRead? last;
    long nextStart;
    int retryMs = FirstRetryMs;
    // Null until tried. Some models list the GameZone fan methods but reject the call.
    bool? gameZoneWorks;

    sealed record FanRead(long TakenAt, List<SensorReading> Rows, string State);

    // Called once per helper poll. Never blocks: it collects a finished read, starts the next
    // one when due, and returns the latest fresh rows plus the source state (null before the
    // first read finishes).
    public (List<SensorReading> Rows, string? State) Latest(long now)
    {
        if (pending is { IsCompleted: true })
        {
            last = pending.Result;  // ReadFans catches its own failures, so Result never throws.
            pending = null;
            if (last.State == "ready")
            {
                retryMs = FirstRetryMs;
                nextStart = now + PollMs;
            }
            else
            {
                nextStart = now + retryMs;
                retryMs = Math.Min(retryMs * 2, MaxRetryMs);
            }
        }
        if (pending is null && now >= nextStart)
            pending = Task.Run(ReadFans);
        if (last is null)
            return ([], null);
        return (now - last.TakenAt <= StaleMs ? last.Rows : [], last.State);
    }

    FanRead ReadFans()
    {
        var rows = new List<SensorReading>();
        bool denied = false;
        try
        {
            if (gameZoneWorks != false)
            {
                gameZoneWorks = ReadGameZone(rows);
                if (gameZoneWorks == false)
                    rows.Clear();
            }
            if (gameZoneWorks == false)
                ReadFeatureValues(rows);
        }
        catch (Exception error) when (IsDenied(error))
        {
            denied = true;
            rows.Clear();
        }
        catch (Exception error) when (IsReadFailure(error))
        {
            rows.Clear();
        }
        string state = rows.Count > 0 ? "ready" : denied ? "access_denied" : "unavailable";
        return new FanRead(Environment.TickCount64, rows, state);
    }

    // GetFanCount, then GetFan1Speed / GetFan2Speed. False when the methods are missing or the
    // firmware rejects them; access denied is passed up instead, because the fallback would be
    // denied too.
    static bool ReadGameZone(List<SensorReading> rows)
    {
        using var device = FirstInstance("LENOVO_GAMEZONE_DATA");
        if (device is null)
            return false;
        try
        {
            int? count = InvokeData(device, "GetFanCount");
            if (count is not (>= 1 and <= MaxFans))
                return false;
            for (int fan = 1; fan <= count; fan++)
                AddFan(rows, fan, InvokeData(device, $"GetFan{fan}Speed"));
            return rows.Count > 0;
        }
        catch (Exception error) when (!IsDenied(error) && IsReadFailure(error))
        {
            return false;
        }
    }

    static void ReadFeatureValues(List<SensorReading> rows)
    {
        using var device = FirstInstance("LENOVO_OTHER_METHOD");
        if (device is null)
            return;
        for (int i = 0; i < FeatureIds.Length; i++)
        {
            using var input = device.GetMethodParameters("GetFeatureValue");
            input["IDs"] = FeatureIds[i];
            using var output = device.InvokeMethod("GetFeatureValue", input, new InvokeMethodOptions { Timeout = CallTimeout });
            AddFan(rows, i + 1, output?["value"] is object value ? Convert.ToInt32(value) : null);
        }
    }

    // A value outside 0..MaxRpm is not a believable fan speed, so it is left out (no row).
    // 0 is kept: a stopped fan is a real reading.
    static void AddFan(List<SensorReading> rows, int fan, int? rpm)
    {
        if (rpm is >= 0 and <= MaxRpm)
            rows.Add(new SensorReading($"/lenovo/fan/{fan}", "/lenovo", "Motherboard", "Lenovo", $"Fan {fan}", "rpm", rpm.Value));
    }

    static ManagementObject? FirstInstance(string className)
    {
        var options = new System.Management.EnumerationOptions { ReturnImmediately = true, Timeout = CallTimeout };
        using var query = new ManagementObjectSearcher(new ManagementScope(@"root\WMI"),
            new ObjectQuery($"SELECT * FROM {className}"), options);
        using var results = query.Get();
        foreach (ManagementObject device in results)
            return device;
        return null;
    }

    static int? InvokeData(ManagementObject device, string method)
    {
        using var result = device.InvokeMethod(method, null, new InvokeMethodOptions { Timeout = CallTimeout });
        return result?.Properties["Data"]?.Value is object value ? Convert.ToInt32(value) : null;
    }

    static bool IsDenied(Exception error) => error is UnauthorizedAccessException
        || (error is ManagementException management && management.ErrorCode == ManagementStatus.AccessDenied);

    static bool IsReadFailure(Exception error) => error is ManagementException or UnauthorizedAccessException
        or System.Runtime.InteropServices.COMException or InvalidOperationException or ArgumentException
        or NotSupportedException or FormatException or OverflowException or InvalidCastException;
}
