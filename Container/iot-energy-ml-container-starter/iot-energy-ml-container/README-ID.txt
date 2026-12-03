IOT ENERGY ML CONTAINER
=======================

Tujuan
------
Proyek ini membuat Worker Cloudflare baru bernama `iot-energy-ml`.
Worker tersebut menjadi pintu masuk ke Python FastAPI yang berjalan di
Cloudflare Container. Container menjalankan scikit-learn untuk prediksi
konsumsi listrik tujuh hari.

PENTING
-------
1. Proyek ini TERPISAH dari Worker lama `iot-energy-api`.
2. Jangan menghapus atau mengganti Worker lama.
3. Jangan mengubah database D1 yang sudah ada.
4. Container menerima riwayat harian melalui endpoint POST /predict.
   Integrasi pengiriman data dari Worker lama dilakukan pada tahap berikutnya.
5. Dengan data saat ini yang baru sekitar 13 hari, model sengaja belum dilatih.
   Model memerlukan minimal 60 hari berurutan untuk mulai melatih dan menguji
   prediksi tujuh hari. Ini mencegah klaim akurasi dari data yang terlalu sedikit.

ISI FOLDER
----------
- Dockerfile       : resep image Linux untuk Python ML.
- app.py           : FastAPI dan model RandomForestRegressor.
- requirements.txt : pustaka Python.
- wrangler.jsonc   : konfigurasi Worker dan Cloudflare Container.
- src/index.js     : Worker gateway dan Durable Object Container.
- package.json     : perintah npm/Wrangler.

PERSIAPAN WINDOWS
-----------------
1. Install Node.js LTS: https://nodejs.org/
2. Install Docker Desktop: https://www.docker.com/products/docker-desktop/
3. Buka Docker Desktop dan tunggu sampai statusnya Running.
4. Install Visual Studio Code bila belum tersedia.
5. Ekstrak ZIP ini ke folder sederhana, misalnya:
   C:\iot-energy-ml

BUKA TERMINAL
-------------
1. Buka folder C:\iot-energy-ml di Visual Studio Code.
2. Pilih Terminal > New Terminal.
3. Pastikan terminal berada di folder proyek ini.

PERIKSA NODE DAN DOCKER
-----------------------
Jalankan satu per satu:

node --version
npm --version
docker --version
docker info

Perintah `docker info` harus selesai tanpa pesan Cannot connect to the Docker daemon.
Jika gagal, buka Docker Desktop, tunggu sampai Running, lalu ulangi `docker info`.

INSTALL WRANGLER
----------------
Jalankan:

npm install

LOGIN CLOUDFLARE
----------------
Jalankan:

npx wrangler login

Browser akan terbuka untuk otorisasi. Pilih akun Cloudflare yang sama dengan
akun yang memiliki Workers Paid.

Periksa akun:

npx wrangler whoami

DEPLOY CONTAINER
----------------
Pastikan Docker Desktop tetap Running, kemudian jalankan:

npx wrangler deploy

Wrangler akan mengunggah Worker, membangun image Docker, mengirim image ke
Cloudflare, dan menyiapkan Container. Deployment pertama dapat memerlukan
waktu beberapa menit.

PERIKSA STATUS CONTAINER
------------------------
Jalankan:

npx wrangler containers list

Untuk melihat image:

npx wrangler containers images list

TES HEALTH
----------
Setelah deployment selesai dan provisioning Container sudah siap, buka:

https://iot-energy-ml.<SUBDOMAIN_CLOUDFLARE_KAMU>.workers.dev/health

Ganti bagian subdomain dengan alamat workers.dev yang ditampilkan Wrangler.

Respons yang diharapkan memuat:
- "ok": true
- "service": "iot-energy-ml"
- "runtime": "python"
- "ml_library": "scikit-learn"
- "model": "RandomForestRegressor"
- "minimum_history_days": 60

PENGAMAN ENDPOINT PREDIKSI
--------------------------
Sebelum endpoint POST /predict dipakai, buat token rahasia.

Jalankan:

npx wrangler secret put ML_API_TOKEN

Wrangler akan meminta nilai rahasia. Buat token panjang dan acak, simpan aman,
dan jangan kirim token tersebut di screenshot atau chat. Token yang sama nanti
akan dipasang sebagai secret pada Worker lama `iot-energy-api`.

Endpoint POST /predict memerlukan header:
Authorization: Bearer <TOKEN_RAHASIA>

KONTRAK REQUEST /predict
------------------------
{
  "history": [
    {"date": "2026-11-01", "kwh": 2.35},
    {"date": "2026-11-02", "kwh": 2.61}
  ]
}

Contoh di atas hanya menunjukkan format. Model memerlukan setidaknya 60 hari
data harian valid dan berurutan. Jika belum cukup, API mengembalikan status
insufficient_training_data tanpa mengklaim model telah dilatih.

CATATAN MODEL
-------------
Model awal menggunakan RandomForestRegressor dari scikit-learn dengan fitur:
- konsumsi hari sebelumnya (lag 1, 2, 3, dan 7 hari)
- rata-rata bergerak 3 dan 7 hari
- simpangan baku 7 hari
- hari dalam minggu
- penanda akhir pekan

Prediksi tujuh hari dibuat secara recursive: hasil prediksi hari sebelumnya
menjadi salah satu masukan untuk hari berikutnya.

Model dilatih ulang saat endpoint prediksi dipanggil dengan riwayat terbaru.
Versi awal belum menyimpan model terlatih secara permanen. Integrasi D1 dan
penjadwalan pelatihan akan dikerjakan setelah health check Container berhasil.

BIAYA
-----
Cloudflare Containers menggunakan kuota dan tarif berdasarkan pemakaian
CPU, memori, disk, serta Durable Objects. Periksa:
https://developers.cloudflare.com/containers/platform/pricing/

Jangan menganggap semua pemakaian pasti termasuk dalam biaya dasar Workers Paid.
Pantau penggunaan dan billing Cloudflare.
