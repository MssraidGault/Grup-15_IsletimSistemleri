# Grup 15 — İşletim Sistemleri Dönem Projesi

Sakarya Üniversitesi Bilgisayar Mühendisliği **İşletim Sistemleri** dersi dönem projesi: POSIX iş parçacıkları (`pthreads`) ile çoklu üretici-tüketici (ve hibrit tüketici-üretici) senkronizasyonu, bekleme çizgesi (Wait-for Graph + DFS) tabanlı kilitlenme (deadlock) tespiti ve performans analizi.

## Derleme (Linux / WSL)

Windows üzerinde PowerShell kullanılıyorsa komutlar `wsl` önekiyle çalıştırılır:

```bash
make clean && make
```

(PowerShell üzerinden: `wsl make clean; wsl make`)

## Çalıştırma

```bash
./app <config_yolu> [-t <saniye_override>] [-o <log_dosyasi>] [--deadlock]
```

### Örnek Hızlı Testler (3 saniye)

```bash
./app configs/deney1.conf -t 3
./app configs/deney2.conf -t 3
./app configs/deney3.conf -t 3
./app configs/deney4.conf -t 3
./app configs/deney5.conf -t 3
```

> **Not:** Bu README dosyası Faz 1 için kısa derleme/çalıştırma özetini içermektedir; tam deney sonuçları ve rapor bağlantıları sonraki fazlarda eklenecektir.
