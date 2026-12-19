// plat_load.h: words read with plain loads; an unreadable page ends the read with -1 and no crash, as often as it happens
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../plat/plat_load.h"
static int faults;
static void on_fault(int sig, siginfo_t *si, void *uc) { faults++; if (!plat_load_fault(si->si_addr, 0, uc)) _exit(sig); }
int main(void) {
    struct sigaction sa = {.sa_sigaction = on_fault, .sa_flags = SA_SIGINFO};
    assert(!sigaction(SIGSEGV, &sa, NULL) && !sigaction(SIGBUS, &sa, NULL));
    size_t page = (size_t)getpagesize(); uint8_t *m = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); assert(m != MAP_FAILED);
    uint64_t *last = (uint64_t *)(m + page) - 2, out[4]; for (int i = 0; i < 4; i++) last[i] = 100u + (unsigned)i;
    assert(!plat_load64(out, last, 4) && out[0] == 100 && out[3] == 103 && !faults);
    assert(!plat_load64(out, (uint64_t *)((uint8_t *)last + 4), 1) && out[0] == 101ull << 32 && !faults);   // any alignment
    assert(!mprotect(m + page, page, PROT_NONE));
    for (int k = 1; k <= 3; k++) { out[0] = out[2] = 7; assert(plat_load64(out, last, 4) == -1 && out[0] == 100 && out[1] == 101 && out[2] == 7 && faults == k); }
    assert(plat_load64(out, (uint64_t *)((uint8_t *)last + 12), 1) == -1 && plat_load64(out, NULL, 1) == -1);   // across the page boundary; unmapped
    assert(!plat_load64(out, last, 2) && out[1] == 101);
    puts("t_memload ok"); return 0;
}
