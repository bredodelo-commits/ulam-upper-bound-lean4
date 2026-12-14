#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * ulam_v12_tt.c — Exact Translation-Invariant Transposition Table & State Subsumption
 *                 for Reverse-Time Positive Excursion DFS on U(1,2)
 *
 * Mathematical Soundness [PROVED]:
 *   At any position t, the future constraints for positions s >= t depend ONLY on:
 *     1. rel_active(t) = { t - i : i in active, 1 <= t - i <= M_lim }   (subset of [1..M_lim])
 *     2. rel_forb(t)   = { s - t : s >= t, forb_bits[s] = 1 }           (subset of [0..M_lim-1])
 *   Because the Ulam constraint (x[a] + x[a+u] + x[a+v] <= 2 for u < v in S_M) is
 *   translation-invariant, if a relative state Sigma = (rel_active, rel_forb) has been
 *   COMPLETELY PROVED DEAD (every continuation hits D <= 0 before hitting B or t_cap)
 *   from initial surplus D_1, then encountering the EXACT SAME relative state Sigma
 *   at ANY position t_2 with surplus D_2 <= D_1 is GUARANTEED DEAD (subsumed).
 *
 *   Zero-collision guarantee: every TT hit verifies BOTH 128-bit hash AND exact
 *   bit-for-bit memcmp against the stored state in the arena (zero false positives).
 *   In-progress (on-stack) states are never marked dead until their full subtree finishes.
 */

#define MAX_T_HARD 16384
#define MAX_W (MAX_T_HARD / 64)

static int S[2048];
static int nS = 0;
static uint8_t is_ulam[MAX_T_HARD + 16];
static uint64_t S_mask[64][MAX_W + 2];
static int S_mask_len[64];
static uint8_t lut8[256];

static int M_lim = 0;
static int M_words = 0; /* ceil((M_lim + 1) / 64) */
static int64_t P_val, Q_val, B_val;
static int max_t_cap = 8192;
static int W_lim = 128;
static int lookahead_words = 8;
static int use_lut8 = 1;
static int tt_min_t = 32;     /* probe/store TT only when t >= tt_min_t */
static int tt_stride = 1;     /* probe/store TT every tt_stride steps (or 1 = every node) */
static double time_limit = 120.0;
static struct timespec ts_start;

static double elapsed_s(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - ts_start.tv_sec) + 1e-9 * (now.tv_nsec - ts_start.tv_nsec);
}

/* SplitMix64 for strong 128-bit state hashing */
static inline uint64_t mix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

/* Exact state arena + open-addressing hash table */
typedef struct {
    uint64_t h1;
    uint64_t h2;
    uint32_t arena_idx; /* index into arena (0 = empty) */
    int32_t  first_t;
    int64_t  max_dead_D;
} TTEntry;

static TTEntry *tt_table = NULL;
static uint64_t tt_mask = 0;
static uint64_t tt_size = 0;
static uint64_t *state_arena = NULL;
static uint32_t arena_cap = 0;
static uint32_t arena_used = 1; /* 0 reserved for empty */
static int state_words = 0;     /* 2 * M_words */

/* State of the DFS */
static uint64_t forb_bits[MAX_W];
static int active[4096];
static int n_active = 0;
static uint64_t *save_pool = NULL;

/* Stats */
static uint64_t g_nodes = 0, g_pruned_D = 0, g_pruned_la = 0, g_pruned_forb = 0;
static uint64_t g_tt_probes = 0, g_tt_exact_hits = 0, g_tt_subsumed = 0;
static uint64_t g_tt_same_t = 0, g_tt_shifted_t = 0;
static uint64_t g_tt_inserts = 0, g_tt_updates = 0, g_tt_full_skip = 0;
static uint64_t g_tt_hash_coll = 0;
static int64_t g_max_D = 0;
static int g_max_t = 0, g_hit_B = 0, g_hit_tcap = 0, g_timed_out = 0;
static int global_stop = 0;

static void init_lut8(void) {
    uint8_t s8[8] = {0, 1, 1, 1, 1, 0, 1, 0};
    for (int m = 0; m < 256; m++) {
        int ok = 1;
        for (int i = 0; i < 8 && ok; i++) {
            if (!((m >> i) & 1)) continue;
            int cnt = 0;
            for (int j = i + 1; j < 8; j++) {
                if (((m >> j) & 1) && s8[j - i]) {
                    cnt++;
                    if (cnt >= 2) { ok = 0; break; }
                }
            }
        }
        lut8[m] = ok ? (uint8_t)__builtin_popcount((unsigned)m) : 0;
    }
    for (int b = 0; b < 8; b++) {
        for (int m = 0; m < 256; m++) {
            if (m & (1 << b)) {
                uint8_t v = lut8[m ^ (1 << b)];
                if (v > lut8[m]) lut8[m] = v;
            }
        }
    }
}

static inline int bound_word64(uint64_t m) {
    if (!use_lut8) return __builtin_popcountll(m);
    return (int)lut8[m & 255ULL]
         + (int)lut8[(m >> 8) & 255ULL]
         + (int)lut8[(m >> 16) & 255ULL]
         + (int)lut8[(m >> 24) & 255ULL]
         + (int)lut8[(m >> 32) & 255ULL]
         + (int)lut8[(m >> 40) & 255ULL]
         + (int)lut8[(m >> 48) & 255ULL]
         + (int)lut8[(m >> 56) & 255ULL];
}

/* Extract canonical translation-invariant state Sigma(t) into buf[0..state_words-1] */
static void extract_rel_state(int t, uint64_t *buf, uint64_t *out_h1, uint64_t *out_h2) {
    uint64_t *rel_act = buf;
    uint64_t *rel_forb = buf + M_words;
    memset(buf, 0, (size_t)state_words * sizeof(uint64_t));

    /* 1. rel_active: bit d = 1 iff (t - d) in active and 1 <= d <= M_lim */
    for (int idx = 0; idx < n_active; idx++) {
        int d = t - active[idx];
        if (d >= 1 && d <= M_lim) {
            rel_act[d >> 6] |= (1ULL << (d & 63));
        }
    }

    /* 2. rel_forb: bit k = 1 iff forb_bits[t + k] = 1, for 0 <= k < M_lim */
    int w0 = t >> 6;
    int sh = t & 63;
    int mw = M_words;
    if (sh == 0) {
        int copy_w = (w0 + mw <= W_lim) ? mw : (W_lim - w0);
        if (copy_w > 0) memcpy(rel_forb, forb_bits + w0, (size_t)copy_w * sizeof(uint64_t));
    } else {
        int rsh = 64 - sh;
        for (int k = 0; k < mw; k++) {
            int wi = w0 + k;
            if (wi >= W_lim) break;
            uint64_t lo = forb_bits[wi] >> sh;
            uint64_t hi = (wi + 1 < W_lim) ? (forb_bits[wi + 1] << rsh) : 0ULL;
            rel_forb[k] = lo | hi;
        }
    }
    /* Mask out bits >= M_lim in last word of rel_forb */
    int rem = M_lim & 63;
    if (rem > 0 && mw > 0) {
        rel_forb[mw - 1] &= ((1ULL << rem) - 1ULL);
    }

    /* Compute 128-bit hash */
    uint64_t h1 = 0x243f6a8885a308d3ULL;
    uint64_t h2 = 0x13198a2e03707344ULL;
    for (int i = 0; i < state_words; i++) {
        uint64_t v = buf[i];
        if (v) {
            h1 ^= mix64(v ^ ((uint64_t)i * 0x9e3779b97f4a7c15ULL));
            h2 ^= mix64(v + ((uint64_t)i * 0xbf58476d1ce4e5b9ULL) + 0x517cc1b727220a95ULL);
            h1 = (h1 << 13) | (h1 >> 51);
            h2 = (h2 << 17) | (h2 >> 47);
        }
    }
    *out_h1 = h1;
    *out_h2 = h2;
}

static int tt_probe(const uint64_t *buf, uint64_t h1, uint64_t h2, int t, int64_t D) {
    g_tt_probes++;
    uint64_t idx = h1 & tt_mask;
    for (int step = 0; step < 16; step++) {
        TTEntry *e = &tt_table[(idx + (uint64_t)step) & tt_mask];
        if (e->arena_idx == 0) return 0;
        if (e->h1 == h1 && e->h2 == h2) {
            const uint64_t *stored = state_arena + (size_t)e->arena_idx * (size_t)state_words;
            if (memcmp(stored, buf, (size_t)state_words * sizeof(uint64_t)) == 0) {
                g_tt_exact_hits++;
                if (e->first_t == t) g_tt_same_t++;
                else g_tt_shifted_t++;
                if (D <= e->max_dead_D) {
                    g_tt_subsumed++;
                    return 1;
                }
                return 0;
            } else {
                g_tt_hash_coll++;
            }
        }
    }
    return 0;
}

static void tt_store(const uint64_t *buf, uint64_t h1, uint64_t h2, int t, int64_t D) {
    uint64_t idx = h1 & tt_mask;
    for (int step = 0; step < 16; step++) {
        TTEntry *e = &tt_table[(idx + (uint64_t)step) & tt_mask];
        if (e->arena_idx == 0) {
            if (arena_used >= arena_cap) {
                g_tt_full_skip++;
                return;
            }
            uint32_t ai = arena_used++;
            memcpy(state_arena + (size_t)ai * (size_t)state_words, buf, (size_t)state_words * sizeof(uint64_t));
            e->h1 = h1;
            e->h2 = h2;
            e->arena_idx = ai;
            e->first_t = t;
            e->max_dead_D = D;
            g_tt_inserts++;
            return;
        }
        if (e->h1 == h1 && e->h2 == h2) {
            const uint64_t *stored = state_arena + (size_t)e->arena_idx * (size_t)state_words;
            if (memcmp(stored, buf, (size_t)state_words * sizeof(uint64_t)) == 0) {
                if (D > e->max_dead_D) {
                    e->max_dead_D = D;
                    g_tt_updates++;
                }
                return;
            }
        }
    }
    g_tt_full_skip++;
}

static uint64_t tmp_state_buf[2 * MAX_W];

static void dfs(int t, int64_t D, size_t save_top) {
    if (global_stop) return;
    uint64_t nd = ++g_nodes;
    if ((nd & 524287ULL) == 0) {
        if (elapsed_s() > time_limit) {
            g_timed_out = 1;
            global_stop = 1;
            return;
        }
    }
    if (D > g_max_D) g_max_D = D;
    if (t > g_max_t) g_max_t = t;
    if (t >= max_t_cap) { g_hit_tcap = 1; global_stop = 1; return; }

    /* 1. Fast-forward forced 0s */
    int wi = t >> 6;
    uint64_t avail = (~forb_bits[wi]) & (~0ULL << (t & 63));
    while (avail == 0) {
        wi++;
        if (wi >= W_lim) { g_hit_tcap = 1; global_stop = 1; return; }
        avail = ~forb_bits[wi];
    }
    int t_next = (wi << 6) + __builtin_ctzll(avail);
    if (t_next >= max_t_cap) { g_hit_tcap = 1; global_stop = 1; return; }
    int skip = t_next - t;
    if (skip > 0) {
        g_pruned_forb += (uint64_t)skip;
        D -= (int64_t)skip * P_val;
        if (D <= 0) { g_pruned_D++; return; }
        t = t_next;
        if (t > g_max_t) g_max_t = t;
    }

    /* 2. Exact Monotone Bitset Lookahead Pruning */
    if (lookahead_words > 0 && t >= 64) {
        int w_cur = t >> 6;
        uint64_t m0 = (~forb_bits[w_cur]) & (~0ULL << (t & 63));
        int bits0 = 64 - (t & 63);
        int c0 = bound_word64(m0);
        int64_t max_pos_D = D + (int64_t)c0 * (Q_val - P_val);
        int64_t end_D = D + (int64_t)c0 * Q_val - (int64_t)bits0 * P_val;
        if (end_D <= 0 && max_pos_D < B_val) {
            g_pruned_la++;
            return;
        }
        int k_max = lookahead_words;
        if (w_cur + k_max >= W_lim) k_max = W_lim - 1 - w_cur;
        for (int k = 1; k <= k_max; k++) {
            int ck = bound_word64(~forb_bits[w_cur + k]);
            max_pos_D += (int64_t)ck * (Q_val - P_val);
            if (max_pos_D >= B_val) break;
            end_D += (int64_t)ck * Q_val - 64LL * P_val;
            if (end_D <= 0) {
                g_pruned_la++;
                return;
            }
        }
    }

    /* 3. Exact Translation-Invariant TT Probe */
    int use_tt_here = (tt_table != NULL && t >= tt_min_t && (tt_stride == 1 || (t % tt_stride == 0)));
    uint64_t h1 = 0, h2 = 0;
    uint64_t *local_state = NULL;
    if (use_tt_here) {
        extract_rel_state(t, tmp_state_buf, &h1, &h2);
        if (tt_probe(tmp_state_buf, h1, h2, t, D)) {
            return;
        }
        /* Save a copy of the state only if we plan to store on return */
        local_state = save_pool + save_top;
        memcpy(local_state, tmp_state_buf, (size_t)state_words * sizeof(uint64_t));
        save_top += (size_t)state_words;
    }

    /* 4. Branch 1: place '1' at t */
    {
        int64_t nD = D + Q_val - P_val;
        if (nD >= B_val) { g_hit_B = 1; global_stop = 1; return; }

        int touched[64];
        int n_touched = 0;
        int na = n_active;
        for (int idx = na - 1; idx >= 0; idx--) {
            int i = active[idx];
            int diff = t - i;
            if (diff <= M_lim && is_ulam[diff]) {
                touched[n_touched++] = i;
                active[idx] = active[--na];
            }
        }
        active[na++] = t;
        n_active = na;

        if (n_touched > 0) {
            int w_start = t >> 6;
            int slice_len = W_lim - w_start;
            uint64_t *saved = save_pool + save_top;
            memcpy(saved, forb_bits + w_start, (size_t)slice_len * sizeof(uint64_t));

            for (int m = 0; m < n_touched; m++) {
                int i = touched[m];
                int wb = i >> 6;
                int off = i & 63;
                int we = wb + S_mask_len[off];
                if (we > W_lim) we = W_lim;
                const uint64_t *sm = S_mask[off] - wb;
                for (int ww = w_start; ww < we; ww++) {
                    forb_bits[ww] |= sm[ww];
                }
            }
            dfs(t + 1, nD, save_top + (size_t)slice_len);
            memcpy(forb_bits + w_start, saved, (size_t)slice_len * sizeof(uint64_t));
        } else {
            dfs(t + 1, nD, save_top);
        }

        na = n_active;
        for (int idx = na - 1; idx >= 0; idx--) {
            if (active[idx] == t) { active[idx] = active[--na]; break; }
        }
        for (int m = 0; m < n_touched; m++) active[na++] = touched[m];
        n_active = na;
    }

    /* 5. Branch 2: place '0' at t */
    if (!global_stop) {
        int64_t nD0 = D - P_val;
        if (nD0 > 0) {
            dfs(t + 1, nD0, save_top);
        } else {
            g_pruned_D++;
        }
    }

    /* 6. If BOTH branches finished cleanly (not stopped), this exact state is PROVED DEAD at D! */
    if (!global_stop && use_tt_here) {
        tt_store(local_state, h1, h2, t, D);
    }
}

int main(int argc, char **argv) {
    if (argc < 10) {
        fprintf(stderr, "Usage: %s M_lim p q B max_t_cap la_words tt_mb tt_min_t time_limit [tt_stride]\n", argv[0]);
        return 1;
    }
    M_lim = atoi(argv[1]);
    P_val = atoll(argv[2]);
    Q_val = atoll(argv[3]);
    B_val = atoll(argv[4]);
    max_t_cap = atoi(argv[5]);
    lookahead_words = atoi(argv[6]);
    int tt_mb = atoi(argv[7]);
    tt_min_t = atoi(argv[8]);
    time_limit = atof(argv[9]);
    if (argc >= 11) tt_stride = atoi(argv[10]);

    if (max_t_cap > MAX_T_HARD) max_t_cap = MAX_T_HARD;
    max_t_cap = (max_t_cap / 64) * 64;
    W_lim = max_t_cap / 64;
    M_words = (M_lim + 64) / 64;
    state_words = 2 * M_words;

    init_lut8();

    FILE *fu = fopen("ulam_1m.bin", "rb");
    if (!fu) { perror("ulam_1m.bin"); return 1; }
    uint32_t nu;
    if (fread(&nu, 4, 1, fu) != 1) return 1;
    uint32_t *u = malloc(nu * 4);
    if (fread(u, 4, nu, fu) != nu) return 1;
    fclose(fu);
    for (uint32_t i = 0; i < nu && (int)u[i] <= M_lim; i++) {
        S[nS++] = (int)u[i];
        is_ulam[u[i]] = 1;
    }
    free(u);

    for (int off = 0; off < 64; off++) {
        int max_w = 0;
        for (int k = 0; k < nS; k++) {
            int bit = off + S[k];
            int dw = bit >> 6;
            if (dw < MAX_W) {
                S_mask[off][dw] |= (1ULL << (bit & 63));
                if (dw + 1 > max_w) max_w = dw + 1;
            }
        }
        S_mask_len[off] = max_w;
    }

    if (tt_mb > 0) {
        size_t bytes = (size_t)tt_mb * 1024ULL * 1024ULL;
        size_t state_bytes = (size_t)state_words * sizeof(uint64_t);
        arena_cap = (uint32_t)(bytes / state_bytes);
        if (arena_cap < 1024) arena_cap = 1024;
        state_arena = malloc((size_t)arena_cap * state_bytes);

        /* Hash table size = next power of 2 >= 2 * arena_cap */
        tt_size = 1024;
        while (tt_size < (uint64_t)arena_cap * 2ULL) tt_size <<= 1;
        tt_mask = tt_size - 1;
        tt_table = calloc(tt_size, sizeof(TTEntry));
        if (!state_arena || !tt_table) {
            fprintf(stderr, "OOM allocating TT (%d MB)\n", tt_mb);
            return 1;
        }
    }

    save_pool = malloc((size_t)MAX_T_HARD * (size_t)(W_lim + state_words) * sizeof(uint64_t));
    if (!save_pool) { fprintf(stderr, "OOM save_pool\n"); return 1; }

    printf("V12-EXACT-TT: M=%d (%d Ulam, %dB/state), target=%lld/%lld (%.8f), B=%lld, tcap=%d, la=%dW, TT=%dMB (cap=%u, tbl=%llu, min_t=%d, stride=%d), tlim=%.0fs\n",
           M_lim, nS, (int)(state_words * 8), (long long)P_val, (long long)Q_val, (double)P_val / Q_val,
           (long long)B_val, max_t_cap, lookahead_words, tt_mb, arena_cap, (unsigned long long)tt_size, tt_min_t, tt_stride, time_limit);
    fflush(stdout);

    clock_gettime(CLOCK_MONOTONIC, &ts_start);
    memset(forb_bits, 0, sizeof(forb_bits));
    active[0] = 0;
    n_active = 1;
    dfs(1, Q_val - P_val, 0);
    double dt = elapsed_s();

    const char *status = g_timed_out ? "TIMEOUT" : (g_hit_B ? "HIT_B" : (g_hit_tcap ? "HIT_TCAP" : "CERTIFIED"));
    printf("RESULT=%s [%.2fs] nodes=%llu (%.2fM/s) max_D=%lld (%.2f) max_t=%d pruned_D=%llu pruned_la=%llu\n",
           status, dt, (unsigned long long)g_nodes, (double)g_nodes / (dt * 1e6 + 1e-9),
           (long long)g_max_D, (double)g_max_D / Q_val, g_max_t,
           (unsigned long long)g_pruned_D, (unsigned long long)g_pruned_la);
    printf("TT_STATS: probes=%llu exact_hits=%llu subsumed=%llu (same_t=%llu shifted_t=%llu) inserts=%llu updates=%llu full_skip=%llu hash_coll=%llu\n",
           (unsigned long long)g_tt_probes, (unsigned long long)g_tt_exact_hits, (unsigned long long)g_tt_subsumed,
           (unsigned long long)g_tt_same_t, (unsigned long long)g_tt_shifted_t,
           (unsigned long long)g_tt_inserts, (unsigned long long)g_tt_updates,
           (unsigned long long)g_tt_full_skip, (unsigned long long)g_tt_hash_coll);

    free(save_pool);
    free(state_arena);
    free(tt_table);
    return 0;
}