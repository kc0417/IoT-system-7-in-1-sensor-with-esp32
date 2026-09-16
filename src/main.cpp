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
#include <Preferences.h>  // ESP32 NVS storage for durable event IDs
#include <esp_system.h>   // esp_random()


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
#define SENSOR_BAUD 9600
#define SENSOR_ID   02

// New sensor: start from register 0, read 8 registers
#define REG_START   0x0000
#define REG_COUNT   8

// =============================================================================
// Register mapping according to the NEW sensor manual
//
// Register 0 : Temperature
// Register 1 : Moisture
// Register 2 : EC
// Register 3 : Salinity
// Register 4 : Nitrogen
// Register 5 : Phosphorus
// Register 6 : Potassium
// Register 7 : pH
// =============================================================================
#define REG_TEMPERATURE 0
#define REG_MOISTURE    1
#define REG_EC          2
#define REG_SALINITY    3
#define REG_NITROGEN    4
#define REG_PHOSPHORUS  5
#define REG_POTASSIUM   6
#define REG_PH          7


// =============================================================================
// Supabase upload interval
// =============================================================================
#define SUPABASE_INTERVAL_MS 30000UL


// =============================================================================
// Globals
// =============================================================================
HardwareSerial RS485Serial(2);
ModbusMaster sensor;
BlynkTimer timer;

// Event IDs must never be reused.  NVS stores a reserved high-water mark;
// after a restart any unused IDs in the prior block are skipped safely.
Preferences persistentState;
static uint32_t sequenceCounter = 0;
static uint32_t sequenceLimit = 0;
static uint32_t eventNamespace = 0;
static constexpr uint32_t SEQUENCE_BLOCK_SIZE = 128UL;
static unsigned long lastSupabaseSendMs = 0;


// =============================================================================
// Soil sensor data container
// =============================================================================
struct SoilData {

  float temperature;      // °C
  float moisture;         // %
  uint16_t ec;            // uS/cm
  uint16_t salinity;      // raw value from register 3

  uint16_t nitrogen;      // mg/kg
  uint16_t phosphorus;    // mg/kg
  uint16_t potassium;     // mg/kg

  float ph;

  bool valid;
};

SoilData soil;


// =============================================================================
// Persistent Supabase event IDs
// =============================================================================
bool reserveSequenceBlock() {

  if (sequenceLimit > UINT32_MAX - SEQUENCE_BLOCK_SIZE) {
    Serial.println("ERROR: Supabase event sequence is exhausted.");
    return false;
  }

  const uint32_t newLimit = sequenceLimit + SEQUENCE_BLOCK_SIZE;

  // Save before allocating IDs.  A power failure can skip IDs, but never
  // reuse one that may already have reached Supabase.
  if (
    persistentState.putUInt("seqLimit", newLimit) !=
    sizeof(uint32_t)
  ) {
    Serial.println("ERROR: Could not persist Supabase sequence.");
    return false;
  }

  sequenceLimit = newLimit;

  Serial.print("Reserved Supabase event IDs through: ");
  Serial.println(sequenceLimit);
  return true;
}


bool initPersistentSequence() {

  if (!persistentState.begin("melon-ingest", false)) {
    Serial.println("ERROR: Could not open NVS for Supabase event IDs.");
    return false;
  }

  eventNamespace = persistentState.getUInt("eventNs", 0);

  if (eventNamespace == 0) {
    eventNamespace = esp_random();
    if (eventNamespace == 0) {
      eventNamespace = 1;
    }

    if (
      persistentState.putUInt("eventNs", eventNamespace) !=
      sizeof(uint32_t)
    ) {
      Serial.println("ERROR: Could not persist Supabase event namespace.");
      return false;
    }

    Serial.print("Created Supabase event namespace: ");
  } else {
    Serial.print("Loaded Supabase event namespace: ");
  }

  Serial.println(eventNamespace, HEX);

  sequenceCounter = persistentState.getUInt("seqLimit", 0);
  sequenceLimit = sequenceCounter;
  return reserveSequenceBlock();
}


bool getNextSequence(uint32_t &nextSequence) {

  if (sequenceCounter >= sequenceLimit && !reserveSequenceBlock()) {
    return false;
  }

  sequenceCounter++;
  nextSequence = sequenceCounter;
  return true;
}


// =============================================================================
// NTP helpers
// =============================================================================
bool waitForNtp(unsigned long timeoutMs = 10000UL) {

  unsigned long start = millis();

  while (time(nullptr) < 1000000000UL) {

    if (millis() - start >= timeoutMs) {
      return false;
    }

    delay(100);
  }

  return true;
}


void getIsoTimestamp(char *buf, size_t bufSize) {

  time_t now = time(nullptr);

  strftime(
    buf,
    bufSize,
    "%Y-%m-%dT%H:%M:%S.000Z",
    gmtime(&now)
  );
}


// =============================================================================
// Read new RS485 soil sensor
// =============================================================================
bool readSoilSensor() {

  uint8_t result =
    sensor.readHoldingRegisters(
      REG_START,
      REG_COUNT
    );


  if (result != ModbusMaster::ku8MBSuccess) {

    soil.valid = false;

    Serial.println();
    Serial.print("Modbus read failed. Error: 0x");
    Serial.println(result, HEX);

    return false;
  }


  // ===========================================================================
  // Raw register values
  // ===========================================================================
  uint16_t rawTemperature =
    sensor.getResponseBuffer(REG_TEMPERATURE);

  uint16_t rawMoisture =
    sensor.getResponseBuffer(REG_MOISTURE);

  uint16_t rawEC =
    sensor.getResponseBuffer(REG_EC);

  uint16_t rawSalinity =
    sensor.getResponseBuffer(REG_SALINITY);

  uint16_t rawN =
    sensor.getResponseBuffer(REG_NITROGEN);

  uint16_t rawP =
    sensor.getResponseBuffer(REG_PHOSPHORUS);

  uint16_t rawK =
    sensor.getResponseBuffer(REG_POTASSIUM);

  uint16_t rawPH =
    sensor.getResponseBuffer(REG_PH);


  // ===========================================================================
  // Convert raw values according to manual
  // ===========================================================================

  // Temperature:
  // signed 16-bit value, divide by 10
  soil.temperature =
    (float)((int16_t)rawTemperature) / 10.0f;


  // Moisture:
  // divide by 10
  soil.moisture =
    rawMoisture / 10.0f;


  // EC:
  // direct value
  soil.ec =
    rawEC;


  // Salinity:
  // manual example provides direct register value
  soil.salinity =
    rawSalinity;


  // NPK:
  // direct mg/kg values
  soil.nitrogen =
    rawN;

  soil.phosphorus =
    rawP;

  soil.potassium =
    rawK;


  // pH:
  // divide by 10
  soil.ph =
    rawPH / 10.0f;


  soil.valid = true;

  return true;
}


// =============================================================================
// Serial Monitor output
// =============================================================================
void printSensorData() {

  Serial.println();
  Serial.println("=====================================");
  Serial.print("        SOIL SENSOR ID ");
  Serial.print(SENSOR_ID);
  Serial.println();
  Serial.println("=====================================");

  Serial.print("Temperature : ");
  Serial.print(soil.temperature, 1);
  Serial.println(" C");

  Serial.print("Moisture    : ");
  Serial.print(soil.moisture, 1);
  Serial.println(" %");

  Serial.print("EC          : ");
  Serial.print(soil.ec);
  Serial.println(" uS/cm");

  Serial.print("Salinity    : ");
  Serial.print(soil.salinity);
  Serial.println(" (raw)");

  Serial.print("Nitrogen    : ");
  Serial.print(soil.nitrogen);
  Serial.println(" mg/kg");

  Serial.print("Phosphorus  : ");
  Serial.print(soil.phosphorus);
  Serial.println(" mg/kg");

  Serial.print("Potassium   : ");
  Serial.print(soil.potassium);
  Serial.println(" mg/kg");

  Serial.print("pH          : ");
  Serial.println(soil.ph, 1);

  Serial.println("=====================================");
}


// =============================================================================
// Send readings to Blynk
//
// Existing dashboard mapping remains unchanged:
//
// V0 = Moisture
// V1 = Temperature
// V2 = EC
// V3 = pH
// V4 = Nitrogen
// V5 = Phosphorus
// V6 = Potassium
//
// Salinity is NOT sent to Blynk yet.
// =============================================================================
void sendToBlynk() {

  if (!soil.valid) {
    return;
  }


  Blynk.virtualWrite(
    V0,
    soil.moisture
  );

  Blynk.virtualWrite(
    V1,
    soil.temperature
  );

  Blynk.virtualWrite(
    V2,
    soil.ec
  );

  Blynk.virtualWrite(
    V3,
    soil.ph
  );

  Blynk.virtualWrite(
    V4,
    soil.nitrogen
  );

  Blynk.virtualWrite(
    V5,
    soil.phosphorus
  );

  Blynk.virtualWrite(
    V6,
    soil.potassium
  );


  Serial.println(
    ">>> Data sent to Blynk Cloud"
  );
}


// =============================================================================
// Send readings to Supabase
// =============================================================================
bool sendToSupabase() {

  if (!soil.valid) {
    return false;
  }


  // ===========================================================================
  // Timestamp
  // ===========================================================================
  char capturedAt[26];

  getIsoTimestamp(
    capturedAt,
    sizeof(capturedAt)
  );


  char sentAt[26];

  getIsoTimestamp(
    sentAt,
    sizeof(sentAt)
  );


  // ===========================================================================
  // Sequence / Event ID
  // ===========================================================================
  uint32_t currentSequence = 0;

  if (!getNextSequence(currentSequence)) {
    Serial.println(">>> Supabase upload skipped: persistent event ID unavailable.");
    return false;
  }

  // The namespace makes this firmware revision distinct from the old
  // DEVICE:00000001 format already stored in the database.
  char eventId[96];

  snprintf(
    eventId,
    sizeof(eventId),
    "%s:%s:%08lX:%010lu",
    SUPABASE_DEVICE_ID,
    SUPABASE_SENSOR_CODE,
    (unsigned long)eventNamespace,
    (unsigned long)currentSequence
  );


  // ===========================================================================
  // JSON payload
  //
  // Main metrics:
  // N, P, K, moisture, temperature
  //
  // raw:
  // EC, pH, salinity
  // ===========================================================================
  char payload[850];


  snprintf(
    payload,
    sizeof(payload),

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
          "\"salinity_raw\":%u,"
          "\"ph\":%.1f"

        "},"

        "\"status\":\"OK\""

      "}]"

    "}",


    sentAt,

    eventId,

    SUPABASE_SENSOR_CODE,

    (unsigned long)currentSequence,

    capturedAt,

    (unsigned int)soil.nitrogen,

    (unsigned int)soil.phosphorus,

    (unsigned int)soil.potassium,

    soil.moisture,

    soil.temperature,

    (unsigned int)soil.ec,

    (unsigned int)soil.salinity,

    soil.ph
  );


  // ===========================================================================
  // HTTP POST
  // ===========================================================================
  HTTPClient http;


  http.begin(
    SUPABASE_INGEST_URL
  );


  http.addHeader(
    "Content-Type",
    "application/json"
  );


  http.addHeader(
    "Authorization",
    "Bearer " SUPABASE_DEVICE_TOKEN
  );


  http.addHeader(
    "X-Device-Id",
    SUPABASE_DEVICE_ID
  );


  int httpCode =
    http.POST(payload);


  String response =
    http.getString();


  http.end();


  // ===========================================================================
  // Result
  // ===========================================================================
  Serial.println();


  // This firmware sends one reading per request.  HTTP 200 means it was
  // stored or was an exact duplicate; 207/409 still mean that this one item
  // needs attention and must not be reported as a successful upload.
  if (httpCode == 200) {

    Serial.print(
      ">>> Supabase OK (HTTP "
    );

    Serial.print(httpCode);

    Serial.print(
      ") seq="
    );

    Serial.println(
      currentSequence
    );

    Serial.print("event_id = ");
    Serial.println(eventId);

    Serial.println(
      response
    );

    return true;
  }

  Serial.print(
    ">>> Supabase FAILED (HTTP "
  );

  Serial.print(httpCode);

  Serial.println(")");

  Serial.print("event_id = ");
  Serial.println(eventId);

  Serial.println(
    response
  );


  return false;
}


// =============================================================================
// Timer callback
// =============================================================================
void updateSensor() {

  Serial.println();
  Serial.println(
    "Reading sensor..."
  );


  if (!readSoilSensor()) {
    return;
  }


  printSensorData();


  sendToBlynk();


  unsigned long now =
    millis();


  if (
    now - lastSupabaseSendMs
    >= SUPABASE_INTERVAL_MS
  ) {

    if (
      sendToSupabase()
    ) {

      lastSupabaseSendMs =
        now;
    }
  }
}


// =============================================================================
// Blynk connected event
// =============================================================================
BLYNK_CONNECTED() {

  Serial.println();

  Serial.println(
    "====================================="
  );

  Serial.println(
    "BLYNK CLOUD CONNECTED"
  );

  Serial.println(
    "====================================="
  );
}


// =============================================================================
// SETUP
// =============================================================================
void setup() {

  Serial.begin(115200);

  delay(1000);

  // Initialise the durable ID allocator before the first cloud upload.
  // Do not erase NVS during ordinary firmware updates or restarts.
  if (!initPersistentSequence()) {
    Serial.println("WARNING: Supabase uploads are disabled until NVS is available.");
  }

  Serial.println();

  Serial.println(
    "====================================="
  );

  Serial.println(
    " Japanese Musk Melon IoT Monitoring"
  );

  Serial.println(
    " New Soil Sensor | ID 2 | 9600 baud"
  );

  Serial.println(
    " Blynk + Supabase"
  );

  Serial.println(
    "====================================="
  );


  // ===========================================================================
  // RS485 / Modbus
  // ===========================================================================
  RS485Serial.begin(
    SENSOR_BAUD,
    SERIAL_8N1,
    RS485_RX_PIN,
    RS485_TX_PIN
  );


  sensor.begin(
    SENSOR_ID,
    RS485Serial
  );


  Serial.print(
    "RS485 initialised. ID="
  );

  Serial.print(
    SENSOR_ID
  );

  Serial.print(
    ", baud="
  );

  Serial.println(
    SENSOR_BAUD
  );


  // ===========================================================================
  // Blynk / WiFi
  // ===========================================================================
  Serial.println(
    "Connecting to WiFi / Blynk..."
  );


  Blynk.begin(
    BLYNK_AUTH_TOKEN,
    ssid,
    pass
  );


  // ===========================================================================
  // NTP
  // ===========================================================================
  Serial.println(
    "Syncing NTP time..."
  );


  configTime(
    NTP_GMT_OFFSET_SEC,
    NTP_DAYLIGHT_OFFSET_SEC,
    NTP_SERVER_1,
    NTP_SERVER_2
  );


  if (
    waitForNtp(15000UL)
  ) {

    char buf[26];

    getIsoTimestamp(
      buf,
      sizeof(buf)
    );


    Serial.print(
      "NTP synced: "
    );

    Serial.println(
      buf
    );

  } else {

    Serial.println(
      "WARNING: NTP sync timed out."
    );
  }


  // ===========================================================================
  // Sensor read every 5 seconds
  // ===========================================================================
  timer.setInterval(
    5000L,
    updateSensor
  );


  // Allow first Supabase reading immediately
  lastSupabaseSendMs =
    millis() - SUPABASE_INTERVAL_MS;


  Serial.println(
    "System ready."
  );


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
