#define BLYNK_TEMPLATE_ID "TMPL69SExrTLo"
#define BLYNK_TEMPLATE_NAME "IoTmelon"
#define BLYNK_AUTH_TOKEN "p9A5sqkslhVQkXrzBRLUDgnc8pyXV4Y4"
#include <WiFi.h>
#include <BlynkSimpleEsp32.h>
#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>


// Wi-Fi setting
char ssid[] = "KC";
char pass[] = "zlcw0248";

// =======================
// OLED Settings
// =======================
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1
#define OLED_ADDRESS 0x3C

// =======================
// Sensor Pins
// =======================
#define DHTPIN 13
#define DHTTYPE DHT22

#define SOIL_PIN 33



#define BLYNK_PRINT Serial

BlynkTimer timer;

// =======================
// Objects
// =======================
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
DHT dht(DHTPIN, DHTTYPE);

// =======================
// Timing
// =======================
unsigned long previousMillis = 0;
const unsigned long interval = 2000;  // Read every 2 seconds

// =======================
// Blynk Connection Check
// =======================
void checkConnection() {
  Serial.println("------ CONNECTION CHECK ------");

  Serial.print("WiFi status: ");
  Serial.println(WiFi.status());

  Serial.print("WiFi IP: ");
  Serial.println(WiFi.localIP());

  Serial.print("Blynk connected: ");
  Serial.println(Blynk.connected() ? "YES" : "NO");

  Serial.println("------------------------------");
}

void setup() {
  Serial.begin(115200);
  delay(1000);

  Serial.println("=================================");
  Serial.println("ESP32 Monitoring System Starting");
  Serial.println("=================================");

  // Start I2C for OLED
  Wire.begin(21, 22);  // SDA = GPIO21, SCL = GPIO22

  // Start OLED
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS)) {
    Serial.println("ERROR: OLED initialization failed!");
    while (true) {
      delay(1000);
    }
  }

  // Initial OLED message
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println("IoT Melon Monitor");
  display.println("Connecting Blynk...");
  display.display();

  // Start DHT22
  dht.begin();

  // Soil sensor input
  pinMode(SOIL_PIN, INPUT);

  Serial.println("Starting ESP32 Blynk connection...");
  Serial.print("Connecting to WiFi: ");
  Serial.println(ssid);

  // Connect to Blynk Cloud
  Blynk.begin(BLYNK_AUTH_TOKEN, ssid, pass, "blynk.cloud", 80);

  Serial.println("Blynk.begin() completed.");

  display.clearDisplay();
  display.setCursor(0, 0);
  display.println("IoT Melon Monitor");

  if (Blynk.connected()) {
    display.println("Blynk: Connected");
    Serial.println("Blynk connected successfully.");
  } else {
    display.println("Blynk: Offline");
    Serial.println("Blynk is not connected.");
  }

  display.display();

  // Check connection every 5 seconds
  timer.setInterval(5000L, checkConnection);

  delay(2000);
}

void loop() {
  unsigned long currentMillis = millis();

  Blynk.run();
  timer.run();

  if (currentMillis - previousMillis >= interval) {
    previousMillis = currentMillis;

    // =======================
    // Read Sensors
    // =======================
    int soilRaw = analogRead(SOIL_PIN);
    float temperature = dht.readTemperature();
    float humidity = dht.readHumidity();

    // =======================
    // Serial Monitor Output
    // =======================
    Serial.println("------ SENSOR READ ------");

    Serial.print("Soil Raw: ");
    Serial.println(soilRaw);

    if (isnan(temperature) || isnan(humidity)) {
      Serial.println("DHT22 read failed!");
    } else {
      Serial.print("Temperature: ");
      Serial.print(temperature);
      Serial.println(" C");

      Serial.print("Humidity: ");
      Serial.print(humidity);
      Serial.println(" %");
    }

    Serial.print("Blynk Status: ");
    Serial.println(Blynk.connected() ? "Connected" : "Offline");

    // =======================
    // Upload to Blynk Cloud
    // =======================
    if (Blynk.connected()) {
      Blynk.virtualWrite(V0, soilRaw);

      if (!isnan(temperature) && !isnan(humidity)) {
        Blynk.virtualWrite(V1, temperature);
        Blynk.virtualWrite(V2, humidity);
      }

      Serial.println("Data uploaded to Blynk Cloud.");
    } else {
      Serial.println("Data not uploaded because Blynk is offline.");
    }

    // =======================
    // OLED Output
    // =======================
    display.clearDisplay();
    display.setCursor(0, 0);
    display.setTextSize(1);

    display.println("IoT Melon Monitor");
    display.println("----------------");

    display.print("Soil: ");
    display.println(soilRaw);

    if (isnan(temperature) || isnan(humidity)) {
      display.println("DHT22: Failed");
    } else {
      display.print("Temp: ");
      display.print(temperature, 1);
      display.println(" C");

      display.print("Hum : ");
      display.print(humidity, 1);
      display.println(" %");
    }

    display.println("----------------");

    if (soilRaw >= 3800) {
      display.println("Soil: Very Dry");
    } else if (soilRaw >= 2500) {
      display.println("Soil: Dry");
    } else if (soilRaw >= 1200) {
      display.println("Soil: Moist");
    } else {
      display.println("Soil: Wet");
    }

    display.print("Blynk: ");
    display.println(Blynk.connected() ? "Online" : "Offline");

    display.display();
  }
}