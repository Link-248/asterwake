"""SPIR-V words, instruction operands, module indexes and reflection."""
import collections, struct


# Keep the C source in the shader tools digest. Older stages use the Python implementation.
_WORDS_SOURCE = '0751a2e336e06bc736e5f83be4090c06780710cfd3ceef2f6184452ba29c7a11'
try: import _dmsh_spv as _words
except ModuleNotFoundError as e:
    if e.name != '_dmsh_spv': raise
    _words = None
if getattr(_words, 'source', None) != _WORDS_SOURCE: _words = None

MAGIC = 0x07230203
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
OP_CONSTANT_TRUE, OP_CONSTANT_FALSE, OP_SPEC_CONSTANT, OP_CONSTANT_NULL = 41, 42, 50, 46
OP_IEQUAL, OP_FORD_EQUAL, OP_FUNORD_NOT_EQUAL, OP_FORD_LESS, OP_FORD_GREATER, OP_FORD_LESS_EQUAL, OP_FORD_GREATER_EQUAL = 170, 180, 183, 184, 186, 188, 190
OP_KILL = 252
OP_PTR_ACCESS_CHAIN, DEC_BLOCK_ = 67, 2
OP_FUNCTION_PARAMETER, OP_FUNCTION_CALL = 55, 57
OP_IADD, OP_ISUB, OP_IMUL, OP_SHR_LOGICAL, OP_SHR_ARITH, OP_SHL_LOGICAL, OP_BITWISE_OR, OP_BITWISE_XOR, OP_BITWISE_AND = 128, 130, 132, 194, 195, 196, 197, 198, 199
OP_CONTROL_BARRIER, OP_GROUP_NON_UNIFORM_SHUFFLE = 224, 345
OP_LINES = (8, 317)   # OpLine, OpNoLine
OP_MEMORY_BARRIER, OP_COMPOSITE_CONSTRUCT, OP_TYPE_FUNCTION_ = 225, 80, 33
OP_VECTOR_SHUFFLE, OP_ATOMIC_COMPARE_EXCHANGE, OP_LOOP_MERGE, OP_SELECTION_MERGE, OP_BRANCH, OP_BRANCH_CONDITIONAL, OP_SWITCH = 79, 230, 246, 247, 249, 250, 251
OP_CONVERT_U_TO_PTR, OP_ATOMIC_OR = 120, 241
OP_INOT_EQUAL, OP_PHI, LOOP_DONT_UNROLL = 171, 245, 0x2
OP_VECTOR_INSERT_DYNAMIC, OP_IEQUAL_, OP_ULESS_THAN, OP_ULESS_THAN_EQUAL, OP_LOGICAL_OR, OP_LOGICAL_AND, OP_LOGICAL_NOT = 78, 170, 176, 178, 166, 167, 168
OP_UMUL_EXTENDED, OP_ARRAY_LENGTH, OP_TYPE_MATRIX = 151, 68, 24
# decorations, storage classes, builtins
DEC_SPEC_ID, DEC_BLOCK, DEC_BUFFER_BLOCK, DEC_BUILTIN, DEC_LOCATION, DEC_BINDING, DEC_SET = 1, 2, 3, 11, 30, 33, 34
SC_UNIFORM_CONSTANT, SC_INPUT, SC_UNIFORM, SC_OUTPUT, SC_FUNCTION, SC_PUSH_CONSTANT, SC_STORAGE_BUFFER = 0, 1, 2, 3, 7, 9, 12
BUILTIN_POSITION = 0
SC_PRIVATE = 6
DEC_FLAT = 14
SC_WORKGROUP, SCOPE_SUBGROUP, SEM_ACQ_REL_WORKGROUP = 4, 3, 0x8 | 0x100
BUILTIN_SUBGROUP_SIZE, BUILTIN_SUBGROUP_ID, BUILTIN_SUBGROUP_LOCAL_INVOCATION_ID = 36, 40, 41
SC_PHYSICAL_STORAGE_BUFFER = 5349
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
        if _words is not None and len(data) >= 4096:
            rows = _words.unpack(data)
            if rows is not None:
                self.header, self.ins, self.read_ops = rows
                self.index()
                return
        w = list(struct.unpack('<%dI' % (len(data) // 4), data))
        if w[0] != MAGIC: raise ValueError('not a SPIR-V module (magic)')
        self.header, i, end, ins = w[:5], 5, len(w), []
        add = ins.append
        while i < end:
            k = i + (w[i] >> 16)
            if k == i or k > end: raise ValueError('malformed SPIR-V instruction at word %d' % i)
            add(w[i:k]); i = k
        self.ins = ins
        self.read_ops = frozenset(w & 0xffff for w in {x[0] for x in ins})
        self.index()

    def had(self, *ops):   # whether the module held one of these when it was read: a pass whose instructions no earlier pass adds need not look for them in every shader
        return not self.read_ops.isdisjoint(ops)

    def copy(self):   # Module(self.data()) without packing and reading the words again
        c = object.__new__(Module); c.header, c.ins, c.read_ops = list(self.header), [list(x) for x in self.ins], self.read_ops; c.index()
        return c

    def index(self):
        self.names, self.decos, self.types, self.consts, self.vars, self.caps, self.exts = {}, {}, {}, {}, {}, [], []
        self.entry = None; self.modes = []
        for x in self.ins:
            op = x[0] & 0xffff
            if op == OP_FUNCTION: break
            if op not in INDEXED: continue
            if op == OP_NAME: self.names[x[1]] = string_at(x, 2)[0]
            elif op == OP_DECORATE: self.decos.setdefault(x[1], {})[x[2]] = x[3:]
            elif op == OP_CAPABILITY: self.caps.append(x[1])
            elif op == OP_EXTENSION: self.exts.append(string_at(x, 1)[0])
            elif op == OP_ENTRY_POINT: self.entry = x
            elif op == OP_EXECUTION_MODE: self.modes.append(x[2:])
            elif 19 <= op <= 39: self.types[x[1]] = x
            elif op == OP_CONSTANT: self.consts[x[2]] = (x[1], x[3:])
            elif op == OP_VARIABLE and len(x) >= 4: self.vars[x[2]] = (x[1], x[3])
        ins, variables = self.ins, self.vars
        for a, e in self.functions():   # all a function body adds: its variables, which stand first in its first block
            k = a + 1
            while ins[k][0] & 0xffff != OP_LABEL and k < e: k += 1   # (its parameters)
            for k in range(k + 1, e):   # noqa: B020   (range takes the old k once)
                x = ins[k]; op = x[0] & 0xffff
                if op == OP_VARIABLE: variables[x[2]] = (x[1], x[3])
                elif op not in (8, 317): break   # OpLine, OpNoLine

    def data(self):
        if _words is not None:
            data = _words.pack(self.header, self.ins)
            if data is not None: return data
        w = list(self.header)
        for x in self.ins: w += x
        return struct.pack('<%dI' % len(w), *w)

    def new_id(self):
        i = self.header[3]; self.header[3] += 1; return i

    @property
    def model(self): return EXEC_MODELS.get(self.entry[1]) if self.entry else None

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
            e = _words.function_end(ins, a) if _words is not None else None
            if e is None: e = ins.index(FUNCTION_END, a)
            yield a, e
            a = e + 1

    def uses(self):
        """id → [instruction indices that take it as an operand] (operand positions are not decoded: a literal equal to an id counts too, which only widens the search)"""
        u = {}
        for k, x in enumerate(self.ins):
            for v in x[1:]: u.setdefault(v, []).append(k)
        return u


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


def functions_named(m):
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


def const_int(m, ident):
    c = m.consts.get(ident)
    return c[1][0] if c and m.int_type(c[0]) else None


def block_rows(m, vid):
    """The 16-byte rows of a uniform block declared as vec4[n] (the translator's constant buffers) that the shader reads: (sorted byte offsets of rows read at
    constant indices, whether any index is computed), from the access chains on the variable"""
    rows, dyn = set(), False
    for x in m.ins:
        if x[0] & 0xffff in (OP_ACCESS_CHAIN, OP_IN_BOUNDS_ACCESS_CHAIN) and x[3] == vid:
            if len(x) < 6: dyn = True; continue
            r = const_int(m, x[5])
            if r is None: dyn = True
            else: rows.add(r * 16 + (4 * const_int(m, x[6]) if len(x) > 6 and const_int(m, x[6]) is not None else 0))
        elif x[0] & 0xffff == OP_LOAD and x[3] == vid: dyn = True   # the whole block
    return sorted(rows), dyn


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


# Instructions with no result id, so their ids start at operand 1: OpImageWrite (99) was missing, and a promoted load's use as its image or coordinate was
# not rewritten (promote_locals left 'ID … has not been defined': Orbitals' 189 compute shaders writing a buffer image at a coordinate kept in a local), and
# its coordinate was taken for an instruction's result. The others with id operands: OpCopyMemory (63), OpCopyMemorySized (64), the geometry stream
# instructions (218..221), OpAtomicStore (228), OpEmitMeshTasksEXT (5294), OpSetMeshOutputsEXT (5295)
NO_RESULT_OPS = {OP_STORE, OP_CONTROL_BARRIER, OP_MEMORY_BARRIER, OP_RETURN, OP_RETURN_VALUE, 246, 247, 249, 250, 251, 252, OP_FUNCTION_END,
                 63, 64, OP_IMAGE_WRITE, 218, 219, 220, 221, 228, 5294, 5295}


# [start, stop) of the operands rewritten by promotion. Stop zero means the rest of the instruction.
_OPERANDS = {**dict.fromkeys(NO_RESULT_OPS, (1, 0)), OP_EXT_INST: (5, 0), OP_COMPOSITE_EXTRACT: (3, 4), OP_COMPOSITE_INSERT: (3, 5),
             OP_VECTOR_SHUFFLE: (3, 5), OP_LOOP_MERGE: (1, 1), OP_SELECTION_MERGE: (1, 1), OP_SWITCH: (1, 2)}


def _remap_operands(x, remap):
    a, b = _OPERANDS.get(x[0] & 0xffff, (3, 0))
    for i in range(a, b or len(x)):
        if x[i] in remap: x[i] = remap[x[i]]


_IMAGE_MASK_AT = {87: 5, 88: 5, 89: 6, 90: 6, 91: 5, 92: 5, 93: 6, 94: 6, 95: 5, 96: 6, 97: 6, 98: 5}   # image opcode → the index of its image operands mask (a literal)


def _clone_remap(x, remap):   # _remap_operands, with the literals of a function body's instructions left as they are (memory operands, an image operands mask, a member)
    op = x[0] & 0xffff
    lit = {OP_LOAD: range(4, len(x)), OP_STORE: range(3, len(x)), OP_ARRAY_LENGTH: range(4, len(x))}.get(op) or ([_IMAGE_MASK_AT[op]] if len(x) > _IMAGE_MASK_AT.get(op, 99) else [])
    keep = [(i, x[i]) for i in lit]
    _remap_operands(x, remap)
    for i, v in keep: x[i] = v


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
