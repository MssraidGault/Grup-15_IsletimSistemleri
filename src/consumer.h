/*
 * consumer.h
 *
 * Tüketici (Consumer) ve Hibrit (Tüketici-Üretici) iş parçacığı modülü bildirimleri.
 *
 * Sakarya Üniversitesi Bilgisayar Mühendisliği - İşletim Sistemleri (Grup 15)
 */

#ifndef CONSUMER_H
#define CONSUMER_H

#include "common/utils.h"

/* Tüketici ve hibrit iş parçacıklarının ana giriş noktası */
void *consumer_thread_func(void *arg);

#endif /* CONSUMER_H */
