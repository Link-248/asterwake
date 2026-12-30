// The exported entry of libdmsh_xlate.so (build.sh, NativeLib=Shared): the app's job service calls dmsh_xlate_main(argc, argv, log) or the zero-disk in-memory
// C ABI (dmsh_xlate_mem / dmsh_xlate_batch_mem / dmsh_xlate_free) in its own process instead of starting the executable (an app may not run files from its data folder;
// android/ONDEVICE.md). Several threads may call any entry at once.
using System;
using System.Buffers.Binary;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;

static unsafe class DmshXlateEntry
{
    sealed class PerThread : TextWriter   // Console.Out and Console.Error for every thread: write to the calling thread's log
    {
        [ThreadStatic] public static TextWriter Cur;
        public override Encoding Encoding => Encoding.UTF8;
        public override void Write(char c) => Cur?.Write(c);
        public override void Write(string s) => Cur?.Write(s);
        public override void WriteLine(string s) => Cur?.WriteLine(s);
    }

    static readonly Func<string[], int> Main = (Func<string[], int>)typeof(SwshXlate).GetMethod("Main", BindingFlags.Static | BindingFlags.NonPublic).CreateDelegate(typeof(Func<string[], int>));
    static readonly object Once = new();
    static bool _set;

    [UnmanagedCallersOnly(EntryPoint = "dmsh_xlate_main")]
    static int Run(int argc, byte** argv, byte* log)
    {
        lock (Once) { if (!_set) { Console.SetOut(new PerThread()); Console.SetError(new PerThread()); _set = true; } }
        var args = new string[argc];
        for (int i = 0; i < argc; i++) args[i] = Marshal.PtrToStringUTF8((IntPtr)argv[i]);
        try
        {
            PerThread.Cur = log != null ? new StreamWriter(Marshal.PtrToStringUTF8((IntPtr)log), false) : null;
            if (args.Length == 1 && args[0] == "--tree-sha")   // the source tree this library was built from (xlate_tree.py, embedded by build.sh as "tree")
            {
                using var t = typeof(DmshXlateEntry).Assembly.GetManifestResourceStream("tree");
                PerThread.Cur?.WriteLine(t == null ? "none" : new StreamReader(t).ReadToEnd().Trim());
                return t == null ? 1 : 0;
            }
            return Main(args);
        }
        catch (Exception e) { PerThread.Cur?.WriteLine("[RED] dmsh_xlate: " + e); return 70; }
        finally { PerThread.Cur?.Dispose(); PerThread.Cur = null; }
    }

    static byte* CopyNative(ReadOnlySpan<byte> src, out int len)
    {
        len = src.Length;
        if (len == 0) return null;
        byte* dst = (byte*)NativeMemory.Alloc((nuint)len);
        src.CopyTo(new Span<byte>(dst, len));
        return dst;
    }

    static void WriteU32(Stream s, uint v)
    {
        Span<byte> b = stackalloc byte[4];
        BinaryPrimitives.WriteUInt32LittleEndian(b, v);
        s.Write(b);
    }

    static void WriteChunk(Stream s, byte[] data)
    {
        if (data == null || data.Length == 0) { WriteU32(s, 0); return; }
        WriteU32(s, (uint)data.Length);
        s.Write(data, 0, data.Length);
    }

    [UnmanagedCallersOnly(EntryPoint = "dmsh_xlate_free")]
    static void FreeBuf(void* ptr)
    {
        if (ptr != null) NativeMemory.Free(ptr);
    }

    // Translate one shader completely in RAM (zero temp files on Android FUSE).
    // Caller frees every non-null output buffer via dmsh_xlate_free.
    // Returns 0 on success, 1 on translation failure (outErr populated), 70 on unexpected error.
    [UnmanagedCallersOnly(EntryPoint = "dmsh_xlate_mem")]
    static int TranslateMem(
        byte* jobJson, int jobJsonLen,
        byte* codePtr, int codeLen,
        byte** outSpv, int* outSpvLen,
        byte** outReaderSpv, int* outReaderSpvLen,
        byte** outResJson, int* outResJsonLen,
        byte** outErr, int* outErrLen)
    {
        if (outSpv != null) *outSpv = null;
        if (outSpvLen != null) *outSpvLen = 0;
        if (outReaderSpv != null) *outReaderSpv = null;
        if (outReaderSpvLen != null) *outReaderSpvLen = 0;
        if (outResJson != null) *outResJson = null;
        if (outResJsonLen != null) *outResJsonLen = 0;
        if (outErr != null) *outErr = null;
        if (outErrLen != null) *outErrLen = 0;
        try
        {
            if (jobJson == null || jobJsonLen <= 0 || codePtr == null || codeLen <= 0) return 70;
            var job = JsonNode.Parse(new ReadOnlySpan<byte>(jobJson, jobJsonLen))?.AsObject();
            if (job == null) return 70;
            var code = new byte[codeLen];
            new ReadOnlySpan<byte>(codePtr, codeLen).CopyTo(code);
            if (SwshXlate.TranslateOne(code, job, out byte[] spirv, out byte[] readerSpirv, out string resJson, out string error))
            {
                if (outSpv != null && outSpvLen != null && spirv != null) *outSpv = CopyNative(spirv, out *outSpvLen);
                if (outReaderSpv != null && outReaderSpvLen != null && readerSpirv != null) *outReaderSpv = CopyNative(readerSpirv, out *outReaderSpvLen);
                if (outResJson != null && outResJsonLen != null && resJson != null) *outResJson = CopyNative(Encoding.UTF8.GetBytes(resJson), out *outResJsonLen);
                return 0;
            }
            if (outErr != null && outErrLen != null && error != null) *outErr = CopyNative(Encoding.UTF8.GetBytes(error), out *outErrLen);
            return 1;
        }
        catch (Exception e)
        {
            if (outErr != null && outErrLen != null) *outErr = CopyNative(Encoding.UTF8.GetBytes("[RED] dmsh_xlate_mem: " + e.Message), out *outErrLen);
            return 70;
        }
    }

    // Translate an entire batch of shaders in one zero-disk C ABI call.
    // Request binary layout (little-endian u32):
    //   u32 count; repeated count times: { u32 jobJsonLen; byte[jobJsonLen]; u32 codeLen; byte[codeLen]; }
    // Response binary layout (single native buffer freed via dmsh_xlate_free):
    //   u32 count; repeated count times: { u32 status (0=ok,1=err); u32 spvLen; byte[spvLen]; u32 readerLen; byte[readerLen]; u32 resLen; byte[resLen]; u32 errLen; byte[errLen]; }
    // Returns number of failed items (0 = all ok), or -1 on malformed request / fatal error.
    [UnmanagedCallersOnly(EntryPoint = "dmsh_xlate_batch_mem")]
    static int TranslateBatchMem(byte* reqBuf, int reqLen, byte** outBuf, int* outLen)
    {
        if (outBuf != null) *outBuf = null;
        if (outLen != null) *outLen = 0;
        if (reqBuf == null || reqLen < 4 || outBuf == null || outLen == null) return -1;
        try
        {
            var req = new ReadOnlySpan<byte>(reqBuf, reqLen);
            int pos = 0;
            uint count = BinaryPrimitives.ReadUInt32LittleEndian(req.Slice(pos, 4));
            pos += 4;
            using var ms = new MemoryStream(Math.Max(4096, reqLen * 2));
            WriteU32(ms, count);
            int bad = 0;
            for (uint i = 0; i < count; i++)
            {
                if (pos + 4 > reqLen) return -1;
                int jobLen = (int)BinaryPrimitives.ReadUInt32LittleEndian(req.Slice(pos, 4));
                pos += 4;
                if (jobLen < 0 || pos + jobLen + 4 > reqLen) return -1;
                var jobSpan = req.Slice(pos, jobLen);
                pos += jobLen;
                int codeLen = (int)BinaryPrimitives.ReadUInt32LittleEndian(req.Slice(pos, 4));
                pos += 4;
                if (codeLen < 0 || pos + codeLen > reqLen) return -1;
                var code = req.Slice(pos, codeLen).ToArray();
                pos += codeLen;

                var job = JsonNode.Parse(jobSpan)?.AsObject();
                string error = null;
                if (job != null && SwshXlate.TranslateOne(code, job, out byte[] spirv, out byte[] readerSpirv, out string resJson, out error))
                {
                    WriteU32(ms, 0);
                    WriteChunk(ms, spirv);
                    WriteChunk(ms, readerSpirv);
                    WriteChunk(ms, resJson != null ? Encoding.UTF8.GetBytes(resJson) : null);
                    WriteU32(ms, 0);
                }
                else
                {
                    bad++;
                    WriteU32(ms, 1);
                    WriteU32(ms, 0);
                    WriteU32(ms, 0);
                    WriteU32(ms, 0);
                    WriteChunk(ms, Encoding.UTF8.GetBytes(error ?? "[RED] dmsh_xlate_batch_mem: malformed job json"));
                }
            }
            if (ms.TryGetBuffer(out ArraySegment<byte> seg))
            {
                *outBuf = CopyNative(seg.AsSpan(), out *outLen);
            }
            else
            {
                *outBuf = CopyNative(ms.ToArray(), out *outLen);
            }
            return bad;
        }
        catch
        {
            return -1;
        }
    }
}
