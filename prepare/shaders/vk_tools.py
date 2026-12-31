"""Call the translator and SPIRV-Tools as libraries or programs."""
import ctypes, json, os, subprocess, tempfile, threading
import dmsh_chain, tool_lock


def is_lib(path): return path.endswith(('.so', '.dylib'))


class Done:   # what translate() returns, as subprocess.run's result: the exit code and the translator's output ([RED] <key>: ... lines name the shaders that failed)
    def __init__(self, returncode, stdout, stderr): self.returncode, self.stdout, self.stderr = returncode, stdout, stderr


class XlateLib:
    """The translator as a shared library (dmsh_xlate_android: libdmsh_xlate.so on the phone, libdmsh_xlate.dylib on the Mac): dmsh_xlate_main(argc, argv, log) runs the program's Main
    with the program's arguments in this process, its output (standard output and error) in the file log. ctypes drops the GIL for the call, so the worker threads translate in parallel"""
    def __init__(self, path):
        self.fn = ctypes.CDLL(path).dmsh_xlate_main
        self.fn.argtypes, self.fn.restype = [ctypes.c_int, ctypes.POINTER(ctypes.c_char_p), ctypes.c_char_p], ctypes.c_int

    def __call__(self, args, log):
        argv = (ctypes.c_char_p * len(args))(*[a.encode() for a in args])
        rc = self.fn(len(args), argv, log.encode())
        text = ''
        try:
            with open(log, errors='replace') as f: text = f.read()
            os.unlink(log)
        except OSError: pass   # a failed unlink must leave the diagnostics intact. The batch removes its directory.
        return Done(rc, text, text)


class SpirvValLib:
    """SPIRV-Tools' validator as a shared library (libSPIRV-Tools-shared): spvValidateWithOptions with spirv-val's default options in the Vulkan 1.3 environment, the check
    spirv-val --target-env vulkan1.3 makes. A context and an options object per thread; ctypes drops the GIL for the call"""
    class Binary(ctypes.Structure): _fields_ = [('code', ctypes.POINTER(ctypes.c_uint32)), ('wordCount', ctypes.c_size_t)]

    class Diagnostic(ctypes.Structure): _fields_ = [('line', ctypes.c_size_t), ('column', ctypes.c_size_t), ('index', ctypes.c_size_t), ('error', ctypes.c_char_p), ('isTextSource', ctypes.c_bool)]

    def __init__(self, path):
        L = self.lib = ctypes.CDLL(path)
        L.spvParseTargetEnv.argtypes, L.spvParseTargetEnv.restype = [ctypes.c_char_p, ctypes.POINTER(ctypes.c_int)], ctypes.c_bool
        L.spvContextCreate.argtypes, L.spvContextCreate.restype = [ctypes.c_int], ctypes.c_void_p
        L.spvValidatorOptionsCreate.argtypes, L.spvValidatorOptionsCreate.restype = [], ctypes.c_void_p
        L.spvValidateWithOptions.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(self.Binary), ctypes.POINTER(ctypes.POINTER(self.Diagnostic))]
        L.spvValidateWithOptions.restype = ctypes.c_int
        L.spvDiagnosticDestroy.argtypes, L.spvDiagnosticDestroy.restype = [ctypes.POINTER(self.Diagnostic)], None
        L.spvValidatorOptionsSetFriendlyNames.argtypes, L.spvValidatorOptionsSetFriendlyNames.restype = [ctypes.c_void_p, ctypes.c_bool], None
        env = ctypes.c_int()
        if not L.spvParseTargetEnv(b'vulkan1.3', ctypes.byref(env)): raise OSError(f'{path}: no vulkan1.3 target environment')
        self.env, self.tls = env.value, threading.local()
        L.spvSoftwareVersionDetailsString.argtypes, L.spvSoftwareVersionDetailsString.restype = [], ctypes.c_char_p
        self.version = L.spvSoftwareVersionDetailsString().decode('utf-8', 'replace').strip()   # as spirv-val --version's first line

    def __call__(self, data):
        """SPIR-V bytes → None when valid, else the first line of the error"""
        t = self.tls
        if not hasattr(t, 'ctx'):
            t.ctx, t.opt, t.named = self.lib.spvContextCreate(self.env), self.lib.spvValidatorOptionsCreate(), self.lib.spvValidatorOptionsCreate()
            self.lib.spvValidatorOptionsSetFriendlyNames(t.opt, False)
        # The ids' names, which only an error's text uses, take a whole reading of the module (a fifth of the check): made for a module that fails, checked once more
        return self.check(t.ctx, t.opt, data) and self.check(t.ctx, t.named, data)

    def check(self, ctx, opt, data):
        words = (ctypes.c_uint32 * (len(data) // 4)).from_buffer_copy(data)
        diag = ctypes.POINTER(self.Diagnostic)()
        r = self.lib.spvValidateWithOptions(ctx, opt, ctypes.byref(self.Binary(words, len(data) // 4)), ctypes.byref(diag))
        msg = None
        if r != 0: msg = (f'error: line {diag.contents.index}: ' + (diag.contents.error or b'').decode('utf-8', 'replace')) if diag else f'spvValidateWithOptions returned {r}'
        if diag: self.lib.spvDiagnosticDestroy(diag)
        return (msg.splitlines() or ['spirv-val failed'])[0] if msg is not None else None


def spirv_validator(path):
    """→ a function SPIR-V bytes → None when valid for Vulkan 1.3, else the first error line: SPIRV-Tools in this process (a .so / .dylib), else spirv-val as a program"""
    if is_lib(path): return SpirvValLib(path)
    def run(data):
        with tempfile.NamedTemporaryFile(suffix='.spv', dir=os.environ.get('WORK')) as f:
            f.write(data); f.flush()
            r = subprocess.run([path, '--target-env', 'vulkan1.3', f.name], capture_output=True, text=True)
        return None if r.returncode == 0 else ((r.stderr.strip() or r.stdout.strip() or f'exit {r.returncode}').splitlines() or ['spirv-val failed'])[0]
    run.version = (subprocess.run([path, '--version'], capture_output=True, text=True).stdout.strip().splitlines() or ['unknown'])[0]
    return run


def check_translator(xlate=None):
    """The translator half of tool_lock.check_tools: the dlls and the embedded source digest (the Metal compilers are not used here). The library form (an XlateLib: dmsh_xlate_android,
    NativeAOT) has no dlls to fingerprint: its embedded Program.cs digest must be the lock's and the repository's, and its embedded source tree digest (xlate_tree.py) this tree's"""
    want = dict(l.rstrip('\n').split('\t', 1) for l in open(dmsh_chain.LOCK) if '\t' in l and not l.startswith('#'))
    if xlate is not None:
        with tempfile.TemporaryDirectory(dir=os.environ.get('WORK')) as d:
            r = xlate(['--source-sha'], os.path.join(d, 'log.txt'))
            t = xlate(['--tree-sha'], os.path.join(d, 'tree.txt'))
        emb, tree = r.stdout.strip(), t.stdout.strip()
        import xlate_tree   # the whole source tree it was built from: Program.cs alone let a library from before a Ryujinx change pass
        bad = []
        if not (r.returncode == 0 and emb == want.get('xlate_source') == dmsh_chain.xlate_source_sha()):
            bad.append(f'translator library: embedded source {emb or "none, exit code " + str(r.returncode)} / lock {want.get("xlate_source")} / in repo {dmsh_chain.xlate_source_sha()}')
        if not (t.returncode == 0 and tree == xlate_tree.sha()):
            got = tree if t.returncode == 0 and tree else f'unknown (no --tree-sha: exit code {t.returncode}, a library from before it)'
            bad.append(f'translator library: built from source tree {got}, this tree is {xlate_tree.sha()} (dmsh_xlate_android/build.sh builds it again)')
        return bad
    bad = [f'{dll}: lock {want.get(dll)} / actual {tool_lock.sha16(os.path.join(dmsh_chain.XLATE_DIR, dll))}' for dll in ('dmsh_xlate.dll', 'Ryujinx.Graphics.Shader.dll', 'Ryujinx.Common.dll')
           if tool_lock.sha16(os.path.join(dmsh_chain.XLATE_DIR, dll)) != want.get(dll)]
    emb = tool_lock.xlate_embedded()
    if emb.startswith(tool_lock.NO_RUN): bad.append(tool_lock.no_run_message(emb))
    elif emb != want.get('xlate_source') or emb != dmsh_chain.xlate_source_sha(): bad.append(f'translator source: embedded {emb} / lock {want.get("xlate_source")} / in repo {dmsh_chain.xlate_source_sha()}')
    return bad


def load_mismatch(error):
    return 'OpLoad Result Type' in error and 'does not match Pointer' in error


def validation_failure(err, variant, sp):
    """Only after validation has already failed. The raw translator module can have unrelated pending rewrites."""
    info = {'vk_module': variant}
    if load_mismatch(err):
        info['raw_validation'] = '?'
        try:
            with open(sp, 'rb') as f: raw = VALIDATE(f.read())
            info['raw_validation'] = 'pass' if raw is None else 'load mismatch' if load_mismatch(raw) else 'other failure'
        except (OSError, ValueError, subprocess.SubprocessError):
            pass   # never replace the original error with a diagnostic failure
    return 'spirv-val failed', err, info


def bind_tools(validator, program, library, gate):
    global VALIDATE, XLATE, XLATE_LIB, XLATE_GATE
    VALIDATE, XLATE, XLATE_LIB, XLATE_GATE = validator, program, library, gate


def validate(data, w, tag):
    err = VALIDATE(data)
    return None if err is None else err[:200]


def translate(jobs_list, w, tag):
    jp = os.path.join(w, f'job_{tag}.json')
    with open(jp, 'w') as f: json.dump(jobs_list, f)
    with XLATE_GATE:
        if XLATE_LIB: return XLATE_LIB([jp, w], os.path.join(w, f'log_{tag}.txt'))
        return subprocess.run([XLATE, jp, w], capture_output=True, text=True)
