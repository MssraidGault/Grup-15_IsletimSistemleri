/*
 * deadlock.h
 *
 * Kilitlenme (Deadlock) tespit ve kaynak çekişmesi izleme modülü.
 * Wait-for Graph (Bekleme Çizgesi) üzerinde DFS ile döngüsel bekleme tespiti,
 * tampon kaynaklı döngüsel bağımlılık analizi ve uzun süreli bloke izleme.
 *
 * Sakarya Üniversitesi Bilgisayar Mühendisliği - İşletim Sistemleri (Grup 15)
 */

#ifndef DEADLOCK_H
#define DEADLOCK_H

#include "common/utils.h"

/* Tampon koşul değişkeni bekleme nedeni */
typedef enum {
    BUF_WAIT_NONE  = 0,
    BUF_WAIT_FULL  = 1, /* Tampon dolu olduğu için üretici/hibrit bekliyor */
    BUF_WAIT_EMPTY = 2  /* Tampon boş olduğu için tüketici/hibrit bekliyor */
} BufferWaitReason;

/* Kilitlenme izleme tablosunu ilklendirir */
int deadlock_init(AppContext *ctx);

/* İzleme tablosu kaynaklarını temizler */
void deadlock_destroy(void);

/* Arka planda periyodik (100 ms) çalışan izleyici iş parçacığını başlatır */
int deadlock_start_monitor(void);

/* İzleyici iş parçacığını güvenli biçimde durdurur ve join eder */
void deadlock_stop_monitor(void);

/* --- İş Parçacığı Güvenli Kilitlenme Kancaları (Hooks) --- */

/* İş parçacığı tampon mutex'i için beklemeye başlamadan hemen önce çağrılır */
void deadlock_on_wait(int tid, int buf_id);

/* İş parçacığı tampon mutex'ini aldıktan hemen sonra çağrılır */
void deadlock_on_acquire(int tid, int buf_id);

/* İş parçacığı tampon mutex'ini bırakmadan hemen önce çağrılır */
void deadlock_on_release(int tid, int buf_id);

/* pthread_cond_wait çağrısından hemen önce (tampon kilidi tutulurken) çağrılır */
void deadlock_on_buffer_wait(int tid, int buf_id, BufferWaitReason reason);

/* pthread_cond_wait dönüşünden hemen sonra (tampon kilidi geri alınmışken) çağrılır */
void deadlock_on_buffer_ready(int tid, int buf_id);

/*
 * Kapanışta hâlâ kilitli/bloke kalmış iş parçacıklarının bekleme sürelerini
 * metriklere ekler ve kilitli kalan iş parçacığı sayısını döndürür.
 */
int deadlock_finalize_blocked_times(AppContext *ctx, double cutoff_ms);

/* Çalışma boyunca gerçek bir mutex kilitlenmesi tespit edilip edilmediğini döndürür */
int deadlock_has_mutex_deadlock(void);

#endif /* DEADLOCK_H */
