"""Replay overlapping buffer requests with the renderer's submission queue."""
from pathlib import Path
import subprocess
import tempfile
import unittest


VKA = Path(__file__).resolve().parents[2] / "gfx/vk_android"


class JoinQueue(unittest.TestCase):
    def test_adjacent_buffers(self):
        src = (VKA / "vka_mem.c").read_text()
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "vka_place.h"
#define M (1ULL<<20)
#define VLOGQ(...) ((void)0)
#define VRED(...) ((void)0)
static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER, g_pl = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_lzcv = PTHREAD_COND_INITIALIZER;
typedef struct { uintptr_t lo, hi; int refs, fd_alias; uint32_t head; } seg_t;
"""
        code += src[src.index("typedef struct { uintptr_t *lo;"):src.index("static int place_ref(")]
        code += r"""
typedef struct { uint64_t id; int lazy; seglist segs; } pool_ent;
static pool_ent g_pool[2];
static int g_npool, g_nsg, idle, reject, calls, errors;
static seg_t g_sg[3];
static struct { uint64_t max_alloc; } V;
static uint64_t bytes, cap, g_placed_bytes;
static uint64_t join_cap(void) { return cap; }
static int contiguous_segs_due(void) { return 0; }
static uint64_t mono_ns(void) { return 0; }
static void vka_up_flush(void) {}
static int vka_queue_idle(void) { return idle; }
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
static int exported;
static void sg_insert(seg_t *s) {
    int i = 0;
    while (i < g_nsg && g_sg[i].lo < s->lo) i++;
    memmove(g_sg+i+1, g_sg+i, (g_nsg-i) * sizeof *g_sg);
    g_sg[i] = *s; g_nsg++;
}
"""
        finish = src[src.index("static void join_finish(", src.index("// The table and the pools' lists after a join")):src.index("// Joining parts on a driver without")]
        code += "\n".join(line for line in finish.splitlines() if "if (V.bda)" not in line)
        code += r"""
static int combine(int a, int b, int alias) {
    for (int i = a; i <= b; i++) assert(g_sg[i].fd_alias == alias);
    assert(idle && a < b && b < g_nsg);
    if (reject && b-a == 2) { errors++; return 0; }
    bytes += g_sg[b].hi - g_sg[a].lo;
    calls++;
    exported += alias;
    int count = b-a+1;
    seg_t s = g_sg[a], *old = malloc(count * sizeof *old);
    memcpy(old, g_sg+a, count * sizeof *old);
    s.hi = g_sg[b].hi;
    memmove(g_sg+a, g_sg+b+1, (g_nsg-b-1) * sizeof *g_sg);
    g_nsg -= count;
    join_finish(&s, old, count);
    return 1;
}
#define join(a,b) combine(a,b,0)
#define join_alias(a,b) combine(a,b,1)
"""
        code += src[src.index("enum { NJOIN"):src.index("static uint64_t join_cap(")]
        code += src[src.index("static int join_queue("):src.index("typedef struct { uint64_t gen; uintptr_t a, e;")]
        code += src[src.index("static uint64_t g_join_idle_ns;"):src.index("// The live memory pools (")]
        code += r"""
static void setup(uint64_t mid, uint64_t end) {
    assert(!g_njoin && !atomic_load(&g_join_n));
    g_npool = 1;
    static uintptr_t starts[4];
    starts[0] = 0; starts[1] = 16*M; starts[2] = mid;
    g_pool[0] = (pool_ent){1,1,{starts,3,4}};
    exported = 0;
    g_nsg = 3;
    g_sg[0] = (seg_t){0,16*M,1};
    g_sg[1] = (seg_t){16*M,mid,1};
    g_sg[2] = (seg_t){mid,end,1};
    cap = 256*M; V.max_alloc = 0;
    calls = errors = reject = bytes = 0;
    idle = 1;
}
static void run(void) {
    assert(join_queue(1, 1, 20*M, "first"));
    assert(join_queue(1, 20*M, 50*M, "second"));
    vka_mem_join_due();
}
int main(void) {
    // Joining the first two must keep exactly one reference to the shared tail.
    setup(32*M,64*M);
    uintptr_t tail[2] = {32*M};
    g_pool[g_npool++] = (pool_ent){2,1,{tail,1,2}}; g_sg[2].refs = 2;
    assert(join_queue(1, 1, 20*M, "prefix"));
    vka_mem_join_due();
    assert(g_pool[0].segs.n == 2 && sl_has(&g_pool[0].segs,0) && sl_has(&g_pool[0].segs,32*M));
    assert(g_sg[1].refs == 2 && g_pool[1].segs.n == 1 && tail[0] == 32*M);
    assert(join_queue(1, 20*M, 50*M, "shared"));
    vka_mem_join_due();
    assert(g_sg[0].refs == 2 && g_pool[0].segs.n == 1 && g_pool[1].segs.n == 1 && tail[0] == 0);
    // An in-progress placement may have grown its list before it had to release the lock.
    setup(32*M,64*M);
    seglist placing = {0}, retiring = {0};
    sl_work a, b;
    sl_begin(&a, &placing); sl_begin(&b, &retiring);
    sl_add(&placing, 16*M); sl_add(&placing, 32*M); sl_add(&placing, 90*M);
    sl_add(&retiring, 16*M);
    g_sg[1].refs = 3; g_sg[2].refs = 2;
    assert(join_queue(1, 1, 20*M, "shared"));
    vka_mem_join_due();
    assert(g_sg[0].refs == 3 && placing.n == 3 && sl_has(&placing, 0) && !sl_has(&placing, 16*M));
    assert(retiring.n == 1 && retiring.lo[0] == 0);
    sl_end(&a); assert(g_sl_work == &b && !b.next);
    sl_end(&b); assert(!g_sl_work);
    free(placing.lo); free(retiring.lo);
    for (int alias = 0; alias <= 1; alias++) {
        setup(32*M, 0x47c6000);
        for (int i = 0; i < 3; i++) g_sg[i].fd_alias = alias;
        assert(join_queue(1, 0x300, 0x136d300, "first"));
        assert(join_queue(1, 0x136d300, 0x47c5a00, "second"));
        idle = 0; vka_mem_join_due(); assert(!calls && g_njoin == 2);
        idle = 1; vka_mem_join_due();
        assert(calls == 1 && bytes == 0x47c6000 && g_nsg == 1);
        assert(exported == alias);
        setup(48*M, 0xd5b6000);
        for (int i = 0; i < 3; i++) g_sg[i].fd_alias = alias;
        assert(join_queue(1, 0x2900, 0x2ec4900, "first"));
        assert(join_queue(1, 0x2ec4900, 0xd5b5380, "second"));
        vka_mem_join_due();
        assert(calls == 1 && bytes == 0xd5b6000 && g_nsg == 1);
        assert(exported == alias);
    }
    setup(32*M,64*M); cap = 40*M; run();
    assert(calls == 1 && g_sg[0].hi == 32*M);
    setup(32*M,64*M); V.max_alloc = 40*M; run();
    assert(calls == 1 && g_sg[0].hi == 32*M);
    setup(32*M,64*M); reject = 1; run();
    assert(errors == 1 && calls == 2 && bytes == 96*M && g_nsg == 1);
    setup(32*M,64*M); g_sg[2].refs = 2; run();
    assert(calls == 2 && g_nsg == 1);
    setup(32*M,64*M); g_sg[2].fd_alias = 1; run();
    assert(calls == 1 && g_nsg == 2);
    setup(32*M,64*M); g_sg[2].lo++; run();
    assert(calls == 1 && g_nsg == 2);
    setup(32*M,64*M);
    assert(join_queue(1, 1, 20*M, "first"));
    assert(join_queue(2, 20*M, 50*M, "gone"));
    vka_mem_join_due();
    assert(calls == 1 && bytes == 32*M && !g_njoin);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / "joins"
            subprocess.run(["cc", "-std=gnu11", "-I", str(VKA), "-pthread",
                            "-fsanitize=address,undefined", "-x", "c", "-", "-o", str(exe)],
                           input=code, text=True, check=True)
            subprocess.run([str(exe)], check=True)

    def test_exported_join_tail(self):
        src = (VKA / "vka_mem.c").read_text()

        def section(start, end):
            a = src.index(start)
            return src[a:src.index(end, a)]

        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include "vka_place.h"
#include "vka_lowram.h"
static int saver;
#define VKA_ENV(key, def) (strcmp(key, "DM_VK_RAM_SAVER") == 0 ? saver : (def))
#define M (1ULL<<20)
#define VLOGQ(...) ((void)0)
#define VRED(...) ((void)0)
#define VK_SUCCESS 0
typedef int VkResult;
typedef uint64_t VkDeviceMemory, VkBuffer, VkDeviceAddress, VkDeviceSize;
typedef struct { VkBuffer buf; VkDeviceMemory mem; void *mapped; int fd; } vka_fd_memory;
static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER, g_pendmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
static uint64_t g_placed_bytes, cap = 256*M;
static _Atomic uint64_t g_sg_gen = 1;
static struct { uint64_t max_alloc; int fd_alias; } V = {0,1};
static size_t pg_align(void) { return getpagesize(); }
static int busy, reject_prot, retired, allocs;
static int pend_overlaps(uintptr_t a, uintptr_t b) { return busy; }
static uint64_t join_cap(void) { return cap; }
"""
        code += section("typedef struct { uintptr_t lo, hi; VkDeviceMemory", "static seg_t *g_sg;")
        code += "static seg_t *g_sg; static int g_nsg, g_sgcap;\n"
        code += section("static int sg_find(", "static void sg_insert(")
        code += section("static void sg_insert(", "\n}") + "\n}\n"
        code += section("typedef struct { uintptr_t *lo;", "static int place_ref(")
        code += section("typedef struct { uintptr_t mem; uint64_t size; seglist", "pool_ent;") + "pool_ent;\n"
        code += "static pool_ent g_pool[1]; static int g_npool=1;\n"
        code += section("enum { NJOIN", "static uint64_t join_cap(")
        code += section("static int join_queue(", "typedef struct { uint64_t gen; uintptr_t a, e;")
        code += section("static uint32_t join_head(", "void mtl_pool_need(")
        code += section("static int alias_tail_ok(", "static int place(")
        code += section("typedef struct { uintptr_t lo, hi; VkBuffer buf;", "typedef struct { uint64_t gen; seg_view")
        code += r"""
static const seg_view *lookup(uintptr_t a, seg_view *tmp) {
    int i = sg_find(a);
    if (i < 0 || a >= g_sg[i].hi) return NULL;
    const seg_t *s = &g_sg[i];
    *tmp = (seg_view){s->lo, s->hi, s->buf, s->bda, s->head}; return tmp;
}
// Cherry: vka_addr's sparse-pool and window fallbacks find nothing here
static uint64_t nvn_sparse_resolve(uint64_t a, uint64_t n) { (void)a; (void)n; return 0; }
static uint64_t vka_vwin_run(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o) { (void)a; (void)n; (void)b; (void)o; return 0; }
"""
        code += section("int vka_addr(uint64_t", "// Diagnostics (DM_VK_NANSCAN)")
        code += section("uint64_t vka_addr_run(", "\n}") + "\n}\n"
        code += r"""
#define prot_warm(...) ((void)0)
#define nvn_dirty_hold(...) ((void)0)
#define nvn_dirty_unhold() ((void)0)
#define swap_begin(...) ((void)0)
#define swap_end_ok(...) ((void)0)
#define swap_end() ((void)0)
#define prefault(...) ((void)0)
#define prefault_line() ((void)0)
#define sw_mprotect mprotect_host
#define die(...) abort()
#define syscall(op, addr, ...) mmap((void *)(addr), __VA_ARGS__)
#define vka_fd_create(...) (++allocs, -1)
#define vka_fd_destroy(...) abort()
#define MAXRUN 4
typedef struct { uintptr_t lo, hi; int prot; } prun;
static int prot_runs(uintptr_t lo, uintptr_t hi, prun *pr, int n) {
    pr[0] = (prun){lo,hi,PROT_READ|PROT_WRITE}; return 1;
}
static int mprotect_host(uintptr_t a, size_t n, int p) { return mprotect((void *)a,n,p); }
static int prot_known(prun *r, int *n, uintptr_t a, uintptr_t b) { return !reject_prot; }
static void seg_free(const seg_t *s, int waited, uint64_t fence) {
    assert(waited && s->buf != 3); retired++;
}
"""
        code += section("static void prot_apply(", "// Place and unplace")
        finish = section("// The table and the pools' lists after a join", "// Joining parts on a driver without")
        code += "\n".join(line for line in finish.splitlines() if "if (V.bda)" not in line) + "\n"
        code += r"""
static size_t copied;
static void *count_copy(void *dst, const void *src, size_t n) {
    if (n >= M) copied += n;
    return memcpy(dst,src,n);
}
#define memcpy count_copy
"""
        code += section("static int join_alias(", "// Contiguous segments")
        code += r"""
static void run(size_t mid, size_t n, size_t first, size_t split, size_t end) {
    const size_t page = getpagesize();
    n = (n+page-1)&~(page-1);
    char path[] = "join-XXXXXX";
    int fd = mkstemp(path); assert(fd >= 0); unlink(path);
    assert(ftruncate(fd,n)==0);
    uint8_t *map = mmap(NULL,n,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    uint8_t *guest = mmap(NULL,n,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    assert(map != MAP_FAILED && guest != MAP_FAILED);
    uintptr_t base = (uintptr_t)guest;
    pool_ent *p = &g_pool[0]; *p = (pool_ent){.mem=base,.size=n,.part=1,.id=1,.pbytes=mid};
    g_nsg = g_njoin = retired = allocs = 0;
    for (int i=0; i<2; i++) {
        seg_t s = {.lo=base+(i?16*M:0),.hi=base+(i?mid:16*M),.buf=i+1,.refs=1,.fd_alias=1};
        sg_insert(&s); sl_add(&p->segs,s.lo);
    }
    assert(join_queue(1,base+first,base+split,"prefix"));
#define PLAN() join_head(p,&p->segs,base+split,base+end,base+n)
    saver=0; assert(!PLAN());
    saver=1; assert(!PLAN());
    saver=2; assert(PLAN()==mid);
    busy=1; assert(!PLAN()); busy=0;
    g_sg[0].refs++; assert(!PLAN()); g_sg[0].refs--;
    g_sg[1].fd_alias=0; assert(!PLAN()); g_sg[1].fd_alias=1;
    V.fd_alias=0; assert(!PLAN()); V.fd_alias=1;
    cap=n-1; assert(!PLAN()); cap=256*M;
    V.max_alloc=n-1; assert(!PLAN()); V.max_alloc=0;
    g_join[0].id=2; assert(!PLAN()); g_join[0].id=1;
    assert(!join_head(p,&p->segs,base+split,base+end,base+n-page));
    assert(!join_head(p,&p->segs,base+split,base+mid,base+n));
    vka_fd_memory ex = {.fd=fd,.mapped=map};
    assert(alias_tail_ok(&ex,mid,n-mid));
    assert(mmap(guest+mid,n-mid,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,fd,mid)==guest+mid);
    for (size_t k=0;k<n;k+=page) guest[k]=(uint8_t)(k/page*17+9);
    seg_t tail = {.lo=base+mid,.hi=base+n,.refs=1,.fd_alias=1,.buf=3,.mem=4,
                  .head=mid,.join_fd=fd,.join_map=map,.bda=0x100000000ULL+mid};
    sg_insert(&tail); assert(!PLAN()); sl_add(&p->segs,tail.lo);
    g_placed_bytes=n+mid;
    VkBuffer b; VkDeviceSize o; VkDeviceAddress d;
    assert(vka_addr(base+mid+9,1,&b,&o,&d) && b==3 && o==mid+9 && d==0x100000000ULL+mid+9);
    assert(vka_addr_run(base+mid+9,n,&b,&o)==n-mid-9 && b==3 && o==mid+9);
    assert(!vka_addr(base+split,end-split,&b,&o,&d));
    reject_prot=1; assert(!join_alias(0,2));
    assert(!allocs && !retired && g_nsg==3 && fcntl(fd,F_GETFD)!=-1);
    reject_prot=0;
    guest[mid-1]=33; map[mid+1]=99; guest[n-1]=73;
    copied=0; assert(join_alias(0,2)); assert(copied==mid);
    assert(!allocs && retired==2 && g_nsg==1 && g_placed_bytes==n && p->segs.n==1);
    assert(fcntl(fd,F_GETFD)==-1 && errno==EBADF);
    assert(vka_addr(base+split,end-split,&b,&o,NULL) && b==3 && o==split);
    assert(guest[mid-1]==33 && guest[mid+1]==99 && guest[n-1]==73);
    for (size_t k=0;k<n;k+=page) assert(guest[k]==(uint8_t)(k/page*17+9));
    assert(!memcmp(map,guest,n));
    free(p->segs.lo); munmap(map,n); munmap(guest,n);
}
int main(void) {
    run(32*M,0x47c6000,0x300,0x136d300,0x47c5a00);
    run(48*M,0xd5b6000,0x2900,0x2ec4900,0xd5b5380);
    run(32*M,0x62c6000,0x680,0x1f90680,0x62c5500);
    free(g_sg);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / "alias"
            subprocess.run(["cc", "-std=gnu11", "-I", str(VKA), "-pthread",
                            "-fsanitize=address,undefined", "-x", "c", "-", "-o", str(exe)],
                           input=code, text=True, check=True)
            subprocess.run([str(exe)], cwd=folder, check=True)
