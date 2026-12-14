# Rancangan Clinic Network Guard
## Windows Service untuk Monitoring Jaringan, Investigasi Perubahan IP, dan Notifikasi Telegram

**Versi dokumen:** 1.0  
**Platform target:** Windows 10 dan Windows 11 / 12, 64-bit  
**Bahasa implementasi:** C++  
**Mode operasi:** Windows Service tanpa antarmuka GUI  
**Penyimpanan:** File log lokal dan SQLite  
**Notifikasi:** Telegram Bot API ke grup Telegram

---

## 1. Tujuan proyek

Clinic Network Guard adalah layanan Windows yang berjalan di background untuk memantau kondisi jaringan komputer pendaftaran klinik. Layanan mencatat perubahan konfigurasi jaringan, mengumpulkan bukti pendukung untuk membantu mengidentifikasi kemungkinan penyebab perubahan, lalu mengirimkan ringkasan kejadian ke grup Telegram.

Kasus awal yang ingin ditangani adalah dua komputer All-in-One yang menggunakan WiFi IndiHome, tetapi hasil pemeriksaan alamat IP publik berbeda: satu komputer menampilkan IPv4 dan IPv6, sedangkan komputer lainnya hanya menampilkan IPv6.

Aplikasi ini harus membantu menjawab pertanyaan berikut:

1. Apakah komputer memperoleh alamat IPv4 dari DHCP router?
2. Apakah alamat IPv4, gateway, DNS, atau status adapter berubah?
3. Kapan perubahan terjadi?
4. Proses, service, atau aktivitas sistem apa yang teramati di sekitar waktu perubahan?
5. Apakah koneksi IPv4 ke internet gagal meskipun IPv6 masih berfungsi?
6. Apakah ada aplikasi VPN, proxy, atau utilitas jaringan yang sedang aktif?

**Batas penting:** korelasi waktu bukan bukti bahwa suatu proses pasti menjadi penyebab. Windows dapat mengubah konfigurasi melalui service, driver, DHCP, kebijakan sistem, atau proses singkat yang tidak tertangkap oleh pemantauan biasa. Laporan harus membedakan fakta yang teramati dari dugaan penyebab.

---

## 2. Ruang lingkup versi pertama (MVP)

### Termasuk

- Berjalan sebagai Windows Service dan otomatis mulai saat Windows boot.
- Memantau seluruh adapter jaringan, termasuk WiFi dan Ethernet.
- Mendeteksi perubahan alamat IPv4 dan IPv6.
- Mendeteksi perubahan default gateway, DNS, DHCP, status adapter, dan konfigurasi proxy Windows.
- Mendeteksi koneksi internet IPv4 dan IPv6 secara terpisah.
- Mengambil snapshot proses aktif saat terjadi perubahan.
- Mengumpulkan event Windows yang relevan jika tersedia.
- Menulis log lokal dan riwayat ke SQLite.
- Mengirim ringkasan kejadian ke grup Telegram.
- Membagi pesan panjang menjadi beberapa pesan Telegram.
- Menyimpan antrean notifikasi jika internet atau Telegram sementara tidak tersedia.
- Melakukan rotasi log agar ukuran penyimpanan terkendali.

### Tidak termasuk pada MVP

- Mengubah atau memperbaiki konfigurasi IP secara otomatis.
- Mematikan IPv6 atau mengubah pengaturan DHCP.
- Menghentikan aplikasi yang dianggap mencurigakan.
- Mengambil isi trafik jaringan atau kata sandi.
- Mengirim seluruh daftar proses secara terus-menerus ke Telegram.
- Menjamin atribusi pelaku perubahan IP tanpa bukti audit yang memadai.

Versi pertama berfungsi sebagai **monitor dan alat investigasi**, bukan alat perbaikan otomatis.

---

## 3. Arsitektur sistem

```text
+----------------------------------------------------------+
|                  Windows 10 / Windows 11                 |
|                                                          |
|  +----------------------------------------------------+  |
|  |          ClinicNetworkService.exe                  |  |
|  |                                                    |  |
|  |  +-------------------+  +------------------------+ |  |
|  |  | Network Monitor   |  | Process Snapshot       | |  |
|  |  | - IP address      |  | - PID / nama proses    | |  |
|  |  | - Gateway         |  | - executable path      | |  |
|  |  | - DNS             |  | - waktu mulai          | |  |
|  |  | - DHCP            |  | - command line*        | |  |
|  |  | - Adapter status  |  | - parent process*      | |  |
|  |  +-------------------+  +------------------------+ |  |
|  |                                                    |  |
|  |  +-------------------+  +------------------------+ |  |
|  |  | Event Collector   |  | Connectivity Checker   | |  |
|  |  | - Windows Events  |  | - IPv4 test            | |  |
|  |  | - Service events  |  | - IPv6 test            | |  |
|  |  | - Process events* |  | - DNS resolution       | |  |
|  |  +-------------------+  +------------------------+ |  |
|  |                                                    |  |
|  |  +-------------------+  +------------------------+ |  |
|  |  | Event Correlator  |  | Telegram Notifier      | |  |
|  |  | - baseline        |  | - message formatting   | |  |
|  |  | - change detection|  | - message chunking     | |  |
|  |  | - evidence window |  | - retry / queue        | |  |
|  |  +-------------------+  +------------------------+ |  |
|  +----------------------------------------------------+  |
|             |                       |                    |
|             v                       v                    |
|      File logs + SQLite       HTTPS Telegram Bot API     |
+----------------------------------------------------------+
                                      |
                                      v
                              Grup Telegram Klinik
```

`*` Pengumpulan command line, parent process, dan event proses memerlukan izin serta konfigurasi tambahan. Command line dapat mengandung informasi sensitif; secara default jangan kirim nilai rahasia ke Telegram.

### Prinsip desain

1. Komponen pemantauan jaringan harus tetap berjalan meskipun Telegram tidak dapat diakses.
2. Pengiriman Telegram dilakukan melalui antrean terpisah agar koneksi internet yang putus tidak menghambat pemantauan.
3. Semua waktu dicatat dalam format ISO 8601 dengan zona waktu lokal dan, jika memungkinkan, UTC.
4. Setiap kejadian memiliki ID unik untuk menghubungkan log, database, dan notifikasi Telegram.
5. Perubahan dibandingkan dengan baseline terakhir yang valid, bukan hanya dengan nilai hard-coded.
6. Service tidak mengubah konfigurasi jaringan tanpa persetujuan operator.

---

## 4. Komponen dan teknologi C++

| Komponen | Teknologi yang disarankan | Fungsi |
|---|---|---|
| Windows Service | Windows Service API / SCM | Menjalankan program sebagai service |
| Informasi adapter dan IP | `GetAdaptersAddresses()` | Membaca IPv4, IPv6, gateway, DNS, DHCP, status adapter |
| Perubahan alamat IP | `NotifyUnicastIpAddressChange()` | Callback ketika alamat unicast berubah |
| Perubahan interface | `NotifyIpInterfaceChange()` | Memantau perubahan interface |
| Tabel routing | `GetIpForwardTable2()` | Memeriksa default route dan gateway |
| Proses aktif | Tool Help API / `EnumProcesses()` | Mengambil snapshot proses |
| Informasi executable | `QueryFullProcessImageNameW()` | Mendapatkan path executable |
| Windows Event Log | Windows Event Log API | Membaca event sistem dan jaringan |
| Service Windows | Service Control Manager API | Membaca status service terkait |
| Penyimpanan | SQLite | Riwayat kejadian dan antrean notifikasi |
| HTTP/HTTPS | WinHTTP | Mengakses Telegram Bot API |
| JSON | nlohmann/json atau parser setara | Membuat dan membaca payload JSON |
| Build | CMake + Visual Studio Build Tools | Build aplikasi x64 |

Utamakan API Windows bawaan untuk fungsi sistem. Library pihak ketiga harus dipin ke versi yang diketahui, diperiksa lisensinya, dan disertakan secara reproducible dalam proses build.

---

## 5. Detail modul

### 5.1 Network Monitor

Mengambil snapshot semua adapter dengan minimal data berikut:

- Nama adapter dan deskripsi.
- Interface GUID dan interface index.
- Jenis adapter (WiFi, Ethernet, virtual, dan lainnya jika dapat diketahui).
- Status operasional.
- MAC address, bila diperlukan untuk identifikasi lokal.
- IPv4 dan IPv6 yang terpasang.
- Prefix/subnet.
- Default gateway dan routing aktif.
- DNS server.
- DHCP enabled/disabled.
- Informasi DHCP lease bila tersedia.

Jangan menganggap semua alamat `169.254.x.x` sebagai koneksi normal. Alamat tersebut umumnya menunjukkan IPv4 link-local dan dapat menjadi petunjuk bahwa DHCP tidak berhasil.

### 5.2 Change Detector

Bandingkan snapshot baru dengan snapshot sebelumnya. Buat event jika terjadi perubahan pada:

- IPv4 ditambahkan, dihapus, atau diganti.
- IPv6 ditambahkan, dihapus, atau diganti.
- Default gateway berubah atau hilang.
- DNS server berubah.
- DHCP berubah status.
- Adapter terputus, dinonaktifkan, atau tersambung kembali.
- Default route berubah.
- Proxy sistem berubah, jika pemeriksaan proxy diaktifkan.

Contoh event:

```text
EVENT: IPV4_ADDRESS_REMOVED
TIME: 2026-12-14T19:42:08+07:00
ADAPTER: Wi-Fi
OLD_IPV4: 192.168.88.105
NEW_IPV4: -
GATEWAY: 192.168.88.1
DHCP: ENABLED
```

Gunakan debounce/coalescing agar perubahan yang terjadi berulang dalam beberapa detik tidak menghasilkan puluhan notifikasi. Simpan seluruh detail penting ke log, tetapi kirim ringkasan yang digabungkan ke Telegram.

### 5.3 Connectivity Checker

Pemeriksaan dilakukan secara terpisah agar status IP lokal tidak disamakan dengan status internet.

| Pemeriksaan | Tujuan |
|---|---|
| IPv4 lokal | Apakah adapter mempunyai IPv4 yang valid? |
| Default route IPv4 | Apakah tersedia jalur keluar IPv4? |
| Uji koneksi IPv4 | Apakah endpoint pengujian dapat dijangkau melalui IPv4? |
| IPv6 lokal | Apakah adapter memiliki IPv6? |
| Uji koneksi IPv6 | Apakah konektivitas IPv6 berfungsi? |
| DNS | Apakah nama domain dapat di-resolve? |

Untuk pengujian koneksi, gunakan endpoint HTTPS yang dikelola sendiri atau endpoint tepercaya yang dapat dikonfigurasi. Jangan hanya mengandalkan ping karena ICMP dapat diblokir.

Uji IPv4 dan IPv6 harus benar-benar memaksa keluarga alamat yang diuji. Hasil harus menyebutkan endpoint, waktu, dan status berhasil/gagal.

**Interpretasi penting:** situs pemeriksa IP publik dapat menampilkan IPv6 saja ketika koneksi IPv6 berfungsi tetapi jalur IPv4 tidak tersedia. Hal ini berbeda dari kondisi ketika komputer sama sekali tidak memiliki alamat IPv4 lokal.

### 5.4 Process Snapshot dan investigasi

Ketika perubahan jaringan terjadi:

1. Ambil snapshot proses aktif sesegera mungkin.
2. Catat PID, nama executable, path, waktu mulai, dan pengguna jika dapat dibaca.
3. Cari proses atau service yang berkaitan dengan VPN, proxy, firewall, DHCP, atau konfigurasi jaringan.
4. Ambil event Windows yang relevan dalam rentang waktu sebelum dan sesudah perubahan.
5. Hubungkan hasil berdasarkan waktu dan ID kejadian.

Nama proses yang dapat menjadi petunjuk, bukan otomatis dianggap berbahaya:

- `netsh.exe`
- `powershell.exe`
- `ipconfig.exe`
- `rasdial.exe`
- executable klien VPN
- executable pengelola proxy
- service jaringan Windows

Snapshot proses hanya menunjukkan proses yang masih hidup saat snapshot diambil. Proses singkat dapat sudah selesai. Untuk meningkatkan kemampuan investigasi, versi lanjutan dapat menggunakan ETW atau Windows Security Auditing untuk event pembuatan proses. Fitur tersebut perlu konfigurasi, hak akses, dan pengujian tersendiri.

Jangan mengaktifkan pencatatan command line penuh secara default. Jika diaktifkan, lakukan penyaringan terhadap token, password, URL bertoken, dan argumen sensitif sebelum disimpan atau dikirim.

### 5.5 Event Collector

Kumpulkan event dari sumber Windows yang relevan, misalnya log System dan kanal operasional jaringan yang tersedia pada versi Windows terkait.

Rancangan implementasi:

- Daftar kanal dan provider yang tersedia diperiksa saat instalasi.
- Simpan nama kanal, provider, Event ID, waktu, level, dan ringkasan event.
- Jangan mengasumsikan Event ID tertentu berlaku sama di semua versi Windows.
- Sediakan konfigurasi kanal/provider agar dapat disesuaikan setelah pengujian di komputer klinik.
- Jika event tidak tersedia atau akses ditolak, catat keterbatasannya; jangan menghentikan service.

---

## 6. Desain log lokal

Struktur direktori yang disarankan:

```text
C:\ProgramData\ClinicNetworkGuard\
├── config\
│   └── config.ini
├── logs\
│   ├── service.log
│   ├── network.log
│   ├── process.log
│   ├── eventlog.log
│   └── telegram.log
├── database\
│   └── network_history.db
└── queue\
    └── pending-notifications\
```

### Format log

Gunakan format teks terstruktur, satu event per blok atau JSON Lines. JSON Lines lebih mudah diproses oleh program lain.

Contoh:

```json
{"time":"2026-12-14T19:42:08+07:00","event_id":"evt-unique-id","type":"IPV4_REMOVED","adapter":"Wi-Fi","old_ipv4":"192.168.88.105","new_ipv4":null,"gateway":"192.168.88.1","dhcp":true}
```

### Rotasi dan retensi

Nilai awal yang disarankan:

- Maksimum satu file log: 10 MB.
- Simpan 10 file rotasi per kategori.
- Riwayat SQLite: 30–90 hari, dapat dikonfigurasi.
- Jangan menghapus event yang masih menunggu pengiriman Telegram.
- Catat kegagalan penulisan disk atau database ke Windows Event Log jika memungkinkan.

Semua batas harus dapat diubah melalui konfigurasi.

---

## 7. Integrasi Telegram

### 7.1 Cara kerja

1. Administrator membuat bot melalui BotFather.
2. Bot ditambahkan ke grup Telegram klinik.
3. Administrator memperoleh `chat_id` grup.
4. Token bot dan `chat_id` dimasukkan ke konfigurasi lokal.
5. Service mengirim notifikasi menggunakan HTTPS ke Telegram Bot API.
6. Jika pengiriman gagal, notifikasi disimpan ke antrean dan dicoba kembali.

Jangan menaruh token bot di source code, repository GitHub, atau file log. Batasi ACL file konfigurasi agar hanya Administrator dan akun service yang berwenang dapat membacanya. Pertimbangkan menyimpan token menggunakan Windows DPAPI.

### 7.2 Contoh notifikasi

```text
[CLINIC NETWORK GUARD]
STATUS: WARNING
COMPUTER: PENDAFTARAN-02
TIME: 2026-12-14 19:42:08 WIB

PERUBAHAN JARINGAN:
- IPv4 sebelumnya: 192.168.88.105
- IPv4 sekarang: Tidak tersedia
- IPv6: Tersedia
- Gateway IPv4: 192.168.88.1
- DHCP: Enabled

KONEKTIVITAS:
- IPv4 Internet: FAILED
- IPv6 Internet: OK
- DNS: OK

INVESTIGASI:
- Snapshot proses telah disimpan.
- Event Windows terkait sedang diperiksa.
- Belum ada proses yang dapat dipastikan sebagai penyebab.

Event ID: evt-unique-id
Log lokal: network.log
```

Notifikasi harus menyatakan fakta dan tingkat kepastian. Jangan menulis “Aplikasi X mengubah IP” hanya karena aplikasi itu kebetulan aktif.

### 7.3 Pemecahan pesan panjang

Telegram Bot API membatasi teks `sendMessage` hingga 4096 karakter setelah pemrosesan entitas. Agar aman, rancangan menggunakan batas internal **3.500 karakter Unicode per bagian**.

Aturan pemecahan:

1. Hitung panjang berdasarkan karakter Unicode, bukan jumlah byte UTF-8.
2. Jangan memotong di tengah rangkaian byte UTF-8.
3. Usahakan pemotongan pada batas baris atau paragraf.
4. Jika satu baris terlalu panjang, pecah pada batas karakter yang valid.
5. Beri nomor bagian dan total bagian.
6. Setiap bagian menyertakan ID event agar dapat disusun kembali.
7. Gunakan teks biasa pada MVP untuk menghindari masalah escaping Markdown/HTML.
8. Simpan status setiap bagian agar retry tidak mengirim ulang bagian yang sudah berhasil, sejauh status pengiriman dapat dipastikan.

Contoh:

```text
[CLINIC NETWORK GUARD]
EVENT: evt-unique-id
BAGIAN 1/3

...isi laporan...
```

```text
[CLINIC NETWORK GUARD]
EVENT: evt-unique-id
BAGIAN 2/3

...lanjutan laporan...
```

```text
[CLINIC NETWORK GUARD]
EVENT: evt-unique-id
BAGIAN 3/3

...lanjutan laporan...
```

Jika Telegram mengembalikan HTTP 429, ikuti nilai `retry_after`. Untuk gangguan sementara lain, gunakan exponential backoff dengan batas maksimum dan jitter. Jangan melakukan retry cepat tanpa batas.

### 7.4 Antrean pengiriman

Tabel antrean menyimpan:

- ID event.
- Nomor bagian dan total bagian.
- Isi pesan.
- Status: pending, sending, sent, failed.
- Jumlah percobaan.
- Waktu percobaan terakhir.
- Waktu pengiriman berhasil.
- Informasi error terakhir.

Notifikasi tidak boleh hilang hanya karena koneksi internet terputus. Setelah koneksi pulih, service mengirim antrean secara berurutan dengan jeda yang wajar.

---

## 8. Skema database SQLite

Rancangan tabel awal:

### `network_events`

| Kolom | Keterangan |
|---|---|
| id | Primary key |
| event_uuid | ID kejadian unik |
| timestamp | Waktu kejadian |
| computer_name | Nama komputer |
| adapter_id | Identitas adapter |
| event_type | Jenis perubahan |
| old_value | Nilai sebelum perubahan |
| new_value | Nilai sesudah perubahan |
| severity | Info, warning, critical |
| details_json | Detail tambahan |

### `network_snapshots`

Menyimpan snapshot berkala dan snapshot ketika perubahan terjadi: alamat IP, gateway, DNS, DHCP, status adapter, dan hasil uji konektivitas.

### `process_snapshots`

Menyimpan waktu pengambilan snapshot, PID, nama proses, executable path, waktu mulai, dan informasi lain yang diizinkan konfigurasi.

### `windows_events`

Menyimpan event Windows terpilih beserta kanal, provider, Event ID, waktu, dan ringkasan.

### `telegram_queue`

Menyimpan pesan yang akan dikirim, nomor bagian, status, retry count, dan waktu pengiriman.

Gunakan transaksi SQLite dan mode WAL jika sesuai. Tangani database busy, disk penuh, dan database rusak agar service tidak crash tanpa catatan.

---

## 9. Contoh konfigurasi

Contoh `config.ini` (nilai token dan chat ID harus diisi sendiri):

```ini
[general]
computer_label=PENDAFTARAN-02
timezone=Asia/Jakarta
log_level=INFO
startup_snapshot=true

[monitor]
network_change_notifications=true
process_snapshot_on_change=true
snapshot_interval_seconds=300
connectivity_check_interval_seconds=120
event_correlation_window_seconds=60
debounce_seconds=5

[connectivity]
test_ipv4=true
test_ipv6=true
test_dns=true
ipv4_test_url=https://example.invalid/ipv4-health
ipv6_test_url=https://example.invalid/ipv6-health
timeout_seconds=8

[logging]
max_file_size_mb=10
rotated_files=10
retention_days=90

[telegram]
enabled=true
bot_token=ISI_TOKEN_BOT
chat_id=ISI_CHAT_ID
max_message_chars=3500
retry_max_attempts=0
retry_initial_seconds=10
retry_max_seconds=900

[privacy]
collect_command_line=false
collect_executable_path=true
send_process_list_to_telegram=false
redact_secrets=true
```

`example.invalid` hanya placeholder. Ganti dengan endpoint pemeriksaan yang benar-benar tersedia dan mendukung IPv4/IPv6 sesuai pengujian.

Untuk produksi, token Telegram sebaiknya tidak disimpan sebagai teks biasa dalam `config.ini`. Gunakan DPAPI atau mekanisme secret storage Windows, dengan ACL yang ketat.

---

## 10. Keamanan dan hak akses

- Service dijalankan dengan akun khusus berhak minimum yang masih cukup untuk fungsi pemantauan.
- Hindari menjalankan seluruh service sebagai LocalSystem kecuali API atau akses yang dibutuhkan memang mengharuskannya.
- Direktori ProgramData, database, log, dan konfigurasi diberi ACL yang sesuai.
- Token Telegram tidak boleh masuk log.
- Validasi sertifikat TLS harus aktif; jangan menonaktifkan verifikasi sertifikat.
- Jangan membuka port inbound pada komputer klinik.
- Batasi bot hanya mengirim ke grup yang ditentukan.
- Jangan mengirim data pasien, isi aplikasi klinik, atau informasi pribadi yang tidak diperlukan.
- Log proses dapat mengandung nama pengguna atau path personal; atur retensi dan aksesnya.
- Catat perubahan konfigurasi aplikasi dan kegagalan keamanan.
- Pastikan installer dan binary ditandatangani jika sertifikat code signing tersedia.

---

## 11. Siklus hidup Windows Service

Service harus menangani:

- `SERVICE_CONTROL_STOP`: menghentikan callback, menyelesaikan penulisan data, dan menutup database.
- `SERVICE_CONTROL_SHUTDOWN`: melakukan shutdown teratur.
- Koneksi Telegram gagal: monitoring lokal tetap berjalan.
- SQLite gagal: tulis fallback ke file log jika memungkinkan.
- Adapter belum tersedia saat boot: tunggu dan coba lagi.
- Perubahan jaringan saat boot: buat baseline awal lalu catat perubahan berikutnya.
- Crash: konfigurasi Service Control Manager untuk restart dengan jeda, tanpa restart loop agresif.

Service tidak boleh menganggap konfigurasi pertama setelah instalasi sebagai perubahan mencurigakan. Buat baseline awal dan catat sebagai `INITIAL_SNAPSHOT`.

---

## 12. Rencana implementasi bertahap

### Tahap 1 — Network monitor lokal

- Buat project C++ x64 dengan CMake.
- Implementasikan Windows Service.
- Baca adapter, IPv4, IPv6, gateway, DNS, dan DHCP.
- Simpan baseline.
- Gunakan callback perubahan alamat/interface.
- Tulis event ke file log.
- Uji pada Windows 10 dan 11.

**Hasil:** service mampu mendeteksi dan mencatat perubahan jaringan tanpa Telegram.

### Tahap 2 — SQLite dan process snapshot

- Tambahkan SQLite.
- Simpan event dan snapshot.
- Ambil snapshot proses ketika terjadi perubahan.
- Catat executable path dan PID.
- Tambahkan pembacaan event Windows yang relevan.
- Tambahkan korelasi waktu dan penanda tingkat kepastian.

**Hasil:** tersedia bahan investigasi lokal.

### Tahap 3 — Telegram

- Tambahkan konfigurasi bot.
- Implementasikan HTTPS menggunakan WinHTTP.
- Implementasikan antrean SQLite.
- Implementasikan pemecahan pesan 3.500 karakter.
- Implementasikan retry, penanganan HTTP 429, dan pencatatan status.

**Hasil:** ringkasan kejadian sampai ke grup Telegram.

### Tahap 4 — Uji diagnostik IPv4/IPv6

- Uji IPv4 dan IPv6 secara terpisah.
- Uji DNS.
- Uji perubahan gateway dan DHCP.
- Uji saat WiFi diputus dan disambungkan.
- Uji saat router restart.
- Uji saat IPv4 tidak tersedia tetapi IPv6 aktif.

**Hasil:** laporan dapat membedakan masalah IP lokal, routing, DNS, dan konektivitas internet.

### Tahap 5 — Installer dan deployment

- Buat installer untuk memasang binary, konfigurasi, dan database.
- Daftarkan Windows Service.
- Atur startup otomatis.
- Atur ACL direktori.
- Sediakan perintah install, uninstall, status, dan test Telegram.
- Sediakan dokumentasi troubleshooting dan upgrade.

**Hasil:** paket siap dipasang pada dua komputer pendaftaran.

---

## 13. Skenario pengujian penerimaan

| No. | Skenario | Hasil yang diharapkan |
|---:|---|---|
| 1 | Komputer boot normal | Baseline dibuat dan dicatat |
| 2 | WiFi diputus | Adapter/disconnect event tercatat |
| 3 | WiFi disambungkan kembali | Status dan IP baru tercatat |
| 4 | DHCP gagal memberi IPv4 | IPv4 tidak tersedia atau link-local terdeteksi |
| 5 | Gateway berubah | Perubahan gateway tercatat |
| 6 | DNS berubah | Perubahan DNS tercatat |
| 7 | IPv4 internet gagal, IPv6 berhasil | Status konektivitas dipisahkan |
| 8 | Telegram tidak dapat diakses | Event tetap tersimpan dan masuk antrean |
| 9 | Pesan melebihi batas | Pesan terbagi dan setiap bagian berurutan |
| 10 | Service dihentikan normal | Database dan log ditutup dengan aman |
| 11 | Komputer restart | Service hidup kembali dan monitoring berlanjut |
| 12 | Proses singkat menjalankan perintah jaringan | Terdeteksi hanya jika sumber audit proses yang sesuai aktif; jika tidak, keterbatasan dicatat |

Lakukan pengujian di komputer percobaan terlebih dahulu sebelum dipasang pada komputer pendaftaran yang sedang digunakan.

---

## 14. Indikator keberhasilan

MVP dianggap berhasil jika:

1. Service berjalan otomatis setelah Windows boot.
2. Perubahan IPv4, IPv6, gateway, DNS, DHCP, dan status adapter tercatat.
3. Kondisi IPv4 dan IPv6 internet dapat dibedakan.
4. Event tetap tercatat ketika Telegram offline.
5. Notifikasi antrean terkirim setelah koneksi pulih.
6. Pesan panjang terbagi menjadi beberapa pesan yang valid dan berurutan.
7. Service tidak crash ketika adapter hilang atau jaringan berubah berulang.
8. Laporan tidak menyatakan proses tertentu sebagai penyebab tanpa bukti yang cukup.
9. Log dapat digunakan untuk membandingkan kondisi komputer hitam dan putih.

---

## 15. Rekomendasi akhir

Bangun **Clinic Network Guard sebagai Windows Service C++ x64**, dengan urutan prioritas:

1. Monitoring jaringan dan pencatatan lokal.
2. SQLite untuk histori dan antrean notifikasi.
3. Snapshot proses serta pengumpulan Windows Event Log.
4. Pengujian konektivitas IPv4/IPv6.
5. Telegram Bot dengan pemecahan pesan otomatis.
6. Installer dan deployment pada kedua komputer.

Untuk kasus komputer putih, bukti paling penting yang harus dikumpulkan pertama kali adalah:

- IPv4 lokal pada adapter WiFi.
- Status DHCP.
- Default gateway IPv4.
- DNS server.
- Hasil uji konektivitas IPv4 dan IPv6.
- Waktu ketika IPv4 hilang atau berubah.

Dengan data tersebut, kita dapat membedakan apakah masalah berasal dari DHCP/router IndiHome, adapter/driver Windows, konfigurasi lokal, atau jalur internet IPv4. Pemantauan proses dan event Windows kemudian membantu mempersempit kemungkinan penyebab.

**Prinsip utama proyek:** kumpulkan bukti terlebih dahulu, laporkan secara akurat, dan jangan mengubah konfigurasi jaringan secara otomatis.
