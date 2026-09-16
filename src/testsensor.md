#include <ModbusMaster.h>

HardwareSerial RS485Serial(2);

ModbusMaster sensor1;
ModbusMaster sensor2;

void setup() {
  Serial.begin(115200);

  // RS485 sensor communication
  // Baud = 4800, 8 data bits, no parity, 1 stop bit
  RS485Serial.begin(4800, SERIAL_8N1, 16, 17);

  // Sensor IDs
  sensor1.begin(5, RS485Serial);
  sensor2.begin(2, RS485Serial);

  Serial.println("RS485 test started");
}

void readSensor(ModbusMaster &sensor, int id) {

  // Function 03
  // Start Address = 0
  // Quantity = 7
  uint8_t result = sensor.readHoldingRegisters(0, 7);

  Serial.print("Sensor ID ");
  Serial.print(id);
  Serial.print(": ");

  if (result == sensor.ku8MBSuccess) {

    Serial.println("SUCCESS");

    for (int i = 0; i < 7; i++) {
      Serial.print("Register ");
      Serial.print(i);
      Serial.print(" = ");
      Serial.println(sensor.getResponseBuffer(i));
    }

  } else {

    Serial.print("ERROR = 0x");
    Serial.println(result, HEX);
  }

  Serial.println("----------------");
}

void loop() {

  readSensor(sensor1, 5);

  delay(500);

  readSensor(sensor2, 2);

  delay(2000);
}