/*
 * producer.c
 *
 * Üretici iş parçacığı uygulaması:
 * - Normal modda belirtilen ms aralığında tamsayı öğeler üretir, hedef tampon
 *   doluysa pthread_cond_wait(not_full) ile bloke olur ve bekleme süresini
 *   CLOCK_MONOTONIC ile ölçer.
 * - Yapay kilitlenme modunda (mode:deadlock / --deadlock) iki tampon mutex'ini
 *   birincil -> ikincil sırasıyla alır; A'ya bağlı iş parçacıkları A->B,
 *   B'ye bağlı iş parçacıkları B->A sırasını izlediğinden gerçek bir döngüsel
 *   bekleme (circular wait) kilitlenmesi oluşur.
 *
 * Sakarya Üniversitesi Bilgisayar Mühendisliği - İşletim Sistemleri (Grup 15)
 */

#define _POSIX_C_SOURCE 200809L

#include "producer.h"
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

/* Normal üretici döngüsü */
static void run_normal_producer(AppContext *ctx, const ThreadConfig *tcfg) {
    BoundedBuffer *buf = &ctx->buffers[tcfg->out_buf_idx];

    while (app_is_running(ctx)) {
        /* Üretim aralığı simülasyonu (nanosleep tabanlı ms_sleep) */
        ms_sleep_ctx(tcfg->interval_ms, ctx);
        if (!app_is_running(ctx)) {
            break;
        }

        int item = app_next_item(ctx);
        lock_buffer_tracked(ctx, tcfg, buf);

        /* Tampon doluysa yer açılana kadar bekle */
        while (buf->count >= buf->capacity && app_is_running(ctx)) {
            if (buf->waiting_producers > 0 || buf->waiting_consumers > 0) {
                metrics_record_contention(&ctx->metrics);
            }
            buf->waiting_producers++;
            logger_log(LOG_SENKRON,
                       "%s -> Tampon %s dolu (%d/%d), not_full kosulu bekleniyor",
                       tcfg->name, buf->name, buf->count, buf->capacity);

            double b0 = get_monotonic_ms();
            deadlock_on_buffer_wait(tcfg->id, buf->id, BUF_WAIT_FULL);
            pthread_cond_wait(&buf->not_full, &buf->mutex);
            deadlock_on_buffer_ready(tcfg->id, buf->id);
            double block_ms = get_monotonic_ms() - b0;

            buf->waiting_producers--;
            metrics_record_block(&ctx->metrics, tcfg->id, block_ms);
        }

        if (!app_is_running(ctx)) {
            unlock_buffer_tracked(tcfg, buf);
            break;
        }

        if (buffer_push_unlocked(buf, item) == 0) {
            metrics_record_produced(&ctx->metrics);
            logger_log(LOG_URETIM,
                       "%s -> Tampon %s icine oge=%d eklendi (doluluk: %d/%d)",
                       tcfg->name, buf->name, item, buf->count, buf->capacity);
            pthread_cond_signal(&buf->not_empty);
        }

        unlock_buffer_tracked(tcfg, buf);
    }
}

/*
 * Deney 3 Yapay Kilitlenme Modu:
 * Birincil tampon kilidini aldıktan sonra kısa bir gecikme ile ikincil tampon
 * kilidini ister. A'ya bağlı üreticiler (A -> B), B'ye bağlı üreticiler (B -> A)
 * sırasıyla kilit aldığından gerçek bir ters-sıralı kilitlenme oluşur.
 */
static void run_deadlock_producer(AppContext *ctx, const ThreadConfig *tcfg) {
    int idx1 = tcfg->out_buf_idx;
    int idx2 = (idx1 + 1) % ctx->cfg.num_buffers;
    BoundedBuffer *b1 = &ctx->buffers[idx1];
    BoundedBuffer *b2 = &ctx->buffers[idx2];

    while (app_is_running(ctx)) {
        ms_sleep_ctx(tcfg->interval_ms, ctx);
        if (!app_is_running(ctx)) {
            break;
        }

        int item = app_next_item(ctx);

        /* Önce birincil tampon kilidini al */
        lock_buffer_tracked(ctx, tcfg, b1);

        /* Ters sıralı iş parçacıklarının çakışması için kısa tutma penceresi */
        ms_sleep_ctx(5, ctx);
        if (!app_is_running(ctx)) {
            unlock_buffer_tracked(tcfg, b1);
            break;
        }

        /* Ardından ikincil tampon kilidini iste (circular wait noktası) */
        lock_buffer_tracked(ctx, tcfg, b2);

        if (app_is_running(ctx) && b1->count < b1->capacity) {
            if (buffer_push_unlocked(b1, item) == 0) {
                metrics_record_produced(&ctx->metrics);
                logger_log(LOG_URETIM,
                           "%s -> Tampon %s icine oge=%d eklendi [deadlock modu] (doluluk: %d/%d)",
                           tcfg->name, b1->name, item, b1->count, b1->capacity);
                pthread_cond_signal(&b1->not_empty);
            }
        }

        unlock_buffer_tracked(tcfg, b2);
        unlock_buffer_tracked(tcfg, b1);
    }
}

/* Üretici iş parçacığı giriş fonksiyonu; aktif moda göre ilgili döngüyü çalıştırır */
void *producer_thread_func(void *arg) {
    WorkerArg *warg = (WorkerArg *)arg;
    AppContext *ctx = warg->ctx;
    const ThreadConfig *tcfg = warg->tcfg;

    logger_log(LOG_SISTEM,
               "Uretici %s baslatildi (hedef: Tampon %s, aralik: %d ms)",
               tcfg->name, ctx->cfg.buffers[tcfg->out_buf_idx].name, tcfg->interval_ms);

    if (ctx->cfg.deadlock_mode && ctx->cfg.num_buffers >= 2) {
        run_deadlock_producer(ctx, tcfg);
    } else {
        run_normal_producer(ctx, tcfg);
    }

    logger_log(LOG_SISTEM, "Uretici %s sonlandi.", tcfg->name);
    atomic_store(&ctx->thread_finished[tcfg->id], 1);
    return NULL;
}
