/*
 * utils.h
 *
 * Ortak veri yapıları, yapılandırma ayrıştırıcısı (config parser),
 * sınırlı tampon (bounded buffer), iş parçacığı güvenli günlükleyici (logger),
 * zamanlama yardımcıları ve performans metrikleri bildirimleri.
 *
 * Sakarya Üniversitesi Bilgisayar Mühendisliği - İşletim Sistemleri (Grup 15)
 */

#ifndef UTILS_H
#define UTILS_H

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>

/* Sistem sınır sabitleri */
#define MAX_BUFFERS          8
#define MAX_THREADS          64
#define MAX_NAME_LEN         32
#define MAX_PATH_LEN         512
#define DEFAULT_INTERVAL_MS  10

/* İş parçacığı rolleri */
typedef enum {
    ROLE_PRODUCER = 0, /* Yalnızca tampona veri üreten (ör. P1>A) */
    ROLE_CONSUMER = 1, /* Yalnızca tampondan veri tüketen (ör. A>C1) */
    ROLE_HYBRID   = 2  /* Bir tampondan tüketip diğerine üreten (ör. B>C3>A) */
} ThreadRole;

/* Zorunlu 4 olay kategorisi + sistem/uyarı/hata log kategorileri */
typedef enum {
    LOG_URETIM = 0,     /* Öğe üretimi olayları */
    LOG_TUKETIM,        /* Öğe tüketimi olayları */
    LOG_SENKRON,        /* Kilit alma/bırakma ve koşul bekleme olayları */
    LOG_KILITLENME,     /* Kilitlenme (deadlock) tespit bildirimleri */
    LOG_CEKISME,        /* Kaynak çekişmesi ve uzun bloke bildirimleri */
    LOG_SISTEM,         /* Başlatma, durdurma ve genel sistem bilgileri */
    LOG_UYARI,          /* Yapılandırma veya çalışma zamanı uyarıları */
    LOG_HATA            /* Kritik hata mesajları */
} LogCategory;

/* Yapılandırma dosyasından okunan tampon tanımı */
typedef struct {
    char name[MAX_NAME_LEN];
    int  capacity;
} BufferConfig;

/* Yapılandırma dosyasından okunan iş parçacığı tanımı */
typedef struct {
    int        id;                  /* 0..num_threads-1 arası benzersiz indeks */
    char       name[MAX_NAME_LEN];  /* Örn. P1, C1, C3 */
    ThreadRole role;                /* Üretici, Tüketici veya Hibrit */
    int        in_buf_idx;          /* Girdi tamponu indeksi (üreticide -1) */
    int        out_buf_idx;         /* Çıktı tamponu indeksi (tüketicide -1) */
    int        interval_ms;         /* Üretim veya işlem süresi (milisaniye) */
    int        has_timing;          /* Süre satırının config içinde verilip verilmediği */
} ThreadConfig;

/* Uygulamanın tüm yapılandırma parametreleri */
typedef struct {
    BufferConfig buffers[MAX_BUFFERS];
    int          num_buffers;
    ThreadConfig threads[MAX_THREADS];
    int          num_threads;
    int          duration_sec;
    int          deadlock_mode;         /* 1 ise ters-sıralı kilitlenme modu etkin */
    char         log_path[MAX_PATH_LEN];/* Boş değilse loglar dosyaya da yazılır */
} AppConfig;

/*
 * Sınırlı Tampon (Bounded Buffer) - Dairesel Kuyruk
 * Her tamponun kendi mutex'i ve not_full / not_empty koşul değişkenleri vardır.
 */
typedef struct {
    int             id;
    char            name[MAX_NAME_LEN];
    int            *items;
    int             capacity;
    int             head;
    int             tail;
    int             count;
    int             waiting_producers;
    int             waiting_consumers;
    pthread_mutex_t mutex;
    pthread_cond_t  not_full;
    pthread_cond_t  not_empty;
} BoundedBuffer;

/* Performans ve senkronizasyon metrikleri */
typedef struct {
    pthread_mutex_t mutex;
    long long       total_produced;
    long long       total_consumed;
    double          total_wait_ms;      /* Tüm bekleme olaylarının toplam süresi (ms) */
    long long       wait_events;        /* Bekleme ölçümü yapılan toplam olay sayısı */
    double          total_block_ms;     /* İş parçacıklarının toplam bloke olma süresi (ms) */
    long long       block_events;       /* Bloke olma olay sayısı */
    double          thread_block_ms[MAX_THREADS]; /* İş parçacığı başına bloke süresi */
    long long       contention_count;   /* Kaynak çekişmesi (resource contention) sayısı */
    long long       deadlock_count;     /* Tespit edilen benzersiz kilitlenme sayısı */
    long long       deadlock_checks;    /* İzleyici tarafından yapılan tarama sayısı */
} Metrics;

/* Tüm bileşenlerin paylaştığı merkezi çalışma bağlamı */
typedef struct {
    AppConfig     cfg;
    BoundedBuffer buffers[MAX_BUFFERS];
    Metrics       metrics;
    atomic_int    running;
    atomic_int    next_item_id;
    atomic_int    thread_finished[MAX_THREADS];
    double        start_time_ms;
} AppContext;

/* İş parçacığı başlangıç argümanı */
typedef struct {
    AppContext   *ctx;
    ThreadConfig *tcfg;
} WorkerArg;

/* --- Zamanlama Yardımcıları --- */

/* Monotonik saat değerini milisaniye cinsinden döndürür (CLOCK_MONOTONIC) */
double get_monotonic_ms(void);

/* nanosleep() tabanlı milisaniye uyku fonksiyonu */
void ms_sleep(int ms);

/* Çalışma bayrağını dikkate alarak bölünmüş milisaniye uyku (hızlı kapanış için) */
void ms_sleep_ctx(int ms, AppContext *ctx);

/* --- İş Parçacığı Güvenli Günlükleyici (Logger) --- */

/* Logger'ı başlatır; log_path NULL veya boşsa yalnızca stdout'a yazar */
int logger_init(const char *log_path, double start_ms);

/* Zaman damgalı ve kategorili log satırı yazar */
void logger_log(LogCategory cat, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* Zaman damgasız düz metin yazar (özet tablosu için) */
void logger_raw(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

/* Çıktı tamponlarını diske ve terminale zorla aktarır */
void logger_flush(void);

/* Log dosyasını ve mutex'i temizler */
void logger_close(void);

/* --- Yapılandırma Ayrıştırıcısı (Config Parser) --- */

/* Yapılandırma dosyasını okur, doğrular ve AppConfig yapısını doldurur */
int parse_config_file(const char *filepath, AppConfig *cfg);

/* --- Sınırlı Tampon (Bounded Buffer) İşlemleri --- */

/* Tampon belleğini ve POSIX senkronizasyon nesnelerini ilklendirir */
int buffer_init(BoundedBuffer *buf, int id, const char *name, int capacity);

/* Tampon kaynaklarını serbest bırakır */
void buffer_destroy(BoundedBuffer *buf);

/* Kilit altındayken tampona öğe ekler (başarı: 0, doluysa: -1) */
int buffer_push_unlocked(BoundedBuffer *buf, int item);

/* Kilit altındayken tampondan öğe çeker ve siler (başarı: 0, boşsa: -1) */
int buffer_pop_unlocked(BoundedBuffer *buf, int *out_item);

/* --- Metrik İşlemleri --- */

/* Metrik yapısını sıfırlar ve koruma mutex'ini ilklendirir */
void metrics_init(Metrics *m);

/* Metrik koruma mutex'ini serbest bırakır */
void metrics_destroy(Metrics *m);

/* Üretilen öğe sayacını iş parçacığı güvenli biçimde artırır */
void metrics_record_produced(Metrics *m);

/* Tüketilen öğe sayacını iş parçacığı güvenli biçimde artırır */
void metrics_record_consumed(Metrics *m);

/* Mutex bekleme süresini ve olay sayacını kaydeder */
void metrics_record_wait(Metrics *m, int tid, double wait_ms);

/* Tampon/mutex bloke olma süresini iş parçacığı bazında kaydeder */
void metrics_record_block(Metrics *m, int tid, double block_ms);

/* Kaynak çekişmesi (resource contention) olayını kaydeder */
void metrics_record_contention(Metrics *m);

/* Tespit edilen benzersiz kilitlenme (deadlock) olayını kaydeder */
void metrics_record_deadlock(Metrics *m);

/* Kilitlenme izleyici tarama sayacını bir artırır */
void metrics_record_check(Metrics *m);

/* Program sonunda Türkçe PERFORMANS VE METRİK ÖZETİ tablosunu yazdırır */
void metrics_print_summary(AppContext *ctx, double elapsed_sec, int stuck_threads);

/* --- Çalışma Bağlamı Yardımcıları --- */

/* Uygulamanın hâlâ çalışma durumunda olup olmadığını atomik olarak sorgular */
int app_is_running(AppContext *ctx);

/* Tüm iş parçacıklarına güvenli durdurma işareti gönderir */
void app_stop(AppContext *ctx);

/* Benzersiz ardışık öğe kimliği (1, 2, 3, ...) üretir */
int app_next_item(AppContext *ctx);

#endif /* UTILS_H */
