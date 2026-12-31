// The parts of the SDK's movie library the host calls, as 32-bit code of this test's own: buffers, media data, an event that counts
typedef struct { void *data; unsigned cap; int off, size; } Buffer;
typedef struct { const char *key[24]; int value[24][4]; int n; } MediaData;
#define NAME(x) __asm__(#x)
void set_data(Buffer *, void *, unsigned) NAME(_ZN5movie6Buffer18SetDataAndCapacityEPvj);
void set_range(Buffer *, int, int) NAME(_ZN5movie6Buffer8SetRangeEii);
void *data(const Buffer *) NAME(_ZNK5movie6Buffer4DataEv);
unsigned capacity(const Buffer *) NAME(_ZNK5movie6Buffer8CapacityEv);
unsigned size(const Buffer *) NAME(_ZNK5movie6Buffer4SizeEv);
void set_int32(MediaData *, const char *, int) NAME(_ZN5movie9MediaData8SetInt32EPKci);
void set_rect(MediaData *, const char *, int, int, int, int) NAME(_ZN5movie9MediaData7SetRectEPKciiii);
_Bool find_int32(const MediaData *, const char *, int *) NAME(_ZNK5movie9MediaData9FindInt32EPKcPi);
_Bool find_buffer(const MediaData *, const char *, Buffer **) NAME(_ZNK5movie9MediaData10FindBufferEPKcPPNS_6BufferE);
void signal_event(int *) NAME(_ZN2nn2os11SignalEventEPNS0_9EventTypeE);
int decoder_vtable[8] NAME(_ZTVN5movie7DecoderE) = {1};

static int same(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }
static int *slot(MediaData *m, const char *k) {
    for (int i = 0; i < m->n; i++) if (same(m->key[i], k)) return m->value[i];
    m->key[m->n] = k; return m->value[m->n++];
}
void set_data(Buffer *b, void *p, unsigned cap) { *b = (Buffer){p, cap, 0, 0}; }
void set_range(Buffer *b, int off, int n) { b->off = off; b->size = n; }
void *data(const Buffer *b) { return (char *)b->data + b->off; }
unsigned capacity(const Buffer *b) { return b->cap; }
unsigned size(const Buffer *b) { return (unsigned)b->size; }
void set_int32(MediaData *m, const char *k, int v) { slot(m, k)[0] = v; }
void set_rect(MediaData *m, const char *k, int l, int t, int r, int b) { int *v = slot(m, k); v[0] = l; v[1] = t; v[2] = r; v[3] = b; }
_Bool find_int32(const MediaData *m, const char *k, int *v) { for (int i = 0; i < m->n; i++) if (same(m->key[i], k)) { *v = m->value[i][0]; return 1; } return 0; }
_Bool find_buffer(const MediaData *m, const char *k, Buffer **b) { return find_int32(m, k, (int *)b); }
void signal_event(int *e) { __atomic_fetch_add(e, 1, __ATOMIC_SEQ_CST); }
