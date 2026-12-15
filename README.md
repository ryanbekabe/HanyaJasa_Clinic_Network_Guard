# Clinic Network Guard

Windows Service C++ x64 untuk memantau perubahan jaringan pada komputer klinik.

## Cakupan MVP tahap 1

- Baseline jaringan saat startup.
- Deteksi IPv4, IPv6, gateway, DNS, DHCP, status adapter, dan route default.
- Log JSON Lines lokal dengan rotasi berdasarkan ukuran.
- Mode `--console` untuk pengujian tanpa instalasi service.
- Perintah install, uninstall, dan status service.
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

Jalankan `ClinicNetworkGuard.exe --check-update` untuk memeriksa versi terbaru secara manual. Pembaruan otomatis hanya berjalan saat program beroperasi sebagai Windows Service. Versi lama yang belum menyertakan updater harus diperbarui satu kali secara manual ke release yang memiliki fitur ini.

## Jalankan untuk pengujian

```powershell
.\build\Release\ClinicNetworkGuard.exe --console
```

Tekan Enter atau Ctrl+C untuk menghentikan mode console.

## Instalasi sebagai service

Jalankan PowerShell sebagai Administrator:

```powershell
.\build\Release\ClinicNetworkGuard.exe --install
.\build\Release\ClinicNetworkGuard.exe --status
```

Hapus service:

```powershell
.\build\Release\ClinicNetworkGuard.exe --uninstall
```

## Konfigurasi

Salin `config/config.ini.example` ke:

```text
C:\ProgramData\ClinicNetworkGuard\config\config.ini
```

Nilai default digunakan jika file tidak ditemukan.
