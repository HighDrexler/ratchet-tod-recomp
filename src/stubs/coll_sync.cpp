/*
 * coll_sync.cpp (sync59) -- collisione SINCRONA nativa nel thread PPU (SPU_COLL_SYNC = 0 / 1 / 2).
 *
 * func_004A34E0 = sottomissione dello SLOT sincrono (record da 160 B a [TOC+0x6CA4] = 10612D80) alle due raw SPU di collisione
 * (img 110 broad + img 111 narrow). Il chiamante (4A3E20 stadio 1, 4A3038 stadio 2, per 63DEF0) poi ATTENDE il completamento
 * (word16 rec+0xC bit 0x100, word16 rec+0x18 bit 0x8000). Questo file sostituisce func_004A34E0 (la definizione lifted e' stata
 * rinominata func_004A34E0_lifted da tools\coll_sync_ppu_patch.cmake) e, per i tipi 0..2, esegue il ticket in modo nativo nel
 * thread chiamante (spu_coll_sync.c: motore di coll53) invece di svegliare le raw SPU.
 *
 * Il "kick" del lifted e' una OR su una parola puntata da [(TOC[0x6C80] + 0x100000) + 0x10] (la linea di claim 10612E80): prima
 * |= 0x180, poi, dopo aver atteso (word & 0x40) == 0 e (*[*TOC[0x6CFC]] & 8) == 0, |= 2. Il lifted gira con quel puntatore DEVIATO
 * su una parola privata (nessuna raw SPU vede nulla), poi il puntatore e' ripristinato subito.
 *   modo 1: ticket nativo; log applicato; se rifiutato/errore -> kick vero (le raw SPU lavorano come sempre).
 *   modo 2: ticket nativo su copia, poi kick vero, attesa della chiusura delle raw SPU e confronto byte per byte del log con la memoria.
 * Il nativo non gira mai in parallelo con le raw SPU sullo stesso record (il kick e' sempre DOPO il nativo).
 */
#include "ppu_recomp.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <atomic>
#include <chrono>
#include <thread>
#ifdef _WIN32
#include <intrin.h>
#endif

extern "C" {
int  spu_coll_sync_mode(void);
int  spu_coll_sync_prepare(void);
int  spu_coll_sync_run(uint32_t rec);
void spu_coll_sync_apply(void);
int  spu_coll_sync_compare(const uint8_t* rec_snap);
unsigned spu_coll_sync_waitms(void);
void spu_coll_sync_note(int what);
void spu_coll_sync_dbg(char* out, unsigned n);
void spu_coll_sync_dump_post(void);
int64_t sys_memory_allocate(ppu_context* ctx);
}
void func_004A34E0_lifted(ppu_context* ctx);

namespace {

uint32_t g_dummy;            /* parola guest privata (64 KB allocati una volta) */
std::atomic<int> g_busy{0};

uint32_t dummy_word(ppu_context* ctx)
{
    if (g_dummy) return g_dummy;
    ppu_context fake;
    memset(&fake, 0, sizeof fake);
    const uint32_t out = (uint32_t)ctx->gpr[1] - 0x800u;       /* parola di scarto sotto lo sp del chiamante */
    vm_write32(out, 0);
    fake.gpr[3] = 0x10000; fake.gpr[4] = 0x200; fake.gpr[5] = out;
    sys_memory_allocate(&fake);
    g_dummy = vm_read32(out);
    fprintf(stderr, "[coll-sync] parola privata del kick a guest 0x%08X\n", g_dummy);
    return g_dummy;
}

/* OR atomica (lwarx/stwcx. come il lifted) */
void rmw_or(ppu_context* ctx, uint32_t ea, uint32_t bits)
{
    for (;;) {
        const uint32_t v = vm_read32(ea);
        ctx->reserve_addr = ea; ctx->reserve_value = v;
        const int ok = (ctx->reserve_addr == ea) && ppu_stwcx32(ea, (uint32_t)ctx->reserve_value, v | bits);
        ctx->reserve_addr = 0;
        if (ok) return;
    }
}

/* il kick del lifted: |= 0x180 ; attesa ; |= 2 */
void real_kick(ppu_context* ctx, uint32_t greal, uint32_t toc)
{
    const uint32_t fp = vm_read32(vm_read32(toc + 0x6CFC));
    rmw_or(ctx, greal, 0x180);
    const auto k0 = std::chrono::steady_clock::now(); int said = 0;
    while ((vm_read32(greal) & 0x40u) != 0 || (vm_read32(fp) & 0x8u) != 0) {
#ifdef _WIN32
        _mm_pause();
#endif
        if (!said && std::chrono::steady_clock::now() - k0 > std::chrono::seconds(1)) {
            said = 1; fprintf(stderr, "[coll-sync] real kick stuck 1 s: flags@%08X=%08X fp@%08X=%08X\n", greal, vm_read32(greal), fp, vm_read32(fp)); fflush(stderr); }
    }
    rmw_or(ctx, greal, 2);
}

/* RACiT ToD 12/11 diagnosis: a watchdog thread prints the shared state when the main thread stays in the ORIGINAL submit
 * (func_004A34E0_lifted) for over a second: the double-mode freezes stop there with both raw SPUs idle. */
std::atomic<long long> g_in_orig{0};   /* steady ms when the main thread entered the original submit, 0 = not in it */
std::atomic<uint32_t> g_wd_greal{0}, g_wd_rec{0};
std::atomic<int> g_wd_phase{0};            /* where the hook is: 1 diverted submit 2 prepare 3 native 4 real kick 5 wait 6 compare */
std::atomic<long long> g_wd_hook_t{0};      /* steady ms at hook entry (accepted tickets) */
void wd_start()
{
    static std::atomic<int> started{0};
    int z = 0; if (!started.compare_exchange_strong(z, 1)) return;
    std::thread([] {
        long long said_for = 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            long long t = g_in_orig.load();
            if (!t) t = g_wd_hook_t.load();
            if (!t || t == said_for) continue;
            const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            if (now - t < 1000) continue;
            said_for = t;
            const uint32_t g = g_wd_greal.load(), rec = g_wd_rec.load();
            { char d[512]; d[0] = 0; spu_coll_sync_dbg(d, sizeof d);
              fprintf(stderr, "[coll-sync] WATCHDOG phase %d (in original submit: %d) for %lld ms; native ctx: %s\n", g_wd_phase.load(), g_in_orig.load() != 0, now - t, d); }
            fprintf(stderr, "[coll-sync]   flags@%08X=%08X line:", g, g ? vm_read32(g) : 0);
            if (g) for (int i = 0; i < 32; i++) fprintf(stderr, "%s%08X", (i & 3) ? "" : " ", vm_read32((g & ~127u) + 4u * i));
            fprintf(stderr, "\n[coll-sync]   rec@%08X:", rec);
            if (rec) for (int i = 0; i < 40; i++) fprintf(stderr, "%s%08X", (i & 3) ? "" : " ", vm_read32(rec + 4u * i));
            fprintf(stderr, "\n"); fflush(stderr);
        }
    }).detach();
}
struct InOrig { InOrig() { g_in_orig.store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); } ~InOrig() { g_in_orig.store(0); } };

}  // namespace

void func_004A34E0(ppu_context* ctx)
{
    static const int mode = spu_coll_sync_mode();
    if (mode == 0) { func_004A34E0_lifted(ctx); return; }
    spu_coll_sync_note(0);
    wd_start();
    { const uint32_t t = (uint32_t)ctx->gpr[2]; g_wd_greal.store(vm_read32(vm_read32(t + 0x6C80) + 0x100010u)); g_wd_rec.store(vm_read32(t + 0x6CA4)); }
    /* RACiT ToD 12/11: on the lifted engine a type-2 ticket read a garbage count in the double-mode check (main thread looped for minutes
     * in img 110 func_6468): types 0..1 only unless SPU_COLL_SYNC_MAXTYPE=2.
     * 2026-12-18: that loop was the missing restart target (spu_run_until, spu_coll_l2_lifted.inc); offline replay of a type-2 ticket:
     * 54 s -> 0.6 ms, same output bit for bit. Default 2 now; SPU_COLL_SYNC_MAXTYPE=1 = the old limit. */
    static const uint32_t maxty = [] { const char* e = getenv("SPU_COLL_SYNC_MAXTYPE"); return e && *e ? (uint32_t)atoi(e) : 2u; }();
    if ((uint32_t)ctx->gpr[4] > maxty) {
        { static int n; if (n < 8) { n++; const uint32_t t = (uint32_t)ctx->gpr[2]; const uint32_t g = vm_read32(vm_read32(t + 0x6C80) + 0x100010u);
            fprintf(stderr, "[coll-sync] refused type %u: flags@%08X=%08X\n", (unsigned)ctx->gpr[4], g, vm_read32(g)); fflush(stderr); } }
        spu_coll_sync_note(2); { InOrig io; func_004A34E0_lifted(ctx); } return; }
    int expect = 0;
    if (!g_busy.compare_exchange_strong(expect, 1)) { spu_coll_sync_note(2); { InOrig io; func_004A34E0_lifted(ctx); } return; }
    struct Unbusy { ~Unbusy() { g_busy.store(0); } } unbusy;
    const uint32_t toc = (uint32_t)ctx->gpr[2];
    const uint32_t base = vm_read32(toc + 0x6C80);
    const uint32_t gaddr = base + 0x100010u;
    const uint32_t greal = vm_read32(gaddr);
    if (greal < 0x10000u || greal >= 0xE0000000u || (greal & 3u)) { spu_coll_sync_note(2); { InOrig io; func_004A34E0_lifted(ctx); } return; }
    /* RACiT ToD 12/11: the private LS is a copy of the raw 110 LS. Copied while raw 110 runs a ring ticket (flags 0x40 = busy) it is
     * half-updated and the native ticket reads garbage (main thread looped for minutes on a bad count). Copy only when raw 110 is
     * idle and its claim line did not move during the copy. SPU_COLL_SYNC_IDLE=0 = copy at any time (old). */
    static const int idle_gate = [] { const char* e = getenv("SPU_COLL_SYNC_IDLE"); return !(e && e[0] == '0'); }();
    static std::atomic<long> c_busy{0}, c_moved{0};
    uint8_t line0[128];
    const uint32_t line = greal & ~127u;
    if (idle_gate) {
        memcpy(line0, vm_base + line, 128);
        if (vm_read32(greal) & 0x40u) { if ((c_busy.fetch_add(1) & 0x3FF) == 0) fprintf(stderr, "[coll-sync] raw 110 busy: %ld refused (moved during copy %ld)\n", c_busy.load(), c_moved.load()); spu_coll_sync_note(2); { InOrig io; func_004A34E0_lifted(ctx); } return; }
    }
    if (!spu_coll_sync_prepare()) { spu_coll_sync_note(2); { InOrig io; func_004A34E0_lifted(ctx); } return; }
    if (idle_gate && (memcmp(line0, vm_base + line, 128) != 0 || (vm_read32(greal) & 0x40u))) { c_moved.fetch_add(1); spu_coll_sync_note(2); { InOrig io; func_004A34E0_lifted(ctx); } return; }
    const uint32_t dummy = dummy_word(ctx);
    if (!dummy) { spu_coll_sync_note(2); { InOrig io; func_004A34E0_lifted(ctx); } return; }
    spu_coll_sync_note(1);
    g_wd_hook_t.store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    struct HookEnd { ~HookEnd() { g_wd_hook_t.store(0); g_wd_phase.store(0); } } hook_end;
    g_wd_phase.store(1);

    /* 1. il lifted prepara record, mondo e flag; il kick e l'attesa vanno sulla parola privata */
    vm_write32(dummy, 0);
    vm_write32(gaddr, dummy);
    { InOrig io; func_004A34E0_lifted(ctx); }   /* diverted kick: watched too */
    vm_write32(gaddr, greal);
    vm_write32(dummy, 0);

    /* 2. ticket nativo sul record appena preparato (nulla e' scritto in memoria guest) */
    uint8_t* const vmb = vm_base;
    const uint32_t rec = vm_read32(toc + 0x6CA4);
    uint8_t snap[160];
    memcpy(snap, vmb + rec, 160);
    const uint32_t f_before = vm_read32(greal);
    g_wd_phase.store(3);
    const int rc = spu_coll_sync_run(rec);
    { static int n; if (n < 24) { n++; fprintf(stderr, "[coll-sync] t%d type %u rc %d flags %08X -> %08X fp %08X\n", n, (unsigned)ctx->gpr[4], rc, f_before, vm_read32(greal), vm_read32(vm_read32(toc + 0x6CFC))); fflush(stderr); } }
    if (rc == 0 && mode == 1) { spu_coll_sync_apply(); return; }

    /* 3. kick vero: le raw SPU fanno il lavoro (modo 2, o fallback del modo 1) */
    g_wd_phase.store(4);
    real_kick(ctx, greal, toc);
    g_wd_phase.store(5);
    if (rc != 0) { spu_coll_sync_note(2); return; }
    const auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        const uint16_t w0 = (uint16_t)vm_read16(rec + 0xC), w18 = (uint16_t)vm_read16(rec + 0x18);
        if ((w0 & 0x100u) && (w18 & 0x8000u)) break;
        if (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() > (long)spu_coll_sync_waitms()) {
            fprintf(stderr, "[coll-sync] wait for raw SPUs timed out: w0 %04X w18 %04X flags %08X\n", (unsigned)(uint16_t)vm_read16(rec + 0xC), (unsigned)(uint16_t)vm_read16(rec + 0x18), vm_read32(greal)); fflush(stderr);
            spu_coll_sync_note(3); return; }
#ifdef _WIN32
        _mm_pause();
#endif
    }
    g_wd_phase.store(6);
    spu_coll_sync_dump_post();
    spu_coll_sync_compare(snap);
    /* diagnosis: SPU_COLL_SYNC_SETTLE_US=<us> -- after the raw SPUs mark the ticket done, wait before the next one can copy the LS
     * (tests whether raw 110 still updates its LS state, e.g. the count at 0x2AD10, after the done bits) */
    static const int settle = [] { const char* e = getenv("SPU_COLL_SYNC_SETTLE_US"); return e ? atoi(e) : 0; }();
    if (settle > 0) { const auto s0 = std::chrono::steady_clock::now(); while (std::chrono::steady_clock::now() - s0 < std::chrono::microseconds(settle)) _mm_pause(); }
}
