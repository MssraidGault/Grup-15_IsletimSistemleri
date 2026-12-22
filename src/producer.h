/*
 * producer.h
 *
 * Üretici (Producer) iş parçacığı modülü bildirimleri.
 *
 * Sakarya Üniversitesi Bilgisayar Mühendisliği - İşletim Sistemleri (Grup 15)
 */

#ifndef PRODUCER_H
#define PRODUCER_H

#include "common/utils.h"

/* Üretici iş parçacığının ana giriş noktası */
void *producer_thread_func(void *arg);

#endif /* PRODUCER_H */
