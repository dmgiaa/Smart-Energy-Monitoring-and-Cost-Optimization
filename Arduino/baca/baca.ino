/*
  Node monitoring energi kampus: ESP32-WROOM + PZEM-004T V3.0 100A.
  Versi rekap 10 menit: PZEM dibaca tiap 5 detik, lalu setiap 10 menit
  dikirim SATU data rekap yang berpusat pada kWh terpakai di periode itu.

  Pengiriman: HTTPS POST (JSON) ke Cloudflare Worker, tanpa MQTT.
  Library: PZEM004Tv30, ArduinoJson 7.x (WiFi, WiFiClientSecure, HTTPClient bawaan core ESP32).
  Board: ESP32 Dev Module. Serial Monitor: 115200.
  AC harus dirakit, ditutup, dan diperiksa teknisi sebelum pengujian.
  Tidak mengubah kalibrasi, alamat PZEM, atau counter energi.
*/
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <PZEM004Tv30.h>
#include <esp_system.h>
#include <sys/time.h>
#include <time.h>
#include <math.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

// ================= ISI KONFIGURASI INI =================
// true: kirim ke Cloudflare setelah isian lengkap; false: tes sensor via USB saja.
constexpr bool ENABLE_NETWORK = true;
const char WIFI_SSID[] = "Ade 5G";
const char WIFI_PASSWORD[] = "Ade93611";
// URL lengkap endpoint Worker, contoh:
// https://monitoring-energi-api.NAMA-AKUN.workers.dev/api/telemetry
const char WORKER_URL[] = "https://iot-energy-api.defimigia.workers.dev/api/telemetry";
// Harus sama persis dengan secret DEVICE_TOKEN di Worker. Jangan diunggah ke repo publik.
const char DEVICE_TOKEN[] = "f6291d04711ada81bb27268100412070fefaafe9d9a43bd2d3e4fe02ddeba8c805bc7c5b10d88a0fbd33a60361d9e1425f0b3e77bde9051474536ae3a2b84066";
// true = sertifikat HTTPS tidak diverifikasi. HANYA untuk uji coba awal.
// Untuk pemakaian sungguhan ubah ke false dan isi ROOT_CA di bawah.
constexpr bool ALLOW_INSECURE_TLS = true;
const char* ROOT_CA = nullptr;  // isi sertifikat root CA (PEM) domain Worker
// Contoh identitas; cocokkan dengan room_config pada backend.
// Node kedua wajib memakai DEVICE_ID dan ROOM_ID berbeda.
const char DEVICE_ID[] = "ESP32-R101";
const char ROOM_ID[] = "R101";
const char BUILDING_ID[] = "G1";
const char ROOM_TYPE[] = "kelas";
// Batas arus ruangan (A), sama dengan current_limit di backend.
// Dipakai untuk menghitung berapa lama arus terus-menerus di atas batas.
constexpr float CURRENT_LIMIT_A = 15.0f;
// Ganti dengan NTP kampus jika akses NTP Internet dibatasi.
const char NTP_SERVER_1[] = "id.pool.ntp.org";
const char NTP_SERVER_2[] = "time.google.com";
const char NTP_SERVER_3[] = "pool.ntp.org";
// =======================================================

constexpr uint8_t PZEM_RX_PIN = 16;  // ESP RX <- LV1/HV1 <- TX PZEM putih.
constexpr uint8_t PZEM_TX_PIN = 17;  // ESP TX -> LV2/HV2 -> RX PZEM merah.
constexpr uint32_t SAMPLE_INTERVAL_MS = 5000;      // baca PZEM tiap 5 detik
constexpr uint32_t WINDOW_MS = 10UL * 60UL * 1000UL; // kirim rekap tiap 10 menit
constexpr uint32_t RECONNECT_INTERVAL_MS = 20000;   // beri waktu Wi-Fi tersambung sebelum dicoba ulang
constexpr uint32_t RETRY_INTERVAL_MS = 15000;      // jeda sebelum mengirim ulang bila gagal
constexpr uint16_t HTTP_TIMEOUT_MS = 10000;
constexpr UBaseType_t QUEUE_CAPACITY = 144;        // 144 x 10 menit = cadangan 24 jam saat offline

// Satu rekap 10 menit
struct Window {
  uint32_t sequence;
  uint64_t startEpochMs, endEpochMs;   // 0 bila jam belum sinkron
  uint32_t durationMs;
  uint16_t samplesOk, samplesTotal;
  float energyStart, energyEnd, energyUsed;  // kWh
  bool counterReset;
  float vAvg, vMin, vMax;
  float iAvg, iMax;
  float pAvg, pMax;
  float fAvg, pfAvg;
  uint32_t overLimitMaxS;              // rentetan terlama arus > batas (detik)
  uint32_t droppedTotal;
};

PZEM004Tv30 pzem(Serial2, PZEM_RX_PIN, PZEM_TX_PIN);
QueueHandle_t windowQueue = nullptr;
bool networkingEnabled = false;  // kirim ke Worker
bool wifiEnabled = false;        // Wi-Fi + jam NTP (tetap jalan walau Worker belum diisi)
char bootId[33];
uint32_t lastWifiAttempt = 0;
uint32_t lastSendAttempt = 0;
bool hasPending = false;
Window pending;

// Deklarasi eksplisit menjaga kompatibilitas preprocessing sketch Arduino.
bool validIdentifier(const char* value);
bool configurationReady();
void makeBootId();
uint64_t nowEpochMs();
void samplerTask(void* parameter);
const char* wifiReason(wl_status_t st);
void maintainWifi();
void formatUtc(uint64_t epochMs, char* out, size_t cap);
void formatWib(uint64_t epochMs, char* out, size_t cap);
size_t encodeWindow(const Window& w, char* destination, size_t capacity);
const char* qualityOf(const Window& w);
int sendWindow(const Window& w);

bool validIdentifier(const char* value) {
  size_t n = strlen(value);
  if (n == 0 || n > 32) return false;
  for (size_t i = 0; i < n; ++i) {
    const char c = value[i];
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
          (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
  }
  return true;
}

bool configurationReady() {
  return ENABLE_NETWORK && strlen(WIFI_SSID) > 0 &&
    strncmp(WIFI_SSID, "ISI_", 4) != 0 &&
    strncmp(WIFI_PASSWORD, "ISI_", 4) != 0 &&
    strncmp(WORKER_URL, "https://", 8) == 0 &&
    strncmp(DEVICE_TOKEN, "ISI_", 4) != 0 &&
    validIdentifier(DEVICE_ID) && validIdentifier(ROOM_ID) &&
    validIdentifier(BUILDING_ID);
}

void makeBootId() {
  uint8_t bytes[16];
  esp_fill_random(bytes, sizeof(bytes));
  for (size_t i = 0; i < sizeof(bytes); ++i)
    snprintf(bootId + i * 2, 3, "%02x", bytes[i]);
  bootId[32] = '\0';
}

uint64_t nowEpochMs() {
  timeval now{};
  gettimeofday(&now, nullptr);
  // Jangan membuat tanggal palsu sebelum jam mendapat waktu yang masuk akal.
  if (now.tv_sec < 1704067200LL) return 0;
  return uint64_t(now.tv_sec) * 1000ULL + now.tv_usec / 1000ULL;
}

const char* qualityOf(const Window& w) {
  if (w.samplesOk == 0) return "sensor_error";
  if (!w.startEpochMs || !w.endEpochMs) return "time_unsynced";
  // Minimal 80% sampel valid agar kWh periode ini dianggap lengkap.
  if (w.samplesOk * 10 < w.samplesTotal * 8) return "incomplete";
  return "valid";
}

void samplerTask(void* parameter) {
  (void)parameter;
  TickType_t lastWake = xTaskGetTickCount();
  uint32_t sequence = 0, droppedTotal = 0;

  // Akumulator periode berjalan
  Window w{};
  double sumV = 0, sumI = 0, sumP = 0, sumF = 0, sumPF = 0;
  bool haveEnergy = false;
  uint32_t streakMs = 0, maxStreakMs = 0;
  uint32_t windowStartUptime = millis();
  uint64_t windowStartEpoch = nowEpochMs();
  uint64_t currentSlot = windowStartEpoch ? windowStartEpoch / WINDOW_MS : 0;
  w.vMin = INFINITY; w.vMax = -INFINITY;

  for (;;) {
    // ---------- 1. Baca PZEM ----------
    float v = pzem.voltage();
    float i = NAN, p = NAN, e = NAN, f = NAN, pf = NAN;
    if (isfinite(v)) {  // hindari enam kali timeout bila PZEM tidak membalas
      i = pzem.current(); p = pzem.power(); e = pzem.energy();
      f = pzem.frequency(); pf = pzem.pf();
    }
    const bool ok = isfinite(v) && isfinite(i) && isfinite(p) && isfinite(e) && isfinite(f) && isfinite(pf) &&
      v >= 80 && v <= 260 && i >= 0 && i <= 100 && p >= 0 && p <= 23000 &&
      e >= 0 && e <= 10000 && f >= 45 && f <= 65 && pf >= 0 && pf <= 1;

    w.samplesTotal++;
    if (ok) {
      w.samplesOk++;
      sumV += v; sumI += i; sumP += p; sumF += f; sumPF += pf;
      if (v < w.vMin) w.vMin = v;
      if (v > w.vMax) w.vMax = v;
      if (i > w.iMax) w.iMax = i;
      if (p > w.pMax) w.pMax = p;
      // Counter kWh PZEM: catat nilai awal & akhir periode, deteksi reset.
      if (!haveEnergy) { w.energyStart = e; haveEnergy = true; }
      else if (e < w.energyEnd) {  // counter turun = meter di-reset
        w.counterReset = true;
        w.energyUsed += w.energyEnd - w.energyStart;  // simpan pemakaian sebelum reset
        w.energyStart = 0;
      }
      w.energyEnd = e;
      // Rentetan arus di atas batas (untuk alert Threshold + Timer)
      if (i > CURRENT_LIMIT_A) { streakMs += SAMPLE_INTERVAL_MS; if (streakMs > maxStreakMs) maxStreakMs = streakMs; }
      else streakMs = 0;
      char wib[32];
      formatWib(nowEpochMs(), wib, sizeof(wib));
      Serial.printf("[%s] %.1f V | %.3f A | %.1f W | counter %.3f kWh | terpakai periode ini %.3f kWh\n",
        wib, v, i, p, e, w.energyUsed + (w.energyEnd - w.energyStart));
    } else {
      streakMs = 0;  // pembacaan putus: kontinuitas arus tidak terbukti
      Serial.println("[PZEM BELUM MEMBALAS / DATA TIDAK LENGKAP] periksa daya dan wiring setelah seluruh sumber diputus.");
    }

    // ---------- 2. Cek apakah periode 10 menit selesai ----------
    // Jam sinkron: periode mengikuti jam dinding (xx:00, xx:10, xx:20, ...).
    // Jam belum sinkron: periode dihitung dari uptime.
    const uint64_t nowMs = nowEpochMs();
    bool closeWindow;
    if (nowMs) {
      if (!currentSlot) { currentSlot = nowMs / WINDOW_MS; windowStartEpoch = nowMs; }
      closeWindow = (nowMs / WINDOW_MS) != currentSlot;
    } else {
      closeWindow = millis() - windowStartUptime >= WINDOW_MS;
    }

    if (closeWindow) {
      w.sequence = ++sequence;
      w.startEpochMs = windowStartEpoch;
      w.endEpochMs = nowMs;
      w.durationMs = millis() - windowStartUptime;
      if (w.samplesOk) {
        const float n = w.samplesOk;
        w.vAvg = sumV / n; w.iAvg = sumI / n; w.pAvg = sumP / n; w.fAvg = sumF / n; w.pfAvg = sumPF / n;
        w.energyUsed += w.energyEnd - w.energyStart;
        if (w.energyUsed < 0) w.energyUsed = 0;
      }
      w.overLimitMaxS = maxStreakMs / 1000;

      char tStart[32], tEnd[32];
      formatWib(w.startEpochMs, tStart, sizeof(tStart));
      formatWib(w.endEpochMs, tEnd, sizeof(tEnd));
      Serial.println("==================== REKAP 10 MENIT ====================");
      Serial.printf("  Periode       : %s  s.d.  %s\n", tStart, tEnd);
      Serial.printf("  kWh terpakai  : %.3f kWh  (counter %.3f -> %.3f%s)\n", w.energyUsed, w.energyStart,
        w.energyEnd, w.counterReset ? ", counter sempat reset" : "");
      Serial.printf("  Daya rata/maks: %.0f / %.0f W | Arus rata/maks: %.2f / %.2f A\n", w.pAvg, w.pMax, w.iAvg, w.iMax);
      Serial.printf("  Sampel valid  : %u / %u | kualitas: %s | arus > batas terlama: %lu dtk\n",
        w.samplesOk, w.samplesTotal, qualityOf(w), (unsigned long)w.overLimitMaxS);
      Serial.println("========================================================");

      if (networkingEnabled) {
        w.droppedTotal = droppedTotal;
        if (xQueueSend(windowQueue, &w, 0) != pdTRUE) {
          Window discarded{};
          // Buffer penuh (offline > 24 jam): buang rekap tertua.
          if (xQueueReceive(windowQueue, &discarded, 0) == pdTRUE) ++droppedTotal;
          w.droppedTotal = droppedTotal;
          if (xQueueSend(windowQueue, &w, 0) != pdTRUE) ++droppedTotal;
        }
      }

      // Mulai periode baru. Counter akhir periode lama = counter awal periode baru,
      // jadi tidak ada kWh yang hilang di antara dua periode.
      const float carryEnergy = w.energyEnd;
      const bool carry = w.samplesOk > 0;
      w = Window{};
      w.vMin = INFINITY; w.vMax = -INFINITY;
      sumV = sumI = sumP = sumF = sumPF = 0;
      haveEnergy = carry;
      if (carry) { w.energyStart = carryEnergy; w.energyEnd = carryEnergy; }
      maxStreakMs = streakMs;  // rentetan yang masih berlangsung dibawa ke periode baru
      windowStartUptime = millis();
      windowStartEpoch = nowMs;
      currentSlot = nowMs ? nowMs / WINDOW_MS : 0;
    }

    if (xTaskGetTickCount() - lastWake >= pdMS_TO_TICKS(SAMPLE_INTERVAL_MS))
      lastWake = xTaskGetTickCount();
    vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(SAMPLE_INTERVAL_MS));
  }
}

const char* wifiReason(wl_status_t st) {
  switch (st) {
    case WL_NO_SSID_AVAIL: return "SSID tidak ditemukan (cek nama Wi-Fi, harus 2.4 GHz)";
    case WL_CONNECT_FAILED: return "gagal tersambung (cek password)";
    case WL_CONNECTION_LOST: return "koneksi terputus";
    case WL_DISCONNECTED: return "belum tersambung";
    case WL_IDLE_STATUS: return "sedang mencoba";
    default: return "status lain";
  }
}

void maintainWifi() {
  static bool wasConnected = false;
  const wl_status_t st = WiFi.status();
  if (st == WL_CONNECTED) {
    if (!wasConnected) {
      wasConnected = true;
      Serial.print("[WIFI] Terhubung, IP ESP32: "); Serial.println(WiFi.localIP());
      // Minta waktu ke NTP setiap kali Wi-Fi baru tersambung.
      configTime(0, 0, NTP_SERVER_1, NTP_SERVER_2, NTP_SERVER_3);
      Serial.println("[NTP] Meminta waktu dari server NTP...");
    }
    return;
  }
  wasConnected = false;
  const uint32_t now = millis();
  if (now - lastWifiAttempt >= RECONNECT_INTERVAL_MS) {
    lastWifiAttempt = now;
    Serial.printf("[WIFI] Belum terhubung ke \"%s\": %s (kode %d). Mencoba lagi...\n", WIFI_SSID, wifiReason(st), (int)st);
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
}

void formatUtc(uint64_t epochMs, char* out, size_t cap) {
  time_t seconds = time_t(epochMs / 1000ULL);
  tm utc{};
  gmtime_r(&seconds, &utc);
  char base[32];
  strftime(base, sizeof(base), "%Y-%m-%dT%H:%M:%S", &utc);
  snprintf(out, cap, "%s.%03uZ", base, unsigned(epochMs % 1000ULL));
}

// Waktu lokal WIB (UTC+7) untuk Serial Monitor. Data yang dikirim tetap UTC.
void formatWib(uint64_t epochMs, char* out, size_t cap) {
  if (!epochMs) { snprintf(out, cap, "jam belum sinkron"); return; }
  time_t seconds = time_t(epochMs / 1000ULL) + 7 * 3600;
  tm t{};
  gmtime_r(&seconds, &t);
  strftime(out, cap, "%d-%m-%Y %H:%M:%S WIB", &t);
}

size_t encodeWindow(const Window& w, char* destination, size_t capacity) {
  JsonDocument doc;
  char messageId[120];
  snprintf(messageId, sizeof(messageId), "%s-%s-%lu", DEVICE_ID, bootId, (unsigned long)w.sequence);
  doc["message_id"] = messageId;
  doc["device_id"] = DEVICE_ID;
  doc["room_id"] = ROOM_ID;
  doc["building_id"] = BUILDING_ID;
  doc["room_type"] = ROOM_TYPE;
  doc["boot_id"] = bootId;
  doc["sequence"] = w.sequence;
  doc["window_minutes"] = WINDOW_MS / 60000UL;
  doc["duration_s"] = w.durationMs / 1000UL;
  doc["samples_ok"] = w.samplesOk;
  doc["samples_total"] = w.samplesTotal;
  doc["dropped_windows_total"] = w.droppedTotal;
  doc["quality_status"] = qualityOf(w);
  doc["clock_synced"] = w.startEpochMs != 0 && w.endEpochMs != 0;

  char stamp[40];
  if (w.startEpochMs) { formatUtc(w.startEpochMs, stamp, sizeof(stamp)); doc["window_start"] = stamp; }
  else doc["window_start"] = nullptr;
  if (w.endEpochMs) {
    formatUtc(w.endEpochMs, stamp, sizeof(stamp));
    doc["window_end"] = stamp;
    doc["timestamp"] = stamp;  // kompatibel dengan backend: waktu = akhir periode
    doc["reading_at"] = stamp;  // wajib untuk Worker iot-energy-api
  } else { doc["window_end"] = nullptr; doc["timestamp"] = nullptr; }

  doc["sensor_status"] = w.samplesOk ? "ok" : "error";  // dibaca Worker dan dashboard

  // Data gagal tidak diganti dengan nol.
  if (w.samplesOk) {
    // ---- Inti: kWh terpakai selama 10 menit ini ----
    doc["energy_kwh_used"] = serialized(String(w.energyUsed, 3));
    doc["energy_kwh_start"] = serialized(String(w.energyStart, 3));
    doc["energy_kwh_end"] = serialized(String(w.energyEnd, 3));
    doc["counter_reset"] = w.counterReset;
    // ---- Pendukung ----
    doc["power_avg"] = serialized(String(w.pAvg, 1));
    doc["power_max"] = serialized(String(w.pMax, 1));
    doc["current_avg"] = serialized(String(w.iAvg, 3));
    doc["current_max"] = serialized(String(w.iMax, 3));
    doc["voltage_avg"] = serialized(String(w.vAvg, 1));
    doc["voltage_min"] = serialized(String(w.vMin, 1));
    doc["voltage_max"] = serialized(String(w.vMax, 1));
    doc["frequency_avg"] = serialized(String(w.fAvg, 2));
    doc["power_factor_avg"] = serialized(String(w.pfAvg, 2));
    doc["current_limit_a"] = CURRENT_LIMIT_A;
    doc["over_limit_max_s"] = w.overLimitMaxS;
    // Field lama agar backend yang sudah ada tetap bisa membaca:
    doc["energy_kwh"] = serialized(String(w.energyEnd, 3));
    doc["voltage"] = serialized(String(w.vAvg, 1));
    doc["current"] = serialized(String(w.iAvg, 3));
    doc["power"] = serialized(String(w.pAvg, 1));
    doc["frequency"] = serialized(String(w.fAvg, 2));
    doc["power_factor"] = serialized(String(w.pfAvg, 2));
  } else {
    doc["energy_kwh_used"] = nullptr;
    doc["energy_kwh"] = nullptr; doc["voltage"] = nullptr; doc["current"] = nullptr;
    doc["power"] = nullptr; doc["frequency"] = nullptr; doc["power_factor"] = nullptr;
  }
  const size_t needed = measureJson(doc);
  if (needed >= capacity) return 0;
  return serializeJson(doc, destination, capacity);
}

// Mengembalikan kode HTTP (negatif = gagal koneksi/TLS).
int sendWindow(const Window& w) {
  char payload[1800];
  const size_t size = encodeWindow(w, payload, sizeof(payload));
  if (!size) {
    Serial.println("[JSON ERROR] Buffer tidak cukup; periksa panjang identitas.");
    return 400;  // tidak bisa diperbaiki dengan kirim ulang
  }
  WiFiClientSecure client;
  if (ALLOW_INSECURE_TLS || !ROOT_CA) client.setInsecure();
  else client.setCACert(ROOT_CA);
  HTTPClient http;
  http.setTimeout(HTTP_TIMEOUT_MS);
  if (!http.begin(client, WORKER_URL)) return -1;
  http.addHeader("Content-Type", "application/json");
  char auth[200];
  snprintf(auth, sizeof(auth), "Bearer %s", DEVICE_TOKEN);
  http.addHeader("Authorization", auth);
  const int code = http.POST((uint8_t*)payload, size);
  String body = code > 0 ? http.getString() : http.errorToString(code);
  http.end();
  char wib[32];
  formatWib(nowEpochMs(), wib, sizeof(wib));
  Serial.printf("[%s] [HTTPS] Rekap #%lu (%.3f kWh) -> %d %s\n", wib, (unsigned long)w.sequence, w.energyUsed,
    code, body.substring(0, 120).c_str());
  return code;
}

void setup() {
  Serial.begin(115200);
  delay(800);
  WiFi.mode(WIFI_STA);
  makeBootId();
  networkingEnabled = configurationReady();
  wifiEnabled = ENABLE_NETWORK && strncmp(WIFI_SSID, "ISI_", 4) != 0 && strncmp(WIFI_PASSWORD, "ISI_", 4) != 0;
  Serial.println("\nESP32 + PZEM V3.0 | RX16 TX17 | UART 9600 | Serial Monitor 115200");
  Serial.printf("Device: %s | Ruangan: %s | Gedung: %s | Boot: %s\n", DEVICE_ID, ROOM_ID, BUILDING_ID, bootId);
  Serial.println("Baca PZEM tiap 5 detik, kirim rekap kWh tiap 10 menit (xx:00, xx:10, ... setelah jam sinkron).");
  windowQueue = xQueueCreate(QUEUE_CAPACITY, sizeof(Window));
  if (!windowQueue) {
    Serial.println("[FATAL] Alokasi buffer gagal. Restart setelah pemeriksaan.");
    while (true) delay(1000);
  }
  if (wifiEnabled) {
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    lastWifiAttempt = millis();
    Serial.printf("[WIFI] Menghubungkan ke \"%s\"...\n", WIFI_SSID);
  }
  if (networkingEnabled) {
    Serial.println("[MODE CLOUDFLARE] Rekap dikirim lewat HTTPS ke Worker.");
    if (ALLOW_INSECURE_TLS) Serial.println("[PERINGATAN] Verifikasi sertifikat HTTPS dimatikan (khusus uji coba).");
  } else {
    Serial.println("[MODE LOKAL] WORKER_URL/DEVICE_TOKEN belum diisi: data belum dikirim, jam tetap disinkronkan bila Wi-Fi diisi.");
    Serial.println("Sensor tetap dibaca dan rekap 10 menit tetap tampil di Serial Monitor.");
  }
  if (xTaskCreate(samplerTask, "pzem_sampler", 6144, nullptr, 1, nullptr) != pdPASS) {
    Serial.println("[FATAL] Task sampling gagal dibuat.");
    while (true) delay(1000);
  }
}

void loop() {
  if (!wifiEnabled) { delay(20); return; }
  maintainWifi();
  if (WiFi.status() != WL_CONNECTED) { delay(20); return; }
  static bool announced = false;
  if (!announced && nowEpochMs()) {
    char wib[32];
    formatWib(nowEpochMs(), wib, sizeof(wib));
    Serial.printf("[NTP] Jam sinkron. Waktu sekarang: %s\n", wib);
    announced = true;
  }
  if (!networkingEnabled) { delay(20); return; }
  if (!hasPending) hasPending = xQueueReceive(windowQueue, &pending, 0) == pdTRUE;
  if (!hasPending || millis() - lastSendAttempt < RETRY_INTERVAL_MS) { delay(20); return; }
  lastSendAttempt = millis();
  const int code = sendWindow(pending);
  if ((code >= 200 && code < 300) || code == 409) {
    hasPending = false;          // tersimpan (409 = sudah pernah tersimpan)
    lastSendAttempt = 0;         // rekap berikutnya di buffer langsung dikirim
  } else if (code == 400 || code == 422) {
    hasPending = false;          // data ditolak validasi; kirim ulang tidak akan berhasil
    Serial.println("[HTTPS] Rekap ditolak server (format/isi tidak valid) dan dibuang.");
  } else {
    // 401: token salah; 5xx/negatif: server atau koneksi bermasalah. Rekap ditahan lalu dicoba lagi.
    Serial.printf("[HTTPS RETRY] Rekap ditahan, dicoba lagi dalam %lu detik.\n", (unsigned long)(RETRY_INTERVAL_MS / 1000));
  }
}