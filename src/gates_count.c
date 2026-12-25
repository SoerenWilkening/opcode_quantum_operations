/* Counting gate backend: no state and no circuit, only the gate counts, the depth and the number
 * of qubits. At exit it writes them to the file named by the environment variable CQ_COUNT,
 * else stdout, one "name value" line each (tests/count_expected.txt). t_ops is ccx + and, the
 * T-consuming operations (and_adj takes no T state).
 *
 * A run that is stopped: on SIGTERM or SIGINT (where the program left them at their default) the counts so
 * far are written the same way with a first line "partial 1", and the signal then ends the process as it
 * would have. CQ_COUNT_EVERY=<seconds>: the same partial report every that many seconds (SIGALRM, alarm()),
 * each replacing the last; the report at exit replaces it and has no such line.
 *
 * Depth: one number per qubit, the layer of its last gate. A gate lands on 1 + the largest of
 * its qubits' numbers, and that becomes the number of each of them; the depth is the largest.
 *
 * Bulk (cq_gates.h): the leaf operations of a quantum-address access are counted in closed form, not gate by
 * gate (src/qram.c): the same counts and qubits, a depth that is an upper bound of the gate-by-gate one.
 * CQ_COUNT_GATE_BY_GATE set in the environment: every gate is emitted and the depth is the exact one.
 *
 * shortcut: m returns 0 (there is no state), so a program that branches on a measurement counts
 * the 0 branch only; the replay backend (cq_replay.h) counts the same and follows the branches.
 * shortcut: a program that aborts (SIGABRT) or is killed by another signal reports none. */
#define _POSIX_C_SOURCE 200809L   /* sigaction, alarm: -std=c11 hides them on glibc */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "cq_gates.h"

enum { X, CNOT, CCX, RY, RY_CTL, RZ, M, AND, AND_ADJ, KINDS };
static const char *const names[KINDS] = { "x", "cnot", "ccx", "ry", "ry_ctl", "rz", "m", "and", "and_adj" };

static uint64_t *when;   /* per qubit: layer of its last gate, 0 if none */
static size_t    cap;
static uint64_t  kinds[KINDS], depth, qubits;
static const char *path; /* CQ_COUNT, read once: the report runs in a signal handler */
static unsigned  every;
static volatile sig_atomic_t done;

static char *put(char *p, const char *name, uint64_t v) {   /* "name v\n"; no stdio: async-signal-safe */
    char d[20];
    int n = 0;
    while (*name) *p++ = *name++;
    *p++ = ' ';
    do d[n++] = (char)('0' + v % 10); while (v /= 10);
    while (n) *p++ = d[--n];
    *p++ = '\n';
    return p;
}

static void report(int partial) {
    char buf[512], *p = buf;
    int fd = path ? open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666) : 1;
    uint64_t total = 0;
    static const char err[] = "cq_count: cannot open the file named by CQ_COUNT\n";
    if (fd < 0) { (void)!write(2, err, sizeof err - 1); return; }
    for (int k = 0; k < KINDS; k++) total += kinds[k];
    if (partial) p = put(p, "partial", 1);
    p = put(p, "gates", total);
    for (int k = 0; k < KINDS; k++) p = put(p, names[k], kinds[k]);
    p = put(p, "t_ops", kinds[CCX] + kinds[AND]);   /* T-consuming: ccx and and, not and_adj */
    p = put(p, "depth", depth);
    p = put(p, "qubits", qubits);
    (void)!write(fd, buf, (size_t)(p - buf));
    if (path) close(fd);
}

static void at_exit(void) { done = 1; if (!path) fflush(stdout); report(0); }

static void on_signal(int sig) {
    int e = errno;
    if (!done) report(1);
    if (sig == SIGALRM) { alarm(every); errno = e; return; }
    signal(sig, SIG_DFL);   /* delivered again when this handler returns: the process ends by the signal */
    raise(sig);
}

static void init(void) {
    const char *s = getenv("CQ_COUNT_EVERY");
    struct sigaction sa, old;
    path = getenv("CQ_COUNT");
    atexit(at_exit);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    for (int k = 0; k < 2; k++) {
        int sig = k ? SIGINT : SIGTERM;
        if (!sigaction(sig, NULL, &old) && old.sa_handler == SIG_DFL) sigaction(sig, &sa, NULL);
    }
    if (s && (every = (unsigned)strtoul(s, NULL, 10))) { sigaction(SIGALRM, &sa, NULL); alarm(every); }
}

static uint64_t *at(uint32_t q) {
    if ((size_t)q >= cap) {
        size_t n = cap ? cap : 64;
        if (!cap) init();
        while (n <= q) n *= 2;
        if (!(when = realloc(when, n * sizeof *when))) { fprintf(stderr, "cq_count: out of memory\n"); abort(); }
        memset(when + cap, 0, (n - cap) * sizeof *when);
        cap = n;
    }
    return &when[q];
}

void cq_gates_soon(uint32_t q) { if ((size_t)q < cap) __builtin_prefetch(&when[q], 1); }

static void gate(int k, const uint32_t *qs, int n) {
    uint64_t layer = 0;
    for (int i = 0; i < n; i++) {
        uint64_t w = *at(qs[i]);
        if (!w) qubits++;
        if (w > layer) layer = w;
    }
    layer++;
    for (int i = 0; i < n; i++) when[qs[i]] = layer;
    if (layer > depth) depth = layer;
    kinds[k]++;
}

int cq_gates_bulk(void) { static int on = -1; return on < 0 ? on = !getenv("CQ_COUNT_GATE_BY_GATE") : on; }
void cq_gates_add(uint64_t x, uint64_t cnot, uint64_t ccx) { kinds[X] += x; kinds[CNOT] += cnot; kinds[CCX] += ccx; }
uint64_t cq_gates_layers(const uint32_t *q, size_t n, uint64_t set) {
    uint64_t L = 0;
    for (size_t k = 0; k < n; k++) {
        if (k + 16 < n) cq_gates_soon(q[k + 16]);
        uint64_t *w = at(q[k]);
        if (*w > L) L = *w;
        if (set) { qubits += !*w; *w = set; }
    }
    if (n && set > depth) depth = set;
    return L;
}

void __quantum__qis__x__body(uint32_t q) { gate(X, &q, 1); }
void __quantum__qis__cnot__body(uint32_t c, uint32_t t) { gate(CNOT, (uint32_t[]){ c, t }, 2); }
void __quantum__qis__ccx__body(uint32_t a, uint32_t b, uint32_t t) { gate(CCX, (uint32_t[]){ a, b, t }, 3); }
void __quantum__qis__and__body(uint32_t a, uint32_t b, uint32_t t) { gate(AND, (uint32_t[]){ a, b, t }, 3); }
void __quantum__qis__and__adj(uint32_t a, uint32_t b, uint32_t t) { gate(AND_ADJ, (uint32_t[]){ a, b, t }, 3); }
void __quantum__qis__ry__body(double th, uint32_t q) { (void)th; gate(RY, &q, 1); }
void __quantum__qis__ry__ctl(double th, uint32_t c, uint32_t t) { (void)th; gate(RY_CTL, (uint32_t[]){ c, t }, 2); }
void __quantum__qis__rz__body(double th, uint32_t q) { (void)th; gate(RZ, &q, 1); }
int __quantum__qis__m__body(uint32_t q) { gate(M, &q, 1); return 0; }
