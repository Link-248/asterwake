// LZHAM for DATNX, 32 KiB history and default table rates. The caller checks
// the wrapper and Adler-32. No input padding, seed dictionary or global state.
#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef struct {
    const uint8_t *next, *end;
    uint64_t bits;
    unsigned left;
    int failed;
} Input;

static unsigned take(Input *in, unsigned n)
{
    while (in->left < n) {
        if (in->next == in->end) {
            in->failed = 1;
            return 0;
        }
        in->bits = in->bits << 8 | *in->next++;
        in->left += 8;
    }
    in->left -= n;
    return (in->bits >> in->left) & ((UINT64_C(1) << n) - 1);
}

enum { SYMBOLS = 257, WIDTH = 16 };
typedef struct {
    unsigned size, cycle, remaining, total;
    uint16_t frequency[SYMBOLS], symbol[SYMBOLS];
    unsigned first[WIDTH+1], limit[WIDTH+1], offset[WIDTH+1];
} Model;

// Stable order is essential when two symbols have the same weight.
static void sort_leaves(Model *m, unsigned order[])
{
    unsigned temp[SYMBOLS];
    for (unsigned i = 0; i < m->size; ++i) order[i] = i;
    for (unsigned shift = 0; shift < 16; shift += 8) {
        unsigned index[257] = {0};
        for (unsigned i = 0; i < m->size; ++i)
            ++index[1 + ((m->frequency[i] >> shift) & 255)];
        for (unsigned i = 1; i < 256; ++i) index[i] += index[i-1];
        for (unsigned i = 0; i < m->size; ++i)
            temp[index[(m->frequency[order[i]] >> shift) & 255]++] = order[i];
        memcpy(order, temp, m->size * sizeof(*temp));
    }
}

// Merge two sorted queues. Take a leaf before a subtree of equal weight.
static void lengths(Model *m, unsigned width[])
{
    unsigned order[SYMBOLS], weight[2*SYMBOLS], parent[2*SYMBOLS];
    unsigned n = m->size, leaf = 0, root = n;
    sort_leaves(m, order);
    for (unsigned i = 0; i < n; ++i) weight[i] = m->frequency[order[i]];
    for (unsigned i = n; i < 2*n-1; ++i) {
        weight[i] = 0;
        for (unsigned child = 0; child < 2; ++child) {
            unsigned j = leaf < n && (root >= i || weight[leaf] <= weight[root]) ? leaf++ : root++;
            parent[j] = i;
            weight[i] += weight[j];
        }
    }
    // The parents follow their children, so use the same array for depths.
    parent[2*n-2] = 0;
    for (unsigned i = 2*n-2; i-- > 0;) parent[i] = 1 + parent[parent[i]];
    for (unsigned i = 0; i < n; ++i) width[order[i]] = parent[i];
}

// Truncate oversubscribed codes, splitting the deepest remaining shorter
// code for each excess leaf. Preserve the old (length, symbol) rank.
static int shorten(unsigned width[], unsigned n)
{
    unsigned count[WIDTH+1] = {0}, total = 0, rank[SYMBOLS];
    for (unsigned i = 0; i < n; ++i) {
        unsigned len = width[i] > WIDTH ? WIDTH : width[i];
        ++count[len];
        total += 1u << (WIDTH - len);
    }
    if (total == (1u << WIDTH)) return 1;
    while (total > (1u << WIDTH)) {
        unsigned len = WIDTH-1;
        while (len && !count[len]) --len;
        if (!len || !count[WIDTH]) return 0;
        --count[WIDTH];
        --count[len];
        count[len+1] += 2;
        --total;
    }
    for (unsigned i = 0; i < n; ++i) {
        rank[i] = 0;
        for (unsigned j = 0; j < n; ++j)
            rank[i] += width[j] < width[i] || (width[j] == width[i] && j < i);
    }
    for (unsigned len = 1; len <= WIDTH; ++len) count[len] += count[len-1];
    for (unsigned i = 0; i < n; ++i) {
        width[i] = 1;
        while (rank[i] >= count[width[i]]) ++width[i];
    }
    return 1;
}

static void rescale(Model *m)
{
    m->total = 0;
    for (unsigned i = 0; i < m->size; ++i) {
        m->frequency[i] = (m->frequency[i] + 1) >> 1;
        m->total += m->frequency[i];
    }
}

static int rebuild(Model *m)
{
    unsigned width[SYMBOLS], count[WIDTH+1] = {0}, next[WIDTH+1];
    while (m->total >= 32768) rescale(m);
    lengths(m, width);
    if (!shorten(width, m->size)) return 0;
    for (unsigned i = 0; i < m->size; ++i) ++count[width[i]];
    unsigned code = 0, at = 0;
    for (unsigned len = 1; len <= WIDTH; ++len) {
        m->first[len] = code;
        m->offset[len] = next[len] = at;
        at += count[len];
        m->limit[len] = code + count[len];
        code = m->limit[len] << 1;
    }
    for (unsigned i = 0; i < m->size; ++i) m->symbol[next[width[i]]++] = i;
    unsigned max = 64 * ((m->size < 24 ? 24 : m->size) + 6);
    m->cycle = m->cycle ? 2 * m->cycle : 16;
    if (m->cycle > max) m->cycle = max;
    m->remaining = m->cycle;
    return 1;
}

static unsigned symbol(Input *in, Model *m)
{
    unsigned code = 0;
    for (unsigned len = 1; len <= WIDTH; ++len) {
        code = code << 1 | take(in, 1);
        if (code < m->limit[len]) {
            unsigned value = m->symbol[m->offset[len] + code - m->first[len]];
            ++m->frequency[value];
            ++m->total;
            if (!--m->remaining && !rebuild(m)) in->failed = 1;
            return value;
        }
    }
    in->failed = 1;
    return 0;
}

enum { LITERAL, DELTA, MAIN, REPEAT, REPEAT_AFTER_MATCH, LARGE, LARGE_AFTER_MATCH, LOW, MODELS };
enum { MATCH, IS_REPEAT, RECENT, SINGLE, SECOND, THIRD, FLAGS };
typedef struct {
    Input in;
    Model table[MODELS];
    unsigned probability[FLAGS][12], state, history[4];
    uint32_t range, value;
    uint8_t *out;
    size_t used, capacity;
} Decoder;

static void flush(Decoder *d, unsigned mode)
{
    if (mode == 1) {
        for (unsigned i = 0; i < MODELS; ++i) {
            Model *m = &d->table[i];
            if (m->total > m->size) rescale(m);
            m->cycle = m->remaining = 8;
        }
    } else if (mode == 2) {
        // MAIN has two special symbols and eight lengths for each distance slot.
        static const unsigned sizes[] = {256, 256, 2 + 29*8, 257, 257, 250, 250, 16};
        for (unsigned i = 0; i < FLAGS; ++i)
            for (unsigned j = 0; j < 12; ++j) d->probability[i][j] = 1024;
        for (unsigned i = 0; i < MODELS; ++i) {
            Model *m = &d->table[i];
            m->cycle = 0;
            m->total = m->size = sizes[i];
            for (unsigned j = 0; j < m->size; ++j) m->frequency[j] = 1;
            if (!rebuild(m)) d->in.failed = 1;
        }
    }
}

// Binary range codes share a stream with the adaptive Huffman codes.
static int flag(Decoder *d, unsigned which)
{
    unsigned *p = &d->probability[which][d->state];
    while (d->range < 0x01000000) {
        d->value = d->value << 8 | take(&d->in, 8);
        d->range <<= 8;
    }
    uint32_t split = *p * (d->range >> 11);
    if (d->value < split) {
        *p += (2048 - *p) >> 5;
        d->range = split;
        return 0;
    }
    *p -= *p >> 5;
    d->range -= split;
    d->value -= split;
    return 1;
}

static void reset_history(Decoder *d)
{
    d->state = 0;
    for (unsigned i = 0; i < 4; ++i) d->history[i] = 1;
}

static unsigned match_length(Decoder *d, unsigned kind)
{
    unsigned n = kind == REPEAT ? 2 : 9;
    n += symbol(&d->in, &d->table[kind + (d->state >= 7)]);
    if (n < 258) return n;
    static const unsigned base[] = {258, 514, 1538, 5634};
    static const unsigned width[] = {8, 10, 12, 16};
    unsigned slot = 0;
    while (slot < 3 && take(&d->in, 1)) ++slot;
    return base[slot] + take(&d->in, width[slot]);
}

static unsigned distance(Decoder *d, unsigned slot)
{
    if (slot < 4) return slot;
    unsigned width = slot / 2 - 1;
    unsigned base = (2 + (slot & 1)) << width;
    if (width < 3) return base + take(&d->in, width);
    unsigned hi = width > 4 ? take(&d->in, width-4) : 0;
    unsigned lo = symbol(&d->in, &d->table[LOW]);
    if (width == 3 && lo >= 8) d->in.failed = 1;
    return base + (hi << 4) + lo;
}

static unsigned repeat(Decoder *d)
{
    int recent = flag(d, RECENT);
    if (recent && flag(d, SINGLE)) {
        d->state = d->state < 7 ? 9 : 11;
        return 1;
    }
    unsigned n = match_length(d, REPEAT);
    if (!recent) {
        unsigned index = flag(d, SECOND) ? 1 : flag(d, THIRD) ? 2 : 3;
        unsigned offset = d->history[index];
        memmove(d->history+1, d->history, index * sizeof(unsigned));
        d->history[0] = offset;
    }
    d->state = d->state < 7 ? 8 : 11;
    return n;
}

static int literal(Decoder *d)
{
    static const unsigned next[] = {0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 4, 5};
    if (d->used == d->capacity) return 0;
    int delta = d->state >= 7;
    unsigned byte = symbol(&d->in, &d->table[delta ? DELTA : LITERAL]);
    if (delta) {
        if (d->history[0] > d->used) return 0;
        byte ^= d->out[d->used - d->history[0]];
    }
    d->out[d->used++] = byte;
    d->state = next[d->state];
    return 1;
}

static int compressed(Decoder *d)
{
    d->value = take(&d->in, 32);
    d->range = UINT32_MAX;
    reset_history(d);
    flush(d, take(&d->in, 2));
    while (!d->in.failed) {
        if (!flag(d, MATCH)) {
            if (!literal(d)) return 0;
            continue;
        }
        unsigned n;
        if (flag(d, IS_REPEAT)) {
            n = repeat(d);
        } else {
            unsigned code = symbol(&d->in, &d->table[MAIN]);
            if (!code) return !d->in.failed;
            if (code == 1) {
                reset_history(d);
                continue;
            }
            code -= 2;
            n = 2 + (code & 7);
            if (n == 9) n = match_length(d, LARGE);
            memmove(d->history+1, d->history, 3 * sizeof(unsigned));
            d->history[0] = distance(d, 1 + (code >> 3));
            d->state = d->state < 7 ? 7 : 10;
        }
        unsigned back = d->history[0];
        if (d->in.failed || back > d->used || n > 65536 || n > d->capacity - d->used) return 0;
        for (unsigned i = 0; i < n; ++i) {
            d->out[d->used] = d->out[d->used - back];
            ++d->used;
        }
    }
    return 0;
}

static int stored(Decoder *d)
{
    unsigned n = take(&d->in, 24);
    unsigned check = take(&d->in, 8);
    if (d->in.failed || check != ((n ^ (n >> 8) ^ (n >> 16)) & 255)) return 0;
    ++n;
    if (n > d->capacity - d->used || n > (size_t)(d->in.end - d->in.next)) return 0;
    memcpy(d->out + d->used, d->in.next, n);
    d->in.next += n;
    d->used += n;
    return 1;
}

// Each block starts at a byte boundary. A short read poisons the whole member.
__attribute__((visibility("default")))
int nx_lzham15(const uint8_t *data, size_t size, uint8_t *output, size_t capacity)
{
    if (!data || size < 7 || (!output && capacity)) return 0;
    Decoder d = {.in = {.next = data + 2, .end = data + size - 4}, .out = output, .capacity = capacity};
    flush(&d, 2);
    while (!d.in.failed && d.in.next < d.in.end) {
        d.in.left = 0;
        switch (take(&d.in, 2)) {
        case 0:
            flush(&d, take(&d.in, 2));
            d.in.left = 0;
            if (take(&d.in, 32) != 0xffff) return 0;
            break;
        case 1:
            if (!compressed(&d)) return 0;
            break;
        case 2:
            if (!stored(&d)) return 0;
            break;
        case 3:
            return d.in.next == d.in.end && d.used == capacity;
        }
    }
    return 0;
}
