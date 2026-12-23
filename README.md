# Grup 15 - İşletim Sistemleri Dönem Projesi

**Sakarya Üniversitesi Bilgisayar ve Bilişim Bilimleri Fakültesi, Bilgisayar Mühendisliği Bölümü**  
**2026-2027 Güz Dönemi, İşletim Sistemleri Dersi Projesi**  
**Ders Yürütücüsü:** Prof. Dr. Ahmet Zengin  
**GitHub Deposu:** https://github.com/MssraidGault/Grup-15_IsletimSistemleri

Bu depo, POSIX iş parçacıkları (`pthread`) kullanılarak geliştirilen çoklu tamponlu üretici-tüketici (ve hibrit tüketici-üretici) senkronizasyon uygulamasını, 100 ms periyotlu Wait-for Graph (3 renkli DFS) kilitlenme tespit modülünü, 60 saniyelik beş deney çıktısını ve teknik raporu içerir.

## Grup 15 Üyeleri

| Sıra | Adı Soyadı | Öğrenci Numarası |
| :---: | :--- | :--- |
| 1 | Mirsad Gültaş | `b241210010` |
| 2 | Emre Çelik | `Y255012160` |
| 3 | Nehir Kaynamazoğlu | `b241210106` |

## Proje Dizin Yapısı

```text
.
├── Makefile                    # GCC derleme ve temizleme kurallari
├── README.md                   # Proje dokumantasyonu
├── configs/                    # 5 deneyin 60 saniyelik yapilandirma dosyalari
│   ├── deney1.conf             # Dusuk yuk (A[6], 2P/2C, 10 ms)
│   ├── deney2.conf             # Yuksek yuk (A[20], 10P/10C, 10 ms)
│   ├── deney3.conf             # Kilitlenme (A[5], B[5], 4P/5C, mode:deadlock)
│   ├── deney4.conf             # Darbogaz (A[5], 4P-50 ms / 10C-10 ms)
│   └── deney5.conf             # Dongusel bagimlilik (A[5], B[5], 2P/8H/2C)
├── docs/
│   └── REPORT.pdf              # 8 sayfalik teknik proje raporu
├── outputs/
│   ├── deney1_cikti.txt        # Deney 1 (60 sn) canli log ozeti ve metrikler
│   ├── deney2_cikti.txt        # Deney 2 (60 sn) canli log ozeti ve metrikler
│   ├── deney3_cikti.txt        # Deney 3 (60 sn) canli log ozeti ve metrikler
│   ├── deney4_cikti.txt        # Deney 4 (60 sn) canli log ozeti ve metrikler
│   ├── deney5_cikti.txt        # Deney 5 (60 sn) canli log ozeti ve metrikler
│   └── metrics_summary.json    # 5 deneyin yapilandirilmis 60 sn metrik verisi
└── src/
    ├── main.c                  # CLI, baslatma, guvenli kapanis ve raporlama
    ├── producer.c, producer.h  # Uretici ve yapay kilitlenme modu
    ├── consumer.c, consumer.h  # Saf tuketici, hibrit aktarim ve kilitlenme modu
    ├── deadlock.c, deadlock.h  # Watchdog, Wait-for Graph DFS ve cekisme izleme
    └── common/
        └── utils.c, utils.h    # Config ayristirici, dairesel tampon, logger, metrikler
```

## Gereksinimler

- Linux veya Windows üzerinde WSL 2 (Ubuntu Linux)
- `gcc` (POSIX C11 ve `-pthread` desteği)
- `make` (GNU Make)
- POSIX `pthread` kütüphanesi

## Derleme ve Çalıştırma

Linux (veya WSL) kabuğunda derleme ve temizleme:

```bash
make
make clean
```

Windows PowerShell üzerinden WSL ile derleme:

```powershell
wsl make clean
wsl make
```

Çalıştırma sözdizimi:

```bash
./app <config_yolu> [-t <saniye_override>] [-o <log_dosyasi>] [--deadlock]
```

Örnek kullanım komutları:

```bash
# Deney 1'i yapilandirma dosyasindaki t:60 suresiyle calistirma
./app configs/deney1.conf

# Hizli dogrulama icin -t ile 3 saniyelik gecici sure verme
./app configs/deney2.conf -t 3

# Loglari hem terminale hem dosyaya yazma
./app configs/deney4.conf -o /tmp/deney4.log

# Komut satirindan yapay ters-sirali kilitlenme modunu zorla etkinlestirme
./app configs/deney3.conf --deadlock
```

## 60 Saniyelik Deney Sonuçları Özeti

Aşağıdaki değerler `outputs/metrics_summary.json` dosyasındaki gerçek 60 saniyelik koşum ölçümleridir:

| Deney | Senaryo | Süre (sn) | Üretilen / Tüketilen | Verim (öğe/sn) | Ort. Bekleme (ms) | Toplam Bloke (ms) | Ort. Bloke (ms/thread) | Kaynak Çekişmesi | Deadlock (Sıklık) | CPU (%) | Çıkış |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Deney 1** | Düşük Yük (`A[6]`, 2P/2C) | 60.033 | 11.434 / 11.434 | 190.46 | 0.101 | 2.525,84 | 631.46 | 8.158 | 0 (`0.0000/sn`) | %4.88 | `0` |
| **Deney 2** | Yüksek Yük (`A[20]`, 10P/10C) | 60.046 | 57.184 / 57.184 | 952.34 | 0.163 | 19.563,39 | 978.17 | 40.394 | 0 (`0.0000/sn`) | %24.52 | `0` |
| **Deney 3** | Kilitlenme (`A[5], B[5]`, `mode:deadlock`) | 60.046 | 0 / 0 | 0.00 | 49.118,565 | 540.304,21 | 60.033,80 | 9 | 1 (`0.0167/sn`) | %0.22 | `0` |
| **Deney 4** | Darboğaz (`A[5]`, 4P-50ms/10C-10ms) | 60.040 | 4.748 / 4.748 | 79.08 | 38.660 | 551.488,58 | 39.392,04 | 7.206 | 0 (`0.0000/sn`) | %3.18 | `0` |
| **Deney 5** | Döngüsel Bağımlılık (`A[5], B[5]`, 2P/8H/2C) | 60.016 | 3.564 / 3.564 | 59.38 | 52.536 | 562.763,86 | 46.896,99 | 4.939 | 0 (`0.0000/sn`) | %2.25 | `0` |

Deney 3'te yakalanan kilitlenme döngüsü (`101.09 ms`): `P2 -> Tampon B -> P4 -> Tampon A -> P2` (`9/9` bloke, çıkış kodu `0`).
