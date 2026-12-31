// Optional CPU helpers for the translator's Python instruction lists. No static
// Python references, including across the worker's sub-interpreters. On a shape
// not covered here, return None before making any edits and use the Python pass.
#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <limits.h>
#include <stdint.h>

enum { OpName = 5, OpExtInst = 12, OpFunctionEnd = 56, OpVariable = 59, OpLoad = 61,
       OpStore = 62, OpDecorate = 71, OpCompositeExtract = 81, OpLabel = 248, OpSwitch = 251 };

static inline uint64_t word(PyObject *n) {
    if (!PyLong_CheckExact(n)) return UINT64_MAX;
    unsigned long w = PyLong_AsUnsignedLong(n);
    if (w == ULONG_MAX && PyErr_Occurred()) { PyErr_Clear(); return UINT64_MAX; }
    return w;
}

#define at(a, i) PyList_GET_ITEM((a), (i))
#define len(a) PyList_GET_SIZE(a)
#define w(a, i) word(at(a, i))
static inline int opcode(PyObject *x) {
    if (!PyList_CheckExact(x) || len(x) < 1) return -1;
    uint64_t tag = w(x, 0);
    return (tag >> 16) == (uint64_t)len(x) && tag <= UINT32_MAX ? (int)(tag & 65535u) : -1;
}

static inline uint32_t read_u32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

typedef struct { uint32_t key; PyObject *value; } Word;
static PyObject *unpack(PyObject *self, PyObject *data) {
    (void)self;
    if (!PyBytes_CheckExact(data)) Py_RETURN_NONE;
    Py_ssize_t bytes = PyBytes_GET_SIZE(data), n = bytes / 4;
    const unsigned char *p = (const unsigned char *)PyBytes_AS_STRING(data);
    if (bytes % 4 || n < 5 || read_u32(p) != 0x07230203) Py_RETURN_NONE;
    unsigned slots = 1024;
    while (slots < 32768 && slots < n) slots *= 2;
    Word *cache = PyMem_Calloc(slots, sizeof(*cache));
    if (!cache) return PyErr_NoMemory();
    // Only borrow references. The header and each row own their words until
    // this call returns. A cache collision makes another ordinary Python int.
    PyObject *head = NULL, *ins = PyList_New(0), *ops = NULL, *out = NULL;
    unsigned char seen[65536 / 8] = {0};
    if (!ins || !(ops = PySet_New(NULL))) goto done;
    for (Py_ssize_t i = 0; i < n;) {
        uint32_t tag = read_u32(p + 4*i), size = i ? tag >> 16 : 5;
        if (!size || size > n-i) { out = Py_NewRef(Py_None); goto done; }
        if (i) {
            unsigned op = tag & 65535u, bit = 1u << (op & 7);
            if (!(seen[op >> 3] & bit)) {
                PyObject *k = PyLong_FromLong(op);
                if (!k) goto done;
                int failed = PySet_Add(ops, k);
                Py_DECREF(k);
                if (failed) goto done;
                seen[op >> 3] |= bit;
            }
        }
        PyObject *row = PyList_New(size);
        if (!row) goto done;
        for (uint32_t j = 0; j < size; ++j) {
            uint32_t v = read_u32(p + 4*(i + j));
            Word *slot = &cache[((v * UINT32_C(2654435761)) >> 17) & (slots-1)];
            if (slot->key == v && slot->value)
                PyList_SET_ITEM(row, j, Py_NewRef(slot->value));
            else {
                slot->key = v;
                slot->value = PyLong_FromUnsignedLong(v);
                if (!slot->value) { Py_DECREF(row); goto done; }
                PyList_SET_ITEM(row, j, slot->value);
            }
        }
        if (!i) head = row;
        else {
            int failed = PyList_Append(ins, row);
            Py_DECREF(row);
            if (failed) goto done;
        }
        i += size;
    }
    PyObject *frozen = PyFrozenSet_New(ops);
    if (frozen) { out = PyTuple_Pack(3, head, ins, frozen); Py_DECREF(frozen); }
done:
    PyMem_Free(cache);
    Py_XDECREF(head); Py_XDECREF(ins); Py_XDECREF(ops);
    return out;
}

static PyObject *pack(PyObject *self, PyObject *args) {
    (void)self;
    PyObject *head, *ins;
    if (!PyArg_ParseTuple(args, "OO", &head, &ins)) return NULL;
    if (!PyList_CheckExact(head) || !PyList_CheckExact(ins)) Py_RETURN_NONE;
    Py_ssize_t n = len(head);
    for (Py_ssize_t i = 0; i < len(ins); ++i) {
        PyObject *x = at(ins,i);
        if (!PyList_CheckExact(x) || len(x) > PY_SSIZE_T_MAX/4 - n) Py_RETURN_NONE;
        n += len(x);
    }
    if (n > PY_SSIZE_T_MAX/4) Py_RETURN_NONE;
    PyObject *out = PyBytes_FromStringAndSize(NULL, 4*n);
    if (!out) return NULL;
    unsigned char *p = (unsigned char *)PyBytes_AS_STRING(out);
    for (Py_ssize_t i = -1; i < len(ins); ++i) {
        PyObject *x = i < 0 ? head : at(ins,i);
        for (Py_ssize_t j = 0; j < len(x); ++j) {
            uint64_t v = w(x,j);
            if (v > UINT32_MAX) { Py_DECREF(out); Py_RETURN_NONE; }
            p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
            p += 4;
        }
    }
    return out;
}

// One table entry per possible id. A variable has a store block and value,
// a load has a variable number and (only if pending) a block to test.
typedef struct {
    PyObject *value;
    uint32_t block, var;
    unsigned char local, bad;
} Slot;

static PyObject *promote(PyObject *self, PyObject *args) {
    (void)self;
    PyObject *body, *vars, *gone, *check;
    const unsigned char *ranges;
    Py_ssize_t bound, size;
    if (!PyArg_ParseTuple(args,"OOOny#O",&body,&vars,&gone,&bound,&ranges,&size,&check)) return NULL;
    if (!PyList_CheckExact(body) || !PySet_CheckExact(vars) || !PySet_CheckExact(gone) ||
        bound <= 1 || bound > (1<<20) || len(body) < 64 || bound/8 > len(body)) Py_RETURN_NONE;
    Slot *s = PyMem_Calloc(bound,sizeof(*s));
    if (!s) return PyErr_NoMemory();
    uint32_t end = (uint32_t)bound, block = 0;
    PyObject *names = PySequence_List(vars), *cfg = NULL, *pending = NULL, *bad = NULL, *out = NULL;
    if (!names || !(cfg = PyList_New(0)) || !(pending = PyList_New(0))) goto fail;
    for (Py_ssize_t j = 0; j < len(names); ++j) {
        uint64_t id = w(names,j);
        if (!id || id >= end) goto fallback;
        s[id].local = 1;
    }
    for (Py_ssize_t i = 0; i < len(body); ++i) {
        PyObject *x = at(body,i);
        int op = opcode(x);
        if (op < 0) goto fallback;
        // Let the reference code diagnose truncated fixed-operand instructions.
        if (2*op+1 < size && ranges[2*op+1] > len(x)) goto fallback;
        if (op >= OpLabel && op <= OpSwitch) {
            // A branch before the first label has no predecessor. Preserve
            // Python's diagnostic order if the input graph is malformed.
            if (!block && op != OpLabel) goto fallback;
            if (op == OpLabel) {
                if (len(x) != 2 || !w(x,1) || w(x,1) >= end) goto fallback;
                block = (uint32_t)w(x,1);
            }
            if (PyList_Append(cfg,x)) goto fail;
        }
        if (op == OpVariable) {
            if (len(x) < 4 || w(x,2) >= end) goto fallback;
            if (s[w(x,2)].local) continue;
        }
        if (op == OpStore && len(x) == 3) {
            uint64_t v = w(x,1), val = w(x,2);
            if (!block || !v || v >= end || !val || val >= end) goto fallback;
            if (s[v].local && !s[val].local) {
                if (s[v].block) s[v].bad = 1;
                else { s[v].block = block; s[v].value = Py_NewRef(at(x,2)); }
                continue;
            }
        }
        if (op == OpLoad && len(x) == 4) {
            uint64_t v = w(x,3), id = w(x,2);
            if (!block || !v || v >= end || !id || id >= end || s[id].local || s[id].var) goto fallback;
            if (s[v].local) {
                s[id].var = (uint32_t)v;
                if (s[v].block != block) s[id].block = block;
                continue;
            }
        }
        for (Py_ssize_t j = 1; j < len(x); ++j) {
            uint64_t id = w(x,j);
            if (id > UINT32_MAX) goto fallback;
            if (id < end && s[id].local) s[id].bad = 1;
        }
    }
    if (!block) goto fallback;
    for (uint32_t i = 1; i < end; ++i) {
        uint32_t v = s[i].var, load = s[i].block;
        if (!v || !load || s[v].bad) continue;
        if (!s[v].block || s[v].block == load) { s[v].bad = 1; continue; }
        PyObject *row = Py_BuildValue("(III)",v,s[v].block,load);
        if (!row) goto fail;
        int failed = PyList_Append(pending,row);
        Py_DECREF(row);
        if (failed) goto fail;
    }
    if (len(pending) || len(cfg) > 1) {
        bad = PyObject_CallFunctionObjArgs(check,cfg,pending,NULL);
        if (!bad) goto fail;
        if (!PyList_CheckExact(bad)) goto fallback;
        for (Py_ssize_t i = 0; i < len(bad); ++i) {
            uint64_t v = w(bad,i);
            if (!v || v >= end) goto fallback;
            s[v].bad = 1;
        }
    }
    // Resolve load-to-load chains before mutating a row. Each final value is
    // borrowed from a stored value kept alive by its local slot.
    for (uint32_t i = 1; i < end; ++i) {
        uint32_t v = s[i].var;
        if (!v || s[v].bad) continue;
        PyObject *value = s[v].value;
        if (!value) goto fallback;
        for (uint32_t steps = 0;; ++steps) {
            uint64_t id = word(value);
            if (steps >= end || id >= end) goto fallback;
            Slot *next = &s[id];
            if (!next->var || s[next->var].bad) break;
            if (next->value) { value = next->value; break; }
            value = s[next->var].value;
            if (!value) goto fallback;
        }
        s[i].value = value;
    }
    // Supported shapes are known now. Preserve relative order, including debug
    // instructions. Operand spans come from the Python remapper itself.
    int changed = 0;
    for (Py_ssize_t j = 0; j < len(names); ++j) {
        if (s[w(names,j)].bad) continue;
        if (PySet_Add(gone,at(names,j))) goto fail;
        changed = 1;
    }
    if (!changed) { out = Py_NewRef(body); goto done; }
    if (!(out = PyList_New(0))) goto fail;
    for (Py_ssize_t i = 0; i < len(body); ++i) {
        PyObject *x = at(body,i);
        int op = opcode(x);
        if (op < 0) goto mutated;
        unsigned from = op == OpVariable ? 2 : op == OpStore && len(x) == 3 ? 1 : op == OpLoad && len(x) == 4 ? 3 : 0;
        if (from && (len(x) <= from || w(x,from) >= end)) goto mutated;
        if (from && s[w(x,from)].local && !s[w(x,from)].bad) continue;
        Py_ssize_t start = 3, stop = len(x);
        if (2*op+1 < size) {
            start = ranges[2*op];
            unsigned limit = ranges[2*op+1];
            if (limit && limit < stop) stop = limit;
        }
        for (Py_ssize_t j = start; j < stop; ++j) {
            uint64_t id = w(x,j);
            if (id < end && s[id].var && s[id].value && PyList_SetItem(x,j,Py_NewRef(s[id].value))) goto fail;
        }
        if (PyList_Append(out,x)) goto fail;
    }
    goto done;
fallback:
    out = Py_NewRef(Py_None);
    goto done;
mutated:
    PyErr_SetString(PyExc_ValueError,"instruction changed during promotion");
fail:
    Py_CLEAR(out);
done:
    for (uint32_t i = 1; i < end; ++i)
        if (s[i].local) Py_XDECREF(s[i].value);
    Py_XDECREF(names); Py_XDECREF(cfg); Py_XDECREF(pending); Py_XDECREF(bad);
    PyMem_Free(s);
    return out;
}

// Count the same prospective ids as _drop_unread, including any literals the
// existing pass treats as ids. A literal outside the bound cannot be a result.
static PyObject *drop(PyObject *self, PyObject *args) {
    (void)self;
    PyObject *ins, *out = NULL;
    Py_ssize_t first,bound,nops;
    const unsigned char *ops;
    if (!PyArg_ParseTuple(args,"Onny#",&ins,&first,&bound,&ops,&nops)) return NULL;
    if (!PyList_CheckExact(ins) || first < 0 || first > len(ins) ||
        bound <= 1 || bound > (1<<20) || bound/8 > len(ins)) Py_RETURN_NONE;
    uint32_t *uses = PyMem_Calloc(bound,sizeof(*uses));
    unsigned char *gone = PyMem_Calloc(bound,1);
    unsigned char *remove = PyMem_Calloc(len(ins)-first+1,1);
    if (!uses || !gone || !remove) { PyErr_NoMemory(); goto done; }
    for (Py_ssize_t i = first; i < len(ins); ++i) {
        PyObject *x = at(ins,i);
        int op = opcode(x);
        if (op < 0) goto fallback;
        if (op < nops && ops[op] && (len(x) < 3 || w(x,2) >= (uint64_t)bound)) goto fallback;
        for (Py_ssize_t j = 1; j < len(x); ++j) {
            if (op == OpCompositeExtract && j >= 4) break;
            if (op == OpExtInst && j == 4) continue;
            uint64_t id = w(x,j);
            if (id > UINT32_MAX) goto fallback;
            if (id < (uint64_t)bound && ++uses[id] == 0) goto fallback;
        }
    }
    for (Py_ssize_t i = len(ins); i-- > first;) {
        PyObject *x = at(ins,i);
        int op = opcode(x);
        if (op < 0) goto fallback;
        if (op >= nops || !ops[op] || uses[w(x,2)] != 1) continue;
        gone[w(x,2)] = 1;
        remove[i-first] = 1;
        for (Py_ssize_t j = 1; j < len(x); ++j) {
            if (op == OpCompositeExtract && j >= 4) break;
            if (op == OpExtInst && j == 4) continue;
            uint64_t id = w(x,j);
            if (id < (uint64_t)bound) --uses[id];
        }
    }
    out = PyList_New(0);
    if (!out) goto done;
    for (Py_ssize_t i = 0; i < len(ins); ++i) {
        PyObject *x = at(ins,i);
        int op = opcode(x);
        if (op < 0) goto fallback;
        if (i < first) {
            if (op == OpName || op == OpDecorate) {
                if (len(x)<2) goto fallback;
                if (w(x,1)<(uint64_t)bound && gone[w(x,1)]) continue;
            }
        } else if (remove[i-first]) continue;
        if (PyList_Append(out,x)) { Py_CLEAR(out); goto done; }
    }
    goto done;
fallback:
    Py_XDECREF(out);
    out = Py_NewRef(Py_None);
done:
    PyMem_Free(uses); PyMem_Free(gone); PyMem_Free(remove);
    return out;
}

// Equivalent to ins.index([1 << 16 | OpFunctionEnd], begin), skipping all
// other row lengths without calling list equality on every instruction.
static PyObject *function_end(PyObject *self, PyObject *args) {
    (void)self;
    PyObject *ins;
    Py_ssize_t begin;
    if (!PyArg_ParseTuple(args,"On",&ins,&begin)) return NULL;
    if (!PyList_CheckExact(ins) || begin < 0) Py_RETURN_NONE;
    for (Py_ssize_t i = begin; i < len(ins); ++i) {
        PyObject *x = at(ins,i);
        if (!PyList_CheckExact(x)) Py_RETURN_NONE;
        if (len(x) == 1 && w(x,0) == ((1u << 16) | OpFunctionEnd)) return PyLong_FromSsize_t(i);
    }
    Py_RETURN_NONE;
}

static PyMethodDef methods[] = {
    {"function_end",function_end,METH_VARARGS,NULL},
    {"unpack",unpack,METH_O,NULL},
    {"pack",pack,METH_VARARGS,NULL},
    {"promote",promote,METH_VARARGS,NULL},
    {"drop",drop,METH_VARARGS,NULL},
    {NULL,NULL,0,NULL}
};
static int init(PyObject *m) {
    return PyModule_AddStringConstant(m, "source", DMSH_SPV_SOURCE);
}
static struct PyModuleDef_Slot slots[] = {
    {Py_mod_exec,init},
    {Py_mod_multiple_interpreters,Py_MOD_PER_INTERPRETER_GIL_SUPPORTED},
    {0,NULL}
};
static struct PyModuleDef module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_dmsh_spv",
    .m_size = 0,
    .m_methods = methods,
    .m_slots = slots,
};
PyMODINIT_FUNC PyInit__dmsh_spv(void) { return PyModuleDef_Init(&module); }
