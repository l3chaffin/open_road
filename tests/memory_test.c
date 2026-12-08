// Memory test: playing the sample world and clearing it again frees everything it allocated, and
// GPU-only meshes read back what was uploaded (packed normals).
//
// The Makefile links this test with -Wl,--wrap=malloc,calloc,realloc,free: every allocation of the
// engine, raylib, Lua and the test goes through the wrappers below, which remember the cycle it was
// made in. (Box3D allocates on its own and counts its bytes: b3GetByteCount.) Memory the graphics
// driver takes for GPU buffers is not counted: it is the driver's, and differs between drivers.
#include "test.h"
#include "internal.h"

void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t size);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);
int b3GetByteCount(void);

// Live allocations: an open-addressing table of pointer -> cycle (DEAD: a removed entry)
#define TABLE_SIZE (1u << 21)
#define DEAD ((void *)1)
typedef struct { void *p; size_t size; int cycle; } Alloc;
static Alloc *table;
static int cycle = -1;                  // allocations before the first cycle: -1
static volatile long lock;              // the audio thread may allocate too

static unsigned Slot(void *p)
{
    unsigned long long x = (unsigned long long)(uintptr_t)p;
    x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33;
    return (unsigned)x & (TABLE_SIZE - 1);
}
static void Lock(void) { while (__sync_lock_test_and_set(&lock, 1)) { } }
static void Unlock(void) { __sync_lock_release(&lock); }
static void Track(void *p, size_t size)
{
    if (!p || !table) return;
    unsigned i = Slot(p);
    for (unsigned n = 0; n < TABLE_SIZE && table[i].p && table[i].p != DEAD; n++) i = (i + 1) & (TABLE_SIZE - 1);
    table[i] = (Alloc){ p, size, cycle };
}
static void Untrack(void *p)
{
    if (!p || !table) return;
    unsigned i = Slot(p);
    for (unsigned n = 0; n < TABLE_SIZE && table[i].p; n++, i = (i + 1) & (TABLE_SIZE - 1))
        if (table[i].p == p) { table[i].p = DEAD; return; }
}
void *__wrap_malloc(size_t n) { void *p = __real_malloc(n); Lock(); Track(p, n); Unlock(); return p; }
void *__wrap_calloc(size_t n, size_t size) { void *p = __real_calloc(n, size); Lock(); Track(p, n*size); Unlock(); return p; }
void *__wrap_realloc(void *old, size_t n)
{
    void *p = __real_realloc(old, n);
    Lock();
    if (p || n == 0) Untrack(old);      // a failed realloc keeps the old block
    Track(p, n);
    Unlock();
    return p;
}
void __wrap_free(void *p) { Lock(); Untrack(p); Unlock(); __real_free(p); }

// Allocations made in cycles first..last that are still alive
static int Alive(int first, int last, size_t *bytes)
{
    int n = 0;
    *bytes = 0;
    Lock();
    for (unsigned i = 0; i < TABLE_SIZE; i++)
        if (table[i].p && table[i].p != DEAD && table[i].cycle >= first && table[i].cycle <= last) { n++; *bytes += table[i].size; }
    Unlock();
    return n;
}

// One cycle: the sample world, a few played and drawn frames, then an empty scene again
static void Cycle(void)
{
    static PlaySession s;
    Play_DefaultScene();
    Play_Begin(&s);
    s.timePaused = true;
    for (int f = 0; f < 5; f++)
    {
        Play_Update(&s, 1.0f/60, false);
        BeginDrawing();
        ClearBackground(BLACK);
        Play_Render(&s, (Rectangle){ 0, 0, 320, 240 });
        EndDrawing();
    }
    Play_End(&s);
    Scene_Clear();
}

int main(void)
{
    table = (Alloc *)__real_calloc(TABLE_SIZE, sizeof(Alloc));
    if (!table) { printf("memory_test: no memory for the allocation table\n"); return 1; }
    Test_Open("memory_test");
    Play_Init();

    // A GPU-only mesh keeps its positions exactly and its normals to within the 10-bit packing
    MeshBuilder b; MB_Init(&b);
    MB_Append(&b, prim.cube, MatrixRotateXYZ((Vector3){ 0.3f, 0.7f, 0.2f }), WHITE);
    MeshBuilder ref; MB_Init(&ref);
    MB_AppendBuilder(&ref, &b, MatrixIdentity());
    Mesh m = MB_BuildGpuOnly(&b);
    CHECK(!m.vertices && !m.normals && !m.texcoords && !m.colors, "no CPU copy kept");
    MeshBuilder back;
    CHECK(MB_ReadBack(m, &back) && back.count == ref.count, "read back %d of %d vertices", back.count, ref.count);
    float posErr = 0, nrmErr = 0;
    for (int i = 0; i < back.count*3 && back.count == ref.count; i++)
    {
        posErr = fmaxf(posErr, fabsf(back.pos[i] - ref.pos[i]));
        nrmErr = fmaxf(nrmErr, fabsf(back.nrm[i] - ref.nrm[i]));
    }
    CHECK(posErr == 0 && nrmErr < 0.003f, "positions off by %g, normals by %g", posErr, nrmErr);
    MB_Free(&back); MB_Free(&ref);
    UnloadMesh(m);

    // The first cycles fill caches (models, prefabs, script files, the build state) that stay. The
    // cycles after them must free all they allocate; the last one is not counted (still settling).
    const int cycles = 5, firstCounted = 2, lastCounted = 3;
    size_t buildStart = 0;
    for (int k = 0; k < cycles; k++)
    {
        cycle = k;
        Cycle();
        CHECK(b3GetByteCount() == 0, "cycle %d: Box3D still holds %d bytes after the session", k + 1, b3GetByteCount());
        if (k == firstCounted - 1) buildStart = Script_BuildStateBytes();
    }
    cycle = cycles;
    // The build state's GC reuses and frees its own internals (call frames) at times of its own,
    // so its allocations are checked by its size instead, then it is closed before counting.
    size_t buildEnd = Script_BuildStateBytes();
    printf("  build state: %zu bytes after cycle %d, %zu after cycle %d\n", buildStart, firstCounted, buildEnd, cycles);
    CHECK(buildEnd <= buildStart + 1024, "the build state grew from %zu to %zu bytes", buildStart, buildEnd);
    Script_FreeBuildState();
    size_t bytes;
    int n = Alive(firstCounted, lastCounted, &bytes);
    printf("  allocations of cycles %d-%d still alive: %d (%zu bytes)\n", firstCounted + 1, lastCounted + 1, n, bytes);
    CHECK(n == 0, "cycles %d-%d leaked %d allocations (%zu bytes)", firstCounted + 1, lastCounted + 1, n, bytes);
    return Test_Close("memory_test");
}
