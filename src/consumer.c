/*
 * consumer.c
 *
 * Saf tüketici (ör. A>C1) ve hibrit tüketici-üretici (ör. B>C3>A, A>C1>B)
 * iş parçacığı uygulaması:
 * - Saf tüketici: Girdi tamponu boşsa pthread_cond_wait(not_empty) ile bekler,
 *   öğeyi çekip siler ve işlem süresini ms_sleep ile simüle eder.
 * - Hibrit: Girdi tamponundan öğeyi çeker, ms_sleep ile işler, ardından çıktı
 *   tamponuna ekler (çıktı doluysa not_full üzerinde bekler).
 * - Yapay kilitlenme modunda (mode:deadlock / --deadlock) A'ya bağlı tüketiciler
 *   A->B, B'ye bağlı tüketiciler B->A sırasıyla kilit alarak ters-sıralı
 *   kilitlenme (circular wait) senaryosuna katılır.
 *
 * Sakarya Üniversitesi Bilgisayar Mühendisliği - İşletim Sistemleri (Grup 15)
 */

#define _POSIX_C_SOURCE 200809L

#include "consumer.h"
#include "deadlock.h"

#include <pthread.h>

/* Tampon mutex'ini çekişme ve kilitlenme kancalarıyla birlikte alır */
static double lock_buffer_tracked(AppContext *ctx, const ThreadConfig *tcfg, BoundedBuffer *buf) {
    double wait_ms = 0.0;
    if (pthread_mutex_trylock(&buf->mutex) != 0) {
        double t0 = get_monotonic_ms();
        metrics_record_contention(&ctx->metrics);
        deadlock_on_wait(tcfg->id, buf->id);
        pthread_mutex_lock(&buf->mutex);
        wait_ms = get_monotonic_ms() - t0;
    }
    deadlock_on_acquire(tcfg->id, buf->id);
    metrics_record_wait(&ctx->metrics, tcfg->id, wait_ms);
    logger_log(LOG_SENKRON, "%s -> Tampon %s kilidi alindi (bekleme: %.2f ms)",
               tcfg->name, buf->name, wait_ms);
    return wait_ms;
}

/* Tampon mutex'ini kilitlenme kancasıyla serbest bırakır */
static void unlock_buffer_tracked(const ThreadConfig *tcfg, BoundedBuffer *buf) {
    deadlock_on_release(tcfg->id, buf->id);
    pthread_mutex_unlock(&buf->mutex);
    logger_log(LOG_SENKRON, "%s -> Tampon %s kilidi birakildi",
               tcfg->name, buf->name);
}

/* Girdi tamponundan bir öğe tüketir; kapanış nedeniyle alınamazsa -1 döner */
static int consume_one_item(AppContext *ctx, const ThreadConfig *tcfg,
                            BoundedBuffer *in_buf, int *out_item) {
    lock_buffer_tracked(ctx, tcfg, in_buf);

    while (in_buf->count <= 0 && app_is_running(ctx)) {
        if (in_buf->waiting_consumers > 0 || in_buf->waiting_producers > 0) {
            metrics_record_contention(&ctx->metrics);
        }
        in_buf->waiting_consumers++;
        logger_log(LOG_SENKRON,
                   "%s -> Tampon %s bos (0/%d), not_empty kosulu bekleniyor",
                   tcfg->name, in_buf->name, in_buf->capacity);

        double b0 = get_monotonic_ms();
        deadlock_on_buffer_wait(tcfg->id, in_buf->id, BUF_WAIT_EMPTY);
        pthread_cond_wait(&in_buf->not_empty, &in_buf->mutex);
        deadlock_on_buffer_ready(tcfg->id, in_buf->id);
        double block_ms = get_monotonic_ms() - b0;

        in_buf->waiting_consumers--;
        metrics_record_block(&ctx->metrics, tcfg->id, block_ms);
    }

    if (!app_is_running(ctx)) {
        unlock_buffer_tracked(tcfg, in_buf);
        return -1;
    }

    int item = 0;
    int rc = buffer_pop_unlocked(in_buf, &item);
    if (rc == 0) {
        metrics_record_consumed(&ctx->metrics);
        logger_log(LOG_TUKETIM,
                   "%s <- Tampon %s icinden oge=%d tuketildi (doluluk: %d/%d)",
                   tcfg->name, in_buf->name, item, in_buf->count, in_buf->capacity);
        pthread_cond_signal(&in_buf->not_full);
        *out_item = item;
    }

    unlock_buffer_tracked(tcfg, in_buf);
    return rc;
}

/* Çıktı tamponuna bir öğe ekler (hibrit iş parçacıkları için) */
static int produce_one_item(AppContext *ctx, const ThreadConfig *tcfg,
                            BoundedBuffer *out_buf, int item) {
    lock_buffer_tracked(ctx, tcfg, out_buf);

    while (out_buf->count >= out_buf->capacity && app_is_running(ctx)) {
        if (out_buf->waiting_producers > 0 || out_buf->waiting_consumers > 0) {
            metrics_record_contention(&ctx->metrics);
        }
        out_buf->waiting_producers++;
        logger_log(LOG_SENKRON,
                   "%s -> Tampon %s dolu (%d/%d), not_full kosulu bekleniyor",
                   tcfg->name, out_buf->name, out_buf->count, out_buf->capacity);

        double b0 = get_monotonic_ms();
        deadlock_on_buffer_wait(tcfg->id, out_buf->id, BUF_WAIT_FULL);
        pthread_cond_wait(&out_buf->not_full, &out_buf->mutex);
        deadlock_on_buffer_ready(tcfg->id, out_buf->id);
        double block_ms = get_monotonic_ms() - b0;

        out_buf->waiting_producers--;
        metrics_record_block(&ctx->metrics, tcfg->id, block_ms);
    }

    if (!app_is_running(ctx)) {
        unlock_buffer_tracked(tcfg, out_buf);
        return -1;
    }

    int rc = buffer_push_unlocked(out_buf, item);
    if (rc == 0) {
        metrics_record_produced(&ctx->metrics);
        logger_log(LOG_URETIM,
                   "%s -> Tampon %s icine oge=%d aktarildi [hibrit] (doluluk: %d/%d)",
                   tcfg->name, out_buf->name, item, out_buf->count, out_buf->capacity);
        pthread_cond_signal(&out_buf->not_empty);
    }

    unlock_buffer_tracked(tcfg, out_buf);
    return rc;
}

/* Saf tüketici döngüsü (ör. A>C1) */
static void run_pure_consumer(AppContext *ctx, const ThreadConfig *tcfg) {
    BoundedBuffer *in_buf = &ctx->buffers[tcfg->in_buf_idx];

    while (app_is_running(ctx)) {
        int item = 0;
        if (consume_one_item(ctx, tcfg, in_buf, &item) != 0) {
            break;
        }
        /* Öğe işleme süresi simülasyonu */
        ms_sleep_ctx(tcfg->interval_ms, ctx);
    }
}

/* Hibrit tüketici-üretici döngüsü (ör. B>C3>A veya A>C1>B) */
static void run_hybrid_consumer(AppContext *ctx, const ThreadConfig *tcfg) {
    BoundedBuffer *in_buf  = &ctx->buffers[tcfg->in_buf_idx];
    BoundedBuffer *out_buf = &ctx->buffers[tcfg->out_buf_idx];

    while (app_is_running(ctx)) {
        int item = 0;
        if (consume_one_item(ctx, tcfg, in_buf, &item) != 0) {
            break;
        }

        /* İşleme süresi simülasyonu */
        ms_sleep_ctx(tcfg->interval_ms, ctx);
        if (!app_is_running(ctx)) {
            break;
        }

        /* İşlenen öğeyi hedef tampona aktar */
        if (produce_one_item(ctx, tcfg, out_buf, item) != 0) {
            break;
        }
    }
}

/*
 * Deney 3 Yapay Kilitlenme Modu:
 * Tüketici kendi birincil tamponunun kilidini alır, kısa bir süre tutar,
 * ardından diğer tamponun kilidini ister. Böylece A->B ve B->A sıralamasıyla
 * çalışan iş parçacıkları arasında gerçek bir mutex kilitlenmesi oluşur.
 */
static void run_deadlock_consumer(AppContext *ctx, const ThreadConfig *tcfg) {
    int idx1 = tcfg->in_buf_idx;
    int idx2 = (tcfg->role == ROLE_HYBRID && tcfg->out_buf_idx != idx1)
                   ? tcfg->out_buf_idx
                   : ((idx1 + 1) % ctx->cfg.num_buffers);
    BoundedBuffer *b1 = &ctx->buffers[idx1];
    BoundedBuffer *b2 = &ctx->buffers[idx2];

    while (app_is_running(ctx)) {
        ms_sleep_ctx(tcfg->interval_ms, ctx);
        if (!app_is_running(ctx)) {
            break;
        }

        lock_buffer_tracked(ctx, tcfg, b1);

        /* Ters sıralı kilit alımını tetiklemek için kısa tutma penceresi */
        ms_sleep_ctx(5, ctx);
        if (!app_is_running(ctx)) {
            unlock_buffer_tracked(tcfg, b1);
            break;
        }

        lock_buffer_tracked(ctx, tcfg, b2);

        if (app_is_running(ctx) && b1->count > 0) {
            int item = 0;
            if (buffer_pop_unlocked(b1, &item) == 0) {
                metrics_record_consumed(&ctx->metrics);
                logger_log(LOG_TUKETIM,
                           "%s <- Tampon %s icinden oge=%d tuketildi [deadlock modu] (doluluk: %d/%d)",
                           tcfg->name, b1->name, item, b1->count, b1->capacity);
                pthread_cond_signal(&b1->not_full);
            }
        }

        unlock_buffer_tracked(tcfg, b2);
        unlock_buffer_tracked(tcfg, b1);
    }
}

/* Tüketici ve hibrit iş parçacığı giriş fonksiyonu; rol ve moda göre döngü seçer */
void *consumer_thread_func(void *arg) {
    WorkerArg *warg = (WorkerArg *)arg;
    AppContext *ctx = warg->ctx;
    const ThreadConfig *tcfg = warg->tcfg;

    if (tcfg->role == ROLE_HYBRID) {
        logger_log(LOG_SISTEM,
                   "Hibrit %s baslatildi (girdi: Tampon %s -> cikti: Tampon %s, islem: %d ms)",
                   tcfg->name,
                   ctx->cfg.buffers[tcfg->in_buf_idx].name,
                   ctx->cfg.buffers[tcfg->out_buf_idx].name,
                   tcfg->interval_ms);
    } else {
        logger_log(LOG_SISTEM,
                   "Tuketici %s baslatildi (kaynak: Tampon %s, islem: %d ms)",
                   tcfg->name, ctx->cfg.buffers[tcfg->in_buf_idx].name, tcfg->interval_ms);
    }

    if (ctx->cfg.deadlock_mode && ctx->cfg.num_buffers >= 2) {
        run_deadlock_consumer(ctx, tcfg);
    } else if (tcfg->role == ROLE_HYBRID) {
        run_hybrid_consumer(ctx, tcfg);
    } else {
        run_pure_consumer(ctx, tcfg);
    }

    logger_log(LOG_SISTEM, "%s sonlandi.", tcfg->name);
    atomic_store(&ctx->thread_finished[tcfg->id], 1);
    return NULL;
}
