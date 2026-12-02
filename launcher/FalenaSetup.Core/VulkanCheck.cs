using System.IO;
using System.Runtime.InteropServices;
using System.Text;

namespace FalenaSetup;

/// <summary>
/// Asks the Vulkan driver whether a graphics card meets paraLLEl-GS's minimum requirements
/// (external/parallel-gs/gs/gs_renderer.cpp, GSRenderer::init): Vulkan 1.2 features
/// descriptorIndexing, timelineSemaphore, bufferDeviceAddress, storageBuffer8BitAccess,
/// storageBuffer16BitAccess, shaderInt16, scalarBlockLayout; arithmetic/shuffle/vote/ballot/basic
/// subgroup operations; subgroup size control reaching sizes 4..64 with full subgroups; 32 KiB of
/// compute shared memory. Without such a card the game uses its CPU rasteriser (much slower).
/// Structures are read from raw buffers at their Vulkan offsets (64-bit layout).
/// </summary>
public static class VulkanCheck
{
    public sealed record Gpu(string Name, string Api, bool Discrete, List<string> Missing)
    {
        public string Details = ""; // raw values read (logs, --check-gpu)
        public bool Ok => Missing.Count == 0;
    }

    public sealed record Result(bool LoaderFound, List<Gpu> Gpus)
    {
        public Gpu? Best => Gpus.Where(g => g.Ok).OrderByDescending(g => g.Discrete).FirstOrDefault();
    }

    // The Vulkan loader: vulkan-1.dll, libvulkan.so.1, ... (Platform.VulkanLibraries), found by the
    // resolver below; none there throws DllNotFoundException, as a missing vulkan-1.dll did.
    const string Loader = "vulkan";

    static VulkanCheck() => NativeLibrary.SetDllImportResolver(typeof(VulkanCheck).Assembly, (name, assembly, path) =>
    {
        if (name != Loader)
            return IntPtr.Zero;
        foreach (var file in Platform.Current.VulkanLibraries)
            if (NativeLibrary.TryLoad(file, assembly, path, out var handle))
                return handle;
        return IntPtr.Zero;
    });

    [DllImport(Loader)] static extern int vkCreateInstance(IntPtr createInfo, IntPtr allocator, out IntPtr instance);
    [DllImport(Loader)] static extern void vkDestroyInstance(IntPtr instance, IntPtr allocator);
    [DllImport(Loader)] static extern int vkEnumeratePhysicalDevices(IntPtr instance, ref uint count, IntPtr[]? devices);
    [DllImport(Loader)] static extern void vkGetPhysicalDeviceProperties(IntPtr device, IntPtr properties);
    [DllImport(Loader)] static extern void vkGetPhysicalDeviceFeatures2(IntPtr device, IntPtr features);
    [DllImport(Loader)] static extern void vkGetPhysicalDeviceProperties2(IntPtr device, IntPtr properties);

    const uint ApiVersion12 = (1u << 22) | (2u << 12);
    const uint ApiVersion13 = (1u << 22) | (3u << 12);
    // VkStructureType values.
    const int StApplicationInfo = 0, StInstanceCreateInfo = 1;
    const int StFeatures2 = 1000059000, StProperties2 = 1000059001;
    const int StVulkan11Features = 49, StVulkan11Properties = 50, StVulkan12Features = 51, StVulkan13Features = 53, StVulkan13Properties = 54;
    const int StSubgroupSizeControlFeaturesExt = 1000225002, StSubgroupSizeControlPropertiesExt = 1000225000;
    // VkPhysicalDeviceProperties: apiVersion 0, deviceType 16, deviceName 20 (256 chars), limits at
    // 296 (pipelineCacheUUID ends at 292, aligned to 8); maxComputeSharedMemorySize is limits +216.
    const int PropsSize = 1024, MaxSharedMemoryOffset = 296 + 216;

    public static Result Check()
    {
        IntPtr instance;
        try
        {
            instance = CreateInstance();
        }
        catch (DllNotFoundException)
        {
            return new(false, new());
        }
        if (instance == IntPtr.Zero)
            return new(true, new());
        try
        {
            uint count = 0;
            vkEnumeratePhysicalDevices(instance, ref count, null);
            var devices = new IntPtr[count];
            vkEnumeratePhysicalDevices(instance, ref count, devices);
            return new(true, devices.Take((int)count).Select(Inspect).ToList());
        }
        finally
        {
            vkDestroyInstance(instance, IntPtr.Zero);
        }
    }

    static IntPtr CreateInstance()
    {
        var name = Marshal.StringToHGlobalAnsi("Falena Reborn Setup");
        var app = Marshal.AllocHGlobal(48);
        var info = Marshal.AllocHGlobal(64);
        try
        {
            Zero(app, 48);
            Marshal.WriteInt32(app, 0, StApplicationInfo);
            Marshal.WriteIntPtr(app, 16, name);
            Marshal.WriteIntPtr(app, 32, name);
            Marshal.WriteInt32(app, 44, unchecked((int)ApiVersion13));
            Zero(info, 64);
            Marshal.WriteInt32(info, 0, StInstanceCreateInfo);
            Marshal.WriteIntPtr(info, 24, app);
            return vkCreateInstance(info, IntPtr.Zero, out var instance) == 0 ? instance : IntPtr.Zero;
        }
        finally
        {
            Marshal.FreeHGlobal(info);
            Marshal.FreeHGlobal(app);
            Marshal.FreeHGlobal(name);
        }
    }

    static Gpu Inspect(IntPtr device)
    {
        var props = Marshal.AllocHGlobal(PropsSize);
        var missing = new List<string>();
        try
        {
            Zero(props, PropsSize);
            vkGetPhysicalDeviceProperties(device, props);
            var api = (uint)Marshal.ReadInt32(props, 0);
            var type = Marshal.ReadInt32(props, 16); // 2: discrete GPU
            var name = Ansi(props + 20, 256);
            var apiText = $"Vulkan {api >> 22}.{(api >> 12) & 0x3FF}";
            if (api < ApiVersion12)
            {
                missing.Add("Vulkan 1.2");
                return new(name, apiText, type == 2, missing);
            }
            var v13 = api >= ApiVersion13;
            var details = new StringBuilder();
            CheckFeatures(device, v13, missing, details);
            CheckProperties(device, v13, missing, details);
            var shared = (uint)Marshal.ReadInt32(props, MaxSharedMemoryOffset);
            details.Append($" sharedMemory={shared}");
            if (shared < 32 * 1024)
                missing.Add("32 KiB shared memory");
            return new(name, apiText, type == 2, missing) { Details = details.ToString().Trim() };
        }
        finally
        {
            Marshal.FreeHGlobal(props);
        }
    }

    static void CheckFeatures(IntPtr device, bool v13, List<string> missing, StringBuilder details)
    {
        // VkPhysicalDeviceFeatures2 (features from offset 16) -> Vulkan11Features -> Vulkan12Features
        // -> Vulkan13Features (or the subgroup size control extension's features).
        var f2 = Struct(256, StFeatures2);
        var f11 = Struct(64, StVulkan11Features);
        var f12 = Struct(256, StVulkan12Features);
        var f13 = Struct(128, v13 ? StVulkan13Features : StSubgroupSizeControlFeaturesExt);
        try
        {
            Marshal.WriteIntPtr(f2, 8, f11);
            Marshal.WriteIntPtr(f11, 8, f12);
            Marshal.WriteIntPtr(f12, 8, f13);
            vkGetPhysicalDeviceFeatures2(device, f2);
            bool Bool(IntPtr s, int index) => Marshal.ReadInt32(s, 16 + 4 * index) != 0;
            details.Append($" int16={Bool(f2, 41)} int64={Bool(f2, 40)} float64={Bool(f2, 39)} vk12[8bit,descIdx,scalar,timeline,bda,vkMemModel]={Bool(f12, 2)},{Bool(f12, 9)},{Bool(f12, 31)},{Bool(f12, 37)},{Bool(f12, 38)},{Bool(f12, 41)} sizeControl={Bool(f13, v13 ? 7 : 0)},{Bool(f13, v13 ? 8 : 1)}");
            if (!Bool(f2, 41)) missing.Add("shaderInt16");
            if (!Bool(f11, 0)) missing.Add("storageBuffer16BitAccess");
            if (!Bool(f12, 2)) missing.Add("storageBuffer8BitAccess");
            if (!Bool(f12, 9)) missing.Add("descriptorIndexing");
            if (!Bool(f12, 31)) missing.Add("scalarBlockLayout");
            if (!Bool(f12, 37)) missing.Add("timelineSemaphore");
            if (!Bool(f12, 38)) missing.Add("bufferDeviceAddress");
            // Vulkan13Features: subgroupSizeControl 7, computeFullSubgroups 8; the extension's: 0, 1.
            if (!Bool(f13, v13 ? 7 : 0) || !Bool(f13, v13 ? 8 : 1)) missing.Add("subgroup size control");
        }
        finally
        {
            Marshal.FreeHGlobal(f2);
            Marshal.FreeHGlobal(f11);
            Marshal.FreeHGlobal(f12);
            Marshal.FreeHGlobal(f13);
        }
    }

    static void CheckProperties(IntPtr device, bool v13, List<string> missing, StringBuilder details)
    {
        // VkPhysicalDeviceProperties2 -> Vulkan11Properties (subgroupSupportedOperations at 72) ->
        // Vulkan13Properties or the extension's (minSubgroupSize 16, maxSubgroupSize 20).
        var p2 = Struct(16 + PropsSize, StProperties2);
        var p11 = Struct(128, StVulkan11Properties);
        var p13 = Struct(256, v13 ? StVulkan13Properties : StSubgroupSizeControlPropertiesExt);
        try
        {
            Marshal.WriteIntPtr(p2, 8, p11);
            Marshal.WriteIntPtr(p11, 8, p13);
            vkGetPhysicalDeviceProperties2(device, p2);
            const int required = 0x1 | 0x4 | 0x8 | 0x10 | 0x2; // basic, arithmetic, ballot, shuffle, vote
            if ((Marshal.ReadInt32(p11, 72) & required) != required)
                missing.Add("subgroup operations");
            var min = Marshal.ReadInt32(p13, 16);
            var max = Marshal.ReadInt32(p13, 20);
            details.Append($" subgroupSize={Marshal.ReadInt32(p11, 64)} subgroupOps=0x{Marshal.ReadInt32(p11, 72):X} subgroupRange={min}..{max}");
            if (min == 0 || min > 64 || max < 4)
                missing.Add("subgroup sizes 4 to 64");
        }
        finally
        {
            Marshal.FreeHGlobal(p2);
            Marshal.FreeHGlobal(p11);
            Marshal.FreeHGlobal(p13);
        }
    }

    static IntPtr Struct(int size, int sType)
    {
        var p = Marshal.AllocHGlobal(size);
        Zero(p, size);
        Marshal.WriteInt32(p, 0, sType);
        return p;
    }

    static void Zero(IntPtr p, int size)
    {
        for (var i = 0; i < size; i += 4)
            Marshal.WriteInt32(p, i, 0);
    }

    static string Ansi(IntPtr p, int max)
    {
        var bytes = new byte[max];
        Marshal.Copy(p, bytes, 0, max);
        var end = Array.IndexOf(bytes, (byte)0);
        return Encoding.UTF8.GetString(bytes, 0, end < 0 ? max : end);
    }

    static readonly System.Text.Json.JsonSerializerOptions Json = new() { IncludeFields = true };

    /// <summary>
    /// Check() in a child process ("--check-gpu", FALENA_SETUP_GPU_JSON): a graphics driver that
    /// crashes while it is asked (seen with NVIDIA's driver in Windows Sandbox, DEVLOG "Clean-PC
    /// install test") then takes only the child down, not the setup window. Null when the child
    /// gave no answer.
    /// </summary>
    public static async Task<Result?> CheckIsolated()
    {
        var file = Path.Combine(Path.GetTempPath(), $"falena-gpu-{Environment.ProcessId}.json");
        try
        {
            File.Delete(file);
            var info = new System.Diagnostics.ProcessStartInfo(Environment.ProcessPath!, "--check-gpu") { UseShellExecute = false };
            info.Environment["FALENA_SETUP_GPU_JSON"] = file;
            using var process = System.Diagnostics.Process.Start(info)!;
            var exited = process.WaitForExitAsync();
            if (await Task.WhenAny(exited, Task.Delay(30000)) != exited)
            {
                try { process.Kill(); } catch (InvalidOperationException) { }
            }
            if (!File.Exists(file))
                return null;
            return System.Text.Json.JsonSerializer.Deserialize<Result>(File.ReadAllText(file), Json);
        }
        catch (Exception)
        {
            return null;
        }
        finally
        {
            try { File.Delete(file); } catch (IOException) { }
        }
    }

    /// <summary>The child's side of CheckIsolated: the result as JSON.</summary>
    public static void WriteJson(Result result, string file) =>
        File.WriteAllText(file, System.Text.Json.JsonSerializer.Serialize(result, Json));

    public static string Describe(Result result)
    {
        if (!result.LoaderFound)
            return "No Vulkan driver found: the game will use its CPU renderer (much slower). Updating the graphics driver usually adds Vulkan.";
        if (result.Gpus.Count == 0)
            return "Vulkan found no graphics card: the game will use its CPU renderer (much slower).";
        if (result.Best is { } best)
            return $"Graphics card: {best.Name} · {best.Api} · GPU renderer available";
        var first = result.Gpus[0];
        return $"Graphics card: {first.Name} ({first.Api}) lacks {string.Join(", ", first.Missing)}: the game will use its CPU renderer (much slower).";
    }
}
