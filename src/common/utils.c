/*
 * utils.c
 *
 * Yapılandırma dosyası ayrıştırıcısı, dairesel kuyruk tabanlı sınırlı tampon,
 * nanosleep tabanlı zamanlama, iş parçacığı güvenli logger ve performans
 * metrik hesaplamaları.
 *
 * Sakarya Üniversitesi Bilgisayar Mühendisliği - İşletim Sistemleri (Grup 15)
 */

#define _POSIX_C_SOURCE 200809L

#include "utils.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

/* --- Logger İç Durumu --- */
static pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;
static FILE           *g_log_file  = NULL;
static double          g_log_start_ms = 0.0;

/* ============================================================================
 * ZAMANLAMA YARDIMCILARI
 * ============================================================================ */

/* Sistem saat değişimlerinden etkilenmeyen monotonik zaman damgasını (ms) döndürür */
double get_monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

/*
 * Neden sleep() yerine nanosleep() kullanıldı?
 * Proje yönergesinde sleep() ifadesi geçmekle birlikte, yapılandırma dosyalarındaki
 * üretim/tüketim aralıkları milisaniye (ör. 2 ms, 10 ms, 50 ms) cinsindendir.
 * POSIX sleep() yalnızca tam saniye çözünürlüğü sunduğundan milisaniye düzeyindeki
 * gecikmeleri hassas biçimde simüle edemez. Bu nedenle POSIX uyumlu ve sinyal
 * kesintilerine (EINTR) dayanıklı nanosleep() tabanlı ms_sleep() sarmalayıcısı
 * tercih edilmiştir.
 */
void ms_sleep(int ms) {
    if (ms <= 0) {
        return;
    }

    struct timespec req;
    struct timespec rem;
    req.tv_sec  = ms / 1000;
    req.tv_nsec = (long)(ms % 1000) * 1000000L;

    while (nanosleep(&req, &rem) == -1 && errno == EINTR) {
        req = rem;
    }
}

/* Uzun uykuları 50 ms dilimlere bölerek kapanış sinyaline hızlı yanıt verilmesini sağlar */
void ms_sleep_ctx(int ms, AppContext *ctx) {
    if (ms <= 0) {
        return;
    }

    int remaining = ms;
    while (remaining > 0 && app_is_running(ctx)) {
        int chunk = (remaining > 50) ? 50 : remaining;
        ms_sleep(chunk);
        remaining -= chunk;
    }
}

/* ============================================================================
 * İŞ PARÇACIĞI GÜVENLİ GÜNLÜKLEYİCİ (LOGGER)
 * ============================================================================ */

/* Log kategorisini okunabilir Türkçe etiket dizgesine çevirir */
static const char *log_category_str(LogCategory cat) {
    switch (cat) {
        case LOG_URETIM:     return "URETIM";
        case LOG_TUKETIM:    return "TUKETIM";
        case LOG_SENKRON:    return "SENKRON";
        case LOG_KILITLENME: return "KILITLENME";
        case LOG_CEKISME:    return "CEKISME";
        case LOG_SISTEM:     return "SISTEM";
        case LOG_UYARI:      return "UYARI";
        case LOG_HATA:       return "HATA";
        default:             return "BILGI";
    }
}

/* Logger başlangıç zamanını ayarlar ve istenirse çıktı log dosyasını açar */
int logger_init(const char *log_path, double start_ms) {
    pthread_mutex_lock(&g_log_mutex);
    g_log_start_ms = start_ms;
    g_log_file = NULL;

    if (log_path != NULL && log_path[0] != '\0') {
        g_log_file = fopen(log_path, "w");
        if (g_log_file == NULL) {
            pthread_mutex_unlock(&g_log_mutex);
            fprintf(stderr, "[HATA] Log dosyasi acilamadi: '%s' (%s)\n",
                    log_path, strerror(errno));
            return -1;
        }
    }

    pthread_mutex_unlock(&g_log_mutex);
    return 0;
}

/* Milisaniye zaman damgalı, kategorili ve mutex korumalı log satırı yazar */
void logger_log(LogCategory cat, const char *fmt, ...) {
    char msg_buf[1024];
    va_list args;

    va_start(args, fmt);
    vsnprintf(msg_buf, sizeof(msg_buf), fmt, args);
    va_end(args);

    double elapsed = get_monotonic_ms() - g_log_start_ms;
    if (elapsed < 0.0) {
        elapsed = 0.0;
    }

    const char *cat_name = log_category_str(cat);

    /* log_mutex yaprak (leaf) kilittir; içinde başka hiçbir kilit alınmaz */
    pthread_mutex_lock(&g_log_mutex);
    fprintf(stdout, "[%8.2f ms] [%-10s] %s\n", elapsed, cat_name, msg_buf);
    if (g_log_file != NULL) {
        fprintf(g_log_file, "[%8.2f ms] [%-10s] %s\n", elapsed, cat_name, msg_buf);
    }

    /* Kritik olaylarda hemen diske aktar */
    if (cat == LOG_KILITLENME || cat == LOG_HATA || cat == LOG_SISTEM) {
        fflush(stdout);
        if (g_log_file != NULL) {
            fflush(g_log_file);
        }
    }
    pthread_mutex_unlock(&g_log_mutex);
}

/* Özet tablosu gibi çok satırlı blokları zaman damgasız ve güvenli biçimde yazar */
void logger_raw(const char *fmt, ...) {
    char msg_buf[1024];
    va_list args;

    va_start(args, fmt);
    vsnprintf(msg_buf, sizeof(msg_buf), fmt, args);
    va_end(args);

    pthread_mutex_lock(&g_log_mutex);
    fputs(msg_buf, stdout);
    if (g_log_file != NULL) {
        fputs(msg_buf, g_log_file);
    }
    pthread_mutex_unlock(&g_log_mutex);
}

/* Standart çıktı ve log dosyası tamponlarını anında boşaltır */
void logger_flush(void) {
    pthread_mutex_lock(&g_log_mutex);
    fflush(stdout);
    if (g_log_file != NULL) {
        fflush(g_log_file);
    }
    pthread_mutex_unlock(&g_log_mutex);
}

/* Tüm çıktıları boşaltır ve açık log dosyasını güvenli biçimde kapatır */
void logger_close(void) {
    pthread_mutex_lock(&g_log_mutex);
    fflush(stdout);
    if (g_log_file != NULL) {
        fflush(g_log_file);
        fclose(g_log_file);
        g_log_file = NULL;
    }
    pthread_mutex_unlock(&g_log_mutex);
}

/* ============================================================================
 * METİN VE YAPILANDIRMA AYRIŞTIRICI YARDIMCILARI
 * ============================================================================ */

/* Başındaki ve sonundaki boşlukları (CRLF dahil) temizler */
static char *trim_whitespace(char *str) {
    while (*str != '\0' && isspace((unsigned char)*str)) {
        str++;
    }
    size_t len = strlen(str);
    while (len > 0 && isspace((unsigned char)str[len - 1])) {
        str[len - 1] = '\0';
        len--;
    }
    return str;
}

/* Satır içi veya tam satır '//' yorumlarını ve \r\n karakterlerini temizler */
static char *clean_config_line(char *line) {
    /* Windows CRLF sonlandırmalarını temizle */
    char *cr = strchr(line, '\r');
    if (cr != NULL) {
        *cr = '\0';
    }
    char *lf = strchr(line, '\n');
    if (lf != NULL) {
        *lf = '\0';
    }

    /* '//' yorum başlangıcını bul ve oradan itibaren kes */
    char *comment = strstr(line, "//");
    if (comment != NULL) {
        *comment = '\0';
    }

    return trim_whitespace(line);
}

/* Güvenli pozitif/sıfır-dahil tam sayı ayrıştırıcısı */
static int parse_int_strict(const char *s, int *out_val) {
    if (s == NULL || *s == '\0') {
        return -1;
    }
    char *endptr = NULL;
    errno = 0;
    long val = strtol(s, &endptr, 10);
    if (errno != 0 || endptr == s || *endptr != '\0') {
        return -1;
    }
    if (val < -2147483647L || val > 2147483647L) {
        return -1;
    }
    *out_val = (int)val;
    return 0;
}

/* Verilen tampon adının yapılandırma dizisindeki indeksini döndürür (yoksa -1) */
static int find_buffer_by_name(const AppConfig *cfg, const char *name) {
    for (int i = 0; i < cfg->num_buffers; i++) {
        if (strcmp(cfg->buffers[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

/* Verilen iş parçacığı adının yapılandırma dizisindeki indeksini döndürür (yoksa -1) */
static int find_thread_by_name(const AppConfig *cfg, const char *name) {
    for (int i = 0; i < cfg->num_threads; i++) {
        if (strcmp(cfg->threads[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

/*
 * İki geçişli (two-pass) yapılandırma ayrıştırıcısı:
 * 1. Geçiş: Tampon tanımlarını (A[22]), çalışma süresini (t:60) ve özel modları
 *           (mode:deadlock) okur.
 * 2. Geçiş: Bağlantıları (P1>A, A>C1, B>C3>A) ve zamanlamaları (P1:10, C1:10)
 *           okur ve tüm tampon referanslarını doğrular.
 * İki geçiş sayesinde satır sırası ne olursa olsun tampon isimleri güvenle çözülür.
 */
int parse_config_file(const char *filepath, AppConfig *cfg) {
    if (filepath == NULL || cfg == NULL) {
        fprintf(stderr, "[HATA] Gecersiz yapilandirma parametreleri.\n");
        return -1;
    }

    memset(cfg, 0, sizeof(*cfg));

    FILE *fp = fopen(filepath, "r");
    if (fp == NULL) {
        fprintf(stderr, "[HATA] Yapilandirma dosyasi acilamadi: '%s' (%s)\n",
                filepath, strerror(errno));
        return -1;
    }

    char raw_line[512];
    int line_no = 0;

    /* -------------------- 1. GEÇİŞ: Tamponlar, süre ve mod -------------------- */
    while (fgets(raw_line, sizeof(raw_line), fp) != NULL) {
        line_no++;
        char *line = clean_config_line(raw_line);
        if (*line == '\0') {
            continue;
        }

        /* Tampon tanımı: ör. A[22] veya B[12] */
        char *lbr = strchr(line, '[');
        char *rbr = strchr(line, ']');
        if (lbr != NULL || rbr != NULL) {
            if (lbr == NULL || rbr == NULL || rbr < lbr || *(rbr + 1) != '\0') {
                fprintf(stderr, "[HATA] Satir %d: Gecersiz tampon sozdizimi: '%s'\n",
                        line_no, line);
                fclose(fp);
                return -1;
            }

            *lbr = '\0';
            *rbr = '\0';
            char *buf_name = trim_whitespace(line);
            char *cap_str  = trim_whitespace(lbr + 1);

            if (buf_name[0] == '\0' || strlen(buf_name) >= MAX_NAME_LEN) {
                fprintf(stderr, "[HATA] Satir %d: Gecersiz tampon adi.\n", line_no);
                fclose(fp);
                return -1;
            }

            int cap = 0;
            if (parse_int_strict(cap_str, &cap) != 0 || cap <= 0) {
                fprintf(stderr, "[HATA] Satir %d: '%s' tamponu icin gecersiz kapasite: '%s' (pozitif tamsayi olmali).\n",
                        line_no, buf_name, cap_str);
                fclose(fp);
                return -1;
            }

            if (find_buffer_by_name(cfg, buf_name) != -1) {
                fprintf(stderr, "[HATA] Satir %d: '%s' tamponu birden fazla kez tanimlanmis.\n",
                        line_no, buf_name);
                fclose(fp);
                return -1;
            }

            if (cfg->num_buffers >= MAX_BUFFERS) {
                fprintf(stderr, "[HATA] Satir %d: En fazla %d adet tampon desteklenmektedir.\n",
                        line_no, MAX_BUFFERS);
                fclose(fp);
                return -1;
            }

            snprintf(cfg->buffers[cfg->num_buffers].name, MAX_NAME_LEN, "%s", buf_name);
            cfg->buffers[cfg->num_buffers].capacity = cap;
            cfg->num_buffers++;
            continue;
        }

        /* Anahtar:değer direktifleri (t:60 veya mode:deadlock) */
        char *colon = strchr(line, ':');
        if (colon != NULL && strchr(line, '>') == NULL) {
            char key_copy[MAX_NAME_LEN];
            char val_copy[128];
            *colon = '\0';
            char *key = trim_whitespace(line);
            char *val = trim_whitespace(colon + 1);

            snprintf(key_copy, sizeof(key_copy), "%s", key);
            snprintf(val_copy, sizeof(val_copy), "%s", val);

            if (strcmp(key_copy, "t") == 0) {
                int sec = 0;
                if (parse_int_strict(val_copy, &sec) != 0 || sec <= 0) {
                    fprintf(stderr, "[HATA] Satir %d: Gecersiz calisma suresi: 't:%s' (pozitif saniye olmali).\n",
                            line_no, val_copy);
                    fclose(fp);
                    return -1;
                }
                cfg->duration_sec = sec;
            } else if (strcmp(key_copy, "mode") == 0) {
                if (strcmp(val_copy, "deadlock") == 0) {
                    cfg->deadlock_mode = 1;
                } else if (strcmp(val_copy, "normal") == 0) {
                    cfg->deadlock_mode = 0;
                } else {
                    fprintf(stderr, "[HATA] Satir %d: Bilinmeyen calisma modu: '%s'.\n",
                            line_no, val_copy);
                    fclose(fp);
                    return -1;
                }
            }
        }
    }

    if (cfg->num_buffers < 1) {
        fprintf(stderr, "[HATA] Yapilandirma dosyasinda hic gecerli tampon tanimi bulunamadi.\n");
        fclose(fp);
        return -1;
    }

    /* -------------------- 2. GEÇİŞ: Bağlantılar ve zamanlamalar -------------------- */
    rewind(fp);
    line_no = 0;

    /* Zamanlama satırlarını bağlantılardan önce gelme ihtimaline karşı geçici sakla */
    typedef struct {
        char name[MAX_NAME_LEN];
        int  ms;
        int  line_no;
    } PendingTiming;

    PendingTiming timings[MAX_THREADS * 2];
    int num_timings = 0;

    while (fgets(raw_line, sizeof(raw_line), fp) != NULL) {
        line_no++;
        char *line = clean_config_line(raw_line);
        if (*line == '\0') {
            continue;
        }

        /* 1. geçişte işlenen tampon satırlarını atla */
        if (strchr(line, '[') != NULL) {
            continue;
        }

        /* Bağlantı satırları: P1>A, A>C1, B>C3>A */
        if (strchr(line, '>') != NULL) {
            char *parts[4];
            int count = 0;
            char *p = line;

            while (p != NULL && count < 4) {
                char *gt = strchr(p, '>');
                if (gt != NULL) {
                    *gt = '\0';
                    parts[count++] = trim_whitespace(p);
                    p = gt + 1;
                } else {
                    parts[count++] = trim_whitespace(p);
                    p = NULL;
                }
            }

            if (count < 2 || count > 3) {
                fprintf(stderr, "[HATA] Satir %d: Gecersiz baglanti sozdizimi.\n", line_no);
                fclose(fp);
                return -1;
            }

            if (cfg->num_threads >= MAX_THREADS) {
                fprintf(stderr, "[HATA] Satir %d: En fazla %d is parcacigi desteklenmektedir.\n",
                        line_no, MAX_THREADS);
                fclose(fp);
                return -1;
            }

            ThreadConfig tc;
            memset(&tc, 0, sizeof(tc));
            tc.id          = cfg->num_threads;
            tc.in_buf_idx  = -1;
            tc.out_buf_idx = -1;
            tc.interval_ms = DEFAULT_INTERVAL_MS;
            tc.has_timing  = 0;

            if (count == 3) {
                /* Hibrit tüketici-üretici: GirdiTampon > IsParcacigi > CiktiTampon */
                int in_idx  = find_buffer_by_name(cfg, parts[0]);
                int out_idx = find_buffer_by_name(cfg, parts[2]);
                if (in_idx == -1) {
                    fprintf(stderr, "[HATA] Satir %d: Tanimsiz girdi tamponu referansi: '%s'.\n",
                            line_no, parts[0]);
                    fclose(fp);
                    return -1;
                }
                if (out_idx == -1) {
                    fprintf(stderr, "[HATA] Satir %d: Tanimsiz cikti tamponu referansi: '%s'.\n",
                            line_no, parts[2]);
                    fclose(fp);
                    return -1;
                }
                if (parts[1][0] == '\0' || find_buffer_by_name(cfg, parts[1]) != -1) {
                    fprintf(stderr, "[HATA] Satir %d: Gecersiz hibrit is parcacigi adi: '%s'.\n",
                            line_no, parts[1]);
                    fclose(fp);
                    return -1;
                }

                tc.role        = ROLE_HYBRID;
                tc.in_buf_idx  = in_idx;
                tc.out_buf_idx = out_idx;
                snprintf(tc.name, MAX_NAME_LEN, "%s", parts[1]);
            } else {
                /* 2 parçalı bağlantı: Üretici (P1>A) veya Tüketici (A>C1) */
                int left_buf  = find_buffer_by_name(cfg, parts[0]);
                int right_buf = find_buffer_by_name(cfg, parts[1]);

                if (left_buf != -1 && right_buf == -1) {
                    /* Tüketici: Tampon > IsParcacigi */
                    if (parts[1][0] == '\0') {
                        fprintf(stderr, "[HATA] Satir %d: Bos tuketici adi.\n", line_no);
                        fclose(fp);
                        return -1;
                    }
                    tc.role       = ROLE_CONSUMER;
                    tc.in_buf_idx = left_buf;
                    snprintf(tc.name, MAX_NAME_LEN, "%s", parts[1]);
                } else if (left_buf == -1 && right_buf != -1) {
                    /* Üretici: IsParcacigi > Tampon */
                    if (parts[0][0] == '\0') {
                        fprintf(stderr, "[HATA] Satir %d: Bos uretici adi.\n", line_no);
                        fclose(fp);
                        return -1;
                    }
                    tc.role        = ROLE_PRODUCER;
                    tc.out_buf_idx = right_buf;
                    snprintf(tc.name, MAX_NAME_LEN, "%s", parts[0]);
                } else if (left_buf != -1 && right_buf != -1) {
                    fprintf(stderr, "[HATA] Satir %d: Iki tampon dogrudan baglanamaz ('%s>%s').\n",
                            line_no, parts[0], parts[1]);
                    fclose(fp);
                    return -1;
                } else {
                    fprintf(stderr, "[HATA] Satir %d: Tanimsiz tampon referansi iceren baglanti: '%s>%s'.\n",
                            line_no, parts[0], parts[1]);
                    fclose(fp);
                    return -1;
                }
            }

            if (find_thread_by_name(cfg, tc.name) != -1) {
                fprintf(stderr, "[HATA] Satir %d: '%s' is parcacigi birden fazla kez tanimlanmis.\n",
                        line_no, tc.name);
                fclose(fp);
                return -1;
            }

            cfg->threads[cfg->num_threads++] = tc;
            continue;
        }

        /* Zamanlama satırları: P1:10, C1:10 */
        char *colon = strchr(line, ':');
        if (colon != NULL) {
            *colon = '\0';
            char *key = trim_whitespace(line);
            char *val = trim_whitespace(colon + 1);

            if (strcmp(key, "t") == 0 || strcmp(key, "mode") == 0) {
                continue; /* 1. geçişte işlendi */
            }

            int ms = 0;
            if (parse_int_strict(val, &ms) != 0 || ms < 0) {
                fprintf(stderr, "[HATA] Satir %d: '%s' icin gecersiz sure degeri: '%s' ms.\n",
                        line_no, key, val);
                fclose(fp);
                return -1;
            }

            if (num_timings < (MAX_THREADS * 2)) {
                snprintf(timings[num_timings].name, MAX_NAME_LEN, "%s", key);
                timings[num_timings].ms      = ms;
                timings[num_timings].line_no = line_no;
                num_timings++;
            }
            continue;
        }

        fprintf(stderr, "[HATA] Satir %d: Anlasilamayan yapilandirma satiri: '%s'\n",
                line_no, line);
        fclose(fp);
        return -1;
    }

    fclose(fp);

    /* Zamanlamaları ilgili iş parçacıklarına eşle */
    for (int i = 0; i < num_timings; i++) {
        int tid = find_thread_by_name(cfg, timings[i].name);
        if (tid == -1) {
            fprintf(stderr, "[UYARI] Satir %d: '%s' is parcacigi icin baglanti tanimi yok; sure satiri yoksayildi.\n",
                    timings[i].line_no, timings[i].name);
            continue;
        }
        cfg->threads[tid].interval_ms = timings[i].ms;
        cfg->threads[tid].has_timing  = 1;
    }

    /* Süre satırı eksik olan iş parçacıkları için çökmeden uyarı ver ve varsayılan 10 ms ata */
    for (int i = 0; i < cfg->num_threads; i++) {
        if (!cfg->threads[i].has_timing) {
            fprintf(stderr,
                    "[UYARI] '%s' is parcaciginin sure satiri eksik; varsayilan %d ms atandi.\n",
                    cfg->threads[i].name, DEFAULT_INTERVAL_MS);
            cfg->threads[i].interval_ms = DEFAULT_INTERVAL_MS;
        }
    }

    /* Minimum 3 iş parçacığı kuralı */
    if (cfg->num_threads < 3) {
        fprintf(stderr,
                "[HATA] Toplam is parcacigi sayisi en az 3 olmalidir (mevcut: %d).\n",
                cfg->num_threads);
        return -1;
    }

    return 0;
}

/* ============================================================================
 * SINIRLI TAMPON (BOUNDED BUFFER - DAİRESEL KUYRUK)
 * ============================================================================ */

/* Dairesel kuyruk belleğini ayırır; tampon mutex ve koşul değişkenlerini kurar */
int buffer_init(BoundedBuffer *buf, int id, const char *name, int capacity) {
    if (buf == NULL || capacity <= 0) {
        return -1;
    }

    memset(buf, 0, sizeof(*buf));
    buf->id       = id;
    buf->capacity = capacity;
    snprintf(buf->name, MAX_NAME_LEN, "%s", name);

    buf->items = (int *)calloc((size_t)capacity, sizeof(int));
    if (buf->items == NULL) {
        return -1;
    }

    if (pthread_mutex_init(&buf->mutex, NULL) != 0) {
        free(buf->items);
        buf->items = NULL;
        return -1;
    }

    if (pthread_cond_init(&buf->not_full, NULL) != 0) {
        pthread_mutex_destroy(&buf->mutex);
        free(buf->items);
        buf->items = NULL;
        return -1;
    }

    if (pthread_cond_init(&buf->not_empty, NULL) != 0) {
        pthread_cond_destroy(&buf->not_full);
        pthread_mutex_destroy(&buf->mutex);
        free(buf->items);
        buf->items = NULL;
        return -1;
    }

    return 0;
}

/* Tampona ait koşul değişkenlerini, mutex'i ve dinamik diziyi serbest bırakır */
void buffer_destroy(BoundedBuffer *buf) {
    if (buf == NULL) {
        return;
    }
    pthread_cond_destroy(&buf->not_empty);
    pthread_cond_destroy(&buf->not_full);
    pthread_mutex_destroy(&buf->mutex);
    free(buf->items);
    buf->items = NULL;
}

/* Çağıranın tampon mutex'ini tuttuğu varsayımıyla kuyruğun sonuna öğe ekler */
int buffer_push_unlocked(BoundedBuffer *buf, int item) {
    if (buf->count >= buf->capacity) {
        return -1;
    }
    buf->items[buf->tail] = item;
    buf->tail = (buf->tail + 1) % buf->capacity;
    buf->count++;
    return 0;
}

/* Çağıranın tampon mutex'ini tuttuğu varsayımıyla kuyruğun başından öğe çeker */
int buffer_pop_unlocked(BoundedBuffer *buf, int *out_item) {
    if (buf->count <= 0) {
        return -1;
    }
    int val = buf->items[buf->head];
    buf->items[buf->head] = 0; /* Öğe tüketildikten sonra temizlenir */
    buf->head = (buf->head + 1) % buf->capacity;
    buf->count--;
    if (out_item != NULL) {
        *out_item = val;
    }
    return 0;
}

/* ============================================================================
 * METRİKLER VE PERFORMANS ÖZETİ
 * ============================================================================ */

/* Metrik sayaçlarını sıfırlar ve kritik bölge mutex'ini başlatır */
void metrics_init(Metrics *m) {
    memset(m, 0, sizeof(*m));
    pthread_mutex_init(&m->mutex, NULL);
}

/* Metrik mutex'ini yok eder */
void metrics_destroy(Metrics *m) {
    pthread_mutex_destroy(&m->mutex);
}

/* Toplam üretilen öğe sayacını bir artırır */
void metrics_record_produced(Metrics *m) {
    pthread_mutex_lock(&m->mutex);
    m->total_produced++;
    pthread_mutex_unlock(&m->mutex);
}

/* Toplam tüketilen öğe sayacını bir artırır */
void metrics_record_consumed(Metrics *m) {
    pthread_mutex_lock(&m->mutex);
    m->total_consumed++;
    pthread_mutex_unlock(&m->mutex);
}

/* Kilit alım beklemesini kaydeder; yalnızca gerçek bekleme (>0 ms) bloke olarak sayılır */
void metrics_record_wait(Metrics *m, int tid, double wait_ms) {
    if (wait_ms < 0.0) {
        wait_ms = 0.0;
    }
    pthread_mutex_lock(&m->mutex);
    m->total_wait_ms += wait_ms;
    m->wait_events++;
    if (tid >= 0 && tid < MAX_THREADS && wait_ms > 0.0) {
        m->total_block_ms       += wait_ms;
        m->block_events++;
        m->thread_block_ms[tid] += wait_ms;
    }
    pthread_mutex_unlock(&m->mutex);
}

/* Koşul değişkeni veya kilitlenme kaynaklı bloke olma süresini metriklere işler */
void metrics_record_block(Metrics *m, int tid, double block_ms) {
    if (block_ms <= 0.0) {
        return;
    }
    pthread_mutex_lock(&m->mutex);
    m->total_block_ms += block_ms;
    m->block_events++;
    m->total_wait_ms  += block_ms;
    m->wait_events++;
    if (tid >= 0 && tid < MAX_THREADS) {
        m->thread_block_ms[tid] += block_ms;
    }
    pthread_mutex_unlock(&m->mutex);
}

/* Eşzamanlı kilit/tampon çekişmesi olayını kaydeder */
void metrics_record_contention(Metrics *m) {
    pthread_mutex_lock(&m->mutex);
    m->contention_count++;
    pthread_mutex_unlock(&m->mutex);
}

/* Tespit edilen yeni kilitlenme döngüsü sayacını artırır */
void metrics_record_deadlock(Metrics *m) {
    pthread_mutex_lock(&m->mutex);
    m->deadlock_count++;
    pthread_mutex_unlock(&m->mutex);
}

/* Watchdog tarama sayacını artırır */
void metrics_record_check(Metrics *m) {
    pthread_mutex_lock(&m->mutex);
    m->deadlock_checks++;
    pthread_mutex_unlock(&m->mutex);
}

/* Tüm performans metriklerini ve getrusage() CPU verilerini özet tablo olarak basar */
void metrics_print_summary(AppContext *ctx, double elapsed_sec, int stuck_threads) {
    Metrics snap;
    pthread_mutex_lock(&ctx->metrics.mutex);
    snap = ctx->metrics;
    pthread_mutex_unlock(&ctx->metrics.mutex);

    if (elapsed_sec <= 0.0001) {
        elapsed_sec = 0.0001;
    }

    double throughput_prod = (double)snap.total_produced / elapsed_sec;
    double throughput_cons = (double)snap.total_consumed / elapsed_sec;
    double avg_wait_ms     = (snap.wait_events > 0)
                                 ? (snap.total_wait_ms / (double)snap.wait_events)
                                 : 0.0;
    double avg_block_per_thread = (ctx->cfg.num_threads > 0)
                                      ? (snap.total_block_ms / (double)ctx->cfg.num_threads)
                                      : 0.0;
    double avg_block_per_event  = (snap.block_events > 0)
                                      ? (snap.total_block_ms / (double)snap.block_events)
                                      : 0.0;
    double deadlock_freq        = (double)snap.deadlock_count / elapsed_sec;

    /* getrusage() ile süreç CPU kullanımı ölçümü */
    struct rusage ru;
    double user_sec = 0.0;
    double sys_sec  = 0.0;
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        user_sec = (double)ru.ru_utime.tv_sec + (double)ru.ru_utime.tv_usec / 1000000.0;
        sys_sec  = (double)ru.ru_stime.tv_sec + (double)ru.ru_stime.tv_usec / 1000000.0;
    }
    double total_cpu_sec = user_sec + sys_sec;
    double cpu_percent   = (total_cpu_sec / elapsed_sec) * 100.0;

    logger_raw("\n");
    logger_raw("====================================================================\n");
    logger_raw("                    PERFORMANS VE METRIK OZETI                      \n");
    logger_raw("====================================================================\n");
    logger_raw("  Toplam Calisma Suresi                  : %.3f sn\n", elapsed_sec);
    logger_raw("  Is Parcacigi / Tampon Sayisi           : %d is parcacigi / %d tampon\n",
               ctx->cfg.num_threads, ctx->cfg.num_buffers);
    logger_raw("  Calisma Modu                           : %s\n",
               ctx->cfg.deadlock_mode ? "Yapay Kilitlenme (deadlock)" : "Normal");
    logger_raw("--------------------------------------------------------------------\n");
    logger_raw("  Toplam Uretilen Oge Sayisi             : %lld\n", snap.total_produced);
    logger_raw("  Toplam Tuketilen Oge Sayisi            : %lld\n", snap.total_consumed);
    logger_raw("  Verim (Throughput - Uretim)            : %.2f oge/sn\n", throughput_prod);
    logger_raw("  Verim (Throughput - Tuketim)           : %.2f oge/sn\n", throughput_cons);
    logger_raw("--------------------------------------------------------------------\n");
    logger_raw("  Ortalama Bekleme Suresi                : %.3f ms (%lld olay)\n",
               avg_wait_ms, snap.wait_events);
    logger_raw("  Toplam Bloke Olma Suresi               : %.3f ms (%lld olay)\n",
               snap.total_block_ms, snap.block_events);
    logger_raw("  Ortalama Bloke Suresi (Is Parcacigi)   : %.3f ms/thread\n",
               avg_block_per_thread);
    logger_raw("  Ortalama Bloke Suresi (Olay Basina)    : %.3f ms/olay\n",
               avg_block_per_event);
    logger_raw("  Kaynak Cekismesi (Resource Contention) : %lld\n", snap.contention_count);
    logger_raw("--------------------------------------------------------------------\n");
    logger_raw("  Tespit Edilen Kilitlenme (Deadlock)    : %lld\n", snap.deadlock_count);
    logger_raw("  Kilitlenme Sikligi                     : %.4f olay/sn (%lld tarama)\n",
               deadlock_freq, snap.deadlock_checks);
    logger_raw("  Cikista Kilitli Kalan Is Parcacigi     : %d / %d\n",
               stuck_threads, ctx->cfg.num_threads);
    logger_raw("--------------------------------------------------------------------\n");
    logger_raw("  CPU Kullanimi (User)                   : %.4f sn\n", user_sec);
    logger_raw("  CPU Kullanimi (Sys)                    : %.4f sn\n", sys_sec);
    logger_raw("  CPU Kullanimi (Toplam / Yuzde)         : %.4f sn (%.2f%%)\n",
               total_cpu_sec, cpu_percent);
    logger_raw("====================================================================\n");
    logger_flush();
}

/* ============================================================================
 * ÇALIŞMA BAĞLAMI YARDIMCILARI
 * ============================================================================ */

/* Uygulama çalışma bayrağını atomik olarak okur */
int app_is_running(AppContext *ctx) {
    return atomic_load(&ctx->running) != 0;
}

/* Uygulama çalışma bayrağını atomik olarak kapatır */
void app_stop(AppContext *ctx) {
    atomic_store(&ctx->running, 0);
}

/* Üreticiler için benzersiz ve artan öğe numarası üretir */
int app_next_item(AppContext *ctx) {
    return atomic_fetch_add(&ctx->next_item_id, 1) + 1;
}
