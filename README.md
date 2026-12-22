# EWS New — Early Warning System

Sistem monitoring banjir berbasis ESP32, PHP, MySQL, dashboard multi-lokasi, CCTV, dan sensor DHT11.

## Fitur

- Dashboard semua lokasi secara langsung, tanpa memilih lokasi terlebih dahulu.
- Status banjir digital: `AMAN` atau `BANJIR`.
- Status perangkat `ONLINE` atau `OFFLINE` berdasarkan data terakhir.
- Suhu dan kelembapan dari DHT11.
- CCTV HLS per lokasi.
- Riwayat pembacaan perangkat.
- Wi-Fi manager custom pada ESP32.
- Token API berbeda untuk setiap perangkat.
- Admin login, pengelolaan perangkat, lokasi, dan CCTV.

## URL aplikasi lokal

| Halaman | URL |
| --- | --- |
| Dashboard | `http://localhost/ews-new/` |
| Riwayat data | `http://localhost/ews-new/pages/riwayat.php` |
| Setup admin pertama | `http://localhost/ews-new/admin/setup.php` |
| Login admin | `http://localhost/ews-new/admin/login.php` |
| Beranda admin | `http://localhost/ews-new/admin/index.php` |

Untuk ESP32, jangan menggunakan `localhost`. Gunakan alamat IPv4 komputer Laragon. Contoh pada jaringan saat ini:

```text
http://10.10.10.76/ews-new/api/ingest.php
```

Alamat IP dapat berubah bila jaringan berubah.

## Struktur proyek

```text
ews-new/
├── admin/                  Login dan pengelolaan admin
├── api/                    Endpoint data perangkat dan dashboard
├── assets/                 CSS dan JavaScript
├── config/                 Koneksi MySQL
├── database/               Skema dan migrasi database
├── includes/               Sidebar dashboard
├── pages/                  Dashboard dan riwayat
├── PROGRAM_EWS/
│   └── NEW_WIFI_MANAGER/
│       └── NEW_WIFI_MANAGER.ino
└── tools/                  Utilitas registrasi perangkat CLI lama
```

## Database

Database yang digunakan adalah `ews_new`.

Untuk instalasi baru:

1. Import `database/ews_new.sql`.
2. Import `database/migrate_dashboard.sql` satu kali untuk menambah lokasi, CCTV, akun admin, serta kolom DHT11.

> `migrate_dashboard.sql` pada kondisi saat ini dipakai satu kali. Jangan jalankan ulang setelah kolom berhasil dibuat karena perintah `ALTER TABLE` akan mencoba menambah kolom yang sama.

Tabel utama:

- `devices`: Device ID, lokasi, hash token, dan status aktif.
- `sensor_readings`: status banjir, suhu, kelembapan, serta waktu pembacaan.
- `locations`: lokasi yang ditampilkan di dashboard.
- `cctv_streams`: stream CCTV HLS per lokasi.
- `admin_users`: akun admin dengan password hash.

## Admin

Saat pertama kali digunakan, buka `admin/setup.php` untuk membuat akun admin.

Menu admin yang tersedia:

- **Perangkat & Token API**: membuat device dan token, mengganti token, mengaktifkan/nonaktifkan perangkat.
- **Lokasi**: menambah lokasi dashboard.
- **CCTV**: menambahkan URL HLS (`.m3u8`) pada lokasi.

Token hanya tampil ketika token dibuat atau diganti. Simpan token tersebut segera dan masukkan ke portal ESP32.

## Firmware ESP32

Sketch utama:

```text
PROGRAM_EWS/NEW_WIFI_MANAGER/NEW_WIFI_MANAGER.ino
```

### Library Arduino

Instal dari **Library Manager** Arduino IDE:

- `DHT sensor library` by Adafruit
- `Adafruit Unified Sensor` by Adafruit

Jangan gunakan `TinyDHT sensor library`; library itu tidak menyediakan `DHT.h` yang digunakan firmware ini.

### Pin I/O

| Fungsi | Pin ESP32 | Catatan |
| --- | --- | --- |
| Sensor banjir digital | GPIO 32 | `0 = AMAN`, `1 = BANJIR` |
| DHT11 DATA | GPIO 27 | Sensor suhu dan kelembapan |
| LED status | GPIO 2 | Sesuaikan jika board berbeda |
| Tombol BOOT | GPIO 0 | Mode konfigurasi Wi-Fi |

Koneksi DHT11 bare sensor, dengan sisi kisi-kisi menghadap pengguna dan kaki mengarah ke bawah:

```text
Pin 1 → 3.3V
Pin 2 → GPIO 27 (DATA)
Pin 3 → tidak digunakan
Pin 4 → GND
```

Tambahkan resistor pull-up `4.7K–10KΩ` antara pin 1 (3.3V) dan pin 2 (DATA).

### Wi-Fi manager

Pada kondisi awal, ESP membuat access point:

```text
SSID     : EWS-SETUP
Alamat   : http://192.168.4.1
```

Isi portal dengan:

- SSID Wi-Fi (gunakan input manual bila scan kosong).
- Password Wi-Fi.
- URL API.
- Device ID.
- Token API dari admin.
- Lokasi.

ESP32 hanya mendukung Wi-Fi 2,4 GHz. Bila SSID tidak terdeteksi, isi SSID secara manual; jaringan 5 GHz tidak dapat digunakan.

### Mengganti Wi-Fi atau token

Setelah ESP menyala, tekan dan tahan tombol **BOOT** selama 3 detik dalam 8 detik pertama. Jangan menahan BOOT saat reset karena GPIO 0 adalah pin bootloader.

Portal `EWS-SETUP` akan aktif. Saat menyimpan perubahan token, isi ulang juga password Wi-Fi karena password lama tidak ditampilkan kembali demi keamanan.

### LED status

- Menyala stabil: Wi-Fi tersambung.
- Kedip biasa: mencoba tersambung ke Wi-Fi tersimpan.
- Kedip dua kali berulang: mode setup/pairing aktif.

## API perangkat

Endpoint:

```text
POST /ews-new/api/ingest.php
```

Header wajib:

```text
X-API-Token: TOKEN_PERANGKAT
```

Payload yang dikirim firmware:

```text
device_id=EWS02
sensor_state=0
temperature=29.0
humidity=53.0
```

Keterangan respons:

- `201`: data berhasil disimpan.
- `403`: Device ID atau token API tidak cocok. Buat token baru dari admin, lalu simpan ulang konfigurasi ESP.
- Tidak ada respons API: ESP belum tersambung ke Wi-Fi atau URL API tidak dapat dijangkau.

## Interval pembaruan

- Sensor banjir: dibaca setiap 500 ms.
- DHT11: dibaca setiap 2 detik.
- Pengiriman data ke API: setiap 30 detik.
- Dashboard: mengambil data baru setiap 30 detik.
- Perangkat dianggap offline bila tidak ada data lebih dari 90 detik.

## Troubleshooting

| Gejala | Penyebab / solusi |
| --- | --- |
| `DHT.h: No such file or directory` | Install `DHT sensor library` by Adafruit, bukan TinyDHT. |
| `API response: 403` | Token pada ESP berbeda dengan hash token perangkat di database. Buat token baru melalui admin dan konfigurasi ulang ESP. |
| `Reason: 8 - ASSOC_LEAVE` | Wi-Fi belum tersambung; periksa SSID, password, dan pastikan jaringan 2,4 GHz. |
| Dashboard tidak menampilkan suhu | Pastikan Serial Monitor menampilkan `DHT11: ...` lalu `API response: 201`. |
| CCTV tidak tampil | Periksa URL HLS, akses jaringan, dan dukungan browser terhadap stream. |
