using System.Runtime.InteropServices;
using System.Text;

sealed record ClockEvent(int DeviceIndex, string DeviceName, string ReasonsHex, bool ThermalThrottling,
    bool PowerCapped);

sealed class NvidiaClockEvents : IDisposable
{
    private readonly nint library;
    private readonly Shutdown shutdown;
    private readonly DeviceCount getCount;
    private readonly DeviceHandle getDevice;
    private readonly DeviceName getName;
    private readonly ClockReasons getReasons;

    private NvidiaClockEvents(nint library)
    {
        this.library = library;
        shutdown = Export<Shutdown>("nvmlShutdown");
        getCount = Export<DeviceCount>("nvmlDeviceGetCount_v2");
        getDevice = Export<DeviceHandle>("nvmlDeviceGetHandleByIndex_v2");
        getName = Export<DeviceName>("nvmlDeviceGetName");
        getReasons = NativeLibrary.TryGetExport(library, "nvmlDeviceGetCurrentClocksEventReasons", out var entry)
            ? Marshal.GetDelegateForFunctionPointer<ClockReasons>(entry)
            : Export<ClockReasons>("nvmlDeviceGetCurrentClocksThrottleReasons");
        if (Export<Initialize>("nvmlInitWithFlags")(1) != 0) // NVML_INIT_FLAG_NO_GPUS
            throw new InvalidOperationException("NVML is unavailable");
    }

    public static NvidiaClockEvents? Open()
    {
        string[] paths =
        [
            Path.Combine(Environment.SystemDirectory, "nvml.dll"),
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles),
                "NVIDIA Corporation", "NVSMI", "nvml.dll")
        ];
        foreach (string path in paths)
        {
            if (!NativeLibrary.TryLoad(path, typeof(NvidiaClockEvents).Assembly,
                    DllImportSearchPath.UseDllDirectoryForDependencies | DllImportSearchPath.System32, out nint handle))
                continue;
            try
            {
                return new NvidiaClockEvents(handle);
            }
            catch (Exception error) when (error is EntryPointNotFoundException or InvalidOperationException)
            {
                NativeLibrary.Free(handle);
            }
        }
        return null;
    }

    public List<ClockEvent>? Read()
    {
        if (getCount(out uint count) != 0)
            return null;
        var readings = new List<ClockEvent>();
        for (uint index = 0; index < Math.Min(count, 32); ++index)
        {
            if (getDevice(index, out var device) != 0 || getReasons(device, out var reasons) != 0)
                continue;
            var name = new byte[96];
            if (getName(device, name, (uint)name.Length) != 0)
                continue;
            var length = Array.IndexOf(name, (byte)0);
            string deviceName = Encoding.UTF8.GetString(name, 0, length < 0 ? name.Length : length);
            const ulong thermalSlowdown = 0x20 | 0x40;
            const ulong powerLimit = 0x4 | 0x80;
            readings.Add(new ClockEvent((int)index, deviceName, $"0x{reasons:x}",
                (reasons & thermalSlowdown) != 0, (reasons & powerLimit) != 0));
        }
        return readings;
    }

    public void Dispose()
    {
        shutdown();
        NativeLibrary.Free(library);
    }

    private T Export<T>(string symbol) where T : Delegate =>
        Marshal.GetDelegateForFunctionPointer<T>(NativeLibrary.GetExport(library, symbol));

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int Initialize(uint flags);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int Shutdown();
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int DeviceCount(out uint count);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int DeviceHandle(uint index, out nint device);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int DeviceName(nint device, [Out] byte[] name, uint length);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int ClockReasons(nint device, out ulong reasons);
}
