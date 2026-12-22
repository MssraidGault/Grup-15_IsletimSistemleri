/*
 * main.c
 *
 * Çoklu İş Parçacıklı Üretici-Tüketici ve Kilitlenme Tespit Sistemi ana programı.
 * Komut satırı argümanlarını işler, yapılandırma dosyasını ayrıştırır,
 * tamponları, kilitlenme izleyiciyi ve üretici/tüketici/hibrit iş parçacıklarını
 * başlatır; süre dolduğunda donmadan güvenli çıkış yaparak performans özetini basar.
 *
 * Kullanım:
 *   ./app <config_yolu> [-t <saniye_override>] [-o <log_dosyasi>] [--deadlock]
 *
 * Sakarya Üniversitesi Bilgisayar Mühendisliği - İşletim Sistemleri (Grup 15)
 */

#define _POSIX_C_SOURCE 200809L

#include "common/utils.h"
#include "consumer.h"
#include "deadlock.h"
#include "producer.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* SIGINT/SIGTERM ile erken ama güvenli durdurma bayrağı */
static volatile sig_atomic_t g_signal_stop = 0;

/* SIGINT ve SIGTERM sinyalleri alındığında güvenli kapanış bayrağını yükseltir */
static void handle_signal(int sig) {
    (void)sig;
    g_signal_stop = 1;
}

/* Programın komut satırı kullanım kılavuzunu standart hata akışına yazdırır */
static void print_usage(const char *prog) {
    fprintf(stderr,
            "Kullanim:\n"
            "  %s <config_yolu> [-t <saniye>] [-o <log_dosyasi>] [--deadlock]\n\n"
            "Secenekler:\n"
            "  -t <saniye>       Yapilandirma dosyasindaki t: suresini gecici olarak ezer\n"
            "  -o <log_dosyasi>  Loglari hem terminale hem belirtilen dosyaya yazar\n"
            "  --deadlock        Yapay ters-sirali kilitlenme modunu etkinlestirir\n"
            "  -h, --help        Bu yardim metnini gosterir\n",
            prog);
}

/* Komut satırından alınan -t saniye değerini güvenli biçimde pozitif tam sayıya çevirir */
static int parse_positive_int(const char *s, int *out_val) {
    if (s == NULL || *s == '\0') {
        return -1;
    }
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v <= 0 || v > 86400L) {
        return -1;
    }
    *out_val = (int)v;
    return 0;
}

/* Yapılandırma özetini loglara yazar */
static void log_startup_banner(const AppContext *ctx, const char *config_path) {
    logger_log(LOG_SISTEM, "============================================================");
    logger_log(LOG_SISTEM, "Uretici-Tuketici & Kilitlenme Tespit Sistemi Baslatiliyor");
    logger_log(LOG_SISTEM, "Yapilandirma: %s | Sure: %d sn | Mod: %s",
               config_path,
               ctx->cfg.duration_sec,
               ctx->cfg.deadlock_mode ? "DEADLOCK" : "NORMAL");

    char buf_info[256];
    size_t off = 0;
    buf_info[0] = '\0';
    for (int b = 0; b < ctx->cfg.num_buffers; b++) {
        off += (size_t)snprintf(buf_info + off, sizeof(buf_info) - off,
                                "%s%s[%d]",
                                (b > 0) ? ", " : "",
                                ctx->cfg.buffers[b].name,
                                ctx->cfg.buffers[b].capacity);
    }
    logger_log(LOG_SISTEM, "Tamponlar (%d): %s", ctx->cfg.num_buffers, buf_info);
    logger_log(LOG_SISTEM, "Toplam Is Parcacigi: %d", ctx->cfg.num_threads);
    if (ctx->cfg.log_path[0] != '\0') {
        logger_log(LOG_SISTEM, "Log Dosyasi: %s", ctx->cfg.log_path);
    }
    logger_log(LOG_SISTEM, "============================================================");
}

/* Ana program giriş noktası: kurulum, iş parçacığı yönetimi ve güvenli kapanış */
int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    const char *config_path = NULL;
    int cli_duration_override = -1;
    int cli_deadlock_flag = 0;
    char cli_log_path[MAX_PATH_LEN];
    cli_log_path[0] = '\0';

    /* Komut satırı argümanlarını ayrıştır */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "-t") == 0) {
            if (i + 1 >= argc || parse_positive_int(argv[i + 1], &cli_duration_override) != 0) {
                fprintf(stderr, "[HATA] -t secenegi icin gecerli pozitif saniye degeri verilmelidir.\n");
                return 1;
            }
            i++;
        } else if (strcmp(argv[i], "-o") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                fprintf(stderr, "[HATA] -o secenegi icin gecerli bir dosya yolu verilmelidir.\n");
                return 1;
            }
            snprintf(cli_log_path, sizeof(cli_log_path), "%s", argv[i + 1]);
            i++;
        } else if (strcmp(argv[i], "--deadlock") == 0) {
            cli_deadlock_flag = 1;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "[HATA] Bilinmeyen secenek: '%s'\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        } else if (config_path == NULL) {
            config_path = argv[i];
        } else {
            fprintf(stderr, "[HATA] Fazla konumsal arguman: '%s'\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    if (config_path == NULL) {
        fprintf(stderr, "[HATA] Bir yapilandirma dosyasi yolu belirtilmelidir.\n");
        print_usage(argv[0]);
        return 1;
    }

    /* Merkezi çalışma bağlamını ilklendir */
    AppContext ctx;
    memset(&ctx, 0, sizeof(ctx));

    if (parse_config_file(config_path, &ctx.cfg) != 0) {
        return 1;
    }

    /* Komut satırı geçersiz kılmalarını (override) uygula */
    if (cli_duration_override > 0) {
        ctx.cfg.duration_sec = cli_duration_override;
    }
    if (cli_deadlock_flag) {
        ctx.cfg.deadlock_mode = 1;
    }
    if (cli_log_path[0] != '\0') {
        snprintf(ctx.cfg.log_path, sizeof(ctx.cfg.log_path), "%s", cli_log_path);
    }

    if (ctx.cfg.duration_sec <= 0) {
        fprintf(stderr, "[HATA] Gecerli bir calisma suresi (t:<saniye> veya -t <saniye>) belirtilmelidir.\n");
        return 1;
    }

    /* Sinyal yakalayıcıları kur */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    ctx.start_time_ms = get_monotonic_ms();
    atomic_store(&ctx.running, 1);
    atomic_store(&ctx.next_item_id, 0);
    for (int i = 0; i < MAX_THREADS; i++) {
        atomic_store(&ctx.thread_finished[i], 0);
    }

    /* Logger'ı başlat */
    if (logger_init(ctx.cfg.log_path, ctx.start_time_ms) != 0) {
        return 1;
    }

    log_startup_banner(&ctx, config_path);

    if (ctx.cfg.deadlock_mode && ctx.cfg.num_buffers < 2) {
        logger_log(LOG_UYARI,
                   "Deadlock modu etkin ancak en az 2 tampon tanimli degil; normal modda calisilacak.");
    }

    /* Metrikleri ve tamponları ilklendir */
    metrics_init(&ctx.metrics);

    for (int b = 0; b < ctx.cfg.num_buffers; b++) {
        if (buffer_init(&ctx.buffers[b], b,
                        ctx.cfg.buffers[b].name,
                        ctx.cfg.buffers[b].capacity) != 0) {
            logger_log(LOG_HATA, "Tampon '%s' olusturulamadi.", ctx.cfg.buffers[b].name);
            for (int k = 0; k < b; k++) {
                buffer_destroy(&ctx.buffers[k]);
            }
            metrics_destroy(&ctx.metrics);
            logger_close();
            return 1;
        }
    }

    /* Kilitlenme izleyici modülünü başlat */
    if (deadlock_init(&ctx) != 0 || deadlock_start_monitor() != 0) {
        logger_log(LOG_HATA, "Kilitlenme izleme modulu baslatilamadi.");
        for (int b = 0; b < ctx.cfg.num_buffers; b++) {
            buffer_destroy(&ctx.buffers[b]);
        }
        metrics_destroy(&ctx.metrics);
        logger_close();
        return 1;
    }

    /* İş parçacıklarını oluştur ve başlat */
    pthread_t threads[MAX_THREADS];
    WorkerArg args[MAX_THREADS];
    int created_count = 0;

    for (int i = 0; i < ctx.cfg.num_threads; i++) {
        args[i].ctx  = &ctx;
        args[i].tcfg = &ctx.cfg.threads[i];

        void *(*entry)(void *) = (ctx.cfg.threads[i].role == ROLE_PRODUCER)
                                     ? producer_thread_func
                                     : consumer_thread_func;

        if (pthread_create(&threads[i], NULL, entry, &args[i]) != 0) {
            logger_log(LOG_HATA, "Is parcacigi olusturulamadi: %s", ctx.cfg.threads[i].name);
            app_stop(&ctx);
            break;
        }
        created_count++;
    }

    /* Belirlenen süre dolana kadar bekle (sinyal gelirse erken çık) */
    double deadline_ms = ctx.start_time_ms + (double)ctx.cfg.duration_sec * 1000.0;
    while (!g_signal_stop && app_is_running(&ctx) && get_monotonic_ms() < deadline_ms) {
        ms_sleep(50);
    }

    double end_time_ms = get_monotonic_ms();
    double elapsed_sec = (end_time_ms - ctx.start_time_ms) / 1000.0;

    if (g_signal_stop) {
        logger_log(LOG_SISTEM, "Kesme sinyali alindi; guvenli kapanis baslatiliyor...");
    } else {
        logger_log(LOG_SISTEM, "Calisma suresi doldu (%.2f sn); guvenli kapanis baslatiliyor...",
                   elapsed_sec);
    }

    /* 1. Tüm iş parçacıklarına durma işareti gönder */
    app_stop(&ctx);

    /*
     * 2. Tüm koşul değişkenlerine broadcast gönder.
     * KRİTİK: Eğer bir tampon mutex'i kilitlenme (deadlock) nedeniyle takılıysa
     * main() burada pthread_mutex_lock çağırırsa kendisi de donar!
     * Bu yüzden pthread_mutex_trylock kullanılır; kilit alınamasa bile POSIX
     * standardına uygun olarak broadcast gönderilerek bekleyen diğer iş parçacıkları
     * uyandırılır.
     */
    for (int b = 0; b < ctx.cfg.num_buffers; b++) {
        if (pthread_mutex_trylock(&ctx.buffers[b].mutex) == 0) {
            pthread_cond_broadcast(&ctx.buffers[b].not_full);
            pthread_cond_broadcast(&ctx.buffers[b].not_empty);
            pthread_mutex_unlock(&ctx.buffers[b].mutex);
        } else {
            pthread_cond_broadcast(&ctx.buffers[b].not_full);
            pthread_cond_broadcast(&ctx.buffers[b].not_empty);
        }
    }

    /* 3. Kilitlenme izleyici iş parçacığını durdur ve join et */
    deadlock_stop_monitor();

    /*
     * 4. İş parçacıklarının kendilerini temizleyip çıkması için sınırlı süre bekle.
     * Gerçek bir mutex kilitlenmesinde (Deney 3) takılı kalan iş parçacıkları
     * üzerinde pthread_join çağrılmaz; böylece program asla sonsuza kadar donmaz.
     */
    for (int attempt = 0; attempt < 30; attempt++) {
        int all_done = 1;
        for (int i = 0; i < created_count; i++) {
            if (atomic_load(&ctx.thread_finished[i]) == 0) {
                all_done = 0;
                break;
            }
        }
        if (all_done) {
            break;
        }
        if (attempt == 5 || attempt == 15) {
            for (int b = 0; b < ctx.cfg.num_buffers; b++) {
                pthread_cond_broadcast(&ctx.buffers[b].not_full);
                pthread_cond_broadcast(&ctx.buffers[b].not_empty);
            }
        }
        ms_sleep(20);
    }

    /* Hâlâ bloke/kilitli kalan iş parçacıklarının bloke sürelerini metriklere ekle */
    int stuck_threads = deadlock_finalize_blocked_times(&ctx, end_time_ms);

    for (int i = 0; i < created_count; i++) {
        if (atomic_load(&ctx.thread_finished[i]) != 0) {
            pthread_join(threads[i], NULL);
        } else {
            logger_log(LOG_SISTEM,
                       "%s is parcacigi kilitlenme (deadlock) nedeniyle sonlanamadi; zorunlu guvenli cikis icin ayriliyor.",
                       ctx.cfg.threads[i].name);
            pthread_detach(threads[i]);
        }
    }

    /* 5. Performans ve metrik özetini eksiksiz yazdır ve tamponları diske aktar */
    metrics_print_summary(&ctx, elapsed_sec, stuck_threads);
    logger_close();

    /*
     * Kilitli kalan iş parçacığı yoksa tüm POSIX senkronizasyon kaynaklarını
     * ve dinamik bellekleri temizle. Kilitli kalan iş parçacıkları varsa hâlâ
     * aktif mutex üzerinde beklediklerinden bellek/mutex yok etme adımı atlanır
     * ve süreç temiz biçimde 0 çıkış koduyla sonlandırılır.
     */
    if (stuck_threads == 0) {
        deadlock_destroy();
        for (int b = 0; b < ctx.cfg.num_buffers; b++) {
            buffer_destroy(&ctx.buffers[b]);
        }
        metrics_destroy(&ctx.metrics);
    }

    return 0;
}
