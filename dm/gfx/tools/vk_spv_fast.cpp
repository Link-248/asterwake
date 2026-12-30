// Native C++17 SPIR-V post-translation accelerator and fast optimizer for Asterwake's Android Vulkan shader pipeline.
// Loaded via ctypes from dm/gfx/tools/vk_android_spv.py (libvkspvfast.so on Android, libvkspvfast.dylib on macOS).
// Operates directly on flat uint32_t arrays with dense ID-indexed tables (zero per-instruction heap allocations).
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#ifndef _WIN32
#include <dlfcn.h>
#endif
#include <pthread.h>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t SPV_MAGIC = 0x07230203u;

// Opcodes
constexpr uint32_t OP_SOURCE_CONTINUED = 2;
constexpr uint32_t OP_SOURCE = 3;
constexpr uint32_t OP_SOURCE_EXTENSION = 4;
constexpr uint32_t OP_NAME = 5;
constexpr uint32_t OP_MEMBER_NAME = 6;
constexpr uint32_t OP_STRING = 7;
constexpr uint32_t OP_LINE = 8;
constexpr uint32_t OP_EXTENSION = 10;
constexpr uint32_t OP_EXT_INST_IMPORT = 11;
constexpr uint32_t OP_EXT_INST = 12;
constexpr uint32_t OP_MEMORY_MODEL = 14;
constexpr uint32_t OP_ENTRY_POINT = 15;
constexpr uint32_t OP_EXECUTION_MODE = 16;
constexpr uint32_t OP_CAPABILITY = 17;
constexpr uint32_t OP_TYPE_VOID = 19;
constexpr uint32_t OP_TYPE_BOOL = 20;
constexpr uint32_t OP_TYPE_INT = 21;
constexpr uint32_t OP_TYPE_FLOAT = 22;
constexpr uint32_t OP_TYPE_VECTOR = 23;
constexpr uint32_t OP_TYPE_IMAGE = 25;
constexpr uint32_t OP_TYPE_SAMPLER = 26;
constexpr uint32_t OP_TYPE_SAMPLED_IMAGE = 27;
constexpr uint32_t OP_TYPE_ARRAY = 28;
constexpr uint32_t OP_TYPE_RUNTIME_ARRAY = 29;
constexpr uint32_t OP_TYPE_STRUCT = 30;
constexpr uint32_t OP_TYPE_POINTER = 32;
constexpr uint32_t OP_TYPE_LAST = 39;
constexpr uint32_t OP_CONSTANT_TRUE = 41;
constexpr uint32_t OP_CONSTANT_FALSE = 42;
constexpr uint32_t OP_CONSTANT = 43;
constexpr uint32_t OP_CONSTANT_COMPOSITE = 44;
constexpr uint32_t OP_CONSTANT_NULL = 46;
constexpr uint32_t OP_SPEC_CONSTANT_FALSE = 49;
constexpr uint32_t OP_SPEC_CONSTANT = 50;
constexpr uint32_t OP_FUNCTION = 54;
constexpr uint32_t OP_FUNCTION_PARAMETER = 55;
constexpr uint32_t OP_FUNCTION_END = 56;
constexpr uint32_t OP_FUNCTION_CALL = 57;
constexpr uint32_t OP_VARIABLE = 59;
constexpr uint32_t OP_IMAGE_TEXEL_POINTER = 60;
constexpr uint32_t OP_LOAD = 61;
constexpr uint32_t OP_STORE = 62;
constexpr uint32_t OP_COPY_MEMORY = 63;
constexpr uint32_t OP_COPY_MEMORY_SIZED = 64;
constexpr uint32_t OP_ACCESS_CHAIN = 65;
constexpr uint32_t OP_IN_BOUNDS_ACCESS_CHAIN = 66;
constexpr uint32_t OP_PTR_ACCESS_CHAIN = 67;
constexpr uint32_t OP_IN_BOUNDS_PTR_ACCESS_CHAIN = 70;
constexpr uint32_t OP_DECORATE = 71;
constexpr uint32_t OP_MEMBER_DECORATE = 72;
constexpr uint32_t OP_GROUP_DECORATE = 75;
constexpr uint32_t OP_DECORATE_ID = 332;
constexpr uint32_t OP_DECORATE_STRING = 5632;
constexpr uint32_t OP_MEMBER_DECORATE_STRING = 5633;
constexpr uint32_t OP_VECTOR_EXTRACT_DYNAMIC = 77;
constexpr uint32_t OP_VECTOR_SHUFFLE = 79;
constexpr uint32_t OP_COMPOSITE_CONSTRUCT = 80;
constexpr uint32_t OP_COMPOSITE_EXTRACT = 81;
constexpr uint32_t OP_COMPOSITE_INSERT = 82;
constexpr uint32_t OP_COPY_OBJECT = 83;
constexpr uint32_t OP_SAMPLED_IMAGE = 86;
constexpr uint32_t OP_IMAGE_FETCH = 95;
constexpr uint32_t OP_IMAGE_READ = 98;
constexpr uint32_t OP_IMAGE_WRITE = 99;
constexpr uint32_t OP_IMAGE = 100;
constexpr uint32_t OP_IMAGE_QUERY_SIZE_LOD = 103;
constexpr uint32_t OP_IMAGE_QUERY_SIZE = 104;
constexpr uint32_t OP_CONVERT_U_TO_PTR = 120;
constexpr uint32_t OP_BITCAST = 124;
constexpr uint32_t OP_FMUL = 133;
constexpr uint32_t OP_SELECT = 169;
constexpr uint32_t OP_IEQUAL = 170;
constexpr uint32_t OP_FORD_EQUAL = 180;
constexpr uint32_t OP_FUNORD_NOT_EQUAL = 183;
constexpr uint32_t OP_FORD_LESS = 184;
constexpr uint32_t OP_FORD_GREATER = 186;
constexpr uint32_t OP_FORD_LESS_EQUAL = 188;
constexpr uint32_t OP_FORD_GREATER_EQUAL = 190;
constexpr uint32_t OP_EMIT_VERTEX = 218;
constexpr uint32_t OP_EMIT_STREAM_VERTEX = 220;
constexpr uint32_t OP_CONTROL_BARRIER = 224;
constexpr uint32_t OP_MEMORY_BARRIER = 225;
constexpr uint32_t OP_PHI = 245;
constexpr uint32_t OP_LOOP_MERGE = 246;
constexpr uint32_t OP_SELECTION_MERGE = 247;
constexpr uint32_t OP_LABEL = 248;
constexpr uint32_t OP_BRANCH = 249;
constexpr uint32_t OP_BRANCH_CONDITIONAL = 250;
constexpr uint32_t OP_SWITCH = 251;
constexpr uint32_t OP_KILL = 252;
constexpr uint32_t OP_RETURN = 253;
constexpr uint32_t OP_RETURN_VALUE = 254;
constexpr uint32_t OP_NO_LINE = 317;
constexpr uint32_t OP_MODULE_PROCESSED = 330;
constexpr uint32_t OP_GROUP_NON_UNIFORM_BALLOT = 339;
constexpr uint32_t OP_GROUP_NON_UNIFORM_SHUFFLE = 345;
constexpr uint32_t OP_EMIT_MESH_TASKS_EXT = 5294;
constexpr uint32_t OP_SET_MESH_OUTPUTS_EXT = 5295;

// Decorations
constexpr uint32_t DEC_SPEC_ID = 1;
constexpr uint32_t DEC_BLOCK = 2;
constexpr uint32_t DEC_BUFFER_BLOCK = 3;
constexpr uint32_t DEC_BUILTIN = 11;
constexpr uint32_t DEC_LOCATION = 30;
constexpr uint32_t DEC_INDEX = 32;
constexpr uint32_t DEC_BINDING = 33;
constexpr uint32_t DEC_SET = 34;
constexpr uint32_t DEC_PER_PRIMITIVE = 5271;
constexpr uint32_t DEC_NON_UNIFORM = 5300;

// Storage classes
constexpr uint32_t SC_UNIFORM_CONSTANT = 0;
constexpr uint32_t SC_INPUT = 1;
constexpr uint32_t SC_UNIFORM = 2;
constexpr uint32_t SC_OUTPUT = 3;
constexpr uint32_t SC_PRIVATE = 6;
constexpr uint32_t SC_FUNCTION = 7;
constexpr uint32_t SC_PUSH_CONSTANT = 9;
constexpr uint32_t SC_STORAGE_BUFFER = 12;

// Builtins & Caps
constexpr uint32_t BUILTIN_POSITION = 0;
constexpr uint32_t BUILTIN_VIEWPORT_MASK_NV = 5253;
constexpr uint32_t CAP_FLOAT64 = 10;
constexpr uint32_t CAP_READ_WITHOUT_FORMAT = 55;
constexpr uint32_t CAP_WRITE_WITHOUT_FORMAT = 56;
constexpr uint32_t CAP_VIEWPORT_INDEX_LAYER = 5254;
constexpr uint32_t CAP_VIEWPORT_MASK_NV = 5255;
constexpr uint32_t CAP_MESH_SHADING = 5283;
constexpr uint32_t CAP_SHADER_NON_UNIFORM = 5301;
constexpr uint32_t DIM_BUFFER = 5;

// VkDescriptorType
constexpr uint32_t VK_SAMPLER = 0;
constexpr uint32_t VK_COMBINED = 1;
constexpr uint32_t VK_SAMPLED_IMAGE = 2;
constexpr uint32_t VK_STORAGE_IMAGE = 3;
constexpr uint32_t VK_UNIFORM_TEXEL = 4;
constexpr uint32_t VK_STORAGE_TEXEL = 5;
constexpr uint32_t VK_UNIFORM_BUFFER = 6;
constexpr uint32_t VK_STORAGE_BUFFER = 7;

constexpr uint32_t NONE = UINT32_MAX;

inline uint32_t inst_op(uint32_t w) { return w & 0xffffu; }
inline uint32_t inst_len(uint32_t w) { return w >> 16; }
inline uint32_t make_head(uint32_t len, uint32_t op) { return (len << 16) | op; }

bool is_subgroup_op(uint32_t op) {
    if (op >= 333 && op <= 366) return true;
    return op == 4421 || op == 4422 || op == 4428 || op == 4429 || op == 4430 || op == 4432;
}

bool is_subgroup_builtin(uint32_t b) {
    return b == 36 || b == 37 || b == 40 || b == 41 || (b >= 4416 && b <= 4420);
}

bool is_subgroup_cap(uint32_t c) {
    return (c >= 61 && c <= 68) || c == 4423 || c == 4431;
}

bool is_interlock_cap(uint32_t c) {
    return c == 5363 || c == 5372 || c == 5378;
}

bool is_interlock_mode(uint32_t m) {
    return m >= 5366 && m <= 5371;
}

std::string decode_spv_string(const uint32_t* w, uint32_t start, uint32_t end, uint32_t* next_idx = nullptr) {
    std::string out;
    uint32_t i = start;
    while (i < end) {
        uint32_t v = w[i++];
        for (int b = 0; b < 4; ++b) {
            char c = static_cast<char>((v >> (b * 8)) & 0xffu);
            if (c == '\0') {
                if (next_idx) *next_idx = i;
                return out;
            }
            out.push_back(c);
        }
    }
    if (next_idx) *next_idx = i;
    return out;
}

void encode_spv_string(const char* s, std::vector<uint32_t>& dst) {
    size_t n = std::strlen(s) + 1;
    size_t words = (n + 3) / 4;
    for (size_t i = 0; i < words; ++i) {
        uint32_t v = 0;
        for (size_t b = 0; b < 4; ++b) {
            size_t idx = i * 4 + b;
            if (idx < n) v |= static_cast<uint32_t>(static_cast<uint8_t>(s[idx])) << (b * 8);
        }
        dst.push_back(v);
    }
}

void json_escape(const std::string& s, std::string& out) {
    out.push_back('"');
    for (unsigned char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    out.push_back('"');
}

struct DecoEntry {
    uint32_t deco;
    uint32_t val0;
    uint32_t val1;
    uint32_t val_count;
    uint32_t inst_idx;
    uint32_t next;
};

struct SpvMod {
    uint32_t header[5]{};
    std::vector<uint32_t> words;
    std::vector<uint32_t> off;
    uint32_t first_fn = 0;

    // Initial read_ops (like Python's Module.read_ops, preserved across passes)
    uint64_t read_op_mask[10]{};
    std::vector<uint32_t> read_ext_ops;

    // Dense ID-indexed tables (size == bound)
    std::vector<uint32_t> type_inst;
    std::vector<uint32_t> const_inst;
    std::vector<uint32_t> var_inst;
    std::vector<uint32_t> name_inst;
    std::vector<uint32_t> deco_head;
    std::vector<DecoEntry> deco_pool;

    std::vector<uint32_t> global_vars; // declaration order of OpVariable (globals + function locals)
    std::vector<uint32_t> caps;
    std::vector<std::string> exts;
    std::vector<uint32_t> glsl_ids;
    uint32_t entry_inst = NONE;
    std::vector<uint32_t> fn_starts;
    std::vector<uint32_t> fn_ends;

    inline uint32_t bound() const { return header[3]; }
    inline uint32_t new_id() {
        uint32_t id = header[3]++;
        ensure_id_capacity(header[3]);
        return id;
    }

    void ensure_id_capacity(uint32_t b) {
        if (type_inst.size() < b) {
            type_inst.resize(b, NONE);
            const_inst.resize(b, NONE);
            var_inst.resize(b, NONE);
            name_inst.resize(b, NONE);
            deco_head.resize(b, NONE);
        }
    }

    inline const uint32_t* inst_ptr(uint32_t idx) const { return words.data() + off[idx]; }
    inline uint32_t* inst_mut(uint32_t idx) { return words.data() + off[idx]; }

    void record_read_op(uint32_t op) {
        if (op < 640) {
            read_op_mask[op >> 6] |= (uint64_t{1} << (op & 63));
        } else {
            if (std::find(read_ext_ops.begin(), read_ext_ops.end(), op) == read_ext_ops.end()) {
                read_ext_ops.push_back(op);
            }
        }
    }

    bool had_op(uint32_t op) const {
        if (op < 640) return (read_op_mask[op >> 6] & (uint64_t{1} << (op & 63))) != 0;
        return std::find(read_ext_ops.begin(), read_ext_ops.end(), op) != read_ext_ops.end();
    }

    bool load(const uint32_t* data, size_t n, bool record_ops = true) {
        if (n < 5 || data[0] != SPV_MAGIC) return false;
        std::memcpy(header, data, 5 * sizeof(uint32_t));
        words.assign(data + 5, data + n);
        if (record_ops) {
            std::memset(read_op_mask, 0, sizeof(read_op_mask));
            read_ext_ops.clear();
        }
        return parse_offsets(record_ops) && reindex();
    }

    bool parse_offsets(bool record_ops) {
        off.clear();
        off.reserve(words.size() / 4 + 16);
        size_t i = 0, end = words.size();
        while (i < end) {
            uint32_t w = words[i];
            uint32_t len = inst_len(w);
            if (len == 0 || i + len > end) return false;
            off.push_back(static_cast<uint32_t>(i));
            if (record_ops) record_read_op(inst_op(w));
            i += len;
        }
        return true;
    }

    bool reindex() {
        uint32_t b = header[3];
        if (b < 1) b = 1;
        type_inst.assign(b, NONE);
        const_inst.assign(b, NONE);
        var_inst.assign(b, NONE);
        name_inst.assign(b, NONE);
        deco_head.assign(b, NONE);
        deco_pool.clear();
        global_vars.clear();
        caps.clear();
        exts.clear();
        glsl_ids.clear();
        entry_inst = NONE;
        fn_starts.clear();
        fn_ends.clear();

        uint32_t nins = static_cast<uint32_t>(off.size());
        first_fn = nins;
        for (uint32_t idx = 0; idx < nins; ++idx) {
            const uint32_t* x = inst_ptr(idx);
            uint32_t op = inst_op(x[0]);
            uint32_t len = inst_len(x[0]);
            if (op == OP_FUNCTION) {
                first_fn = idx;
                break;
            }
            if (op == OP_NAME && len >= 3 && x[1] < b) {
                name_inst[x[1]] = idx;
            } else if (op == OP_DECORATE && len >= 3 && x[1] < b) {
                DecoEntry de{};
                de.deco = x[2];
                de.val_count = len - 3;
                de.val0 = (len > 3) ? x[3] : 0;
                de.val1 = (len > 4) ? x[4] : 0;
                de.inst_idx = idx;
                de.next = deco_head[x[1]];
                deco_head[x[1]] = static_cast<uint32_t>(deco_pool.size());
                deco_pool.push_back(de);
            } else if (op == OP_CAPABILITY && len >= 2) {
                caps.push_back(x[1]);
            } else if (op == OP_EXTENSION && len >= 2) {
                exts.push_back(decode_spv_string(x, 1, len));
            } else if (op == OP_EXT_INST_IMPORT && len >= 3) {
                if (decode_spv_string(x, 2, len) == "GLSL.std.450") {
                    glsl_ids.push_back(x[1]);
                }
            } else if (op == OP_ENTRY_POINT && len >= 4) {
                entry_inst = idx;
            } else if (op >= OP_TYPE_VOID && op <= OP_TYPE_LAST && len >= 2 && x[1] < b) {
                type_inst[x[1]] = idx;
            } else if (op == OP_CONSTANT && len >= 4 && x[2] < b) {
                const_inst[x[2]] = idx;
            } else if (op == OP_VARIABLE && len >= 4 && x[2] < b) {
                var_inst[x[2]] = idx;
                global_vars.push_back(x[2]);
            }
        }
        // Scan function ranges and function-scope OpVariable declarations (first block prefix)
        uint32_t a = first_fn;
        while (a < nins) {
            const uint32_t* x = inst_ptr(a);
            if (inst_op(x[0]) != OP_FUNCTION) {
                ++a;
                continue;
            }
            uint32_t e = a + 1;
            while (e < nins && inst_op(inst_ptr(e)[0]) != OP_FUNCTION_END) ++e;
            if (e >= nins) break;
            fn_starts.push_back(a);
            fn_ends.push_back(e);
            uint32_t k = a + 1;
            while (k < e && inst_op(inst_ptr(k)[0]) != OP_LABEL) ++k;
            for (uint32_t j = k + 1; j < e; ++j) {
                const uint32_t* y = inst_ptr(j);
                uint32_t op = inst_op(y[0]);
                if (op == OP_VARIABLE && inst_len(y[0]) >= 4 && y[2] < b) {
                    var_inst[y[2]] = j;
                    global_vars.push_back(y[2]);
                } else if (op != OP_LINE && op != OP_NO_LINE) {
                    break;
                }
            }
            a = e + 1;
        }
        return true;
    }

    // Helper queries
    inline uint32_t type_op(uint32_t id) const {
        if (id >= type_inst.size() || type_inst[id] == NONE) return 0;
        return inst_op(inst_ptr(type_inst[id])[0]);
    }

    inline bool pointee(uint32_t ptr_ty, uint32_t& sc, uint32_t& elem) const {
        if (ptr_ty >= type_inst.size() || type_inst[ptr_ty] == NONE) return false;
        const uint32_t* t = inst_ptr(type_inst[ptr_ty]);
        if (inst_op(t[0]) != OP_TYPE_POINTER || inst_len(t[0]) < 4) return false;
        sc = t[2];
        elem = t[3];
        return true;
    }

    inline bool int_type(uint32_t ty, uint32_t& width, uint32_t& sign) const {
        if (ty >= type_inst.size() || type_inst[ty] == NONE) return false;
        const uint32_t* t = inst_ptr(type_inst[ty]);
        if (inst_op(t[0]) != OP_TYPE_INT || inst_len(t[0]) < 4) return false;
        width = t[2];
        sign = t[3];
        return true;
    }

    inline uint32_t scalar_of(uint32_t ty) const {
        if (ty >= type_inst.size() || type_inst[ty] == NONE) return ty;
        const uint32_t* t = inst_ptr(type_inst[ty]);
        return (inst_op(t[0]) == OP_TYPE_VECTOR && inst_len(t[0]) >= 3) ? t[2] : ty;
    }

    inline bool float_vec(uint32_t ty, uint32_t& ncomp, uint32_t& f32) const {
        uint32_t s = scalar_of(ty);
        if (s >= type_inst.size() || type_inst[s] == NONE) return false;
        const uint32_t* st = inst_ptr(type_inst[s]);
        if (inst_op(st[0]) != OP_TYPE_FLOAT || inst_len(st[0]) < 3 || st[2] != 32) return false;
        f32 = s;
        if (type_op(ty) == OP_TYPE_VECTOR) {
            ncomp = inst_ptr(type_inst[ty])[3];
        } else {
            ncomp = 1;
        }
        return true;
    }

    inline std::pair<uint32_t, uint32_t> strip_arrays(uint32_t ty) const {
        uint32_t count = 1;
        while (true) {
            uint32_t op = type_op(ty);
            if (op == OP_TYPE_RUNTIME_ARRAY) {
                count = 0;
                ty = inst_ptr(type_inst[ty])[2];
            } else if (op == OP_TYPE_ARRAY) {
                const uint32_t* x = inst_ptr(type_inst[ty]);
                uint32_t cid = x[3];
                uint32_t n = 0;
                if (cid < const_inst.size() && const_inst[cid] != NONE) {
                    n = inst_ptr(const_inst[cid])[3];
                }
                count *= n;
                ty = x[2];
            } else {
                break;
            }
        }
        return {ty, count};
    }

    inline const DecoEntry* find_deco(uint32_t id, uint32_t deco) const {
        if (id >= deco_head.size()) return nullptr;
        // Note: deco_head stores in reverse declaration order; Python dict keeps LAST decoration for a key,
        // so the head of the reverse list IS the last decoration!
        for (uint32_t e = deco_head[id]; e != NONE; e = deco_pool[e].next) {
            if (deco_pool[e].deco == deco) return &deco_pool[e];
        }
        return nullptr;
    }

    inline bool has_any_deco(uint32_t id) const {
        return id < deco_head.size() && deco_head[id] != NONE;
    }

    inline bool const_int_val(uint32_t id, uint32_t& out) const {
        if (id >= const_inst.size() || const_inst[id] == NONE) return false;
        const uint32_t* c = inst_ptr(const_inst[id]);
        uint32_t w, s;
        if (!int_type(c[1], w, s)) return false;
        out = c[3];
        return true;
    }

    inline bool has_cap(uint32_t c) const {
        return std::find(caps.begin(), caps.end(), c) != caps.end();
    }

    inline bool has_ext(const char* name) const {
        for (const auto& e : exts) if (e == name) return true;
        return false;
    }

    inline bool is_glsl(uint32_t id) const {
        return std::find(glsl_ids.begin(), glsl_ids.end(), id) != glsl_ids.end();
    }

    std::string name_of(uint32_t id) const {
        if (id >= name_inst.size() || name_inst[id] == NONE) return {};
        const uint32_t* x = inst_ptr(name_inst[id]);
        return decode_spv_string(x, 2, inst_len(x[0]));
    }

    uint32_t entry_function() const {
        if (entry_inst == NONE) return 0;
        return inst_ptr(entry_inst)[2];
    }

    void entry_interface(std::vector<uint32_t>& iface) const {
        iface.clear();
        if (entry_inst == NONE) return;
        const uint32_t* x = inst_ptr(entry_inst);
        uint32_t len = inst_len(x[0]);
        uint32_t k = 3;
        decode_spv_string(x, 3, len, &k);
        for (; k < len; ++k) iface.push_back(x[k]);
    }

    bool find_fn_range(uint32_t fid, uint32_t& a, uint32_t& e) const {
        for (size_t i = 0; i < fn_starts.size(); ++i) {
            if (inst_ptr(fn_starts[i])[2] == fid) {
                a = fn_starts[i];
                e = fn_ends[i];
                return true;
            }
        }
        return false;
    }

    uint32_t find_type(uint32_t op, const uint32_t* ops, uint32_t nops) const {
        // Scan declarations in order to match Python's dict iteration order
        for (uint32_t idx = 0; idx < first_fn; ++idx) {
            const uint32_t* x = inst_ptr(idx);
            if (inst_op(x[0]) == op && inst_len(x[0]) == 2 + nops) {
                bool ok = true;
                for (uint32_t j = 0; j < nops; ++j) {
                    if (x[2 + j] != ops[j]) { ok = false; break; }
                }
                if (ok) return x[1];
            }
        }
        return NONE;
    }

    uint32_t find_const(uint32_t ty, uint32_t val) const {
        for (uint32_t idx = 0; idx < first_fn; ++idx) {
            const uint32_t* x = inst_ptr(idx);
            if (inst_op(x[0]) == OP_CONSTANT && inst_len(x[0]) == 4 && x[1] == ty && x[3] == val) {
                return x[2];
            }
        }
        return NONE;
    }

    // Insert raw instruction words before instruction index `at` in `words` (does NOT reindex automatically)
    void insert_raw_at(uint32_t inst_idx, const uint32_t* data, size_t nwords) {
        size_t pos = (inst_idx < off.size()) ? off[inst_idx] : words.size();
        words.insert(words.begin() + static_cast<ptrdiff_t>(pos), data, data + nwords);
        parse_offsets(false);
        reindex();
    }

    uint32_t add_type(uint32_t op, const uint32_t* ops, uint32_t nops) {
        uint32_t id = find_type(op, ops, nops);
        if (id != NONE) return id;
        id = new_id();
        uint32_t buf[16];
        buf[0] = make_head(2 + nops, op);
        buf[1] = id;
        for (uint32_t j = 0; j < nops; ++j) buf[2 + j] = ops[j];
        insert_raw_at(first_fn, buf, 2 + nops);
        return id;
    }

    uint32_t add_type0(uint32_t op) { return add_type(op, nullptr, 0); }
    uint32_t add_type1(uint32_t op, uint32_t a) { uint32_t ops[1] = {a}; return add_type(op, ops, 1); }
    uint32_t add_type2(uint32_t op, uint32_t a, uint32_t b) { uint32_t ops[2] = {a, b}; return add_type(op, ops, 2); }

    uint32_t add_const(uint32_t ty, uint32_t val) {
        uint32_t id = find_const(ty, val);
        if (id != NONE) return id;
        id = new_id();
        uint32_t buf[4] = {make_head(4, OP_CONSTANT), ty, id, val};
        insert_raw_at(first_fn, buf, 4);
        return id;
    }

    uint32_t ensure_glsl() {
        if (!glsl_ids.empty()) return glsl_ids[0];
        uint32_t id = new_id();
        std::vector<uint32_t> ins;
        ins.push_back(0);
        ins.push_back(id);
        encode_spv_string("GLSL.std.450", ins);
        ins[0] = make_head(static_cast<uint32_t>(ins.size()), OP_EXT_INST_IMPORT);
        uint32_t at = first_fn;
        for (uint32_t i = 0; i < first_fn; ++i) {
            if (inst_op(inst_ptr(i)[0]) == OP_MEMORY_MODEL) { at = i; break; }
        }
        insert_raw_at(at, ins.data(), ins.size());
        return id;
    }

    bool builtin_var(uint32_t sc, uint32_t builtin, uint32_t& out_var, int32_t& out_member) const {
        std::vector<uint32_t> iface;
        entry_interface(iface);
        for (uint32_t vid : iface) {
            if (vid >= var_inst.size() || var_inst[vid] == NONE) continue;
            const uint32_t* v = inst_ptr(var_inst[vid]);
            if (v[3] != sc) continue;
            const DecoEntry* d = find_deco(vid, DEC_BUILTIN);
            if (d && d->val_count == 1 && d->val0 == builtin) {
                out_var = vid;
                out_member = -1;
                return true;
            }
            uint32_t psc = 0, ty = 0;
            if (!pointee(v[1], psc, ty)) continue;
            for (uint32_t i = 0; i < first_fn; ++i) {
                const uint32_t* x = inst_ptr(i);
                if (inst_op(x[0]) == OP_MEMBER_DECORATE && inst_len(x[0]) >= 5 &&
                    x[1] == ty && x[3] == DEC_BUILTIN && x[4] == builtin) {
                    out_var = vid;
                    out_member = static_cast<int32_t>(x[2]);
                    return true;
                }
            }
        }
        return false;
    }

    bool subgroup_used() const {
        for (uint32_t i = first_fn; i < off.size(); ++i) {
            if (is_subgroup_op(inst_op(inst_ptr(i)[0]))) return true;
        }
        for (const auto& de : deco_pool) {
            if (de.deco == DEC_BUILTIN && de.val_count >= 1 && is_subgroup_builtin(de.val0)) return true;
        }
        for (uint32_t i = 0; i < first_fn; ++i) {
            const uint32_t* x = inst_ptr(i);
            if (inst_op(x[0]) == OP_MEMBER_DECORATE && inst_len(x[0]) >= 5 &&
                x[3] == DEC_BUILTIN && is_subgroup_builtin(x[4])) {
                return true;
            }
        }
        return false;
    }
};

// Parse a SPIR-V MemoryAccess bitmask at x[pos..len-1].
// Known bits: 0x01 Volatile, 0x02 Aligned(1 literal), 0x04 Nontemporal,
//             0x08 MakePointerAvailable(1 scope ID), 0x10 MakePointerVisible(1 scope ID),
//             0x20 NonPrivatePointer. Returns false on unknown bits or truncated operands.
bool parse_mem_access_slots(const uint32_t* x, uint32_t len, uint32_t& pos,
                            bool include_scope_ids, std::vector<uint32_t>& out) {
    if (pos >= len) return true;
    uint32_t mask = x[pos++];
    if (mask & ~0x3fu) return false;
    if (mask & 0x02u) { // Aligned (LiteralInteger)
        if (pos >= len) return false;
        ++pos;
    }
    if (mask & 0x08u) { // MakePointerAvailable (IdScope)
        if (pos >= len) return false;
        if (include_scope_ids) out.push_back(pos);
        ++pos;
    }
    if (mask & 0x10u) { // MakePointerVisible (IdScope)
        if (pos >= len) return false;
        if (include_scope_ids) out.push_back(pos);
        ++pos;
    }
    return true;
}

// Parse a SPIR-V ImageOperands bitmask at x[pos..len-1].
// All operands carried by defined bits (0x0001..0x17fff) are IDs.
// Returns false on unknown bits or word count mismatch.
bool parse_image_operand_slots(const uint32_t* x, uint32_t len, uint32_t pos,
                               std::vector<uint32_t>& out) {
    if (pos >= len) return true;
    uint32_t mask = x[pos++];
    if (mask & ~0x17fffu) return false;
    auto take = [&](uint32_t n) -> bool {
        if (pos + n > len) return false;
        for (uint32_t k = 0; k < n; ++k) out.push_back(pos++);
        return true;
    };
    if (mask & 0x0001u) { if (!take(1)) return false; } // Bias
    if (mask & 0x0002u) { if (!take(1)) return false; } // Lod
    if (mask & 0x0004u) { if (!take(2)) return false; } // Grad (dx, dy)
    if (mask & 0x0008u) { if (!take(1)) return false; } // ConstOffset
    if (mask & 0x0010u) { if (!take(1)) return false; } // Offset
    if (mask & 0x0020u) { if (!take(1)) return false; } // ConstOffsets
    if (mask & 0x0040u) { if (!take(1)) return false; } // Sample
    if (mask & 0x0080u) { if (!take(1)) return false; } // MinLod
    if (mask & 0x0100u) { if (!take(1)) return false; } // MakeTexelAvailable (IdScope)
    if (mask & 0x0200u) { if (!take(1)) return false; } // MakeTexelVisible (IdScope)
    // 0x0400 NonPrivateTexel, 0x0800 VolatileTexel, 0x1000 SignExtend, 0x2000 ZeroExtend, 0x4000 Nontemporal: 0 operands
    if (mask & 0x10000u) { if (!take(1)) return false; } // Offsets
    return pos == len;
}

// Grammar-driven classifier for function-body SPIR-V instructions (SPIR-V 1.6 / Vulkan 1.3).
// Appends ONLY word indices of ID operands (never ResultType, ResultId, or literal words) to `slots`.
// When `value_only` is true, excludes non-value IDs (callee function IDs, ExtInst set IDs, CFG labels, OpLine string IDs).
// Returns false for any unhandled opcode or unrecognized operand mask so callers skip propagation safely.
bool classify_body_inst(const SpvMod& m, const uint32_t* x, uint32_t len, bool value_only,
                        std::vector<uint32_t>& slots, bool* has_typed_result = nullptr) {
    slots.clear();
    if (has_typed_result) *has_typed_result = false;
    if (len == 0) return false;
    uint32_t op = inst_op(x[0]);

    auto push_range = [&](uint32_t a, uint32_t b) {
        for (uint32_t i = a; i < b; ++i) slots.push_back(i);
    };

    switch (op) {
        // Zero-operand / structural / debug
        case 0: // OpNop
        case OP_FUNCTION_END:
        case OP_LABEL:
        case OP_KILL:
        case OP_RETURN:
        case 255: // OpUnreachable
        case OP_NO_LINE:
        case 4416: // OpTerminateInvocation
        case 5364: // OpBeginInvocationInterlockEXT
        case 5365: // OpEndInvocationInterlockEXT
        case 5380: // OpDemoteToHelperInvocation
            return true;

        case 1: // OpUndef
        case OP_FUNCTION_PARAMETER:
        case 5381: // OpIsHelperInvocationEXT
            if (len != 3) return false;
            if (has_typed_result) *has_typed_result = true;
            return true;

        case OP_LINE: // [head, FileStringId, LineLit, ColLit]
            if (len != 4) return false;
            if (!value_only) slots.push_back(1);
            return true;

        case OP_FUNCTION: // [head, RetTy, FnId, FunctionControlLit, FnTy]
            if (len != 5) return false;
            if (!value_only) slots.push_back(4);
            return true;

        case OP_FUNCTION_CALL: // [head, ResTy, ResId, FnId, Arg0..]
            if (len < 4) return false;
            if (!value_only) slots.push_back(3);
            push_range(4, len);
            if (has_typed_result) *has_typed_result = true;
            return true;

        case OP_VARIABLE: // [head, ResTy, ResId, StorageClassLit, (InitializerId?)]
            if (len != 4 && len != 5) return false;
            if (len == 5) slots.push_back(4);
            if (has_typed_result) *has_typed_result = true;
            return true;

        case OP_EXT_INST: // [head, ResTy, ResId, SetId, InstLit, Op0..]
            // Only GLSL.std.450 is guaranteed to take exclusively IdRef operands after word 4.
            if (len < 5 || !m.is_glsl(x[3])) return false;
            if (!value_only) slots.push_back(3);
            push_range(5, len);
            if (has_typed_result) *has_typed_result = true;
            return true;

        // Memory instructions with optional literal MemoryAccess operand(s)
        case OP_LOAD: { // [head, ResTy, ResId, PtrId, (MemAccess?)]
            if (len < 4) return false;
            slots.push_back(3);
            uint32_t pos = 4;
            if (!parse_mem_access_slots(x, len, pos, !value_only, slots) || pos != len) return false;
            if (has_typed_result) *has_typed_result = true;
            return true;
        }
        case OP_STORE: { // [head, PtrId, ObjId, (MemAccess?)]
            if (len < 3) return false;
            slots.push_back(1);
            slots.push_back(2);
            uint32_t pos = 3;
            return parse_mem_access_slots(x, len, pos, !value_only, slots) && pos == len;
        }
        case OP_COPY_MEMORY: { // [head, TargetPtr, SourcePtr, (MemAccess0?), (MemAccess1?)]
            if (len < 3) return false;
            slots.push_back(1);
            slots.push_back(2);
            uint32_t pos = 3;
            if (pos < len && !parse_mem_access_slots(x, len, pos, !value_only, slots)) return false;
            if (pos < len && !parse_mem_access_slots(x, len, pos, !value_only, slots)) return false;
            return pos == len;
        }
        case OP_COPY_MEMORY_SIZED: { // [head, TargetPtr, SourcePtr, SizeId, (MemAccess0?), (MemAccess1?)]
            if (len < 4) return false;
            slots.push_back(1);
            slots.push_back(2);
            slots.push_back(3);
            uint32_t pos = 4;
            if (pos < len && !parse_mem_access_slots(x, len, pos, !value_only, slots)) return false;
            if (pos < len && !parse_mem_access_slots(x, len, pos, !value_only, slots)) return false;
            return pos == len;
        }

        // Fixed-literal memory / conversion / composite / dot instructions
        case 68:  // OpArrayLength [head, ResTy, ResId, StructPtrId, MemberLit]
        case 123: // OpGenericCastToPtrExplicit [head, ResTy, ResId, PtrId, StorageClassLit]
            if (len != 5) return false;
            slots.push_back(3);
            if (has_typed_result) *has_typed_result = true;
            return true;

        case OP_COMPOSITE_EXTRACT: // [head, ResTy, ResId, CompositeId, LitIdx..]
            if (len < 4) return false;
            slots.push_back(3);
            if (has_typed_result) *has_typed_result = true;
            return true;

        case OP_VECTOR_SHUFFLE:    // [head, ResTy, ResId, Vec1, Vec2, LitComp..]
        case OP_COMPOSITE_INSERT:  // [head, ResTy, ResId, Obj, Composite, LitIdx..]
            if (len < 5) return false;
            slots.push_back(3);
            slots.push_back(4);
            if (has_typed_result) *has_typed_result = true;
            return true;

        case 4450: case 4451: case 4452: // OpSDot, OpUDot, OpSUDot [.., Vec1, Vec2, (PackedFormatLit?)]
            if (len != 5 && len != 6) return false;
            slots.push_back(3);
            slots.push_back(4);
            if (has_typed_result) *has_typed_result = true;
            return true;

        case 4453: case 4454: case 4455: // OpSDotAccSat, OpUDotAccSat, OpSUDotAccSat [.., Vec1, Vec2, Acc, (PackedFormatLit?)]
            if (len != 6 && len != 7) return false;
            slots.push_back(3);
            slots.push_back(4);
            slots.push_back(5);
            if (has_typed_result) *has_typed_result = true;
            return true;

        // Image instructions with optional literal ImageOperands mask
        case 87: case 88: case 91: case 92: case 95: case 98:
        case 305: case 306: case 309: case 310: case 313: case 320:
            if (len < 5) return false;
            slots.push_back(3);
            slots.push_back(4);
            if (!parse_image_operand_slots(x, len, 5, slots)) return false;
            if (has_typed_result) *has_typed_result = true;
            return true;

        case 89: case 90: case 93: case 94: case 96: case 97:
        case 307: case 308: case 311: case 312: case 314: case 315:
            if (len < 6) return false;
            slots.push_back(3);
            slots.push_back(4);
            slots.push_back(5);
            if (!parse_image_operand_slots(x, len, 6, slots)) return false;
            if (has_typed_result) *has_typed_result = true;
            return true;

        case OP_IMAGE_WRITE: // [head, ImgId, CoordId, TexelId, (ImageOperands?)]
            if (len < 4) return false;
            slots.push_back(1);
            slots.push_back(2);
            slots.push_back(3);
            return parse_image_operand_slots(x, len, 4, slots);

        // Control flow & Phi
        case OP_PHI: // [head, ResTy, ResId, (ValId, ParentLabelId)*]
            if (len < 3 || ((len - 3) & 1u) != 0) return false;
            for (uint32_t i = 3; i + 1 < len; i += 2) {
                slots.push_back(i);
                if (!value_only) slots.push_back(i + 1);
            }
            if (has_typed_result) *has_typed_result = true;
            return true;

        case OP_LOOP_MERGE: // [head, MergeLbl, ContinueLbl, LoopControlLit, ...]
            if (len < 4) return false;
            if (!value_only) { slots.push_back(1); slots.push_back(2); }
            return true;

        case OP_SELECTION_MERGE: // [head, MergeLbl, SelectionControlLit]
            if (len < 3) return false;
            if (!value_only) slots.push_back(1);
            return true;

        case OP_BRANCH: // [head, TargetLbl]
            if (len != 2) return false;
            if (!value_only) slots.push_back(1);
            return true;

        case OP_BRANCH_CONDITIONAL: // [head, CondId, TrueLbl, FalseLbl, (WeightsLit0, WeightsLit1?)]
            if (len < 4) return false;
            slots.push_back(1);
            if (!value_only) { slots.push_back(2); slots.push_back(3); }
            return true;

        case OP_SWITCH: // [head, SelectorId, DefaultLbl, (Lit..., TargetLbl)*]
            if (len < 3) return false;
            slots.push_back(1);
            if (!value_only) slots.push_back(2);
            return true;

        case OP_RETURN_VALUE: // [head, ValId]
            if (len != 2) return false;
            slots.push_back(1);
            return true;

        case 256: case 257: // OpLifetimeStart, OpLifetimeStop [head, PtrId, SizeLit]
            if (len != 3) return false;
            slots.push_back(1);
            return true;

        // Group / GroupNonUniform instructions carrying a literal GroupOperation at word 4!
        case 264: case 265: case 266: case 267: case 268: case 269: case 270: case 271: // OpGroup*
        case 342: // OpGroupNonUniformBallotBitCount [head, ResTy, ResId, ScopeId, GroupOpLit, ValueId]
            if (len != 6) return false;
            slots.push_back(3);
            slots.push_back(5);
            if (has_typed_result) *has_typed_result = true;
            return true;

        case 349: case 350: case 351: case 352: case 353: case 354: case 355: case 356:
        case 357: case 358: case 359: case 360: case 361: case 362: case 363: case 364:
            // OpGroupNonUniform{IAdd..LogicalXor}: [head, ResTy, ResId, ScopeId, GroupOpLit, ValueId, (ClusterSizeId?)]
            if (len != 6 && len != 7) return false;
            slots.push_back(3);
            slots.push_back(5);
            if (len == 7) slots.push_back(6);
            if (has_typed_result) *has_typed_result = true;
            return true;

        // All-ID no-result instructions
        case 218: case 219: // OpEmitVertex, OpEndPrimitive
            return len == 1;
        case 220: case 221: // OpEmitStreamVertex, OpEndStreamPrimitive
            if (len != 2) return false;
            slots.push_back(1);
            return true;
        case OP_CONTROL_BARRIER:
        case OP_MEMORY_BARRIER:
        case 228: // OpAtomicStore
        case 260: // OpGroupWaitEvents
        case 319: // OpAtomicFlagClear
        case OP_EMIT_MESH_TASKS_EXT:
        case OP_SET_MESH_OUTPUTS_EXT:
            push_range(1, len);
            return true;

        default:
            break;
    }

    // All-ID result-bearing instructions (verified against SPIR-V 1.6 core grammar: zero literal operands)
    bool all_id_res =
        op == OP_IMAGE_TEXEL_POINTER ||
        op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN ||
        op == OP_PTR_ACCESS_CHAIN || op == OP_IN_BOUNDS_PTR_ACCESS_CHAIN ||
        op == 77 || op == 78 || op == 80 || op == 83 || op == 84 ||
        op == 86 || (op >= 100 && op <= 107) || op == 316 ||
        (op >= 109 && op <= 122) || op == 124 ||
        (op >= 126 && op <= 152) ||
        (op >= 154 && op <= 191) ||
        (op >= 194 && op <= 205) ||
        (op >= 207 && op <= 215) ||
        op == 227 || (op >= 229 && op <= 242) || op == 318 ||
        op == 259 || (op >= 261 && op <= 263) ||
        op == 321 ||
        (op >= 333 && op <= 341) || (op >= 343 && op <= 348) || op == 365 || op == 366 ||
        (op >= 400 && op <= 403) ||
        op == 4421 || op == 4422 || (op >= 4428 && op <= 4430) || op == 4432 ||
        op == 5110 || op == 5111 ||
        op == 5614 || op == 5615 || op == 6035;
    if (all_id_res && len >= 3) {
        push_range(3, len);
        if (has_typed_result) *has_typed_result = true;
        return true;
    }
    return false;
}

// Collect ID-like operands of a function-body instruction (conservative on unhandled opcodes)
void collect_maybe_ids(const SpvMod& m, const uint32_t* x, uint32_t len, std::vector<uint32_t>& out) {
    out.clear();
    std::vector<uint32_t> slots;
    if (classify_body_inst(m, x, len, false, slots)) {
        uint32_t op = inst_op(x[0]);
        if (op == OP_LABEL && len >= 2) out.push_back(x[1]);
        for (uint32_t s : slots) out.push_back(x[s]);
        if (op == OP_SWITCH) {
            for (uint32_t i = 4; i < len; i += 2) out.push_back(x[i]);
        }
        return;
    }
    for (uint32_t i = 1; i < len; ++i) out.push_back(x[i]);
}

// Collect operand IDs referenced by a function-body instruction (conservative on unhandled opcodes).
void collect_operand_ids(const SpvMod& m, const uint32_t* x, uint32_t len, std::vector<uint32_t>& out) {
    out.clear();
    std::vector<uint32_t> slots;
    if (classify_body_inst(m, x, len, false, slots)) {
        for (uint32_t s : slots) out.push_back(x[s]);
        return;
    }
    // Unhandled opcode: treat every operand word as live so DCE never drops a value it may read.
    for (uint32_t i = 1; i < len; ++i) out.push_back(x[i]);
}

// Remap ONLY value ID operands using instruction operand kinds; skip unhandled instructions untouched.
bool remap_operands(const SpvMod& m, uint32_t* x, uint32_t len, const std::vector<uint32_t>& remap,
                    std::vector<uint32_t>& slots) {
    if (!classify_body_inst(m, x, len, true, slots)) return false;
    uint32_t b = static_cast<uint32_t>(remap.size());
    for (uint32_t idx : slots) {
        uint32_t v = x[idx];
        if (v < b && remap[v] != 0) x[idx] = remap[v];
    }
    return true;
}

// Cooper-Harvey-Kennedy dominator tree (exact equivalent of Python's _dominance)
struct DomTree {
    std::vector<int32_t> num;    // blk_idx -> postorder number, or -1 if unreachable from roots
    std::vector<int32_t> tin;    // postorder -> dfs entry
    std::vector<int32_t> tout;   // postorder -> dfs exit

    void build(int32_t nblks, const std::vector<std::vector<int32_t>>& preds) {
        std::vector<int32_t> roots;
        roots.push_back(0);
        for (int32_t b = 1; b < nblks; ++b) {
            if (preds[b].empty()) roots.push_back(b);
        }
        std::vector<std::vector<int32_t>> succs(nblks);
        for (int32_t b = 1; b < nblks; ++b) {
            for (int32_t p : preds[b]) succs[p].push_back(b);
        }
        std::vector<uint8_t> seen(nblks, 0);
        for (int32_t r : roots) seen[r] = 1;
        std::vector<int32_t> post;
        post.reserve(nblks);
        std::vector<std::pair<int32_t, size_t>> stack;
        for (int32_t r : roots) {
            stack.push_back({r, 0});
            while (!stack.empty()) {
                auto& top = stack.back();
                int32_t b = top.first;
                size_t& si = top.second;
                bool pushed = false;
                while (si < succs[b].size()) {
                    int32_t s = succs[b][si++];
                    if (!seen[s]) {
                        seen[s] = 1;
                        stack.push_back({s, 0});
                        pushed = true;
                        break;
                    }
                }
                if (!pushed) {
                    post.push_back(b);
                    stack.pop_back();
                }
            }
        }
        num.assign(nblks, -1);
        int32_t np = static_cast<int32_t>(post.size());
        for (int32_t i = 0; i < np; ++i) num[post[i]] = i;
        int32_t vroot = np;
        std::vector<int32_t> idom(np + 1, -1);
        idom[vroot] = vroot;
        std::vector<uint8_t> is_root(nblks, 0);
        for (int32_t r : roots) {
            is_root[r] = 1;
            idom[num[r]] = vroot;
        }
        auto meet = [&](int32_t a, int32_t b) {
            while (a != b) {
                while (a < b) a = idom[a];
                while (b < a) b = idom[b];
            }
            return a;
        };
        std::vector<int32_t> order;
        order.reserve(np);
        for (int32_t i = np - 1; i >= 0; --i) {
            if (!is_root[post[i]]) order.push_back(post[i]);
        }
        bool chg = true;
        while (chg) {
            chg = false;
            for (int32_t b : order) {
                int32_t nb = num[b];
                int32_t nw = -1;
                for (int32_t p : preds[b]) {
                    int32_t np_ = num[p];
                    if (np_ < 0 || idom[np_] < 0) continue;
                    nw = (nw < 0) ? np_ : meet(np_, nw);
                }
                if (nw >= 0 && idom[nb] != nw) {
                    idom[nb] = nw;
                    chg = true;
                }
            }
        }
        std::vector<std::vector<int32_t>> kids(np + 1);
        for (int32_t i = 0; i < np; ++i) {
            if (idom[i] >= 0) kids[idom[i]].push_back(i);
        }
        tin.assign(np + 1, 0);
        tout.assign(np + 1, 0);
        int32_t t = 0;
        std::vector<std::pair<int32_t, uint8_t>> dfs;
        dfs.push_back({vroot, 0});
        while (!dfs.empty()) {
            auto [node, done] = dfs.back();
            dfs.pop_back();
            if (done) {
                tout[node] = t++;
                continue;
            }
            tin[node] = t++;
            dfs.push_back({node, 1});
            for (int32_t k : kids[node]) dfs.push_back({k, 0});
        }
    }

    inline bool dominates(int32_t a, int32_t b) const {
        int32_t nb = num[b];
        if (nb < 0) return true;
        int32_t na = num[a];
        if (na < 0) return false;
        return tin[na] <= tin[nb] && tout[nb] <= tout[na];
    }
};

// Promote single-store Function variables in all functions (exact equivalent of vk_android_spv._promote_function)
int run_promote_locals_only(SpvMod& m) {
    uint32_t b = m.bound();
    if (m.fn_starts.empty()) return 0;

    std::vector<uint8_t> gone(b, 0);
    int total_promoted = 0;

    // Reusable per-function scratch buffers
    std::vector<uint8_t> is_fvar(b, 0);
    std::vector<uint8_t> is_bad(b, 0);
    std::vector<int32_t> store_blk(b, -1);
    std::vector<uint32_t> store_idx(b, 0);
    std::vector<uint32_t> store_val(b, 0);
    std::vector<uint32_t> load_head(b, NONE);
    struct LoadRec { int32_t blk; uint32_t idx; uint32_t res; uint32_t next; };
    std::vector<LoadRec> load_pool;
    std::vector<int32_t> lbl_to_blk(b, -1);
    std::vector<uint32_t> remap(b, 0);
    std::vector<uint32_t> fvar_list;
    std::vector<uint32_t> remap_list;
    std::vector<uint8_t> unhandled_ref(b, 0);
    std::vector<uint32_t> unhandled_list;
    std::vector<uint32_t> slots;
    slots.reserve(16);

    // Build output body in one flat buffer
    std::vector<uint32_t> body_out;
    body_out.reserve(m.words.size());

    uint32_t prev_end = m.first_fn;
    for (size_t fi = 0; fi < m.fn_starts.size(); ++fi) {
        uint32_t fa = m.fn_starts[fi];
        uint32_t fe = m.fn_ends[fi];
        // Copy any inter-function instructions (e.g. OpNoLine)
        for (uint32_t k = prev_end; k < fa; ++k) {
            const uint32_t* x = m.inst_ptr(k);
            body_out.insert(body_out.end(), x, x + inst_len(x[0]));
        }
        prev_end = fe + 1;

        fvar_list.clear();
        bool inside = false;
        for (uint32_t k = fa; k <= fe; ++k) {
            const uint32_t* x = m.inst_ptr(k);
            uint32_t op = inst_op(x[0]);
            if (op == OP_VARIABLE) {
                if (inst_len(x[0]) == 4 && x[3] == SC_FUNCTION && x[2] < b && !m.has_any_deco(x[2])) {
                    is_fvar[x[2]] = 1;
                    fvar_list.push_back(x[2]);
                }
            } else if (op == OP_LABEL) {
                inside = true;
            } else if (inside && op != OP_LINE && op != OP_NO_LINE) {
                break;
            }
        }
        if (fvar_list.empty()) {
            const uint32_t* p0 = m.words.data() + m.off[fa];
            const uint32_t* p1 = m.words.data() + m.off[fe] + inst_len(m.inst_ptr(fe)[0]);
            body_out.insert(body_out.end(), p0, p1);
            continue;
        }

        // Collect blocks in order
        std::vector<uint32_t> blks;
        for (uint32_t k = fa; k <= fe; ++k) {
            const uint32_t* x = m.inst_ptr(k);
            if (x[0] == make_head(2, OP_LABEL) && x[1] < b) {
                lbl_to_blk[x[1]] = static_cast<int32_t>(blks.size());
                blks.push_back(x[1]);
            }
        }
        if (blks.empty()) {
            for (uint32_t v : fvar_list) is_fvar[v] = 0;
            const uint32_t* p0 = m.words.data() + m.off[fa];
            const uint32_t* p1 = m.words.data() + m.off[fe] + inst_len(m.inst_ptr(fe)[0]);
            body_out.insert(body_out.end(), p0, p1);
            continue;
        }

        int32_t nblks = static_cast<int32_t>(blks.size());
        std::vector<std::vector<int32_t>> preds(nblks);
        load_pool.clear();
        unhandled_list.clear();
        int32_t cur_blk = -1;

        for (uint32_t k = fa; k <= fe; ++k) {
            const uint32_t* x = m.inst_ptr(k);
            uint32_t len = inst_len(x[0]);
            uint32_t op = inst_op(x[0]);
            uint32_t rel_idx = k - fa;
            if (!classify_body_inst(m, x, len, true, slots)) {
                for (uint32_t i = 1; i < len; ++i) {
                    if (x[i] < b && !unhandled_ref[x[i]]) {
                        unhandled_ref[x[i]] = 1;
                        unhandled_list.push_back(x[i]);
                    }
                }
            }
            if (op == OP_LABEL) {
                cur_blk = (len >= 2 && x[1] < b) ? lbl_to_blk[x[1]] : -1;
                if (len >= 2 && x[1] < b && is_fvar[x[1]]) is_bad[x[1]] = 1;
                continue;
            }
            if (op == OP_BRANCH) {
                if (cur_blk >= 0 && len >= 2 && x[1] < b && lbl_to_blk[x[1]] >= 0)
                    preds[lbl_to_blk[x[1]]].push_back(cur_blk);
                if (len >= 2 && x[1] < b && is_fvar[x[1]]) is_bad[x[1]] = 1;
                continue;
            }
            if (op == OP_BRANCH_CONDITIONAL) {
                if (cur_blk >= 0 && len >= 4) {
                    if (x[2] < b && lbl_to_blk[x[2]] >= 0) preds[lbl_to_blk[x[2]]].push_back(cur_blk);
                    if (x[3] < b && lbl_to_blk[x[3]] >= 0) preds[lbl_to_blk[x[3]]].push_back(cur_blk);
                }
                for (uint32_t i = 1; i < len; ++i) if (x[i] < b && is_fvar[x[i]]) is_bad[x[i]] = 1;
                continue;
            }
            if (op == OP_SWITCH) {
                if (cur_blk >= 0 && len >= 3) {
                    if (x[2] < b && lbl_to_blk[x[2]] >= 0) preds[lbl_to_blk[x[2]]].push_back(cur_blk);
                    for (uint32_t i = 4; i < len; i += 2) {
                        if (x[i] < b && lbl_to_blk[x[i]] >= 0) preds[lbl_to_blk[x[i]]].push_back(cur_blk);
                    }
                }
                for (uint32_t i = 1; i < len; ++i) if (x[i] < b && is_fvar[x[i]]) is_bad[x[i]] = 1;
                continue;
            }
            if (op == OP_VARIABLE && len >= 3 && x[2] < b && is_fvar[x[2]]) {
                continue;
            }
            if (op == OP_STORE && len == 3 && x[1] < b && is_fvar[x[1]] && (x[2] >= b || !is_fvar[x[2]])) {
                if (store_blk[x[1]] >= 0) {
                    is_bad[x[1]] = 1;
                } else {
                    store_blk[x[1]] = cur_blk;
                    store_idx[x[1]] = rel_idx;
                    store_val[x[1]] = x[2];
                }
                continue;
            }
            if (op == OP_LOAD && len == 4 && x[3] < b && is_fvar[x[3]]) {
                LoadRec lr{cur_blk, rel_idx, x[2], load_head[x[3]]};
                load_head[x[3]] = static_cast<uint32_t>(load_pool.size());
                load_pool.push_back(lr);
                continue;
            }
            for (uint32_t i = 1; i < len; ++i) {
                if (x[i] < b && is_fvar[x[i]]) is_bad[x[i]] = 1;
            }
        }

        // Deduplicate preds
        for (int32_t bi = 0; bi < nblks; ++bi) {
            auto& pv = preds[bi];
            if (pv.size() > 1) {
                std::sort(pv.begin(), pv.end());
                pv.erase(std::unique(pv.begin(), pv.end()), pv.end());
            }
        }

        DomTree dom;
        dom.build(nblks, preds);

        std::vector<uint32_t> good_list;
        remap_list.clear();
        for (uint32_t v : fvar_list) {
            if (is_bad[v]) continue;
            if (store_blk[v] < 0) {
                if (load_head[v] == NONE) {
                    gone[v] = 1;
                    good_list.push_back(v);
                }
                continue;
            }
            int32_t sb = store_blk[v];
            uint32_t si = store_idx[v];
            uint32_t sv = store_val[v];
            bool ok = (sb >= 0);
            for (uint32_t li = load_head[v]; ok && li != NONE; li = load_pool[li].next) {
                const auto& lr = load_pool[li];
                if (lr.blk < 0 || !dom.dominates(sb, lr.blk) || (lr.blk == sb && lr.idx <= si) ||
                    (lr.res < b && unhandled_ref[lr.res])) {
                    ok = false;
                }
            }
            if (ok) {
                gone[v] = 1;
                good_list.push_back(v);
                for (uint32_t li = load_head[v]; li != NONE; li = load_pool[li].next) {
                    uint32_t lres = load_pool[li].res;
                    if (lres < b) {
                        remap[lres] = sv;
                        remap_list.push_back(lres);
                    }
                }
            }
        }

        if (good_list.empty()) {
            const uint32_t* p0 = m.words.data() + m.off[fa];
            const uint32_t* p1 = m.words.data() + m.off[fe] + inst_len(m.inst_ptr(fe)[0]);
            body_out.insert(body_out.end(), p0, p1);
        } else {
            total_promoted += static_cast<int>(good_list.size());
            // Path-compress remap chains
            for (uint32_t k : remap_list) {
                uint32_t v = remap[k];
                while (v < b && remap[v] != 0) v = remap[v];
                remap[k] = v;
            }
            bool has_remap = !remap_list.empty();
            for (uint32_t k = fa; k <= fe; ++k) {
                const uint32_t* x = m.inst_ptr(k);
                uint32_t len = inst_len(x[0]);
                uint32_t op = inst_op(x[0]);
                if (op == OP_VARIABLE && len >= 3 && x[2] < b && gone[x[2]]) continue;
                if (op == OP_STORE && len == 3 && x[1] < b && gone[x[1]]) continue;
                if (op == OP_LOAD && len == 4 && x[3] < b && gone[x[3]]) continue;
                size_t pos = body_out.size();
                body_out.insert(body_out.end(), x, x + len);
                if (has_remap) remap_operands(m, body_out.data() + pos, len, remap, slots);
            }
        }

        // Reset scratch
        for (uint32_t v : fvar_list) {
            is_fvar[v] = 0;
            is_bad[v] = 0;
            store_blk[v] = -1;
            load_head[v] = NONE;
        }
        for (uint32_t bl : blks) lbl_to_blk[bl] = -1;
        for (uint32_t rk : remap_list) remap[rk] = 0;
        for (uint32_t ur : unhandled_list) unhandled_ref[ur] = 0;
    }

    if (total_promoted == 0) return 0;

    // Copy trailing instructions after last function
    for (uint32_t k = prev_end; k < m.off.size(); ++k) {
        const uint32_t* x = m.inst_ptr(k);
        body_out.insert(body_out.end(), x, x + inst_len(x[0]));
    }

    // Filter head OpName/OpDecorate for promoted variables
    std::vector<uint32_t> new_words;
    new_words.reserve(m.words.size());
    for (uint32_t k = 0; k < m.first_fn; ++k) {
        const uint32_t* x = m.inst_ptr(k);
        uint32_t len = inst_len(x[0]);
        uint32_t op = inst_op(x[0]);
        if ((op == OP_NAME || op == OP_DECORATE) && len >= 2 && x[1] < b && gone[x[1]]) continue;
        new_words.insert(new_words.end(), x, x + len);
    }
    new_words.insert(new_words.end(), body_out.begin(), body_out.end());
    m.words.swap(new_words);
    m.parse_offsets(false);
    m.reindex();
    return total_promoted;
}

int run_buffer_block_to_storage(SpvMod& m) {
    uint32_t b = m.bound();
    std::vector<uint8_t> blocks(b, 0);
    int nblocks = 0;
    for (uint32_t i = 0; i < m.first_fn; ++i) {
        const uint32_t* x = m.inst_ptr(i);
        if (inst_op(x[0]) == OP_DECORATE && inst_len(x[0]) >= 3 && x[2] == DEC_BUFFER_BLOCK && x[1] < b) {
            if (!blocks[x[1]]) { blocks[x[1]] = 1; ++nblocks; }
        }
    }
    if (nblocks == 0) return 0;

    auto elem_of = [&](uint32_t t) {
        while (true) {
            uint32_t op = m.type_op(t);
            if (op == OP_TYPE_ARRAY || op == OP_TYPE_RUNTIME_ARRAY) {
                t = m.inst_ptr(m.type_inst[t])[2];
            } else {
                break;
            }
        }
        return t;
    };

    // Map Uniform pointer type -> StorageBuffer pointer type, inserting right after the Uniform pointer type
    std::vector<uint32_t> uptr_to_sb(b, 0);
    struct PendingInsert { uint32_t after_type_id; uint32_t new_id; uint32_t pointee; };
    std::vector<PendingInsert> inserts;

    auto get_sb_ptr = [&](uint32_t uptr) -> uint32_t {
        if (uptr < uptr_to_sb.size() && uptr_to_sb[uptr] != 0) return uptr_to_sb[uptr];
        uint32_t sc = 0, pt = 0;
        if (!m.pointee(uptr, sc, pt)) return uptr;
        uint32_t ops[2] = {SC_STORAGE_BUFFER, pt};
        uint32_t ex = m.find_type(OP_TYPE_POINTER, ops, 2);
        if (ex != NONE) {
            if (uptr < uptr_to_sb.size()) uptr_to_sb[uptr] = ex;
            return ex;
        }
        // Check pending inserts
        for (const auto& pi : inserts) {
            if (pi.pointee == pt) {
                if (uptr < uptr_to_sb.size()) uptr_to_sb[uptr] = pi.new_id;
                return pi.new_id;
            }
        }
        uint32_t nid = m.new_id();
        inserts.push_back({uptr, nid, pt});
        if (uptr < uptr_to_sb.size()) uptr_to_sb[uptr] = nid;
        return nid;
    };

    std::vector<uint8_t> block_uptr(b, 0);
    for (uint32_t i = 0; i < m.first_fn; ++i) {
        const uint32_t* x = m.inst_ptr(i);
        if (inst_op(x[0]) == OP_TYPE_POINTER && inst_len(x[0]) >= 4 && x[2] == SC_UNIFORM && x[1] < b) {
            uint32_t el = elem_of(x[3]);
            if (el < b && blocks[el]) {
                block_uptr[x[1]] = 1;
                get_sb_ptr(x[1]);
            }
        }
    }

    std::vector<uint8_t> sb_ids(m.bound() + 64, 0);
    for (uint32_t i = 0; i < m.off.size(); ++i) {
        uint32_t* x = m.inst_mut(i);
        uint32_t op = inst_op(x[0]);
        uint32_t len = inst_len(x[0]);
        if (op == OP_DECORATE && len >= 3 && x[1] < b && blocks[x[1]] && x[2] == DEC_BUFFER_BLOCK) {
            x[2] = DEC_BLOCK;
        } else if (op == OP_VARIABLE && len >= 4 && x[1] < b && block_uptr[x[1]] && x[3] == SC_UNIFORM) {
            x[1] = get_sb_ptr(x[1]);
            x[3] = SC_STORAGE_BUFFER;
            if (x[2] < sb_ids.size()) sb_ids[x[2]] = 1;
        } else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN || op == OP_PTR_ACCESS_CHAIN || op == OP_COPY_OBJECT) &&
                   len >= 4 && x[3] < sb_ids.size() && sb_ids[x[3]]) {
            x[1] = get_sb_ptr(x[1]);
            if (x[2] < sb_ids.size()) sb_ids[x[2]] = 1;
        }
    }

    if (!inserts.empty()) {
        std::vector<uint32_t> nw;
        nw.reserve(m.words.size() + inserts.size() * 4);
        for (uint32_t i = 0; i < m.off.size(); ++i) {
            const uint32_t* x = m.inst_ptr(i);
            uint32_t len = inst_len(x[0]);
            nw.insert(nw.end(), x, x + len);
            if (inst_op(x[0]) == OP_TYPE_POINTER && len >= 4) {
                for (const auto& pi : inserts) {
                    if (pi.after_type_id == x[1]) {
                        nw.push_back(make_head(4, OP_TYPE_POINTER));
                        nw.push_back(pi.new_id);
                        nw.push_back(SC_STORAGE_BUFFER);
                        nw.push_back(pi.pointee);
                    }
                }
            }
        }
        m.words.swap(nw);
        m.parse_offsets(false);
    }
    m.reindex();
    return nblocks;
}

// Fast DCE + CopyProp + Debug/Name stripping (spv_fast_opt)
bool is_dce_pure_op(uint32_t op, const uint32_t* x, uint32_t len, const SpvMod& m) {
    // Only pure SSA instructions with result at x[2] (len >= 3) and zero side effects.
    if (len < 3) return false;
    if (op == OP_COPY_OBJECT || op == OP_BITCAST) return true;
    if (op >= 77 && op <= 84) return true;   // vector/composite extract/insert/shuffle/construct/copy/transpose
    if (op >= 109 && op <= 119) return true; // numeric conversions
    if (op >= 121 && op <= 191) {            // arithmetic, logical, comparisons, select (excl. 120 ConvertUToPtr? ConvertUToPtr is pure too, exclude 120 to be extra safe)
        if (op == 120) return false;
        // Exclude derivative ops (207..217) - already outside 121..191
        return true;
    }
    if (op >= 194 && op <= 206) return true; // shifts, bitwise, bitfield, bitcount
    if (op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) return true;
    if (op == OP_EXT_INST) {
        // GLSL.std.450 pure math ops (exclude Modf/Frexp/Interpolate which write pointers or need derivative)
        if (len >= 5 && m.is_glsl(x[3])) {
            uint32_t ext = x[4];
            if (ext == 35 || ext == 51 || ext == 73 || ext == 74 || ext == 75) return false; // Modf, Frexp, Interpolate*
            return true;
        }
        return false;
    }
    if (op == OP_LOAD) {
        // Only eliminate dead loads of Function or Private variables with no volatile/coherent memory operands
        if (len != 4) return false; // has memory operands
        uint32_t ptr = x[3];
        if (ptr < m.var_inst.size() && m.var_inst[ptr] != NONE) {
            uint32_t sc = m.inst_ptr(m.var_inst[ptr])[3];
            return sc == SC_FUNCTION || sc == SC_PRIVATE;
        }
        return false;
    }
    return false;
}

int run_fast_opt(SpvMod& m, uint32_t flags) {
    int changes = 0;
    // 1. Optional single-store local variable promotion first
    if (flags & 4u) {
        changes += run_promote_locals_only(m);
    }

    uint32_t b = m.bound();
    std::vector<uint8_t> decorated(b, 0);
    if ((flags & 8u) && !m.fn_starts.empty()) {
        for (uint32_t i = 0; i < m.first_fn; ++i) {
            const uint32_t* x = m.inst_ptr(i);
            uint32_t op = inst_op(x[0]);
            uint32_t len = inst_len(x[0]);
            if ((op == OP_DECORATE || op == OP_MEMBER_DECORATE || op == OP_DECORATE_ID ||
                 op == OP_DECORATE_STRING || op == OP_MEMBER_DECORATE_STRING) && len >= 2 && x[1] < b) {
                decorated[x[1]] = 1;
            } else if (op == OP_GROUP_DECORATE) {
                for (uint32_t k = 2; k < len; ++k) if (x[k] < b) decorated[x[k]] = 1;
            }
        }
    }

    // 2. Copy propagation of undecorated OpCopyObject (ID operands only; skip unhandled instructions)
    if ((flags & 8u) && !m.fn_starts.empty()) {
        std::vector<uint32_t> copy_src(b, 0);
        std::vector<uint32_t> def_type(b, 0);
        std::vector<uint8_t> unhandled_ref(b, 0);
        std::vector<uint32_t> slots;
        slots.reserve(16);

        // Global typed values (constants, spec constants, global variables, global undefs)
        for (uint32_t i = 0; i < m.first_fn; ++i) {
            const uint32_t* x = m.inst_ptr(i);
            uint32_t op = inst_op(x[0]);
            uint32_t len = inst_len(x[0]);
            if (len >= 3 && x[2] < b &&
                (op == 1 || (op >= 41 && op <= 46) || (op >= 48 && op <= 52) || op == OP_VARIABLE)) {
                def_type[x[2]] = x[1];
            }
        }
        // Function-body typed values and unhandled instruction scan
        for (uint32_t i = m.first_fn; i < m.off.size(); ++i) {
            const uint32_t* x = m.inst_ptr(i);
            uint32_t len = inst_len(x[0]);
            bool has_res = false;
            if (!classify_body_inst(m, x, len, true, slots, &has_res)) {
                for (uint32_t k = 1; k < len; ++k) {
                    if (x[k] < b) unhandled_ref[x[k]] = 1;
                }
            } else if (has_res && len >= 3 && x[2] < b) {
                def_type[x[2]] = x[1];
            }
        }

        bool any_copy = false;
        for (uint32_t i = m.first_fn; i < m.off.size(); ++i) {
            const uint32_t* x = m.inst_ptr(i);
            if (inst_op(x[0]) == OP_COPY_OBJECT && inst_len(x[0]) == 4 &&
                x[1] != 0 && x[2] < b && x[3] < b && x[2] != x[3]) {
                if (!decorated[x[2]] && !unhandled_ref[x[2]] && def_type[x[3]] == x[1]) {
                    copy_src[x[2]] = x[3];
                    any_copy = true;
                }
            }
        }
        if (any_copy) {
            for (uint32_t id = 1; id < b; ++id) {
                if (copy_src[id]) {
                    uint32_t v = copy_src[id];
                    int guard = 64;
                    while (v < b && copy_src[v] && --guard > 0) v = copy_src[v];
                    copy_src[id] = (guard > 0 && v != id) ? v : 0;
                }
            }
            for (uint32_t i = m.first_fn; i < m.off.size(); ++i) {
                uint32_t* x = m.inst_mut(i);
                uint32_t len = inst_len(x[0]);
                uint32_t op = inst_op(x[0]);
                if (op == OP_COPY_OBJECT && len == 4 && x[2] < b && copy_src[x[2]]) continue;
                remap_operands(m, x, len, copy_src, slots);
            }
        }
    }

    // 3. Backward DCE on function bodies
    std::vector<uint8_t> drop_inst(m.off.size(), 0);
    std::vector<uint8_t> dead_id(b, 0);
    if ((flags & 8u) && !m.fn_starts.empty()) {
        std::vector<uint32_t> use_count(b, 0);
        std::vector<uint32_t> ids;
        ids.reserve(16);
        for (uint32_t i = m.first_fn; i < m.off.size(); ++i) {
            const uint32_t* x = m.inst_ptr(i);
            uint32_t len = inst_len(x[0]);
            uint32_t op = inst_op(x[0]);
            if (op == OP_LINE || op == OP_NO_LINE) continue;
            collect_operand_ids(m, x, len, ids);
            for (uint32_t v : ids) {
                if (v < b) use_count[v]++;
            }
        }
        // Backward sweep over function bodies
        for (size_t fi = m.fn_starts.size(); fi-- > 0;) {
            uint32_t fa = m.fn_starts[fi];
            uint32_t fe = m.fn_ends[fi];
            for (uint32_t i = fe; i > fa; --i) {
                const uint32_t* x = m.inst_ptr(i);
                uint32_t len = inst_len(x[0]);
                uint32_t op = inst_op(x[0]);
                if (is_dce_pure_op(op, x, len, m) && x[2] < b && use_count[x[2]] == 0 && !decorated[x[2]]) {
                    drop_inst[i] = 1;
                    dead_id[x[2]] = 1;
                    changes++;
                    collect_operand_ids(m, x, len, ids);
                    for (uint32_t v : ids) {
                        if (v < b && use_count[v] > 0) use_count[v]--;
                    }
                }
            }
            // Also drop unused Function variables in this function
            for (uint32_t i = fa + 1; i < fe; ++i) {
                const uint32_t* x = m.inst_ptr(i);
                uint32_t op = inst_op(x[0]);
                if (op == OP_VARIABLE && inst_len(x[0]) == 4 && x[3] == SC_FUNCTION && x[2] < b &&
                    use_count[x[2]] == 0 && !decorated[x[2]]) {
                    drop_inst[i] = 1;
                    dead_id[x[2]] = 1;
                    changes++;
                }
            }
        }
    }

    // 4. Filter instructions: debug ops, names, dropped body ops, decorations on dead IDs
    bool strip_debug = (flags & 1u) != 0;
    bool strip_names = (flags & 2u) != 0;
    std::vector<uint32_t> nw;
    nw.reserve(m.words.size());
    for (uint32_t i = 0; i < m.off.size(); ++i) {
        if (drop_inst[i]) continue;
        const uint32_t* x = m.inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        uint32_t op = inst_op(x[0]);
        if (strip_debug && (op == OP_SOURCE_CONTINUED || op == OP_SOURCE || op == OP_SOURCE_EXTENSION ||
                            op == OP_STRING || op == OP_LINE || op == OP_NO_LINE || op == OP_MODULE_PROCESSED)) {
            changes++;
            continue;
        }
        if (strip_names && (op == OP_NAME || op == OP_MEMBER_NAME)) {
            changes++;
            continue;
        }
        if ((op == OP_NAME || op == OP_MEMBER_NAME || op == OP_DECORATE || op == OP_MEMBER_DECORATE) &&
            len >= 2 && x[1] < b && dead_id[x[1]]) {
            continue;
        }
        nw.insert(nw.end(), x, x + len);
    }
    if (nw.size() != m.words.size() || changes > 0) {
        m.words.swap(nw);
        m.parse_offsets(false);
        m.reindex();
    }
    return changes;
}

// Native cross-sub-interpreter condvar semaphore gate
struct SpvGate {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int permits;
    int stopped;
};

} // namespace

extern "C" {

SpvMod* spv_mod_create(const uint32_t* data, size_t word_count) {
    if (!data || word_count < 5) return nullptr;
    auto* m = new SpvMod();
    if (!m->load(data, word_count, true)) {
        delete m;
        return nullptr;
    }
    return m;
}

SpvMod* spv_mod_clone(const SpvMod* src) {
    if (!src) return nullptr;
    return new SpvMod(*src);
}

void spv_mod_destroy(SpvMod* m) {
    delete m;
}

int spv_mod_reload(SpvMod* m, const uint32_t* data, size_t word_count) {
    if (!m || !data || word_count < 5) return 0;
    return m->load(data, word_count, false) ? 1 : 0;
}

size_t spv_mod_word_count(const SpvMod* m) {
    return m ? (5 + m->words.size()) : 0;
}

void spv_mod_copy_words(const SpvMod* m, uint32_t* out) {
    if (!m || !out) return;
    std::memcpy(out, m->header, 5 * sizeof(uint32_t));
    if (!m->words.empty()) {
        std::memcpy(out + 5, m->words.data(), m->words.size() * sizeof(uint32_t));
    }
}

uint32_t spv_mod_get_header(const SpvMod* m, int idx) {
    return (m && idx >= 0 && idx < 5) ? m->header[idx] : 0;
}

void spv_mod_set_header(SpvMod* m, int idx, uint32_t val) {
    if (m && idx >= 0 && idx < 5) m->header[idx] = val;
}

int spv_mod_had_op(const SpvMod* m, uint32_t op) {
    return (m && m->had_op(op)) ? 1 : 0;
}

uint32_t spv_mod_fn_count(const SpvMod* m) {
    return m ? static_cast<uint32_t>(m->fn_starts.size()) : 0;
}

uint32_t spv_mod_quick_flags(const SpvMod* m) {
    if (!m) return 0;
    uint32_t fl = 0;
    if (m->subgroup_used()) fl |= 1u << 0;
    // Check function names for hmma
    for (uint32_t fa : m->fn_starts) {
        if (m->name_of(m->inst_ptr(fa)[2]) == "dmsh_hmma16816_f16") { fl |= 1u << 1; break; }
    }
    // Check wide atomic image type (OpTypeImage sampled=2, fmt=35, uint32)
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        const uint32_t* x = m->inst_ptr(i);
        if (inst_op(x[0]) == OP_TYPE_IMAGE && inst_len(x[0]) >= 9 && x[7] == 2 && x[8] == 35) {
            uint32_t w = 0, s = 0;
            if (m->int_type(x[2], w, s) && w == 32 && s == 0) { fl |= 1u << 2; break; }
        }
    }
    // Scan body ops once for image offsets, ballot, shuffle, ConvertUToPtr
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t op = inst_op(x[0]);
        uint32_t len = inst_len(x[0]);
        if (op == OP_IMAGE_FETCH && len >= 6 && (x[5] & 0x10u)) fl |= 1u << 3;
        else if ((op == 87 || op == 88) && len >= 6 && (x[5] & 0x10u)) fl |= 1u << 3;
        else if ((op == 89 || op == 90) && len >= 7 && (x[6] & 0x10u)) fl |= 1u << 3;
        else if (op == OP_GROUP_NON_UNIFORM_BALLOT) fl |= 1u << 4;
        else if (op == OP_GROUP_NON_UNIFORM_SHUFFLE) fl |= 1u << 5;
        else if (op == OP_CONVERT_U_TO_PTR) fl |= 1u << 6;
    }
    // Check support_buffer, ViewportMaskNV, pool_ubo_textures candidate
    for (uint32_t vid : m->global_vars) {
        const uint32_t* v = m->inst_ptr(m->var_inst[vid]);
        uint32_t sc = v[3];
        if (sc == SC_UNIFORM && m->name_of(vid) == "support_buffer") fl |= 1u << 7;
        if (sc == SC_OUTPUT) {
            const DecoEntry* d = m->find_deco(vid, DEC_BUILTIN);
            if (d && d->val_count == 1 && d->val0 == BUILTIN_VIEWPORT_MASK_NV) fl |= 1u << 8;
        }
        if (sc == SC_UNIFORM_CONSTANT && m->find_deco(vid, DEC_BINDING)) {
            uint32_t psc = 0, pt = 0;
            if (m->pointee(v[1], psc, pt)) {
                auto [elem, cnt] = m->strip_arrays(pt);
                if (cnt == 32 && m->type_op(elem) == OP_TYPE_SAMPLED_IMAGE) {
                    std::string nm = m->name_of(vid);
                    if (nm.find("_cb") != std::string::npos) fl |= 1u << 9;
                }
            }
        }
    }
    return fl;
}

int spv_mod_has_spec_id(const SpvMod* m, uint32_t spec_id) {
    if (!m) return 0;
    for (const auto& de : m->deco_pool) {
        if (de.deco == DEC_SPEC_ID && de.val_count == 1 && de.val0 == spec_id) return 1;
    }
    return 0;
}

// Compute int_outputs and const_written_outputs
static void compute_ps_out_flags(const SpvMod& m, std::vector<uint32_t>& int_outs, std::vector<uint32_t>& const_outs) {
    int_outs.clear();
    const_outs.clear();
    uint32_t b = m.bound();
    std::vector<int32_t> ptr_loc(b, -1);
    std::vector<uint32_t> iface;
    m.entry_interface(iface);
    bool any_out = false;
    for (uint32_t vid : iface) {
        if (vid >= m.var_inst.size() || m.var_inst[vid] == NONE) continue;
        if (m.inst_ptr(m.var_inst[vid])[3] != SC_OUTPUT) continue;
        const DecoEntry* d = m.find_deco(vid, DEC_LOCATION);
        if (d && d->val_count >= 1) {
            ptr_loc[vid] = static_cast<int32_t>(d->val0);
            any_out = true;
        }
    }
    if (!any_out) return;

    std::vector<uint8_t> is_bitcast(b, 0);
    std::vector<uint8_t> is_const(b, 0);
    for (uint32_t i = 0; i < m.off.size(); ++i) {
        const uint32_t* x = m.inst_ptr(i);
        uint32_t op = inst_op(x[0]);
        uint32_t len = inst_len(x[0]);
        if ((op == OP_CONSTANT || op == OP_CONSTANT_COMPOSITE || op == OP_CONSTANT_NULL) && len >= 3 && x[2] < b) {
            is_const[x[2]] = 1;
        } else if (op == OP_BITCAST && len >= 3 && x[2] < b) {
            is_bitcast[x[2]] = 1;
        } else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && len >= 4 && x[3] < b && ptr_loc[x[3]] >= 0 && x[2] < b) {
            ptr_loc[x[2]] = ptr_loc[x[3]];
        }
    }

    std::vector<int32_t> stored_locs;
    std::vector<uint8_t> stored_all_const;
    std::vector<int32_t> int_seen;
    for (uint32_t i = m.first_fn; i < m.off.size(); ++i) {
        const uint32_t* x = m.inst_ptr(i);
        if (inst_op(x[0]) == OP_STORE && inst_len(x[0]) >= 3 && x[1] < b && ptr_loc[x[1]] >= 0) {
            int32_t loc = ptr_loc[x[1]];
            if (x[2] < b && is_bitcast[x[2]]) {
                if (std::find(int_seen.begin(), int_seen.end(), loc) == int_seen.end()) int_seen.push_back(loc);
            }
            bool c = (x[2] < b && is_const[x[2]]);
            auto it = std::find(stored_locs.begin(), stored_locs.end(), loc);
            if (it == stored_locs.end()) {
                stored_locs.push_back(loc);
                stored_all_const.push_back(c ? 1 : 0);
            } else {
                size_t idx = static_cast<size_t>(it - stored_locs.begin());
                if (!c) stored_all_const[idx] = 0;
            }
        }
    }
    std::sort(int_seen.begin(), int_seen.end());
    for (int32_t l : int_seen) int_outs.push_back(static_cast<uint32_t>(l));
    if (!stored_locs.empty()) {
        bool all = true;
        for (uint8_t v : stored_all_const) if (!v) { all = false; break; }
        if (all) {
            std::sort(stored_locs.begin(), stored_locs.end());
            for (int32_t l : stored_locs) const_outs.push_back(static_cast<uint32_t>(l));
        }
    }
}

int spv_mod_reflect_json(const SpvMod* m, char** out_buf, size_t* out_len) {
    if (!m || !out_buf || !out_len) return -1;
    std::string j;
    j.reserve(4096);
    j += '{';

    // model
    const char* model = nullptr;
    if (m->entry_inst != NONE) {
        switch (m->inst_ptr(m->entry_inst)[1]) {
            case 0: model = "vs"; break;
            case 1: model = "hs"; break;
            case 2: model = "ds"; break;
            case 3: model = "gs"; break;
            case 4: model = "ps"; break;
            case 5: model = "cs"; break;
            case 5364: model = "ts"; break;
            case 5365: model = "ms"; break;
            default: break;
        }
    }
    j += "\"model\":";
    if (model) { j.push_back('"'); j += model; j.push_back('"'); } else j += "null";

    // caps
    j += ",\"caps\":[";
    for (size_t i = 0; i < m->caps.size(); ++i) {
        if (i) j.push_back(',');
        j += std::to_string(m->caps[i]);
    }
    j += "],\"exts\":[";
    for (size_t i = 0; i < m->exts.size(); ++i) {
        if (i) j.push_back(',');
        json_escape(m->exts[i], j);
    }
    j += "],\"subgroup\":";
    j += m->subgroup_used() ? "true" : "false";

    // fn_names
    j += ",\"fn_names\":[";
    for (size_t i = 0; i < m->fn_starts.size(); ++i) {
        if (i) j.push_back(',');
        uint32_t fid = m->inst_ptr(m->fn_starts[i])[2];
        j.push_back('[');
        json_escape(m->name_of(fid), j);
        j.push_back(',');
        j += std::to_string(fid);
        j.push_back(']');
    }

    // resources
    j += "],\"resources\":[";
    bool first_r = true;
    for (uint32_t vid : m->global_vars) {
        const DecoEntry* db = m->find_deco(vid, DEC_BINDING);
        if (!db) continue;
        const uint32_t* v = m->inst_ptr(m->var_inst[vid]);
        uint32_t ptr = v[1], sc = v[3];
        uint32_t psc = 0, pt = 0;
        if (!m->pointee(ptr, psc, pt)) return -2;
        auto [elem, count] = m->strip_arrays(pt);
        uint32_t eop = m->type_op(elem);
        uint32_t desc = 0;
        bool has_dim = false;
        uint32_t d_dim = 0, d_depth = 0, d_arr = 0, d_ms = 0, d_iw = 0, d_is = 0;
        bool d_has_int = false;
        if (sc == SC_UNIFORM && eop == OP_TYPE_STRUCT) {
            desc = m->find_deco(elem, DEC_BUFFER_BLOCK) ? VK_STORAGE_BUFFER : VK_UNIFORM_BUFFER;
        } else if (sc == SC_STORAGE_BUFFER) {
            desc = VK_STORAGE_BUFFER;
        } else if (sc == SC_UNIFORM_CONSTANT) {
            if (eop == OP_TYPE_SAMPLER) {
                desc = VK_SAMPLER;
            } else {
                uint32_t img = (eop == OP_TYPE_SAMPLED_IMAGE) ? m->inst_ptr(m->type_inst[elem])[2] : elem;
                if (m->type_op(img) != OP_TYPE_IMAGE) return -3;
                const uint32_t* it = m->inst_ptr(m->type_inst[img]);
                uint32_t sampled_t = it[2];
                d_dim = it[3]; d_depth = it[4]; d_arr = it[5]; d_ms = it[6];
                uint32_t sampled = it[7];
                d_has_int = m->int_type(sampled_t, d_iw, d_is);
                has_dim = true;
                if (eop == OP_TYPE_SAMPLED_IMAGE) desc = VK_COMBINED;
                else if (sampled == 2) desc = (d_dim == DIM_BUFFER) ? VK_STORAGE_TEXEL : VK_STORAGE_IMAGE;
                else desc = (d_dim == DIM_BUFFER) ? VK_UNIFORM_TEXEL : VK_SAMPLED_IMAGE;
            }
        } else {
            return -4;
        }
        const DecoEntry* ds = m->find_deco(vid, DEC_SET);
        uint32_t set_v = ds ? ds->val0 : 0;
        uint32_t bind_v = db->val0;
        if (!first_r) j.push_back(',');
        first_r = false;
        j += "{\"id\":" + std::to_string(vid) + ",\"name\":";
        json_escape(m->name_of(vid), j);
        j += ",\"set\":" + std::to_string(set_v) + ",\"binding\":" + std::to_string(bind_v) +
             ",\"desc\":" + std::to_string(desc) + ",\"count\":" + std::to_string(count) + ",\"dim\":";
        if (has_dim) {
            j += "{\"dim\":" + std::to_string(d_dim) + ",\"depth\":" + (d_depth == 1 ? "true" : "false") +
                 ",\"array\":" + (d_arr ? "true" : "false") + ",\"ms\":" + (d_ms ? "true" : "false") + ",\"type\":";
            if (d_has_int) j += "[" + std::to_string(d_iw) + "," + std::to_string(d_is) + "]";
            else j += "null";
            j += '}';
        } else {
            j += "null";
        }
        j += '}';
    }

    // io_in and io_out: [loc, vid, val_type, scalar_cls (0=float,1=uint,2=sint), array_count, elem_scalar_cls]
    std::vector<uint32_t> iface;
    m->entry_interface(iface);
    auto emit_io = [&](uint32_t sc) {
        j.push_back('[');
        bool first = true;
        for (uint32_t vid : iface) {
            if (vid >= m->var_inst.size() || m->var_inst[vid] == NONE) continue;
            const uint32_t* v = m->inst_ptr(m->var_inst[vid]);
            if (v[3] != sc) continue;
            const DecoEntry* dl = m->find_deco(vid, DEC_LOCATION);
            if (!dl) continue;
            uint32_t psc = 0, vt = 0;
            if (!m->pointee(v[1], psc, vt)) continue;
            uint32_t w = 0, s = 0;
            int cls = m->int_type(m->scalar_of(vt), w, s) ? (s ? 2 : 1) : 0;
            auto [elem, acnt] = m->strip_arrays(vt);
            int ecls = m->int_type(m->scalar_of(elem), w, s) ? (s ? 2 : 1) : 0;
            if (!first) j.push_back(',');
            first = false;
            j += "[" + std::to_string(dl->val0) + "," + std::to_string(vid) + "," + std::to_string(vt) +
                 "," + std::to_string(cls) + "," + std::to_string(acnt) + "," + std::to_string(ecls) + "]";
        }
        j.push_back(']');
    };
    j += "],\"io_in\":";
    emit_io(SC_INPUT);
    j += ",\"io_out\":";
    emit_io(SC_OUTPUT);

    std::vector<uint32_t> int_outs, const_outs;
    compute_ps_out_flags(*m, int_outs, const_outs);
    j += ",\"int_outputs\":[";
    for (size_t i = 0; i < int_outs.size(); ++i) { if (i) j.push_back(','); j += std::to_string(int_outs[i]); }
    j += "],\"const_outputs\":[";
    for (size_t i = 0; i < const_outs.size(); ++i) { if (i) j.push_back(','); j += std::to_string(const_outs[i]); }
    j += "]}";

    char* buf = static_cast<char*>(std::malloc(j.size() + 1));
    if (!buf) return -5;
    std::memcpy(buf, j.data(), j.size() + 1);
    *out_buf = buf;
    *out_len = j.size();
    return 0;
}

void spv_fast_free(void* p) {
    std::free(p);
}

// integer_only_inputs: returns number of uint-only float input locations written to out_locs
int spv_mod_integer_only_inputs(const SpvMod* m, uint32_t* out_locs, size_t max_locs) {
    if (!m) return 0;
    uint32_t b = m->bound();
    std::vector<uint32_t> iface;
    m->entry_interface(iface);

    struct InVar { uint32_t loc; uint32_t vid; };
    std::vector<InVar> inputs;
    for (uint32_t vid : iface) {
        if (vid >= m->var_inst.size() || m->var_inst[vid] == NONE) continue;
        const uint32_t* v = m->inst_ptr(m->var_inst[vid]);
        if (v[3] != SC_INPUT) continue;
        const DecoEntry* dl = m->find_deco(vid, DEC_LOCATION);
        if (!dl) continue;
        uint32_t psc = 0, vt = 0;
        if (!m->pointee(v[1], psc, vt)) continue;
        uint32_t w = 0, s = 0;
        if (!m->int_type(m->scalar_of(vt), w, s)) {
            inputs.push_back({dl->val0, vid});
        }
    }
    if (inputs.empty()) return 0;

    // input_values fixed point
    std::vector<uint8_t> want(b, 0);
    for (const auto& iv : inputs) if (iv.vid < b) want[iv.vid] = 1;
    std::vector<uint32_t> flow;
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        uint32_t op = inst_op(m->inst_ptr(i)[0]);
        if (op == OP_LOAD || op == OP_STORE || op == OP_ACCESS_CHAIN ||
            op == OP_IN_BOUNDS_ACCESS_CHAIN || op == OP_COMPOSITE_EXTRACT || op == OP_COPY_OBJECT) {
            flow.push_back(i);
        }
    }
    bool chg = true;
    while (chg) {
        chg = false;
        for (uint32_t idx : flow) {
            const uint32_t* x = m->inst_ptr(idx);
            uint32_t op = inst_op(x[0]);
            if (op == OP_STORE) {
                if (x[2] < b && want[x[2]] && x[1] < b && !want[x[1]]) { want[x[1]] = 1; chg = true; }
            } else if (inst_len(x[0]) >= 4 && x[3] < b && want[x[3]] && x[2] < b && !want[x[2]]) {
                want[x[2]] = 1; chg = true;
            }
        }
    }

    // Build value_uses for IDs in `want`
    struct UseNode { uint32_t inst_idx; uint32_t pos; uint32_t next; };
    std::vector<uint32_t> use_head(b, NONE);
    std::vector<UseNode> use_pool;
    auto add_use = [&](uint32_t v, uint32_t idx, uint32_t pos) {
        if (v < b && want[v]) {
            use_pool.push_back({idx, pos, use_head[v]});
            use_head[v] = static_cast<uint32_t>(use_pool.size() - 1);
        }
    };
    // Scan in reverse so linked-list traversal visits instructions in forward order
    for (uint32_t idx = static_cast<uint32_t>(m->off.size()); idx-- > 0;) {
        const uint32_t* x = m->inst_ptr(idx);
        uint32_t len = inst_len(x[0]);
        uint32_t op = inst_op(x[0]);
        if (op == OP_ENTRY_POINT || op == OP_NAME || op == OP_DECORATE || op == OP_MEMBER_DECORATE) continue;
        if (op == OP_LOAD) { if (len > 3) add_use(x[3], idx, 3); }
        else if (op == OP_STORE) { if (len > 2) { add_use(x[2], idx, 2); add_use(x[1], idx, 1); } }
        else if (op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) {
            for (uint32_t p = len; p-- > 3;) add_use(x[p], idx, p);
        } else if (op == OP_COMPOSITE_EXTRACT || op == OP_COPY_OBJECT || op == OP_BITCAST) {
            if (len > 3) add_use(x[3], idx, 3);
        } else {
            for (uint32_t p = len; p-- > 1;) add_use(x[p], idx, p);
        }
    }

    std::vector<uint32_t> seen_stamp(b, 0);
    uint32_t stamp = 0;
    auto int_bits = [&](auto&& self, uint32_t val) -> bool {
        if (val >= b) return false;
        if (seen_stamp[val] == stamp) return true;
        seen_stamp[val] = stamp;
        if (use_head[val] == NONE) return false;
        for (uint32_t u = use_head[val]; u != NONE; u = use_pool[u].next) {
            const uint32_t* x = m->inst_ptr(use_pool[u].inst_idx);
            uint32_t op = inst_op(x[0]);
            uint32_t p = use_pool[u].pos;
            uint32_t w = 0, s = 0;
            if (op == OP_BITCAST && m->int_type(m->scalar_of(x[1]), w, s)) continue;
            if ((op == OP_COPY_OBJECT || op == OP_COMPOSITE_EXTRACT) && p == 3) {
                if (!self(self, x[2])) return false;
                continue;
            }
            if (op == OP_STORE && p == 2) {
                uint32_t var = x[1];
                if (var >= b || m->var_inst[var] == NONE || m->inst_ptr(m->var_inst[var])[3] != SC_FUNCTION) return false;
                for (uint32_t vu = use_head[var]; vu != NONE; vu = use_pool[vu].next) {
                    const uint32_t* y = m->inst_ptr(use_pool[vu].inst_idx);
                    uint32_t yop = inst_op(y[0]);
                    if (yop != OP_LOAD && yop != OP_STORE) return false;
                    if (yop == OP_LOAD && use_pool[vu].pos == 3) {
                        if (!self(self, y[2])) return false;
                    }
                }
                continue;
            }
            return false;
        }
        return true;
    };

    int nout = 0;
    for (const auto& iv : inputs) {
        std::vector<uint32_t> vals;
        bool ok = true;
        for (uint32_t u = use_head[iv.vid]; u != NONE; u = use_pool[u].next) {
            const uint32_t* x = m->inst_ptr(use_pool[u].inst_idx);
            uint32_t op = inst_op(x[0]);
            uint32_t p = use_pool[u].pos;
            if (op == OP_LOAD && p == 3) {
                vals.push_back(x[2]);
            } else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && p == 3) {
                for (uint32_t cu = use_head[x[2]]; cu != NONE; cu = use_pool[cu].next) {
                    const uint32_t* y = m->inst_ptr(use_pool[cu].inst_idx);
                    if (inst_op(y[0]) == OP_LOAD && use_pool[cu].pos == 3) vals.push_back(y[2]);
                    else ok = false;
                }
            } else {
                ok = false;
            }
        }
        if (ok && !vals.empty()) {
            bool all_int = true;
            for (uint32_t v : vals) {
                ++stamp;
                if (!int_bits(int_bits, v)) { all_int = false; break; }
            }
            if (all_int && static_cast<size_t>(nout) < max_locs) {
                out_locs[nout++] = iv.loc;
            }
        }
    }
    return nout;
}

int spv_mod_block_rows(const SpvMod* m, uint32_t vid, uint32_t* out_rows, size_t max_rows, int* out_dyn) {
    if (!m || !out_dyn) return 0;
    std::vector<uint32_t> rows;
    bool dyn = false;
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t op = inst_op(x[0]);
        uint32_t len = inst_len(x[0]);
        if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && len >= 4 && x[3] == vid) {
            if (len < 6) { dyn = true; continue; }
            uint32_t r = 0;
            if (!m->const_int_val(x[5], r)) {
                dyn = true;
            } else {
                uint32_t comp = 0;
                if (len > 6 && m->const_int_val(x[6], comp)) rows.push_back(r * 16 + 4 * comp);
                else rows.push_back(r * 16);
            }
        } else if (op == OP_LOAD && len >= 4 && x[3] == vid) {
            dyn = true;
        }
    }
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    *out_dyn = dyn ? 1 : 0;
    size_t n = std::min(rows.size(), max_rows);
    for (size_t i = 0; i < n; ++i) out_rows[i] = rows[i];
    return static_cast<int>(rows.size());
}

uint32_t spv_mod_img_rw_flags(const SpvMod* m, uint32_t vid) {
    if (!m) return 0;
    uint32_t b = m->bound();
    std::vector<uint8_t> chains(b, 0);
    std::vector<uint8_t> loads(b, 0);
    bool is_atomic = false, is_write = false;
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t op = inst_op(x[0]);
        uint32_t len = inst_len(x[0]);
        if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && len >= 4 && x[3] == vid && x[2] < b) {
            chains[x[2]] = 1;
        } else if (op == OP_LOAD && len >= 4 && x[3] == vid && x[2] < b) {
            loads[x[2]] = 1;
        }
    }
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t op = inst_op(x[0]);
        uint32_t len = inst_len(x[0]);
        if (op == OP_IMAGE_TEXEL_POINTER && len >= 4 && (x[3] == vid || (x[3] < b && chains[x[3]]))) {
            is_atomic = true;
            is_write = true;
        } else if (op == OP_IMAGE_WRITE && len >= 2 && x[1] < b && loads[x[1]]) {
            is_write = true;
        }
    }
    return (is_atomic ? 1u : 0u) | (is_write ? 2u : 0u);
}

void spv_mod_set_bindings(SpvMod* m, const uint32_t* vids, const uint32_t* sets, const uint32_t* bindings, size_t count) {
    if (!m || count == 0) return;
    uint32_t b = m->bound();
    std::vector<uint32_t> idx_of(b, NONE);
    for (size_t i = 0; i < count; ++i) {
        if (vids[i] < b) idx_of[vids[i]] = static_cast<uint32_t>(i);
    }
    std::vector<uint8_t> has_set(count, 0);
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        uint32_t* x = m->inst_mut(i);
        if (inst_op(x[0]) == OP_DECORATE && inst_len(x[0]) >= 4 && x[1] < b) {
            uint32_t k = idx_of[x[1]];
            if (k == NONE) continue;
            if (x[2] == DEC_SET) { x[3] = sets[k]; has_set[k] = 1; }
            else if (x[2] == DEC_BINDING) { x[3] = bindings[k]; }
        }
    }
    bool need_insert = false;
    for (size_t i = 0; i < count; ++i) if (!has_set[i]) { need_insert = true; break; }
    if (need_insert) {
        std::vector<uint8_t> inserted(count, 0);
        std::vector<uint32_t> nw;
        nw.reserve(m->words.size() + count * 4);
        for (uint32_t i = 0; i < m->off.size(); ++i) {
            const uint32_t* x = m->inst_ptr(i);
            uint32_t len = inst_len(x[0]);
            if (i < m->first_fn && inst_op(x[0]) == OP_DECORATE && len >= 3 && x[1] < b) {
                uint32_t k = idx_of[x[1]];
                if (k != NONE && !has_set[k] && !inserted[k]) {
                    nw.push_back(make_head(4, OP_DECORATE));
                    nw.push_back(vids[k]);
                    nw.push_back(DEC_SET);
                    nw.push_back(sets[k]);
                    inserted[k] = 1;
                }
            }
            nw.insert(nw.end(), x, x + len);
        }
        m->words.swap(nw);
        m->parse_offsets(false);
    }
    m->reindex();
}

void spv_mod_set_domain_modes(SpvMod* m, int prim_mode, int spacing_mode, int order_mode) {
    if (!m || m->entry_inst == NONE) return;
    uint32_t eid = m->entry_function();
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        uint32_t* x = m->inst_mut(i);
        if (x[0] == make_head(3, OP_EXECUTION_MODE) && x[1] == eid) {
            uint32_t mode = x[2];
            if ((mode == 22 || mode == 24 || mode == 25) && prim_mode >= 0) x[2] = static_cast<uint32_t>(prim_mode);
            else if ((mode == 1 || mode == 2 || mode == 3) && spacing_mode >= 0) x[2] = static_cast<uint32_t>(spacing_mode);
            else if ((mode == 4 || mode == 5) && order_mode >= 0) x[2] = static_cast<uint32_t>(order_mode);
        }
    }
    m->reindex();
}

int spv_mod_strip_unused_caps(SpvMod* m, uint32_t* out_dropped, size_t max_dropped) {
    if (!m) return 0;
    bool has_f64 = false;
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        const uint32_t* x = m->inst_ptr(i);
        if (inst_op(x[0]) == OP_TYPE_FLOAT && inst_len(x[0]) >= 3 && x[2] == 64) { has_f64 = true; break; }
    }
    bool drop_f64 = !has_f64;
    bool drop_interlock = !(m->had_op(5364) || m->had_op(5365));
    bool any_sg_read = false;
    for (uint32_t op = 333; op <= 366; ++op) if (m->had_op(op)) { any_sg_read = true; break; }
    if (!any_sg_read) {
        const uint32_t extra_sg[6] = {4421, 4422, 4428, 4429, 4430, 4432};
        for (uint32_t op : extra_sg) if (m->had_op(op)) { any_sg_read = true; break; }
    }
    bool drop_sg = !(any_sg_read || m->subgroup_used());

    std::vector<uint32_t> dropped;
    bool dropped_any_interlock = false;
    for (uint32_t c : m->caps) {
        bool rm = (drop_f64 && c == CAP_FLOAT64) ||
                  (drop_interlock && is_interlock_cap(c)) ||
                  (drop_sg && is_subgroup_cap(c));
        if (rm) {
            if (is_interlock_cap(c)) dropped_any_interlock = true;
            if (std::find(dropped.begin(), dropped.end(), c) == dropped.end()) dropped.push_back(c);
        }
    }
    if (dropped.empty()) return 0;

    std::vector<uint32_t> nw;
    nw.reserve(m->words.size());
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        uint32_t op = inst_op(x[0]);
        if (op == OP_CAPABILITY && len >= 2 && std::find(dropped.begin(), dropped.end(), x[1]) != dropped.end()) continue;
        if (op == OP_EXTENSION && dropped_any_interlock && decode_spv_string(x, 1, len) == "SPV_EXT_fragment_shader_interlock") continue;
        if (op == OP_EXECUTION_MODE && dropped_any_interlock && len >= 3 && is_interlock_mode(x[2])) continue;
        nw.insert(nw.end(), x, x + len);
    }
    if (m->first_fn < m->off.size()) {
        nw.insert(nw.end(), m->words.data() + m->off[m->first_fn], m->words.data() + m->words.size());
    }
    m->words.swap(nw);
    m->parse_offsets(false);
    m->reindex();

    size_t n = std::min(dropped.size(), max_dropped);
    for (size_t i = 0; i < n; ++i) out_dropped[i] = dropped[i];
    return static_cast<int>(dropped.size());
}

int spv_mod_formatless_storage_caps(SpvMod* m, uint32_t* out_added, size_t max_added) {
    if (!m) return 0;
    uint32_t b = m->bound();
    std::vector<uint8_t> imgs(b, 0);
    bool any = false;
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        const uint32_t* x = m->inst_ptr(i);
        if (inst_op(x[0]) == OP_TYPE_IMAGE && inst_len(x[0]) >= 9 && x[7] == 2 && x[8] == 0 && x[1] < b) {
            imgs[x[1]] = 1;
            any = true;
        }
    }
    if (!any) return 0;
    std::vector<uint8_t> typed(b, 0);
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        if (inst_op(x[0]) == OP_LOAD && inst_len(x[0]) >= 4 && x[1] < b && imgs[x[1]] && x[2] < b) {
            typed[x[2]] = 1;
        }
    }
    bool need_r = false, need_w = false;
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t op = inst_op(x[0]);
        uint32_t len = inst_len(x[0]);
        if (op == OP_IMAGE_READ && len >= 4 && x[3] < b && typed[x[3]]) need_r = true;
        else if (op == OP_IMAGE_WRITE && len >= 2 && x[1] < b && typed[x[1]]) need_w = true;
    }
    std::vector<uint32_t> need;
    if (need_r && !m->has_cap(CAP_READ_WITHOUT_FORMAT)) need.push_back(CAP_READ_WITHOUT_FORMAT);
    if (need_w && !m->has_cap(CAP_WRITE_WITHOUT_FORMAT)) need.push_back(CAP_WRITE_WITHOUT_FORMAT);
    if (need.empty()) return 0;

    uint32_t at = 0;
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        if (inst_op(m->inst_ptr(i)[0]) == OP_CAPABILITY) at = i + 1;
    }
    // Python inserts sorted(need) each at `at`, so largest ends up first; emit in exact same order!
    std::vector<uint32_t> ins;
    for (auto it = need.rbegin(); it != need.rend(); ++it) {
        ins.push_back(make_head(2, OP_CAPABILITY));
        ins.push_back(*it);
    }
    m->insert_raw_at(at, ins.data(), ins.size());
    size_t n = std::min(need.size(), max_added);
    for (size_t i = 0; i < n; ++i) out_added[i] = need[i];
    return static_cast<int>(need.size());
}

int spv_mod_precise_minmax(SpvMod* m) {
    if (!m || !m->had_op(OP_EXT_INST) || m->glsl_ids.empty()) return 0;
    int n = 0;
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        uint32_t* x = m->inst_mut(i);
        if (inst_op(x[0]) == OP_EXT_INST && inst_len(x[0]) >= 5 && m->is_glsl(x[3])) {
            uint32_t repl = 0;
            if (x[4] == 37) repl = 79;
            else if (x[4] == 40) repl = 80;
            else if (x[4] == 43) repl = 81;
            if (repl && m->type_op(x[1]) != OP_TYPE_INT && m->type_op(m->scalar_of(x[1])) == OP_TYPE_FLOAT) {
                x[4] = repl;
                ++n;
            }
        }
    }
    return n;
}

int spv_mod_txq_extra_components(SpvMod* m) {
    if (!m || !(m->had_op(OP_IMAGE_QUERY_SIZE_LOD) || m->had_op(OP_IMAGE_QUERY_SIZE))) return 0;
    uint32_t b = m->bound();
    std::vector<uint32_t> size_ty(b, NONE);
    bool any = false;
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t op = inst_op(x[0]);
        if ((op == OP_IMAGE_QUERY_SIZE_LOD || op == OP_IMAGE_QUERY_SIZE) && inst_len(x[0]) >= 4 && x[2] < b) {
            size_ty[x[2]] = x[1];
            any = true;
        }
    }
    if (!any) return 0;
    uint32_t ops_i32[2] = {32, 1};
    uint32_t i32 = m->find_type(OP_TYPE_INT, ops_i32, 2);
    if (i32 == NONE) return 0;
    std::vector<uint32_t> bad;
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        if (inst_op(x[0]) == OP_COMPOSITE_EXTRACT && inst_len(x[0]) == 5 &&
            x[1] == i32 && x[3] < b && size_ty[x[3]] != NONE) {
            uint32_t t = size_ty[x[3]];
            uint32_t comps = (m->type_op(t) == OP_TYPE_VECTOR) ? m->inst_ptr(m->type_inst[t])[3] : 1;
            if (x[4] >= comps) bad.push_back(i);
        }
    }
    if (bad.empty()) return 0;
    uint32_t one = m->add_const(i32, 1);
    // Note: add_const may have shifted indices by +1 if a new constant was inserted
    // Re-find bad instructions cleanly by scanning
    int n = 0;
    std::vector<uint32_t> nw;
    nw.reserve(m->words.size());
    for (uint32_t i = 0; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        if (i >= m->first_fn && inst_op(x[0]) == OP_COMPOSITE_EXTRACT && len == 5 &&
            x[1] == i32 && x[3] < b && size_ty[x[3]] != NONE) {
            uint32_t t = size_ty[x[3]];
            uint32_t comps = (m->type_op(t) == OP_TYPE_VECTOR) ? m->inst_ptr(m->type_inst[t])[3] : 1;
            if (x[4] >= comps) {
                nw.push_back(make_head(4, OP_COPY_OBJECT));
                nw.push_back(x[1]);
                nw.push_back(x[2]);
                nw.push_back(one);
                ++n;
                continue;
            }
        }
        nw.insert(nw.end(), x, x + len);
    }
    m->words.swap(nw);
    m->parse_offsets(false);
    m->reindex();
    return n;
}

int spv_mod_promote_locals(SpvMod* m) {
    if (!m) return 0;
    return run_promote_locals_only(*m);
}

int spv_mod_scale_identity(SpvMod* m) {
    if (!m || m->fn_starts.size() <= 1) return 0;
    uint32_t b = m->bound();
    std::vector<uint8_t> sup(b, 0);
    bool has_sup = false;
    for (uint32_t vid : m->global_vars) {
        if (m->inst_ptr(m->var_inst[vid])[3] == SC_UNIFORM && m->name_of(vid) == "support_buffer") {
            sup[vid] = 1;
            has_sup = true;
        }
    }
    if (!has_sup) return 0;

    std::vector<uint8_t> ones(b, 0);
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        const uint32_t* x = m->inst_ptr(i);
        if (inst_op(x[0]) == OP_CONSTANT && inst_len(x[0]) == 4 &&
            m->type_op(x[1]) == OP_TYPE_FLOAT && x[3] == 0x3f800000u && x[2] < b) {
            ones[x[2]] = 1;
        }
    }

    uint32_t ent = m->entry_function();
    std::vector<uint8_t> helpers(b, 0);
    int nhelpers = 0;
    std::vector<uint32_t> defs(b, NONE);

    for (size_t fi = 0; fi < m->fn_starts.size(); ++fi) {
        uint32_t fa = m->fn_starts[fi];
        uint32_t fe = m->fn_ends[fi];
        const uint32_t* fx = m->inst_ptr(fa);
        uint32_t fid = fx[2];
        if (fid == ent) continue;
        uint32_t p0_id = NONE, p0_ty = NONE;
        uint32_t lbl0 = NONE, lbl1 = NONE;
        std::vector<uint32_t> labels;
        for (uint32_t k = fa + 1; k <= fe; ++k) {
            const uint32_t* y = m->inst_ptr(k);
            uint32_t op = inst_op(y[0]);
            if (op == OP_FUNCTION_PARAMETER && p0_id == NONE) { p0_ty = y[1]; p0_id = y[2]; }
            else if (op == OP_LABEL) {
                if (lbl0 == NONE) lbl0 = k;
                else if (lbl1 == NONE) lbl1 = k;
                labels.push_back(k);
            }
        }
        if (p0_id == NONE || p0_ty != fx[1] || labels.size() < 2 || lbl1 <= lbl0 + 1) continue;
        std::vector<uint32_t> def_keys;
        for (uint32_t k = lbl0 + 1; k < lbl1; ++k) {
            const uint32_t* y = m->inst_ptr(k);
            if (inst_len(y[0]) > 2 && y[2] < b) { defs[y[2]] = k; def_keys.push_back(y[2]); }
        }
        const uint32_t* term = m->inst_ptr(lbl1 - 1);
        bool match = false;
        if (inst_op(term[0]) == OP_BRANCH_CONDITIONAL && inst_len(term[0]) >= 4 && term[1] < b && defs[term[1]] != NONE) {
            const uint32_t* cmp = m->inst_ptr(defs[term[1]]);
            if (inst_op(cmp[0]) == OP_FORD_EQUAL && inst_len(cmp[0]) >= 5) {
                auto scale_load = [&](uint32_t v) -> bool {
                    if (v >= b || defs[v] == NONE) return false;
                    const uint32_t* y = m->inst_ptr(defs[v]);
                    if (inst_op(y[0]) == OP_EXT_INST && inst_len(y[0]) >= 6 && m->is_glsl(y[3]) && y[4] == 4) { // FAbs
                        if (y[5] >= b || defs[y[5]] == NONE) return false;
                        y = m->inst_ptr(defs[y[5]]);
                    }
                    if (inst_op(y[0]) != OP_LOAD || inst_len(y[0]) < 4 || y[3] >= b || defs[y[3]] == NONE) return false;
                    const uint32_t* ac = m->inst_ptr(defs[y[3]]);
                    uint32_t acop = inst_op(ac[0]);
                    uint32_t idx4 = 0;
                    return (acop == OP_ACCESS_CHAIN || acop == OP_IN_BOUNDS_ACCESS_CHAIN) &&
                           inst_len(ac[0]) > 4 && ac[3] < b && sup[ac[3]] &&
                           m->const_int_val(ac[4], idx4) && idx4 == 5;
                };
                if ((cmp[3] < b && ones[cmp[3]] && scale_load(cmp[4])) ||
                    (cmp[4] < b && ones[cmp[4]] && scale_load(cmp[3]))) {
                    for (uint32_t lk : labels) {
                        if (m->inst_ptr(lk)[1] == term[2] && lk + 1 <= fe) {
                            const uint32_t* ret = m->inst_ptr(lk + 1);
                            if (inst_op(ret[0]) == OP_RETURN_VALUE && inst_len(ret[0]) >= 2 && ret[1] == p0_id) {
                                match = true;
                            }
                            break;
                        }
                    }
                }
            }
        }
        for (uint32_t dk : def_keys) defs[dk] = NONE;
        if (match && fid < b) {
            helpers[fid] = 1;
            ++nhelpers;
        }
    }
    if (nhelpers == 0) return 0;

    // Replace OpFunctionCall to helpers with OpCopyObject, track remaining called helpers
    int replaced = 0;
    std::vector<uint8_t> still_called(b, 0);
    std::vector<uint32_t> body_out;
    body_out.reserve(m->words.size());
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        uint32_t op = inst_op(x[0]);
        if (op == OP_FUNCTION_CALL && len >= 5 && x[3] < b && helpers[x[3]]) {
            body_out.push_back(make_head(4, OP_COPY_OBJECT));
            body_out.push_back(x[1]);
            body_out.push_back(x[2]);
            body_out.push_back(x[4]);
            ++replaced;
            continue;
        }
        if (op == OP_FUNCTION_CALL && len >= 4 && x[3] < b) still_called[x[3]] = 1;
        body_out.insert(body_out.end(), x, x + len);
    }

    // Reconstruct full module, dropping uncalled helper functions and their OpName
    std::vector<uint8_t> drop_fn(b, 0);
    for (uint32_t id = 0; id < b; ++id) {
        if (helpers[id] && !still_called[id]) drop_fn[id] = 1;
    }

    std::vector<uint32_t> nw;
    nw.reserve(m->words.size());
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        if (inst_op(x[0]) == OP_NAME && len >= 2 && x[1] < b && drop_fn[x[1]]) continue;
        nw.insert(nw.end(), x, x + len);
    }
    // Filter functions from body_out
    size_t pos = 0;
    while (pos < body_out.size()) {
        uint32_t op = inst_op(body_out[pos]);
        uint32_t len = inst_len(body_out[pos]);
        if (op == OP_FUNCTION && pos + 2 < body_out.size() && body_out[pos + 2] < b && drop_fn[body_out[pos + 2]]) {
            // Skip until OpFunctionEnd
            while (pos < body_out.size()) {
                uint32_t sop = inst_op(body_out[pos]);
                uint32_t slen = inst_len(body_out[pos]);
                pos += slen;
                if (sop == OP_FUNCTION_END) break;
            }
            continue;
        }
        nw.insert(nw.end(), body_out.begin() + static_cast<ptrdiff_t>(pos),
                  body_out.begin() + static_cast<ptrdiff_t>(pos + len));
        pos += len;
    }
    m->words.swap(nw);
    m->parse_offsets(false);
    m->reindex();
    return replaced;
}

int spv_mod_init_outputs(SpvMod* m, const uint32_t* extra_locs, size_t n_extra, uint32_t* out_added, size_t max_added) {
    if (!m) return 0;
    uint32_t f32_ops[1] = {32};
    uint32_t f32 = m->find_type(OP_TYPE_FLOAT, f32_ops, 1);
    if (f32 == NONE) return 0;

    // Collect existing outputs
    struct OutVar { uint32_t loc; uint32_t vid; uint32_t ty; };
    std::vector<OutVar> outs;
    std::vector<uint32_t> iface;
    m->entry_interface(iface);
    for (uint32_t vid : iface) {
        if (vid >= m->var_inst.size() || m->var_inst[vid] == NONE) continue;
        const uint32_t* v = m->inst_ptr(m->var_inst[vid]);
        if (v[3] != SC_OUTPUT) continue;
        const DecoEntry* dl = m->find_deco(vid, DEC_LOCATION);
        if (!dl) continue;
        uint32_t psc = 0, vt = 0;
        if (!m->pointee(v[1], psc, vt)) continue;
        bool dup = false;
        for (auto& o : outs) if (o.loc == dl->val0) { o.vid = vid; o.ty = vt; dup = true; break; }
        if (!dup) outs.push_back({dl->val0, vid, vt});
    }

    uint32_t vt = m->add_type2(OP_TYPE_VECTOR, f32, 4);
    uint32_t c0 = m->add_const(f32, 0x00000000u);
    uint32_t c1 = m->add_const(f32, 0x3f800000u);
    uint32_t one = NONE;
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        const uint32_t* x = m->inst_ptr(i);
        if (inst_op(x[0]) == OP_CONSTANT_COMPOSITE && inst_len(x[0]) == 7 &&
            x[1] == vt && x[3] == c0 && x[4] == c0 && x[5] == c0 && x[6] == c1) {
            one = x[2];
            break;
        }
    }
    if (one == NONE) {
        one = m->new_id();
        uint32_t cc[7] = {make_head(7, OP_CONSTANT_COMPOSITE), vt, one, c0, c0, c0, c1};
        m->insert_raw_at(m->first_fn, cc, 7);
    }

    // Determine sorted extra locations not in outs
    std::vector<uint32_t> to_add;
    for (size_t i = 0; i < n_extra; ++i) {
        uint32_t loc = extra_locs[i];
        bool exists = false;
        for (const auto& o : outs) if (o.loc == loc) { exists = true; break; }
        if (!exists && std::find(to_add.begin(), to_add.end(), loc) == to_add.end()) to_add.push_back(loc);
    }
    std::sort(to_add.begin(), to_add.end());

    if (!to_add.empty()) {
        uint32_t ptr = m->add_type2(OP_TYPE_POINTER, SC_OUTPUT, vt);
        std::vector<uint32_t> new_vars;
        std::vector<uint32_t> new_decos_names;
        std::vector<uint32_t> new_var_ids;
        for (uint32_t loc : to_add) {
            uint32_t v = m->new_id();
            new_var_ids.push_back(v);
            outs.push_back({loc, v, vt});
            new_vars.push_back(make_head(4, OP_VARIABLE));
            new_vars.push_back(ptr);
            new_vars.push_back(v);
            new_vars.push_back(SC_OUTPUT);
        }
        // Build OpName (ascending) + OpDecorate (descending) matching Python's repeated insert at first OpDecorate.
        std::vector<uint32_t> names_blk, decos_blk;
        for (size_t i = 0; i < to_add.size(); ++i) {
            char nm[32];
            std::snprintf(nm, sizeof(nm), "dm_pad%u", to_add[i]);
            std::vector<uint32_t> nins;
            nins.push_back(0);
            nins.push_back(new_var_ids[i]);
            encode_spv_string(nm, nins);
            nins[0] = make_head(static_cast<uint32_t>(nins.size()), OP_NAME);
            names_blk.insert(names_blk.end(), nins.begin(), nins.end());
        }
        for (size_t i = to_add.size(); i-- > 0;) {
            decos_blk.push_back(make_head(4, OP_DECORATE));
            decos_blk.push_back(new_var_ids[i]);
            decos_blk.push_back(DEC_LOCATION);
            decos_blk.push_back(to_add[i]);
        }

        // Rebuild head section cleanly: extend OpEntryPoint, insert names before decorations, decos at first deco, vars at first_fn
        uint32_t first_deco = m->first_fn;
        for (uint32_t i = 0; i < m->first_fn; ++i) {
            uint32_t op = inst_op(m->inst_ptr(i)[0]);
            if (op == OP_DECORATE || op == OP_MEMBER_DECORATE || (op >= OP_TYPE_VOID && op <= OP_TYPE_LAST)) {
                first_deco = i;
                break;
            }
        }
        std::vector<uint32_t> nw;
        nw.reserve(m->words.size() + names_blk.size() + decos_blk.size() + new_vars.size() + new_var_ids.size());
        for (uint32_t i = 0; i < m->first_fn; ++i) {
            if (i == first_deco) {
                nw.insert(nw.end(), names_blk.begin(), names_blk.end());
                nw.insert(nw.end(), decos_blk.begin(), decos_blk.end());
            }
            const uint32_t* x = m->inst_ptr(i);
            uint32_t len = inst_len(x[0]);
            if (i == m->entry_inst) {
                uint32_t nlen = len + static_cast<uint32_t>(new_var_ids.size());
                nw.push_back(make_head(nlen, OP_ENTRY_POINT));
                nw.insert(nw.end(), x + 1, x + len);
                nw.insert(nw.end(), new_var_ids.begin(), new_var_ids.end());
            } else {
                nw.insert(nw.end(), x, x + len);
            }
        }
        nw.insert(nw.end(), new_vars.begin(), new_vars.end());
        if (m->first_fn < m->off.size()) {
            nw.insert(nw.end(), m->words.data() + m->off[m->first_fn], m->words.data() + m->words.size());
        }
        m->words.swap(nw);
        m->parse_offsets(false);
        m->reindex();
    }

    // Sort outs by location and insert OpStore at entry function's first block after OpVariables
    std::sort(outs.begin(), outs.end(), [](const OutVar& a, const OutVar& b) { return a.loc < b.loc; });
    std::vector<uint32_t> stores;
    for (const auto& o : outs) {
        if (o.ty == vt) {
            stores.push_back(make_head(3, OP_STORE));
            stores.push_back(o.vid);
            stores.push_back(one);
        }
    }
    if (!stores.empty()) {
        uint32_t fa = 0, fe = 0;
        if (m->find_fn_range(m->entry_function(), fa, fe)) {
            uint32_t k = fa;
            while (k <= fe && inst_op(m->inst_ptr(k)[0]) != OP_LABEL) ++k;
            ++k;
            while (k <= fe && inst_op(m->inst_ptr(k)[0]) == OP_VARIABLE) ++k;
            m->insert_raw_at(k, stores.data(), stores.size());
        }
    }
    size_t n = std::min(to_add.size(), max_added);
    for (size_t i = 0; i < n; ++i) out_added[i] = to_add[i];
    return static_cast<int>(to_add.size());
}

int spv_mod_gl_depth(SpvMod* m, uint32_t spec_id) {
    if (!m) return 0;
    uint32_t pos = NONE;
    int32_t member = -1;
    if (!m->builtin_var(SC_OUTPUT, BUILTIN_POSITION, pos, member)) return 0;

    uint32_t f32_ops[1] = {32};
    uint32_t f32 = m->find_type(OP_TYPE_FLOAT, f32_ops, 1);
    uint32_t vt = m->add_type2(OP_TYPE_VECTOR, f32, 4);
    uint32_t pvec = m->add_type2(OP_TYPE_POINTER, SC_OUTPUT, vt);
    uint32_t half = m->add_const(f32, 0x3f000000u);
    uint32_t i32 = m->add_type2(OP_TYPE_INT, 32, 1);
    uint32_t midx = (member >= 0) ? m->add_const(i32, static_cast<uint32_t>(member)) : NONE;
    uint32_t glsl = m->ensure_glsl();
    uint32_t boolean = m->add_type0(OP_TYPE_BOOL);
    uint32_t spec = m->new_id();

    // Insert OpName, OpDecorate, OpSpecConstantFalse
    std::vector<uint32_t> nins;
    nins.push_back(0);
    nins.push_back(spec);
    encode_spv_string("dm_gl_depth", nins);
    nins[0] = make_head(static_cast<uint32_t>(nins.size()), OP_NAME);

    uint32_t dins[4] = {make_head(4, OP_DECORATE), spec, DEC_SPEC_ID, spec_id};
    uint32_t sins[3] = {make_head(3, OP_SPEC_CONSTANT_FALSE), boolean, spec};

    uint32_t name_at = m->first_fn, deco_at = m->first_fn;
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        uint32_t op = inst_op(m->inst_ptr(i)[0]);
        if (name_at == m->first_fn && (op == OP_NAME || op == OP_DECORATE || op == OP_MEMBER_DECORATE || (op >= OP_TYPE_VOID && op <= OP_TYPE_LAST))) name_at = i;
        if (deco_at == m->first_fn && (op == OP_DECORATE || op == OP_MEMBER_DECORATE || (op >= OP_TYPE_VOID && op <= OP_TYPE_LAST))) deco_at = i;
    }

    uint32_t fa = 0, fe = 0;
    if (!m->find_fn_range(m->entry_function(), fa, fe)) return 0;
    bool is_gs = (m->entry_inst != NONE && m->inst_ptr(m->entry_inst)[1] == 3);

    std::vector<uint32_t> nw;
    nw.reserve(m->words.size() + 128);
    int count = 0;
    for (uint32_t i = 0; i < m->off.size(); ++i) {
        if (i == name_at) nw.insert(nw.end(), nins.begin(), nins.end());
        if (i == deco_at) nw.insert(nw.end(), dins, dins + 4);
        if (i == m->first_fn) nw.insert(nw.end(), sins, sins + 3);
        const uint32_t* x = m->inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        uint32_t op = inst_op(x[0]);
        if (i > fa && i < fe && (is_gs ? (op == OP_EMIT_VERTEX || op == OP_EMIT_STREAM_VERTEX)
                                       : (op == OP_RETURN || op == OP_RETURN_VALUE))) {
            uint32_t p = pos;
            if (midx != NONE) {
                p = m->new_id();
                uint32_t ac[5] = {make_head(5, OP_ACCESS_CHAIN), pvec, p, pos, midx};
                nw.insert(nw.end(), ac, ac + 5);
            }
            uint32_t v = m->new_id(), z = m->new_id(), w = m->new_id(), wh = m->new_id();
            uint32_t z2 = m->new_id(), z3 = m->new_id(), v2 = m->new_id();
            uint32_t seq[] = {
                make_head(4, OP_LOAD), vt, v, p,
                make_head(5, OP_COMPOSITE_EXTRACT), f32, z, v, 2,
                make_head(5, OP_COMPOSITE_EXTRACT), f32, w, v, 3,
                make_head(5, OP_FMUL), f32, wh, w, half,
                make_head(8, OP_EXT_INST), f32, z2, glsl, 50, z, half, wh,
                make_head(6, OP_SELECT), f32, z3, spec, z2, z,
                make_head(6, OP_COMPOSITE_INSERT), vt, v2, z3, v, 2,
                make_head(3, OP_STORE), p, v2,
            };
            nw.insert(nw.end(), seq, seq + sizeof(seq) / sizeof(uint32_t));
            ++count;
        }
        nw.insert(nw.end(), x, x + len);
    }
    m->words.swap(nw);
    m->parse_offsets(false);
    m->reindex();
    return count > 0 ? 1 : 0;
}

int spv_mod_alpha_test(SpvMod* m, uint32_t spec_id) {
    if (!m) return 0;
    // Find output location 0
    uint32_t c0 = NONE, vt = NONE;
    std::vector<uint32_t> iface;
    m->entry_interface(iface);
    for (uint32_t vid : iface) {
        if (vid >= m->var_inst.size() || m->var_inst[vid] == NONE) continue;
        const uint32_t* v = m->inst_ptr(m->var_inst[vid]);
        if (v[3] != SC_OUTPUT) continue;
        const DecoEntry* dl = m->find_deco(vid, DEC_LOCATION);
        if (dl && dl->val0 == 0) {
            uint32_t psc = 0;
            if (m->pointee(v[1], psc, vt)) { c0 = vid; break; }
        }
    }
    if (c0 == NONE) return 0;
    uint32_t ncomp = 0, f32 = 0;
    if (!m->float_vec(vt, ncomp, f32) || ncomp != 4) return 0;

    uint32_t sb = NONE;
    for (uint32_t vid : m->global_vars) {
        if (m->inst_ptr(m->var_inst[vid])[3] == SC_UNIFORM && m->name_of(vid) == "support_buffer") {
            sb = vid;
            break;
        }
    }
    if (sb == NONE) return 0;
    uint32_t psc = 0, st = 0;
    if (!m->pointee(m->inst_ptr(m->var_inst[sb])[1], psc, st)) return 0;
    if (m->type_op(st) != OP_TYPE_STRUCT) return 0;
    uint32_t u32 = m->inst_ptr(m->type_inst[st])[2];
    uint32_t iw = 0, is = 0;
    if (!m->int_type(u32, iw, is) || iw != 32 || is != 0) return 0;

    uint32_t i32 = m->add_type2(OP_TYPE_INT, 32, 1);
    uint32_t boolean = m->add_type0(OP_TYPE_BOOL);
    uint32_t pu = m->add_type2(OP_TYPE_POINTER, SC_UNIFORM, u32);
    uint32_t zero = m->add_const(i32, 0);
    uint32_t fconst[8]{};
    for (uint32_t fn = 1; fn <= 7; ++fn) fconst[fn] = m->add_const(u32, fn);

    uint32_t spec = m->new_id();
    uint32_t t_id = NONE, f_id = NONE;
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        const uint32_t* x = m->inst_ptr(i);
        if (inst_op(x[0]) == OP_CONSTANT_TRUE && x[1] == boolean && t_id == NONE) t_id = x[2];
        if (inst_op(x[0]) == OP_CONSTANT_FALSE && x[1] == boolean && f_id == NONE) f_id = x[2];
    }
    std::vector<uint32_t> extra_decls;
    extra_decls.insert(extra_decls.end(), {make_head(4, OP_SPEC_CONSTANT), u32, spec, 0});
    if (t_id == NONE) { t_id = m->new_id(); extra_decls.insert(extra_decls.end(), {make_head(3, OP_CONSTANT_TRUE), boolean, t_id}); }
    if (f_id == NONE) { f_id = m->new_id(); extra_decls.insert(extra_decls.end(), {make_head(3, OP_CONSTANT_FALSE), boolean, f_id}); }

    std::vector<uint32_t> nins;
    nins.push_back(0);
    nins.push_back(spec);
    encode_spv_string("dm_alpha_func", nins);
    nins[0] = make_head(static_cast<uint32_t>(nins.size()), OP_NAME);
    uint32_t dins[4] = {make_head(4, OP_DECORATE), spec, DEC_SPEC_ID, spec_id};

    uint32_t name_at = m->first_fn, deco_at = m->first_fn;
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        uint32_t op = inst_op(m->inst_ptr(i)[0]);
        if (name_at == m->first_fn && (op == OP_NAME || op == OP_DECORATE || op == OP_MEMBER_DECORATE || (op >= OP_TYPE_VOID && op <= OP_TYPE_LAST))) name_at = i;
        if (deco_at == m->first_fn && (op == OP_DECORATE || op == OP_MEMBER_DECORATE || (op >= OP_TYPE_VOID && op <= OP_TYPE_LAST))) deco_at = i;
    }

    uint32_t fa = 0, fe = 0;
    if (!m->find_fn_range(m->entry_function(), fa, fe)) return 0;

    static const uint32_t cmp_ops[8] = {0, 0, OP_FORD_LESS, OP_FORD_EQUAL, OP_FORD_LESS_EQUAL, OP_FORD_GREATER, OP_FUNORD_NOT_EQUAL, OP_FORD_GREATER_EQUAL};
    std::vector<uint32_t> nw;
    nw.reserve(m->words.size() + 256);
    int count = 0;
    for (uint32_t i = 0; i < m->off.size(); ++i) {
        if (i == name_at) nw.insert(nw.end(), nins.begin(), nins.end());
        if (i == deco_at) nw.insert(nw.end(), dins, dins + 4);
        if (i == m->first_fn) nw.insert(nw.end(), extra_decls.begin(), extra_decls.end());
        const uint32_t* x = m->inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        if (i > fa && i < fe && inst_op(x[0]) == OP_RETURN) {
            uint32_t col = m->new_id(), al = m->new_id(), pw = m->new_id(), rw = m->new_id(), ref = m->new_id();
            uint32_t pre[] = {
                make_head(4, OP_LOAD), vt, col, c0,
                make_head(5, OP_COMPOSITE_EXTRACT), f32, al, col, 3,
                make_head(5, OP_ACCESS_CHAIN), pu, pw, sb, zero,
                make_head(4, OP_LOAD), u32, rw, pw,
                make_head(4, OP_BITCAST), f32, ref, rw,
            };
            nw.insert(nw.end(), pre, pre + sizeof(pre) / sizeof(uint32_t));
            uint32_t res = t_id;
            for (uint32_t fn = 1; fn <= 7; ++fn) {
                uint32_t is_fn = m->new_id(), cmp_ = m->new_id(), r2 = m->new_id();
                nw.insert(nw.end(), {make_head(5, OP_IEQUAL), boolean, is_fn, spec, fconst[fn]});
                if (fn == 1) {
                    cmp_ = f_id;
                } else {
                    nw.insert(nw.end(), {make_head(5, cmp_ops[fn]), boolean, cmp_, al, ref});
                }
                nw.insert(nw.end(), {make_head(6, OP_SELECT), boolean, r2, is_fn, cmp_, res});
                res = r2;
            }
            uint32_t ok = m->new_id(), kill = m->new_id();
            uint32_t post[] = {
                make_head(3, OP_SELECTION_MERGE), ok, 0,
                make_head(4, OP_BRANCH_CONDITIONAL), res, ok, kill,
                make_head(2, OP_LABEL), kill,
                make_head(1, OP_KILL),
                make_head(2, OP_LABEL), ok,
            };
            nw.insert(nw.end(), post, post + sizeof(post) / sizeof(uint32_t));
            ++count;
        }
        nw.insert(nw.end(), x, x + len);
    }
    m->words.swap(nw);
    m->parse_offsets(false);
    m->reindex();
    return count > 0 ? 1 : 0;
}

int spv_mod_retype_outputs(SpvMod* m, const uint32_t* locs, size_t n_locs, uint32_t* out_done, size_t max_done) {
    if (!m || n_locs == 0) return 0;
    uint32_t u32 = m->add_type2(OP_TYPE_INT, 32, 0);
    std::vector<uint32_t> sorted_locs(locs, locs + n_locs);
    std::sort(sorted_locs.begin(), sorted_locs.end());
    sorted_locs.erase(std::unique(sorted_locs.begin(), sorted_locs.end()), sorted_locs.end());

    std::vector<uint32_t> iface;
    m->entry_interface(iface);
    struct WantOut { uint32_t loc; uint32_t vid; uint32_t fty; uint32_t ncomp; uint32_t uty; uint32_t uptr; };
    std::vector<WantOut> want;
    for (uint32_t loc : sorted_locs) {
        for (uint32_t vid : iface) {
            if (vid >= m->var_inst.size() || m->var_inst[vid] == NONE) continue;
            const uint32_t* v = m->inst_ptr(m->var_inst[vid]);
            if (v[3] != SC_OUTPUT) continue;
            const DecoEntry* dl = m->find_deco(vid, DEC_LOCATION);
            if (!dl || dl->val0 != loc) continue;
            uint32_t psc = 0, vt = 0;
            if (!m->pointee(v[1], psc, vt)) continue;
            uint32_t nc = 0, f32 = 0;
            if (m->float_vec(vt, nc, f32)) {
                want.push_back({loc, vid, vt, nc, 0, 0});
            }
            break;
        }
    }
    if (want.empty()) return 0;

    auto utype = [&](uint32_t nc) -> uint32_t {
        return (nc == 1) ? u32 : m->add_type2(OP_TYPE_VECTOR, u32, nc);
    };
    for (auto& w : want) {
        w.uty = utype(w.ncomp);
        w.uptr = m->add_type2(OP_TYPE_POINTER, SC_OUTPUT, w.uty);
    }

    uint32_t b = m->bound();
    std::vector<uint32_t> ptr_uty(b, 0);
    std::vector<uint8_t> is_want_var(b, 0);
    for (const auto& w : want) {
        if (w.vid < b) {
            ptr_uty[w.vid] = w.uty;
            is_want_var[w.vid] = 1;
        }
    }

    struct ChainFix { uint32_t id; uint32_t uty; uint32_t uptr; };
    std::vector<ChainFix> chains;
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t op = inst_op(x[0]);
        if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && inst_len(x[0]) >= 4 && x[3] < b && ptr_uty[x[3]] != 0) {
            uint32_t psc = 0, et = 0;
            if (!m->pointee(x[1], psc, et)) return -1;
            uint32_t nc = 0, f32 = 0;
            if (!m->float_vec(et, nc, f32)) return -1;
            chains.push_back({x[2], nc, 0});
        }
    }
    for (auto& c : chains) {
        uint32_t ut = utype(c.uty);
        uint32_t up = m->add_type2(OP_TYPE_POINTER, SC_OUTPUT, ut);
        c.uty = ut;
        c.uptr = up;
        if (c.id >= ptr_uty.size()) ptr_uty.resize(m->bound(), 0);
        ptr_uty[c.id] = ut;
    }
    // Update chain pointer types
    if (!chains.empty()) {
        b = m->bound();
        std::vector<uint32_t> chain_ptr(b, 0);
        for (const auto& c : chains) chain_ptr[c.id] = c.uptr;
        for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
            uint32_t* x = m->inst_mut(i);
            uint32_t op = inst_op(x[0]);
            if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && x[2] < b && chain_ptr[x[2]]) {
                x[1] = chain_ptr[x[2]];
            }
        }
    }

    b = m->bound();
    if (ptr_uty.size() < b) ptr_uty.resize(b, 0);
    if (is_want_var.size() < b) is_want_var.resize(b, 0);

    std::vector<uint32_t> nw;
    nw.reserve(m->words.size() + 128);
    std::vector<uint32_t> ids;
    bool in_fn = false;
    for (uint32_t i = 0; i < m->off.size(); ++i) {
        if (i == m->first_fn) {
            for (const auto& w : want) {
                nw.insert(nw.end(), {make_head(4, OP_VARIABLE), w.uptr, w.vid, SC_OUTPUT});
            }
        }
        const uint32_t* x = m->inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        uint32_t op = inst_op(x[0]);
        in_fn = (in_fn || op == OP_FUNCTION) && op != OP_FUNCTION_END;
        if (op == OP_VARIABLE && len >= 3 && x[2] < b && is_want_var[x[2]]) continue;
        if (op == OP_STORE && len >= 3 && x[1] < b && ptr_uty[x[1]] != 0) {
            uint32_t v = m->new_id();
            nw.insert(nw.end(), {make_head(4, OP_BITCAST), ptr_uty[x[1]], v, x[2]});
            nw.push_back(make_head(len, OP_STORE));
            nw.push_back(x[1]);
            nw.push_back(v);
            for (uint32_t k = 3; k < len; ++k) nw.push_back(x[k]);
            continue;
        }
        if (op == OP_LOAD && len >= 4 && x[3] < b && ptr_uty[x[3]] != 0) {
            uint32_t v = m->new_id();
            nw.push_back(x[0]);
            nw.push_back(ptr_uty[x[3]]);
            nw.push_back(v);
            for (uint32_t k = 3; k < len; ++k) nw.push_back(x[k]);
            nw.insert(nw.end(), {make_head(4, OP_BITCAST), x[1], x[2], v});
            continue;
        }
        if (in_fn && op != OP_STORE && op != OP_LOAD && op != OP_ACCESS_CHAIN && op != OP_IN_BOUNDS_ACCESS_CHAIN) {
            collect_maybe_ids(*m, x, len, ids);
            for (uint32_t id : ids) {
                if (id < b && ptr_uty[id] != 0) return -2;
            }
        }
        nw.insert(nw.end(), x, x + len);
    }
    m->words.swap(nw);
    m->parse_offsets(false);
    m->reindex();

    size_t n = std::min(want.size(), max_done);
    for (size_t i = 0; i < n; ++i) out_done[i] = want[i].loc;
    return static_cast<int>(want.size());
}

int spv_mod_dual_source(SpvMod* m) {
    if (!m) return 0;
    std::vector<uint32_t> iface;
    m->entry_interface(iface);
    uint32_t var0 = NONE, var1 = NONE;
    int total = 0;
    for (uint32_t vid : iface) {
        if (vid >= m->var_inst.size() || m->var_inst[vid] == NONE) continue;
        if (m->inst_ptr(m->var_inst[vid])[3] != SC_OUTPUT) continue;
        const DecoEntry* dl = m->find_deco(vid, DEC_LOCATION);
        if (!dl) continue;
        if (dl->val0 == 0) { if (var0 == NONE) ++total; var0 = vid; }
        else if (dl->val0 == 1) { if (var1 == NONE) ++total; var1 = vid; }
        else return 0;
    }
    if (total != 2 || var0 == NONE || var1 == NONE) return 0;

    for (uint32_t i = 0; i < m->first_fn; ++i) {
        uint32_t* x = m->inst_mut(i);
        if (inst_op(x[0]) == OP_DECORATE && inst_len(x[0]) >= 4 && x[1] == var1 && x[2] == DEC_LOCATION) {
            x[3] = 0;
            uint32_t ins[4] = {make_head(4, OP_DECORATE), var1, DEC_INDEX, 1};
            m->insert_raw_at(i + 1, ins, 4);
            return 1;
        }
    }
    return 0;
}

int spv_mod_per_primitive_inputs(SpvMod* m, const uint32_t* locs, size_t n_locs, uint32_t* out_done, size_t max_done) {
    if (!m || n_locs == 0) return 0;
    std::vector<uint32_t> iface;
    m->entry_interface(iface);
    std::vector<std::pair<uint32_t, uint32_t>> found; // (loc, vid)
    for (size_t i = 0; i < n_locs; ++i) {
        uint32_t loc = locs[i];
        bool dup = false;
        for (const auto& p : found) if (p.first == loc) { dup = true; break; }
        if (dup) continue;
        for (uint32_t vid : iface) {
            if (vid >= m->var_inst.size() || m->var_inst[vid] == NONE) continue;
            if (m->inst_ptr(m->var_inst[vid])[3] != SC_INPUT) continue;
            const DecoEntry* dl = m->find_deco(vid, DEC_LOCATION);
            if (dl && dl->val0 == loc) {
                found.push_back({loc, vid});
                break;
            }
        }
    }
    if (found.empty()) return 0;
    std::sort(found.begin(), found.end());

    uint32_t first_deco = m->first_fn;
    uint32_t after_cap = 0, after_ext = 0;
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        uint32_t op = inst_op(m->inst_ptr(i)[0]);
        if (op == OP_CAPABILITY) { after_cap = i + 1; after_ext = i + 1; }
        else if (op == OP_EXTENSION) after_ext = i + 1;
        if (first_deco == m->first_fn && op == OP_DECORATE) first_deco = i;
    }

    bool add_cap = !m->has_cap(CAP_MESH_SHADING);
    bool add_ext = !m->has_ext("SPV_EXT_mesh_shader");
    bool bump_v14 = (m->header[1] < 0x10400u);

    std::vector<uint32_t> extra_globals;
    if (bump_v14) {
        m->header[1] = 0x10400u;
        for (uint32_t i = 0; i < m->first_fn; ++i) {
            const uint32_t* x = m->inst_ptr(i);
            if (inst_op(x[0]) == OP_VARIABLE && inst_len(x[0]) >= 4 && x[3] != SC_FUNCTION) {
                if (std::find(iface.begin(), iface.end(), x[2]) == iface.end()) {
                    extra_globals.push_back(x[2]);
                }
            }
        }
    }

    std::vector<uint32_t> ext_ins;
    if (add_ext) {
        ext_ins.push_back(0);
        encode_spv_string("SPV_EXT_mesh_shader", ext_ins);
        ext_ins[0] = make_head(static_cast<uint32_t>(ext_ins.size()), OP_EXTENSION);
    }

    std::vector<uint32_t> nw;
    nw.reserve(m->words.size() + found.size() * 3 + 32);
    for (uint32_t i = 0; i < m->off.size(); ++i) {
        if (add_cap && i == after_cap) nw.insert(nw.end(), {make_head(2, OP_CAPABILITY), CAP_MESH_SHADING});
        if (add_ext && i == after_ext) nw.insert(nw.end(), ext_ins.begin(), ext_ins.end());
        if (i == first_deco) {
            for (const auto& p : found) {
                nw.insert(nw.end(), {make_head(3, OP_DECORATE), p.second, DEC_PER_PRIMITIVE});
            }
        }
        const uint32_t* x = m->inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        if (bump_v14 && i == m->entry_inst && !extra_globals.empty()) {
            nw.push_back(make_head(len + static_cast<uint32_t>(extra_globals.size()), OP_ENTRY_POINT));
            nw.insert(nw.end(), x + 1, x + len);
            nw.insert(nw.end(), extra_globals.begin(), extra_globals.end());
        } else {
            nw.insert(nw.end(), x, x + len);
        }
    }
    m->words.swap(nw);
    m->parse_offsets(false);
    m->reindex();

    if (bump_v14) {
        run_buffer_block_to_storage(*m);
    }
    size_t n = std::min(found.size(), max_done);
    for (size_t i = 0; i < n; ++i) out_done[i] = found[i].first;
    return static_cast<int>(found.size());
}

int spv_mod_private_viewport_mask(SpvMod* m) {
    if (!m) return 0;
    uint32_t var = NONE;
    for (uint32_t vid : m->global_vars) {
        if (m->inst_ptr(m->var_inst[vid])[3] != SC_OUTPUT) continue;
        const DecoEntry* d = m->find_deco(vid, DEC_BUILTIN);
        if (d && d->val_count == 1 && d->val0 == BUILTIN_VIEWPORT_MASK_NV) {
            var = vid;
            break;
        }
    }
    if (var == NONE) return 0;
    uint32_t psc = 0, ty = 0;
    if (!m->pointee(m->inst_ptr(m->var_inst[var])[1], psc, ty)) return -1;
    uint32_t pptr = m->add_type2(OP_TYPE_POINTER, SC_PRIVATE, ty);

    std::vector<uint32_t> chain_ptrs;
    std::vector<uint32_t> ids;
    bool in_fn = false;
    for (uint32_t i = 0; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        uint32_t op = inst_op(x[0]);
        in_fn = (in_fn || op == OP_FUNCTION) && op != OP_FUNCTION_END;
        if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && len >= 4 && x[3] == var) {
            uint32_t csc = 0, cty = 0;
            if (!m->pointee(x[1], csc, cty) || csc != SC_OUTPUT) return -2;
            chain_ptrs.push_back(x[1]);
        } else if (in_fn && op != OP_LOAD && op != OP_STORE) {
            collect_maybe_ids(*m, x, len, ids);
            if (std::find(ids.begin(), ids.end(), var) != ids.end()) return -3;
        }
    }

    // Create Private twins for access chain pointer types
    std::vector<std::pair<uint32_t, uint32_t>> twins;
    for (uint32_t cp : chain_ptrs) {
        bool seen = false;
        for (const auto& t : twins) if (t.first == cp) { seen = true; break; }
        if (!seen) {
            uint32_t csc = 0, cty = 0;
            m->pointee(cp, csc, cty);
            twins.push_back({cp, m->add_type2(OP_TYPE_POINTER, SC_PRIVATE, cty)});
        }
    }
    for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
        uint32_t* x = m->inst_mut(i);
        uint32_t op = inst_op(x[0]);
        if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && inst_len(x[0]) >= 4 && x[3] == var) {
            for (const auto& t : twins) if (t.first == x[1]) { x[1] = t.second; break; }
        }
    }

    // Drop decorations on var, remove old OpVariable, remove from OpEntryPoint if < 1.4, declare Private var
    std::vector<uint32_t> nw;
    nw.reserve(m->words.size() + 4);
    for (uint32_t i = 0; i < m->off.size(); ++i) {
        if (i == m->first_fn) {
            nw.insert(nw.end(), {make_head(4, OP_VARIABLE), pptr, var, SC_PRIVATE});
        }
        const uint32_t* x = m->inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        uint32_t op = inst_op(x[0]);
        if (op == OP_DECORATE && len >= 2 && x[1] == var) continue;
        if (op == OP_VARIABLE && len >= 3 && x[2] == var) continue;
        if (op == OP_ENTRY_POINT && m->header[1] < 0x10400u) {
            uint32_t k = 3;
            decode_spv_string(x, 3, len, &k);
            std::vector<uint32_t> ep(x, x + k);
            for (; k < len; ++k) if (x[k] != var) ep.push_back(x[k]);
            ep[0] = make_head(static_cast<uint32_t>(ep.size()), OP_ENTRY_POINT);
            nw.insert(nw.end(), ep.begin(), ep.end());
            continue;
        }
        nw.insert(nw.end(), x, x + len);
    }
    m->words.swap(nw);
    m->parse_offsets(false);
    m->reindex();

    // Remove ViewportMaskNV cap and SPV_NV_viewport_array2 if unused
    bool any_vm = false;
    for (const auto& de : m->deco_pool) {
        if (de.deco == DEC_BUILTIN && de.val_count == 1 && de.val0 == BUILTIN_VIEWPORT_MASK_NV) { any_vm = true; break; }
    }
    if (!any_vm) {
        for (uint32_t i = 0; i < m->first_fn; ++i) {
            const uint32_t* x = m->inst_ptr(i);
            if (inst_op(x[0]) == OP_MEMBER_DECORATE && inst_len(x[0]) >= 5 &&
                x[3] == DEC_BUILTIN && x[4] == BUILTIN_VIEWPORT_MASK_NV) { any_vm = true; break; }
        }
    }
    if (!any_vm) {
        bool has_layer = m->has_cap(CAP_VIEWPORT_INDEX_LAYER);
        nw.clear();
        for (uint32_t i = 0; i < m->off.size(); ++i) {
            const uint32_t* x = m->inst_ptr(i);
            uint32_t len = inst_len(x[0]);
            uint32_t op = inst_op(x[0]);
            if (op == OP_CAPABILITY && len >= 2 && x[1] == CAP_VIEWPORT_MASK_NV) continue;
            if (op == OP_EXTENSION && !has_layer && decode_spv_string(x, 1, len) == "SPV_NV_viewport_array2") continue;
            nw.insert(nw.end(), x, x + len);
        }
        m->words.swap(nw);
        m->parse_offsets(false);
        m->reindex();
    }
    return 1;
}

int spv_mod_nonuniform_arrays(SpvMod* m, const uint32_t* readonly_bufs, size_t n_ro) {
    if (!m) return 0;
    uint32_t b = m->bound();
    static const uint32_t cap_for[8] = {5307, 5307, 5307, 5309, 5311, 5312, 5306, 5308};

    // Per (sc, ty) array cap table (small flat list since few descriptor array types exist)
    struct ArrCap { uint32_t sc; uint32_t ty; uint32_t cap; };
    std::vector<ArrCap> array_caps;
    auto find_arr_cap = [&](uint32_t sc, uint32_t ty) -> uint32_t {
        for (const auto& ac : array_caps) if (ac.sc == sc && ac.ty == ty) return ac.cap;
        return 0;
    };

    // Resource origins for merge analysis: (cap, root_var, subscripts...)
    struct Origin { uint32_t cap; uint32_t root; std::vector<uint32_t> subs; };
    std::vector<int32_t> origin_idx(b, -1);
    std::vector<Origin> origins;

    std::vector<uint8_t> stable(b, 0);
    for (size_t i = 0; i < n_ro; ++i) if (readonly_bufs[i] < b) stable[readonly_bufs[i]] = 1;

    for (uint32_t vid : m->global_vars) {
        const DecoEntry* db = m->find_deco(vid, DEC_BINDING);
        if (!db) continue;
        const uint32_t* v = m->inst_ptr(m->var_inst[vid]);
        uint32_t ptr = v[1], sc = v[3];
        uint32_t psc = 0, ty = 0;
        if (!m->pointee(ptr, psc, ty)) continue;
        auto [elem, count] = m->strip_arrays(ty);
        uint32_t eop = m->type_op(elem);
        uint32_t desc = VK_STORAGE_BUFFER;
        uint32_t img_dim = 0;
        bool has_dim = false;
        if (sc == SC_UNIFORM && eop == OP_TYPE_STRUCT) {
            desc = m->find_deco(elem, DEC_BUFFER_BLOCK) ? VK_STORAGE_BUFFER : VK_UNIFORM_BUFFER;
        } else if (sc == SC_STORAGE_BUFFER) {
            desc = VK_STORAGE_BUFFER;
        } else if (sc == SC_UNIFORM_CONSTANT) {
            if (eop == OP_TYPE_SAMPLER) desc = VK_SAMPLER;
            else {
                uint32_t img = (eop == OP_TYPE_SAMPLED_IMAGE) ? m->inst_ptr(m->type_inst[elem])[2] : elem;
                if (m->type_op(img) != OP_TYPE_IMAGE) continue;
                const uint32_t* it = m->inst_ptr(m->type_inst[img]);
                img_dim = it[3];
                has_dim = true;
                uint32_t sampled = it[7];
                if (eop == OP_TYPE_SAMPLED_IMAGE) desc = VK_COMBINED;
                else if (sampled == 2) desc = (img_dim == DIM_BUFFER) ? VK_STORAGE_TEXEL : VK_STORAGE_IMAGE;
                else desc = (img_dim == DIM_BUFFER) ? VK_UNIFORM_TEXEL : VK_SAMPLED_IMAGE;
            }
        } else {
            continue;
        }
        if (desc == VK_UNIFORM_BUFFER) stable[vid] = 1;
        uint32_t cap = cap_for[desc];
        if (has_dim && img_dim == 6) cap = 5310;
        else if (desc == VK_COMBINED && has_dim && img_dim == DIM_BUFFER) cap = 5311;
        origin_idx[vid] = static_cast<int32_t>(origins.size());
        origins.push_back({cap, vid, {}});
        uint32_t cur_ty = ty;
        while (true) {
            uint32_t op = m->type_op(cur_ty);
            if (op == OP_TYPE_ARRAY || op == OP_TYPE_RUNTIME_ARRAY) {
                if (!find_arr_cap(psc, cur_ty)) array_caps.push_back({psc, cur_ty, cap});
                cur_ty = m->inst_ptr(m->type_inst[cur_ty])[2];
            } else {
                break;
            }
        }
    }

    if (array_caps.empty()) {
        bool has_ptr_merge = false;
        for (uint32_t i = m->first_fn; i < m->off.size(); ++i) {
            const uint32_t* x = m->inst_ptr(i);
            uint32_t op = inst_op(x[0]);
            if ((op == OP_SELECT || op == OP_PHI) && m->type_op(x[1]) == OP_TYPE_POINTER) { has_ptr_merge = true; break; }
        }
        if (!has_ptr_merge) return 0;
    }

    for (uint32_t vid : m->global_vars) {
        if (m->inst_ptr(m->var_inst[vid])[3] == SC_PUSH_CONSTANT) stable[vid] = 1;
    }

    std::vector<uint8_t> uniform(b, 0);
    std::vector<uint32_t> ptr_types(b, NONE);
    for (uint32_t vid : m->global_vars) ptr_types[vid] = m->inst_ptr(m->var_inst[vid])[1];

    struct EdgeNode { uint32_t dst; uint32_t next; };
    std::vector<uint32_t> user_head(b, NONE);
    std::vector<EdgeNode> user_pool;
    auto add_user = [&](uint32_t u, uint32_t dst) {
        if (u < b && dst < b) {
            user_pool.push_back({dst, user_head[u]});
            user_head[u] = static_cast<uint32_t>(user_pool.size() - 1);
        }
    };

    std::vector<std::vector<uint32_t>> parents(b);
    struct MergeRec { uint32_t id; uint32_t phi_fn; }; // phi_fn == 0 for Select
    std::vector<MergeRec> merges;
    std::vector<uint8_t> varying_flow(b, 0);
    std::vector<uint8_t> indices(b, 0);
    std::vector<uint8_t> derived(b, 0);
    std::vector<uint32_t> need_caps;
    auto add_cap = [&](uint32_t c) {
        if (std::find(need_caps.begin(), need_caps.end(), c) == need_caps.end()) need_caps.push_back(c);
    };

    auto is_res_type = [&](uint32_t ty) {
        uint32_t op = m->type_op(ty);
        return op == OP_TYPE_SAMPLER || op == OP_TYPE_IMAGE || op == OP_TYPE_SAMPLED_IMAGE;
    };

    uint32_t cur_fn = 0;
    for (uint32_t i = 0; i < m->off.size(); ++i) {
        const uint32_t* x = m->inst_ptr(i);
        uint32_t len = inst_len(x[0]);
        uint32_t op = inst_op(x[0]);
        if (op == OP_FUNCTION) {
            cur_fn = x[2];
        } else if (op == OP_BRANCH_CONDITIONAL || op == OP_SWITCH) {
            if (len >= 2 && (x[1] >= b || !uniform[x[1]]) && cur_fn < b) varying_flow[cur_fn] = 1;
        } else if (op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN || op == OP_PTR_ACCESS_CHAIN || op == OP_IN_BOUNDS_PTR_ACCESS_CHAIN) {
            if (len >= 4 && x[2] < b && x[3] < b) {
                bool all_u = stable[x[3]] != 0;
                for (uint32_t k = 4; all_u && k < len; ++k) if (x[k] >= b || !uniform[x[k]]) all_u = false;
                if (all_u) stable[x[2]] = 1;
                ptr_types[x[2]] = x[1];
                add_user(x[3], x[2]);
                parents[x[2]] = {x[3]};
                uint32_t pt = ptr_types[x[3]];
                uint32_t sc = 0, ty = 0;
                if (pt != NONE && m->pointee(pt, sc, ty)) {
                    uint32_t start = (op == OP_PTR_ACCESS_CHAIN || op == OP_IN_BOUNDS_PTR_ACCESS_CHAIN) ? 5 : 4;
                    std::vector<uint32_t> subs;
                    for (uint32_t k = start; k < len; ++k) {
                        uint32_t cap = find_arr_cap(sc, ty);
                        if (!cap) break;
                        subs.push_back(x[k]);
                        origin_idx[x[2]] = static_cast<int32_t>(origins.size());
                        origins.push_back({cap, x[3], subs});
                        if (x[k] >= b || !uniform[x[k]]) {
                            if (x[k] < b) indices[x[k]] = 1;
                            derived[x[2]] = 1;
                            add_cap(cap);
                        }
                        ty = m->inst_ptr(m->type_inst[ty])[2];
                    }
                }
            }
        } else if ((op == OP_SELECT || op == OP_COPY_OBJECT || op == OP_PHI) && len >= 4 && m->type_op(x[1]) == OP_TYPE_POINTER && x[2] < b) {
            ptr_types[x[2]] = x[1];
            auto& ps = parents[x[2]];
            ps.clear();
            if (op == OP_SELECT) { for (uint32_t k = 4; k < len; ++k) ps.push_back(x[k]); }
            else if (op == OP_PHI) { for (uint32_t k = 3; k < len; k += 2) ps.push_back(x[k]); }
            else { for (uint32_t k = 3; k < len; ++k) ps.push_back(x[k]); }
            for (uint32_t v : ps) add_user(v, x[2]);
            if (op == OP_COPY_OBJECT && x[3] < b && stable[x[3]]) stable[x[2]] = 1;
            // Check >1 distinct parents
            bool multi = false;
            for (size_t k = 1; k < ps.size(); ++k) if (ps[k] != ps[0]) { multi = true; break; }
            if (multi && (op == OP_PHI || (op == OP_SELECT && (x[3] >= b || !uniform[x[3]])))) {
                merges.push_back({x[2], op == OP_PHI ? cur_fn : 0u});
            }
        } else if (op == OP_LOAD && len >= 4 && x[2] < b) {
            if (is_res_type(x[1])) add_user(x[3], x[2]);
            else if (len == 4 && x[3] < b && stable[x[3]]) uniform[x[2]] = 1;
        } else if ((op == OP_IMAGE || op == OP_IMAGE_TEXEL_POINTER || op == OP_SAMPLED_IMAGE ||
                    (op == OP_COPY_OBJECT && is_res_type(x[1]))) && len >= 4 && x[2] < b) {
            add_user(x[3], x[2]);
            if (op == OP_SAMPLED_IMAGE && len >= 5) add_user(x[4], x[2]);
        } else if (((op >= 41 && op <= 46) || (op >= 48 && op <= 52)) && len >= 3 && x[2] < b) {
            uniform[x[2]] = 1;
        } else if (op == OP_COMPOSITE_EXTRACT && len >= 4 && x[2] < b) {
            if (x[3] < b && uniform[x[3]]) uniform[x[2]] = 1;
        } else if (op == OP_EXT_INST && len >= 6 && m->is_glsl(x[3]) && x[4] >= 37 && x[4] <= 45 && x[2] < b) {
            bool all_u = true;
            for (uint32_t k = 5; k < len; ++k) if (x[k] >= b || !uniform[x[k]]) { all_u = false; break; }
            if (all_u) uniform[x[2]] = 1;
        } else if ((op == OP_VECTOR_EXTRACT_DYNAMIC || op == OP_COMPOSITE_CONSTRUCT || op == OP_COPY_OBJECT || op == OP_BITCAST ||
                    (op >= 109 && op <= 116) || (op >= 126 && op <= 152) || (op >= 154 && op <= 191) || (op >= 194 && op <= 205)) &&
                   len >= 4 && x[2] < b) {
            bool all_u = true;
            for (uint32_t k = 3; k < len; ++k) if (x[k] >= b || !uniform[x[k]]) { all_u = false; break; }
            if (all_u) uniform[x[2]] = 1;
        }
    }

    // Merge trace
    std::vector<uint32_t> seen_stamp(b, 0);
    uint32_t stamp = 0;
    for (const auto& mr : merges) {
        if (mr.phi_fn != 0 && mr.phi_fn < b && !varying_flow[mr.phi_fn]) continue;
        ++stamp;
        std::vector<uint32_t> pending = parents[mr.id];
        std::vector<int32_t> choices;
        while (!pending.empty()) {
            uint32_t v = pending.back();
            pending.pop_back();
            if (v >= b || seen_stamp[v] == stamp) continue;
            seen_stamp[v] = stamp;
            if (origin_idx[v] >= 0) {
                int32_t oi = origin_idx[v];
                bool dup = false;
                for (int32_t prev : choices) {
                    const auto& a = origins[prev];
                    const auto& c = origins[oi];
                    if (a.cap == c.cap && a.root == c.root && a.subs == c.subs) { dup = true; break; }
                }
                if (!dup) choices.push_back(oi);
            } else {
                for (uint32_t pv : parents[v]) pending.push_back(pv);
            }
        }
        if (choices.size() > 1) {
            derived[mr.id] = 1;
            for (int32_t oi : choices) add_cap(origins[oi].cap);
        }
    }

    if (need_caps.empty()) return 0;

    // BFS propagate derived along users
    std::vector<uint32_t> todo;
    for (uint32_t id = 0; id < b; ++id) if (derived[id]) todo.push_back(id);
    while (!todo.empty()) {
        uint32_t cur = todo.back();
        todo.pop_back();
        for (uint32_t e = user_head[cur]; e != NONE; e = user_pool[e].next) {
            uint32_t dst = user_pool[e].dst;
            if (!derived[dst]) {
                derived[dst] = 1;
                todo.push_back(dst);
            }
        }
    }

    std::vector<uint32_t> marked;
    for (uint32_t id = 0; id < b; ++id) {
        if ((indices[id] || derived[id]) && !m->find_deco(id, DEC_NON_UNIFORM)) {
            marked.push_back(id);
        }
    }
    add_cap(CAP_SHADER_NON_UNIFORM);
    std::sort(need_caps.begin(), need_caps.end());
    std::vector<uint32_t> add_caps;
    for (uint32_t c : need_caps) if (!m->has_cap(c)) add_caps.push_back(c);
    bool add_ext = (m->header[1] < 0x10500u && !m->has_ext("SPV_EXT_descriptor_indexing"));

    uint32_t after_caps = 0, first_type = m->first_fn;
    for (uint32_t i = 0; i < m->first_fn; ++i) {
        uint32_t op = inst_op(m->inst_ptr(i)[0]);
        if (op == OP_CAPABILITY) after_caps = i + 1;
        if (first_type == m->first_fn && op >= OP_TYPE_VOID && op <= OP_TYPE_LAST) first_type = i;
    }

    std::vector<uint32_t> ext_ins;
    if (add_ext) {
        ext_ins.push_back(0);
        encode_spv_string("SPV_EXT_descriptor_indexing", ext_ins);
        ext_ins[0] = make_head(static_cast<uint32_t>(ext_ins.size()), OP_EXTENSION);
    }

    std::vector<uint32_t> nw;
    nw.reserve(m->words.size() + add_caps.size() * 2 + marked.size() * 3 + 16);
    for (uint32_t i = 0; i < m->off.size(); ++i) {
        if (i == after_caps) {
            for (uint32_t c : add_caps) nw.insert(nw.end(), {make_head(2, OP_CAPABILITY), c});
            if (add_ext) nw.insert(nw.end(), ext_ins.begin(), ext_ins.end());
        }
        if (i == first_type) {
            for (uint32_t v : marked) nw.insert(nw.end(), {make_head(3, OP_DECORATE), v, DEC_NON_UNIFORM});
        }
        const uint32_t* x = m->inst_ptr(i);
        nw.insert(nw.end(), x, x + inst_len(x[0]));
    }
    m->words.swap(nw);
    m->parse_offsets(false);
    m->reindex();
    return static_cast<int>(marked.size());
}

const char* spv_fast_version() {
    return "vkspvfast-2";
}

const char* spv_fast_lib_path() {
#ifndef _WIN32
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&spv_fast_version), &info) && info.dli_fname) {
        return info.dli_fname;
    }
#endif
    return "";
}

int spv_mod_fast_opt(SpvMod* m, uint32_t flags) {
    if (!m) return 0;
    return run_fast_opt(*m, flags);
}

int spv_fast_opt_buf(const uint32_t* in_words, size_t in_count, uint32_t flags,
                     uint32_t** out_words, size_t* out_count) {
    if (!in_words || in_count < 5 || !out_words || !out_count) return -1;
    SpvMod m;
    if (!m.load(in_words, in_count, true)) return -2;
    int changes = run_fast_opt(m, flags);
    size_t total = 5 + m.words.size();
    auto* buf = static_cast<uint32_t*>(std::malloc(total * sizeof(uint32_t)));
    if (!buf) return -3;
    std::memcpy(buf, m.header, 5 * sizeof(uint32_t));
    if (!m.words.empty()) std::memcpy(buf + 5, m.words.data(), m.words.size() * sizeof(uint32_t));
    *out_words = buf;
    *out_count = total;
    return changes;
}

// ---- Cross-sub-interpreter native condvar gate (eliminates 10ms sleep polling in QueueGate) ----
void* spv_gate_create(int permits) {
    auto* g = static_cast<SpvGate*>(std::calloc(1, sizeof(SpvGate)));
    if (!g) return nullptr;
    pthread_mutex_init(&g->mu, nullptr);
    pthread_cond_init(&g->cv, nullptr);
    g->permits = permits > 0 ? permits : 1;
    g->stopped = 0;
    return g;
}

int spv_gate_acquire(void* ptr, int timeout_ms) {
    auto* g = static_cast<SpvGate*>(ptr);
    if (!g) return -1;
    pthread_mutex_lock(&g->mu);
    struct timespec ts{};
    if (timeout_ms >= 0) {
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += timeout_ms / 1000;
        ts.tv_nsec += static_cast<long>(timeout_ms % 1000) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000L; }
    }
    while (!g->stopped && g->permits <= 0) {
        int rc = (timeout_ms >= 0) ? pthread_cond_timedwait(&g->cv, &g->mu, &ts)
                                   : pthread_cond_wait(&g->cv, &g->mu);
        if (rc != 0 && !g->stopped && g->permits <= 0) {
            pthread_mutex_unlock(&g->mu);
            return 0; // timed out
        }
    }
    if (g->stopped) {
        pthread_mutex_unlock(&g->mu);
        return -1;
    }
    g->permits--;
    pthread_mutex_unlock(&g->mu);
    return 1;
}

void spv_gate_release(void* ptr) {
    auto* g = static_cast<SpvGate*>(ptr);
    if (!g) return;
    pthread_mutex_lock(&g->mu);
    g->permits++;
    pthread_cond_signal(&g->cv);
    pthread_mutex_unlock(&g->mu);
}

void spv_gate_stop(void* ptr) {
    auto* g = static_cast<SpvGate*>(ptr);
    if (!g) return;
    pthread_mutex_lock(&g->mu);
    g->stopped = 1;
    pthread_cond_broadcast(&g->cv);
    pthread_mutex_unlock(&g->mu);
}

int spv_gate_is_stopped(void* ptr) {
    auto* g = static_cast<SpvGate*>(ptr);
    if (!g) return 1;
    pthread_mutex_lock(&g->mu);
    int s = g->stopped;
    pthread_mutex_unlock(&g->mu);
    return s;
}

void spv_gate_destroy(void* ptr) {
    auto* g = static_cast<SpvGate*>(ptr);
    if (!g) return;
    pthread_cond_destroy(&g->cv);
    pthread_mutex_destroy(&g->mu);
    std::free(g);
}

} // extern "C"
