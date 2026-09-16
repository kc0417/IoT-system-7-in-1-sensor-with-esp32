// =============================================================================
// Blynk credentials — must appear before any Blynk header
// =============================================================================
#define BLYNK_TEMPLATE_ID   "TMPL6CFxcis1S"
#define BLYNK_TEMPLATE_NAME "Melon NPK Monitoring"
#define BLYNK_AUTH_TOKEN    "hI_XO5-RJBCPAP7S92AZv2fSZWLSOhYr"
#define BLYNK_PRINT         Serial

#include <Arduino.h>
#include <WiFi.h>
#include <BlynkSimpleEsp32.h>
#include <ModbusMaster.h>
#include <HTTPClient.h>   // ESP32 built-in; no extra lib_dep needed
#include <time.h>         // POSIX time / NTP


// =============================================================================
// WiFi credentials
// =============================================================================
char ssid[] = "KC";
char pass[] = "zlcw0248";


// =============================================================================
// Supabase Edge Function — fill in your values
// =============================================================================

// Full URL of the deployed ingest-readings Edge Function
#define SUPABASE_INGEST_URL \
  "https://xkwemkbzptqbwfbrdwep.supabase.co/functions/v1/ingest-readings"

// Device token generated under Settings → Hardware in the dashboard.
// *** Replace the placeholder below with the real token ***
#define SUPABASE_DEVICE_TOKEN "517a301a01d0bc30c61732a4092b8e6f5b1ef5912cf2ce988742c763a2fa6e26"

// device_code stored in the Supabase `devices` table (Settings → Hardware).
// Must match X-Device-Id header exactly.
#define SUPABASE_DEVICE_ID "ESP32-LIVE-9D13EAC9580E"

// sensor_code stored in the Supabase `sensors` table for this RS485 node.
#define SUPABASE_SENSOR_CODE "NPK-01"


// =============================================================================
// NTP — all timestamps sent to Supabase must be UTC ISO 8601
// =============================================================================
#define NTP_SERVER_1 "pool.ntp.org"
#define NTP_SERVER_2 "time.nist.gov"
#define NTP_GMT_OFFSET_SEC    0   // UTC
#define NTP_DAYLIGHT_OFFSET_SEC 0


// =============================================================================
// RS485 / UART2 pins
// =============================================================================
#define RS485_RX_PIN 16
#define RS485_TX_PIN 17


// =============================================================================
// Modbus sensor
// =============================================================================
#define SENSOR_BAUD 4800
#define SENSOR_ID   1

// Holding-register start address and total count
#define REG_START 0x0000
#define REG_COUNT 7

// Register indices relative to REG_START
#define REG_MOISTURE    0
#define REG_TEMPERATURE 1
#define REG_EC          2
#define REG_PH          3
#define REG_NITROGEN    4
#define REG_PHOSPHORUS  5
#define REG_POTASSIUM   6


// =============================================================================
// Supabase send interval (milliseconds)
// Blynk timer fires every 5 s; Supabase upload every 30 s to stay well inside
// the Edge Function rate limits and avoid hammering the database.
// =============================================================================
#define SUPABASE_INTERVAL_MS 30000UL


// =============================================================================
// Globals
// =============================================================================
HardwareSerial RS485Serial(2);
ModbusMaster   sensor;
BlynkTimer     timer;

// Monotonically increasing counter written into event_id and sequence_no.
// Persists across sensor reads; resets to 0 on power cycle.
// For production firmware consider storing this in NVS / Preferences.
static uint32_t sequenceCounter = 0;

// Tracks the last time data was successfully posted to Supabase so that the
// 30-second interval can be enforced independently from the 5-second Blynk
// timer without blocking the main loop.
static unsigned long lastSupabaseSendMs = 0;


// =============================================================================
// Soil sensor data container
// =============================================================================
struct SoilData {
  float    moisture;     // %
  float    temperature;  // °C  (signed, divided by 10)
  uint16_t ec;           // µS/cm  (raw register value)
  float    ph;           // pH     (divided by 10)
  uint16_t nitrogen;     // mg/kg
  uint16_t phosphorus;   // mg/kg
  uint16_t potassium;    // mg/kg
  bool     valid;        // true only when the last Modbus read succeeded
};

SoilData soil;


// =============================================================================
// NTP helpers
// =============================================================================

// Blocks until the system clock is synchronised or the timeout elapses.
// Returns true on success, false if the NTP server could not be reached in time.
bool waitForNtp(unsigned long timeoutMs = 10000UL) {
  unsigned long start = millis();
  while (time(nullptr) < 1000000000UL) {          // epoch > year 2001
    if (millis() - start >= timeoutMs) return false;
    delay(100);
  }
  return true;
}

// Fills buf with an ISO 8601 UTC timestamp, e.g. "2026-09-12T02:30:00.000Z".
// buf must be at least 25 bytes.
void getIsoTimestamp(char *buf, size_t bufSize) {
  time_t now = time(nullptr);
  strftime(buf, bufSize, "%Y-%m-%dT%H:%M:%S.000Z", gmtime(&now));
}


// =============================================================================
// Read RS485 sensor via Modbus RTU
// =============================================================================
bool readSoilSensor() {
  uint8_t result = sensor.readHoldingRegisters(REG_START, REG_COUNT);

  if (result != ModbusMaster::ku8MBSuccess) {
    soil.valid = false;
    Serial.println();
    Serial.print("Modbus read failed. Error: 0x");
    Serial.println(result, HEX);
    return false;
  }

  // ── Raw register values ────────────────────────────────────────────────────
  uint16_t rawMoisture    = sensor.getResponseBuffer(REG_MOISTURE);
  uint16_t rawTemperature = sensor.getResponseBuffer(REG_TEMPERATURE);
  uint16_t rawEC          = sensor.getResponseBuffer(REG_EC);
  uint16_t rawPH          = sensor.getResponseBuffer(REG_PH);
  uint16_t rawN           = sensor.getResponseBuffer(REG_NITROGEN);
  uint16_t rawP           = sensor.getResponseBuffer(REG_PHOSPHORUS);
  uint16_t rawK           = sensor.getResponseBuffer(REG_POTASSIUM);

  // ── Physical-unit conversion ───────────────────────────────────────────────
  soil.moisture    = rawMoisture / 10.0f;
  soil.temperature = (float)((int16_t)rawTemperature) / 10.0f;  // signed
  soil.ec          = rawEC;
  soil.ph          = rawPH / 10.0f;
  soil.nitrogen    = rawN;
  soil.phosphorus  = rawP;
  soil.potassium   = rawK;

  soil.valid = true;
  return true;
}


// =============================================================================
// Serial monitor pretty-print
// =============================================================================
void printSensorData() {
  Serial.println();
  Serial.println("=====================================");
  Serial.println("         SOIL SENSOR ID 1           ");
  Serial.println("=====================================");

  Serial.print("Moisture    : "); Serial.print(soil.moisture, 1);    Serial.println(" %");
  Serial.print("Temperature : "); Serial.print(soil.temperature, 1); Serial.println(" C");
  Serial.print("EC          : "); Serial.print(soil.ec);             Serial.println(" uS/cm");
  Serial.print("pH          : "); Serial.println(soil.ph, 1);
  Serial.print("Nitrogen    : "); Serial.print(soil.nitrogen);       Serial.println(" mg/kg");
  Serial.print("Phosphorus  : "); Serial.print(soil.phosphorus);     Serial.println(" mg/kg");
  Serial.print("Potassium   : "); Serial.print(soil.potassium);      Serial.println(" mg/kg");

  Serial.println("=====================================");
}


// =============================================================================
// Send readings to Blynk virtual pins
// V0 moisture | V1 temperature | V2 ec | V3 ph
// V4 nitrogen | V5 phosphorus  | V6 potassium
// =============================================================================
void sendToBlynk() {
  if (!soil.valid) return;

  Blynk.virtualWrite(V0, soil.moisture);
  Blynk.virtualWrite(V1, soil.temperature);
  Blynk.virtualWrite(V2, soil.ec);
  Blynk.virtualWrite(V3, soil.ph);
  Blynk.virtualWrite(V4, soil.nitrogen);
  Blynk.virtualWrite(V5, soil.phosphorus);
  Blynk.virtualWrite(V6, soil.potassium);

  Serial.println(">>> Data sent to Blynk Cloud");
}


// =============================================================================
// Send readings to Supabase via HTTPS POST to the ingest-readings Edge Function
//
// The Edge Function schema supports five metrics:
//   nitrogen_mg_kg, phosphorus_mg_kg, potassium_mg_kg,
//   moisture_percent, soil_temperature_c
//
// EC and pH are outside the current schema; they are forwarded in the optional
// `raw` object so they are preserved in the raw_payload column and remain
// available for a future schema extension without any firmware change.
//
// Returns true if the server accepted at least one reading (HTTP 200 / 207).
// =============================================================================
bool sendToSupabase() {
  if (!soil.valid) return false;

  // ── Build timestamps ───────────────────────────────────────────────────────
  char capturedAt[26];
  getIsoTimestamp(capturedAt, sizeof(capturedAt));

  // sent_at == capturedAt is fine for a single-sensor single-reading batch
  char sentAt[26];
  getIsoTimestamp(sentAt, sizeof(sentAt));

  // ── Build event_id  — stable gateway identity + zero-padded sequence ───────
  // Format: "ESP32-GREENHOUSE1:00018422"
  // sequenceCounter increments here so every upload has a unique ID.
  sequenceCounter++;
  char eventId[64];
  snprintf(eventId, sizeof(eventId), "%s:%08lu",
           SUPABASE_DEVICE_ID, (unsigned long)sequenceCounter);

  // ── Assemble JSON payload ─────────────────────────────────────────────────
  // Buffer is sized for the worst-case field lengths in this schema.
  char payload[768];
  snprintf(payload, sizeof(payload),
    "{"
      "\"schema_version\":1,"
      "\"sent_at\":\"%s\","
      "\"readings\":[{"
        "\"event_id\":\"%s\","
        "\"sensor_code\":\"%s\","
        "\"sequence_no\":%lu,"
        "\"captured_at\":\"%s\","
        "\"metrics\":{"
          "\"nitrogen_mg_kg\":%u,"
          "\"phosphorus_mg_kg\":%u,"
          "\"potassium_mg_kg\":%u,"
          "\"moisture_percent\":%.1f,"
          "\"soil_temperature_c\":%.1f"
        "},"
        "\"raw\":{"
          "\"ec_us_cm\":%u,"
          "\"ph\":%.1f"
        "},"
        "\"status\":\"OK\""
      "}]"
    "}",
    sentAt,
    eventId,
    SUPABASE_SENSOR_CODE,
    (unsigned long)sequenceCounter,
    capturedAt,
    (unsigned int)soil.nitrogen,
    (unsigned int)soil.phosphorus,
    (unsigned int)soil.potassium,
    soil.moisture,
    soil.temperature,
    (unsigned int)soil.ec,
    soil.ph
  );

  // ── HTTPS POST ─────────────────────────────────────────────────────────────
  HTTPClient http;
  http.begin(SUPABASE_INGEST_URL);
  http.addHeader("Content-Type",  "application/json");
  http.addHeader("Authorization", "Bearer " SUPABASE_DEVICE_TOKEN);
  http.addHeader("X-Device-Id",   SUPABASE_DEVICE_ID);

  int httpCode = http.POST(payload);
  String response = http.getString();
  http.end();

  // ── Log result ─────────────────────────────────────────────────────────────
  Serial.println();
  if (httpCode == 200 || httpCode == 207) {
    // 200 = all accepted | 207 = partial (some rejected/conflict)
    Serial.print(">>> Supabase OK (HTTP ");
    Serial.print(httpCode);
    Serial.print(") seq=");
    Serial.println(sequenceCounter);
    Serial.println(response);
    return true;
  }

  // On failure decrement so the next attempt reuses the same sequence slot,
  // keeping the numbering contiguous in the database.
  sequenceCounter--;
  Serial.print(">>> Supabase FAILED (HTTP ");
  Serial.print(httpCode);
  Serial.println(")");
  Serial.println(response);
  return false;
}


// =============================================================================
// Timer callback — reads sensor, updates Blynk, conditionally uploads Supabase
// =============================================================================
void updateSensor() {
  Serial.println();
  Serial.println("Reading sensor...");

  if (!readSoilSensor()) return;

  printSensorData();
  sendToBlynk();

  // Rate-limit Supabase uploads to SUPABASE_INTERVAL_MS
  unsigned long now = millis();
  if (now - lastSupabaseSendMs >= SUPABASE_INTERVAL_MS) {
    if (sendToSupabase()) {
      lastSupabaseSendMs = now;
    }
    // If upload failed we do NOT advance lastSupabaseSendMs so the next
    // timer tick will retry immediately rather than waiting another interval.
  }
}


// =============================================================================
// Blynk connection event
// =============================================================================
BLYNK_CONNECTED() {
  Serial.println();
  Serial.println("=====================================");
  Serial.println("BLYNK CLOUD CONNECTED");
  Serial.println("=====================================");
}


// =============================================================================
// SETUP
// =============================================================================
void setup() {
  Serial.begin(115200);
  delay(1000);

  Serial.println();
  Serial.println("=====================================");
  Serial.println(" Japanese Musk Melon IoT Monitoring");
  Serial.println(" Sensor 1 | Blynk + Supabase");
  Serial.println("=====================================");

  // ── RS485 / Modbus ────────────────────────────────────────────────────────
  RS485Serial.begin(SENSOR_BAUD, SERIAL_8N1, RS485_RX_PIN, RS485_TX_PIN);
  sensor.begin(SENSOR_ID, RS485Serial);
  Serial.println("RS485 initialised.");

  // ── Blynk (also connects to WiFi internally) ──────────────────────────────
  Serial.println("Connecting to WiFi / Blynk...");
  Blynk.begin(BLYNK_AUTH_TOKEN, ssid, pass);

  // ── NTP time sync ─────────────────────────────────────────────────────────
  // Must run after Blynk.begin() because WiFi is now up.
  Serial.println("Syncing NTP time...");
  configTime(NTP_GMT_OFFSET_SEC, NTP_DAYLIGHT_OFFSET_SEC,
             NTP_SERVER_1, NTP_SERVER_2);

  if (waitForNtp(15000UL)) {
    char buf[26];
    getIsoTimestamp(buf, sizeof(buf));
    Serial.print("NTP synced: ");
    Serial.println(buf);
  } else {
    // Non-fatal: timestamps will be wrong until sync succeeds.
    // The Edge Function will accept them but flag CLOCK_SKEW if they are
    // more than 5 minutes in the future.
    Serial.println("WARNING: NTP sync timed out. Timestamps may be incorrect.");
  }

  // ── Periodic sensor read every 5 seconds ─────────────────────────────────
  timer.setInterval(5000L, updateSensor);

  Serial.println("System ready.");

  // Immediate first reading
  updateSensor();
}


// =============================================================================
// LOOP
// =============================================================================
void loop() {
  Blynk.run();
  timer.run();
}