"""SPIR-V reading and the few rewrites the Android Vulkan library needs (vk_android_build.py): the descriptor set / binding renumbering into the Vulkan ABI
(dm/gfx/nvn/dmsh_abi_vk.h), vertex outputs that start as (0, 0, 0, 1), the GL depth and alpha test constants, the integer-output and dual-source variants, the
viewport mask of an emulated passthrough geometry shader, and the facts the reflection reads (resources, vertex inputs, colour outputs, capabilities). The translator's modules are taken as they come; every rewrite keeps the module valid for spirv-val --target-env vulkan1.3."""
import collections, ctypes, hashlib, itertools, json, os, re, struct, sys

MAGIC = 0x07230203
# ---- Optional native C++ accelerator (libvkspvfast.so / libvkspvfast.dylib) ----
# Operates directly on flat uint32_t* SPIR-V buffers without Python list[list[int]] unpacking.
_C_U32P = ctypes.POINTER(ctypes.c_uint32)
_C_CHARP = ctypes.c_char_p
_C_VOIDP = ctypes.c_void_p
_C_SIZE = ctypes.c_size_t


class _FastSpv:
    def __init__(self, lib, path=''):
        self.lib = lib
        self._buf_cache = None

        def fn(name, argtypes, restype):
            f = getattr(lib, name)
            f.argtypes = argtypes
            f.restype = restype
            return f

        self._create = fn('spv_mod_create', [_C_VOIDP, _C_SIZE], _C_VOIDP)
        self._clone = fn('spv_mod_clone', [_C_VOIDP], _C_VOIDP)
        self._destroy = fn('spv_mod_destroy', [_C_VOIDP], None)
        self._reload = fn('spv_mod_reload', [_C_VOIDP, _C_VOIDP, _C_SIZE], ctypes.c_int)
        self._word_count = fn('spv_mod_word_count', [_C_VOIDP], _C_SIZE)
        self._copy_words = fn('spv_mod_copy_words', [_C_VOIDP, _C_VOIDP], None)
        self._had_op = fn('spv_mod_had_op', [_C_VOIDP, ctypes.c_uint32], ctypes.c_int)
        self._fn_count = fn('spv_mod_fn_count', [_C_VOIDP], ctypes.c_uint32)
        self._quick_flags = fn('spv_mod_quick_flags', [_C_VOIDP], ctypes.c_uint32)
        self._has_spec_id = fn('spv_mod_has_spec_id', [_C_VOIDP, ctypes.c_uint32], ctypes.c_int)
        self._reflect_json = fn('spv_mod_reflect_json', [_C_VOIDP, ctypes.POINTER(_C_VOIDP), ctypes.POINTER(_C_SIZE)], ctypes.c_int)
        self._free = fn('spv_fast_free', [_C_VOIDP], None)
        self._integer_only_inputs = fn('spv_mod_integer_only_inputs', [_C_VOIDP, _C_U32P, _C_SIZE], ctypes.c_int)
        self._block_rows = fn('spv_mod_block_rows', [_C_VOIDP, ctypes.c_uint32, _C_U32P, _C_SIZE, ctypes.POINTER(ctypes.c_int)], ctypes.c_int)
        self._img_rw_flags = fn('spv_mod_img_rw_flags', [_C_VOIDP, ctypes.c_uint32], ctypes.c_uint32)
        self._set_bindings = fn('spv_mod_set_bindings', [_C_VOIDP, _C_U32P, _C_U32P, _C_U32P, _C_SIZE], None)
        self._set_domain_modes = fn('spv_mod_set_domain_modes', [_C_VOIDP, ctypes.c_int, ctypes.c_int, ctypes.c_int], None)
        self._strip_unused_caps = fn('spv_mod_strip_unused_caps', [_C_VOIDP, _C_U32P, _C_SIZE], ctypes.c_int)
        self._formatless_storage_caps = fn('spv_mod_formatless_storage_caps', [_C_VOIDP, _C_U32P, _C_SIZE], ctypes.c_int)
        self._precise_minmax = fn('spv_mod_precise_minmax', [_C_VOIDP], ctypes.c_int)
        self._txq_extra_components = fn('spv_mod_txq_extra_components', [_C_VOIDP], ctypes.c_int)
        self._promote_locals = fn('spv_mod_promote_locals', [_C_VOIDP], ctypes.c_int)
        self._scale_identity = fn('spv_mod_scale_identity', [_C_VOIDP], ctypes.c_int)
        self._init_outputs = fn('spv_mod_init_outputs', [_C_VOIDP, _C_U32P, _C_SIZE, _C_U32P, _C_SIZE], ctypes.c_int)
        self._gl_depth = fn('spv_mod_gl_depth', [_C_VOIDP, ctypes.c_uint32], ctypes.c_int)
        self._alpha_test = fn('spv_mod_alpha_test', [_C_VOIDP, ctypes.c_uint32], ctypes.c_int)
        self._retype_outputs = fn('spv_mod_retype_outputs', [_C_VOIDP, _C_U32P, _C_SIZE, _C_U32P, _C_SIZE], ctypes.c_int)
        self._dual_source = fn('spv_mod_dual_source', [_C_VOIDP], ctypes.c_int)
        self._per_primitive_inputs = fn('spv_mod_per_primitive_inputs', [_C_VOIDP, _C_U32P, _C_SIZE, _C_U32P, _C_SIZE], ctypes.c_int)
        self._private_viewport_mask = fn('spv_mod_private_viewport_mask', [_C_VOIDP], ctypes.c_int)
        self._nonuniform_arrays = fn('spv_mod_nonuniform_arrays', [_C_VOIDP, _C_U32P, _C_SIZE], ctypes.c_int)
        self._fast_opt = fn('spv_mod_fast_opt', [_C_VOIDP, ctypes.c_uint32], ctypes.c_int)
        self._gate_create = fn('spv_gate_create', [ctypes.c_int], _C_VOIDP)
        self._gate_acquire = fn('spv_gate_acquire', [_C_VOIDP, ctypes.c_int], ctypes.c_int)
        self._gate_release = fn('spv_gate_release', [_C_VOIDP], None)
        self._gate_stop = fn('spv_gate_stop', [_C_VOIDP], None)
        self._gate_is_stopped = fn('spv_gate_is_stopped', [_C_VOIDP], ctypes.c_int)
        self._gate_destroy = fn('spv_gate_destroy', [_C_VOIDP], None)
        ver_fn = getattr(lib, 'spv_fast_version', None)
        if ver_fn is not None:
            ver_fn.argtypes, ver_fn.restype = [], _C_CHARP
            ver = (ver_fn() or b'vkspvfast').decode('ascii', 'replace')
        else:
            ver = 'vkspvfast-1'
        lib_path = path
        path_fn = getattr(lib, 'spv_fast_lib_path', None)
        if path_fn is not None:
            path_fn.argtypes, path_fn.restype = [], _C_CHARP
            resolved = (path_fn() or b'').decode('utf-8', 'replace')
            if resolved and os.path.isfile(resolved):
                lib_path = resolved
        digest = ''
        if lib_path and os.path.isfile(lib_path):
            h = hashlib.sha256()
            try:
                with open(lib_path, 'rb') as f:
                    while chunk := f.read(65536):
                        h.update(chunk)
                digest = h.hexdigest()[:16]
            except OSError:
                digest = ''
        self.impl_id = f'{ver}:{digest}' if digest else ver

    def create(self, data):
        if isinstance(data, memoryview): data = bytes(data)
        return self._create(data, len(data) // 4)

    def reload(self, cm, data):
        if isinstance(data, memoryview): data = bytes(data)
        return bool(self._reload(cm, data, len(data) // 4))

    def get_bytes(self, cm):
        n = self._word_count(cm)
        buf = (ctypes.c_uint32 * n)()
        self._copy_words(cm, buf)
        return bytes(memoryview(buf).cast('B'))

    def reflect(self, cm):
        p = _C_VOIDP()
        n = _C_SIZE()
        rc = self._reflect_json(cm, ctypes.byref(p), ctypes.byref(n))
        if rc != 0: return None
        try:
            raw = ctypes.string_at(p.value, n.value)
        finally:
            self._free(p)
        d = json.loads(raw)
        for r in d['resources']:
            if r['dim'] is not None and r['dim']['type'] is not None:
                r['dim']['type'] = tuple(r['dim']['type'])
        return d


def _load_fast():
    if os.environ.get('DM_VK_SPV_FAST') == '0':
        return None
    env_p = os.environ.get('DM_VK_SPV_FAST_LIB', '')
    cands = []
    if env_p:
        cands.append(env_p)
    if sys.platform == 'android':
        cands.append('libvkspvfast.so')
    here = os.path.dirname(os.path.abspath(__file__))
    ext = '.dylib' if sys.platform == 'darwin' else '.so'
    cands.append(os.path.join(here, 'libvkspvfast' + ext))
    for path in cands:
        if path != 'libvkspvfast.so' and not os.path.isfile(path):
            continue
        try:
            return _FastSpv(ctypes.CDLL(path), path)
        except OSError:
            continue
    return None


_FAST = _load_fast()


def impl_id():
    """Identity of the active SPIR-V pass implementation ('py' or '<native-version>:<lib-sha16>')."""
    return _FAST.impl_id if _FAST is not None else 'py'


def reload_fast():
    """Reload libvkspvfast after changing DM_VK_SPV_FAST / DM_VK_SPV_FAST_LIB (used by tests and benchmarks)."""
    global _FAST
    _FAST = _load_fast()
    return _FAST is not None


class NativeGate:
    """Process-wide pthread_cond_t semaphore usable across Python 3.14 sub-interpreters (no 10ms polling)."""
    def __init__(self, permits=1, _addr=0, _owned=True):
        if _FAST is None:
            raise RuntimeError('libvkspvfast is not loaded')
        self._owned = _owned
        self._ptr = _addr if _addr else _FAST._gate_create(int(permits))
        if not self._ptr:
            raise MemoryError('spv_gate_create failed')

    @classmethod
    def from_addr(cls, addr):
        return cls(_addr=addr, _owned=False)

    @property
    def addr(self):
        return int(self._ptr) if self._ptr else 0

    def acquire(self, timeout_ms=-1):
        return _FAST._gate_acquire(self._ptr, int(timeout_ms))

    def release(self):
        _FAST._gate_release(self._ptr)

    def stop(self):
        _FAST._gate_stop(self._ptr)

    def is_stopped(self):
        return bool(_FAST._gate_is_stopped(self._ptr))

    def close(self):
        if self._owned and self._ptr and _FAST is not None:
            _FAST._gate_destroy(self._ptr)
            self._ptr = 0

    def __del__(self):
        self.close()
# opcodes
OP_NAME, OP_EXTENSION, OP_EXT_INST_IMPORT, OP_EXT_INST, OP_ENTRY_POINT, OP_EXECUTION_MODE, OP_CAPABILITY = 5, 10, 11, 12, 15, 16, 17
OP_TYPE_VOID, OP_TYPE_BOOL, OP_TYPE_INT, OP_TYPE_FLOAT, OP_TYPE_VECTOR, OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_SAMPLED_IMAGE = 19, 20, 21, 22, 23, 25, 26, 27
OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY, OP_TYPE_STRUCT, OP_TYPE_POINTER = 28, 29, 30, 32
OP_CONSTANT, OP_CONSTANT_COMPOSITE, OP_FUNCTION, OP_FUNCTION_END, OP_VARIABLE, OP_LOAD, OP_STORE = 43, 44, 54, 56, 59, 61, 62
OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_DECORATE, OP_MEMBER_DECORATE = 65, 66, 71, 72
OP_SAMPLED_IMAGE, OP_IMAGE, DEC_NON_UNIFORM = 86, 100, 5300
OP_COMPOSITE_EXTRACT, OP_COMPOSITE_INSERT, OP_COPY_OBJECT, OP_BITCAST, OP_FADD, OP_FMUL = 81, 82, 83, 124, 129, 133
OP_EMIT_VERTEX, OP_EMIT_STREAM_VERTEX, OP_LABEL, OP_RETURN, OP_RETURN_VALUE, OP_IMAGE_TEXEL_POINTER = 218, 220, 248, 253, 254, 60
OP_SPEC_CONSTANT_FALSE, OP_SELECT, OP_IMAGE_READ, OP_IMAGE_WRITE = 49, 169, 98, 99
# decorations, storage classes, builtins
DEC_SPEC_ID, DEC_BLOCK, DEC_BUFFER_BLOCK, DEC_BUILTIN, DEC_LOCATION, DEC_BINDING, DEC_SET = 1, 2, 3, 11, 30, 33, 34
SC_UNIFORM_CONSTANT, SC_INPUT, SC_UNIFORM, SC_OUTPUT, SC_FUNCTION, SC_PUSH_CONSTANT, SC_STORAGE_BUFFER = 0, 1, 2, 3, 7, 9, 12
BUILTIN_POSITION = 0
# VkDescriptorType
VK_SAMPLER, VK_COMBINED, VK_SAMPLED_IMAGE, VK_STORAGE_IMAGE, VK_UNIFORM_TEXEL, VK_STORAGE_TEXEL, VK_UNIFORM_BUFFER, VK_STORAGE_BUFFER = 0, 1, 2, 3, 4, 5, 6, 7
DIM_BUFFER = 5
EXEC_MODELS = {0: 'vs', 1: 'hs', 2: 'ds', 3: 'gs', 4: 'ps', 5: 'cs', 5364: 'ts', 5365: 'ms'}
CAPS = {1: 'Shader', 2: 'Geometry', 3: 'Tessellation', 25: 'ImageGatherExtended', 27: 'StorageImageMultisample', 34: 'ImageCubeArray', 35: 'SampleRateShading',
        43: 'Sampled1D', 44: 'Image1D', 45: 'SampledCubeArray', 46: 'SampledBuffer', 47: 'ImageBuffer', 48: 'ImageMSArray', 49: 'StorageImageExtendedFormats', 50: 'ImageQuery',
        51: 'DerivativeControl', 52: 'InterpolationFunction', 54: 'GeometryStreams', 4427: 'DrawParameters', 9: 'Float16', 10: 'Float64', 11: 'Int64', 12: 'Int64Atomics', 22: 'Int16', 39: 'Int8', 32: 'ClipDistance', 33: 'CullDistance', 53: 'TransformFeedback',
        55: 'StorageImageReadWithoutFormat', 56: 'StorageImageWriteWithoutFormat', 57: 'MultiViewport', 61: 'GroupNonUniform', 62: 'GroupNonUniformVote',
        63: 'GroupNonUniformArithmetic', 64: 'GroupNonUniformBallot', 65: 'GroupNonUniformShuffle', 66: 'GroupNonUniformShuffleRelative', 67: 'GroupNonUniformClustered',
        68: 'GroupNonUniformQuad', 4423: 'SubgroupBallotKHR', 4431: 'SubgroupVoteKHR', 5251: 'GeometryShaderPassthroughNV', 5254: 'ShaderViewportIndexLayerEXT',
        5255: 'ShaderViewportMaskNV', 5347: 'PhysicalStorageBufferAddresses', 5363: 'FragmentShaderSampleInterlockEXT', 5372: 'FragmentShaderShadingRateInterlockEXT',
        5378: 'FragmentShaderPixelInterlockEXT', 5379: 'DemoteToHelperInvocation', 6022: 'CooperativeMatrixKHR', 6033: 'AtomicFloat32AddEXT',
        5016: 'Int64ImageEXT', 5013: 'ImageGatherBiasLodAMD', 5568: 'IntegerFunctions2INTEL', 5283: 'MeshShadingEXT'}


def string_at(words, i):
    """A nul-terminated literal string starting at words[i] → (text, index of the word after it)"""
    out = bytearray()
    while i < len(words):
        b = struct.pack('<I', words[i]); i += 1
        if 0 in b: out += b[:b.index(0)]; break
        out += b
    return out.decode('utf-8', 'replace'), i


def lit_string(text):
    b = text.encode() + b'\0'
    b += b'\0' * (-len(b) % 4)
    return list(struct.unpack('<%dI' % (len(b) // 4), b))


INDEXED = frozenset((OP_NAME, OP_DECORATE, OP_CAPABILITY, OP_EXTENSION, OP_ENTRY_POINT, OP_EXECUTION_MODE, OP_CONSTANT, OP_VARIABLE, *range(19, 40)))   # what Module.index reads


FUNCTION_END = [1 << 16 | OP_FUNCTION_END]   # the whole instruction: list.index finds it without a step of Python for each instruction before it


class Module:
    def __init__(self, data):
        if len(data) % 4 or len(data) < 20: raise ValueError('not a SPIR-V module (length)')
        if struct.unpack_from('<I', data, 0)[0] != MAGIC: raise ValueError('not a SPIR-V module (magic)')
        self._cmod = None
        self._py_loaded = False
        self._py_dirty = False
        self._reflect_cache = None
        if _FAST is not None:
            cm = _FAST.create(data)
            if cm:
                self._cmod = cm
                return
        self._load_py(data, init_read_ops=True)

    def __del__(self):
        cm = getattr(self, '_cmod', None)
        if cm and _FAST is not None:
            _FAST._destroy(cm)
            self._cmod = None

    def _load_py(self, data, init_read_ops=False):
        w = list(struct.unpack('<%dI' % (len(data) // 4), data))
        if w[0] != MAGIC: raise ValueError('not a SPIR-V module (magic)')
        self._header, i, end, ins = w[:5], 5, len(w), []
        add = ins.append
        while i < end:
            k = i + (w[i] >> 16)
            if k == i or k > end: raise ValueError('malformed SPIR-V instruction at word %d' % i)
            add(w[i:k]); i = k
        self._ins = ins
        if init_read_ops or not hasattr(self, '_read_ops'):
            self._read_ops = frozenset(x[0] & 0xffff for x in ins)
        self._py_loaded = True
        self._index_py()

    def _ensure_py(self, dirty=False):
        if not self._py_loaded:
            self._load_py(_FAST.get_bytes(self._cmod), init_read_ops=False)
        if dirty:
            self._py_dirty = True
            self._reflect_cache = None

    def _sync_cmod(self):
        if self._cmod is None: return None
        if self._py_dirty:
            w = list(self._header)
            for x in self._ins: w += x
            raw = struct.pack('<%dI' % len(w), *w)
            _FAST.reload(self._cmod, raw)
            self._py_dirty = False
            self._reflect_cache = None
        return self._cmod

    def _invalidate_py(self):
        self._py_loaded = False
        self._py_dirty = False
        self._reflect_cache = None

    @property
    def header(self):
        self._ensure_py(dirty=True)
        return self._header

    @header.setter
    def header(self, v):
        self._header = v
        self._py_loaded = True
        self._py_dirty = True
        self._reflect_cache = None

    @property
    def ins(self):
        self._ensure_py(dirty=True)
        return self._ins

    @ins.setter
    def ins(self, v):
        self._ins = v
        self._py_loaded = True
        self._py_dirty = True
        self._reflect_cache = None

    @property
    def read_ops(self):
        self._ensure_py(dirty=False)
        return self._read_ops

    @read_ops.setter
    def read_ops(self, v):
        self._read_ops = v

    @property
    def names(self): self._ensure_py(dirty=False); return self._names
    @names.setter
    def names(self, v): self._names = v

    @property
    def decos(self): self._ensure_py(dirty=False); return self._decos
    @decos.setter
    def decos(self, v): self._decos = v

    @property
    def types(self): self._ensure_py(dirty=False); return self._types
    @types.setter
    def types(self, v): self._types = v

    @property
    def consts(self): self._ensure_py(dirty=False); return self._consts
    @consts.setter
    def consts(self, v): self._consts = v

    @property
    def vars(self): self._ensure_py(dirty=False); return self._vars
    @vars.setter
    def vars(self, v): self._vars = v

    @property
    def caps(self):
        if self._cmod is not None and not self._py_loaded:
            return list(self.reflect()['caps'])
        self._ensure_py(dirty=False)
        return self._caps
    @caps.setter
    def caps(self, v): self._caps = v

    @property
    def exts(self):
        if self._cmod is not None and not self._py_loaded:
            return list(self.reflect()['exts'])
        self._ensure_py(dirty=False)
        return self._exts
    @exts.setter
    def exts(self, v): self._exts = v

    @property
    def entry(self): self._ensure_py(dirty=True); return self._entry
    @entry.setter
    def entry(self, v): self._entry = v; self._py_dirty = True; self._reflect_cache = None

    @property
    def modes(self): self._ensure_py(dirty=False); return self._modes
    @modes.setter
    def modes(self, v): self._modes = v

    def had(self, *ops):   # whether the module held one of these when it was read: a pass whose instructions no earlier pass adds need not look for them in every shader
        if self._cmod is not None:
            had_op = _FAST._had_op
            cm = self._cmod
            return any(had_op(cm, op) for op in ops)
        return not self._read_ops.isdisjoint(ops)

    def quick_flags(self):
        cm = self._sync_cmod()
        return _FAST._quick_flags(cm) if cm is not None else 0xffffffff

    def fn_count(self):
        cm = self._sync_cmod()
        if cm is not None:
            return _FAST._fn_count(cm)
        return sum(1 for _ in self.functions())

    def has_spec_id(self, spec_id):
        cm = self._sync_cmod()
        if cm is not None:
            return bool(_FAST._has_spec_id(cm, spec_id))
        return any(d.get(DEC_SPEC_ID) == [spec_id] for d in self.decos.values())

    def reflect(self):
        cm = self._sync_cmod()
        if cm is not None:
            if self._reflect_cache is None:
                self._reflect_cache = _FAST.reflect(cm)
            if self._reflect_cache is not None:
                return self._reflect_cache
        return None

    def img_rw_flags(self, vid):
        cm = self._sync_cmod()
        if cm is not None:
            return _FAST._img_rw_flags(cm, vid)
        chains = {y[2] for y in self.ins if y[0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and y[3] == vid}
        is_atomic = any(x[0] & 0xffff == OP_IMAGE_TEXEL_POINTER and (x[3] == vid or x[3] in chains) for x in self.ins)
        loads = {x[2] for x in self.ins if x[0] & 0xffff == OP_LOAD and x[3] == vid}
        is_write = is_atomic or any(x[0] & 0xffff == OP_IMAGE_WRITE and x[1] in loads for x in self.ins)
        return (1 if is_atomic else 0) | (2 if is_write else 0)

    def set_bindings_batch(self, triples):
        """Apply [(vid, set, binding), ...] in one native pass when libvkspvfast is loaded."""
        if not triples: return
        cm = self._sync_cmod()
        if cm is not None:
            n = len(triples)
            vids = (ctypes.c_uint32 * n)(*(t[0] for t in triples))
            sets = (ctypes.c_uint32 * n)(*(t[1] for t in triples))
            binds = (ctypes.c_uint32 * n)(*(t[2] for t in triples))
            _FAST._set_bindings(cm, vids, sets, binds, n)
            self._invalidate_py()
            return
        for vid, s, b in triples:
            self.set_binding(vid, s, b)

    def set_domain_modes(self, prim_mode=-1, spacing_mode=-1, order_mode=-1):
        cm = self._sync_cmod()
        if cm is not None:
            _FAST._set_domain_modes(cm, prim_mode, spacing_mode, order_mode)
            self._invalidate_py()
            return
        eid = self.entry[2]
        for x in self.ins:
            if x[0] == (3 << 16 | OP_EXECUTION_MODE) and x[1] == eid:
                if x[2] in (22, 24, 25) and prim_mode >= 0: x[2] = prim_mode
                elif x[2] in (1, 2, 3) and spacing_mode >= 0: x[2] = spacing_mode
                elif x[2] in (4, 5) and order_mode >= 0: x[2] = order_mode
        self.index()

    def copy(self):   # Module(self.data()) without packing and reading the words again
        cm = self._sync_cmod()
        if cm is not None:
            c = object.__new__(Module)
            c._cmod = _FAST._clone(cm)
            c._py_loaded = False
            c._py_dirty = False
            c._reflect_cache = None
            return c
        c = object.__new__(Module)
        c._cmod = None
        c._py_loaded = True
        c._py_dirty = False
        c._reflect_cache = None
        c._header, c._ins, c._read_ops = list(self._header), [list(x) for x in self._ins], self._read_ops
        c._index_py()
        return c

    def index(self):
        if self._py_loaded:
            self._index_py()
            self._py_dirty = True
            self._reflect_cache = None

    def _index_py(self):
        self._names, self._decos, self._types, self._consts, self._vars, self._caps, self._exts = {}, {}, {}, {}, {}, [], []
        self._entry = None; self._modes = []
        for x in self._ins:
            op = x[0] & 0xffff
            if op == OP_FUNCTION: break
            if op not in INDEXED: continue
            if op == OP_NAME: self._names[x[1]] = string_at(x, 2)[0]
            elif op == OP_DECORATE: self._decos.setdefault(x[1], {})[x[2]] = x[3:]
            elif op == OP_CAPABILITY: self._caps.append(x[1])
            elif op == OP_EXTENSION: self._exts.append(string_at(x, 1)[0])
            elif op == OP_ENTRY_POINT: self._entry = x
            elif op == OP_EXECUTION_MODE: self._modes.append(x[2:])
            elif 19 <= op <= 39: self._types[x[1]] = x
            elif op == OP_CONSTANT: self._consts[x[2]] = (x[1], x[3:])
            elif op == OP_VARIABLE and len(x) >= 4: self._vars[x[2]] = (x[1], x[3])
        ins, variables = self._ins, self._vars
        a = next((k for k, x in enumerate(ins) if x[0] & 0xffff == OP_FUNCTION), len(ins))
        while a < len(ins):   # all a function body adds: its variables, which stand first in its first block
            if ins[a][0] & 0xffff != OP_FUNCTION: a += 1; continue
            e = ins.index(FUNCTION_END, a)
            k = a + 1
            while ins[k][0] & 0xffff != OP_LABEL and k < e: k += 1   # (its parameters)
            for k in range(k + 1, e):   # noqa: B020   (range takes the old k once)
                x = ins[k]; op = x[0] & 0xffff
                if op == OP_VARIABLE: variables[x[2]] = (x[1], x[3])
                elif op not in (8, 317): break   # OpLine, OpNoLine
            a = e + 1

    def data(self):
        if self._cmod is not None and not self._py_dirty:
            return _FAST.get_bytes(self._cmod)
        self._ensure_py(dirty=False)
        w = list(self._header)
        for x in self._ins: w += x
        return struct.pack('<%dI' % len(w), *w)

    def new_id(self):
        self._ensure_py(dirty=True)
        i = self._header[3]; self._header[3] += 1; return i

    @property
    def model(self):
        if self._cmod is not None and not self._py_dirty:
            r = self.reflect()
            if r is not None: return r['model']
        return EXEC_MODELS.get(self.entry[1]) if self.entry else None

    def interface(self):
        _, k = string_at(self.entry, 3)
        return self.entry[k:]

    def op(self, ident): return self.types[ident][0] & 0xffff if ident in self.types else None

    def pointee(self, ptr):   # OpTypePointer → (storage class, type)
        t = self.types[ptr]; return t[2], t[3]

    def strip_arrays(self, t):
        """(element type, descriptor count): count 0 for a runtime array"""
        count = 1
        while self.op(t) in (OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY):
            x = self.types[t]
            if self.op(t) == OP_TYPE_RUNTIME_ARRAY: count = 0; t = x[2]; continue
            n = self.consts.get(x[3], (0, [0]))[1][0]
            count *= n; t = x[2]
        return t, count

    def int_type(self, t):   # (width, signed) of an OpTypeInt, or None
        x = self.types.get(t)
        return (x[2], x[3]) if x and x[0] & 0xffff == OP_TYPE_INT else None

    def scalar_of(self, t):   # the component type of a scalar or vector
        return self.types[t][2] if self.op(t) == OP_TYPE_VECTOR else t

    def find_type(self, op, *operands):
        for i, x in self.types.items():
            if x[0] & 0xffff == op and x[2:] == list(operands): return i
        return None

    def add_type(self, op, *operands):
        """An existing type with these operands, or a new one placed after the last type / constant declaration"""
        i = self.find_type(op, *operands)
        if i is not None: return i
        i = self.new_id(); x = [(2 + len(operands)) << 16 | op, i, *operands]
        self._insert_decl(x); self.types[i] = x
        return i

    def add_const(self, ty, value):
        for i, (t, v) in self.consts.items():
            if t == ty and v == [value]: return i
        i = self.new_id(); x = [4 << 16 | OP_CONSTANT, ty, i, value]
        self._insert_decl(x); self.consts[i] = (ty, [value])
        return i

    def _insert_decl(self, x):   # after the last type, constant or global variable: before the first function
        at = next(k for k, y in enumerate(self.ins) if y[0] & 0xffff == OP_FUNCTION)
        self.ins.insert(at, x)

    def resources(self):
        """Descriptor variables → [{id, name, set, binding, desc, count, dim, rw}] in declaration order"""
        if self._cmod is not None and not self._py_dirty:
            r = self.reflect()
            if r is not None:
                return [dict(e, dim=dict(e['dim']) if e['dim'] is not None else None) for e in r['resources']]
        out = []
        for vid, (ptr, sc) in self.vars.items():
            d = self.decos.get(vid, {})
            if DEC_BINDING not in d: continue
            _, t = self.pointee(ptr)
            elem, count = self.strip_arrays(t)
            e = {'id': vid, 'name': self.names.get(vid, ''), 'set': d.get(DEC_SET, [0])[0], 'binding': d[DEC_BINDING][0], 'count': count, 'dim': None}
            eop = self.op(elem)
            if sc == SC_UNIFORM and self.op(elem) == OP_TYPE_STRUCT:
                e['desc'] = VK_STORAGE_BUFFER if DEC_BUFFER_BLOCK in self.decos.get(elem, {}) else VK_UNIFORM_BUFFER
            elif sc == SC_STORAGE_BUFFER: e['desc'] = VK_STORAGE_BUFFER
            elif sc == SC_UNIFORM_CONSTANT:
                if eop == OP_TYPE_SAMPLER: e['desc'] = VK_SAMPLER
                else:
                    img = self.types[elem][2] if eop == OP_TYPE_SAMPLED_IMAGE else elem
                    if self.op(img) != OP_TYPE_IMAGE: raise ValueError(f'resource {e["name"]}: type {eop} is not an image, sampler or block')
                    _, _, sampled_t, dim, depth, arrayed, ms, sampled = self.types[img][:8]
                    e['dim'] = {'dim': dim, 'depth': depth == 1, 'array': bool(arrayed), 'ms': bool(ms), 'type': self.int_type(sampled_t)}
                    if eop == OP_TYPE_SAMPLED_IMAGE: e['desc'] = VK_COMBINED
                    elif sampled == 2: e['desc'] = VK_STORAGE_TEXEL if dim == DIM_BUFFER else VK_STORAGE_IMAGE
                    else: e['desc'] = VK_UNIFORM_TEXEL if dim == DIM_BUFFER else VK_SAMPLED_IMAGE
            else: raise ValueError(f'resource {e["name"]}: storage class {sc}')
            out.append(e)
        return out

    def set_binding(self, vid, s, b):
        cm = self._sync_cmod()
        if cm is not None:
            v = (ctypes.c_uint32 * 1)(vid)
            sv = (ctypes.c_uint32 * 1)(s)
            bv = (ctypes.c_uint32 * 1)(b)
            _FAST._set_bindings(cm, v, sv, bv, 1)
            self._invalidate_py()
            return
        for x in self.ins:
            if x[0] & 0xffff == OP_FUNCTION: break
            if x[0] & 0xffff == OP_DECORATE and x[1] == vid:
                if x[2] == DEC_SET: x[3] = s
                elif x[2] == DEC_BINDING: x[3] = b
        d = self.decos.setdefault(vid, {})
        if DEC_SET not in d:   # a resource without a set decoration is in set 0: give it its set explicitly
            at = next(k for k, y in enumerate(self.ins) if y[0] & 0xffff == OP_DECORATE and y[1] == vid)
            self.ins.insert(at, [4 << 16 | OP_DECORATE, vid, DEC_SET, s])
        d[DEC_SET] = [s]; d[DEC_BINDING] = [b]

    def io(self, sc):
        """Location-decorated Input / Output variables of the entry point → {location: (variable, value type)}"""
        if self._cmod is not None and not self._py_dirty and sc in (SC_INPUT, SC_OUTPUT):
            r = self.reflect()
            if r is not None:
                key = 'io_in' if sc == SC_INPUT else 'io_out'
                return {row[0]: (row[1], row[2]) for row in r[key]}
        out = {}
        for vid in self.interface():
            ptr, c = self.vars.get(vid, (None, None))
            if c != sc: continue
            d = self.decos.get(vid, {})
            if DEC_LOCATION in d: out[d[DEC_LOCATION][0]] = (vid, self.pointee(ptr)[1])
        return out

    def builtin_var(self, sc, builtin):
        """(variable, member index or None) of a builtin in the interface: a variable decorated with it, or a block member"""
        for vid in self.interface():
            ptr, c = self.vars.get(vid, (None, None))
            if c != sc: continue
            if self.decos.get(vid, {}).get(DEC_BUILTIN) == [builtin]: return vid, None
            t = self.pointee(ptr)[1]
            for x in self.ins:
                op = x[0] & 0xffff
                if op == OP_MEMBER_DECORATE and x[1] == t and x[3] == DEC_BUILTIN and x[4] == builtin: return vid, x[2]
                if op == OP_FUNCTION: break   # (the decorations are all before it)
        return None, None

    def entry_function(self): return self.entry[2]

    def first_function(self):   # the index of the first OpFunction: every declaration, name and decoration is before it
        for k, x in enumerate(self.ins):
            if x[0] & 0xffff == OP_FUNCTION: return k
        return len(self.ins)

    def function_range(self, fid):   # (index of OpFunction, index of OpFunctionEnd)
        return next((a, e) for a, e in self.functions() if self.ins[a][2] == fid)

    def functions(self):   # function_range of every function, in order, stepping from one's end to the next one's start
        ins, a = self.ins, self.first_function()
        while a < len(ins):
            if ins[a][0] & 0xffff != OP_FUNCTION: a += 1; continue   # (a line's end between two)
            e = ins.index(FUNCTION_END, a); yield a, e
            a = e + 1

    def uses(self):
        """id → [instruction indices that take it as an operand] (operand positions are not decoded: a literal equal to an id counts too, which only widens the search)"""
        u = {}
        for k, x in enumerate(self.ins):
            for v in x[1:]: u.setdefault(v, []).append(k)
        return u


def pool_ubo_textures(m, push_bank=None):
    """BindlessToArray lowers a dynamic guest UBO handle to min(2 * vec + (lane >> 1), 31). That table
    covers only 256 bytes. Recover the original vec4 and lane from that expression and read the handle
    at its actual address, even when it is in the high word. Leave every other descriptor form alone."""
    if m._cmod is not None and not (m.quick_flags() & (1 << 9)):
        return 0
    GLSL_UMIN = 38
    tables = {}
    for r in m.resources():
        match = re.fullmatch(r'([a-z]+)_t\w*?_cb(\d+)_([0-9A-F]+)', r['name'])
        if not match or r['desc'] != VK_COMBINED or r['count'] != 32 or r['dim']['dim'] == DIM_BUFFER:
            continue
        stage, slots, handle = match[1], int(match[2]), int(match[3], 16)
        bank, sampler_bank = slots & 0xffff, (slots >> 16) - 1
        if (not 3 <= bank <= 16 and bank != push_bank) or handle & 0x3fff:
            continue
        split = handle >> 28 == 1 and (sampler_bank in (2, push_bank) or 3 <= sampler_bank <= 16)
        if not (split or (handle == 0 and slots == bank)):
            continue
        tables[r['id']] = (stage, bank, sampler_bank if split else None, (handle >> 14) & 0x3fff)
    if not tables:
        return 0

    # Match the two operands of the original LDC, not just its clamped quotient. A constant-base
    # optimization and other index expressions need their own proof before they can be rewritten.
    ops = {x[2]: x for x in m.ins if (x[0] & 0xffff) in (OP_BITCAST, OP_EXT_INST, OP_IADD, OP_SHR_LOGICAL, OP_SHL_LOGICAL)}
    glsl = {x[1] for x in m.ins if (x[0] & 0xffff) == OP_EXT_INST_IMPORT and string_at(x, 2)[0] == 'GLSL.std.450'}
    def uncast(i):
        while i in ops and (ops[i][0] & 0xffff) == OP_BITCAST:
            i = ops[i][3]
        return i
    def ldc(index):
        clamp = ops.get(uncast(index), ())
        if len(clamp) != 7 or clamp[0] & 0xffff != OP_EXT_INST or clamp[3] not in glsl or clamp[4] != GLSL_UMIN or m.consts.get(clamp[6], (0, []))[1] != [31]:
            return None
        add = ops.get(uncast(clamp[5]), ())
        if len(add) != 5 or add[0] & 0xffff != OP_IADD:
            return None
        left, right = (ops.get(uncast(v), ()) for v in add[3:])
        if len(left) == len(right) == 5 and left[0] & 0xffff == OP_SHL_LOGICAL and right[0] & 0xffff == OP_SHR_LOGICAL and all(m.consts.get(x[4], (0, []))[1] == [1] for x in (left, right)):
            return left[3], right[3]
    uses = m.uses()
    def literal_reference(x, ident):
        op = x[0] & 0xffff
        # Type declarations cannot consume a descriptor pointer value. In particular,
        # the Workgroup storage class in OpTypePointer can look like a use of ID 4.
        return (OP_TYPE_VOID <= op <= OP_TYPE_POINTER
                or op in (OP_CONSTANT, OP_CAPABILITY, OP_EXTENSION, OP_NAME, OP_MEMBER_DECORATE, OP_EXECUTION_MODE)
                or (op == OP_EXT_INST and ident not in x[5:])
                or (op == OP_COMPOSITE_EXTRACT and x[3] != ident))
    loads = {}
    for var in tables:
        accesses = []
        for k in uses[var]:
            x = m.ins[k]
            op = x[0] & 0xffff
            if op in (OP_DECORATE, OP_VARIABLE, OP_ENTRY_POINT) or literal_reference(x, var):
                continue
            if op not in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) or len(x) != 5 or x[3] != var:
                break
            addr = ldc(x[4])
            readers = [m.ins[j] for j in uses[x[2]] if m.ins[j] is not x and (m.ins[j][0] & 0xffff) != OP_DECORATE and not literal_reference(m.ins[j], x[2])]
            if not addr or not readers or any(len(y) != 4 or y[0] & 0xffff != OP_LOAD or y[3] != x[2] for y in readers):
                break
            accesses.append((x, readers, addr))
        else:
            if accesses:
                loads[var] = accesses
    if not loads:
        return 0

    def ins(op, *args):
        return [(1 + len(args)) << 16 | op, *args]
    names, decs = [], []
    pools, cb = {}, {}
    uint = m.add_type(OP_TYPE_INT, 32, 0)
    f32 = m.add_type(OP_TYPE_FLOAT, 32)
    uptr = m.add_type(OP_TYPE_POINTER, SC_UNIFORM, f32)
    names_to_id = {r['name']: r['id'] for r in m.resources() if r['desc'] == VK_UNIFORM_BUFFER}
    next_binding = max(r['binding'] for r in m.resources()) + 1
    def declare(name, ptr, sc):
        nonlocal next_binding
        v = m.new_id()
        m._insert_decl(ins(OP_VARIABLE, ptr, v, sc))
        names.append(ins(OP_NAME, v, *lit_string(name)))
        decs.extend([ins(OP_DECORATE, v, DEC_SET, 0), ins(OP_DECORATE, v, DEC_BINDING, next_binding)])
        next_binding += 1
        if m.header[1] >= 0x10400:
            m.entry.append(v)
            m.entry[0] += 1 << 16
        return v
    block_ptr = None
    def buffer(stage, bank):
        nonlocal block_ptr
        name = f'{stage}_c{bank}'
        if name in names_to_id:
            return names_to_id[name]
        if name not in cb:
            # The original LDC may have been the only use of this bank. Declare the translator's standard
            # 64 KiB vec4 bank. Its descriptor reads the game's registered range.
            if block_ptr is None:
                vec = m.add_type(OP_TYPE_VECTOR, f32, 4)
                arr, block = m.new_id(), m.new_id()
                m._insert_decl(ins(OP_TYPE_ARRAY, arr, vec, m.add_const(uint, 4096)))
                m._insert_decl(ins(OP_TYPE_STRUCT, block, arr))
                decs.extend([ins(OP_DECORATE, arr, 6, 16), ins(OP_DECORATE, block, DEC_BLOCK), ins(OP_MEMBER_DECORATE, block, 0, 35, 0)])
                block_ptr = m.add_type(OP_TYPE_POINTER, SC_UNIFORM, block)
            cb[name] = declare(name, block_ptr, SC_UNIFORM)
        return cb[name]
    def pool(stage, ty):
        if ty not in pools:
            ptr = m.add_type(OP_TYPE_POINTER, SC_UNIFORM_CONSTANT, m.add_type(OP_TYPE_RUNTIME_ARRAY, ty))
            kind = 's' if m.op(ty) == OP_TYPE_SAMPLER else 't'
            pools[ty] = declare(f'{stage}_{kind}{ty}_cb0_40000000', ptr, SC_UNIFORM_CONSTANT)
        return pools[ty]
    zero, mask, shift = (m.add_const(uint, x) for x in (0, 0xfffff, 20))
    sampler = m.add_type(OP_TYPE_SAMPLER)
    removed, replace = set(loads), {}
    for var, accesses in loads.items():
        stage, bank, sbank, word = tables[var]
        combined, _ = m.strip_arrays(m.pointee(m.vars[var][0])[1])
        image = m.types[combined][2]
        for ac, readers, (vec, lane) in accesses:
            removed.add(ac[2])
            for reader in readers:
                block = []
                def emit(op, ty, *args):
                    ident = m.new_id()
                    block.append(ins(op, ty, ident, *args))
                    return ident
                def read(ubo, row, component):
                    ptr = emit(OP_ACCESS_CHAIN, uptr, ubo, zero, row, component)
                    return emit(OP_BITCAST, uint, emit(OP_LOAD, f32, ptr))
                h = read(buffer(stage, bank), vec, lane)
                if sbank is not None:
                    sh = read(buffer(stage, sbank), m.add_const(uint, word // 4), m.add_const(uint, word % 4))
                    h = emit(OP_BITWISE_OR, uint, h, sh)  # guest texture and sampler words are ORed before splitting
                def fetch(ty, index):
                    ptr = emit(OP_ACCESS_CHAIN, m.add_type(OP_TYPE_POINTER, SC_UNIFORM_CONSTANT, ty), pool(stage, ty), index)
                    return emit(OP_LOAD, ty, ptr)
                tex = fetch(image, emit(OP_BITWISE_AND, uint, h, mask))
                smp = fetch(sampler, emit(OP_SHR_LOGICAL, uint, h, shift))
                block.append(ins(OP_SAMPLED_IMAGE, combined, reader[2], tex, smp))
                replace[id(reader)] = block
    def keep(x):
        op = x[0] & 0xffff
        return not ((op in (OP_NAME, OP_DECORATE) and x[1] in removed) or
                    (op in (OP_VARIABLE, OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and x[2] in removed))
    if m.header[1] >= 0x10400:
        _, pos = string_at(m.entry, 3)
        m.entry[pos:] = [v for v in m.entry[pos:] if v not in removed]
        m.entry[0] = len(m.entry) << 16 | OP_ENTRY_POINT
    m.ins = [y for x in m.ins if keep(x) for y in replace.get(id(x), (x,))]
    i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff in (OP_DECORATE, OP_MEMBER_DECORATE) or 19 <= x[0] & 0xffff <= 39)
    m.ins[i:i] = names
    i = next(i for i, x in enumerate(m.ins) if 19 <= x[0] & 0xffff <= 39)
    m.ins[i:i] = decs
    i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff != OP_CAPABILITY)
    if 5302 not in m.caps: m.ins.insert(i, ins(OP_CAPABILITY, 5302))  # RuntimeDescriptorArray
    if 'SPV_EXT_descriptor_indexing' not in m.exts:
        i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff not in (OP_CAPABILITY, OP_EXTENSION))
        m.ins.insert(i, ins(OP_EXTENSION, *lit_string('SPV_EXT_descriptor_indexing')))
    m.index()
    return len(replace)


def nonuniform_arrays(m, readonly_buffers=()):
    """Mark a computed descriptor selection through to the pointer or image the consuming instruction uses."""
    cm = m._sync_cmod()
    if cm is not None:
        ro = list(readonly_buffers)
        arr = (ctypes.c_uint32 * len(ro))(*ro) if ro else None
        n = _FAST._nonuniform_arrays(cm, arr, len(ro))
        if n: m._invalidate_py()
        return n
    cap_for = {VK_SAMPLER: 5307, VK_COMBINED: 5307, VK_SAMPLED_IMAGE: 5307, VK_STORAGE_IMAGE: 5309,
               VK_UNIFORM_TEXEL: 5311, VK_STORAGE_TEXEL: 5312, VK_UNIFORM_BUFFER: 5306, VK_STORAGE_BUFFER: 5308}
    array_caps, origins = {}, {}
    stable = set(readonly_buffers)
    for r in m.resources():
        sc, ty = m.pointee(m.vars[r['id']][0])
        if r['desc'] == VK_UNIFORM_BUFFER:  # storage buffers require the builder's alias check
            stable.add(r['id'])
        cap = cap_for[r['desc']]
        if r['dim'] and r['dim']['dim'] == 6: cap = 5310  # InputAttachmentArrayNonUniformIndexing
        elif r['desc'] == VK_COMBINED and r['dim']['dim'] == DIM_BUFFER: cap = 5311
        origins[r['id']] = (cap, r['id'])
        while m.op(ty) in (OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY):
            array_caps[sc, ty] = cap
            ty = m.types[ty][2]
    if not array_caps and not any(x[0] & 0xffff in (OP_SELECT, OP_PHI) and m.op(x[1]) == OP_TYPE_POINTER for x in m.ins): return 0

    # A stable pointer includes its address: a varying subscript into a read-only buffer still varies.
    stable.update(v for v, (_, sc) in m.vars.items() if sc == SC_PUSH_CONSTANT)
    glsl = glsl_imports(m)
    uniform = set()
    chain_ops = (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_PTR_ACCESS_CHAIN, 70)  # OpInBoundsPtrAccessChain
    resources = (OP_TYPE_SAMPLER, OP_TYPE_IMAGE, OP_TYPE_SAMPLED_IMAGE)
    ptr_types = {v: ptr for v, (ptr, _) in m.vars.items()}
    # Phi inputs can be defined later in the module. Collect edges, then propagate to a fixed point.
    users = collections.defaultdict(list)
    parents, merges, varying_flow = {}, [], set()
    function = None
    indices, derived, caps = set(), set(), set()
    for x in m.ins:
        op = x[0] & 0xffff
        if op == OP_FUNCTION: function = x[2]
        elif op in (OP_BRANCH_CONDITIONAL, OP_SWITCH):
            if x[1] not in uniform: varying_flow.add(function)
        elif op in chain_ops:
            if x[3] in stable and all(i in uniform for i in x[4:]): stable.add(x[2])
            ptr_types[x[2]] = x[1]
            users[x[3]].append(x[2])
            parents[x[2]] = (x[3],)
            ptr = ptr_types.get(x[3])
            if ptr is None: continue
            sc, ty = m.pointee(ptr)
            subscripts = []
            for i in x[5:] if op in (OP_PTR_ACCESS_CHAIN, 70) else x[4:]:
                if (sc, ty) not in array_caps: break  # remaining indices address data inside one buffer
                subscripts.append(i)
                origins[x[2]] = (array_caps[sc, ty], x[3], *subscripts)
                if i not in uniform:
                    indices.add(i)
                    derived.add(x[2])
                    caps.add(array_caps[sc, ty])
                ty = m.types[ty][2]
        elif op in (OP_SELECT, OP_COPY_OBJECT, OP_PHI) and m.op(x[1]) == OP_TYPE_POINTER:
            ptr_types[x[2]] = x[1]
            parents[x[2]] = x[4:] if op == OP_SELECT else x[3::2] if op == OP_PHI else x[3:]
            if (op == OP_PHI or (op == OP_SELECT and x[3] not in uniform)) and len(set(parents[x[2]])) > 1:
                merges.append((x[2], function if op == OP_PHI else None))
            for v in parents[x[2]]:
                users[v].append(x[2])
            if op == OP_COPY_OBJECT and x[3] in stable: stable.add(x[2])
        elif op == OP_LOAD:
            if m.op(x[1]) in resources: users[x[3]].append(x[2])
            elif x[3] in stable and len(x) == 4: uniform.add(x[2])
        elif op in (OP_IMAGE, OP_IMAGE_TEXEL_POINTER, OP_SAMPLED_IMAGE) or (op == OP_COPY_OBJECT and m.op(x[1]) in resources):
            users[x[3]].append(x[2])
            if op == OP_SAMPLED_IMAGE: users[x[4]].append(x[2])
        elif 41 <= op <= 46 or 48 <= op <= 52:  # ordinary and specialization constants
            uniform.add(x[2])
        elif op == OP_COMPOSITE_EXTRACT:
            if x[3] in uniform: uniform.add(x[2])  # remaining operands are literal component indices
        elif op == OP_EXT_INST and x[3] in glsl and 37 <= x[4] <= 45:  # min, max, clamp
            if all(i in uniform for i in x[5:]): uniform.add(x[2])
        elif op in (77, 80, OP_COPY_OBJECT, OP_BITCAST) or 109 <= op <= 116 or 126 <= op <= 152 or 154 <= op <= 191 or 194 <= op <= 205:
            # Vector extraction/construction, conversions, arithmetic, comparisons, select and bit operations.
            if all(i in uniform for i in x[3:]): uniform.add(x[2])
    # Trace the descriptor selected by each incoming pointer, ignoring offsets within a buffer.
    # A phi can take a back edge. Stop at already visited pointers or a descriptor subscript.
    for merge, phi_function in merges:
        if phi_function is not None and phi_function not in varying_flow: continue
        choices, seen, pending = set(), set(), list(parents[merge])
        while pending:
            v = pending.pop()
            if v in seen: continue
            seen.add(v)
            if v in origins: choices.add(origins[v])
            else: pending.extend(parents.get(v, ()))
        if len(choices) > 1:
            derived.add(merge)
            caps.update(choice[0] for choice in choices)
    if not caps: return 0
    todo = list(derived)
    while todo:
        for v in users.get(todo.pop(), ()):
            if v not in derived:
                derived.add(v)
                todo.append(v)
    marked = sorted(v for v in indices | derived if DEC_NON_UNIFORM not in m.decos.get(v, {}))
    caps = sorted((caps | {5301}) - set(m.caps))
    i = next(i for i, x in enumerate(m.ins) if x[0] & 0xffff != OP_CAPABILITY)
    m.ins[i:i] = [[2 << 16 | OP_CAPABILITY, c] for c in caps]
    if m.header[1] < 0x10500 and 'SPV_EXT_descriptor_indexing' not in m.exts:
        ext = lit_string('SPV_EXT_descriptor_indexing')
        m.ins.insert(i + len(caps), [(1 + len(ext)) << 16 | OP_EXTENSION, *ext])
    i = next(i for i, x in enumerate(m.ins) if 19 <= x[0] & 0xffff <= 39)
    m.ins[i:i] = [[3 << 16 | OP_DECORATE, v, DEC_NON_UNIFORM] for v in marked]
    m.index()
    return len(marked)


def defined_id(x):
    """The result id of an instruction with a result type (or a type / label), else None: [opcode, type, result, ...] for most"""
    op = x[0] & 0xffff
    if 19 <= op <= 39 or op in (OP_LABEL, OP_EXT_INST_IMPORT): return x[1]
    if op in (OP_LOAD, OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COMPOSITE_EXTRACT, OP_COPY_OBJECT, OP_BITCAST, OP_VARIABLE, OP_CONSTANT, OP_CONSTANT_COMPOSITE): return x[2]
    return None


def first_block_insert_point(m, fid):
    """The index in m.ins right after the entry function's first label and its OpVariable declarations"""
    a, _ = m.function_range(fid)
    k = next(k for k in range(a, len(m.ins)) if m.ins[k][0] & 0xffff == OP_LABEL) + 1
    while m.ins[k][0] & 0xffff == OP_VARIABLE: k += 1
    return k


def vec4_const(m, f32, vals):
    vt = m.add_type(OP_TYPE_VECTOR, f32, 4)
    ids = [m.add_const(f32, struct.unpack('<I', struct.pack('<f', v))[0]) for v in vals]
    for i, x in enumerate(m.ins):
        if x[0] & 0xffff == OP_CONSTANT_COMPOSITE and x[1] == vt and x[3:] == ids: return x[2]
    c = m.new_id(); m._insert_decl([7 << 16 | OP_CONSTANT_COMPOSITE, vt, c, *ids])
    return c


def init_outputs(m, extra_locations=()):
    """Vertex outputs start as (0, 0, 0, 1) before the body runs, as an unwritten component reads on the hardware (dmsh_build.py vs_init); extra_locations get new
    vec4 outputs holding that value, for paired pixel shaders that read what this shader does not write (vs_pad). → the locations added"""
    cm = m._sync_cmod()
    if cm is not None:
        ex = list(extra_locations)
        ex_arr = (ctypes.c_uint32 * len(ex))(*ex) if ex else None
        cap = max(len(ex), 1)
        out = (ctypes.c_uint32 * cap)()
        n = _FAST._init_outputs(cm, ex_arr, len(ex), out, cap)
        m._invalidate_py()
        return [out[i] for i in range(min(n, cap))]
    outs = m.io(SC_OUTPUT)
    f32 = m.find_type(OP_TYPE_FLOAT, 32)
    if f32 is None: return []
    one = vec4_const(m, f32, (0.0, 0.0, 0.0, 1.0))
    vt = m.find_type(OP_TYPE_VECTOR, f32, 4)
    added = []
    for loc in sorted(set(extra_locations) - set(outs)):
        ptr = m.add_type(OP_TYPE_POINTER, SC_OUTPUT, vt)
        v = m.new_id(); m._insert_decl([4 << 16 | OP_VARIABLE, ptr, v, SC_OUTPUT]); m.vars[v] = (ptr, SC_OUTPUT)
        at = next(k for k, y in enumerate(m.ins) if y[0] & 0xffff == OP_DECORATE)
        m.ins.insert(at, [4 << 16 | OP_DECORATE, v, DEC_LOCATION, loc]); m.decos[v] = {DEC_LOCATION: [loc]}
        name = lit_string(f'dm_pad{loc}'); m.ins.insert(at, [(2 + len(name)) << 16 | OP_NAME, v, *name])
        ep = m.entry; ep.append(v); ep[0] = len(ep) << 16 | OP_ENTRY_POINT
        outs[loc] = (v, vt); added.append(loc)
    k = first_block_insert_point(m, m.entry_function())
    stores = [[3 << 16 | OP_STORE, v, one] for loc, (v, t) in sorted(outs.items()) if t == vt]
    m.ins[k:k] = stores
    return added


def gl_depth(m, spec_id):
    """The GL depth convention (near = -w, NVN's default) under a specialization constant: z' = fma(z, 0.5, w * 0.5) of the position output, selected when the bool
    constant spec_id is true (default false: z as translated, NVN's near = 0), before every return of the entry function or before every vertex a geometry shader emits
    (dmsh_build.py vs_depth, the same arithmetic; there it is a second entry point). → True when the module writes a position"""
    cm = m._sync_cmod()
    if cm is not None:
        r = _FAST._gl_depth(cm, spec_id)
        if r: m._invalidate_py()
        return bool(r)
    pos, member = m.builtin_var(SC_OUTPUT, BUILTIN_POSITION)
    if pos is None: return False
    f32 = m.find_type(OP_TYPE_FLOAT, 32); vt = m.find_type(OP_TYPE_VECTOR, f32, 4)
    pvec = m.add_type(OP_TYPE_POINTER, SC_OUTPUT, vt)
    half = m.add_const(f32, 0x3f000000)
    i32 = m.find_type(OP_TYPE_INT, 32, 1) or m.add_type(OP_TYPE_INT, 32, 1)
    midx = m.add_const(i32, member) if member is not None else None
    glsl = ensure_glsl(m)
    boolean = m.add_type(OP_TYPE_BOOL)
    spec = m.new_id(); m._insert_decl([3 << 16 | OP_SPEC_CONSTANT_FALSE, boolean, spec])
    at = next(k for k, y in enumerate(m.ins) if y[0] & 0xffff == OP_DECORATE)
    m.ins.insert(at, [4 << 16 | OP_DECORATE, spec, DEC_SPEC_ID, spec_id]); m.decos[spec] = {DEC_SPEC_ID: [spec_id]}
    name = lit_string('dm_gl_depth'); m.ins.insert(next(k for k, y in enumerate(m.ins) if y[0] & 0xffff in (OP_NAME, OP_DECORATE)), [(2 + len(name)) << 16 | OP_NAME, spec, *name])
    a, e = m.function_range(m.entry_function())
    stop = (OP_EMIT_VERTEX, OP_EMIT_STREAM_VERTEX) if m.model == 'gs' else (OP_RETURN, OP_RETURN_VALUE)
    out, n = [], 0
    for k, x in enumerate(m.ins):
        if a < k < e and x[0] & 0xffff in stop:
            p = pos
            if midx is not None: p = m.new_id(); out.append([5 << 16 | OP_ACCESS_CHAIN, pvec, p, pos, midx])
            v, z, w, wh, z2, z3, v2 = (m.new_id() for _ in range(7))
            out += [[4 << 16 | OP_LOAD, vt, v, p], [5 << 16 | OP_COMPOSITE_EXTRACT, f32, z, v, 2], [5 << 16 | OP_COMPOSITE_EXTRACT, f32, w, v, 3],
                    [5 << 16 | OP_FMUL, f32, wh, w, half], [8 << 16 | OP_EXT_INST, f32, z2, glsl, 50, z, half, wh],   # GLSL.std.450 50: Fma
                    [6 << 16 | OP_SELECT, f32, z3, spec, z2, z], [6 << 16 | OP_COMPOSITE_INSERT, vt, v2, z3, v, 2], [3 << 16 | OP_STORE, p, v2]]
            n += 1
        out.append(x)
    m.ins = out
    return n > 0


def value_uses(m, want):
    """id → [(instruction, operand position)] of the ids in want, for the instructions of function bodies whose operands are ids at known positions"""
    u = {}
    for x in m.ins:
        if want.isdisjoint(x): continue
        op = x[0] & 0xffff
        if op in (OP_LOAD,): ids = [(3, x[3])]
        elif op == OP_STORE: ids = [(1, x[1]), (2, x[2])]
        elif op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN): ids = [(p, x[p]) for p in range(3, len(x))]
        elif op == OP_COMPOSITE_EXTRACT: ids = [(3, x[3])]
        elif op in (OP_COPY_OBJECT, OP_BITCAST): ids = [(3, x[3])]
        elif op == OP_ENTRY_POINT or op == OP_NAME or op == OP_DECORATE or op == OP_MEMBER_DECORATE: continue
        else: ids = [(p, x[p]) for p in range(1, len(x))]   # conservative: every word may be an id
        for p, v in ids:
            if v in want: u.setdefault(v, []).append((x, p))
    return u


def input_values(m, ptrs):
    """ptrs and every id a value read through them reaches by access chains, loads, copies, component reads and stores to a local: the ids integer_only_inputs asks about"""
    flow = [x for x in m.ins if x[0] & 0xffff in (OP_LOAD, OP_STORE, OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COMPOSITE_EXTRACT, OP_COPY_OBJECT)]
    want, n = set(ptrs), -1
    while n != len(want):   # (a loop's load can come before the store it reads)
        n = len(want)
        for x in flow:
            if x[0] & 0xffff == OP_STORE:
                if x[2] in want: want.add(x[1])
            elif x[3] in want: want.add(x[2])
    return want


def integer_only_inputs(m):
    """Vertex inputs declared float that the shader only uses as integer bits (dmsh_build.py int_inputs, here on the SPIR-V): every value loaded from the input, whole or
    by component, is only bit-cast to an integer type, copied, or stored to a function variable whose loads are such values in turn. → {location: 'uint'}"""
    cm = m._sync_cmod()
    if cm is not None:
        buf = (ctypes.c_uint32 * 64)()
        n = _FAST._integer_only_inputs(cm, buf, 64)
        return {str(buf[i]): 'uint' for i in range(n)}
    inputs = {loc: (var, t) for loc, (var, t) in m.io(SC_INPUT).items() if not m.int_type(m.scalar_of(t))}
    if not inputs: return {}
    u = value_uses(m, input_values(m, [var for var, _ in inputs.values()]))
    def int_bits(val, seen):
        if val in seen: return True
        seen.add(val)
        users = u.get(val, [])
        if not users: return False
        for x, p in users:
            op = x[0] & 0xffff
            if op == OP_BITCAST and m.int_type(m.scalar_of(x[1])): continue
            if op in (OP_COPY_OBJECT, OP_COMPOSITE_EXTRACT) and p == 3:
                if not int_bits(x[2], seen): return False
                continue
            if op == OP_STORE and p == 2:   # into a local: its loads must be integer uses too
                var = x[1]
                if m.vars.get(var, (0, None))[1] != SC_FUNCTION: return False
                loads = [y[2] for y, q in u.get(var, []) if y[0] & 0xffff == OP_LOAD and q == 3]
                if any(y[0] & 0xffff not in (OP_LOAD, OP_STORE) for y, _ in u.get(var, [])): return False
                if not all(int_bits(l, seen) for l in loads): return False
                continue
            return False
        return True
    out = {}
    for loc, (var, t) in inputs.items():
        vals, ok = [], True
        for x, p in u.get(var, []):
            op = x[0] & 0xffff
            if op == OP_LOAD and p == 3: vals.append(x[2])
            elif op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and p == 3:
                for y, q in u.get(x[2], []):
                    if y[0] & 0xffff == OP_LOAD and q == 3: vals.append(y[2])
                    else: ok = False
            else: ok = False
        if ok and vals and all(int_bits(v, set()) for v in vals): out[str(loc)] = 'uint'
    int_bits = None   # the function holds itself: without this the whole module stays until a collection, and the build's workers run none during a batch
    return out


def int_outputs(m):
    """Colour outputs (fragment Output locations) some store writes from integer bits (a bit cast of an integer value, whole or through an access chain)"""
    if m._cmod is not None and not m._py_dirty:
        r = m.reflect()
        if r is not None: return set(r['int_outputs'])
    ptrs = {var: loc for loc, (var, _) in m.io(SC_OUTPUT).items()}
    ptrs.update([(x[2], ptrs[x[3]]) for x in m.ins if x[0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and x[3] in ptrs])
    bits = {x[2] for x in m.ins if x[0] & 0xffff == OP_BITCAST}   # the translator bit-casts only between integers and floats
    return {ptrs[x[1]] for x in m.ins if x[0] & 0xffff == OP_STORE and x[1] in ptrs and x[2] in bits}


def functions_named(m):
    if m._cmod is not None and not m._py_dirty:
        r = m.reflect()
        if r is not None: return {name: fid for name, fid in r['fn_names']}
    return {m.names.get(m.ins[a][2], ''): m.ins[a][2] for a, _ in m.functions()}


def glsl_imports(m):
    return {x[1] for x in m.ins[:m.first_function()] if x[0] & 0xffff == OP_EXT_INST_IMPORT and string_at(x, 2)[0] == 'GLSL.std.450'}


def ensure_glsl(m):
    """The GLSL.std.450 import's id, added before OpMemoryModel when the module has none"""
    for x in m.ins:
        if x[0] & 0xffff == OP_EXT_INST_IMPORT and string_at(x, 2)[0] == 'GLSL.std.450': return x[1]
    i = m.new_id(); s = lit_string('GLSL.std.450')
    at = next(k for k, x in enumerate(m.ins) if x[0] & 0xffff == 14)   # OpMemoryModel
    m.ins.insert(at, [(2 + len(s)) << 16 | OP_EXT_INST_IMPORT, i, *s])
    return i


SUBGROUP_OPS = set(range(333, 367)) | {4421, 4422, 4428, 4429, 4430, 4432}   # OpGroupNonUniform*, the KHR ballot / vote instructions
SUBGROUP_BUILTINS = {36, 37, 40, 41, 4416, 4417, 4418, 4419, 4420}   # SubgroupSize, NumSubgroups, SubgroupId, SubgroupLocalInvocationId, the lane masks
CAP_SUBGROUP = {61, 62, 63, 64, 65, 66, 67, 68, 4423, 4431}
CAP_FLOAT64, CAP_INTERLOCK = 10, {5363, 5372, 5378}
OP_TYPE_FLOAT64_WIDTH = 64
INTERLOCK_OPS, INTERLOCK_MODES = {5364, 5365}, {5366, 5367, 5368, 5369, 5370, 5371}   # Begin / EndInvocationInterlockEXT; the interlock execution modes


def subgroup_used(m):
    if m._cmod is not None and not m._py_dirty:
        r = m.reflect()
        if r is not None: return bool(r['subgroup'])
    if not SUBGROUP_OPS.isdisjoint({x[0] & 0xffff for x in m.ins}) or any(d.get(DEC_BUILTIN, [None])[0] in SUBGROUP_BUILTINS for d in m.decos.values()): return True
    return any(x[0] & 0xffff == OP_MEMBER_DECORATE and x[3] == DEC_BUILTIN and x[4] in SUBGROUP_BUILTINS for x in m.ins[:m.first_function()])


def wide_image_atomics(m):
    """Fold the translator's discarded Rg32ui reduction marker into a single R64ui atomic.
    The two unsigned operations encode low and high halves. Their bounds check stays in place.
    Only the marked variables change type, even when another image shares the original type."""
    if m._cmod is not None and not (m.quick_flags() & (1 << 2)):
        return 0
    images = {i for i, x in m.types.items() if x[0] & 0xffff == OP_TYPE_IMAGE and x[7:9] == [2, 35] and m.int_type(x[2]) == (32, 0)}
    if not images: return 0
    candidates = {v: m.pointee(p)[1] for v, (p, sc) in m.vars.items() if sc == SC_UNIFORM_CONSTANT and m.pointee(p)[1] in images}
    pairs = {}
    for i, x in enumerate(m.ins):
        if x[0] & 0xffff != OP_IMAGE_TEXEL_POINTER or x[3] not in candidates: continue
        a, b = m.ins[i+1:i+3]
        if (a[0] & 0xffff not in (237, 239) or len(a) != 7 or a[:2] != b[:2] or a[3:6] != b[3:6] or
                a[3] != x[2] or m.int_type(a[1]) != (32, 0)):
            raise ValueError('unpaired wide image atomic')
        pairs[x[2]] = (x, a, b)
    if not pairs: return 0
    targets = {x[3] for x, _, _ in pairs.values()}
    # Reject other uses of the image, pointer or either discarded result. A size query
    # through OpLoad is the translator's guard. Counting includes each result definition.
    refs = collections.Counter()
    body = False
    for x in m.ins:
        if x[0] & 0xffff == OP_FUNCTION: body = True
        if not body: continue
        refs.update(maybe_ids(x))
    queries = collections.Counter(x[3] for x in m.ins if x[0] & 0xffff == 104)  # OpImageQuerySize
    allowed = collections.Counter(x[3] for x, _, _ in pairs.values())
    for x in m.ins:
        if x[0] & 0xffff == OP_LOAD and x[3] in targets:
            if refs[x[2]] != 1 + queries[x[2]]: raise ValueError('mixed use of wide atomic image')
            allowed[x[3]] += 1
    if any(refs[v] != allowed[v] for v in targets): raise ValueError('indirect use of wide atomic image')
    if any(refs[x[2]] != 3 or refs[a[2]] != 1 or refs[b[2]] != 1 for x, a, b in pairs.values()):
        raise ValueError('wide reduction pointer or result reused')

    u64 = m.add_type(OP_TYPE_INT, 64, 0)
    ptr = m.add_type(OP_TYPE_POINTER, 11, u64)  # Image
    changed = {}
    for v in sorted(targets):
        image = m.types[candidates[v]]
        t = m.add_type(OP_TYPE_IMAGE, u64, *image[3:8], 40)  # R64ui
        changed[v] = (t, m.add_type(OP_TYPE_POINTER, SC_UNIFORM_CONSTANT, t))
    vec = m.add_type(OP_TYPE_VECTOR, m.find_type(OP_TYPE_INT, 32, 0), 2)
    # Move just the changed globals behind their new type declarations.
    out, globals_ = [], []
    for x in m.ins:
        op = x[0] & 0xffff
        if op == OP_VARIABLE and x[2] in targets:
            x[1] = changed[x[2]][1]
            globals_.append(x)
            continue
        if op == OP_FUNCTION and globals_:
            out.extend(globals_)
            globals_.clear()
        if op == OP_LOAD and x[3] in targets: x[1] = changed[x[3]][0]
        if op == OP_IMAGE_TEXEL_POINTER and x[2] in pairs:
            _, a, b = pairs[x[2]]
            x[1] = ptr
            words, value = m.new_id(), m.new_id()
            out.extend([x, [5 << 16 | 80, vec, words, a[6], b[6]], [4 << 16 | OP_BITCAST, u64, value, words],
                        [a[0], u64, a[2], *a[3:6], value]])
        elif op not in (237, 239) or x[3] not in pairs: out.append(x)
    out[:0] = [[2 << 16 | OP_CAPABILITY, c] for c in (11, 12, 5016) if c not in m.caps]
    ext = 'SPV_EXT_shader_image_int64'
    if ext not in m.exts:
        words = lit_string(ext)
        out.insert(next(i for i, x in enumerate(out) if x[0] & 0xffff != OP_CAPABILITY), [(1 + len(words)) << 16 | OP_EXTENSION, *words])
    m.ins = out
    m.index()
    return len(pairs)


def strip_unused_caps(m):
    """Capabilities the translator declares in every module whatever it uses (its host answers say the device has them), dropped where nothing needs them, so a module asks the device
    only for what it uses: Float64 without a 64-bit float type (the phone has no shaderFloat64; a shader that used doubles was already lowered, Program.cs softfloat64), fragment shader
    interlock without an interlock instruction (with its extension and modes), the subgroup capabilities without a subgroup instruction or builtin. → names of those dropped"""
    cm = m._sync_cmod()
    if cm is not None:
        buf = (ctypes.c_uint32 * 32)()
        n = _FAST._strip_unused_caps(cm, buf, 32)
        if n: m._invalidate_py()
        return sorted(CAPS.get(buf[i], str(buf[i])) for i in range(min(n, 32)))
    drop = set()
    if not any(x[0] & 0xffff == OP_TYPE_FLOAT and x[2] == 64 for x in m.types.values()): drop.add(CAP_FLOAT64)
    if not m.had(*INTERLOCK_OPS): drop |= CAP_INTERLOCK
    if not (m.had(*SUBGROUP_OPS) or subgroup_used(m)): drop |= CAP_SUBGROUP
    drop &= set(m.caps)
    keep, f = [], m.first_function()
    for x in m.ins[:f]:
        op = x[0] & 0xffff
        if op == OP_CAPABILITY and x[1] in drop: continue
        if op == OP_EXTENSION and drop & CAP_INTERLOCK and string_at(x, 1)[0] == 'SPV_EXT_fragment_shader_interlock': continue
        if op == OP_EXECUTION_MODE and drop & CAP_INTERLOCK and x[2] in INTERLOCK_MODES: continue
        keep.append(x)
    m.ins[:f] = keep; m.index()
    return sorted(CAPS.get(c, str(c)) for c in drop)


GLSL_PRECISE = {37: 79, 40: 80, 43: 81}   # GLSL.std.450 FMin / FMax / FClamp → NMin / NMax / NClamp


def precise_minmax(m):
    """min, max and clamp with Maxwell's NaN results: FMNMX returns the other operand of a NaN and saturation gives 0, which GLSL.std.450's NMin / NMax / NClamp
    define and FMin / FMax / FClamp leave to the device (dmsh_build.py precise, the same rule for Metal's fast:: functions). → instructions rewritten"""
    cm = m._sync_cmod()
    if cm is not None:
        n = _FAST._precise_minmax(cm)
        if n: m._invalidate_py()
        return n
    if not m.had(OP_EXT_INST): return 0
    glsl = glsl_imports(m)
    n = 0
    for x in m.ins:
        if x[0] & 0xffff == OP_EXT_INST and x[4] in GLSL_PRECISE and x[3] in glsl and m.op(x[1]) != OP_TYPE_INT and m.op(m.scalar_of(x[1])) == OP_TYPE_FLOAT:
            x[4] = GLSL_PRECISE[x[4]]; n += 1
    return n


def const_int(m, ident):
    c = m.consts.get(ident)
    return c[1][0] if c and m.int_type(c[0]) else None


def block_rows(m, vid):
    """The 16-byte rows of a uniform block declared as vec4[n] (the translator's constant buffers) that the shader reads: (sorted byte offsets of rows read at
    constant indices, whether any index is computed), from the access chains on the variable"""
    cm = m._sync_cmod()
    if cm is not None:
        dyn = ctypes.c_int(0)
        buf = (ctypes.c_uint32 * 256)()
        n = _FAST._block_rows(cm, vid, buf, 256, ctypes.byref(dyn))
        if n > 256:
            buf = (ctypes.c_uint32 * n)()
            n = _FAST._block_rows(cm, vid, buf, n, ctypes.byref(dyn))
        return [buf[i] for i in range(n)], bool(dyn.value)
    rows, dyn = set(), False
    for x in m.ins:
        if x[0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and x[3] == vid:
            if len(x) < 6: dyn = True; continue
            r = const_int(m, x[5])
            if r is None: dyn = True
            else: rows.add(r * 16 + (4 * const_int(m, x[6]) if len(x) > 6 and const_int(m, x[6]) is not None else 0))
        elif x[0] & 0xffff == OP_LOAD and x[3] == vid: dyn = True   # the whole block
    return sorted(rows), dyn


CAP_READ_WITHOUT_FORMAT, CAP_WRITE_WITHOUT_FORMAT = 55, 56


def formatless_storage_caps(m):
    """The capabilities a read or write of a storage image declared with format Unknown needs, which the translator leaves out (its images take the format of the answer
    table, and without an answer it declares none). → names of those added (the device features shaderStorageImageRead / WriteWithoutFormat)"""
    cm = m._sync_cmod()
    if cm is not None:
        buf = (ctypes.c_uint32 * 4)()
        n = _FAST._formatless_storage_caps(cm, buf, 4)
        if n: m._invalidate_py()
        return sorted(CAPS[buf[i]] for i in range(min(n, 4)))
    imgs = {i for i, x in m.types.items() if x[0] & 0xffff == OP_TYPE_IMAGE and x[7] == 2 and x[8] == 0}   # sampled 2 = storage, format 0 = Unknown
    if not imgs: return []
    typed = {}
    for x in m.ins:
        if x[0] & 0xffff == OP_LOAD and x[1] in imgs: typed[x[2]] = True
    need = set()
    for x in m.ins:
        op = x[0] & 0xffff
        if op == OP_IMAGE_READ and x[3] in typed: need.add(CAP_READ_WITHOUT_FORMAT)
        elif op == OP_IMAGE_WRITE and x[1] in typed: need.add(CAP_WRITE_WITHOUT_FORMAT)
    need -= set(m.caps)
    if not need: return []
    at = max(k for k, y in enumerate(m.ins) if y[0] & 0xffff == OP_CAPABILITY) + 1
    for c in sorted(need): m.ins.insert(at, [2 << 16 | OP_CAPABILITY, c])
    m.index()
    return sorted(CAPS[c] for c in need)


def maybe_ids(x):
    """The words of a function-body instruction that may be ids (the literal operands of the instructions whose literals could pass for an id left out; others whole)"""
    op = x[0] & 0xffff
    if op == OP_EXT_INST: return [x[1], x[3]] + x[5:]
    if op == OP_COMPOSITE_EXTRACT: return x[1:4]
    if op in (OP_COMPOSITE_INSERT, 79): return x[1:5]   # 79: OpVectorShuffle
    if op == 251: return [x[1]] + x[2:3] + x[4::2]   # OpSwitch: selector, default, the targets after each literal
    mask_at = {87: 5, 88: 5, 91: 5, 92: 5, 95: 5, 98: 5, 89: 6, 90: 6, 93: 6, 94: 6, 96: 6, 97: 6, 99: 4}.get(op)   # image sample / fetch / gather / read / write: the image operands mask
    if mask_at is not None and len(x) > mask_at: return x[1:mask_at] + x[mask_at + 1:]
    return x[1:]


SC_PRIVATE = 6
BUILTIN_VIEWPORT_MASK_NV = 5253
CAP_VIEWPORT_MASK_NV, CAP_VIEWPORT_INDEX_LAYER = 5255, 5254


def private_viewport_mask(m):
    """A geometry shader whose passthrough Ryujinx emulates (Program.cs gs_passthrough false: the device has no SPV_NV_geometry_shader_passthrough) keeps NVN's viewport mask
    output (0x3a0) for one use: it emits the primitive only when the mask is not 0 (EmitterContext.PrepareForReturn; a cull, as the hardware sends a primitive with an empty mask
    to no viewport). Without SPV_NV_viewport_array2 (Adreno) the ViewportMaskNV output becomes a Private variable of the same type: the cull stays, the mask leaves the
    shader. What is lost is the routing of a primitive to the viewports the mask names (a single-viewport draw sees no difference). → True when rewritten"""
    cm = m._sync_cmod()
    if cm is not None:
        if not (m.quick_flags() & (1 << 8)): return False
        r = _FAST._private_viewport_mask(cm)
        if r >= 0:
            if r: m._invalidate_py()
            return bool(r)
    var = next((v for v, d in m.decos.items() if d.get(DEC_BUILTIN) == [BUILTIN_VIEWPORT_MASK_NV] and m.vars.get(v, (0, None))[1] == SC_OUTPUT), None)
    if var is None: return False
    ptr, _ = m.vars[var]; t = m.pointee(ptr)[1]
    pptr = m.add_type(OP_TYPE_POINTER, SC_PRIVATE, t)
    chains, in_fn = [], False   # access chains on the variable; any other use in a function body but a load or store is not the shape this rewrite knows
    for x in m.ins:
        op = x[0] & 0xffff
        in_fn = (in_fn or op == OP_FUNCTION) and op != OP_FUNCTION_END
        if op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and x[3] == var:
            if m.pointee(x[1])[0] != SC_OUTPUT: raise ValueError('viewport mask access chain not in Output')
            chains.append(x)
        elif in_fn and var in maybe_ids(x) and op not in (OP_LOAD, OP_STORE): raise ValueError(f'viewport mask used by opcode {op}')
    twins = {}   # Output pointer type of a chain → its Private twin (added after the scan: add_type inserts into m.ins)
    for x in chains:
        if x[1] not in twins: twins[x[1]] = m.add_type(OP_TYPE_POINTER, SC_PRIVATE, m.pointee(x[1])[1])
        x[1] = twins[x[1]]
    keep = []
    for x in m.ins:
        op = x[0] & 0xffff
        if op == OP_DECORATE and x[1] == var: continue
        if op == OP_VARIABLE and x[2] == var: continue   # declared again below, after its new pointer type
        if op == OP_ENTRY_POINT and m.header[1] < 0x10400:   # before SPIR-V 1.4 the interface lists only Input / Output variables (the translator writes 1.3)
            _, k = string_at(x, 3)
            x = x[:k] + [v for v in x[k:] if v != var]; x[0] = len(x) << 16 | OP_ENTRY_POINT
        keep.append(x)
    m.ins = keep; m._insert_decl([4 << 16 | OP_VARIABLE, pptr, var, SC_PRIVATE]); m.index()
    if not any(d.get(DEC_BUILTIN) == [BUILTIN_VIEWPORT_MASK_NV] for d in m.decos.values()) and \
            not any(x[0] & 0xffff == OP_MEMBER_DECORATE and x[3] == DEC_BUILTIN and x[4] == BUILTIN_VIEWPORT_MASK_NV for x in m.ins):
        layer = CAP_VIEWPORT_INDEX_LAYER in m.caps
        m.ins = [x for x in m.ins if not (x[0] & 0xffff == OP_CAPABILITY and x[1] == CAP_VIEWPORT_MASK_NV) and
                 not (x[0] & 0xffff == OP_EXTENSION and not layer and string_at(x, 1)[0] == 'SPV_NV_viewport_array2')]
        m.index()
    return True


OP_CONSTANT_TRUE, OP_CONSTANT_FALSE, OP_SPEC_CONSTANT, OP_CONSTANT_NULL = 41, 42, 50, 46
OP_IEQUAL, OP_FORD_EQUAL, OP_FUNORD_NOT_EQUAL, OP_FORD_LESS, OP_FORD_GREATER, OP_FORD_LESS_EQUAL, OP_FORD_GREATER_EQUAL = 170, 180, 183, 184, 186, 188, 190
OP_SELECTION_MERGE, OP_BRANCH_CONDITIONAL, OP_KILL = 247, 250, 252
DEC_INDEX = 32


def _float_vec(m, t):
    """(component count, float32 type) of a float scalar or vector type, else None"""
    s = m.scalar_of(t)
    if m.op(s) != OP_TYPE_FLOAT or m.types[s][2] != 32: return None
    return (m.types[t][3] if m.op(t) == OP_TYPE_VECTOR else 1), s


def const_written_outputs(m):
    """Colour outputs (locations) every store to which, whole or by component, writes a constant: a clear drawn into an integer target writes 0 that way
    (dmsh_build.py fs_uint's second rule). → the locations, empty unless every output written is such"""
    if m._cmod is not None and not m._py_dirty:
        r = m.reflect()
        if r is not None: return set(r['const_outputs'])
    consts = {x[2] for x in m.ins if x[0] & 0xffff in (OP_CONSTANT, OP_CONSTANT_COMPOSITE, OP_CONSTANT_NULL)}
    outs = m.io(SC_OUTPUT); ptrs = {}
    for loc, (var, _) in outs.items(): ptrs[var] = loc
    for x in m.ins:
        if x[0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and x[3] in ptrs: ptrs[x[2]] = ptrs[x[3]]
    stored = {}
    for x in m.ins:
        if x[0] & 0xffff == OP_STORE and x[1] in ptrs: stored.setdefault(ptrs[x[1]], []).append(x[2] in consts)
    return set(stored) if stored and all(all(v) for v in stored.values()) else set()


def retype_outputs(m, locs):
    """The fragment outputs at locs, declared float, retyped to the unsigned integer vector of the same width: every store bit-casts its value, every load bit-casts back
    (dmsh_build.py fs_uint: the same bits, nothing converted). An integer attachment takes only an integer output (Vulkan: the numeric class must match). → locations retyped"""
    cm = m._sync_cmod()
    if cm is not None:
        ls = list(locs)
        if not ls: return []
        in_arr = (ctypes.c_uint32 * len(ls))(*ls)
        out_arr = (ctypes.c_uint32 * len(ls))()
        n = _FAST._retype_outputs(cm, in_arr, len(ls), out_arr, len(ls))
        if n >= 0:
            if n: m._invalidate_py()
            return [out_arr[i] for i in range(min(n, len(ls)))]
    outs = m.io(SC_OUTPUT); u32 = m.add_type(OP_TYPE_INT, 32, 0)
    want = {}
    for loc in sorted(locs):
        if loc not in outs: continue
        var, t = outs[loc]; fv = _float_vec(m, t)
        if fv: want[var] = (loc, t, fv[0])
    if not want: return []
    def utype(n): return u32 if n == 1 else m.add_type(OP_TYPE_VECTOR, u32, n)
    newptr = {var: m.add_type(OP_TYPE_POINTER, SC_OUTPUT, utype(n)) for var, (_, _, n) in want.items()}
    ptr_of = {var: (t, utype(n)) for var, (_, t, n) in want.items()}   # pointer id → (float value type, uint value type)
    chains = []
    for x in m.ins:
        if x[0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and x[3] in ptr_of:
            et = m.pointee(x[1])[1]; fv = _float_vec(m, et)
            if not fv: raise ValueError('colour output access chain to a non-float')
            chains.append((x, et, fv[0]))
    for x, et, n in chains:
        ptr_of[x[2]] = (et, utype(n)); x[1] = m.add_type(OP_TYPE_POINTER, SC_OUTPUT, utype(n))
    out, in_fn = [], False
    for x in m.ins:
        op = x[0] & 0xffff
        in_fn = (in_fn or op == OP_FUNCTION) and op != OP_FUNCTION_END
        if op == OP_VARIABLE and x[2] in want: continue   # declared again below, after its new pointer type
        if op == OP_STORE and x[1] in ptr_of:
            v = m.new_id(); out.append([4 << 16 | OP_BITCAST, ptr_of[x[1]][1], v, x[2]]); out.append([3 << 16 | OP_STORE, x[1], v, *x[3:]]); continue
        if op == OP_LOAD and x[3] in ptr_of:
            v = m.new_id(); out.append([x[0], ptr_of[x[3]][1], v, *x[3:]]); out.append([4 << 16 | OP_BITCAST, x[1], x[2], v]); continue
        if op in (OP_STORE, OP_LOAD) or op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN): out.append(x); continue
        if in_fn and any(v in ptr_of for v in maybe_ids(x)):
            raise ValueError(f'colour output used by opcode {op}')
        out.append(x)
    m.ins = out
    for var in want: m._insert_decl([4 << 16 | OP_VARIABLE, newptr[var], var, SC_OUTPUT])
    m.index()
    return sorted(loc for loc, _, _ in want.values())


DEC_FLAT = 14
DEC_PER_PRIMITIVE, CAP_MESH_SHADING = 5271, 5283   # PerPrimitiveEXT, MeshShadingEXT (SPV_EXT_mesh_shader)


def per_primitive_inputs(m, locs):
    """The inputs of a pixel shader that a mesh program writes per primitive (shader_split.py mesh_facts: the flat inputs of the mesh's pixel shader): Vulkan matches a
    PerPrimitiveEXT mesh output only with an input decorated the same, so each such input gets PerPrimitiveEXT, and the module the capability and extension. For a shared shader
    decorate only the native mesh copy. A decorated module cannot run in a vertex pipeline. → the locations decorated"""
    cm = m._sync_cmod()
    if cm is not None:
        ls = list(locs)
        if not ls: return []
        in_arr = (ctypes.c_uint32 * len(ls))(*ls)
        out_arr = (ctypes.c_uint32 * len(ls))()
        n = _FAST._per_primitive_inputs(cm, in_arr, len(ls), out_arr, len(ls))
        if n: m._invalidate_py()
        return [out_arr[i] for i in range(min(n, len(ls)))]
    ins = m.io(SC_INPUT)
    done = sorted(l for l in locs if l in ins)
    if not done: return []
    at = next(k for k, y in enumerate(m.ins) if y[0] & 0xffff == OP_DECORATE)
    for l in done: m.ins.insert(at, [3 << 16 | OP_DECORATE, ins[l][0], DEC_PER_PRIMITIVE])
    if CAP_MESH_SHADING not in m.caps:
        k = max(k for k, y in enumerate(m.ins) if y[0] & 0xffff == OP_CAPABILITY)
        m.ins.insert(k + 1, [2 << 16 | OP_CAPABILITY, CAP_MESH_SHADING])
    if 'SPV_EXT_mesh_shader' not in m.exts:
        k = max(k for k, y in enumerate(m.ins) if y[0] & 0xffff in (OP_CAPABILITY, OP_EXTENSION))
        e = lit_string('SPV_EXT_mesh_shader'); m.ins.insert(k + 1, [(1 + len(e)) << 16 | OP_EXTENSION, *e])
    if m.header[1] < 0x10400:   # the extension needs SPIR-V 1.4, whose entry point lists every global variable it uses, not only Input / Output: all of them are listed
        m.header[1] = 0x10400
        have = set(m.interface())
        glob = [x[2] for x in m.ins if x[0] & 0xffff == OP_VARIABLE and x[3] != SC_FUNCTION and x[2] not in have]
        k = m.ins.index(m.entry)
        m.ins[k] = m.entry + glob; m.ins[k][0] = len(m.ins[k]) << 16 | OP_ENTRY_POINT
        m.index(); buffer_block_to_storage(m)
    m.index()
    return done


OP_PTR_ACCESS_CHAIN, DEC_BLOCK_ = 67, 2


def buffer_block_to_storage(m):
    """SPIR-V 1.4 has no BufferBlock: a Uniform-class block decorated BufferBlock (this translator's storage buffers) becomes a StorageBuffer-class Block, and every pointer
    into it (its variables, the access chains from them) gets a StorageBuffer pointer type of the same pointee. → the number of blocks rewritten"""
    blocks = {x[1] for x in m.ins if x[0] & 0xffff == OP_DECORATE and x[2] == DEC_BUFFER_BLOCK}
    if not blocks: return 0
    def sb_ptr(uptr):   # the StorageBuffer pointer of a Uniform pointer type's pointee, declared right after it (a global variable may use it)
        t = m.types[uptr][3]
        i = m.find_type(OP_TYPE_POINTER, SC_STORAGE_BUFFER, t)
        if i is not None: return i
        i = m.new_id(); x = [4 << 16 | OP_TYPE_POINTER, i, SC_STORAGE_BUFFER, t]
        m.ins.insert(m.ins.index(m.types[uptr]) + 1, x); m.types[i] = x
        return i
    def elem(t):   # an array of blocks (a descriptor array): its element
        while m.op(t) in (OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY): t = m.types[t][2]
        return t
    ptrs = {i: sb_ptr(i) for i, x in list(m.types.items()) if x[0] & 0xffff == OP_TYPE_POINTER and x[2] == SC_UNIFORM and elem(x[3]) in blocks}
    sb = set()
    for x in list(m.ins):   # a copy: sb_ptr may insert a pointer type
        op = x[0] & 0xffff
        if op == OP_DECORATE and x[1] in blocks and x[2] == DEC_BUFFER_BLOCK: x[2] = DEC_BLOCK_
        elif op == OP_VARIABLE and x[1] in ptrs and x[3] == SC_UNIFORM: x[1] = ptrs[x[1]]; x[3] = SC_STORAGE_BUFFER; sb.add(x[2])
        elif op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_PTR_ACCESS_CHAIN, OP_COPY_OBJECT) and x[3] in sb:
            x[1] = sb_ptr(x[1]); sb.add(x[2])
    m.index()
    return len(blocks)


def dual_source(m):
    """Dual-source blending (dmsh_build.py fs_dual): NVN's SRC1 factors read output 1 as target 0's second source; Vulkan reads it only from Location 0 Index 1. For a shader
    writing exactly colours 0 and 1: output 1 moved to Location 0, Index 1. → True when rewritten"""
    cm = m._sync_cmod()
    if cm is not None:
        r = _FAST._dual_source(cm)
        if r: m._invalidate_py()
        return bool(r)
    outs = m.io(SC_OUTPUT)
    if sorted(outs) != [0, 1]: return False
    var = outs[1][0]
    for k, x in enumerate(m.ins):
        if x[0] & 0xffff == OP_DECORATE and x[1] == var and x[2] == DEC_LOCATION:
            x[3] = 0; m.ins.insert(k + 1, [4 << 16 | OP_DECORATE, var, DEC_INDEX, 1]); break
    m.index()
    return True


ALPHA_CMP = {2: OP_FORD_LESS, 3: OP_FORD_EQUAL, 4: OP_FORD_LESS_EQUAL, 5: OP_FORD_GREATER, 6: OP_FUNORD_NOT_EQUAL, 7: OP_FORD_GREATER_EQUAL}   # NVN_ALPHA_FUNC_* → comparison of alpha with the reference


def alpha_test(m, spec_id):
    """NVN's alpha test (ColorStateSetAlphaTest / SetAlphaRef; dmsh_alpha.py on Metal): colour 0's alpha compared with a reference before blending, the fragment dropped when the
    comparison fails. The function is a uint specialization constant spec_id (NVN_ALPHA_FUNC_*: 1 never, 2 less … 7 gequal, 8 always; default 0 = no test, which the driver
    folds away), part of the pipeline as the colour state is; the reference is per draw, the float bits of the support buffer's word 0 (Ryujinx's unused alpha_test field), so a
    reference that changes every draw (a dissolve) keeps the pipeline. The test runs before every return of the entry function. → True when added (a float vec4 colour 0 and
    the support buffer present)"""
    cm = m._sync_cmod()
    if cm is not None:
        r = _FAST._alpha_test(cm, spec_id)
        if r: m._invalidate_py()
        return bool(r)
    outs = m.io(SC_OUTPUT)
    if 0 not in outs: return False
    c0, t = outs[0]; fv = _float_vec(m, t)
    if not fv or fv[0] != 4: return False
    f32 = fv[1]
    sb = next((v for v, (p, sc) in m.vars.items() if sc == SC_UNIFORM and m.names.get(v) == 'support_buffer'), None)
    if sb is None: return False
    st = m.pointee(m.vars[sb][0])[1]
    if m.op(st) != OP_TYPE_STRUCT or m.int_type(m.types[st][2]) != (32, 0): return False
    u32 = m.types[st][2]; i32 = m.find_type(OP_TYPE_INT, 32, 1) or m.add_type(OP_TYPE_INT, 32, 1)
    boolean = m.add_type(OP_TYPE_BOOL); pu = m.add_type(OP_TYPE_POINTER, SC_UNIFORM, u32)
    zero = m.add_const(i32, 0)
    fconst = {n: m.add_const(u32, n) for n in [1] + list(ALPHA_CMP)}
    spec = m.new_id(); m._insert_decl([4 << 16 | OP_SPEC_CONSTANT, u32, spec, 0])
    t_ = next((x[2] for x in m.ins if x[0] & 0xffff == OP_CONSTANT_TRUE and x[1] == boolean), None)
    if t_ is None: t_ = m.new_id(); m._insert_decl([3 << 16 | OP_CONSTANT_TRUE, boolean, t_])
    f_ = next((x[2] for x in m.ins if x[0] & 0xffff == OP_CONSTANT_FALSE and x[1] == boolean), None)
    if f_ is None: f_ = m.new_id(); m._insert_decl([3 << 16 | OP_CONSTANT_FALSE, boolean, f_])
    at = next(k for k, y in enumerate(m.ins) if y[0] & 0xffff == OP_DECORATE)
    m.ins.insert(at, [4 << 16 | OP_DECORATE, spec, DEC_SPEC_ID, spec_id])
    name = lit_string('dm_alpha_func'); m.ins.insert(next(k for k, y in enumerate(m.ins) if y[0] & 0xffff in (OP_NAME, OP_DECORATE)), [(2 + len(name)) << 16 | OP_NAME, spec, *name])
    vt = t; a, e = m.function_range(m.entry_function()); out, n = [], 0
    for k, x in enumerate(m.ins):
        if a < k < e and x[0] & 0xffff == OP_RETURN:
            col, al, pw, rw, ref = (m.new_id() for _ in range(5))
            out += [[4 << 16 | OP_LOAD, vt, col, c0], [5 << 16 | OP_COMPOSITE_EXTRACT, f32, al, col, 3],
                    [5 << 16 | OP_ACCESS_CHAIN, pu, pw, sb, zero], [4 << 16 | OP_LOAD, u32, rw, pw], [4 << 16 | OP_BITCAST, f32, ref, rw]]
            res = t_   # an unknown function (0, 8 always) passes
            for fn in [1] + list(ALPHA_CMP):
                is_fn, cmp_, r2 = m.new_id(), m.new_id(), m.new_id()
                out.append([5 << 16 | OP_IEQUAL, boolean, is_fn, spec, fconst[fn]])
                if fn == 1: cmp_ = f_
                else: out.append([5 << 16 | ALPHA_CMP[fn], boolean, cmp_, al, ref])
                out.append([6 << 16 | OP_SELECT, boolean, r2, is_fn, cmp_, res]); res = r2
            ok, kill = m.new_id(), m.new_id()
            out += [[3 << 16 | OP_SELECTION_MERGE, ok, 0], [4 << 16 | OP_BRANCH_CONDITIONAL, res, ok, kill],
                    [2 << 16 | OP_LABEL, kill], [1 << 16 | OP_KILL], [2 << 16 | OP_LABEL, ok]]
            n += 1
        out.append(x)
    m.ins = out; m.index()
    return n > 0


OP_FUNCTION_PARAMETER, OP_FUNCTION_CALL = 55, 57
OP_IADD, OP_ISUB, OP_IMUL, OP_SHR_LOGICAL, OP_SHR_ARITH, OP_SHL_LOGICAL, OP_BITWISE_OR, OP_BITWISE_XOR, OP_BITWISE_AND = 128, 130, 132, 194, 195, 196, 197, 198, 199
OP_CONTROL_BARRIER, OP_GROUP_NON_UNIFORM_SHUFFLE = 224, 345
SC_WORKGROUP, SCOPE_SUBGROUP, SEM_ACQ_REL_WORKGROUP = 4, 3, 0x8 | 0x100
BUILTIN_SUBGROUP_SIZE, BUILTIN_SUBGROUP_ID, BUILTIN_SUBGROUP_LOCAL_INVOCATION_ID = 36, 40, 41
CAP_GROUP_NON_UNIFORM, EXEC_MODE_LOCAL_SIZE = 61, 17
VN_OPS = {OP_IADD, OP_ISUB, OP_IMUL, OP_SHR_LOGICAL, OP_SHR_ARITH, OP_SHL_LOGICAL, OP_BITWISE_OR, OP_BITWISE_XOR, OP_BITWISE_AND}


def input_builtin(m, builtin, ty):
    """The Input variable of a builtin (a plain variable), added with its decoration and in the entry point's interface when the module has none → its id"""
    v, member = m.builtin_var(SC_INPUT, builtin)
    if v is not None and member is None: return v
    p = m.add_type(OP_TYPE_POINTER, SC_INPUT, ty); v = m.new_id()
    m._insert_decl([4 << 16 | OP_VARIABLE, p, v, SC_INPUT])
    at = next(k for k, x in enumerate(m.ins) if x[0] & 0xffff in (OP_DECORATE, OP_MEMBER_DECORATE) or OP_TYPE_VOID <= x[0] & 0xffff <= OP_TYPE_POINTER)
    m.ins.insert(at, [4 << 16 | OP_DECORATE, v, DEC_BUILTIN, builtin])
    k = next(k for k, x in enumerate(m.ins) if x[0] & 0xffff == OP_ENTRY_POINT)
    m.ins[k] = m.ins[k] + [v]; m.ins[k][0] = len(m.ins[k]) << 16 | OP_ENTRY_POINT
    m.index()
    return v


def workgroup_bytes(m):
    """Bytes of the module's Workgroup variables (arrays of 32-bit scalars or vectors, as the translator declares them); None for another type"""
    n = 0
    for vid, (ptr, sc) in m.vars.items():
        if sc != SC_WORKGROUP: continue
        t, count = m.strip_arrays(m.pointee(ptr)[1])
        comps = m.types[t][3] if m.op(t) == OP_TYPE_VECTOR else 1
        s = m.scalar_of(t)
        if m.op(s) not in (OP_TYPE_INT, OP_TYPE_FLOAT) or m.types[s][2] != 32 or not count: return None
        n += 4 * comps * count
    return n


class BlockValues:
    """Value numbers within a block of the translator's code, which keeps its registers in Function variables: a load of a variable numbers as the value last stored to it in
    the block, or as (variable, version) with a version that every store and every call taking it as an argument moves; bit casts and copies keep their operand's number;
    integer arithmetic numbers by its operation and operands' numbers, a load of an Input variable (or of a constant index into one) by the variable. Two values with one
    number hold the same bits in every lane. see(x) before x is passed on; block()
    at each label; function() at each OpFunction"""
    def __init__(self, m): self.m = m; self.inptr = {}; self.function()
    def function(self): self.fvars, self.fbase, self.ver, self.stored, self.vn = set(), {}, {}, {}, {}
    def block(self): self.stored = {}
    def __call__(self, i): return self.vn.get(i, i)
    def key_of_var(self, p):   # the number of what a load of Function variable p would give here
        b = self.fbase.get(p, p)
        return self(self.stored[p]) if p in self.stored else ('ld', b, self.ver.get(b, 0))
    def bump(self, p):
        b = self.fbase.get(p, p); self.ver[b] = self.ver.get(b, 0) + 1; self.stored.pop(b, None)
    def see(self, x):
        m, op = self.m, x[0] & 0xffff
        if op == OP_FUNCTION: self.function()
        elif op == OP_LABEL: self.block()
        elif (op == OP_VARIABLE and len(x) > 3 and x[3] == SC_FUNCTION) or (op == OP_FUNCTION_PARAMETER and m.op(x[1]) == OP_TYPE_POINTER and m.types[x[1]][2] == SC_FUNCTION):
            self.fvars.add(x[2])   # a local variable, or the translator's pointer argument (written only through a store here or by a call)
        elif op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and (x[3] in self.fvars or x[3] in self.fbase): self.fbase[x[2]] = self.fbase.get(x[3], x[3])
        elif op == OP_STORE and (x[1] in self.fvars or x[1] in self.fbase):
            self.bump(x[1])
            if x[1] in self.fvars: self.stored[x[1]] = x[2]
        elif op == OP_LOAD and x[3] in self.fvars: self.vn[x[2]] = self.key_of_var(x[3])
        elif op == OP_LOAD and (x[3] in self.inptr or m.vars.get(x[3], (0, 0))[1] == SC_INPUT): self.vn[x[2]] = ('in', self.inptr.get(x[3], x[3]))
        elif op in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and m.vars.get(x[3], (0, 0))[1] == SC_INPUT and all(i in m.consts for i in x[4:]): self.inptr[x[2]] = (x[3], *x[4:])
        elif op in (OP_BITCAST, OP_COPY_OBJECT): self.vn[x[2]] = self(x[3])
        elif op in VN_OPS: self.vn[x[2]] = (op, self(x[3]), self(x[4]))
        elif op == OP_FUNCTION_CALL:
            for p in x[4:]:
                if p in self.fvars or p in self.fbase: self.bump(p)

OP_LINES = (8, 317)   # OpLine, OpNoLine
KEPT_MIN = 3   # exchanges of one value from which it gets a row of its own (_kept_values)


def _kept_values(m, want, exch):
    """The values a compute module shuffles in KEPT_MIN or more places: direct shuffles (counted once a block, where one store serves them all) and calls of a one-block
    function that does nothing but shuffle one of its arguments (the translator's warp shuffle helper, called once a lane number by a shader that gathers a whole
    subgroup). want: ids of the shuffle instructions, exch: the functions that exchange. → ([value id, most used first], {function: position of the shuffled argument},
    the function that follows a value's bit casts and copies back)"""
    scalar = lambda t: m.op(t) in (OP_TYPE_INT, OP_TYPE_FLOAT) and m.types[t][2] == 32
    ty, src, body, params, shuf, plain, fn = {}, {}, set(), {}, {}, {}, None
    for x in m.ins[m.first_function():]:
        op = x[0] & 0xffff
        if op == OP_FUNCTION: fn, blk = x[2], None; params[fn], shuf[fn], plain[fn] = [], [], 0; continue
        if op == OP_LABEL: blk = x[1]; plain[fn] += 1; continue
        if op in NO_RESULT_OPS or op in OP_LINES: continue
        ty[x[2]] = x[1]
        if op == OP_FUNCTION_PARAMETER: params[fn].append(x[2]); continue
        body.add(x[2])
        if op in (OP_BITCAST, OP_COPY_OBJECT): src[x[2]] = x[3]
        elif op == OP_FUNCTION_CALL and x[3] in exch: plain[fn] = 99   # (not a function of one shuffle)
        elif id(x) in want: shuf[fn].append((blk, x))
        if set(m.decos.get(x[2], ())) - {0}: plain[fn] = 99   # (its copies would need the decorations; RelaxedPrecision, 0, is only a hint)
    def root(i):
        while i in src and scalar(ty.get(src[i], 0)): i = src[i]
        return i
    helpers = {f: params[f].index(root(l[0][1][4])) for f, l in shuf.items() if len(l) == 1 and plain[f] == 1 and root(l[0][1][4]) in params[f]}
    n = {}
    for f, l in shuf.items():
        for v in {(b, root(x[4])) for b, x in l}: n[v[1]] = n.get(v[1], 0) + 1
    for x in m.ins:
        if x[0] & 0xffff == OP_FUNCTION_CALL and x[3] in helpers: v = root(x[4 + helpers[x[3]]]); n[v] = n.get(v, 0) + 1
    return sorted((v for v, c in n.items() if c >= KEPT_MIN and v in body), key=lambda v: -n[v]), helpers, root


def shuffle_lds(m, shared_max, keep=False):
    """The 32-bit subgroup shuffles of a compute module through workgroup memory (the library's DMSH_VK_MOD_SHUFFLE_LDS module, for drivers without an arbitrary-index
    shuffle instruction): each lane stores the value at its slot of its subgroup's row (SubgroupId * SubgroupSize + lane), a subgroup barrier, the slot of the lane asked
    for is read. Turnip has no such instruction: ir3 makes each OpGroupNonUniformShuffle a loop of rotates, one pass per distinct (index - lane) in the subgroup, up to 24
    for the translator's LDSM / MOVM gathers (agl's upscaler network on Donkey Kong Bananza: 389 loops, 10.7 ms a dispatch on the Adreno 840 against 2.0 ms this way);
    Qualcomm's driver shuffles natively and is faster with its base module (1.7 ms against 1.9). Two rows alternate, so a store comes after the other row's reads only
    with the barrier of the exchange between them; an exchange of the value a row still holds in the same block reads it without a store or barrier (LDSM's four reads of
    one address, MOVM's two); the last exchange before the block ends or another function is called gets a trailing barrier. The module is rewritten in place.
    → bytes of workgroup memory added (0: not a compute module with such shuffles, or over shared_max with them; the module is then unchanged)

    keep (DMSH_VK_MOD_SHUFFLE_ROWS): a value exchanged in many places (_kept_values) is stored once, right after it is made, in a row of its own that nothing else writes:
    a barrier (a loop's last reads), the store, a barrier; its exchanges, in any block, are then plain reads, and the calls of a helper that shuffles it go to a copy of the
    helper that reads its row. Ocarina of Time's e855420a39e60874 gathers four values from 32 lanes one call at a time: its 380 barriers become 132.
    0 also when no value qualifies"""
    if m.model != 'cs': return 0
    if m._cmod is not None and not (m.quick_flags() & (1 << 5)): return 0
    shuf = [x for x in m.ins if x[0] & 0xffff == OP_GROUP_NON_UNIFORM_SHUFFLE and m.op(x[1]) in (OP_TYPE_INT, OP_TYPE_FLOAT) and m.types[x[1]][2] == 32
            and m.consts.get(x[3], (0, [0]))[1] == [SCOPE_SUBGROUP]]
    ls = next((x[1:4] for x in m.modes if x[0] == EXEC_MODE_LOCAL_SIZE), None)   # (m.modes: the entry point's, without its id)
    used = workgroup_bytes(m)
    if not shuf or ls is None or used is None: return 0
    words = -(-ls[0] * ls[1] * ls[2] // 128) * 128   # a row: SubgroupId * SubgroupSize + lane, subgroups of up to 128 lanes
    if used + 8 * words > shared_max: return 0
    want = {id(x) for x in shuf}
    calls, cur = {}, None   # functions that exchange, themselves or through a call: a call of one ends the caller's run of exchanges
    for x in m.ins:
        op = x[0] & 0xffff
        if op == OP_FUNCTION: cur = x[2]; calls[cur] = [False, set()]
        elif op == OP_GROUP_NON_UNIFORM_SHUFFLE and id(x) in want: calls[cur][0] = True
        elif op == OP_FUNCTION_CALL: calls[cur][1].add(x[3])
    exch = {f for f, (h, _) in calls.items() if h}
    while True:
        more = {f for f, (_, c) in calls.items() if f not in exch and c & exch}
        if not more: break
        exch |= more
    kept, helpers, root = _kept_values(m, want, exch) if keep else ([], {}, None)
    kept = {v: 2 + k for k, v in enumerate(kept[:(shared_max - used) // (4 * words) - 2])}   # value → its row
    if keep and not kept: return 0
    nrows = 2 + len(kept)
    u32 = m.add_type(OP_TYPE_INT, 32, 0)
    arr = m.add_type(OP_TYPE_ARRAY, u32, m.add_const(u32, nrows * words))
    p_arr = m.add_type(OP_TYPE_POINTER, SC_WORKGROUP, arr); p_u = m.add_type(OP_TYPE_POINTER, SC_WORKGROUP, u32)
    xs = m.new_id(); m._insert_decl([4 << 16 | OP_VARIABLE, p_arr, xs, SC_WORKGROUP])
    if m.header[1] >= 0x10400:   # include the new Workgroup variable in the entry point
        m.entry.append(xs)
        m.entry[0] = len(m.entry) << 16 | OP_ENTRY_POINT
    row_off = [None, *(m.add_const(u32, r * words) for r in range(1, nrows))]; C = {v: m.add_const(u32, v) for v in (SCOPE_SUBGROUP, SEM_ACQ_REL_WORKGROUP)}
    sgid, sgsz, sgl = (input_builtin(m, b, u32) for b in (BUILTIN_SUBGROUP_ID, BUILTIN_SUBGROUP_SIZE, BUILTIN_SUBGROUP_LOCAL_INVOCATION_ID))
    if CAP_GROUP_NON_UNIFORM not in m.caps:
        at = max(k for k, x in enumerate(m.ins) if x[0] & 0xffff == OP_CAPABILITY); m.ins.insert(at + 1, [2 << 16 | OP_CAPABILITY, CAP_GROUP_NON_UNIFORM])
    nm = lit_string('dm_shuffle_rows'); m.ins.insert(next(k for k, y in enumerate(m.ins) if y[0] & 0xffff in (OP_NAME, OP_DECORATE)), [(2 + len(nm)) << 16 | OP_NAME, xs, *nm])
    barrier = [4 << 16 | OP_CONTROL_BARRIER, C[SCOPE_SUBGROUP], C[SCOPE_SUBGROUP], C[SEM_ACQ_REL_WORKGROUP]]
    m.index()
    boolean = m.add_type(OP_TYPE_BOOL)
    out, trail = [], []   # trail: positions in out after an exchange's read that take a barrier
    V = BlockValues(m)
    rows, dirty, last = [None, None], [False, False], None   # the value each row holds in this block, rows read since the last barrier, the last exchange's read
    def close():   # the block ends or a function that exchanges runs: the last exchange gets a trailing barrier, and the rows' contents count as unknown after it
        nonlocal rows, dirty, last
        if last is not None: trail.append(last)
        rows, dirty, last = [None, None], [False, False], None
    def em(op, ty, *ops):
        r = m.new_id(); out.append([(3 + len(ops)) << 16 | op, ty, r, *ops]); return r
    def subgroup_word(var):
        # Reused subgroup inputs can be signed. Load their declared type before unsigned index arithmetic.
        ty = m.pointee(m.vars[var][0])[1]
        word = em(OP_LOAD, ty, var)
        return word if ty == u32 else em(OP_BITCAST, u32, word)
    def place():   # → SubgroupSize, the first slot of the subgroup, the lane
        size = subgroup_word(sgsz)
        return size, em(OP_IMUL, u32, subgroup_word(sgid), size), subgroup_word(sgl)
    def store(base, lane, ty, v):
        w = v if ty == u32 else em(OP_BITCAST, u32, v)
        out.append([3 << 16 | OP_STORE, em(OP_ACCESS_CHAIN, p_u, xs, em(OP_IADD, u32, base, lane)), w])
        out.append(list(barrier))
    def fetch(x, base, size, lane):
        # A shuffle can discard its result after computing an invalid source (e.g. lane - delta).
        # Keep the unconditional LDS read within this subgroup even on those lanes.
        source = em(OP_SELECT, u32, em(OP_ULESS_THAN, boolean, x[5], size), x[5], lane)
        r = em(OP_LOAD, u32, em(OP_ACCESS_CHAIN, p_u, xs, em(OP_IADD, u32, base, source)))
        out.append([4 << 16 | (OP_COPY_OBJECT if x[1] == u32 else OP_BITCAST), x[1], x[2], r])
    def fetch_kept(x, row):
        size, sg, lane = place(); fetch(x, em(OP_IADD, u32, sg, row_off[row]), size, lane)
    fresh, copies = [], {}   # kept values made since the last store of one (a block's phis come first); (helper, row) → its copy
    for x in m.ins:
        op = x[0] & 0xffff
        if fresh and op != OP_PHI and op not in OP_LINES:   # (before anything reads them; the barrier orders every earlier read, a loop's last turn's included)
            out.append(list(barrier)); dirty, last = [False, False], None
            for ty, v in fresh: _, sg, lane = place(); store(em(OP_IADD, u32, sg, row_off[kept[v]]), lane, ty, v)
            fresh = []
        row = kept.get(root(x[4 + helpers[x[3]]])) if op == OP_FUNCTION_CALL and x[3] in helpers else None
        if row is not None: x = [*x[:3], copies.setdefault((x[3], row), m.new_id()), *x[4:]]
        if op in (OP_LABEL, OP_FUNCTION_END) or (op == OP_FUNCTION_CALL and x[3] in exch): close()
        V.see(x)
        if kept and op not in NO_RESULT_OPS and op not in (OP_LABEL, OP_FUNCTION, *OP_LINES) and len(x) > 2 and x[2] in kept: fresh.append((x[1], x[2]))
        if op != OP_GROUP_NON_UNIFORM_SHUFFLE or id(x) not in want: out.append(x); continue
        if kept and root(x[4]) in kept: fetch_kept(x, kept[root(x[4])]); continue
        key = V(x[4])   # (a value number: the same in two shuffles of this block only when every lane's value is the same)
        row = next((r for r in (0, 1) if rows[r] == key), None)
        size, sg, lane = place()
        if row is None:   # store into a row nothing has read since the last barrier
            clean = [r for r in (0, 1) if not dirty[r]]
            if not clean: trail.append(last); clean = [0, 1]
            row = next((r for r in clean if rows[r] is None), clean[0])
            base = sg if row == 0 else em(OP_IADD, u32, sg, row_off[1])
            store(base, lane, x[1], x[4])
            rows[row] = key; dirty = [False, False]   # the barrier orders every earlier read
        else: base = sg if row == 0 else em(OP_IADD, u32, sg, row_off[1])
        dirty[row] = True
        fetch(x, base, size, lane)
        last = len(out)
    for (f, row), new in copies.items():
        a, e = m.function_range(f); remap = {f: new}
        for x in m.ins[a:e + 1]:
            op, y = x[0] & 0xffff, list(x)
            if op in OP_LINES: continue
            _clone_remap(y, remap)
            at = 1 if op == OP_LABEL else 2 if op not in NO_RESULT_OPS else 0
            if at: remap.setdefault(y[at], m.new_id()); y[at] = remap[y[at]]
            if id(x) in want: fetch_kept(y, row)
            else: out.append(y)
    for k in sorted(set(trail), reverse=True): out.insert(k, list(barrier))
    m.ins = out; m.index()
    return 4 * nrows * words


HMMA_NAME = 'dmsh_hmma16816_f16'
HMMA_KEEP = 2   # converted A/B tiles hmma_lds keeps between the calls of a block (see hmma_lds)
OP_MEMORY_BARRIER, OP_COMPOSITE_CONSTRUCT, OP_TYPE_FUNCTION_ = 225, 80, 33
OP_VECTOR_SHUFFLE, OP_ATOMIC_COMPARE_EXCHANGE, OP_LOOP_MERGE, OP_SELECTION_MERGE, OP_BRANCH, OP_BRANCH_CONDITIONAL, OP_SWITCH = 79, 230, 246, 247, 249, 250, 251
GLSL_FMA, GLSL_PACK_HALF_2X16, GLSL_UNPACK_HALF_2X16 = 50, 58, 62
# Instructions with no result id, so their ids start at operand 1: OpImageWrite (99) was missing, and a promoted load's use as its image or coordinate was
# not rewritten (promote_locals left 'ID … has not been defined': Orbitals' 189 compute shaders writing a buffer image at a coordinate kept in a local), and
# its coordinate was taken for an instruction's result. The others with id operands: OpCopyMemory (63), OpCopyMemorySized (64), the geometry stream
# instructions (218..221), OpAtomicStore (228), OpEmitMeshTasksEXT (5294), OpSetMeshOutputsEXT (5295)
NO_RESULT_OPS = {OP_STORE, OP_CONTROL_BARRIER, OP_MEMORY_BARRIER, OP_RETURN, OP_RETURN_VALUE, 246, 247, 249, 250, 251, 252, OP_FUNCTION_END,
                 63, 64, OP_IMAGE_WRITE, 218, 219, 220, 221, 228, 5294, 5295}


_ZERO_BODY_OPS = frozenset((0, OP_FUNCTION_END, OP_LABEL, 252, OP_RETURN, 255, 317, 4416, 5364, 5365, 5380))
_IMG_MASK5_OPS = frozenset((87, 88, 91, 92, 95, 98, 305, 306, 309, 310, 313, 320))
_IMG_MASK6_OPS = frozenset((89, 90, 93, 94, 96, 97, 307, 308, 311, 312, 314, 315))
_GROUP_OP_LIT_6 = frozenset((*range(264, 272), 342))
_GROUP_OP_LIT_67 = frozenset(range(349, 365))
_ALL_ID_NORES_OPS = frozenset((OP_CONTROL_BARRIER, OP_MEMORY_BARRIER, 228, 260, 319, 5294, 5295))
_ALL_ID_RES_OPS = frozenset((
    OP_IMAGE_TEXEL_POINTER, OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, 67, 70,
    77, 78, 80, OP_COPY_OBJECT, 84,
    OP_SAMPLED_IMAGE, *range(100, 108), 316,
    *range(109, 123), OP_BITCAST,
    *range(126, 153),
    *range(154, 192),
    *range(194, 206),
    *range(207, 216),
    227, *range(229, 243), 318,
    259, 261, 262, 263, 321,
    *range(333, 342), *range(343, 349), 365, 366,
    *range(400, 404),
    4421, 4422, 4428, 4429, 4430, 4432,
    5110, 5111, 5614, 5615, 6035,
))
_DCE_PURE_OPS = frozenset((
    OP_COPY_OBJECT, OP_BITCAST, *range(77, 85), *range(109, 120),
    *range(121, 192), *range(194, 207), OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN,
))
_DECORATE_OPS = frozenset((OP_DECORATE, OP_MEMBER_DECORATE, 332, 5632, 5633))
_GLOBAL_VAL_OPS = frozenset((1, *range(41, 47), *range(48, 53), OP_VARIABLE))


def _parse_mem_access_slots(x, pos, include_scope_ids, out):
    if pos >= len(x): return pos
    mask = x[pos]; pos += 1
    if mask & ~0x3f: return -1
    if mask & 0x02:
        if pos >= len(x): return -1
        pos += 1
    if mask & 0x08:
        if pos >= len(x): return -1
        if include_scope_ids: out.append(pos)
        pos += 1
    if mask & 0x10:
        if pos >= len(x): return -1
        if include_scope_ids: out.append(pos)
        pos += 1
    return pos


def _parse_image_operand_slots(x, pos, out):
    if pos >= len(x): return True
    mask = x[pos]; pos += 1
    if mask & ~0x17fff: return False
    for bit, cnt in ((0x0001, 1), (0x0002, 1), (0x0004, 2), (0x0008, 1), (0x0010, 1),
                     (0x0020, 1), (0x0040, 1), (0x0080, 1), (0x0100, 1), (0x0200, 1), (0x10000, 1)):
        if mask & bit:
            if pos + cnt > len(x): return False
            out.extend(range(pos, pos + cnt)); pos += cnt
    return pos == len(x)


def _classify_body_inst(x, glsl_ids=None, value_only=True):
    """Grammar-driven SPIR-V function-body operand classifier matching vk_spv_fast.cpp.
    → (handled, id_word_indices, has_typed_result). Returns (False, (), False) for unhandled ops."""
    n = len(x)
    if n == 0: return False, (), False
    op = x[0] & 0xffff
    if op in _ZERO_BODY_OPS: return True, (), False
    if op in (1, 55, 5381): return (True, (), True) if n == 3 else (False, (), False)
    if op == 8: return (True, () if value_only else (1,), False) if n == 4 else (False, (), False)
    if op == OP_FUNCTION: return (True, () if value_only else (4,), False) if n == 5 else (False, (), False)
    if op == OP_FUNCTION_CALL:
        if n < 4: return False, (), False
        return True, tuple(range(4 if value_only else 3, n)), True
    if op == OP_VARIABLE:
        if n not in (4, 5): return False, (), False
        return True, ((4,) if n == 5 else ()), True
    if op == OP_EXT_INST:
        if n < 5 or (glsl_ids is not None and x[3] not in glsl_ids): return False, (), False
        return True, (() if value_only else (3,)) + tuple(range(5, n)), True
    if op == OP_LOAD:
        if n < 4: return False, (), False
        out = [3]
        pos = _parse_mem_access_slots(x, 4, not value_only, out)
        return (True, tuple(out), True) if pos == n else (False, (), False)
    if op == OP_STORE:
        if n < 3: return False, (), False
        out = [1, 2]
        pos = _parse_mem_access_slots(x, 3, not value_only, out)
        return (True, tuple(out), False) if pos == n else (False, (), False)
    if op == 63:
        if n < 3: return False, (), False
        out = [1, 2]; pos = 3
        if pos < n: pos = _parse_mem_access_slots(x, pos, not value_only, out)
        if pos >= 0 and pos < n: pos = _parse_mem_access_slots(x, pos, not value_only, out)
        return (True, tuple(out), False) if pos == n else (False, (), False)
    if op == 64:
        if n < 4: return False, (), False
        out = [1, 2, 3]; pos = 4
        if pos < n: pos = _parse_mem_access_slots(x, pos, not value_only, out)
        if pos >= 0 and pos < n: pos = _parse_mem_access_slots(x, pos, not value_only, out)
        return (True, tuple(out), False) if pos == n else (False, (), False)
    if op in (68, 123): return (True, (3,), True) if n == 5 else (False, (), False)
    if op == OP_COMPOSITE_EXTRACT: return (True, (3,), True) if n >= 4 else (False, (), False)
    if op in (OP_VECTOR_SHUFFLE, OP_COMPOSITE_INSERT): return (True, (3, 4), True) if n >= 5 else (False, (), False)
    if op in (4450, 4451, 4452): return (True, (3, 4), True) if n in (5, 6) else (False, (), False)
    if op in (4453, 4454, 4455): return (True, (3, 4, 5), True) if n in (6, 7) else (False, (), False)
    if op in _IMG_MASK5_OPS:
        if n < 5: return False, (), False
        out = [3, 4]
        return (True, tuple(out), True) if _parse_image_operand_slots(x, 5, out) else (False, (), False)
    if op in _IMG_MASK6_OPS:
        if n < 6: return False, (), False
        out = [3, 4, 5]
        return (True, tuple(out), True) if _parse_image_operand_slots(x, 6, out) else (False, (), False)
    if op == OP_IMAGE_WRITE:
        if n < 4: return False, (), False
        out = [1, 2, 3]
        return (True, tuple(out), False) if _parse_image_operand_slots(x, 4, out) else (False, (), False)
    if op == 245:   # OpPhi
        if n < 3 or (n - 3) & 1: return False, (), False
        return True, tuple(range(3, n, 2) if value_only else range(3, n)), True
    if op == OP_LOOP_MERGE: return (True, () if value_only else (1, 2), False) if n >= 4 else (False, (), False)
    if op == OP_SELECTION_MERGE: return (True, () if value_only else (1,), False) if n >= 3 else (False, (), False)
    if op == 249: return (True, () if value_only else (1,), False) if n == 2 else (False, (), False)
    if op == 250: return (True, (1,) if value_only else (1, 2, 3), False) if n >= 4 else (False, (), False)
    if op == 251: return (True, (1,) if value_only else (1, 2), False) if n >= 3 else (False, (), False)
    if op == OP_RETURN_VALUE: return (True, (1,), False) if n == 2 else (False, (), False)
    if op in (256, 257): return (True, (1,), False) if n == 3 else (False, (), False)
    if op in _GROUP_OP_LIT_6: return (True, (3, 5), True) if n == 6 else (False, (), False)
    if op in _GROUP_OP_LIT_67:
        if n not in (6, 7): return False, (), False
        return True, ((3, 5, 6) if n == 7 else (3, 5)), True
    if op in (218, 219): return (True, (), False) if n == 1 else (False, (), False)
    if op in (220, 221): return (True, (1,), False) if n == 2 else (False, (), False)
    if op in _ALL_ID_NORES_OPS: return True, tuple(range(1, n)), False
    if op in _ALL_ID_RES_OPS and n >= 3: return True, tuple(range(3, n)), True
    return False, (), False


def _remap_operands(x, remap, glsl_ids=None, value_only=False):
    handled, slots, _ = _classify_body_inst(x, glsl_ids, value_only=value_only)
    if not handled: return False
    for i in slots:
        if x[i] in remap: x[i] = remap[x[i]]
    return True


OP_CONVERT_U_TO_PTR, OP_ATOMIC_OR = 120, 241
GMEM_MAP_SINK_WORDS = (6, 7)   # dmsh_abi.h DMSH_GMEM_MAP_*: entry 0's last two words, the device address of a scratch word the host keeps for accesses out of every pool


def gmem_sink(m, body, cond):
    """A GlobalToStorage raw helper (TryGenerateRawStorageOp) about to lose its inPool branch: its physical address taken from the table's sink (entry 0, words 6 and 7)
    when the address is in no pool (cond false), and its write log made to write nothing then: the old log's compare-exchanges (a hash set of pages) get the comparator ~0,
    which no page is, and the bitmap log's OR (one bit a table entry, a319e773) ORs 0. Only the log's atomics, on storage buffer words: an atomic through the physical
    pointer (a small integer's store loop) is the access itself and goes to the sink. True when done; False leaves the helper as it is (the branch is then kept)"""
    cu = [x for x in body if x[0] & 0xffff == OP_CONVERT_U_TO_PTR]
    ac = next((x for x in body if x[0] & 0xffff == OP_ACCESS_CHAIN and len(x) == 6), None)   # the search's first table word: table, uint pointer type, constant 0
    if len(cu) != 1 or ac is None or ac[4] not in m.consts: return False
    defs = {x[2]: x for x in body if len(x) > 2 and (x[0] & 0xffff) not in NO_RESULT_OPS}
    bc = defs.get(cu[0][3])
    cc = defs.get(bc[3]) if bc is not None and bc[0] & 0xffff == OP_BITCAST else None
    if cc is None or cc[0] & 0xffff != OP_COMPOSITE_CONSTRUCT or len(cc) != 5: return False
    u32 = m.types.get(cc[1], [0, 0, 0])[2]
    if m.pointee(ac[1]) != (SC_UNIFORM, u32) and m.pointee(ac[1]) != (SC_STORAGE_BUFFER, u32): return False
    ity = m.consts[ac[4]][0]
    ins = []
    for k, w in zip((3, 4), GMEM_MAP_SINK_WORDS):
        p_, v_, s_ = m.new_id(), m.new_id(), m.new_id()
        ins += [[6 << 16 | OP_ACCESS_CHAIN, ac[1], p_, ac[3], ac[4], m.add_const(ity, w)], [4 << 16 | OP_LOAD, u32, v_, p_], [6 << 16 | OP_SELECT, u32, s_, cond, cc[k], v_]]
        cc[k] = s_
    at = body.index(cc); body[at:at] = ins
    never, nothing = m.add_const(u32, 0xffffffff), m.add_const(u32, 0)
    def log_word(x):   # an atomic on a storage buffer word (the log), not on the physical pointer
        ch = defs.get(x[3])
        return ch is not None and ch[0] & 0xffff == OP_ACCESS_CHAIN and m.pointee(ch[1])[0] == SC_STORAGE_BUFFER
    for x in list(body):
        if x[0] & 0xffff == OP_ATOMIC_COMPARE_EXCHANGE and log_word(x):
            s_ = m.new_id(); body.insert(body.index(x), [6 << 16 | OP_SELECT, u32, s_, cond, x[8], never]); x[8] = s_
        elif x[0] & 0xffff == OP_ATOMIC_OR and log_word(x):
            s_ = m.new_id(); body.insert(body.index(x), [6 << 16 | OP_SELECT, u32, s_, cond, x[6], nothing]); x[6] = s_
    return True


def simplify_helpers(m):
    """Read-only Function pointer parameters of non-entry functions passed by value; in the translator's GlobalToStorage raw helpers (the functions that make a
    physical pointer: GMEM_MAP search, GMEM_LOG probes, the access) the 8-probe log CAS chain collapsed to one probe and the inPool branch removed, the access going to
    the table's sink word when the address is in no pool (gmem_sink), so inlining hundreds of helper calls does not multiply basic blocks, SSA defs, and Function
    variables in the driver (Turnip nir_opt_algebraic). The binary search keeps all its steps (13, GlobalToStorage.GmemMapLog2): the table holds up to
    DMSH_GMEM_MAP_ENTRIES pools, and a shorter search finds only the first 2^steps (cut to 6, it found the first 64: Donkey Kong Bananza's terrain records sat past them,
    docs/reference/shaders.md, Global memory at an address loaded from memory; the cut came back once with a merge, A search cut that came back). The helpers' own fast
    paths (the entry chosen last, the 2 MiB chunk's hint) are what make most lookups short now. The inPool branch goes only when it is the branch around the access
    (the physical pointer inside its true block): the helpers since a319e773 open with the last-entry and hint branches, whose blocks hold no access, so they keep
    every branch. → whether anything changed"""
    if m._cmod is not None and m.fn_count() <= 1: return False
    ent = m.entry_function()
    ro_fns, changed = {}, False
    for f in [m.ins[a][2] for a, _ in m.functions() if m.ins[a][2] != ent]:
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        raw = any(x[0] & 0xffff == OP_CONVERT_U_TO_PTR for x in body)
        cas = [i for i, x in enumerate(body) if (x[0] & 0xffff) == OP_ATOMIC_COMPARE_EXCHANGE]
        if raw and len(cas) == 8:
            k0 = cas[0]
            ksel = next((i for i in range(k0 + 1, min(k0 + 12, len(body))) if (body[i][0] & 0xffff) == OP_SELECTION_MERGE), None)
            if ksel is not None:
                mlbl = body[ksel][1]
                km = next((i for i in range(ksel + 2, len(body)) if (body[i][0] & 0xffff) == OP_LABEL and body[i][1] == mlbl), None)
                if km is not None:
                    gone = {y[2] for y in body[k0 + 1:km + 1] if len(y) > 2 and (y[0] & 0xffff) not in NO_RESULT_OPS} | {y[1] for y in body[k0 + 1:km + 1] if y[0] & 0xffff == OP_LABEL}
                    del body[k0 + 1:km + 1]; changed = True
                    m.ins[a:e + 1] = body
                    m.ins = [y for y in m.ins if not (y[0] & 0xffff in (OP_NAME, OP_DECORATE) and y[1] in gone)]
                    a, e = m.function_range(f); body = m.ins[a:e + 1]
        ksel = next((i for i, x in enumerate(body) if (x[0] & 0xffff) == OP_SELECTION_MERGE), None) if raw else None
        if ksel is not None and ksel + 2 < len(body) and (body[ksel + 1][0] & 0xffff) == OP_BRANCH_CONDITIONAL:
            merge_lbl = body[ksel][1]
            kbr = ksel + 1
            cond = body[kbr][1]
            true_lbl = body[kbr][2]
            km_lbl = next((i for i in range(ksel + 2, len(body)) if (body[i][0] & 0xffff) == OP_LABEL and body[i][1] == merge_lbl), None)
            around = km_lbl is not None and any(body[i][0] & 0xffff == OP_CONVERT_U_TO_PTR for i in range(kbr, km_lbl))   # the branch guards the access
            if around and km_lbl + 1 < len(body) and (body[km_lbl + 1][0] & 0xffff) in (OP_RETURN, OP_RETURN_VALUE) and gmem_sink(m, body, cond):
                changed = True
                km_lbl = next(i for i in range(ksel + 2, len(body)) if (body[i][0] & 0xffff) == OP_LABEL and body[i][1] == merge_lbl)
                a, e = m.function_range(f)   # (constants were declared before the functions)
                ret_true = body[km_lbl - 1]
                ret_false = body[km_lbl + 1]
                op_rt = ret_true[0] & 0xffff
                op_rf = ret_false[0] & 0xffff
                if op_rt == OP_RETURN_VALUE and op_rf == OP_RETURN_VALUE:
                    t_ins = next((x for x in body if len(x) > 2 and x[2] == ret_true[1]), None)
                    if t_ins is not None:
                        ret_ty = t_ins[1]
                        res_id = m.new_id()
                        sel_ins = [6 << 16 | OP_SELECT, ret_ty, res_id, cond, ret_true[1], ret_false[1]]
                        ret_true[1] = res_id
                        del body[km_lbl:km_lbl + 2]
                        del body[ksel:ksel + 3]
                        ret_idx = body.index(ret_true)
                        body.insert(ret_idx, sel_ins)
                        m.ins[a:e + 1] = body
                        gone_lbls = {merge_lbl, true_lbl}
                        m.ins = [y for y in m.ins if not ((y[0] & 0xffff) in (OP_NAME, OP_DECORATE) and y[1] in gone_lbls)]
                        a, e = m.function_range(f); body = m.ins[a:e + 1]
                elif op_rt == OP_RETURN and op_rf == OP_RETURN:
                    del body[km_lbl:km_lbl + 2]
                    del body[ksel:ksel + 3]
                    m.ins[a:e + 1] = body
                    gone_lbls = {merge_lbl, true_lbl}
                    m.ins = [y for y in m.ins if not ((y[0] & 0xffff) in (OP_NAME, OP_DECORATE) and y[1] in gone_lbls)]
                    a, e = m.function_range(f); body = m.ins[a:e + 1]
        params = []
        k = 1
        while k < len(body) and (body[k][0] & 0xffff) == OP_FUNCTION_PARAMETER:
            params.append((k, body[k][1], body[k][2])); k += 1
        if not params: continue
        p_ids = {pid for _, _, pid in params}
        bad = set()
        for x in body[k:]:
            op = x[0] & 0xffff
            if op == OP_LOAD and len(x) == 4 and x[3] in p_ids: continue
            for w in x[1:]:
                if w in p_ids: bad.add(w)
        ro, new_ptys = {}, []
        for idx, (_, pty, pid) in enumerate(params):
            if pid not in bad and m.op(pty) == OP_TYPE_POINTER and m.types[pty][2] == SC_FUNCTION:
                vty = m.types[pty][3]
                ro[idx] = (pid, vty); body[idx + 1][1] = vty; new_ptys.append(vty)
            else: new_ptys.append(pty)
        if not ro: continue
        ro_pid = {pid: vty for pid, vty in ro.values()}
        remap, out = {}, []
        for x in body:
            op = x[0] & 0xffff
            if op == OP_LOAD and len(x) == 4 and x[3] in ro_pid:
                remap[x[2]] = x[3]; continue
            if remap: _remap_operands(x, remap)
            out.append(x)
        body = out
        body[0][4] = m.add_type(OP_TYPE_FUNCTION_, body[0][1], *new_ptys)
        a, e = m.function_range(f)
        m.ins[a:e + 1] = body
        ro_fns[f] = ro
    if ro_fns:
        out = []
        for x in m.ins:
            if (x[0] & 0xffff) == OP_FUNCTION_CALL and x[3] in ro_fns:
                x = list(x)
                for idx, (_, vty) in ro_fns[x[3]].items():
                    r = m.new_id()
                    out.append([4 << 16 | OP_LOAD, vty, r, x[4 + idx]])
                    x[4 + idx] = r
            out.append(x)
        m.ins = out
    if ro_fns or changed: m.index()
    return bool(ro_fns) or changed


OP_INOT_EQUAL, OP_PHI, LOOP_DONT_UNROLL = 171, 245, 0x2


def loop_pool_search(m):
    """The pool table search in each GlobalToStorage raw helper (after promote_locals: a chain of n OpSelects, step k taking entry idx + 2^(n-k) when its start is at or
    below the address, each select's false operand the select before it) made one loop of n iterations with LoopControl DontUnroll: the step's own instructions once, the
    index and the step in two Function variables. The search stays whole (every entry of the table reachable) and its code is one step, not n: the driver inlines the
    helper at every call site (Ocarina of Time's mesh shader 73dc0b90c4082e43: 637 calls), and 13 unrolled steps there ran Qualcomm's compiler out of memory
    (std::bad_alloc: docs/reference/shaders.md, The pool table search cut back to 6 steps by a merge). → the number of searches made loops"""
    if m._cmod is not None and (m.fn_count() <= 1 or not (m.quick_flags() & (1 << 6))): return 0
    ent = m.entry_function()
    i32b = m.find_type(OP_TYPE_BOOL)
    done = 0
    for f in [m.ins[a][2] for a, _ in m.functions() if m.ins[a][2] != ent]:
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        if not any(x[0] & 0xffff == OP_CONVERT_U_TO_PTR for x in body): continue
        at = {x[2]: k for k, x in enumerate(body) if len(x) > 2 and (x[0] & 0xffff) not in NO_RESULT_OPS and x[0] & 0xffff != OP_LABEL}
        def const_of(i): return m.consts[i][1][0] if i in m.consts and len(m.consts[i][1]) == 1 else None
        def step_of(s, prev):   # (index of its IAdd, step) when s = Select(c, prev + step, prev)
            if s[0] & 0xffff != OP_SELECT or len(s) != 6 or s[5] != prev or s[4] not in at: return None
            t = body[at[s[4]]]
            if t[0] & 0xffff != OP_IADD or t[3] != prev or const_of(t[4]) is None: return None
            return at[s[4]], const_of(t[4])
        chain = None
        for k, s in enumerate(body):
            if s[0] & 0xffff != OP_SELECT or len(s) != 6 or const_of(s[5]) != 0: continue
            st = step_of(s, s[5])
            if st is None: continue
            ch = [(st[0], k, st[1])]
            while True:
                nxt = next((j for j in range(ch[-1][1] + 1, len(body)) if body[j][0] & 0xffff == OP_SELECT and body[j][5] == body[ch[-1][1]][2]), None)
                st = step_of(body[nxt], body[ch[-1][1]][2]) if nxt is not None else None
                if st is None: break
                ch.append((st[0], nxt, st[1]))
            if len(ch) >= 2: chain = ch; break
        if chain is None: continue
        n = len(chain); ity = body[chain[0][1]][1]
        if [c[2] for c in chain] != [chain[0][2] >> k for k in range(n)] or chain[-1][2] != 1: continue
        if any(chain[k + 1][0] != chain[k][1] + 1 for k in range(n - 1)): continue   # the steps follow each other
        lo_k, hi_k = chain[0][0], chain[-1][1]
        if any(body[j][0] & 0xffff in (OP_LABEL, OP_STORE, OP_FUNCTION_CALL) or (body[j][0] & 0xffff) in NO_RESULT_OPS for j in range(lo_k, hi_k + 1)): continue
        defs = {body[j][2] for j in range(lo_k, hi_k + 1)}
        last = body[hi_k][2]
        if any(w in defs - {last} for x in body[:lo_k] + body[hi_k + 1:] for w in x[1:]): continue   # nothing after the search reads a step's values
        s1 = body[chain[0][1]][2]
        tpl = [list(x) for x in body[chain[1][0]:chain[1][1] + 1]]
        tdefs = {x[2] for x in tpl}
        if any(w in defs and w not in tdefs and w != s1 for x in tpl for w in x[3:]): continue   # step 2 reads only its own values and step 1's index
        # declarations first (they move the function)
        pty = m.add_type(OP_TYPE_POINTER, SC_FUNCTION, ity)
        bty = i32b if i32b is not None else m.add_type(OP_TYPE_BOOL)
        c0, c1, cstart = m.add_const(ity, 0), m.add_const(ity, 1), m.add_const(ity, chain[0][2])
        vlo, vst, lbl_h, lbl_b, lbl_c, lbl_m = (m.new_id() for _ in range(6))
        lo, st, snew, stn, more = (m.new_id() for _ in range(5))
        for x in tpl:
            for i in range(3, len(x)):
                if x[i] == s1: x[i] = lo
        tpl[0][4] = st   # step 2's IAdd: idx + step
        tpl[-1][2] = snew
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        loop = [[3 << 16 | OP_STORE, vlo, c0], [3 << 16 | OP_STORE, vst, cstart], [2 << 16 | OP_BRANCH, lbl_h],
                [2 << 16 | OP_LABEL, lbl_h], [4 << 16 | OP_LOOP_MERGE, lbl_m, lbl_c, LOOP_DONT_UNROLL], [2 << 16 | OP_BRANCH, lbl_b],
                [2 << 16 | OP_LABEL, lbl_b], [4 << 16 | OP_LOAD, ity, lo, vlo], [4 << 16 | OP_LOAD, ity, st, vst], *tpl,
                [3 << 16 | OP_STORE, vlo, snew], [5 << 16 | OP_SHR_LOGICAL, ity, stn, st, c1], [3 << 16 | OP_STORE, vst, stn],
                [5 << 16 | OP_INOT_EQUAL, bty, more, stn, c0], [2 << 16 | OP_BRANCH, lbl_c],
                [2 << 16 | OP_LABEL, lbl_c], [4 << 16 | OP_BRANCH_CONDITIONAL, more, lbl_h, lbl_m],
                [2 << 16 | OP_LABEL, lbl_m], [4 << 16 | OP_LOAD, ity, last, vlo]]
        pre = next(body[j][1] for j in range(lo_k, -1, -1) if body[j][0] & 0xffff == OP_LABEL)
        for x in body:   # the block's end moves to the loop's merge block
            if x[0] & 0xffff == OP_PHI: x[4::2] = [lbl_m if p == pre else p for p in x[4::2]]
        body[lo_k:hi_k + 1] = loop
        k0 = next(k for k, x in enumerate(body) if x[0] & 0xffff == OP_LABEL)
        body[k0 + 1:k0 + 1] = [[4 << 16 | OP_VARIABLE, pty, vlo, SC_FUNCTION], [4 << 16 | OP_VARIABLE, pty, vst, SC_FUNCTION]]
        m.ins[a:e + 1] = body
        gone = defs - tdefs - {last}
        m.ins = [y for y in m.ins if not ((y[0] & 0xffff) in (OP_NAME, OP_DECORATE) and y[1] in gone)]
        done += 1
    if done: m.index()
    return done


OP_VECTOR_INSERT_DYNAMIC, OP_IEQUAL_, OP_ULESS_THAN, OP_ULESS_THAN_EQUAL, OP_LOGICAL_OR, OP_LOGICAL_AND, OP_LOGICAL_NOT = 78, 170, 176, 178, 166, 167, 168
SC_PHYSICAL_STORAGE_BUFFER = 5349
GMEM_RUN_WORDS = 4   # the most words of one run cache_raw_loads reads at once (the translator splits a 128-bit global load into four 32-bit raw loads)
GMEM_CACHE_MIN_CALLS = 4   # a module with fewer raw load calls is left as it is: its few inlined helpers cost little, and its library entry stays the same
_ADDRESS_OPS = {OP_IADD, OP_ISUB, OP_IMUL, OP_SHR_LOGICAL, OP_SHR_ARITH, OP_SHL_LOGICAL, OP_BITWISE_OR, OP_BITWISE_AND, OP_SELECT, OP_ULESS_THAN}   # what an address is worked out with: operands are ids only
                           # (agl's compute shaders with one or two raw loads, which several games ship: their libraries need no update for this pass)
# instructions that may not lie between the calls of one run: they write memory, order memory, end the invocation or call something else
_RUN_BREAKERS = {63, 64, OP_IMAGE_WRITE, 218, 219, 220, 221, OP_CONTROL_BARRIER, OP_MEMORY_BARRIER, OP_KILL, 4416, 4448, 5294, 5295, 5364, 5365, 5380} | set(range(227, 243))


def _store_class(m, defs, p):   # the storage class of the variable a pointer is into (through access chains), or None
    while p in defs and defs[p][0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COPY_OBJECT): p = defs[p][3]
    return m.vars[p][1] if p in m.vars else None


def _raw_load_helper(m, f, tables, wide=False):
    """f's facts when it is a GlobalToStorage raw load helper of one of the pool tables (the variables in tables): two 32-bit integer parameters (the address's low
    and high words), one physical pointer read once, its value (bits unchanged) or 0 returned, nothing written but Function or Private variables, nothing called;
    the table read as [table, 0, word] (a uint pointer of the table's storage class). Else None.
    wide: the translator's 16-byte load instead (a 128-bit global load whose four words the shader uses): the pointer is to a vector of four 32-bit words read
    once, word 0 is returned and words 1..3 are stored to elements 0..2 of one Private array of three words ('words'), 0 returned and stored in no pool"""
    a, e = m.function_range(f)
    body = m.ins[a:e + 1]
    rty = body[0][1]
    params = [x for x in body[1:3] if x[0] & 0xffff == OP_FUNCTION_PARAMETER]
    if len(params) != 2 or (body[3][0] & 0xffff) == OP_FUNCTION_PARAMETER: return None
    if any((m.int_type(t) or (0,))[0] != 32 for t in (rty, params[0][1], params[1][1])): return None
    cu = [x for x in body if x[0] & 0xffff == OP_CONVERT_U_TO_PTR]
    if len(cu) != 1: return None
    sc, pt = m.pointee(cu[0][1])
    if sc != SC_PHYSICAL_STORAGE_BUFFER: return None
    ptr, member = cu[0][2], None
    if m.op(pt) == OP_TYPE_STRUCT:   # a block of one word (GLSL's buffer_reference): its member 0
        uses = [x for x in body if ptr in x[1:] and x is not cu[0]]
        if len(uses) != 1 or uses[0][0] & 0xffff != OP_ACCESS_CHAIN or len(uses[0]) != 5 or uses[0][3] != ptr or m.consts.get(uses[0][4], (0, [1]))[1] != [0]: return None
        member = (uses[0][1], uses[0][4]); ptr = uses[0][2]; pt = m.pointee(uses[0][1])[1]
    if wide:
        vt = m.types.get(pt, [0])
        if vt[0] & 0xffff != OP_TYPE_VECTOR or vt[3] != 4 or m.int_type(vt[2]) != (32, 0): return None
    elif (m.int_type(pt) or (0,))[0] != 32: return None
    uses = [x for x in body if ptr in x[1:] and x[2:3] != [ptr]]
    if len(uses) != 1 or uses[0][0] & 0xffff != OP_LOAD or uses[0][3] != ptr: return None
    load = uses[0]
    defs = {x[2]: x for x in body if len(x) > 2 and (x[0] & 0xffff) not in NO_RESULT_OPS and x[0] & 0xffff != OP_LABEL}
    for x in body:
        op = x[0] & 0xffff
        if op in _RUN_BREAKERS or op == OP_FUNCTION_CALL or (op == OP_STORE and _store_class(m, defs, x[1]) not in (SC_FUNCTION, SC_PRIVATE)): return None
    chains = [x for x in body if x[0] & 0xffff == OP_ACCESS_CHAIN and x[3] in tables]
    if not chains or len({x[3] for x in chains}) != 1 or any(len(x) != 6 or m.consts.get(x[4], (0, [1]))[1] != [0] for x in chains): return None
    tptr = chains[0][1]
    if m.pointee(tptr)[0] not in (SC_UNIFORM, SC_STORAGE_BUFFER) or (m.int_type(m.pointee(tptr)[1]) or (0,))[0] != 32: return None
    def bits_of(v):   # the value through bit-preserving casts
        while v in defs and defs[v][0] & 0xffff in (OP_BITCAST, OP_COPY_OBJECT): v = defs[v][3]
        return v
    zero = lambda v: v in m.consts and m.consts[v][1] == [0] or any(y[0] & 0xffff == OP_CONSTANT_NULL and y[2] == v for y in m.ins[:a])
    rets = [x[1] for x in body if x[0] & 0xffff == OP_RETURN_VALUE]
    facts = {'ret': rty, 'lo': params[0][1], 'hi': params[1][1], 'table': chains[0][3], 'tptr': tptr, 'ity': m.consts[chains[0][4]][0], 'word': pt,
             'pptr': cu[0][1], 'member': member, 'mem': load[4:]}
    if not wide:
        if not rets or any(bits_of(v) != load[2] and not zero(v) for v in rets) or not any(bits_of(v) == load[2] for v in rets): return None
        return facts
    def word(v, k):   # v is word k of the vector read (through casts, and through a vector built of another's components)
        x = defs.get(bits_of(v))
        if x is None or x[0] & 0xffff != OP_COMPOSITE_EXTRACT or len(x) != 5: return False
        y = defs.get(bits_of(x[3]))
        if y is not None and y[0] & 0xffff == OP_COMPOSITE_CONSTRUCT and len(y) == 7: return word(y[3 + x[4]], k)
        return bits_of(x[3]) == load[2] and x[4] == k
    if not rets or any(not word(v, 0) and not zero(v) for v in rets) or not any(word(v, 0) for v in rets): return None
    def three_words(v):   # a Private array of three of the vector's words
        t = m.types[m.pointee(m.vars[v][0])[1]]
        return m.vars[v][1] == SC_PRIVATE and t[0] & 0xffff == OP_TYPE_ARRAY and t[2] == vt[2] and m.consts.get(t[3], (0, [0]))[1] == [3]
    arrays, kept = set(), set()
    for x in body:
        if x[0] & 0xffff != OP_STORE: continue
        ch = defs.get(x[1])
        if x[1] in m.vars and three_words(x[1]): return None   # the array written whole
        if ch is None or ch[0] & 0xffff != OP_ACCESS_CHAIN or ch[3] not in m.vars or not three_words(ch[3]): continue
        k = m.consts.get(ch[4], (0, [3]))[1][0] if len(ch) == 5 else 3
        if k > 2 or not (word(x[2], k + 1) or zero(x[2])): return None
        arrays.add(ch[3])
        if word(x[2], k + 1): kept.add(k)
    if len(arrays) != 1 or kept != {0, 1, 2}: return None
    return dict(facts, words=arrays.pop())


def _equal_values(m, body):
    """{id: one id for its value}: the translator works a buffer's address out again for every word it reads, so equal sums of equal values have to compare equal.
    The id is for comparing only: its definition need not dominate the other ids' uses."""
    same, sums = {}, {}
    for v, (_, w) in m.consts.items():
        if len(w) == 1: same[v] = sums.setdefault(w[0], v)
    for x in body:   # a definition stands before its uses, but for an OpPhi's
        op = x[0] & 0xffff
        if op in (OP_BITCAST, OP_COPY_OBJECT): same[x[2]] = same.get(x[3], x[3])
        elif op in _ADDRESS_OPS: same[x[2]] = sums.setdefault((op, *(same.get(v, v) for v in x[3:])), x[2])
    return same


def buffer_loads(m, tables):
    """Words read through a constant buffer's 64-bit handle (cx[URb][offset], the translator's ABindlessConstant: address >> 4 in bits 0..44, size >> 4 in bits 45..63)
    read directly: the buffer is looked up in the pool table once, where its handle is known, and every word is then one load at the buffer's host address + offset,
    with a comparison against its end instead of a lookup. A word outside the buffer, or in no pool, is 0 as before.

    A buffer that runs over the end of its table entry goes on in the next one when that starts there (sparse pools: neighbouring pages need not be neighbours in host
    memory). ponytail: two entries, enough for the 64 KiB a constant buffer can have on pages of 64 KiB; past the second one a word reads 0, and so does a buffer that starts
    in no pool. A third needs one more comparison in read.

    Why: a material shader reads 100 to 400 such words from a handful of buffers in turn. The entry cache_raw_loads keeps is the last buffer's, so most reads searched the
    table again, each inlined with its search loops: up to 70,000 instructions and 600 loops in one of PRAGMATA's shaders on Turnip. → the number of loads replaced"""
    if not tables: return 0
    if m._cmod is not None and (m.fn_count() <= 1 or not (m.quick_flags() & (1 << 6))): return 0
    ent = m.entry_function()
    fns = [m.ins[a][2] for a, _ in m.functions()]
    helpers = {f: h for f in fns if f != ent for h in [_raw_load_helper(m, f, tables)] if h}
    if not helpers: return 0
    made, done = {}, 0
    for f in fns:
        if f in helpers: continue
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        same = _equal_values(m, body)
        defs, at, uses = {}, {}, {}
        for k, x in enumerate(body):
            op = x[0] & 0xffff
            if op not in NO_RESULT_OPS and op != OP_LABEL and len(x) > 2: defs[x[2]] = x; at[x[2]] = k
            for v in set(x[1:]): uses.setdefault(v, []).append(x)
        def strip(v):
            while v in defs and defs[v][0] & 0xffff in (OP_BITCAST, OP_COPY_OBJECT): v = defs[v][3]
            return v
        def eq(u, v): return same.get(u, u) == same.get(v, v)   # noqa: B023   (called within this function scan)
        def cval(v):
            w = m.consts.get(same.get(v, v), (0, ()))[1]   # noqa: B023   (called within this function scan)
            return w[0] if len(w) == 1 else None
        def args(v, op):   # the operands of v's definition when it is an op, both ways round for a commutative one
            x = defs.get(strip(v))   # noqa: B023   (called within this function scan)
            if x is None or x[0] & 0xffff != op: return []
            return [x[3:], x[:2:-1]] if op in (OP_IADD, OP_BITWISE_AND, OP_BITWISE_OR) else [x[3:]]
        def add(lo, hi):   # (hi:lo) = (h:p) + q with the translator's carry → (p, q, h)
            for p, q in args(lo, OP_IADD):
                for h, s in args(hi, OP_IADD):
                    for t, one, zero in args(s, OP_SELECT):
                        if cval(one) == 1 and cval(zero) == 0 and any(eq(total, lo) and eq(part, p) for total, part in args(t, OP_ULESS_THAN)): yield p, q, h
        def handle(lo, hi):   # (hi:lo) = the address of a handle → (its low word, its high word)
            for w, four in args(lo, OP_SHL_LOGICAL):
                for o, mask in args(hi, OP_BITWISE_AND):
                    for up, down in args(o, OP_BITWISE_OR):
                        for h, four2 in args(up, OP_SHL_LOGICAL):
                            if cval(four) == 4 and cval(four2) == 4 and cval(mask) == 0x1ffff and any(eq(v, w) and cval(n) == 28 for v, n in args(down, OP_SHR_LOGICAL)): return w, h
        def indexed(lo, hi):   # ... or that and a signed index → (low, high, index or None)
            got = handle(lo, hi)
            if got: return (*got, None)
            for p, q, h in add(lo, hi):
                for h0, s in args(h, OP_IADD):
                    if any(eq(v, q) and cval(n) == 31 for v, n in args(s, OP_SHR_ARITH)):
                        got = handle(p, h0)
                        if got: return (*got, q)
        def parse(lo, hi):   # ... and a constant → (low, high, index or None, constant)
            got = indexed(lo, hi)
            if got: return (*got, 0)
            for p, q, h in add(lo, hi):
                n = cval(q)
                if n is None: continue
                for h0 in [y for y, minus in args(h, OP_IADD) if cval(minus) == 0xffffffff] if n >> 31 else [h]:
                    got = indexed(p, h0)
                    if got: return (*got, n)
        def bounded(v, hi):   # every use drops the word outside the handle's size: Select(offset < size, word, 0)
            for x in uses.get(v, ()):   # noqa: B023   (called within this function scan)
                op = x[0] & 0xffff
                if op == OP_FUNCTION_CALL and x[2] == v: continue
                if op in (OP_BITCAST, OP_COPY_OBJECT):
                    if x[2] == v or bounded(x[2], hi): continue
                    return False
                if op != OP_SELECT or not eq(x[4], v) or m.consts.get(x[5], (0, [1]))[1] != [0]: return False
                if not any(eq(b, hi) or any(eq(w, hi) and cval(n) == 13 for w, n in args(b, OP_SHR_LOGICAL)) for _, b in args(x[3], OP_ULESS_THAN)): return False
            return True
        groups = {}
        for k, x in enumerate(body):
            if x[0] & 0xffff != OP_FUNCTION_CALL or x[3] not in helpers or len(x) != 6: continue
            got = parse(x[4], x[5])
            if got and bounded(x[2], got[1]): groups.setdefault((x[3], strip(got[0]), strip(got[1])), []).append((k, x, *got[2:]))
        after, rep = {}, {}
        for (helper, lo, hi), calls in groups.items():
            if lo not in defs or hi not in defs: continue
            u32 = m.add_type(OP_TYPE_INT, 32, 0)
            if helper not in made: made[helper] = _buffer_fns(m, helpers[helper])
            find, read, pair, v4, v2 = made[helper]
            def u(v, out):   # v as an unsigned word
                r = m.new_id(); out.append([4 << 16 | OP_BITCAST, u32, r, v]); return r   # noqa: B023   (called within this group)
            k = max(at[lo], at[hi])
            while body[k + 1][0] & 0xffff in (OP_PHI, OP_VARIABLE): k += 1
            use = min(k0 for k0, *_ in calls) - 1
            if not any(x[0] & 0xffff == OP_LABEL for x in body[k:use + 1]): k = use   # in the handle's own block: at the first read, so that the handles' loads stay together
            new = after.setdefault(k, [])
            s, p, l = m.new_id(), m.new_id(), m.new_id()
            new.append([6 << 16 | OP_FUNCTION_CALL, pair, s, find, u(lo, new), u(hi, new)])
            new += [[5 << 16 | OP_COMPOSITE_EXTRACT, v4, p, s, 0], [5 << 16 | OP_COMPOSITE_EXTRACT, v2, l, s, 1]]
            for k, x, idx, n in calls:
                out = rep[k] = []
                off = m.add_const(u32, n)
                if idx is not None:
                    i = u(idx, out); off = i
                    if n: off = m.new_id(); out.append([5 << 16 | OP_IADD, u32, off, i, m.add_const(u32, n)])
                w = m.new_id()
                out += [[7 << 16 | OP_FUNCTION_CALL, u32, w, read, p, l, off], [4 << 16 | (OP_COPY_OBJECT if x[1] == u32 else OP_BITCAST), x[1], x[2], w]]
                done += 1
        if not rep: continue
        a, e = m.function_range(f)   # (the declarations moved it)
        m.ins[a:e + 1] = [y for k, x in enumerate(body) for y in (*rep.get(k, [x]), *after.get(k, ()))]
    if done:
        _drop_uncalled(m, helpers)
        m.index()
    return done


def _drop_uncalled(m, helpers):   # the helpers no call is left to
    called = {x[3] for x in m.ins if x[0] & 0xffff == OP_FUNCTION_CALL}
    for f in helpers:
        if f in called: continue
        a, e = m.function_range(f)
        gone = {x[1] if x[0] & 0xffff == OP_LABEL else x[2] for x in m.ins[a:e + 1] if (x[0] & 0xffff) not in NO_RESULT_OPS and len(x) > 2 or x[0] & 0xffff == OP_LABEL}
        del m.ins[a:e + 1]
        m.ins = [y for y in m.ins if not ((y[0] & 0xffff) in (OP_NAME, OP_DECORATE) and y[1] in gone)]


def _buffer_fns(m, h):
    """buffer_loads' two functions for a raw load helper of facts h:
    find(handle low, high) → {(host address of the buffer in its table entry, in the next entry), (bytes up to the entry's end, bytes that can be read)}
    read(those two, byte offset) → the word there, 0 past the bytes that can be read"""
    ins = []
    bty = m.add_type(OP_TYPE_BOOL); u32 = m.add_type(OP_TYPE_INT, 32, 0); u64 = m.add_type(OP_TYPE_INT, 64, 0)
    v2 = m.add_type(OP_TYPE_VECTOR, u32, 2); v4 = m.add_type(OP_TYPE_VECTOR, u32, 4)
    pair = m.new_id(); x = [4 << 16 | OP_TYPE_STRUCT, pair, v4, v2]; m._insert_decl(x); m.types[pair] = x
    ity, tptr, table = h['ity'], h['tptr'], h['table']
    U = lambda n: m.add_const(u32, n)
    I = lambda n: m.add_const(ity, n)
    def op(o, *w): ins.append([(len(w) + 1) << 16 | o, *w])
    def val(o, ty, *w):
        r = m.new_id(); ins.append([(len(w) + 3) << 16 | o, ty, r, *w]); return r
    def cast(v, frm, to): return v if frm == to else val(OP_BITCAST, to, v)
    def word(idx, w):   # table word w of entry idx
        p = val(OP_ACCESS_CHAIN, tptr, table, I(0), val(OP_IADD, ity, val(OP_IMUL, ity, idx, I(8)), I(w)))
        ty = m.pointee(tptr)[1]
        return cast(val(OP_LOAD, ty, p), ty, u32)
    def both(p, q): return val(OP_LOGICAL_AND, bty, p, q)
    def pick(c, t, f): return val(OP_SELECT, u32, c, t, f)
    def lt(a, b): return val(OP_ULESS_THAN, bty, a, b)
    def lt64(alo, ahi, blo, bhi, last=OP_ULESS_THAN):
        return val(OP_LOGICAL_OR, bty, lt(ahi, bhi), both(val(OP_IEQUAL_, bty, ahi, bhi), val(last, bty, alo, blo)))
    def add64(alo, ahi, blo, bhi):
        lo = val(OP_IADD, u32, alo, blo)
        return lo, val(OP_IADD, u32, val(OP_IADD, u32, ahi, bhi), pick(lt(lo, alo), U(1), U(0)))
    def shift(o, v, n): return val(o, u32, v, U(n))
    def function(ret, *params):
        fid, ps = m.new_id(), [m.new_id() for _ in params]
        fty = m.add_type(OP_TYPE_FUNCTION_, ret, *params)
        op(OP_FUNCTION, ret, fid, 0, fty)
        for t, p in zip(params, ps): op(OP_FUNCTION_PARAMETER, t, p)
        start = m.new_id(); op(OP_LABEL, start)
        return fid, ps, start
    find, (hlo, hhi), E = function(pair, u32, u32)
    blo = shift(OP_SHL_LOGICAL, hlo, 4)
    bhi = val(OP_BITWISE_AND, u32, val(OP_BITWISE_OR, u32, shift(OP_SHL_LOGICAL, hhi, 4), shift(OP_SHR_LOGICAL, hlo, 28)), U(0x1ffff))
    size = shift(OP_SHL_LOGICAL, shift(OP_SHR_LOGICAL, hhi, 13), 4)
    def left(elo, ehi):   # the bytes from the buffer's start to an end past it, at most 2^32 - 1
        high = val(OP_ISUB, u32, val(OP_ISUB, u32, ehi, bhi), pick(lt(elo, blo), U(1), U(0)))
        return pick(val(OP_IEQUAL_, bty, high, U(0)), val(OP_ISUB, u32, elo, blo), U(0xffffffff))
    def least(p, q): return pick(lt(p, q), p, q)
    # the entry: the 2 MiB chunk's hint, else the search for the last entry that starts at or below the address (as the helper does)
    chunk = val(OP_BITWISE_OR, u32, shift(OP_SHL_LOGICAL, bhi, 11), shift(OP_SHR_LOGICAL, blo, 21))
    hint = word(cast(val(OP_BITWISE_AND, u32, chunk, U(8191)), u32, ity), 6)
    held = val(OP_BITWISE_AND, u32, hint, U(8191)); held_i = cast(held, u32, ity)
    good = both(both(val(OP_INOT_EQUAL, bty, held, U(0)), val(OP_IEQUAL_, bty, shift(OP_SHR_LOGICAL, hint, 13), chunk)),
                both(lt(bhi, U(256)), lt64(blo, bhi, word(held_i, 2), word(held_i, 3))))
    S, H, B, C, M, K, W, D, x0, x1, s0, s1 = (m.new_id() for _ in range(12))
    op(OP_SELECTION_MERGE, K, 0); op(OP_BRANCH_CONDITIONAL, good, K, S)
    op(OP_LABEL, S); op(OP_BRANCH, H)
    op(OP_LABEL, H)
    op(OP_PHI, ity, x0, I(0), S, x1, C); op(OP_PHI, ity, s0, I(4096), S, s1, C)
    op(OP_LOOP_MERGE, M, C, LOOP_DONT_UNROLL); op(OP_BRANCH, B)
    op(OP_LABEL, B)
    nx = val(OP_IADD, ity, x0, s0)
    op(OP_SELECT, ity, x1, lt64(word(nx, 0), word(nx, 1), blo, bhi, OP_ULESS_THAN_EQUAL), nx, x0)
    op(OP_SHR_LOGICAL, ity, s1, s0, I(1))
    more = val(OP_INOT_EQUAL, bty, s1, I(0))
    op(OP_BRANCH, C); op(OP_LABEL, C); op(OP_BRANCH_CONDITIONAL, more, H, M)
    op(OP_LABEL, M); op(OP_BRANCH, K)
    op(OP_LABEL, K)
    idx = val(OP_PHI, ity, held_i, E, x1, M)
    slo, shi, elo, ehi, dlo, dhi = (word(idx, w) for w in range(6))
    found = both(lt64(slo, shi, blo, bhi, OP_ULESS_THAN_EQUAL), lt64(blo, bhi, elo, ehi))
    plo, phi = add64(blo, bhi, dlo, dhi)
    plo, phi = pick(found, plo, word(I(0), 6)), pick(found, phi, word(I(0), 7))   # in no entry: the table's sink, which any shader may read
    split = pick(found, left(elo, ehi), U(0))
    limit = least(size, split)
    over = both(found, lt(split, size))
    op(OP_SELECTION_MERGE, D, 0); op(OP_BRANCH_CONDITIONAL, over, W, D)
    # the buffer runs over the entry's end: the next entry, when it starts there (entries are sorted, unused ones start at ~0; the last one has no next)
    op(OP_LABEL, W)
    last = val(OP_IEQUAL_, bty, idx, I(8191))
    nxt = val(OP_IADD, ity, idx, val(OP_SELECT, ity, last, I(0), I(1)))
    s2lo, s2hi, e2lo, e2hi, d2lo, d2hi = (word(nxt, w) for w in range(6))
    joined = both(val(OP_IEQUAL_, bty, s2lo, elo), val(OP_IEQUAL_, bty, s2hi, ehi))
    limit2 = pick(joined, least(size, left(e2lo, e2hi)), limit)
    qlo, qhi = add64(blo, bhi, d2lo, d2hi)
    op(OP_BRANCH, D)
    op(OP_LABEL, D)
    rlo, rhi, lim = (val(OP_PHI, u32, v, K, w, W) for v, w in ((plo, qlo), (phi, qhi), (limit, limit2)))
    op(OP_RETURN_VALUE, val(OP_COMPOSITE_CONSTRUCT, pair, val(OP_COMPOSITE_CONSTRUCT, v4, plo, phi, rlo, rhi), val(OP_COMPOSITE_CONSTRUCT, v2, split, lim)))
    op(OP_FUNCTION_END)
    read, (hosts, ends, off), _ = function(u32, v4, v2, u32)
    part = lambda v, k: val(OP_COMPOSITE_EXTRACT, u32, v, k)
    ok = lt(off, part(ends, 1))
    o = pick(ok, off, U(0))
    first = lt(o, part(ends, 0))
    alo, ahi = add64(pick(first, part(hosts, 0), part(hosts, 2)), pick(first, part(hosts, 1), part(hosts, 3)), o, U(0))
    p = val(OP_CONVERT_U_TO_PTR, h['pptr'], val(OP_BITCAST, u64, val(OP_COMPOSITE_CONSTRUCT, v2, alo, ahi)))
    if h['member']: p = val(OP_ACCESS_CHAIN, h['member'][0], p, h['member'][1])
    op(OP_RETURN_VALUE, pick(ok, cast(val(OP_LOAD, h['word'], p, *h['mem']), h['word'], u32), U(0)))
    op(OP_FUNCTION_END)
    m.ins += ins
    return find, read, pair, v4, v2


def cache_raw_loads(m, tables, made=None):
    """The GlobalToStorage raw load helpers' calls (a guest global load whose address the shader read from memory: docs/reference/shaders.md, Global memory at an
    address loaded from memory) replaced by calls of one generated function per helper and run length: the pool table entry of the last access kept in six Private
    words (start, end, delta), and a run of up to four words at one base address (the translator splits a 128-bit load into four calls at +0, +4, +8, +12 of the
    same 64-bit address) read at once when the entry holds all of them: no table read, no branch taken. Otherwise (the first access of an invocation, another pool,
    a run that leaves its entry) a cold loop looks each word up as the helper does (the 2 MiB chunk's hint, else the 13-step search), keeps its entry and reads it; an
    address in no entry reads the table's sink (entry 0, words 6 and 7) and gives 0, as the helper gives 0. The value of every word is the helper's.

    Why: the driver inlines every call, each with the helper's branches and search loop, so a vertex shader of 253 calls became ~1,000 small blocks; Turnip's ir3
    then spilled heavily (Ocarina of Time b1f06157308e3b22: 48 registers, 1,859 + 3,832 spill instructions, 2 us a vertex against 0.03 on Qualcomm's driver). With one
    likely-taken branch a run: 77 lookups instead of 253, 2.8x faster on Turnip, 2x on Qualcomm's driver (docs/reference/shaders.md, Raw global memory loads one block
    each on Turnip). tables: the pool table variables (reflection kind GMEM_MAP). made (a dict, when given) gets
    {generated function: (its words, the helper's facts)} for direct_raw_loads. → the number of calls replaced"""
    if not tables: return 0
    if m._cmod is not None and (m.fn_count() <= 1 or not (m.quick_flags() & (1 << 6))): return 0
    ent = m.entry_function()
    fns = [m.ins[a][2] for a, _ in m.functions()]
    helpers = {f: h for f in fns if f != ent for h in [_raw_load_helper(m, f, tables)] if h}
    if not helpers: return 0
    # runs of calls: one block, consecutive calls of one helper, nothing between them that writes or orders memory, addresses (H:B) + c, c + 4, ... (no carry out of c)
    runs = []
    for f in fns:
        if f in helpers: continue
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        defs = {x[2]: x for x in body if len(x) > 2 and (x[0] & 0xffff) not in NO_RESULT_OPS and x[0] & 0xffff != OP_LABEL}
        same = _equal_values(m, body)
        def root(v): return same.get(v, v)   # noqa: B023   (called within this function scan)
        def cval(v):
            v = root(v)
            return m.consts[v][1][0] if v in m.consts and len(m.consts[v][1]) == 1 else None
        def addr(lo, hi):   # (B, H, c): the address is (H:B) + c, c a 32-bit constant, the high word with the translator's carry (B + c < B)
            x = defs.get(root(lo))
            if x is not None and x[0] & 0xffff == OP_IADD and (cval(x[3]) is not None) != (cval(x[4]) is not None):
                b, c = (root(x[4]), cval(x[3])) if cval(x[3]) is not None else (root(x[3]), cval(x[4]))
                y = defs.get(root(hi))
                if y is None or y[0] & 0xffff != OP_IADD: return (b, root(hi), c) if c == 0 else None
                for h, s in ((y[3], y[4]), (y[4], y[3])):
                    s = defs.get(root(s))
                    if s is None or s[0] & 0xffff != OP_SELECT or cval(s[4]) != 1 or cval(s[5]) != 0: continue
                    lt = defs.get(root(s[3]))
                    if lt is not None and lt[0] & 0xffff == OP_ULESS_THAN and root(lt[3]) == root(lo) and root(lt[4]) == b: return (b, root(h), c)
                return None
            return (root(lo), root(hi), 0)
        cur = []
        for k, x in enumerate(body):
            op = x[0] & 0xffff
            if op == OP_FUNCTION_CALL and x[3] in helpers and len(x) == 6:
                ad = addr(x[4], x[5])
                if (cur and ad is not None and cur[-1][2] is not None and x[3] == cur[-1][1][3] and ad[:2] == cur[-1][2][:2] and ad[2] == cur[-1][2][2] + 4
                        and len(cur) < GMEM_RUN_WORDS):
                    cur.append((k, x, ad)); continue
                if cur: runs.append((f, cur))
                cur = [(k, x, ad)]; continue
            if op == OP_LABEL or op in _RUN_BREAKERS or op == OP_FUNCTION_CALL or (op == OP_STORE and _store_class(m, defs, x[1]) not in (SC_FUNCTION, SC_PRIVATE)):
                if cur: runs.append((f, cur))
                cur = []
        if cur: runs.append((f, cur))
    if sum(len(c) for _, c in runs) < GMEM_CACHE_MIN_CALLS: return 0
    # declarations
    bty = m.add_type(OP_TYPE_BOOL)
    u32 = m.add_type(OP_TYPE_INT, 32, 0)
    v2 = m.add_type(OP_TYPE_VECTOR, u32, 2)
    v4 = m.add_type(OP_TYPE_VECTOR, u32, 4)
    u64 = m.add_type(OP_TYPE_INT, 64, 0)
    ppriv = m.add_type(OP_TYPE_POINTER, SC_PRIVATE, u32)
    U = {v: m.add_const(u32, v) for v in (0, 1, 4, 11, 13, 21, 256, 8191, 0xffffffff)}
    U.update({4 * k: m.add_const(u32, 4 * k) for k in range(1, GMEM_RUN_WORDS)})
    z4 = m.new_id(); m._insert_decl([3 << 16 | OP_CONSTANT_NULL, v4, z4])
    caches, gfns, new_globals = {}, {}, []
    for h in helpers.values():
        if h['table'] in caches: continue
        cv = []
        for k in range(6):   # start (low, high), end (low, high), delta (low, high): an empty entry at first (start ~0, end 0)
            i = m.new_id(); m._insert_decl([5 << 16 | OP_VARIABLE, ppriv, i, SC_PRIVATE, U[0xffffffff] if k < 2 else U[0]]); cv.append(i); new_globals.append(i)
        caches[h['table']] = cv
    if m.header[1] >= 0x10400:   # SPIR-V 1.4: the entry point lists every global variable it uses
        m.entry = m.entry + new_globals; m.entry[0] = len(m.entry) << 16 | OP_ENTRY_POINT
        m.ins[next(k for k, x in enumerate(m.ins) if x[0] & 0xffff == OP_ENTRY_POINT)] = m.entry
    for f, h in helpers.items():
        for n in sorted({len(c) for g, c in runs if c[0][1][3] == f}):
            gfns[f, n] = _cached_load_fn(m, h, n, caches[h['table']], f, dict(bool=bty, u32=u32, v2=v2, v4=v4, u64=u64, z4=z4, U=U))
            if made is not None: made[gfns[f, n]] = (n, h)
    # the call sites
    done = 0
    for f in fns:
        if f in helpers: continue
        mine = [c for g, c in runs if g == f]
        if not mine: continue
        a, e = m.function_range(f)
        body = m.ins[a:e + 1]
        rep = {}
        for c in mine:
            k0, x0, _ = c[0]; n = len(c); r = m.new_id()
            new = [[6 << 16 | OP_FUNCTION_CALL, v4, r, gfns[x0[3], n], x0[4], x0[5]]]
            for j, (_, x, _) in enumerate(c):
                w = m.new_id()
                new += [[5 << 16 | OP_COMPOSITE_EXTRACT, u32, w, r, j], [4 << 16 | (OP_COPY_OBJECT if x[1] == u32 else OP_BITCAST), x[1], x[2], w]]
            rep[k0] = new
            for k, _, _ in c[1:]: rep[k] = []
            done += n
        out = []
        for k, x in enumerate(body): out += rep.get(k, [x])
        m.ins[a:e + 1] = out
    _drop_uncalled(m, helpers)
    m.index()
    return done


def _cached_load_fn(m, h, n, cache, helper, T):
    """cache_raw_loads' function for runs of n words of helper h: (low, high) of the first word → uvec4 of the n words' bits (the rest 0)"""
    ins = []
    bty, u32, v2, v4, u64, z4, U = T['bool'], T['u32'], T['v2'], T['v4'], T['u64'], T['z4'], T['U']
    ity, tptr, table = h['ity'], h['tptr'], h['table']
    def op(o, *w): ins.append([(len(w) + 1) << 16 | o, *w])
    def val(o, ty, *w):
        r = m.new_id(); ins.append([(len(w) + 3) << 16 | o, ty, r, *w]); return r
    def cast(v, frm, to): return v if frm == to else val(OP_BITCAST, to, v)
    I = {v: m.add_const(ity, v) for v in (0, 1, 2, 3, 4, 5, 6, 7, 8, 4096)}
    def word(idx_i, w):   # table word w of entry idx (an int of the index type) → u32
        p = val(OP_ACCESS_CHAIN, tptr, table, I[0], val(OP_IADD, ity, val(OP_IMUL, ity, idx_i, I[8]), I[w]))
        return cast(val(OP_LOAD, m.pointee(tptr)[1], p), m.pointee(tptr)[1], u32)
    def lt(ahi, alo, bhi, blo, eq=False):   # (ahi:alo) < (bhi:blo), or <=
        return val(OP_LOGICAL_OR, bty, val(OP_ULESS_THAN, bty, ahi, bhi),
                   val(OP_LOGICAL_AND, bty, val(OP_IEQUAL_, bty, ahi, bhi), val(OP_ULESS_THAN_EQUAL if eq else OP_ULESS_THAN, bty, alo, blo)))
    def add64(alo, ahi, blo, bhi):
        lo = val(OP_IADD, u32, alo, blo)
        return lo, val(OP_IADD, u32, val(OP_IADD, u32, ahi, bhi), val(OP_SELECT, u32, val(OP_ULESS_THAN, bty, lo, alo), U[1], U[0]))
    def access(alo, ahi):   # the word at a physical address
        p = val(OP_CONVERT_U_TO_PTR, h['pptr'], val(OP_BITCAST, u64, val(OP_COMPOSITE_CONSTRUCT, v2, alo, ahi)))
        if h['member']: p = val(OP_ACCESS_CHAIN, h['member'][0], p, h['member'][1])
        return cast(val(OP_LOAD, h['word'], p, *h['mem']), h['word'], u32)
    fid, plo, phi = m.new_id(), m.new_id(), m.new_id()
    fty = m.add_type(OP_TYPE_FUNCTION_, v4, h['lo'], h['hi'])
    E, HOT, COLD, M = m.new_id(), m.new_id(), m.new_id(), m.new_id()
    ins += [[5 << 16 | OP_FUNCTION, v4, fid, 0, fty], [3 << 16 | OP_FUNCTION_PARAMETER, h['lo'], plo], [3 << 16 | OP_FUNCTION_PARAMETER, h['hi'], phi]]
    op(OP_LABEL, E)
    lu, hu = cast(plo, h['lo'], u32), cast(phi, h['hi'], u32)
    al, ah = [lu], [hu]
    for k in range(1, n):
        x, y = add64(lu, hu, U[4 * k], U[0]); al.append(x); ah.append(y)
    c = [val(OP_LOAD, u32, v) for v in cache]
    hit = val(OP_LOGICAL_AND, bty, lt(c[1], c[0], hu, lu, eq=True), lt(ah[-1], al[-1], c[3], c[2]))
    op(OP_SELECTION_MERGE, M, 0); op(OP_BRANCH_CONDITIONAL, hit, HOT, COLD)
    # every word in the kept entry
    op(OP_LABEL, HOT)
    hv = [access(*add64(al[k], ah[k], c[4], c[5])) for k in range(n)]
    hr = val(OP_COMPOSITE_CONSTRUCT, v4, *hv, *[U[0]] * (4 - n))
    op(OP_BRANCH, M)
    # each word looked up: hint, else search; its entry kept when it holds the word
    LH, LB, LC, LM, SB, SH, SBB, SC, SM, SMM = (m.new_id() for _ in range(10))
    k0, acc, k1, acc2, x0, s0, x1, s1 = (m.new_id() for _ in range(8))
    op(OP_LABEL, COLD); op(OP_BRANCH, LH)
    op(OP_LABEL, LH)
    ins.append([7 << 16 | OP_PHI, u32, k0, U[0], COLD, k1, LC]); ins.append([7 << 16 | OP_PHI, v4, acc, z4, COLD, acc2, LC])
    op(OP_LOOP_MERGE, LM, LC, LOOP_DONT_UNROLL); op(OP_BRANCH, LB)
    op(OP_LABEL, LB)
    x, y = add64(lu, hu, val(OP_IMUL, u32, k0, U[4]), U[0])
    chunk = val(OP_BITWISE_OR, u32, val(OP_SHL_LOGICAL, u32, y, U[11]), val(OP_SHR_LOGICAL, u32, x, U[21]))
    hw = word(cast(val(OP_BITWISE_AND, u32, chunk, U[8191]), u32, ity), 6)
    hidx = val(OP_BITWISE_AND, u32, hw, U[8191])
    hok = val(OP_LOGICAL_AND, bty, val(OP_LOGICAL_AND, bty, val(OP_INOT_EQUAL, bty, hidx, U[0]), val(OP_IEQUAL_, bty, val(OP_SHR_LOGICAL, u32, hw, U[13]), chunk)),
              val(OP_ULESS_THAN, bty, y, U[256]))
    hidx_i = cast(hidx, u32, ity)
    hok = val(OP_LOGICAL_AND, bty, hok, lt(y, x, word(hidx_i, 3), word(hidx_i, 2)))
    op(OP_SELECTION_MERGE, SMM, 0); op(OP_BRANCH_CONDITIONAL, hok, SMM, SB)
    op(OP_LABEL, SB); op(OP_BRANCH, SH)
    op(OP_LABEL, SH)
    ins.append([7 << 16 | OP_PHI, ity, x0, I[0], SB, x1, SC]); ins.append([7 << 16 | OP_PHI, ity, s0, I[4096], SB, s1, SC])
    op(OP_LOOP_MERGE, SM, SC, LOOP_DONT_UNROLL); op(OP_BRANCH, SBB)
    op(OP_LABEL, SBB)
    nx = val(OP_IADD, ity, x0, s0)
    ins.append([6 << 16 | OP_SELECT, ity, x1, lt(word(nx, 1), word(nx, 0), y, x, eq=True), nx, x0])
    ins.append([5 << 16 | OP_SHR_LOGICAL, ity, s1, s0, I[1]])
    more = val(OP_INOT_EQUAL, bty, s1, I[0])
    op(OP_BRANCH, SC); op(OP_LABEL, SC); op(OP_BRANCH_CONDITIONAL, more, SH, SM)
    op(OP_LABEL, SM); op(OP_BRANCH, SMM)
    op(OP_LABEL, SMM)
    idx = val(OP_PHI, ity, hidx_i, LB, x1, SM)
    ws = [word(idx, w) for w in range(6)]
    found = val(OP_LOGICAL_AND, bty, lt(ws[1], ws[0], y, x, eq=True), lt(y, x, ws[3], ws[2]))
    for v, wv in zip(cache, ws):
        op(OP_STORE, v, val(OP_SELECT, u32, found, wv, val(OP_LOAD, u32, v)))
    pl, ph = add64(x, y, ws[4], ws[5])
    sink = [word(I[0], 6), word(I[0], 7)]
    got = access(val(OP_SELECT, u32, found, pl, sink[0]), val(OP_SELECT, u32, found, ph, sink[1]))
    ins.append([6 << 16 | OP_VECTOR_INSERT_DYNAMIC, v4, acc2, acc, val(OP_SELECT, u32, found, got, U[0]), k0])
    ins.append([5 << 16 | OP_IADD, u32, k1, k0, U[1]])
    more2 = val(OP_ULESS_THAN, bty, k1, m.add_const(u32, n))
    op(OP_BRANCH, LC); op(OP_LABEL, LC); op(OP_BRANCH_CONDITIONAL, more2, LH, LM)
    op(OP_LABEL, LM); op(OP_BRANCH, M)
    op(OP_LABEL, M)
    op(OP_RETURN_VALUE, val(OP_PHI, v4, hr, HOT, acc2, LM))
    op(OP_FUNCTION_END)
    m.ins += ins
    return fid


OP_UMUL_EXTENDED, OP_ARRAY_LENGTH, OP_TYPE_MATRIX = 151, 68, 24
GMEM_STEPS = 13            # the table search's steps (dmsh_abi.h DMSH_GMEM_MAP_ENTRIES 8192: the first step is 4096)
GMEM_DIRECT_SPAN = 4096    # the most bytes one shared check of direct_raw_loads covers; a failed check reads that far past the sink, and 8 KiB follow it (vka_mem.c vka_mem_sink)
# what main may not hold for direct_raw_loads: loops, phis, an early end, and whatever may not run twice or lies between the calls of a run (_RUN_BREAKERS)
_DIRECT_BREAKERS = _RUN_BREAKERS | {245, 246} | set(range(251, 256))   # OpPhi, OpLoopMerge; OpSwitch, OpKill, the returns, OpUnreachable
_IMAGE_MASK_AT = {87: 5, 88: 5, 89: 6, 90: 6, 91: 5, 92: 5, 93: 6, 94: 6, 95: 5, 96: 6, 97: 6, 98: 5}   # image opcode → the index of its image operands mask (a literal)


def _clone_remap(x, remap):   # _remap_operands, with the literals of a function body's instructions left as they are (memory operands, an image operands mask, a member)
    op = x[0] & 0xffff
    lit = {OP_LOAD: range(4, len(x)), OP_STORE: range(3, len(x)), OP_ARRAY_LENGTH: range(4, len(x))}.get(op) or ([_IMAGE_MASK_AT[op]] if len(x) > _IMAGE_MASK_AT.get(op, 99) else [])
    keep = [(i, x[i]) for i in lit]
    _remap_operands(x, remap)
    for i, v in keep: x[i] = v


def direct_raw_loads(m, tables, runs):
    """A vertex shader whose main has no loop and whose raw global memory loads all take their address from pointers the game keeps in a storage buffer
    (pointer + offset: a light-probe grid read per vertex, Ocarina of Time's models), rewritten so that the vertex path has no pool table lookup left:

    - For each pointer the pool table entry holding it is found from values that are the same for every vertex of a draw: an entry already found for an earlier
      pointer when it holds this one, else the table's 2 MiB hint as the helper tests it, else, in a block that only then runs, the hint of the next or the previous
      chunk when its entry holds the pointer (a pool that starts or ends inside the chunk), else, in a block inside that, the helper's 13-step search written
      straight. A driver that runs draw-constant code once a draw (Turnip's preamble) hoists all of it, the blocks included. The entry's end is taken no further
      than the next entry's start: below that the helper's search (the last entry starting at or below an address) finds this entry for any address.
    - main runs once as a copy in which every load checks its address against its pointer's entry with plain arithmetic (start <= address, the last byte
      read < end, no wrap) and reads address + delta directly; a load whose check fails reads the table's sink instead, so no address outside a pool is read, and
      clears a flag. The 16-byte loads of one record (pointer + (X + c) * S for one X and several constants c) share one check of the record's first and last byte.
    - When the flag is clear at the end, the module's own main (unchanged, helper calls and all) runs after it and stores every output again.

    So a vertex whose loads all lie in their pointers' entries gets the words the helpers read, and any other vertex gets the original code's result. main must be
    safe to run twice: it stores to outputs and local variables only, reads no output it has not stored, reads no Private variable but the wide helper's words after a wide load, and
    calls nothing but the raw load helpers (the wide helper, and cache_raw_loads' functions: runs). It may branch, but the loads and the output stores lie in
    blocks every run passes, so what the copy found for one load holds at the later ones. Any other module is left as it is.

    Why: the driver pays the lookups per draw, not per vertex (the kept entry misses on the first words of every invocation, and the table reads behind it are
    serial): Ocarina of Time's 40 such shaders cost 54 to 180 us a draw on Turnip whatever the vertex count, 21.8 ms of a 49 ms frame at the market; with this,
    23 to 33 % less where a run function was there and 71 to 79 % less for the wide loads (docs/reference/shaders.md, Raw global memory loads cost a time per draw).
    tables: the pool table variables; runs: cache_raw_loads' made. → the number of loads read directly (0: the module is unchanged)"""
    if not tables: return 0
    if m._cmod is not None and (m.fn_count() <= 1 or not (m.quick_flags() & (1 << 6))): return 0
    ent = m.entry_function()
    a, b = m.function_range(ent)
    if m.ins[a + 1][0] & 0xffff != OP_LABEL or m.ins[b - 1][0] & 0xffff != OP_RETURN: return 0
    body = m.ins[a + 2:b - 1]
    if any(x[0] & 0xffff in _DIRECT_BREAKERS or x[0] & 0xffff == OP_VARIABLE and len(x) > 4 for x in body): return 0   # (a local's initializer runs once)
    blks, preds = [m.ins[a + 1][1]], collections.defaultdict(list)
    for x in body:
        if x[0] & 0xffff == OP_LABEL: blks.append(x[1])
        elif x[0] & 0xffff in (OP_BRANCH, OP_BRANCH_CONDITIONAL):
            for t in x[1:2] if x[0] & 0xffff == OP_BRANCH else x[2:4]: preds[t].append(blks[-1])
    dominates = _dominance(blks, preds)
    always = {k for k in blks if dominates(k, blks[-1])}   # the blocks every run passes: the last one holds main's only return
    u32 = m.find_type(OP_TYPE_INT, 32, 0)
    kind = dict(runs)   # callee → (words of a run, or 0 for the wide load; the helper's facts)
    for f in [x[2] for x in m.ins if x[0] & 0xffff == OP_FUNCTION]:
        h = f != ent and f not in runs and _raw_load_helper(m, f, tables, wide=True)
        if h: kind[f] = (0, h)
    defs = {x[2]: x for x in body if len(x) > 2 and (x[0] & 0xffff) not in NO_RESULT_OPS}
    def strip(v):
        while v in defs and defs[v][0] & 0xffff in (OP_BITCAST, OP_COPY_OBJECT): v = defs[v][3]
        return v
    def path(p):   # (variable, indices) of a pointer through access chains: an index is its constant's value, or (id,) when it is no constant
        idx = ()
        while p in defs and defs[p][0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN, OP_COPY_OBJECT):
            if defs[p][0] & 0xffff != OP_COPY_OBJECT: idx = tuple(m.consts[i][1][0] if i in m.consts else (i,) for i in defs[p][4:]) + idx
            p = defs[p][3]
        return p, idx
    def parts(v, idx):   # how many parts the value at a variable's path has (0: a scalar)
        t = m.pointee(m.vars[v][0])[1]
        for i in idx: t = m.types[t][2 + i] if m.op(t) == OP_TYPE_STRUCT else m.types[t][2]
        x = m.types[t]; o = x[0] & 0xffff
        return len(x) - 2 if o == OP_TYPE_STRUCT else x[3] if o in (OP_TYPE_VECTOR, OP_TYPE_MATRIX) else m.consts.get(x[3], (0, [0]))[1][0] if o == OP_TYPE_ARRAY else 0
    def written(v, idx):   # this run of main has stored the whole of what the path names: it, or each of its parts
        n = parts(v, idx)
        return any(s == (v, idx[:len(s[1])]) for s in stored) or n > 0 and all(written(v, idx + (k,)) for k in range(n))
    # main may run twice, and every call is a raw load
    sites, stored, wide_seen, wload, passed = [], [], set(), {}, True
    for x in body:
        op = x[0] & 0xffff
        if op == OP_LABEL: passed = x[1] in always
        elif op == OP_FUNCTION_CALL:
            if x[3] not in kind or len(x) != 6 or not passed: return 0
            if not kind[x[3]][0]: wide_seen.add(kind[x[3]][1]['words'])
            sites.append(x)
        elif op == OP_STORE:
            v, idx = path(x[1])
            sc = m.vars.get(v, (0, None))[1]
            if sc == SC_FUNCTION: continue
            if sc != SC_OUTPUT or not passed: return 0
            stored.append((v, idx))
        elif op == OP_LOAD:
            v, idx = path(x[3])
            sc = m.vars.get(v, (0, None))[1]
            if sc in (SC_OUTPUT, SC_PRIVATE) and not passed: return 0
            if sc == SC_OUTPUT and not written(v, idx): return 0   # an output read before this run of main wrote it
            if sc == SC_PRIVATE:   # only a word the wide load before it left
                k = idx[0] if len(idx) == 1 and isinstance(idx[0], int) else 3
                if v not in wide_seen or k > 2 or x[1] != u32: return 0
                wload[x[2]] = (v, k)
    if not sites or len({kind[x[3]][1]['table'] for x in sites}) != 1: return 0
    # each address one pointer plus an offset
    def ptr_word(v):   # a word a storage buffer other than the pool table holds: half of a pointer the game put there
        x = defs.get(v)
        if x is None or x[0] & 0xffff != OP_LOAD or (m.int_type(x[1]) or (0,))[0] != 32: return False
        var = path(x[3])[0]; t = m.vars.get(var)
        if t is None or var in tables: return False
        return t[1] == SC_STORAGE_BUFFER or t[1] == SC_UNIFORM and DEC_BUFFER_BLOCK in m.decos.get(m.strip_arrays(m.pointee(t[0])[1])[0], {})
    def words_in(v, depth=4):   # the pointer words among the terms of a sum
        v = strip(v)
        if ptr_word(v): return [v]
        x = defs.get(v)
        return words_in(x[3], depth - 1) + words_in(x[4], depth - 1) if depth and x is not None and x[0] & 0xffff == OP_IADD else []
    base = {}
    for x in sites:
        lo, hi = words_in(x[4]), words_in(x[5])
        if len(lo) != 1 or len(hi) != 1: return 0
        base[x[2]] = (lo[0], hi[0])
    # Records: wide loads at pointer + (X + c) * S for one X and scale S and different constants c. Their addresses are A0 + (c - cmin) * S when X + cmax does not
    # wrap, so one check of the first and the last byte serves all. A load is taken only when its address words are exactly that sum as the translator writes
    # it (the 64-bit product, the carry into the high word)
    def cint(v):
        t = m.consts.get(v)
        return t[1][0] if t and (m.int_type(t[0]) or (0,))[0] == 32 else None
    def indexed(x, bk):   # → (X, S, c, the product's type)
        lo, hi = defs.get(strip(x[4])), defs.get(strip(x[5]))
        if lo is None or lo[0] & 0xffff != OP_IADD or hi is None or hi[0] & 0xffff != OP_IADD: return None
        t = [v for v in lo[3:5] if strip(v) != bk[0]]
        mul = defs.get(strip(t[0])) if len(t) == 1 else None
        if mul is None or mul[0] & 0xffff != OP_IMUL: return None
        sc, v = cint(mul[4]), strip(mul[3])
        if sc is None or not 0 < sc <= GMEM_DIRECT_SPAN: return None
        ad = defs.get(v); X, c = v, 0
        if ad is not None and ad[0] & 0xffff == OP_IADD and cint(ad[4]) is not None: X, c = strip(ad[3]), cint(ad[4])
        if c > GMEM_DIRECT_SPAN: return None
        parts = [defs.get(strip(i)) for i in hi[3:5]]
        sums = [p for p in parts if p is not None and p[0] & 0xffff == OP_IADD]; sels = [p for p in parts if p is not None and p[0] & 0xffff == OP_SELECT]
        if len(sums) != 1 or len(sels) != 1: return None
        hs = [i for i in sums[0][3:5] if strip(i) != bk[1]]
        ex = defs.get(strip(hs[0])) if len(hs) == 1 else None
        if ex is None or ex[0] & 0xffff != OP_COMPOSITE_EXTRACT or ex[4:] != [1]: return None
        mx = defs.get(ex[3])
        if mx is None or mx[0] & 0xffff != OP_UMUL_EXTENDED or strip(mx[3]) != v or cint(mx[4]) != sc or m.types[mx[1]][2:] != [u32, u32]: return None
        lt = defs.get(sels[0][3])
        if cint(sels[0][4]) != 1 or cint(sels[0][5]) != 0 or lt is None or lt[0] & 0xffff != OP_ULESS_THAN or strip(lt[3]) != lo[2] or strip(lt[4]) != mul[2]: return None
        return X, sc, c, mx[1]
    records, member = {}, {}
    for x in sites:
        r = not kind[x[3]][0] and indexed(x, base[x[2]])
        if r: records.setdefault((base[x[2]], x[3], r[0], r[1], r[3]), []).append((x[2], r[2]))
    for rk, mem in records.items():
        cs = [c for _, c in mem]
        if len(mem) > 1 and len(set(cs)) == len(cs) and (max(cs) - min(cs)) * rk[3] + 16 <= GMEM_DIRECT_SPAN:
            for r, c in mem: member[r] = (rk, c, min(cs), max(cs))
    # ---- the module fits: the copy of main with direct loads, then the original under `if (!ok)`
    M32 = 0xffffffff
    h0 = kind[sites[0][3]][1]; table, tptr, ity = h0['table'], h0['tptr'], h0['ity']
    bty, v2, u64 = m.add_type(OP_TYPE_BOOL), m.add_type(OP_TYPE_VECTOR, u32, 2), m.add_type(OP_TYPE_INT, 64, 0)
    U = lambda v: m.add_const(u32, v)
    I = lambda v: m.add_const(ity, v)
    new = []
    def e(op, ty, *o):
        r = m.new_id(); new.append([(3 + len(o)) << 16 | op, ty, r, *o]); return r
    def cast(v, frm, to): return v if frm == to else e(OP_BITCAST, to, v)
    AND = lambda p, q: e(OP_LOGICAL_AND, bty, p, q)
    OR = lambda p, q: e(OP_LOGICAL_OR, bty, p, q)
    sel = lambda c, p, q: e(OP_SELECT, u32, c, p, q)
    def tab(en, w):   # word w of table entry en
        p = e(OP_ACCESS_CHAIN, tptr, table, I(0), e(OP_IADD, ity, e(OP_IMUL, ity, en, I(8)), I(w)))
        return cast(e(OP_LOAD, m.pointee(tptr)[1], p), m.pointee(tptr)[1], u32)
    def le64(alo, ahi, blo, bhi): return OR(e(OP_ULESS_THAN, bty, ahi, bhi), AND(e(OP_IEQUAL_, bty, ahi, bhi), e(OP_ULESS_THAN_EQUAL, bty, alo, blo)))
    def lt64(alo, ahi, blo, bhi): return OR(e(OP_ULESS_THAN, bty, ahi, bhi), AND(e(OP_IEQUAL_, bty, ahi, bhi), e(OP_ULESS_THAN, bty, alo, blo)))
    def add64(lo, hi, dlo, dhi):
        l = e(OP_IADD, u32, lo, dlo)
        return l, e(OP_IADD, u32, e(OP_IADD, u32, hi, dhi), sel(e(OP_ULESS_THAN, bty, l, lo), U(1), U(0)))
    def access(h, lo, hi):   # the helper's read at a physical address
        p = e(OP_CONVERT_U_TO_PTR, h['pptr'], e(OP_BITCAST, u64, e(OP_COMPOSITE_CONSTRUCT, v2, lo, hi)))
        if h['member']: p = e(OP_ACCESS_CHAIN, h['member'][0], p, h['member'][1])
        return e(OP_LOAD, h['word'], p, *h['mem'])
    def row(en):
        # An entry's start, end and delta, its end cut back to the next entry's start: below that no later entry starts at or below an address, so the helper's
        # search lands on this entry for every address the checks let through, whatever else the table holds
        r = [tab(en, k) for k in range(6)]
        last = e(OP_IEQUAL_, bty, en, U(8191)); nx = sel(last, en, e(OP_IADD, u32, en, U(1)))
        nlo, nhi = sel(last, U(M32), tab(nx, 0)), sel(last, U(M32), tab(nx, 1))
        cut = lt64(nlo, nhi, r[2], r[3])
        r[2], r[3] = sel(cut, nlo, r[2]), sel(cut, nhi, r[3])
        return r
    remap, rows, index, cur = {}, {}, {}, [m.ins[a + 1][1]]   # cur: the label of the block the copy is in
    def find_entry(bk):
        blo, bhi = remap[bk[0]], remap[bk[1]]
        en, found = U(0), None
        for other in reversed(list(index)):   # an entry found for an earlier pointer that holds this one
            r = rows[other]; holds = AND(le64(r[0], r[1], blo, bhi), lt64(blo, bhi, r[2], r[3]))
            en = sel(holds, index[other], en); found = holds if found is None else OR(found, holds)
        chunk = e(OP_BITWISE_OR, u32, e(OP_SHL_LOGICAL, u32, bhi, U(11)), e(OP_SHR_LOGICAL, u32, blo, U(21)))   # the hint: word 6 of entry (chunk & 8191)
        hw = tab(e(OP_BITWISE_AND, u32, chunk, U(8191)), 6); eh = e(OP_BITWISE_AND, u32, hw, U(8191))
        good = AND(AND(e(OP_INOT_EQUAL, bty, eh, U(0)), e(OP_IEQUAL_, bty, e(OP_SHR_LOGICAL, u32, hw, U(13)), chunk)), e(OP_ULESS_THAN, bty, bhi, U(256)))
        hint = sel(good, eh, U(0))
        en, have = (hint, good) if found is None else (sel(found, en, hint), OR(found, good))
        blk, merge = m.new_id(), m.new_id()   # else, in a block that only then runs:
        new.extend([[3 << 16 | OP_SELECTION_MERGE, merge, 0], [4 << 16 | OP_BRANCH_CONDITIONAL, have, merge, blk], [2 << 16 | OP_LABEL, blk]])
        # the hint of the next or the previous chunk when its entry holds the pointer: a pool that starts or ends inside the pointer's chunk holds that chunk only in
        # part, so it has no hint there, but it holds its neighbour whole (Ocarina of Time's probe pointers lie in the first 2 MiB of a 38 MiB pool). The entry's
        # bounds are checked here, since such a hint names a pool that may not hold the pointer
        nen, ngood = U(0), None
        for nc in (e(OP_ISUB, u32, chunk, U(1)), e(OP_IADD, u32, chunk, U(1))):   # the next chunk's wins: tried last
            nw = tab(e(OP_BITWISE_AND, u32, nc, U(8191)), 6); ne = e(OP_BITWISE_AND, u32, nw, U(8191))
            g = AND(AND(e(OP_INOT_EQUAL, bty, ne, U(0)), e(OP_IEQUAL_, bty, e(OP_SHR_LOGICAL, u32, nw, U(13)), nc)), e(OP_ULESS_THAN, bty, bhi, U(256)))
            g = AND(g, AND(le64(tab(ne, 0), tab(ne, 1), blo, bhi), lt64(blo, bhi, tab(ne, 2), tab(ne, 3))))
            nen = sel(g, ne, nen); ngood = g if ngood is None else OR(ngood, g)
        blk2, merge2 = m.new_id(), m.new_id()   # else the search, in a block that only then runs
        new.extend([[3 << 16 | OP_SELECTION_MERGE, merge2, 0], [4 << 16 | OP_BRANCH_CONDITIONAL, ngood, merge2, blk2], [2 << 16 | OP_LABEL, blk2]])
        es = U(0)
        for s in range(GMEM_STEPS - 1, -1, -1):
            mid = e(OP_IADD, u32, es, U(1 << s)); es = sel(le64(tab(mid, 0), tab(mid, 1), blo, bhi), mid, es)
        new.extend([[2 << 16 | OP_BRANCH, merge2], [2 << 16 | OP_LABEL, merge2]])
        j = m.new_id(); new.append([7 << 16 | OP_PHI, u32, j, nen, blk, es, blk2])
        new.extend([[2 << 16 | OP_BRANCH, merge], [2 << 16 | OP_LABEL, merge]])
        i = m.new_id(); new.append([7 << 16 | OP_PHI, u32, i, en, cur[0], j, merge2]); cur[0] = merge
        index[bk] = i; rows[bk] = row(i)
    ok, sink, words, rbase = None, None, {}, {}
    remap.update((k, m.new_id()) for k in blks[1:])
    for x in body:
        op = x[0] & 0xffff
        if op == OP_VARIABLE: continue   # both runs use the one variable
        if op in (OP_SELECTION_MERGE, OP_LABEL, OP_BRANCH, OP_BRANCH_CONDITIONAL):   # (a merge's control and a branch's weights are literals)
            k = 2 if op == OP_SELECTION_MERGE else 4
            new.append([x[0], *[remap.get(v, v) for v in x[1:k]], *x[k:]])
            if op == OP_LABEL: cur[0] = new[-1][1]
            continue
        if op == OP_LOAD and x[2] in wload:
            remap[x[2]] = words[wload[x[2]][0]][wload[x[2]][1]]; continue
        if op != OP_FUNCTION_CALL:
            y = list(x); _clone_remap(y, remap)
            if op not in NO_RESULT_OPS: remap[x[2]] = y[2] = m.new_id()
            new.append(y); continue
        (n, h), bk = kind[x[3]], base[x[2]]
        if sink is None: sink = (tab(U(0), 6), tab(U(0), 7))
        if bk not in rows: find_entry(bk)
        slo, shi, elo, ehi, dlo, dhi = rows[bk]
        if x[2] in member:
            rk, c, cmin, cmax = member[x[2]]; X, sc, pair = rk[2:]
            inside = None
            if rk not in rbase:   # the record's check, at its first load
                span = (cmax - cmin) * sc; xc = remap.get(X, X)
                v0 = e(OP_IADD, u32, xc, U(cmin))
                a0 = add64(e(OP_IMUL, u32, v0, U(sc)), e(OP_COMPOSITE_EXTRACT, u32, e(OP_UMUL_EXTENDED, pair, v0, U(sc)), 1), remap[bk[0]], remap[bk[1]])
                al = add64(*a0, U(span + 15), U(0))   # the last byte the record's loads read
                inside = AND(AND(e(OP_ULESS_THAN_EQUAL, bty, xc, U(M32 - cmax)), le64(*a0, *al)), AND(le64(slo, shi, *a0), lt64(*al, elo, ehi)))
                dev = add64(*a0, dlo, dhi)
                inside = AND(inside, e(OP_ULESS_THAN_EQUAL, bty, dev[0], U(M32 - span - 15)))   # the loads' device addresses then differ in the low word only
                rbase[rk] = (sel(inside, dev[0], sink[0]), sel(inside, dev[1], sink[1]))
            plo, phi = rbase[rk]
            if c != cmin: plo = e(OP_IADD, u32, plo, U((c - cmin) * sc))
        else:
            # the last byte read (16 of a wide load, 4 n of a run) lies in the entry too, and the load does not wrap: stricter than the wide helper, which tests
            # the first byte only, so the direct path never reads past a pool's end; an address the helper takes and this refuses runs the original code
            lo, hi = remap.get(x[4], x[4]), remap.get(x[5], x[5])
            last = add64(lo, hi, U(4 * n - 1 if n else 15), U(0))
            inside = AND(AND(le64(slo, shi, lo, hi), lt64(*last, elo, ehi)), le64(lo, hi, *last))
            dev = add64(lo, hi, dlo, dhi)
            plo, phi = sel(inside, dev[0], sink[0]), sel(inside, dev[1], sink[1])
        if inside is not None: ok = inside if ok is None else AND(ok, inside)
        if n:
            w = [cast(access(h, *((plo, phi) if k == 0 else add64(plo, phi, U(4 * k), U(0)))), h['word'], u32) for k in range(n)]
            remap[x[2]] = e(OP_COMPOSITE_CONSTRUCT, x[1], *w, *[U(0)] * (4 - n))
        else:
            v = access(h, plo, phi)
            w = [e(OP_COMPOSITE_EXTRACT, u32, v, k) for k in range(4)]
            remap[x[2]] = cast(w[0], u32, x[1]); words[h['words']] = w[1:]
    slow, end = m.new_id(), m.new_id()
    new.extend([[3 << 16 | OP_SELECTION_MERGE, end, 0], [4 << 16 | OP_BRANCH_CONDITIONAL, ok, end, slow], [2 << 16 | OP_LABEL, slow]])
    a, b = m.function_range(ent)   # (the declarations added moved it)
    local = [x for x in body if x[0] & 0xffff == OP_VARIABLE]   # first in the function's first block
    m.ins[a + 2:b - 1] = local + new + [x for x in body if x[0] & 0xffff != OP_VARIABLE] + [[2 << 16 | OP_BRANCH, end], [2 << 16 | OP_LABEL, end]]
    deco = [[x[0], remap[x[1]], *x[2:]] for x in m.ins[:a] if x[0] & 0xffff == OP_DECORATE and x[1] in remap]   # the copy's values decorated as the original's
    if deco:
        at = max(k for k, x in enumerate(m.ins[:a]) if x[0] & 0xffff in (OP_DECORATE, OP_MEMBER_DECORATE)) + 1
        m.ins[at:at] = deco
    m.index()
    return len(sites)


def lower_image_offsets(m):
    """Lower dynamic Offset operands on OpImageFetch instructions to explicit coordinate addition (OpIAdd),
    satisfying Vulkan 1.3 SPIR-V VUID-RuntimeSpirv-Offset-10213."""
    if m._cmod is not None and not (m.quick_flags() & (1 << 3)): return False
    if not m.had(95) or not any(x[0] & 0xffff == 95 and len(x) >= 6 and x[5] & 0x10 for x in m.ins): return lower_sample_offsets(m)
    type_of = {}
    for x in m.ins:
        if len(x) >= 3 and x[1] in m.types:
            type_of[x[2]] = x[1]

    out = []
    changed = False

    for x in m.ins:
        op = x[0] & 0xffff
        if op == 95 and len(x) >= 6:   # 95: OpImageFetch
            mask = x[5]
            if mask & 0x10:   # Offset operand
                off_idx = 6
                if mask & 0x01: off_idx += 1
                if mask & 0x02: off_idx += 1
                if mask & 0x04: off_idx += 2
                if mask & 0x08: off_idx += 1

                offset_id = x[off_idx]
                coord_id = x[4]
                coord_type = type_of.get(coord_id) or type_of.get(offset_id)
                # An array's offset has no component for the layer
                ot = type_of.get(offset_id)
                if m.op(coord_type) == OP_TYPE_VECTOR:
                    elem, n = m.types[coord_type][2:4]
                    if (n == 2 and ot == elem) or (m.op(ot) == OP_TYPE_VECTOR and m.types[ot][2:4] == [elem, n - 1]):
                        zero, padded = m.new_id(), m.new_id()
                        out.insert(m.first_function(), [3 << 16 | OP_CONSTANT_NULL, elem, zero])
                        out.append([5 << 16 | OP_COMPOSITE_CONSTRUCT, coord_type, padded, offset_id, zero])
                        offset_id = padded
                new_coord = m.new_id()
                out.append([5 << 16 | OP_IADD, coord_type, new_coord, coord_id, offset_id])

                new_mask = mask & ~0x10
                new_x = x[:4] + [new_coord]
                if new_mask:
                    new_x.append(new_mask)
                    cur = 6
                    for bit, cnt in [(0x01, 1), (0x02, 1), (0x04, 2), (0x08, 1), (0x10, 1), (0x20, 1), (0x40, 1), (0x80, 1)]:
                        if mask & bit:
                            if bit != 0x10: new_x.extend(x[cur:cur + cnt])
                            cur += cnt
                new_x[0] = (len(new_x) << 16) | op
                out.append(new_x)
                changed = True
                continue
        out.append(x)
    if changed:
        m.ins = out
        m.index()
    return lower_sample_offsets(m) or changed


def txq_extra_components(m):
    """A size query's component past the image's dimensions (TXQ's z of a 2D texture: the translator's GenerateTextureQuerySize extracts texOp.Index from a vector of
    `dimensions` components, which spirv-val refuses: "Vector access is out of bounds") taken as 1, the depth the hardware reports for an image without one (NVN's texture
    header holds depth - 1 = 0 for 2D). Splatoon Raiders: 175 effect vertex shaders (TXQ of their 2D textures with mask 0x7). The translator is where this belongs (open: a
    DMSH_CHAIN change); here so the Vulkan library has these shaders now. → the number of components replaced"""
    cm = m._sync_cmod()
    if cm is not None:
        n = _FAST._txq_extra_components(cm)
        if n: m._invalidate_py()
        return n
    if not m.had(103, 104): return 0
    sizes = {x[2]: x[1] for x in m.ins if x[0] & 0xffff in (103, 104) and len(x) >= 4}   # OpImageQuerySizeLod, OpImageQuerySize: result → its type
    if not sizes: return 0
    i32 = m.find_type(OP_TYPE_INT, 32, 1)
    def past(x):
        if x[0] & 0xffff != OP_COMPOSITE_EXTRACT or len(x) != 5 or x[3] not in sizes or x[1] != i32: return False
        t = sizes[x[3]]
        return x[4] >= (m.types[t][3] if m.op(t) == OP_TYPE_VECTOR else 1)
    bad = [x for x in m.ins if past(x)]
    if not bad: return 0
    one = m.add_const(i32, 1)
    for x in bad: x[:] = [4 << 16 | OP_COPY_OBJECT, x[1], x[2], one]
    n = len(bad)
    return n


IMAGE_OPERAND_WORDS = [(0x01, 1), (0x02, 1), (0x04, 2), (0x08, 1), (0x10, 1), (0x20, 1), (0x40, 1), (0x80, 1)]   # Bias, Lod, Grad, ConstOffset, Offset, ConstOffsets, Sample, MinLod


def lower_sample_offsets(m):
    """A non-constant Offset image operand on OpImageSample{,Dref}{Implicit,Explicit}Lod (Maxwell's TEX .AOFFI with the offsets in a register) moved into the coordinates:
    coord.xy += vec(offset) / the size of the level sampled (Vulkan allows Offset only on gathers without maintenance8, VUID-RuntimeSpirv-Offset-10213; Qualcomm's driver of the
    Adreno 840 has no maintenance8). The level: Lod's value; with Grad, level 0; else OpImageQueryLod's level plus Bias; rounded and clamped to the image's levels. Exact for a
    sample of one level (nearest or bilinear, the level an integer); between two levels the hardware shifts each level by the offset in its own texels, this by the rounded
    level's. Splatoon Raiders' Hoian_UBER pixel shaders (2063291119471f6a, 5e83c6d05463b8b5, ba504f7a86f86d0c): an offset the translator keeps in a Function variable that holds
    a constant on the only path that samples. → whether a sample was changed"""
    OPS = {87: 5, 88: 5, 89: 6, 90: 6}   # opcode → the index of its image operands mask
    def todo_list(): return [k for k, x in enumerate(m.ins) if (x[0] & 0xffff) in OPS and len(x) > OPS[x[0] & 0xffff] and x[OPS[x[0] & 0xffff]] & 0x10]
    if not m.had(*OPS) or not todo_list(): return False
    glsl = ensure_glsl(m)   # every declaration first: they move the instructions below them
    if 50 not in m.caps:   # ImageQuery
        at = max(k for k, x in enumerate(m.ins) if x[0] & 0xffff == OP_CAPABILITY)
        m.ins.insert(at + 1, [2 << 16 | OP_CAPABILITY, 50]); m.caps.append(50)
    f32 = m.add_type(OP_TYPE_FLOAT, 32); i32 = m.add_type(OP_TYPE_INT, 32, 1); v2f = m.add_type(OP_TYPE_VECTOR, f32, 2)
    ivec = {1: i32, **{q: m.add_type(OP_TYPE_VECTOR, i32, q) for q in (2, 3, 4)}}
    c0, c1 = m.add_const(i32, 0), m.add_const(i32, 1)
    type_of = {}
    for x in m.ins:
        if len(x) >= 3 and x[1] in m.types: type_of[x[2]] = x[1]
    todo = todo_list()
    lowered = {}
    for k in todo:
        x = m.ins[k]; op = x[0] & 0xffff; mi = OPS[op]; mask = x[mi]
        si, coord = x[3], x[4]
        img_t = m.types[type_of[si]][2]; it = m.types[img_t]
        dim, arrayed = it[3], it[5]
        n = {0: 1, 1: 2, 2: 3}.get(dim)
        if n is None: continue   # Offset is not allowed on cube images, nor on other dimensions
        pos, cur = {}, mi + 1
        for bit, cnt in IMAGE_OPERAND_WORDS:
            if mask & bit: pos[bit] = cur; cur += cnt
        pre = []
        def em(o, ty, *ops):
            r = m.new_id(); pre.append([(3 + len(ops)) << 16 | o, ty, r, *ops]); return r
        img = em(100, img_t, si)   # OpImage
        if 0x02 in pos: lv = x[pos[0x02]]
        elif 0x04 in pos: lv = None
        else:
            lv = em(OP_COMPOSITE_EXTRACT, f32, em(105, v2f, si, coord), 0)   # OpImageQueryLod: the level accessed
            if 0x01 in pos: lv = em(OP_FADD, f32, lv, x[pos[0x01]])
            if 0x80 in pos: lv = em(OP_EXT_INST, f32, glsl, 40, lv, x[pos[0x80]])   # FMax with MinLod: the least level sampled
        if lv is None: level = c0
        else:
            top = em(130, i32, em(106, i32, img), c1)   # OpISub(OpImageQueryLevels, 1)
            level = em(OP_EXT_INST, i32, glsl, 45, em(110, i32, em(OP_EXT_INST, f32, glsl, 1, lv)), c0, top)   # SClamp(ConvertFToS(Round(lv)), 0, levels - 1)
        nq = n + arrayed
        size = em(103, ivec[nq], img, level)   # OpImageQuerySizeLod
        off = x[pos[0x10]]
        ct = type_of[coord]; nc = m.types[ct][3] if m.op(ct) == OP_TYPE_VECTOR else 1
        comps = [em(OP_COMPOSITE_EXTRACT, f32, coord, c) for c in range(nc)] if nc > 1 else [coord]
        for c in range(n):
            sc = size if nq == 1 else em(OP_COMPOSITE_EXTRACT, i32, size, c)
            oc = off if n == 1 else em(OP_COMPOSITE_EXTRACT, i32, off, c)
            comps[c] = em(OP_FADD, f32, comps[c], em(136, f32, em(111, f32, oc), em(111, f32, sc)))   # + float(offset) / float(size)
        nco = comps[0] if nc == 1 else em(OP_COMPOSITE_CONSTRUCT, ct, *comps)
        nm = mask & ~0x10
        y = x[:4] + [nco] + x[5:mi]
        if nm:
            y.append(nm)
            for bit, cnt in IMAGE_OPERAND_WORDS:
                if mask & bit and bit != 0x10: y.extend(x[pos[bit]:pos[bit] + cnt])
        y[0] = len(y) << 16 | op
        lowered[k] = pre + [y]
    if not lowered: return False
    out = []
    for k, x in enumerate(m.ins): out.extend(lowered.get(k, [x]))
    m.ins = out; m.index()
    return True


def _dominance(blks, preds):
    """A test dominates(a, b) for a function's blocks (blks in order, the first the entry; preds {block: its predecessors}) that answers as the maximal fixed point of
    dom(b) = {b} | the intersection of dom(p) over b's predecessors, with dom(entry) = {entry} and dom(b) = {b} for a block without predecessors: the dominator tree
    (Cooper, Harvey and Kennedy's iteration) of the blocks reachable from those roots, and every block dominating one that no root reaches (a cycle entered only from
    itself, whose set the fixed point leaves full). Memory O(blocks); the sets of the fixed point were O(blocks^2): 16.5 GB on a 10 MB compute module"""
    roots = [blks[0]] + [b for b in blks[1:] if not preds[b]]
    succs = {b: [] for b in blks}
    for b in blks[1:]:
        for p in preds[b]: succs[p].append(b)
    post, seen = [], set(roots)
    for r in roots:   # postorder, iteratively (a module has tens of thousands of blocks)
        stack = [(r, iter(succs[r]))]
        while stack:
            b, it = stack[-1]
            for s in it:
                if s not in seen: seen.add(s); stack.append((s, iter(succs[s]))); break
            else: post.append(b); stack.pop()
    num = {b: i for i, b in enumerate(post)}   # postorder number; the virtual root above every root is len(post)
    top = len(post); idom = {r: top for r in roots}
    order = [b for b in reversed(post) if b not in idom]
    def meet(a, b):
        while a != b:
            while a < b: a = num_idom[a]
            while b < a: b = num_idom[b]
        return a
    num_idom = {top: top}
    for r in roots: num_idom[num[r]] = top
    chg = True
    while chg:
        chg = False
        for b in order:
            nb = num[b]; new = None
            for p in preds[b]:
                np_ = num.get(p)
                if np_ is None or np_ not in num_idom: continue   # a predecessor no root reaches (its set is full), or not reached yet
                new = np_ if new is None else meet(np_, new)
            if new is not None and num_idom.get(nb) != new: num_idom[nb] = new; chg = True
    kids = collections.defaultdict(list)
    for n, d in num_idom.items():
        if n != top: kids[d].append(n)
    pre, out_, t = {}, {}, 0
    stack = [(top, False)]
    while stack:   # entry and exit times in the dominator tree
        n, done = stack.pop()
        if done: out_[n] = t; t += 1; continue
        pre[n] = t; t += 1; stack.append((n, True)); stack.extend((k, False) for k in kids[n])
    def dominates(a, b):
        nb = num.get(b)
        if nb is None: return True   # no root reaches b: every block is in its set
        na = num.get(a)
        if na is None: return False
        return pre[na] <= pre[nb] and out_[nb] <= out_[na]
    return dominates


CAP_GROUP_NON_UNIFORM_ARITHMETIC, OP_GROUP_NON_UNIFORM_BALLOT = 63, 339
BALLOT = 5 << 16 | OP_GROUP_NON_UNIFORM_BALLOT
# a reduction step's (opcode, GLSL.std.450 instruction or None) → (the group operation, the value that changes nothing)
_REDUCE_OPS = {(OP_IADD, None): (349, 0), (OP_BITWISE_AND, None): (359, 0xffffffff), (OP_BITWISE_OR, None): (360, 0), (OP_BITWISE_XOR, None): (361, 0),
               (OP_EXT_INST, 39): (353, 0x7fffffff), (OP_EXT_INST, 38): (354, 0xffffffff), (OP_EXT_INST, 42): (356, 0x80000000), (OP_EXT_INST, 41): (357, 0)}   # SMin, UMin, SMax, UMax


def warp_reduces(m):
    """The translator's REDUX (InstEmitAmpereTensor.cs ARedux) through the device's own reductions. It reduces a value over the active lanes of a 32-lane warp as 32 subgroup
    shuffles, lane n's combined when bit n of the warp's half of the ballot is set; Turnip has no shuffle instruction and makes each a loop of rotates, so one REDUX is 32
    loops (the plant and prepass task and mesh shaders of Ocarina of Time). A 64-lane subgroup holds two warps, so the value goes through two whole-subgroup reductions, one
    for each half with the operation's neutral value from the other half's lanes, and a lane takes its half's. (One clustered reduction would do, but Qualcomm's driver has
    none.) The whole chain has to match, in one block, the ballot with it: the active lanes are then the same for all of it. → the reductions replaced"""
    if m._cmod is not None and not (m.quick_flags() & (1 << 4)): return 0
    glsl = glsl_imports(m)
    lane_var = m.builtin_var(SC_INPUT, BUILTIN_SUBGROUP_LOCAL_INVOCATION_ID)[0]
    if lane_var is None or not any(x[0] == BALLOT for x in m.ins): return 0
    defs, block, blk = {}, {}, None
    for x in m.ins:
        op = x[0] & 0xffff
        if op == OP_LABEL: blk = x[1]
        if op not in NO_RESULT_OPS and len(x) > 2: defs[x[2]] = x; block[x[2]] = blk
    def bare(i):
        while i in defs and defs[i][0] & 0xffff in (OP_BITCAST, OP_COPY_OBJECT): i = defs[i][3]
        return i
    def args(i, op):   # an instruction's two operands, when the value is that instruction's
        x = defs.get(bare(i)); return (bare(x[3]), bare(x[4])) if x and x[0] & 0xffff == op else None
    def cval(i):
        i = bare(i); return m.consts[i][1][0] if i in m.consts and len(m.consts[i][1]) == 1 else None
    def masked(i, op, c):   # the other operand of `i op c`
        a = args(i, op)
        return next((p for p, q in (a, a[::-1]) if cval(q) == c), None) if a else None
    def is_lane(i): x = defs.get(bare(i)); return bool(x) and x[0] & 0xffff == OP_LOAD and x[3] == lane_var
    def shuffled(i, lane):   # value, when i is the shuffle of it from the warp's lane
        x = defs.get(bare(i))
        if not x or x[0] & 0xffff != OP_GROUP_NON_UNIFORM_SHUFFLE or cval(x[3]) != SCOPE_SUBGROUP: return None
        k = masked(x[5], OP_BITWISE_OR, lane) if lane else x[5]
        k = masked(k, OP_BITWISE_AND, 0xffffffe0) if k else None
        return bare(x[4]) if k and is_lane(k) else None
    def tested(i, lane):   # the mask, when i tests its bit for the lane
        k = masked(i, OP_INOT_EQUAL, 0); k = masked(k, OP_BITWISE_AND, 1) if k else None
        if not k or not lane: return k
        a = args(k, OP_SHR_LOGICAL); return a[0] if a and cval(a[1]) == lane else None
    def warp_ballot(i):   # the word of the active lanes' ballot that holds this lane's warp
        x = defs.get(bare(i))
        if not x or x[0] & 0xffff != OP_SELECT: return False
        k = masked(x[3], OP_INOT_EQUAL, 0); k = masked(k, OP_BITWISE_AND, 32) if k else None
        if not k or not is_lane(k): return False
        for v, word in ((x[4], 1), (x[5], 0)):
            y = defs.get(bare(v)); b = defs.get(y[3]) if y and y[0] & 0xffff == OP_COMPOSITE_EXTRACT and y[4:] == [word] else None
            if not b or b[0] & 0xffff != OP_GROUP_NON_UNIFORM_BALLOT or cval(b[3]) != SCOPE_SUBGROUP or b[4] not in true or block[b[2]] != block[x[2]]: return False
        return True
    true = {x[2] for x in m.ins if x[0] & 0xffff == 41}   # OpConstantTrue
    def match(x):   # a REDUX's last select → (the value, the group operation, its neutral value)
        mask = tested(x[3], 31)
        if not mask or not warp_ballot(mask): return None
        kind = value = None; here = block[x[2]]
        for lane in range(31, 0, -1):
            if x[0] & 0xffff != OP_SELECT or tested(x[3], lane) != mask or block[x[2]] != here: return None
            acc = bare(x[5]); y = defs.get(bare(x[4])); op = y[0] & 0xffff if y else None
            if op == OP_EXT_INST and y[3] in glsl and len(y) == 7: step, pair = (op, y[4]), (bare(y[5]), bare(y[6]))
            elif op is not None and (op, None) in _REDUCE_OPS: step, pair = (op, None), (bare(y[3]), bare(y[4]))
            else: return None
            if acc not in pair or step not in _REDUCE_OPS or kind not in (None, step): return None
            kind = step; got = shuffled(pair[1] if pair[0] == acc else pair[0], lane)
            if got is None or value not in (None, got) or block[bare(pair[1] if pair[0] == acc else pair[0])] != here: return None
            value = got; x = defs.get(acc)
            if not x: return None
        group, neutral = _REDUCE_OPS[kind]
        if x[0] & 0xffff != OP_SELECT or tested(x[3], 0) != mask or block[x[2]] != here or shuffled(x[4], 0) != value or block[bare(x[4])] != here or cval(x[5]) != neutral: return None
        return value, group, neutral
    found = {x[2]: got for x in m.ins if x[0] & 0xffff == OP_SELECT for got in [match(x)] if got}
    if not found: return 0
    u32 = m.add_type(OP_TYPE_INT, 32, 0); C = {v: m.add_const(u32, v) for v in {SCOPE_SUBGROUP, 32, 0, *(n for _, _, n in found.values())}}
    bty = next(x[1] for x in m.ins if x[0] & 0xffff == OP_TYPE_BOOL)
    out = []
    for x in m.ins:
        if x[0] & 0xffff != OP_SELECT or x[2] not in found: out.append(x); continue
        value, group, neutral = found[x[2]]
        def e(op, ty, *a): i = m.new_id(); out.append([(3 + len(a)) << 16 | op, ty, i, *a]); return i
        v = e(OP_BITCAST, u32, value) if defs[value][1] != u32 else value
        high = e(OP_INOT_EQUAL, bty, e(OP_BITWISE_AND, u32, e(OP_LOAD, u32, lane_var), C[32]), C[0])
        lo = e(group, u32, C[SCOPE_SUBGROUP], 0, e(OP_SELECT, u32, high, C[neutral], v))
        hi = e(group, u32, C[SCOPE_SUBGROUP], 0, e(OP_SELECT, u32, high, v, C[neutral]))
        r = e(OP_SELECT, u32, high, hi, lo)
        out.append([4 << 16 | (OP_COPY_OBJECT if x[1] == u32 else OP_BITCAST), x[1], x[2], r])
    m.ins = out
    _drop_unread(m, {OP_GROUP_NON_UNIFORM_SHUFFLE, OP_GROUP_NON_UNIFORM_BALLOT, OP_SELECT, OP_BITCAST, OP_COPY_OBJECT, OP_EXT_INST, OP_IADD, OP_BITWISE_AND, OP_BITWISE_OR,
                     OP_BITWISE_XOR, OP_SHR_LOGICAL, OP_INOT_EQUAL, OP_COMPOSITE_EXTRACT})
    m.ins.insert(max(k for k, x in enumerate(m.ins) if x[0] & 0xffff == OP_CAPABILITY) + 1, [2 << 16 | OP_CAPABILITY, CAP_GROUP_NON_UNIFORM_ARITHMETIC])
    m.index()
    return len(found)


def _drop_unread(m, ops):
    """The instructions of these (without side effects) nothing reads, from a chain's end back to its start"""
    first = m.first_function()
    def ids(x):   # (what may be an id: a literal counted as one keeps an instruction at worst)
        op = x[0] & 0xffff
        return x[1:4] if op == OP_COMPOSITE_EXTRACT else x[1:4] + x[5:] if op == OP_EXT_INST else x[1:]
    uses = collections.Counter(itertools.chain.from_iterable(map(ids, m.ins[first:])))
    keep, gone = [], set()
    for x in reversed(m.ins[first:]):
        if x[0] & 0xffff in ops and uses[x[2]] == 1:
            gone.add(x[2])
            for v in ids(x): uses[v] -= 1
        else: keep.append(x)
    keep.reverse()
    m.ins = [x for x in m.ins[:first] if x[0] & 0xffff not in (OP_NAME, OP_DECORATE) or x[1] not in gone] + keep


GLSL_FABS = 4
SUPPORT_RENDER_SCALE = 5   # Ryujinx's SupportBufferField.RenderScale: the support buffer struct's member of the render scales


def scale_identity(m):
    """Calls of the translator's render-scale helpers (Ryujinx HelperFunctionManager TexelFetchScale, TextureSizeUnscale; TexturePass inserts one a coordinate or size
    component of every texel fetch, image access and size query) replaced by their first argument. Each helper begins `if (render_scale[i] == 1.0) return input;`, and the
    support buffer's render scales are always 1.0 (dmsh_abi_vk.h DMSH_VK_KIND_SUPPORT; vka_bind.c vka_support_fill), so every call returns its input. The calls cost
    the driver's compiler, not the GPU: Pokopia's compute shader af8f64d9f5542ef2 walks a list with 2,612 dependent fetches, each scaled by two calls of a helper with a
    branch (5,224 calls, 1.6 MB of SPIR-V), and Qualcomm's compiler took 60-77 s on it, its memory maps past vm.max_map_count on System Driver v800.72 (the process aborted);
    without the calls, 3.7 s (docs/reference/memory.md "One driver compile can fill the process's memory maps alone"). A helper is recognised by its first block alone:
    a float loaded from the support buffer's render scales (or its absolute value) compared equal to 1.0, branching to a block that returns the first parameter, whose
    type is the function's result type. The helpers left without callers are removed. → calls replaced"""
    cm = m._sync_cmod()
    if cm is not None:
        if m.fn_count() <= 1 or not (m.quick_flags() & (1 << 7)): return 0
        n = _FAST._scale_identity(cm)
        if n: m._invalidate_py()
        return n
    sup = {v for v, (ptr, sc) in m.vars.items() if m.names.get(v) == 'support_buffer' and sc == SC_UNIFORM}
    if not sup: return 0
    glsl = glsl_imports(m)
    ones = {c for c, (t, v) in m.consts.items() if m.op(t) == OP_TYPE_FLOAT and v == [0x3f800000]}
    helpers = set()
    for a, e in m.functions():
        x = m.ins[a]
        if x[2] == m.entry_function(): continue
        body = m.ins[a:e + 1]
        params = [y[2] for y in body if y[0] & 0xffff == OP_FUNCTION_PARAMETER]
        ptype = [y[1] for y in body if y[0] & 0xffff == OP_FUNCTION_PARAMETER]
        if not params or ptype[0] != x[1]: continue
        labels = [i for i, y in enumerate(body) if y[0] & 0xffff == OP_LABEL]
        if len(labels) < 2: continue
        first = body[labels[0] + 1:labels[1]]
        defs = {y[2]: y for y in first if len(y) > 2}
        term = first[-1] if first else None
        if not term or term[0] & 0xffff != OP_BRANCH_CONDITIONAL: continue
        cmp_ = defs.get(term[1])
        if not cmp_ or cmp_[0] & 0xffff != OP_FORD_EQUAL: continue
        def scale_load(v):
            y = defs.get(v)
            if y and y[0] & 0xffff == OP_EXT_INST and y[3] in glsl and y[4] == GLSL_FABS: y = defs.get(y[5])
            if not y or y[0] & 0xffff != OP_LOAD: return False
            ac = defs.get(y[3])
            return bool(ac) and ac[0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and ac[3] in sup and len(ac) > 4 and const_int(m, ac[4]) == SUPPORT_RENDER_SCALE
        if not ((cmp_[3] in ones and scale_load(cmp_[4])) or (cmp_[4] in ones and scale_load(cmp_[3]))): continue
        t = next((i for i in labels if body[i][1] == term[2]), None)
        if t is None or t + 1 >= len(body): continue
        ret = body[t + 1]
        if ret[0] & 0xffff != OP_RETURN_VALUE or ret[1] != params[0]: continue
        helpers.add(x[2])
    if not helpers: return 0
    n = 0
    for k, x in enumerate(m.ins):
        if x[0] & 0xffff == OP_FUNCTION_CALL and x[3] in helpers:
            m.ins[k] = [4 << 16 | OP_COPY_OBJECT, x[1], x[2], x[4]]; n += 1
    called = {x[3] for x in m.ins if x[0] & 0xffff == OP_FUNCTION_CALL}
    for f in helpers - called:
        a, e = m.function_range(f)
        del m.ins[a:e + 1]
        m.ins = [y for y in m.ins if not (y[0] & 0xffff == OP_NAME and y[1] == f)]
    m.index()
    return n


PROMOTE_OPS = frozenset((OP_LABEL, OP_BRANCH, OP_BRANCH_CONDITIONAL, OP_SWITCH, OP_VARIABLE, OP_STORE, OP_LOAD))


def _promote_function(m, body, gone):
    """promote_locals for one function's instructions → what is left of them; the variables taken away are added to gone"""
    fvars, inside = set(), False
    for x in body:   # the variables stand first in the first block
        op = x[0] & 0xffff
        if op == OP_VARIABLE:
            if len(x) == 4 and x[3] == SC_FUNCTION and x[2] not in m.decos: fvars.add(x[2])
        elif op == OP_LABEL: inside = True
        elif inside and op not in OP_LINES: break
    if not fvars: return body
    blks = [x[1] for x in body if x[0] == 2 << 16 | OP_LABEL]
    if not blks: return body
    glsl_ids = {x[1] for x in m.ins[:m.first_function()] if (x[0] & 0xffff) == OP_EXT_INST_IMPORT and string_at(x, 2)[0] == 'GLSL.std.450'}
    preds = {b: set() for b in blks}
    bad, stores, loads, unhandled_refs = set(), {}, {}, set()
    blk = None
    for idx, x in enumerate(body):
        op = x[0] & 0xffff
        if not _classify_body_inst(x, glsl_ids, value_only=True)[0]:
            unhandled_refs.update(x[1:])
        if op not in PROMOTE_OPS:
            if not fvars.isdisjoint(x): bad.update(fvars.intersection(x[1:]))
            continue
        if op == OP_LABEL: blk = x[1]
        elif op == OP_BRANCH: preds[x[1]].add(blk)
        elif op == OP_BRANCH_CONDITIONAL: preds[x[2]].add(blk); preds[x[3]].add(blk)
        elif op == OP_SWITCH:
            preds[x[2]].add(blk)
            for t in x[4::2]: preds[t].add(blk)
        if op == OP_VARIABLE and x[2] in fvars: continue
        if op == OP_STORE and len(x) == 3 and x[1] in fvars and x[2] not in fvars:
            if x[1] in stores: bad.add(x[1])
            else: stores[x[1]] = (blk, idx, x[2])
            continue
        if op == OP_LOAD and len(x) == 4 and x[3] in fvars:
            loads.setdefault(x[3], []).append((blk, idx, x[2]))
            continue
        bad.update(fvars.intersection(x[1:]))
    dominates = _dominance(blks, preds)
    good, remap = set(), {}
    for v in fvars - bad:
        ls = loads.get(v, [])
        if v not in stores:
            if not ls: good.add(v)
            continue
        sblk, sidx, val = stores[v]
        if all(dominates(sblk, lblk) and (lblk != sblk or lidx > sidx) and lres not in unhandled_refs for lblk, lidx, lres in ls):
            good.add(v)
            for _, _, lres in ls: remap[lres] = val
    if not good: return body
    gone |= good
    for k in list(remap):
        v = remap[k]
        while v in remap: v = remap[v]
        remap[k] = v
    out, moved = [], remap.keys()
    for x in body:
        op = x[0] & 0xffff
        if op not in PROMOTE_OPS:
            if not moved.isdisjoint(x): _remap_operands(x, remap, glsl_ids, value_only=True)
            out.append(x)
            continue
        if op == OP_VARIABLE and x[2] in good: continue
        if op == OP_STORE and len(x) == 3 and x[1] in good: continue
        if op == OP_LOAD and len(x) == 4 and x[3] in good: continue
        if remap: _remap_operands(x, remap, glsl_ids, value_only=True)
        out.append(x)
    return out


def promote_locals(m):
    """Single-store (or unused) Function variables whose store dominates every load of them replaced by the stored value, so the translator's per-expression temporaries
    and lowered helper arguments do not leave tens of thousands of Function variables for the driver's pre-SSA passes (nir_opt_copy_prop_vars)"""
    lower_image_offsets(m)
    simplify_helpers(m)
    # One pass a function: a variable's own instructions name no other candidate (one that does makes both bad), so taking some away changes no test of the rest, and a
    # second pass over the same function finds nothing.
    def _promote():
        cm = m._sync_cmod()
        if cm is not None:
            if _FAST._promote_locals(cm): m._invalidate_py()
            return
        head, out, gone = m.first_function(), [], set()
        at = head
        for _, end in list(m.functions()):
            out += _promote_function(m, m.ins[at:end + 1], gone); at = end + 1
        if gone: m.ins = [y for y in m.ins[:head] if not (y[0] & 0xffff in (OP_NAME, OP_DECORATE) and y[1] in gone)] + out + m.ins[at:]
        m.index()
    _promote()
    if simplify_helpers(m): _promote()


def _is_dce_pure_py(op, x, glsl_ids, var_sc):
    if len(x) < 3: return False
    if op in _DCE_PURE_OPS: return True
    if op == OP_EXT_INST:
        return len(x) >= 5 and x[3] in glsl_ids and x[4] not in (35, 51, 73, 74, 75)
    if op == OP_LOAD:
        return len(x) == 4 and var_sc.get(x[3]) in (SC_FUNCTION, SC_PRIVATE)
    return False


def fast_opt(m, strip_debug=True, strip_names=True, promote=True, dce=True):
    """Fast SPIR-V cleanup right before serialization: optional single-store local promotion, undecorated OpCopyObject copy propagation, backward DCE on pure SSA ops,
    and stripping of debug/name instructions (OpSource*, OpString, OpLine, OpNoLine, OpModuleProcessed, OpName, OpMemberName). Runs in C++ when libvkspvfast is loaded,
    with an equivalent pure-Python implementation. → number of instructions/items cleaned up"""
    flags = (1 if strip_debug else 0) | (2 if strip_names else 0) | (4 if promote else 0) | (8 if dce else 0)
    if not flags: return 0
    cm = m._sync_cmod()
    if cm is not None:
        n = _FAST._fast_opt(cm, flags)
        if n: m._invalidate_py()
        return n
    changes = 0
    if promote:
        head, out, gone = m.first_function(), [], set()
        at = head
        for _, end in list(m.functions()):
            out += _promote_function(m, m.ins[at:end + 1], gone); at = end + 1
        if gone:
            m.ins = [y for y in m.ins[:head] if not (y[0] & 0xffff in (OP_NAME, OP_DECORATE) and y[1] in gone)] + out + m.ins[at:]
            changes += len(gone)
            m.index()
    head = m.first_function()
    fns = list(m.functions())
    drop_idx, dead_ids = set(), set()
    if dce and fns:
        glsl_ids = {x[1] for x in m.ins[:head] if (x[0] & 0xffff) == OP_EXT_INST_IMPORT and string_at(x, 2)[0] == 'GLSL.std.450'}
        decorated = set()
        def_type = {}
        for x in m.ins[:head]:
            op = x[0] & 0xffff
            if op in _DECORATE_OPS and len(x) >= 2: decorated.add(x[1])
            elif op == 75: decorated.update(x[2:])
            elif op in _GLOBAL_VAL_OPS and len(x) >= 3: def_type[x[2]] = x[1]
        unhandled_refs = set()
        for x in m.ins[head:]:
            handled, _, has_res = _classify_body_inst(x, glsl_ids, value_only=True)
            if not handled: unhandled_refs.update(x[1:])
            elif has_res and len(x) >= 3: def_type[x[2]] = x[1]
        copy_src = {}
        for x in m.ins[head:]:
            if (x[0] & 0xffff) == OP_COPY_OBJECT and len(x) == 4 and x[1] != 0 and x[2] != x[3]:
                if x[2] not in decorated and x[2] not in unhandled_refs and def_type.get(x[3]) == x[1]:
                    copy_src[x[2]] = x[3]
        if copy_src:
            for k in list(copy_src):
                v, guard = copy_src[k], 64
                while v in copy_src and guard > 0: v = copy_src[v]; guard -= 1
                if guard > 0 and v != k: copy_src[k] = v
                else: del copy_src[k]
            if copy_src:
                for x in m.ins[head:]:
                    if (x[0] & 0xffff) == OP_COPY_OBJECT and len(x) == 4 and x[2] in copy_src: continue
                    _remap_operands(x, copy_src, glsl_ids, value_only=True)
        # Backward DCE on function bodies
        var_sc = {v: sc for v, (_, sc) in m.vars.items()}
        use_count = collections.Counter()
        def _ref_ids(x):
            handled, slots, _ = _classify_body_inst(x, glsl_ids, value_only=False)
            return [x[s] for s in slots] if handled else x[1:]
        for x in m.ins[head:]:
            op = x[0] & 0xffff
            if op in (8, 317): continue
            for v in _ref_ids(x): use_count[v] += 1
        for fa, fe in reversed(fns):
            for i in range(fe, fa, -1):
                x = m.ins[i]; op = x[0] & 0xffff
                if _is_dce_pure_py(op, x, glsl_ids, var_sc) and use_count[x[2]] == 0 and x[2] not in decorated:
                    drop_idx.add(i); dead_ids.add(x[2]); changes += 1
                    for v in _ref_ids(x):
                        if use_count[v] > 0: use_count[v] -= 1
            for i in range(fa + 1, fe):
                x = m.ins[i]
                if (x[0] & 0xffff) == OP_VARIABLE and len(x) == 4 and x[3] == SC_FUNCTION and use_count[x[2]] == 0 and x[2] not in decorated:
                    drop_idx.add(i); dead_ids.add(x[2]); changes += 1
    drop_ops = set()
    if strip_debug: drop_ops |= {2, 3, 4, 7, 8, 317, 330}
    if strip_names: drop_ops |= {OP_NAME, 6}
    if drop_idx or drop_ops or dead_ids:
        out = []
        for i, x in enumerate(m.ins):
            if i in drop_idx: continue
            op = x[0] & 0xffff
            if op in drop_ops: changes += 1; continue
            if op in (OP_NAME, 6, OP_DECORATE, OP_MEMBER_DECORATE) and len(x) >= 2 and x[1] in dead_ids: continue
            out.append(x)
        if len(out) != len(m.ins) or changes > 0:
            m.ins = out
            m.index()
    return changes


def hmma_helper(m):
    """The translator's HMMA.16816 helper (HelperFunctionManager.GenerateHmma16816F16) when it has the translator's shape: 11 pointer arguments, one block, 8 + 64 accesses
    of one Workgroup array of u32 used by nothing else, two subgroup barriers → {fid, i32, u32, scratch, barrier}, else None"""
    if m._cmod is not None and not (m.quick_flags() & (1 << 1)): return None
    fid = functions_named(m).get(HMMA_NAME)
    if fid is None: return None
    a, e = m.function_range(fid)
    i32 = m.ins[a][1]
    if m.int_type(i32) != (32, 1): return None
    params = [x for x in m.ins[a + 1:e] if x[0] & 0xffff == OP_FUNCTION_PARAMETER]
    if len(params) != 11 or any(m.types.get(p[1], [0, 0, 0, 0])[2:4] != [SC_FUNCTION, i32] for p in params): return None
    body = m.ins[a + 1 + len(params):e]
    if sum(1 for x in body if x[0] & 0xffff == OP_LABEL) != 1: return None
    chains = [x for x in body if x[0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN)]
    if len(chains) != 8 + 64 or len({x[3] for x in chains}) != 1: return None
    scratch = chains[0][3]; pwu = chains[0][1]
    if m.vars.get(scratch, (0, 0))[1] != SC_WORKGROUP or m.types.get(pwu, [0, 0, 0])[2] != SC_WORKGROUP: return None
    u32 = m.pointee(pwu)[1]; arr = m.pointee(m.vars[scratch][0])[1]
    if m.int_type(u32) != (32, 0) or m.op(arr) != OP_TYPE_ARRAY or m.types[arr][2] != u32 or m.consts[m.types[arr][3]][1][0] % 4: return None
    if any(scratch in x[1:] for k, x in enumerate(m.ins) if not (a <= k <= e) and not (x[0] & 0xffff in (OP_NAME, OP_DECORATE, OP_VARIABLE) or 19 <= x[0] & 0xffff <= 52)):
        return None   # the scratch array is the helper's alone
    groups, cur = [], None   # runs of barrier instructions: two equal ones (the translator's subgroupBarrier, or a memory barrier and an execution barrier)
    for x in body:
        if x[0] & 0xffff in (OP_CONTROL_BARRIER, OP_MEMORY_BARRIER):
            if cur is None: cur = []; groups.append(cur)
            cur.append(list(x))
        else: cur = None
    if len(groups) != 2 or groups[0] != groups[1]: return None
    return {'fid': fid, 'i32': i32, 'u32': u32, 'scratch': scratch, 'barrier': groups[0]}


def hmma_lds(m, keep=None):
    """Every call of the translator's HMMA.16816 helper (f16 sources and accumulator) replaced at its call site, with the gathers of A and B shared by the calls of a block
    that take the same fragments. The translator's body stores the lane's 8 fragment words into its warp's 256-word block of the scratch array, then reads 64 words one by one
    (both rows of A, both columns of B, for each output) and converts each half: 240 calls in agl's upscaler network on Donkey Kong Bananza, 35 ms a dispatch on the Adreno
    840 with Qualcomm's driver, 29 ms on Turnip (with its shuffles). Here the block is uvec4 rows: A row-major (16 rows of 8 words) and B transposed (8 rows), each row's k
    words in the order (k-word t, t + 4) for t = 0..3 so a lane's two words of a row are adjacent; C stays in the lane, which is the only one to need it. A gather is the
    stores, a subgroup barrier, 8 uvec4 reads (the lane's two rows of A and two columns of B, converted to f32 once), a barrier; a call whose A (or B) fragments are those of
    an earlier call in the block (the same value numbers, BlockValues) reuses its rows: agl's network multiplies two A tiles by two B tiles, so 8 calls gather 4 A and 6 B.
    The arithmetic is the translator's (f32 FMAs from C over k in order, one rounding to f16), so D is bit for bit the same. 8.0 ms instead of 35 on Qualcomm's driver,
    10.7 ms instead of 29 on Turnip (with shuffle_lds; 13 ms with the translator's body). The helper function is removed.
    The rows kept for later calls are bounded: after each call only the `keep` tiles (HMMA_KEEP) needed soonest stay (Belady's order over the block's calls, known here),
    and a tile needed again after it was dropped is gathered again. Kept tiles are live f32 registers (32 a tile): agl's network on Ocarina of Time multiplies 132 tiles in
    192 calls of one block, and keeping all of them (up to 11 live at once) made Qualcomm's driver spill 36 KB an invocation (57 ms a dispatch; 5.8 ms keeping 3, which
    gathers 192 tiles instead of 132; 7.8 ms keeping 4, 36 ms keeping 6; 9.0 ms keeping none). Caching the packed words instead and converting at each use was slower
    (the driver merges the conversions back). D is the same bits whatever is kept. HMMA_KEEP is 2, not 3: on Turnip, OoT's network takes 7.2 ms keeping 2 and 23.7
    keeping 3 (6.1 and 5.8 on Qualcomm's), and Splatoon Raiders' (372 calls on 222 tiles in one block, more values live around them) spills keeping 3 on both drivers:
    78 / 120 ms a dispatch (Qualcomm / Turnip) against 48 / 58 keeping 2 and 640 / over a second keeping all; DKB's blocks need no more than 2 (7.8 / 9.1 ms either way).
    → number of calls lowered (0: no helper of the translator's shape; the module is then unchanged)"""
    h = hmma_helper(m)
    if h is None: return 0
    if keep is None: keep = HMMA_KEEP
    fid, i32, u32, scratch = h['fid'], h['i32'], h['u32'], h['scratch']
    glsl = ensure_glsl(m)
    f32 = m.add_type(OP_TYPE_FLOAT, 32); v2f = m.add_type(OP_TYPE_VECTOR, f32, 2); uv4 = m.add_type(OP_TYPE_VECTOR, u32, 4)
    n = m.consts[m.types[m.pointee(m.vars[scratch][0])[1]][3]][1][0]
    arr4 = m.add_type(OP_TYPE_ARRAY, uv4, m.add_const(u32, n // 4))
    p_arr4 = m.add_type(OP_TYPE_POINTER, SC_WORKGROUP, arr4); p_uv4 = m.add_type(OP_TYPE_POINTER, SC_WORKGROUP, uv4); p_u = m.add_type(OP_TYPE_POINTER, SC_WORKGROUP, u32)
    k = next(k for k, x in enumerate(m.ins) if x[0] & 0xffff == OP_VARIABLE and x[2] == scratch)
    x = m.ins.pop(k); x[1] = p_arr4; m._insert_decl(x)   # the scratch array as uvec4s, declared after its new type
    CI = {v: m.add_const(i32, v) for v in (1, 2, 3, 8, 32)}
    CU = {v: m.add_const(u32, v) for v in (0, 1)}
    m.index()
    calls = 0
    def tile_keys(x, V):   # [OpFunctionCall, i32, result, fid, lane, base, a0..a3, b0, b1, c0, c1, d1 (out)] → its A and B tiles' keys
        key = [V.key_of_var(p) for p in x[4:14]]
        return ('A', *key[:6]), ('B', *key[:2], *key[6:8])
    for f in [x[2] for x in m.ins if x[0] & 0xffff == OP_FUNCTION and x[2] != fid]:
        a, e = m.function_range(f)
        seq = []; V = BlockValues(m)   # the tiles of each call in order (the value numbers as the lowering below sees them: its D1 store is a new value)
        for x in m.ins[a:e + 1]:
            if x[0] & 0xffff == OP_FUNCTION_CALL and x[3] == fid:
                seq.append(tile_keys(x, V)); V.see([3 << 16 | OP_STORE, x[14], ('d1', len(seq))])
            else: V.see(x)
        uses = {}   # tile → the call numbers (in this function's order) that take it; a block's tiles never match another block's (BlockValues)
        for i, ks in enumerate(seq):
            for q in ks: uses.setdefault(q, []).append(i)
        out = []; V = BlockValues(m); cache = {}; ci = 0
        def em(op, ty, *ops):
            r = m.new_id(); out.append([(3 + len(ops)) << 16 | op, ty, r, *ops]); return r
        def I(op, p, q): return em(op, i32, p, q)
        def cvt(w):   # a row's 8 words in k order → (lo, hi) f32 pairs
            u = [em(OP_EXT_INST, v2f, glsl, GLSL_UNPACK_HALF_2X16, x) for x in w]
            return [(em(OP_COMPOSITE_EXTRACT, f32, v, 0), em(OP_COMPOSITE_EXTRACT, f32, v, 1)) for v in u]
        def next_use(q, i): return next((j for j in uses[q] if j > i), None)
        for x in m.ins[a:e + 1]:
            op = x[0] & 0xffff
            if op == OP_LABEL: cache = {}
            if not (op == OP_FUNCTION_CALL and x[3] == fid): V.see(x); out.append(x); continue
            args = x[4:15]
            kA, kB = seq[ci]
            need = [q for q in (kA, kB) if q not in cache]
            if need:
                lane, bse = em(OP_LOAD, i32, args[0]), em(OP_LOAD, i32, args[1])
                g = I(OP_SHR_LOGICAL, lane, CI[2]); t = I(OP_BITWISE_AND, lane, CI[3])
                b4 = I(OP_SHR_LOGICAL, bse, CI[2])   # the warp's block in uvec4s: A rows at 2 r, B rows at 32 + 2 n
                vi = I(OP_SHR_LOGICAL, t, CI[1]); c0 = em(OP_BITCAST, u32, I(OP_SHL_LOGICAL, I(OP_BITWISE_AND, t, CI[1]), CI[1])); c1 = em(OP_IADD, u32, c0, CU[1])
                rowA = lambda r: I(OP_IADD, b4, I(OP_SHL_LOGICAL, r, CI[1]))
                rowB = lambda c: I(OP_IADD, b4, I(OP_IADD, CI[32], I(OP_SHL_LOGICAL, c, CI[1])))
                def st(row, w0, w1):   # the lane's k-words t and t + 4 of a row: components 2 (t & 1) and + 1 of its uvec4 t / 2
                    v4 = I(OP_IADD, row, vi)
                    for c, w in ((c0, w0), (c1, w1)): out.append([3 << 16 | OP_STORE, em(OP_ACCESS_CHAIN, p_u, scratch, v4, c), em(OP_BITCAST, u32, w)])
                g8 = I(OP_IADD, g, CI[8])
                if kA in need:
                    st(rowA(g), em(OP_LOAD, i32, args[2]), em(OP_LOAD, i32, args[4]))
                    st(rowA(g8), em(OP_LOAD, i32, args[3]), em(OP_LOAD, i32, args[5]))
                if kB in need: st(rowB(g), em(OP_LOAD, i32, args[6]), em(OP_LOAD, i32, args[7]))
                out.extend(list(b) for b in h['barrier'])
                def ld_row(r0):   # a row's 8 words, read as two uvec4, converted to (lo, hi) f32 pairs in k order
                    w = []
                    for p in range(2):
                        v4 = em(OP_LOAD, uv4, em(OP_ACCESS_CHAIN, p_uv4, scratch, I(OP_IADD, r0, CI[1]) if p else r0))
                        w += [em(OP_COMPOSITE_EXTRACT, u32, v4, c) for c in range(4)]
                    return cvt([w[2 * (kw % 4) + kw // 4] for kw in range(8)])
                if kA in need: cache[kA] = [ld_row(rowA(g)), ld_row(rowA(g8))]
                if kB in need:
                    t2 = I(OP_SHL_LOGICAL, t, CI[1]); cache[kB] = [ld_row(rowB(t2)), ld_row(rowB(I(OP_IADD, t2, CI[1])))]
                out.extend(list(b) for b in h['barrier'])
            A, B = cache[kA], cache[kB]
            d = []
            for q in range(2):   # D rows g, g + 8: the translator's order, C then k = 0..15 per output
                cv = em(OP_EXT_INST, v2f, glsl, GLSL_UNPACK_HALF_2X16, em(OP_BITCAST, u32, em(OP_LOAD, i32, args[8 + q])))
                acc = [em(OP_COMPOSITE_EXTRACT, f32, cv, 0), em(OP_COMPOSITE_EXTRACT, f32, cv, 1)]
                for j in range(2):
                    for kw in range(8):
                        for hh in range(2):
                            acc[j] = em(OP_EXT_INST, f32, glsl, GLSL_FMA, A[q][kw][hh], B[j][kw][hh], acc[j])
                d.append(em(OP_BITCAST, i32, em(OP_EXT_INST, u32, glsl, GLSL_PACK_HALF_2X16, em(OP_COMPOSITE_CONSTRUCT, v2f, *acc))))
            st_out = [3 << 16 | OP_STORE, args[10], d[1]]
            out.append(st_out); V.see(st_out)
            out.append([4 << 16 | OP_COPY_OBJECT, i32, x[2], d[0]])
            nu = {q: next_use(q, ci) for q in cache}   # tiles kept for later calls: at most `keep`, those needed soonest (the others are gathered again)
            cache = {q: v for q, v in cache.items() if nu[q] is not None and q in sorted((q for q in nu if nu[q] is not None), key=nu.get)[:keep]}
            calls += 1; ci += 1
        m.ins[a:e + 1] = out
    a, e = m.function_range(fid)   # the helper, no longer called
    gone = {y[2] for y in m.ins[a:e + 1] if len(y) > 2 and (y[0] & 0xffff) not in NO_RESULT_OPS} | {y[1] for y in m.ins[a:e + 1] if y[0] & 0xffff == OP_LABEL}
    del m.ins[a:e + 1]
    m.ins = [y for y in m.ins if not (y[0] & 0xffff in (OP_NAME, OP_DECORATE) and y[1] in gone)]
    m.index()
    promote_locals(m)
    return calls
