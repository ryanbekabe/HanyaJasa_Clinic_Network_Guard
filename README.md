# Clinic Network Guard

Windows Service C++ x64 untuk memantau perubahan jaringan pada komputer klinik.

## Cakupan MVP tahap 1

- Baseline jaringan saat startup.
- Deteksi IPv4, IPv6, gateway, DNS, DHCP, status adapter, dan route default.
- Pemantauan koneksi TCP/UDP per proses secara opsional.
- Log JSON Lines lokal dengan rotasi berdasarkan ukuran.
- Mode `--console` untuk pengujian tanpa instalasi service.
- Instalasi service dari `--install` dengan konfirmasi dan penyalinan ke folder permanen.
- Laporan snapshot awal dan perubahan jaringan opsional ke grup Telegram.
- Pemeriksaan update release GitHub dan pembaruan otomatis saat berjalan sebagai service.

## Build

Gunakan Visual Studio 2022 dengan Desktop development with C++:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

## Rilis otomatis

Rilis Windows x64 dibuat oleh GitHub Actions, sehingga build tidak perlu dijalankan di laptop. Setelah perubahan sudah di-push ke `main`, buat dan push tag versi dari terminal VS Code:

```powershell
git switch main
git pull
git tag v1.0.0
git push origin v1.0.0
```

Push tag `v*` akan menjalankan build Release pada runner Windows GitHub dan menerbitkan GitHub Release berisi ZIP aplikasi. Ganti `v1.0.0` dengan nomor versi berikutnya setiap rilis. Status proses dapat dilihat pada tab **Actions** repo.

Untuk mengautentikasi GitHub CLI di laptop, jalankan `gh auth login -h github.com -p https -w` di terminal VS Code, selesaikan otorisasi di browser, lalu jalankan `gh auth setup-git` agar Git menggunakan kredensial `gh`. Periksa hasilnya dengan `gh auth status`.

## Auto-update

Service memeriksa GitHub Release terbaru setelah startup dan setiap 6 jam. Jika ada versi yang lebih baru, service mengunduh executable aplikasi dan updater melalui HTTPS, memverifikasi SHA-256, lalu updater mengganti executable dan memulai ulang service. Log hasil pembaruan berada di `C:\ProgramData\ClinicNetworkGuard\logs\update.log`.

Opsi konfigurasi:

```ini
[updates]
enabled=true
check_interval_hours=6
```

Jalankan `ClinicNetworkGuard.exe --check-update` pada **Command Prompt as Administrator** untuk memeriksa versi terbaru. Jika ada update, program akan menawarkan untuk mengunduh dan memasangnya. Jika disetujui, service dihentikan sementara; helper memverifikasi file, mengganti executable, lalu menjalankan service kembali. Pilih `N` untuk membatalkan tanpa memasang update. Periksa hasil helper di `C:\ProgramData\ClinicNetworkGuard\logs\update.log`.

Pembaruan otomatis yang dikonfigurasi tetap berjalan di Windows Service. Opsi manual di atas berguna jika ingin memeriksa dan menyetujui update sendiri. Versi lama yang belum menyertakan updater harus diperbarui satu kali secara manual ke release yang memiliki fitur ini.

## Jalankan untuk pengujian

```powershell
.\build\Release\ClinicNetworkGuard.exe --console
```

Tekan Enter atau Ctrl+C untuk menghentikan mode console.

## Instalasi sebagai Windows Service

Tidak diperlukan installer pihak ketiga. Ekstrak seluruh ZIP release, termasuk kedua executable. Buka **Command Prompt as Administrator** di folder hasil ekstrak, lalu jalankan:

```cmd
ClinicNetworkGuard.exe --install
```

Program meminta persetujuan terlebih dahulu. Jika memilih `Y`, program menyalin aplikasi dan updater ke `C:\Program Files\ClinicNetworkGuard`, mendaftarkan service agar mulai otomatis bersama Windows, lalu mencoba menjalankannya. Jika memilih `N`, instalasi dibatalkan tanpa perubahan. Hak Administrator tetap diperlukan untuk memasang dan mengontrol Windows Service; pengguna non-Administrator dapat menjalankan `--console` untuk pengujian.

Service berjalan sebagai LocalSystem secara default. Periksa instalasi dan status menggunakan:

```cmd
sc.exe qc ClinicNetworkGuard
sc.exe query ClinicNetworkGuard
```

Untuk mengontrol service atau menghapus pendaftarannya:

```cmd
sc.exe stop ClinicNetworkGuard
sc.exe start ClinicNetworkGuard
sc.exe delete ClinicNetworkGuard
```

Menghapus service tidak menghapus executable, konfigurasi, atau log. Folder instalasi permanen dapat dihapus manual setelah service tidak terdaftar lagi. Jika Windows menandai service untuk dihapus, tutup `services.msc`, tunggu, lalu periksa kembali; restart Windows jika masih berstatus pending delete.

## Konfigurasi dan notifikasi Telegram

Salin `config/config.ini.example` ke:

```text
C:\ProgramData\ClinicNetworkGuard\config\config.ini
```

File konfigurasi tidak dibuat otomatis. Nilai default digunakan jika file belum ada. Untuk mengaktifkan laporan Telegram, buat bot melalui BotFather, tambahkan bot ke grup tujuan, lalu isi bagian berikut:

```ini
[telegram]
enabled=true
report_interval_hours=1
bot_token=DPAPI:HASIL_ENKRIP_TOKEN
chat_id=DPAPI:HASIL_ENKRIP_CHAT_ID
```

Laporan pertama dikirim setelah snapshot jaringan awal saat service mulai. Setelah itu laporan snapshot dikirim berkala sesuai `report_interval_hours` (default 1 jam; rentang 1–168 jam). Perubahan jaringan tetap dicatat langsung ke `network.log`, tetapi tidak lagi mengirim pesan Telegram satu per satu. Untuk mengubah frekuensi, atur misalnya `report_interval_hours=2`, lalu restart service.

Enkripsi setiap nilai di komputer yang akan menjalankan service. Dari folder aplikasi, jalankan perintah berikut dan salin output `DPAPI:...` ke key yang sesuai:

```cmd
ClinicNetworkGuard.exe --enkrip
ClinicNetworkGuard.exe --enkrip "-1001234567890"
```

Perintah pertama meminta nilai lewat prompt; gunakan cara ini untuk token bot agar token tidak tersimpan di command history. Perintah kedua mencontohkan enkripsi chat ID yang diawali tanda minus. Bentuk `ClinicNetworkGuard.exe --enkrip "nilai"` juga didukung, tetapi nilai pada argumen command dapat tercatat di command history.

Nilai terenkripsi memakai Windows DPAPI dengan cakupan komputer lokal, sehingga service LocalSystem dapat membacanya. Enkripsi hanya dapat dibuka pada komputer yang sama; jika pindah komputer atau instalasi Windows, enkripsi ulang nilai di komputer tujuan. DPAPI machine-scope tidak menggantikan ACL: program lain yang berjalan di komputer yang sama dan dapat membaca file berpotensi mendekripsinya. Lindungi file konfigurasi agar hanya SYSTEM dan Administrator yang dapat membacanya, misalnya dari Command Prompt Administrator:

```cmd
icacls "C:\ProgramData\ClinicNetworkGuard\config\config.ini" /inheritance:r /grant:r "SYSTEM:(F)" "Administrators:(F)"
```

Setelah mengubah konfigurasi, restart service agar perubahan berlaku:

```cmd
sc.exe stop ClinicNetworkGuard
sc.exe start ClinicNetworkGuard
```

Telegram dinonaktifkan secara default. Jika aktif, aplikasi mengirim snapshot jaringan awal dan laporan berkala sebagai satu lampiran `.txt` tanpa caption teks. Laporan mencakup label komputer, waktu lokal, nama/status adapter, DHCP, alamat IPv4/IPv6, gateway, dan DNS; laporan tidak mengirim isi file log lokal. Pesan yang belum terkirim disimpan sementara di `C:\ProgramData\ClinicNetworkGuard\queue\telegram`, dicoba kembali saat jaringan tersedia, dan dikirim dengan jeda minimal 4 detik untuk mengurangi risiko rate limit Telegram. File antrean yang berhasil dikirim dihapus. Pesan teks lama yang sudah ada di antrean tetap dikirim sebagai teks demi kompatibilitas. Pertimbangkan bahwa informasi konfigurasi jaringan akan dibagikan ke grup Telegram tersebut.

Untuk kompatibilitas konfigurasi lama, nilai `bot_token` dan `chat_id` tanpa awalan `DPAPI:` masih diterima sebagai teks biasa. Gunakan nilai terenkripsi untuk konfigurasi baru.

### Aktivitas jaringan per aplikasi

Fitur ini nonaktif secara default. Untuk mencatat nama proses, PID, path executable, endpoint lokal/remote TCP dan UDP ke `network.log`, tambahkan:

```ini
[process_monitor]
enabled=true
include_command_line=false
samples_per_report=1
```

Pengumpulan proses berjalan sebagai sampling, bukan setiap polling jaringan. Saat service mulai, lampiran snapshot awal langsung memuat satu sampel proses. Dalam setiap interval laporan Telegram berikutnya, aplikasi mengambil 1 sampel secara default; `samples_per_report` dapat diatur dari 1 sampai 10. Waktu pengambilan dipilih acak dan berbeda dalam interval. Sampel dicatat ke `network.log` saat diambil, disimpan sementara di memori, lalu dilampirkan pada laporan berkala sebagai satu file. Sampel proses tidak dikumpulkan terus-menerus selama interval.

`include_command_line=true` mencatat command line pada log lokal. Untuk menyertakannya ke Telegram juga, atur `include_process_command_line=true` pada bagian `[telegram]`. Command line dapat berisi password, token, atau data sensitif; biarkan kedua opsi ini `false` kecuali memang diperlukan.

TCP yang ditampilkan adalah koneksi berstatus `ESTABLISHED`, bukan bukti bahwa byte sedang dikirim tepat saat pengambilan snapshot. Entri UDP menunjukkan socket yang terikat ke port lokal; tabel Windows tidak menunjukkan peer atau memastikan socket itu sedang mengirim. Path atau command line proses yang dilindungi Windows mungkin tidak tersedia.
