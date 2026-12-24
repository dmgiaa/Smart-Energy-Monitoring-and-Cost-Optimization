IOT ENERGY MONITORING DASHBOARD - AI WEEKLY FORECAST EDITION

Isi paket:
- index.html: satu dashboard dengan login dan dua role:
  - Teknisi: Device Monitoring, Live Telemetry, Data History, dan Device Diagnostics.
  - Pemilik Rumah: Overview, Live Monitoring, Energy History, dan Weekly Forecast.
- README.txt: petunjuk deployment, akun demo, dan ringkasan integrasi.

API Worker:
https://iot-energy-api.defimigia.workers.dev

Endpoint yang digunakan:
- GET /api/health
- GET /api/telemetry/latest?room_id=R101
- GET /api/telemetry/history?room_id=R101&limit=50
- GET /api/summary
- GET /api/predictions/r101

Perbaikan Weekly Forecast:
- Memetakan nama field sesuai respons aktual GET /api/predictions/r101.
- Model ditampilkan sebagai Linear Regression berdasarkan model_type=machine_learning.
- Jumlah hari pelatihan membaca training_days.
- Jumlah sampel pelatihan membaca training_samples.
- Total mingguan membaca weekly_total_kwh.
- Grafik dan tabel membaca daily_forecast.
- Periode membaca forecast_start_date dan forecast_end_date.
- Tanggal observasi terakhir diturunkan dari satu hari sebelum forecast_start_date,
  sesuai kontrak prediksi backend yang memulai forecast pada hari setelah observasi terakhir.
- Status experimental_low ditampilkan sebagai "Eksperimental - rendah".
- Informasi validasi ditampilkan secara jujur sebagai belum tersedia. Dashboard
  tidak mengarang MAE/RMSE atau akurasi validasi yang tidak dikirim endpoint GET.
- Tombol "Muat ulang data" hanya mengambil ulang prediksi tersimpan dari API.
  Tombol ini tidak memicu pelatihan ulang dan tidak mengekspos ML_API_TOKEN.

Keamanan:
- DEVICE_TOKEN dan ML_API_TOKEN tidak disimpan di frontend.
- Dashboard hanya memanggil endpoint GET.
- Jangan memasukkan token rahasia ke index.html.

Deployment Cloudflare Pages:
1. Ekstrak ZIP.
2. Pastikan index.html berada di root folder hasil ekstraksi.
3. Buka Cloudflare Dashboard > Workers & Pages.
4. Pilih project Pages: iot-energy-dashboard.
5. Gunakan metode deployment yang sudah dipakai project, lalu unggah folder
   hasil ekstraksi yang berisi index.html.
6. Tunggu deployment selesai.
7. Buka website, tekan Ctrl+F5, lalu pilih Weekly Forecast.

Pemeriksaan setelah deploy:
- Model terpilih: Linear Regression.
- Hari pelatihan tersedia: sesuai training_days dari API.
- Data terakhir: satu hari sebelum forecast_start_date.
- Sampel pelatihan: sesuai training_samples dari API.
- Total mingguan: sesuai weekly_total_kwh.
- Grafik dan tabel: tujuh item dari daily_forecast.
- Keandalan: Eksperimental - rendah (jika API mengirim experimental_low).

Backend tidak perlu diubah untuk perbaikan frontend ini. Prediksi baru tetap
dihasilkan oleh backend sesuai jadwal otomatis, sedangkan tombol di dashboard
mengambil ulang hasil prediksi yang telah tersimpan.


Perbaikan status perangkat Online/Offline:
- Status konektivitas memprioritaskan received_at dari database/API, bukan reading_at dari jam ESP32.
- received_at berformat SQLite UTC dan dikonversi secara eksplisit sebagai UTC.
- Perangkat dianggap online jika data diterima dalam 15 menit terakhir, dengan toleransi perbedaan jam hingga 2 menit.
- Ambang 15 menit disesuaikan dengan pola sekitar 144 pembacaan per hari (sekitar satu pembacaan tiap 10 menit).
- Jika received_at tidak tersedia, dashboard menggunakan reading_at sebagai fallback.
- Perubahan ini hanya pada frontend; Worker API, database, ESP32, dan AI Linear Regression tidak diubah.


LOGIN DAN PEMBAGIAN ROLE (DEMO)
Aplikasi menggunakan satu file index.html, satu deployment Cloudflare Pages,
satu API Worker, dan satu database. Identitas R101 serta ESP32-R101 tetap
dipertahankan. Login hanya mengatur tampilan menu/halaman berdasarkan role.

Akun demo Teknisi:
- Username: Teknisi
- Password: teknisi_r101

Akun demo Pemilik Rumah:
- Username: Pemilik R101
- Password: pemilik_r101

Menu Teknisi:
- Device Monitoring
- Live Telemetry
- Data History
- Device Diagnostics (status API Worker, device ID, status sensor, dan waktu
  telemetri terakhir)

Menu Pemilik Rumah:
- Overview
- Live Monitoring
- Energy History
- Weekly Forecast

Kedua role menggunakan data telemetri dan backend yang sama. Forecast hanya
ditampilkan untuk Pemilik Rumah. Teknisi tidak mendapat menu Weekly Forecast.

BATASAN KEAMANAN PENTING
Fitur login pada paket ini adalah login DEMO sisi frontend untuk demonstrasi
pemisahan tampilan role. Daftar akun dan password tersimpan di JavaScript
frontend sehingga dapat dilihat melalui source website. Session menggunakan
sessionStorage browser. Karena itu, login ini BUKAN autentikasi produksi dan
tidak boleh dianggap sebagai perlindungan data atau kontrol akses keamanan.
Pengunjung yang memahami browser developer tools dapat melewati pembatasan
tampilan.

Untuk penggunaan nyata dengan keamanan akun, autentikasi dan pemeriksaan role
harus dipindahkan ke sisi server (misalnya Cloudflare Worker), password harus
disimpan dalam bentuk hash, session harus menggunakan mekanisme server-side
yang aman, dan endpoint API yang dilindungi harus memvalidasi identitas serta
role. Paket ini tidak mengubah Worker API, Cloudflare D1, firmware ESP32,
token perangkat, maupun layanan ML.

CARA UJI
1. Ekstrak ZIP dan deploy folder yang berisi index.html ke project Cloudflare
   Pages yang sama.
2. Buka dashboard. Halaman login akan tampil.
3. Login menggunakan akun Teknisi untuk melihat menu Device Monitoring,
   Live Telemetry, dan Data History.
4. Logout, lalu login menggunakan akun Pemilik Rumah untuk melihat Overview,
   Live Monitoring, Energy History, dan Weekly Forecast.
5. Pastikan data tetap berasal dari API R101 yang sama.

Catatan: akun di atas adalah akun demonstrasi. Ganti atau hapus mekanisme demo
ini sebelum dashboard digunakan sebagai sistem autentikasi produksi.


TAMPILAN DAN MODE TEMA
- Dashboard menyediakan tombol Mode Gelap / Mode Terang pada halaman login
  dan dashboard.
- Pilihan tema disimpan di browser sehingga tetap digunakan saat halaman dibuka
  kembali pada browser yang sama.
- Tema awal adalah terang apabila pengguna belum pernah memilih tema.
- Ditambahkan latar virtual grid yang samar, animasi masuk ringan pada kartu
  dan pergantian halaman, serta efek hover.
- Animasi mengikuti pengaturan reduced motion pada perangkat.
- Pembaruan ini hanya mengubah frontend. Endpoint API, Worker, D1, firmware
  ESP32-R101, akun demo, dan model prediksi tidak diubah.


WATTWISE R101 — SMART HOME ENERGY INTELLIGENCE
Pembaruan identitas dan tampilan:
- Nama antarmuka aplikasi: WATTWISE — Smart Home Energy · R101.
- Halaman login menjelaskan fungsi aplikasi: memantau parameter listrik,
  memahami riwayat konsumsi energi, dan melihat prediksi konsumsi 7 hari.
- Ilustrasi rumah, petir, serta jalur aliran energi bersifat visual/dekoratif.
  Ilustrasi tidak menggantikan data sensor atau menyatakan perangkat sedang online.
- Dashboard menampilkan banner Smart Home Energy Intelligence untuk
  memperjelas konteks aplikasi.
- Tombol tema menggunakan label bahasa Inggris: Dark dan Light.
- Dark mode menggunakan latar navy gelap, panel kontras, teks terang,
  serta aksen electric blue dan cyan.
- Light mode tetap tersedia.
- Akun demo tetap:
  Teknisi: username Teknisi, password teknisi_r101.
  Pemilik Rumah: username Pemilik R101, password pemilik_r101.
- Identitas Home ID R101, Device ID ESP32-R101, API Worker, D1,
  dan alur telemetri/prediksi tidak diubah.
Catatan: autentikasi masih berupa prototipe frontend, bukan keamanan produksi.


ACCOUNT PROFILE & DARK MODE LEGIBILITY UPDATE
- Tombol identitas akun di topbar sekarang dapat diklik untuk membuka panel
  Identitas Akun.
- Panel menampilkan username, role, Home ID R101, Device ID ESP32-R101,
  dan status sesi.
- Password selalu disamarkan; aplikasi tidak menampilkan nilai password.
- Tanggal pendaftaran ditandai "Tidak tercatat" karena akun demo tidak
  menyimpan metadata tanggal pembuatan. Tanggal tidak direkayasa.
- Panel dapat ditutup melalui tombol X, klik area luar, atau tombol Escape.
- Label Tegangan, Arus, Daya, Energi, satuan V/A/W/kWh, dan keterangan kartu
  dibuat lebih terang pada Dark Mode untuk meningkatkan keterbacaan.
- Perubahan hanya pada frontend. Menu, role, API Worker, database D1,
  ESP32-R101, dan prediksi tetap dipertahankan.


FIRST TELEMETRY ARRIVAL DATE
- Label "Tanggal pendaftaran" pada panel identitas diganti menjadi
  "Data pertama masuk".
- Saat panel identitas dibuka, frontend meminta riwayat telemetry R101
  dengan limit 10.000 dan membandingkan jumlah baris yang diterima dengan
  total rekaman dari respons history/summary.
- Tanggal hanya ditampilkan sebagai terverifikasi jika riwayat yang diterima
  mencakup seluruh jumlah rekaman yang dilaporkan API.
- Timestamp yang digunakan adalah received_at paling awal, yaitu waktu
  penerimaan data oleh Worker/database, dikonversi ke zona Asia/Jakarta (WIB).
- reading_at tidak digunakan sebagai pengganti received_at.
- Jika API membatasi jumlah riwayat, total tidak tersedia, atau received_at
  tidak tersedia, panel akan menampilkan status belum dapat diverifikasi,
  bukan tanggal perkiraan.
- Tidak ada perubahan pada Worker, D1, firmware, akun, role, atau endpoint.
