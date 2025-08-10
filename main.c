/* gc_net_template.h
   Minimal GC scaffold tailored for network programming.
   Design:
     - Explicit roots (no stack scanning): register pointers that must stay alive.
     - Stop-the-world mark–sweep: run at safe points in the event loop.
     - Finalizers: close sockets, free OS resources before memory is reclaimed.
     - Net buffers: GC-managed read/write buffers to simplify lifetime.
*/

#ifndef GC_NET_TEMPLATE_H
#define GC_NET_TEMPLATE_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* ---------- Types & headers ---------- */

typedef struct GCHeader GCHeader;
typedef void (*GCTraceFn)(void *obj, void (*visit)(void **slot));
typedef void (*GCFinalizerFn)(void *obj);

struct GCHeader {
    GCHeader *next;           // intrusive list of all GC blocks
    size_t    size;           // payload size (not incl header)
    uint8_t   marked;         // mark bit
    GCTraceFn trace;          // per-type tracer (may be NULL if leaf)
    GCFinalizerFn finalizer;  // optional finalizer (e.g., close fd)
    // (Optionally add: generation, flags, alloc_site, stats...)
};

typedef struct {
    void   ***slots;      // dynamic array of pointer-to-pointer roots
    size_t   len, cap;
} GCRootSet;

typedef struct {
    GCHeader *heap;       // list of all blocks
    GCRootSet roots;      // explicit roots
    size_t    bytes_since_gc;
    size_t    last_live_bytes;
    size_t    gc_threshold; // trigger GC when bytes_since_gc > threshold
    // (Optionally add: free lists / size classes for speed)
} GC;

/* One global GC instance for simplicity */
extern GC gc;

/* ---------- Public API ---------- */

/* Init/teardown */
void gc_init(size_t initial_threshold);
void gc_shutdown(void); // runs a final full GC, then frees metadata

/* Allocation (trace may be NULL for leaf objects; finalizer optional) */
void *gc_alloc(size_t size, GCTraceFn trace, GCFinalizerFn fin);

/* Root management: store ADDRESS of your pointer variable */
void gc_root_add(void **ptr_slot);
void gc_root_remove(void **ptr_slot);

/* Manual trigger (call at event-loop safe points) */
void gc_collect(void);

/* Heuristic: call each loop tick; will run GC only if needed */
static inline void gc_collect_if_needed(void) {
    if (gc.bytes_since_gc > gc.gc_threshold) gc_collect();
}

/* Utility: return payload pointer’s header or NULL if not ours */
GCHeader *gc_header_from_ptr(void *p);

/* Optional: stats */
size_t gc_live_bytes(void);

/* ---------- Network-friendly helpers ---------- */

/* GC-managed byte buffer for I/O */
typedef struct {
    // Header is implicit (preceded by GCHeader)
    uint8_t *data;   // points to inline storage right after this struct OR separate area
    size_t   len;    // used length
    size_t   cap;    // capacity
} GCBuf;

/* Create a buffer managed by GC */
GCBuf *gc_buf_new(size_t cap);

/* Ensure capacity (may allocate new buffer and copy) */
void gc_buf_reserve(GCBuf **buf_slot, size_t want_cap);

/* Tracer for GCBuf: (usually leaf -> trace=NULL) */

/* GC-managed connection state */
typedef struct Conn {
    int      fd;         // socket fd
    GCBuf   *in;         // read buffer (GC-managed)
    GCBuf   *out;        // write buffer (GC-managed)
    void    *user;       // app-layer object (GC-managed, trace it)
    // ... parse state, TLS ctx*, router refs, etc. (GC-managed pointers!)
} Conn;

/* Trace function for Conn: must visit every GC pointer field */
void conn_trace(void *obj, void (*visit)(void **slot));

/* Finalizer for Conn: close socket (and any OS resources) */
void conn_finalize(void *obj);

/* Convenience: register/unregister a local root for a Conn* */
#define GC_ROOT(var)    gc_root_add((void**)&(var))
#define GC_UNROOT(var)  gc_root_remove((void**)&(var))

/* ---------- Integration points (event loop pseudocode) ---------- */
/*
for (;;) {
    // SAFE POINT before polling
    gc_collect_if_needed();

    int n = epoll_wait(epfd, evs, MAX, timeout);
    // ... handle events ...

    // On new connection:
    Conn *c = (Conn*)gc_alloc(sizeof(Conn), conn_trace, conn_finalize);
    *c = (Conn){ .fd = new_fd, .in = gc_buf_new(8192), .out = gc_buf_new(8192) };
    // Keep a GC root to the connection while it’s tracked in your connection table:
    // e.g., table holds strong references; table itself is rooted.

    // In handlers, if you stash locals that must survive re-entrancy, root them:
    // Conn *cur = c; GC_ROOT(cur); ... GC_UNROOT(cur);

    // After writing out all pending data, you may drop references;
    // unreachables will be reclaimed at next GC.
}
*/

/* ---------- Implementation skeleton (fill in where TODO) ---------- */

#include <stdlib.h>
#include <string.h>
#include <unistd.h> // close()

/* Global GC instance */
GC gc = {0};

void gc_init(size_t initial_threshold) {
    memset(&gc, 0, sizeof(gc));
    gc.gc_threshold = initial_threshold ? initial_threshold : (1<<20); // 1 MiB default
    // TODO: init roots capacity
}

void gc_shutdown(void) {
    gc_collect(); // final collection (runs finalizers)
    // TODO: free root array, metadata; ensure heap is empty
}

static void worklist_push(GCHeader ***stk, size_t *len, size_t *cap, GCHeader *h) {
    // TODO: grow-if-needed and push
}

static GCHeader *payload_to_header(void *p) {
    if (!p) return NULL;
    GCHeader *h = (GCHeader*)((uint8_t*)p - sizeof(GCHeader));
    // TODO: sanity checks: does h belong to gc.heap?
    return h;
}

GCHeader *gc_header_from_ptr(void *p) { return payload_to_header(p); }

void *gc_alloc(size_t size, GCTraceFn trace, GCFinalizerFn fin) {
    size_t total = sizeof(GCHeader) + size;
    GCHeader *h = (GCHeader*)malloc(total);
    if (!h) abort();
    h->size = size;
    h->marked = 0;
    h->trace = trace;
    h->finalizer = fin;
    h->next = gc.heap;
    gc.heap = h;
    gc.bytes_since_gc += size;
    return (void*)(h + 1);
}

void gc_root_add(void **slot) {
    // TODO: append slot to gc.roots (grow array if needed)
}
void gc_root_remove(void **slot) {
    // TODO: remove slot from gc.roots (compact array or tombstone)
}

/* Visit helper passed into type tracers */
static void visit_ptr(void **slot, GCHeader ***stk, size_t *len, size_t *cap) {
    GCHeader *h = payload_to_header(*slot);
    if (h) worklist_push(stk, len, cap, h);
}

/* Core mark */
static void mark_from_roots(void) {
    // Worklist stack
    GCHeader **stk = NULL; size_t len = 0, cap = 0;

    // Seed from roots
    for (size_t i = 0; i < gc.roots.len; ++i) {
        void **slot = gc.roots.slots[i];
        GCHeader *h = payload_to_header(*slot);
        if (h) worklist_push(&stk, &len, &cap, h);
    }

    // Pop/visit
    while (len) {
        GCHeader *h = stk[--len];
        if (h->marked) continue;
        h->marked = 1;
        if (h->trace) {
            void *obj = (void*)(h + 1);
            /* The trace fn must call visit(&obj->field) for each GC pointer field. */
            h->trace(obj, /* adapter: */ (void (*)(void**)) (^(void **slot){
                visit_ptr(slot, &stk, &len, &cap);
            }));
            /* NOTE: if your compiler doesn’t support ^ blocks, replace with a small
               shim that captures &stk/len/cap via a struct; or make visit a global
               that uses a TLS worklist. This is a template—wire it your way. */
        }
    }

    // TODO: free stk buffer
}

/* Sweep (run finalizers for unreachable before free) */
static void sweep(void) {
    GCHeader **cur = &gc.heap;
    size_t live = 0;

    while (*cur) {
        GCHeader *h = *cur;
        if (!h->marked) {
            // unreachable: run finalizer once
            if (h->finalizer) {
                void *obj = (void*)(h + 1);
                h->finalizer(obj);
                h->finalizer = NULL; // ensure at-most-once
            }
            *cur = h->next;
            free(h);
        } else {
            h->marked = 0; // clear for next cycle
            live += h->size;
            cur = &h->next;
        }
    }
    gc.last_live_bytes = live;
    gc.bytes_since_gc = 0;
    // Optional: adapt threshold (e.g., threshold = max(1.5x live, 1 MiB))
}

void gc_collect(void) {
    // Stop-the-world: ensure all mutator threads are quiesced if multithreaded
    mark_from_roots();
    sweep();
}

/* ---------- GCBuf implementation ---------- */

GCBuf *gc_buf_new(size_t cap) {
    // Store data inline after struct for cache locality
    size_t bytes = sizeof(GCBuf) + cap;
    GCBuf *b = (GCBuf*)gc_alloc(bytes, /*trace*/NULL, /*fin*/NULL);
    b->data = (uint8_t*)(b + 1);
    b->len = 0;
    b->cap = cap;
    return b;
}
void gc_buf_reserve(GCBuf **buf_slot, size_t want_cap) {
    GCBuf *b = *buf_slot;
    if (b->cap >= want_cap) return;
    GCBuf *nb = gc_buf_new(want_cap);
    memcpy(nb->data, b->data, b->len);
    nb->len = b->len;
    *buf_slot = nb; // IMPORTANT: this is a GC pointer field; must be visited in tracer
}

/* ---------- Conn tracing & finalization ---------- */

void conn_trace(void *obj, void (*visit)(void **slot)) {
    Conn *c = (Conn*)obj;
    visit((void**)&c->in);
    visit((void**)&c->out);
    visit((void**)&c->user);
    // visit(...) for any other GC-managed pointer fields you add
}

void conn_finalize(void *obj) {
    Conn *c = (Conn*)obj;
    if (c->fd >= 0) { close(c->fd); c->fd = -1; }
    // Tear down TLS/session resources if you wrapped them in GC objects
}

#endif /* GC_NET_TEMPLATE_H */
