// Minimal Windows Job Object wrapper: caps the memory of the start script and of everything it starts,
// and ends the game when the start script ends.
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class GdkJob
{
    [StructLayout(LayoutKind.Sequential)]
    private struct BasicLimitInformation
    {
        public long PerProcessUserTimeLimit;
        public long PerJobUserTimeLimit;
        public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize;
        public UIntPtr MaximumWorkingSetSize;
        public uint ActiveProcessLimit;
        public UIntPtr Affinity;
        public uint PriorityClass;
        public uint SchedulingClass;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct IoCounters
    {
        public ulong ReadOperationCount, WriteOperationCount, OtherOperationCount;
        public ulong ReadTransferCount, WriteTransferCount, OtherTransferCount;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct ExtendedLimitInformation
    {
        public BasicLimitInformation BasicLimitInformation;
        public IoCounters IoInfo;
        public UIntPtr ProcessMemoryLimit;
        public UIntPtr JobMemoryLimit;
        public UIntPtr PeakProcessMemoryUsed;
        public UIntPtr PeakJobMemoryUsed;
    }

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr CreateJobObjectW(IntPtr attributes, string name);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetInformationJobObject(IntPtr job, int informationClass, ref ExtendedLimitInformation information, int length);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool QueryInformationJobObject(IntPtr job, int informationClass, IntPtr information, uint length, out uint returnedLength);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool QueryInformationJobObject(IntPtr job, int informationClass, out ExtendedLimitInformation information, int length, IntPtr returnedLength);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr GetCurrentProcess();
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr OpenProcess(uint access, bool inheritHandle, int processId);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool IsProcessInJob(IntPtr process, IntPtr job, out bool result);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool CloseHandle(IntPtr handle);

    private static IntPtr _job = IntPtr.Zero;
    private const uint ProcessMemoryLimit = 0x0100;
    private const uint JobMemoryLimit = 0x0200;
    private const uint KillOnJobClose = 0x2000;
    private const int JobObjectExtendedLimitInformation = 9;
    private const int JobObjectBasicProcessIdList = 3;
    private const int ErrorMoreData = 234;

    public static void Enter(ulong perProcessBytes, ulong aggregateBytes)
    {
        if (_job != IntPtr.Zero) throw new InvalidOperationException("Job Object already created");
        _job = CreateJobObjectW(IntPtr.Zero, null);
        if (_job == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error());

        ExtendedLimitInformation info = new ExtendedLimitInformation();
        info.BasicLimitInformation.LimitFlags = ProcessMemoryLimit | JobMemoryLimit | KillOnJobClose;
        info.ProcessMemoryLimit = new UIntPtr(perProcessBytes);
        info.JobMemoryLimit = new UIntPtr(aggregateBytes);
        if (!SetInformationJobObject(_job, JobObjectExtendedLimitInformation, ref info, Marshal.SizeOf(typeof(ExtendedLimitInformation))))
            throw new Win32Exception(Marshal.GetLastWin32Error());
        if (!AssignProcessToJobObject(_job, GetCurrentProcess()))
            throw new Win32Exception(Marshal.GetLastWin32Error());
    }

    public static string Describe()
    {
        ExtendedLimitInformation info;
        if (!QueryInformationJobObject(_job, JobObjectExtendedLimitInformation, out info,
                                       Marshal.SizeOf(typeof(ExtendedLimitInformation)), IntPtr.Zero))
            throw new Win32Exception(Marshal.GetLastWin32Error());
        return String.Format("flags 0x{0:X4}, per-process {1:N2} GiB, job {2:N2} GiB, peak job {3:N2} GiB",
            info.BasicLimitInformation.LimitFlags,
            (ulong)info.ProcessMemoryLimit / 1073741824.0,
            (ulong)info.JobMemoryLimit / 1073741824.0,
            (ulong)info.PeakJobMemoryUsed / 1073741824.0);
    }

    public static ulong PeakProcessBytes()
    {
        ExtendedLimitInformation info;
        if (!QueryInformationJobObject(_job, JobObjectExtendedLimitInformation, out info,
                                       Marshal.SizeOf(typeof(ExtendedLimitInformation)), IntPtr.Zero))
            throw new Win32Exception(Marshal.GetLastWin32Error());
        return info.PeakProcessMemoryUsed.ToUInt64();
    }

    public static ulong PeakJobBytes()
    {
        ExtendedLimitInformation info;
        if (!QueryInformationJobObject(_job, JobObjectExtendedLimitInformation, out info,
                                       Marshal.SizeOf(typeof(ExtendedLimitInformation)), IntPtr.Zero))
            throw new Win32Exception(Marshal.GetLastWin32Error());
        return info.PeakJobMemoryUsed.ToUInt64();
    }

    public static bool InThisJob(int processId)
    {
        IntPtr process = OpenProcess(0x1000, false, processId); // PROCESS_QUERY_LIMITED_INFORMATION
        if (process == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error());
        try
        {
            bool result;
            if (!IsProcessInJob(process, _job, out result)) throw new Win32Exception(Marshal.GetLastWin32Error());
            return result;
        }
        finally { CloseHandle(process); }
    }

    public static int[] ProcessIds()
    {
        if (_job == IntPtr.Zero) throw new InvalidOperationException("Job Object is not active");
        const int headerBytes = 8, maxProcesses = 65536;
        int capacity = 64;
        while (capacity <= maxProcesses)
        {
            int bytes = checked(headerBytes + capacity * IntPtr.Size);
            IntPtr buffer = Marshal.AllocHGlobal(bytes);
            try
            {
                uint returned;
                bool ok = QueryInformationJobObject(_job, JobObjectBasicProcessIdList, buffer, (uint)bytes, out returned);
                int error = Marshal.GetLastWin32Error();
                uint assigned = unchecked((uint)Marshal.ReadInt32(buffer, 0));
                uint listed = unchecked((uint)Marshal.ReadInt32(buffer, 4));
                if (!ok && error != ErrorMoreData) throw new Win32Exception(error);
                if (listed > capacity) throw new InvalidOperationException("Invalid Job Object process list size");
                if (listed >= assigned)
                {
                    int[] ids = new int[listed];
                    for (int i = 0; i < ids.Length; ++i)
                        ids[i] = checked((int)Marshal.ReadIntPtr(buffer, headerBytes + i * IntPtr.Size).ToInt64());
                    return ids;
                }
                if (assigned > maxProcesses) throw new InvalidOperationException("Job Object process list exceeds safety bound");
                capacity = Math.Max(capacity * 2, checked((int)assigned));
            }
            finally { Marshal.FreeHGlobal(buffer); }
        }
        throw new InvalidOperationException("Could not size Job Object process list");
    }
}
