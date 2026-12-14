# Clinic Network Guard

Windows Service C++ x64 untuk memantau perubahan jaringan pada komputer klinik.

## Cakupan MVP tahap 1

- Baseline jaringan saat startup.
- Deteksi IPv4, IPv6, gateway, DNS, DHCP, status adapter, dan route default.
- Log JSON Lines lokal dengan rotasi berdasarkan ukuran.
- Mode `--console` untuk pengujian tanpa instalasi service.
- Perintah install, uninstall, dan status service.

## Build

Gunakan Visual Studio 2022 dengan Desktop development with C++:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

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
