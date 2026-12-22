/*
 * deadlock.c
 *
 * Kilitlenme tespit modülü uygulaması:
 * - Merkezi izleme tablosu bağımsız bir yaprak (leaf) mutex (g_dl_mutex) ile korunur.
 * - Kilit sıralama kuralı: tampon mutex -> g_dl_mutex. İzleyici iş parçacığı hiçbir
 *   zaman tampon mutex'i almaz; böylece izleme mekanizmasının kendisi kilitlenmeye
 *   yol açmaz.
 * - Her 100 ms'de bir anlık görüntü (snapshot) alınarak:
 *   1) Mutex Wait-for Graph üzerinde DFS ile döngüsel bekleme (circular wait) aranır.
 *   2) Tampon düzeyinde (özellikle hibrit zincirlerde) döngüsel doluluk bağımlılığı
 *      DFS ile kontrol edilir.
 *   3) Eşzamanlı kaynak çekişmesi (resource contention) ve uzun süreli bloke kalma
 *      durumları tespit edilip raporlanır.
 *
 * Sakarya Üniversitesi Bilgisayar Mühendisliği - İşletim Sistemleri (Grup 15)
 */

#define _POSIX_C_SOURCE 200809L

#include "deadlock.h"

#include <stdio.h>
#include <string.h>

#define MONITOR_INTERVAL_MS    100
#define LONG_BLOCK_THRESHOLD   800.0
#define BUF_CYCLE_THRESHOLD    200.0
#define LOG_THROTTLE_MS       1000.0

/* Merkezi izleme tablosunun anlık görüntüsü */
typedef struct {
    int              mutex_owner[MAX_BUFFERS];
    int              waiting_mutex[MAX_THREADS];
    double           mutex_wait_since[MAX_THREADS];
    int              waiting_buf[MAX_THREADS];
    BufferWaitReason buf_wait_reason[MAX_THREADS];
    double           buf_wait_since[MAX_THREADS];
    int              long_block_reported[MAX_THREADS];
} DeadlockSnapshot;

static AppContext       *g_ctx = NULL;
static pthread_mutex_t   g_dl_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t         g_monitor_thread;
static atomic_int        g_monitor_running = 0;
static int               g_monitor_started = 0;
static atomic_int        g_mutex_deadlock_seen = 0;

/* İzleme tablosu (yalnızca g_dl_mutex altında erişilir) */
static DeadlockSnapshot  g_state;

/* İzleyici iş parçacığına özel raporlama/tekrar engelleme durumu */
static char   g_last_mutex_cycle[256];
static double g_last_mutex_cycle_log_ms = 0.0;
static char   g_last_buf_cycle[256];
static double g_last_buf_cycle_log_ms = 0.0;
static double g_last_contention_log_ms[MAX_BUFFERS];

/* ============================================================================
 * İLKLENDİRME VE KANCALAR (HOOKS)
 * ============================================================================ */

/* Merkezi kilitlenme izleme tablosunu ve tarama sayaçlarını başlangıç durumuna getirir */
int deadlock_init(AppContext *ctx) {
    if (ctx == NULL) {
        return -1;
    }

    pthread_mutex_lock(&g_dl_mutex);
    g_ctx = ctx;
    for (int b = 0; b < MAX_BUFFERS; b++) {
        g_state.mutex_owner[b] = -1;
        g_last_contention_log_ms[b] = 0.0;
    }
    for (int t = 0; t < MAX_THREADS; t++) {
        g_state.waiting_mutex[t]       = -1;
        g_state.mutex_wait_since[t]    = 0.0;
        g_state.waiting_buf[t]         = -1;
        g_state.buf_wait_reason[t]     = BUF_WAIT_NONE;
        g_state.buf_wait_since[t]      = 0.0;
        g_state.long_block_reported[t] = 0;
    }
    g_last_mutex_cycle[0] = '\0';
    g_last_buf_cycle[0]   = '\0';
    g_last_mutex_cycle_log_ms = 0.0;
    g_last_buf_cycle_log_ms   = 0.0;
    g_monitor_started = 0;
    atomic_store(&g_monitor_running, 0);
    atomic_store(&g_mutex_deadlock_seen, 0);
    pthread_mutex_unlock(&g_dl_mutex);

    return 0;
}

/* İzleme tablosunun uygulama bağlamı referansını temizler */
void deadlock_destroy(void) {
    pthread_mutex_lock(&g_dl_mutex);
    g_ctx = NULL;
    pthread_mutex_unlock(&g_dl_mutex);
}

/* İş parçacığının bir tampon mutex'i üzerinde beklemeye başladığını kaydeder */
void deadlock_on_wait(int tid, int buf_id) {
    if (tid < 0 || tid >= MAX_THREADS || buf_id < 0 || buf_id >= MAX_BUFFERS) {
        return;
    }
    double now = get_monotonic_ms();
    pthread_mutex_lock(&g_dl_mutex);
    g_state.waiting_mutex[tid]       = buf_id;
    g_state.mutex_wait_since[tid]    = now;
    g_state.long_block_reported[tid] = 0;
    pthread_mutex_unlock(&g_dl_mutex);
}

/* İş parçacığının tampon mutex'ini edindiğini kaydeder ve bekleme durumunu siler */
void deadlock_on_acquire(int tid, int buf_id) {
    if (tid < 0 || tid >= MAX_THREADS || buf_id < 0 || buf_id >= MAX_BUFFERS) {
        return;
    }
    pthread_mutex_lock(&g_dl_mutex);
    g_state.waiting_mutex[tid]       = -1;
    g_state.mutex_wait_since[tid]    = 0.0;
    g_state.mutex_owner[buf_id]      = tid;
    g_state.long_block_reported[tid] = 0;
    pthread_mutex_unlock(&g_dl_mutex);
}

/* İş parçacığının tampon mutex'ini serbest bıraktığını kaydeder */
void deadlock_on_release(int tid, int buf_id) {
    if (tid < 0 || tid >= MAX_THREADS || buf_id < 0 || buf_id >= MAX_BUFFERS) {
        return;
    }
    pthread_mutex_lock(&g_dl_mutex);
    if (g_state.mutex_owner[buf_id] == tid) {
        g_state.mutex_owner[buf_id] = -1;
    }
    pthread_mutex_unlock(&g_dl_mutex);
}

/* Tampon dolu/boş koşul değişkeninde beklemeye geçişi izleme tablosuna işler */
void deadlock_on_buffer_wait(int tid, int buf_id, BufferWaitReason reason) {
    if (tid < 0 || tid >= MAX_THREADS || buf_id < 0 || buf_id >= MAX_BUFFERS) {
        return;
    }
    double now = get_monotonic_ms();
    pthread_mutex_lock(&g_dl_mutex);
    /* pthread_cond_wait mutex'i atomik olarak serbest bıraktığından sahiplik düşer */
    if (g_state.mutex_owner[buf_id] == tid) {
        g_state.mutex_owner[buf_id] = -1;
    }
    g_state.waiting_buf[tid]         = buf_id;
    g_state.buf_wait_reason[tid]     = reason;
    g_state.buf_wait_since[tid]      = now;
    g_state.long_block_reported[tid] = 0;
    pthread_mutex_unlock(&g_dl_mutex);
}

/* Koşul değişkeni beklemesinden çıkıldığını ve mutex'in geri alındığını kaydeder */
void deadlock_on_buffer_ready(int tid, int buf_id) {
    if (tid < 0 || tid >= MAX_THREADS || buf_id < 0 || buf_id >= MAX_BUFFERS) {
        return;
    }
    pthread_mutex_lock(&g_dl_mutex);
    g_state.waiting_buf[tid]         = -1;
    g_state.buf_wait_reason[tid]     = BUF_WAIT_NONE;
    g_state.buf_wait_since[tid]      = 0.0;
    g_state.long_block_reported[tid] = 0;
    /* pthread_cond_wait dönüşünde mutex tekrar bu iş parçacığına aittir */
    g_state.mutex_owner[buf_id]      = tid;
    pthread_mutex_unlock(&g_dl_mutex);
}

/* ============================================================================
 * ANALİZ 1: MUTEX WAIT-FOR GRAPH + DFS DÖNGÜ TESPİTİ
 * ============================================================================ */

/* Mutex bekleme çizgesinde (Wait-for Graph) 3 renkli DFS ile kilitlenme döngüsü arar */
static void check_mutex_wait_for_graph(AppContext *ctx, const DeadlockSnapshot *snap, double now) {
    int n = ctx->cfg.num_threads;
    int color[MAX_THREADS];
    int path[MAX_THREADS];
    int path_pos[MAX_THREADS];

    memset(color, 0, sizeof(color));
    for (int i = 0; i < n; i++) {
        path_pos[i] = -1;
    }

    int cycle_found = 0;
    int cycle_nodes[MAX_THREADS];
    int cycle_len = 0;

    /*
     * Her düğümün (iş parçacığının) en fazla bir giden kenarı vardır:
     * tid --(Tampon b)--> owner(b)
     * 3 renkli DFS (0: ziyaret edilmedi, 1: aktif yolda, 2: tamamlandı) ile
     * geri kenar (back-edge) bulunarak kesin döngü çıkarılır.
     */
    for (int start = 0; start < n && !cycle_found; start++) {
        if (color[start] != 0) {
            continue;
        }

        int depth = 0;
        int cur = start;

        while (cur != -1 && color[cur] == 0) {
            color[cur] = 1;
            path[depth] = cur;
            path_pos[cur] = depth;
            depth++;

            int wbuf = snap->waiting_mutex[cur];
            int next = -1;
            if (wbuf >= 0 && wbuf < ctx->cfg.num_buffers) {
                int owner = snap->mutex_owner[wbuf];
                if (owner >= 0 && owner < n) {
                    next = owner;
                }
            }

            if (next != -1 && color[next] == 1) {
                /* Döngü yakalandı: path[path_pos[next] .. depth-1] */
                int cstart = path_pos[next];
                cycle_len = depth - cstart;
                for (int k = 0; k < cycle_len; k++) {
                    cycle_nodes[k] = path[cstart + k];
                }
                cycle_found = 1;
                break;
            }
            cur = next;
        }

        for (int k = 0; k < depth; k++) {
            color[path[k]] = 2;
            path_pos[path[k]] = -1;
        }
    }

    if (!cycle_found || cycle_len <= 0) {
        g_last_mutex_cycle[0] = '\0';
        return;
    }

    /* Döngüyü en küçük tid'den başlayacak şekilde kanonik sıraya getir */
    int min_idx = 0;
    for (int k = 1; k < cycle_len; k++) {
        if (cycle_nodes[k] < cycle_nodes[min_idx]) {
            min_idx = k;
        }
    }

    char chain[512];
    char sig[256];
    chain[0] = '\0';
    sig[0]   = '\0';
    size_t chain_off = 0;
    size_t sig_off   = 0;

    for (int k = 0; k < cycle_len; k++) {
        int tid = cycle_nodes[(min_idx + k) % cycle_len];
        int bid = snap->waiting_mutex[tid];
        const char *tname = ctx->cfg.threads[tid].name;
        const char *bname = (bid >= 0 && bid < ctx->cfg.num_buffers)
                                ? ctx->cfg.buffers[bid].name
                                : "?";

        chain_off += (size_t)snprintf(chain + chain_off,
                                      sizeof(chain) - chain_off,
                                      "%s -> Tampon %s -> ", tname, bname);
        sig_off   += (size_t)snprintf(sig + sig_off,
                                      sizeof(sig) - sig_off,
                                      "%d:%d;", tid, bid);
    }
    /* Döngüyü kapatan ilk düğümü sona ekle */
    int first_tid = cycle_nodes[min_idx];
    snprintf(chain + chain_off, sizeof(chain) - chain_off,
             "%s", ctx->cfg.threads[first_tid].name);

    /* Toplam mutex bekleyen iş parçacığı sayısını hesapla */
    int blocked_mutex_threads = 0;
    for (int i = 0; i < n; i++) {
        if (snap->waiting_mutex[i] != -1) {
            blocked_mutex_threads++;
        }
    }

    atomic_store(&g_mutex_deadlock_seen, 1);

    if (strcmp(sig, g_last_mutex_cycle) != 0) {
        /* Yeni bir benzersiz kilitlenme döngüsü tespit edildi */
        snprintf(g_last_mutex_cycle, sizeof(g_last_mutex_cycle), "%s", sig);
        g_last_mutex_cycle_log_ms = now;
        metrics_record_deadlock(&ctx->metrics);

        logger_log(LOG_KILITLENME,
                   "DEADLOCK TESPIT EDILDI (Wait-for Graph DFS)! Dongu: %s | Kilitli is parcacigi: %d/%d",
                   chain, blocked_mutex_threads, n);
    } else if ((now - g_last_mutex_cycle_log_ms) >= LOG_THROTTLE_MS) {
        g_last_mutex_cycle_log_ms = now;
        logger_log(LOG_KILITLENME,
                   "Kilitlenme devam ediyor -> %s (aktif bloke is parcacigi: %d/%d)",
                   chain, blocked_mutex_threads, n);
    }
}

/* ============================================================================
 * ANALİZ 2: TAMPON KAYNAKLI DÖNGÜSEL BAĞIMLILIK (DFS) VE ÇEKİŞME/BLOKE TESPİTİ
 * ============================================================================ */

/* Tampon düzeyinde döngüsel bağımlılık (DFS), kaynak çekişmesi ve uzun bloke analizi yapar */
static void check_buffer_dependencies_and_contention(AppContext *ctx,
                                                     const DeadlockSnapshot *snap,
                                                     double now) {
    int nb = ctx->cfg.num_buffers;
    int nt = ctx->cfg.num_threads;

    /*
     * Tampon bağımlılık grafı:
     * Bir hibrit iş parçacığı (in_buf -> T -> out_buf), out_buf dolu olduğu için
     * BUF_WAIT_FULL durumunda uzun süredir bekliyorsa in_buf'u boşaltamaz.
     * Bu nedenle in_buf -> out_buf yönlü bağımlılık kenarı eklenir.
     * Tamponlar arasında döngü oluşursa (ör. A -> B -> A) döngüsel tampon
     * kilitlenmesi tespit edilir.
     */
    int adj_witness[MAX_BUFFERS][MAX_BUFFERS];
    for (int i = 0; i < nb; i++) {
        for (int j = 0; j < nb; j++) {
            adj_witness[i][j] = -1;
        }
    }

    for (int t = 0; t < nt; t++) {
        const ThreadConfig *tc = &ctx->cfg.threads[t];
        if (tc->role == ROLE_HYBRID &&
            snap->waiting_buf[t] == tc->out_buf_idx &&
            snap->buf_wait_reason[t] == BUF_WAIT_FULL &&
            tc->in_buf_idx != tc->out_buf_idx &&
            (now - snap->buf_wait_since[t]) >= BUF_CYCLE_THRESHOLD) {
            adj_witness[tc->in_buf_idx][tc->out_buf_idx] = t;
        }
    }

    /* Tampon grafında DFS ile döngü kontrolü */
    int color[MAX_BUFFERS];
    int parent[MAX_BUFFERS];
    memset(color, 0, sizeof(color));
    for (int i = 0; i < nb; i++) {
        parent[i] = -1;
    }

    int buf_cycle_found = 0;
    int cyc_bufs[MAX_BUFFERS];
    int cyc_len = 0;

    for (int s = 0; s < nb && !buf_cycle_found; s++) {
        if (color[s] != 0) {
            continue;
        }
        /* Küçük tampon sayısı (<= 8) için yinelemeli DFS yığını */
        int stack_node[MAX_BUFFERS];
        int stack_next[MAX_BUFFERS];
        int top = 0;

        stack_node[top] = s;
        stack_next[top] = 0;
        color[s] = 1;
        top++;

        while (top > 0 && !buf_cycle_found) {
            int u = stack_node[top - 1];
            int v = stack_next[top - 1];

            if (v >= nb) {
                color[u] = 2;
                top--;
                continue;
            }
            stack_next[top - 1] = v + 1;

            if (adj_witness[u][v] == -1) {
                continue;
            }

            if (color[v] == 1) {
                /* Döngü bulundu: v .. u -> v */
                int tmp[MAX_BUFFERS];
                int len = 0;
                int cur = u;
                while (cur != v && cur != -1 && len < MAX_BUFFERS) {
                    tmp[len++] = cur;
                    cur = parent[cur];
                }
                tmp[len++] = v;
                for (int k = 0; k < len; k++) {
                    cyc_bufs[k] = tmp[len - 1 - k];
                }
                cyc_len = len;
                buf_cycle_found = 1;
            } else if (color[v] == 0) {
                parent[v] = u;
                color[v] = 1;
                stack_node[top] = v;
                stack_next[top] = 0;
                top++;
            }
        }
    }

    if (buf_cycle_found && cyc_len >= 2) {
        char chain[512];
        char sig[128];
        size_t coff = 0;
        size_t soff = 0;
        chain[0] = '\0';
        sig[0]   = '\0';

        for (int k = 0; k < cyc_len; k++) {
            int u = cyc_bufs[k];
            int v = cyc_bufs[(k + 1) % cyc_len];
            int wtid = adj_witness[u][v];
            const char *tname = (wtid >= 0) ? ctx->cfg.threads[wtid].name : "?";
            coff += (size_t)snprintf(chain + coff, sizeof(chain) - coff,
                                     "Tampon %s -(%s)-> ",
                                     ctx->cfg.buffers[u].name, tname);
            soff += (size_t)snprintf(sig + soff, sizeof(sig) - soff, "%d->", u);
        }
        snprintf(chain + coff, sizeof(chain) - coff,
                 "Tampon %s", ctx->cfg.buffers[cyc_bufs[0]].name);

        if (strcmp(sig, g_last_buf_cycle) != 0) {
            snprintf(g_last_buf_cycle, sizeof(g_last_buf_cycle), "%s", sig);
            g_last_buf_cycle_log_ms = now;
            metrics_record_deadlock(&ctx->metrics);
            logger_log(LOG_KILITLENME,
                       "TAMPON DONGUSEL BAGIMLILIK KILITLENMESI! Zincir: %s",
                       chain);
        } else if ((now - g_last_buf_cycle_log_ms) >= LOG_THROTTLE_MS) {
            g_last_buf_cycle_log_ms = now;
            logger_log(LOG_KILITLENME,
                       "Tampon dongusel bagimliligi suruyor -> %s", chain);
        }
    } else {
        g_last_buf_cycle[0] = '\0';
    }

    /* Kaynak çekişmesi: Aynı tamponu eşzamanlı bekleyen iş parçacığı sayısı */
    for (int b = 0; b < nb; b++) {
        int wait_m = 0;
        int wait_full = 0;
        int wait_empty = 0;

        for (int t = 0; t < nt; t++) {
            if (snap->waiting_mutex[t] == b) {
                wait_m++;
            }
            if (snap->waiting_buf[t] == b) {
                if (snap->buf_wait_reason[t] == BUF_WAIT_FULL) {
                    wait_full++;
                } else if (snap->buf_wait_reason[t] == BUF_WAIT_EMPTY) {
                    wait_empty++;
                }
            }
        }

        int total_waiting = wait_m + wait_full + wait_empty;
        if (total_waiting >= 2 && (now - g_last_contention_log_ms[b]) >= LOG_THROTTLE_MS) {
            g_last_contention_log_ms[b] = now;
            logger_log(LOG_CEKISME,
                       "Tampon %s uzerinde kaynak cekismesi: %d is parcacigi eszamanli bekliyor (mutex:%d, dolu:%d, bos:%d)",
                       ctx->cfg.buffers[b].name, total_waiting, wait_m, wait_full, wait_empty);
        }
    }

    /* Uzun süreli bloke tespiti */
    for (int t = 0; t < nt; t++) {
        if (snap->long_block_reported[t]) {
            continue;
        }
        if (snap->waiting_buf[t] != -1) {
            double dur = now - snap->buf_wait_since[t];
            if (dur >= LONG_BLOCK_THRESHOLD) {
                int b = snap->waiting_buf[t];
                const char *reason_str = (snap->buf_wait_reason[t] == BUF_WAIT_FULL)
                                             ? "tampon dolu"
                                             : "tampon bos";
                logger_log(LOG_CEKISME,
                           "Uzun sureli bloke: %s is parcacigi Tampon %s uzerinde %.1f ms'dir bekliyor (%s)",
                           ctx->cfg.threads[t].name, ctx->cfg.buffers[b].name, dur, reason_str);
                pthread_mutex_lock(&g_dl_mutex);
                if (g_state.waiting_buf[t] == b) {
                    g_state.long_block_reported[t] = 1;
                }
                pthread_mutex_unlock(&g_dl_mutex);
            }
        }
    }
}

/* ============================================================================
 * İZLEYİCİ (WATCHDOG) İŞ PARÇACIĞI
 * ============================================================================ */

/* Arka planda her 100 ms'de bir anlık görüntü alıp kilitlenme analizlerini çalıştırır */
static void *monitor_thread_func(void *arg) {
    (void)arg;

    logger_log(LOG_SISTEM,
               "Kilitlenme izleyici (watchdog) baslatildi (tarama araligi: %d ms).",
               MONITOR_INTERVAL_MS);

    while (atomic_load(&g_monitor_running) != 0) {
        ms_sleep(MONITOR_INTERVAL_MS);
        if (atomic_load(&g_monitor_running) == 0) {
            break;
        }

        DeadlockSnapshot snap;
        AppContext *ctx = NULL;

        /* Yaprak kilit altında yalnızca hızlı kopya al, hemen serbest bırak */
        pthread_mutex_lock(&g_dl_mutex);
        ctx = g_ctx;
        snap = g_state;
        pthread_mutex_unlock(&g_dl_mutex);

        if (ctx == NULL) {
            break;
        }

        metrics_record_check(&ctx->metrics);
        double now = get_monotonic_ms();

        check_mutex_wait_for_graph(ctx, &snap, now);
        check_buffer_dependencies_and_contention(ctx, &snap, now);
    }

    logger_log(LOG_SISTEM, "Kilitlenme izleyici (watchdog) durduruldu.");
    return NULL;
}

/* Arka plan kilitlenme izleyici (watchdog) iş parçacığını oluşturur */
int deadlock_start_monitor(void) {
    atomic_store(&g_monitor_running, 1);
    if (pthread_create(&g_monitor_thread, NULL, monitor_thread_func, NULL) != 0) {
        atomic_store(&g_monitor_running, 0);
        return -1;
    }
    g_monitor_started = 1;
    return 0;
}

/* İzleyici iş parçacığını durdurur ve sonlanmasını bekler */
void deadlock_stop_monitor(void) {
    if (!g_monitor_started) {
        return;
    }
    atomic_store(&g_monitor_running, 0);
    pthread_join(g_monitor_thread, NULL);
    g_monitor_started = 0;
}

/* Kapanış anında hâlâ bloke kalmış iş parçacıklarının bekleme sürelerini metriklere ekler */
int deadlock_finalize_blocked_times(AppContext *ctx, double cutoff_ms) {
    DeadlockSnapshot snap;

    pthread_mutex_lock(&g_dl_mutex);
    snap = g_state;
    pthread_mutex_unlock(&g_dl_mutex);

    int stuck_count = 0;
    for (int t = 0; t < ctx->cfg.num_threads; t++) {
        if (atomic_load(&ctx->thread_finished[t]) != 0) {
            continue;
        }
        stuck_count++;
        if (snap.waiting_mutex[t] != -1 && snap.mutex_wait_since[t] > 0.0) {
            double dur = cutoff_ms - snap.mutex_wait_since[t];
            if (dur > 0.0) {
                metrics_record_block(&ctx->metrics, t, dur);
            }
        } else if (snap.waiting_buf[t] != -1 && snap.buf_wait_since[t] > 0.0) {
            double dur = cutoff_ms - snap.buf_wait_since[t];
            if (dur > 0.0) {
                metrics_record_block(&ctx->metrics, t, dur);
            }
        }
    }

    return stuck_count;
}

/* Çalışma sırasında mutex tabanlı döngüsel kilitlenme yakalanıp yakalanmadığını döndürür */
int deadlock_has_mutex_deadlock(void) {
    return atomic_load(&g_mutex_deadlock_seen) != 0;
}
