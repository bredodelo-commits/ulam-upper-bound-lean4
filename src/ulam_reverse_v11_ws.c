#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <omp.h>

/*
 * ulam_reverse_v11_ws.c — Zero-Malloc Adaptive OpenMP Work-Stealing (#pragma omp task)
 *                         + L1-Resident 256-Byte LUT-8 Exact Monotone Lookahead
 *
 * Key V11 Innovations:
 *   1. Pre-allocated Worker/save_pool ring (zero malloc/free inside OpenMP tasks).
 *   2. Adaptive work-stealing cutoff: spawns Branch 0 as an OpenMP task ONLY when
 *      pending_tasks < TASK_HIGH AND nD0 >= Q_val / 2 AND t <= max_spawn_t, keeping both
 *      cores 100% busy on deep unbalanced master branches with minimal task overhead.
 *   3. Exact L1-resident 256-byte LUT-8 (`lut8[256]`) computing the exact maximum number of 1s
 *      in any 8-bit subset of `~forb_bits` respecting S_8 = {1, 2, 3, 4, 6} subset U(1,2).
 */

#define MAX_T_HARD 16384
#define MAX_W (MAX_T_HARD / 64)
#define TASK_HIGH 16
#define POOL_CAP 64

static int S[2048];
static int nS = 0;
static uint8_t is_ulam[MAX_T_HARD + 16];
static uint64_t S_mask[64][MAX_W + 2];
static int S_mask_len[64];
static uint8_t lut8[256];

static int M_lim = 0;
static int64_t P_val, Q_val, B_val, SPAWN_D_MIN;
static int max_t_cap = 8192;
static int W_lim = 128;
static int lookahead_words = 8;
static int use_lut8 = 1;
static int max_spawn_t = 3500;
static double time_limit = 300.0;
static double t0_global = 0.0;

static volatile int global_stop = 0;
static volatile int timed_out = 0;
static int pending_tasks = 0;

static uint64_t g_nodes = 0, g_pruned_D = 0, g_pruned_la = 0, g_pruned_forb = 0;
static uint64_t g_tasks_spawned = 0;
static int64_t g_max_D = 0;
static int g_max_t = 0, g_hit_B = 0, g_hit_tcap = 0;

typedef struct {
    uint64_t forb_bits[MAX_W];
    int active[4096];
    int n_active;
    uint64_t *save_pool;
    uint64_t nodes;
    uint64_t pruned_D;
    uint64_t pruned_la;
    uint64_t pruned_forb;
    int64_t max_D;
    int max_t;
    int hit_B;
    int hit_tcap;
} Worker;

static Worker *worker_pool[POOL_CAP];
static int pool_top = 0;

static Worker *acquire_worker(void) {
    Worker *w = NULL;
    #pragma omp critical(pool_lock)
    {
        if (pool_top > 0) w = worker_pool[--pool_top];
    }
    if (!w) {
        w = calloc(1, sizeof(Worker));
        w->save_pool = malloc((size_t)4096 * (size_t)W_lim * sizeof(uint64_t));
    } else {
        w->nodes = 0; w->pruned_D = 0; w->pruned_la = 0; w->pruned_forb = 0;
        w->max_D = 0; w->max_t = 0; w->hit_B = 0; w->hit_tcap = 0;
    }
    return w;
}

static void release_worker(Worker *w) {
    #pragma omp critical(pool_lock)
    {
        if (pool_top < POOL_CAP) {
            worker_pool[pool_top++] = w;
            w = NULL;
        }
    }
    if (w) {
        free(w->save_pool);
        free(w);
    }
}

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

static void merge_stats(const Worker *w) {
    #pragma omp critical(stats_merge)
    {
        g_nodes += w->nodes;
        g_pruned_D += w->pruned_D;
        g_pruned_la += w->pruned_la;
        g_pruned_forb += w->pruned_forb;
        if (w->max_D > g_max_D) g_max_D = w->max_D;
        if (w->max_t > g_max_t) g_max_t = w->max_t;
        g_hit_B += w->hit_B;
        g_hit_tcap += w->hit_tcap;
    }
}

static void dfs_worker(Worker *w, int t, int64_t D, size_t save_top) {
    if (global_stop) return;
    uint64_t nd = ++w->nodes;
    if ((nd & 2097151ULL) == 0) {
        if (omp_get_wtime() - t0_global > time_limit) {
            timed_out = 1;
            global_stop = 1;
            return;
        }
    }
    if (D > w->max_D) w->max_D = D;
    if (t > w->max_t) w->max_t = t;
    if (t >= max_t_cap) { w->hit_tcap = 1; global_stop = 1; return; }

    /* 1. Fast-forward forced 0s via __builtin_ctzll */
    int wi = t >> 6;
    uint64_t avail = (~w->forb_bits[wi]) & (~0ULL << (t & 63));
    while (avail == 0) {
        wi++;
        if (wi >= W_lim) { w->hit_tcap = 1; global_stop = 1; return; }
        avail = ~w->forb_bits[wi];
    }
    int t_next = (wi << 6) + __builtin_ctzll(avail);
    if (t_next >= max_t_cap) { w->hit_tcap = 1; global_stop = 1; return; }
    int skip = t_next - t;
    if (skip > 0) {
        w->pruned_forb += (uint64_t)skip;
        D -= (int64_t)skip * P_val;
        if (D <= 0) { w->pruned_D++; return; }
        t = t_next;
        if (t > w->max_t) w->max_t = t;
    }

    /* 2. Exact L1-Resident Monotone Bitset Lookahead Pruning (LUT-8 or popcount) */
    if (lookahead_words > 0 && t >= 64) {
        int w_cur = t >> 6;
        uint64_t m0 = (~w->forb_bits[w_cur]) & (~0ULL << (t & 63));
        int bits0 = 64 - (t & 63);
        int c0 = bound_word64(m0);
        int64_t max_pos_D = D + (int64_t)c0 * (Q_val - P_val);
        int64_t end_D = D + (int64_t)c0 * Q_val - (int64_t)bits0 * P_val;
        if (end_D <= 0 && max_pos_D < B_val) {
            w->pruned_la++;
            return;
        }
        int k_max = lookahead_words;
        if (w_cur + k_max >= W_lim) k_max = W_lim - 1 - w_cur;
        for (int k = 1; k <= k_max; k++) {
            int ck = bound_word64(~w->forb_bits[w_cur + k]);
            max_pos_D += (int64_t)ck * (Q_val - P_val);
            if (max_pos_D >= B_val) break;
            end_D += (int64_t)ck * Q_val - 64LL * P_val;
            if (end_D <= 0) {
                w->pruned_la++;
                return;
            }
        }
    }

    /* Adaptive work-stealing spawn of Branch 2 ('0') */
    int64_t nD0 = D - P_val;
    int do_spawn = 0;
    if (nD0 >= SPAWN_D_MIN && t <= max_spawn_t) {
        int pt;
        #pragma omp atomic read
        pt = pending_tasks;
        if (pt < TASK_HIGH) do_spawn = 1;
    }

    if (do_spawn) {
        Worker *cw = acquire_worker();
        memcpy(cw->forb_bits, w->forb_bits, (size_t)W_lim * sizeof(uint64_t));
        memcpy(cw->active, w->active, (size_t)w->n_active * sizeof(int));
        cw->n_active = w->n_active;

        #pragma omp atomic
        pending_tasks++;
        #pragma omp atomic
        g_tasks_spawned++;

        int t_child = t + 1;
        #pragma omp task firstprivate(cw, t_child, nD0)
        {
            if (!global_stop) {
                dfs_worker(cw, t_child, nD0, 0);
                merge_stats(cw);
            }
            release_worker(cw);
            #pragma omp atomic
            pending_tasks--;
        }
    }

    /* 3. Branch 1: place '1' at t */
    {
        int64_t nD = D + Q_val - P_val;
        if (nD >= B_val) { w->hit_B = 1; global_stop = 1; return; }

        int touched[64];
        int n_touched = 0;
        int na = w->n_active;
        int *act = w->active;
        for (int idx = na - 1; idx >= 0; idx--) {
            int i = act[idx];
            int diff = t - i;
            if (diff <= M_lim && is_ulam[diff]) {
                touched[n_touched++] = i;
                act[idx] = act[--na];
            }
        }
        act[na++] = t;
        w->n_active = na;

        if (n_touched > 0) {
            int w_start = t >> 6;
            int slice_len = W_lim - w_start;
            uint64_t *saved = w->save_pool + save_top;
            memcpy(saved, w->forb_bits + w_start, (size_t)slice_len * sizeof(uint64_t));

            for (int m = 0; m < n_touched; m++) {
                int i = touched[m];
                int wb = i >> 6;
                int off = i & 63;
                int we = wb + S_mask_len[off];
                if (we > W_lim) we = W_lim;
                const uint64_t *sm = S_mask[off] - wb;
                for (int ww = w_start; ww < we; ww++) {
                    w->forb_bits[ww] |= sm[ww];
                }
            }
            dfs_worker(w, t + 1, nD, save_top + (size_t)slice_len);
            memcpy(w->forb_bits + w_start, saved, (size_t)slice_len * sizeof(uint64_t));
        } else {
            dfs_worker(w, t + 1, nD, save_top);
        }

        na = w->n_active;
        for (int idx = na - 1; idx >= 0; idx--) {
            if (act[idx] == t) { act[idx] = act[--na]; break; }
        }
        for (int m = 0; m < n_touched; m++) act[na++] = touched[m];
        w->n_active = na;
    }

    /* 4. Branch 2: place '0' at t (if not spawned) */
    if (!do_spawn && !global_stop) {
        if (nD0 > 0) {
            dfs_worker(w, t + 1, nD0, save_top);
        } else {
            w->pruned_D++;
        }
    }
}

int main(int argc, char **argv) {
    if (argc < 9) {
        fprintf(stderr, "Usage: %s M_lim p q B_units max_t_cap lookahead_words use_lut8 time_limit_s [max_spawn_t]\n", argv[0]);
        return 1;
    }
    M_lim = atoi(argv[1]);
    P_val = atoll(argv[2]);
    Q_val = atoll(argv[3]);
    B_val = atoll(argv[4]);
    max_t_cap = atoi(argv[5]);
    lookahead_words = atoi(argv[6]);
    use_lut8 = atoi(argv[7]);
    time_limit = atof(argv[8]);
    if (argc >= 10) max_spawn_t = atoi(argv[9]);
    if (max_t_cap > MAX_T_HARD) max_t_cap = MAX_T_HARD;
    max_t_cap = (max_t_cap / 64) * 64;
    W_lim = max_t_cap / 64;
    SPAWN_D_MIN = Q_val;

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

    printf("V11-WS-POOL: M=%d (%d Ulam), target=%lld/%lld (%.8f), B=%lld, max_t_cap=%d, la=%dW, lut8=%d, spawn<=%d, tlim=%.0fs\n",
           M_lim, nS, (long long)P_val, (long long)Q_val, (double)P_val / Q_val,
           (long long)B_val, max_t_cap, lookahead_words, use_lut8, max_spawn_t, time_limit);
    fflush(stdout);

    t0_global = omp_get_wtime();

    #pragma omp parallel
    {
        #pragma omp single
        {
            Worker *root = acquire_worker();
            memset(root->forb_bits, 0, (size_t)W_lim * sizeof(uint64_t));
            root->active[0] = 0;
            root->n_active = 1;
            dfs_worker(root, 1, Q_val - P_val, 0);
            merge_stats(root);
            release_worker(root);
        }
    }

    for (int i = 0; i < pool_top; i++) {
        free(worker_pool[i]->save_pool);
        free(worker_pool[i]);
    }

    double dt = omp_get_wtime() - t0_global;
    if (timed_out) {
        printf("TIMED OUT at %.2fs! tasks=%llu, nodes=%llu (%.2fM/s), pruned_la=%llu, max_D=%lld (%.2f ones), max_t=%d\n",
               dt, (unsigned long long)g_tasks_spawned, (unsigned long long)g_nodes,
               (double)g_nodes / (dt * 1e6), (unsigned long long)g_pruned_la,
               (long long)g_max_D, (double)g_max_D / Q_val, g_max_t);
    } else if (g_hit_B) {
        printf("HIT BARRIER B=%lld! nodes=%llu, max_t=%d [%.2fs]\n",
               (long long)B_val, (unsigned long long)g_nodes, g_max_t, dt);
    } else if (g_hit_tcap) {
        printf("HIT T_CAP=%d! nodes=%llu, max_D=%lld (%.2f ones) [%.2fs]\n",
               max_t_cap, (unsigned long long)g_nodes, (long long)g_max_D, (double)g_max_D / Q_val, dt);
    } else {
        int m_eff = (g_max_t < M_lim) ? g_max_t : M_lim;
        printf(">>> CERTIFIED (V11-WS-%s)! d_sup*(U(1,2)) <= %lld/%lld = %.8f\n",
               use_lut8 ? "LUT8" : "POPCNT", (long long)P_val, (long long)Q_val, (double)P_val / Q_val);
        printf(">>> M_eff<=%d (M_lim=%d), B=%lld, max_D=%lld (%.2f ones), max_t=%d, tasks=%llu, nodes=%llu (%.2fM/s), pruned_D=%llu, pruned_la=%llu [%.2fs]\n",
               m_eff, M_lim, (long long)B_val, (long long)g_max_D,
               (double)g_max_D / Q_val, g_max_t, (unsigned long long)g_tasks_spawned,
               (unsigned long long)g_nodes, (double)g_nodes / (dt * 1e6),
               (unsigned long long)g_pruned_D, (unsigned long long)g_pruned_la, dt);
    }
    return 0;
}