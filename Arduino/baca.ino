/*
  Node monitoring energi kampus: ESP32-WROOM + PZEM-004T V3.0 100A.
  Acuan: proposal final, 5.2.1 dan Gambar 5.1 (hal. 32-33).
  Library: PZEM004Tv30, ArduinoMqttClient, ArduinoJson 7.x.
  Board: ESP32 Dev Module. Serial Monitor: 115200.
  AC harus dirakit, ditutup, dan diperiksa teknisi sebelum pengujian.
  Tidak mengubah kalibrasi, alamat PZEM, atau counter energi.
*/
#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoMqttClient.h>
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
// true: MQTT berjalan setelah isian lengkap; false: tes sensor via USB saja.
constexpr bool ENABLE_MQTT = true;
const char WIFI_SSID[] = "ISI_NAMA_WIFI";
const char WIFI_PASSWORD[] = "ISI_PASSWORD_WIFI";
// IP LAN mini PC/laptop yang menjalankan Mosquitto. BUKAN localhost,
// URL dashboard, URL Cloudflare Tunnel, atau https://....
const char MQTT_HOST[] = "ISI_IP_MINIPC";
constexpr uint16_t MQTT_PORT = 1883;  // TCP biasa: hanya untuk LAN tepercaya.
const char MQTT_USER[] = "ISI_USERNAME_MQTT";
const char MQTT_PASSWORD[] = "ISI_PASSWORD_MQTT";
// Contoh identitas; cocokkan dengan room_config pada backend.
// Node kedua wajib memakai DEVICE_ID dan ROOM_ID berbeda.
const char DEVICE_ID[] = "ESP32-R101";
const char ROOM_ID[] = "R101";
const char BUILDING_ID[] = "G1";
const char ROOM_TYPE[] = "kelas";
// Ganti dengan NTP kampus jika akses NTP Internet dibatasi.
const char NTP_SERVER_1[] = "pool.ntp.org";
const char NTP_SERVER_2[] = "time.google.com";
// =======================================================

constexpr uint8_t PZEM_RX_PIN = 16;  // ESP RX <- LV1/HV1 <- TX PZEM putih.
constexpr uint8_t PZEM_TX_PIN = 17;  // ESP TX -> LV2/HV2 -> RX PZEM merah.
constexpr uint32_t SAMPLE_INTERVAL_MS = 1000;
constexpr uint32_t RECONNECT_INTERVAL_MS = 5000;
constexpr UBaseType_t QUEUE_CAPACITY = 120;

struct Reading {
  uint32_t sequence;
  uint64_t epochMs;
  uint32_t uptimeMs;
  uint32_t intervalMs;
  uint32_t droppedTotal;
  float voltage, current, power, energy, frequency, pf;
  bool sensorValid;
  bool rangeValid;
};

PZEM004Tv30 pzem(Serial2, PZEM_RX_PIN, PZEM_TX_PIN);
WiFiClient tcpClient;
MqttClient mqttClient(tcpClient);
QueueHandle_t readingsQueue = nullptr;
bool networkingEnabled = false;
char bootId[33];
char clientId[110];
char telemetryTopic[128];
uint32_t lastWifiAttempt = 0;
uint32_t lastMqttAttempt = 0;
bool hasPending = false;
Reading pending;

// Deklarasi eksplisit menjaga kompatibilitas preprocessing sketch Arduino.
bool validIdentifier(const char* value);
bool configurationReady();
void makeBootId();
void samplerTask(void* parameter);
void maintainConnections();
size_t encodeReading(const Reading& sample, char* destination, size_t capacity);
const char* qualityOf(const Reading& sample);
bool sendReading(const Reading& sample);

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
  return ENABLE_MQTT && strlen(WIFI_SSID) > 0 && strlen(MQTT_HOST) > 0 &&
    strncmp(WIFI_SSID, "ISI_", 4) != 0 &&
    strncmp(WIFI_PASSWORD, "ISI_", 4) != 0 &&
    strncmp(MQTT_HOST, "ISI_", 4) != 0 &&
    strncmp(MQTT_USER, "ISI_", 4) != 0 &&
    strncmp(MQTT_PASSWORD, "ISI_", 4) != 0 &&
    validIdentifier(DEVICE_ID) && validIdentifier(ROOM_ID) &&
    validIdentifier(BUILDING_ID);
}

void makeBootId() {
  // Identitas boot acak 128-bit: pesan tidak memakai ulang nomor setelah restart.
  uint8_t bytes[16];
  esp_fill_random(bytes, sizeof(bytes));
  for (size_t i = 0; i < sizeof(bytes); ++i)
    snprintf(bootId + i * 2, 3, "%02x", bytes[i]);
  bootId[32] = '\0';
}

const char* qualityOf(const Reading& sample) {
  if (!sample.sensorValid) return "sensor_error";
  if (!sample.rangeValid) return "out_of_range";
  if (!sample.epochMs) return "time_unsynced";
  return "valid";
}

void samplerTask(void* parameter) {
  (void)parameter;
  TickType_t lastWake = xTaskGetTickCount();
  uint32_t sequence = 0, lastSampleMs = 0, droppedTotal = 0;
  for (;;) {
    Reading sample{};
    sample.sequence = ++sequence;
    sample.uptimeMs = millis();
    sample.intervalMs = sequence == 1 ? 0 : sample.uptimeMs - lastSampleMs;
    lastSampleMs = sample.uptimeMs;
    timeval now{};
    gettimeofday(&now, nullptr);
    // Jangan membuat tanggal palsu sebelum jam mendapat waktu yang masuk akal.
    if (now.tv_sec >= 1704067200LL)
      sample.epochMs = uint64_t(now.tv_sec) * 1000ULL + now.tv_usec / 1000ULL;
    sample.voltage = pzem.voltage();
    sample.current = sample.power = sample.energy = sample.frequency = sample.pf = NAN;
    // Hindari enam kali timeout bila PZEM sama sekali tidak membalas.
    if (isfinite(sample.voltage)) {
      sample.current = pzem.current();
      sample.power = pzem.power();
      sample.energy = pzem.energy();
      sample.frequency = pzem.frequency();
      sample.pf = pzem.pf();
    }
    sample.sensorValid = isfinite(sample.voltage) && isfinite(sample.current) &&
      isfinite(sample.power) && isfinite(sample.energy) &&
      isfinite(sample.frequency) && isfinite(sample.pf);
    sample.rangeValid = sample.sensorValid && sample.voltage >= 80 &&
      sample.voltage <= 260 && sample.current >= 0 && sample.current <= 100 &&
      sample.power >= 0 && sample.power <= 23000 && sample.energy >= 0 &&
      sample.energy <= 10000 && sample.frequency >= 45 &&
      sample.frequency <= 65 && sample.pf >= 0 && sample.pf <= 1;
    if (sample.sensorValid) {
      Serial.printf("[PZEM] #%lu | %.1f V | %.3f A | %.1f W | %.3f kWh | %.1f Hz | PF %.2f | interval %lu ms | %s\n",
        (unsigned long)sample.sequence, sample.voltage, sample.current, sample.power,
        sample.energy, sample.frequency, sample.pf,
        (unsigned long)sample.intervalMs, qualityOf(sample));
    } else {
      Serial.printf("[PZEM BELUM MEMBALAS / DATA TIDAK LENGKAP] #%lu; periksa daya dan wiring setelah seluruh sumber diputus.\n",
        (unsigned long)sample.sequence);
    }
    if (networkingEnabled) {
      sample.droppedTotal = droppedTotal;
      if (xQueueSend(readingsQueue, &sample, 0) != pdTRUE) {
        Reading discarded{};
        // Buffer terbatas: buang sampel tertua jika belum diambil pengirim.
        if (xQueueReceive(readingsQueue, &discarded, 0) == pdTRUE) ++droppedTotal;
        sample.droppedTotal = droppedTotal;
        if (xQueueSend(readingsQueue, &sample, 0) != pdTRUE) ++droppedTotal;
        Serial.printf("[BUFFER] Sampel terbuang sejak boot: %lu. Backend harus mengenali gap.\n",
          (unsigned long)droppedTotal);
      }
    }
    // Jika pembacaan melebihi target interval, jangan mengejar dengan burst.
    if (xTaskGetTickCount() - lastWake >= pdMS_TO_TICKS(SAMPLE_INTERVAL_MS))
      lastWake = xTaskGetTickCount();
    vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(SAMPLE_INTERVAL_MS));
  }
}

void maintainConnections() {
  const uint32_t now = millis();
  if (WiFi.status() != WL_CONNECTED) {
    if (mqttClient.connected()) mqttClient.stop();
    if (now - lastWifiAttempt >= RECONNECT_INTERVAL_MS) {
      lastWifiAttempt = now;
      Serial.println("[WIFI] Mencoba koneksi ulang...");
      WiFi.disconnect();
      WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    }
    return;
  }
  if (!mqttClient.connected() && now - lastMqttAttempt >= RECONNECT_INTERVAL_MS) {
    lastMqttAttempt = now;
    Serial.printf("[MQTT] Menghubungi %s:%u...\n", MQTT_HOST, MQTT_PORT);
    if (mqttClient.connect(MQTT_HOST, MQTT_PORT)) {
      Serial.print("[MQTT TERHUBUNG] Topik: "); Serial.println(telemetryTopic);
      Serial.print("[WIFI] IP ESP32: "); Serial.println(WiFi.localIP());
    } else {
      Serial.printf("[MQTT GAGAL] Kode %d; sampling PZEM tetap berjalan.\n", mqttClient.connectError());
    }
  }
  if (mqttClient.connected()) mqttClient.poll();
}

size_t encodeReading(const Reading& sample, char* destination, size_t capacity) {
  JsonDocument doc;
  char messageId[120];
  snprintf(messageId, sizeof(messageId), "%s-%s-%lu", DEVICE_ID, bootId,
    (unsigned long)sample.sequence);
  doc["message_id"] = messageId;
  doc["device_id"] = DEVICE_ID;
  doc["room_id"] = ROOM_ID;
  doc["building_id"] = BUILDING_ID;
  doc["room_type"] = ROOM_TYPE;
  doc["boot_id"] = bootId;
  doc["sequence"] = sample.sequence;
  doc["uptime_ms"] = sample.uptimeMs;
  doc["sample_interval_ms"] = sample.intervalMs;
  doc["dropped_samples_total"] = sample.droppedTotal;
  doc["quality_status"] = qualityOf(sample);
  doc["sensor_valid"] = sample.sensorValid && sample.rangeValid;
  doc["clock_synced"] = sample.epochMs != 0;
  if (sample.epochMs) {
    time_t seconds = time_t(sample.epochMs / 1000ULL);
    tm utc{};
    gmtime_r(&seconds, &utc);
    char base[32], stamp[40];
    strftime(base, sizeof(base), "%Y-%m-%dT%H:%M:%S", &utc);
    snprintf(stamp, sizeof(stamp), "%s.%03uZ", base, unsigned(sample.epochMs % 1000ULL));
    doc["timestamp"] = stamp;
  } else doc["timestamp"] = nullptr;
  // Data gagal tidak diganti dengan nol. Sampel invalid tetap memberitahu backend
  // bahwa pembacaan terputus dan timer arus tidak boleh dilanjutkan.
  if (sample.sensorValid) {
    doc["voltage"] = sample.voltage;
    doc["current"] = sample.current;
    doc["power"] = sample.power;
    doc["energy_kwh"] = sample.energy;  // Counter kumulatif, BUKAN energi harian.
    doc["frequency"] = sample.frequency;
    doc["power_factor"] = sample.pf;
  } else {
    doc["voltage"] = nullptr; doc["current"] = nullptr;
    doc["power"] = nullptr; doc["energy_kwh"] = nullptr;
    doc["frequency"] = nullptr; doc["power_factor"] = nullptr;
  }
  const size_t needed = measureJson(doc);
  if (needed >= capacity) return 0;
  return serializeJson(doc, destination, capacity);
}

bool sendReading(const Reading& sample) {
  char payload[1200];
  const size_t size = encodeReading(sample, payload, sizeof(payload));
  if (!size) {
    Serial.println("[JSON ERROR] Buffer tidak cukup; periksa panjang identitas.");
    return false;
  }
  // QoS 1 dan retain=false; retry mempertahankan ID, waktu, dan isi sampel.
  if (!mqttClient.beginMessage(telemetryTopic, (unsigned long)size, false, 1)) return false;
  if (mqttClient.write((const uint8_t*)payload, size) != size) return false;
  if (mqttClient.endMessage() != 1) return false;
  Serial.printf("[MQTT ACK] #%lu diterima broker; penyimpanan MongoDB harus diperiksa di backend.\n",
    (unsigned long)sample.sequence);
  return true;
}

void setup() {
  Serial.begin(115200);
  delay(800);
  WiFi.mode(WIFI_STA);
  makeBootId();
  networkingEnabled = configurationReady();
  snprintf(clientId, sizeof(clientId), "%s-%s", DEVICE_ID, bootId);
  snprintf(telemetryTopic, sizeof(telemetryTopic), "kampus/ruangan/%s/energy", ROOM_ID);
  Serial.println("\nESP32 + PZEM V3.0 | RX16 TX17 | UART 9600 | Serial Monitor 115200");
  Serial.printf("Device: %s | Ruangan: %s | Gedung: %s | Boot: %s\n",
    DEVICE_ID, ROOM_ID, BUILDING_ID, bootId);
  Serial.println("Target sampling 1000 ms; ukur interval aktual pada log dan backend.");
  readingsQueue = xQueueCreate(QUEUE_CAPACITY, sizeof(Reading));
  if (!readingsQueue) {
    Serial.println("[FATAL] Alokasi buffer gagal. Restart setelah pemeriksaan.");
    while (true) delay(1000);
  }
  if (networkingEnabled) {
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    lastWifiAttempt = millis();
    configTime(0, 0, NTP_SERVER_1, NTP_SERVER_2);  // Kirim waktu UTC; dashboard mengubah ke WIB.
    mqttClient.setId(clientId);
    if (strlen(MQTT_USER)) mqttClient.setUsernamePassword(MQTT_USER, MQTT_PASSWORD);
    mqttClient.setCleanSession(true);
    mqttClient.setKeepAliveInterval(20000);
    mqttClient.setConnectionTimeout(1500);
    Serial.println("[MODE MQTT] Wi-Fi dan Mosquitto akan dihubungkan otomatis.");
  } else {
    Serial.println("[MODE LOKAL] MQTT dinonaktifkan atau konfigurasi belum lengkap.");
    Serial.println("Sensor tetap dibaca melalui USB. Isi konfigurasi lalu upload untuk MQTT.");
    Serial.println("Tanpa sinkronisasi waktu, quality_status=time_unsynced bukan kerusakan sensor.");
  }
  if (xTaskCreate(samplerTask, "pzem_sampler", 4096, nullptr, 1, nullptr) != pdPASS) {
    Serial.println("[FATAL] Task sampling gagal dibuat.");
    while (true) delay(1000);
  }
}

void loop() {
  if (!networkingEnabled) { delay(20); return; }
  maintainConnections();
  if (mqttClient.connected()) {
    if (!hasPending) hasPending = xQueueReceive(readingsQueue, &pending, 0) == pdTRUE;
    if (hasPending) {
      if (sendReading(pending)) hasPending = false;
      else {
        Serial.println("[MQTT RETRY] Sampel ditahan dengan message_id yang sama.");
        mqttClient.stop();
        lastMqttAttempt = millis();
      }
    }
  }
  delay(5);
}