#include <WiFi.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_MPU6050.h>
#include <Adafruit_Sensor.h>
#include <ESP32Servo.h>
#include <ArduinoJson.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

// -------------------- Wi-Fi & MQTT Config --------------------
// For Wokwi simulation, use "Wokwi-GUEST" and ""
// For real ESP32 hardware with your hotspot, use "vivo Y28s 5G" and "usahaABIDKHALIFAH"
const char* WIFI_SSID = "Wokwi-GUEST";
const char* WIFI_PASS = "";

const char* MQTT_SERVER = "broker.hivemq.com";
const uint16_t MQTT_PORT = 1883;

const char* TOPIC_DATA = "wallcheck/data";
const char* TOPIC_RESULT = "wallcheck/result";
const char* TOPIC_CMD_START = "wallcheck/cmd/start";
const char* TOPIC_CMD_TOL = "wallcheck/cmd/tol";

// -------------------- Hardware Pins --------------------
#define SDA_PIN 21
#define SCL_PIN 22
#define SERVO_PIN 18
#define BUZZER_PIN 25
#define BUTTON_PIN 27
#define POT_PIN 34

// -------------------- OLED & Sensor Objects --------------------
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDR 0x3C

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
Adafruit_MPU6050 mpu;
Servo wallServo;

WiFiClient espClient;
PubSubClient mqttClient(espClient);

// -------------------- Control & Telemetry State --------------------
float fusedTiltDeg = 0.0f;
float distanceCm = 0.0f;
float toleranceDeg = 5.0f;
int servoAngle = 90;
char latestResultText[16] = "READY";
uint32_t msgSeq = 0;

bool oledOk = false;
bool mpuOk = false;
bool wifiConnectLogged = false;
bool wifiBeginCalled = false;

// Debounce & single-shot trigger state
bool lastButtonState = HIGH;
unsigned long lastButtonDebounceMs = 0;
const unsigned long DEBOUNCE_MS = 60;
bool checkRequested = false;

// Timing intervals
unsigned long lastLoopMs = 0;
unsigned long lastTelemetryMs = 0;
unsigned long lastWifiAttemptMs = 0;
unsigned long lastMqttAttemptMs = 0;
const unsigned long TELEMETRY_INTERVAL_MS = 1000;
const unsigned long WIFI_RETRY_INTERVAL_MS = 20000;
const unsigned long MQTT_RETRY_INTERVAL_MS = 3000;

// -------------------- Helpers --------------------
float clampFloat(float val, float minVal, float maxVal) {
  if (val < minVal) return minVal;
  if (val > maxVal) return maxVal;
  return val;
}

int clampInt(int val, int minVal, int maxVal) {
  if (val < minVal) return minVal;
  if (val > maxVal) return maxVal;
  return val;
}

void beepPattern(int count, int onMs, int offMs) {
  for (int i = 0; i < count; i++) {
    tone(BUZZER_PIN, 2000, onMs);
    delay(onMs);
    noTone(BUZZER_PIN);
    if (i < count - 1) delay(offMs);
  }
}

void updateOled() {
  if (!oledOk) return;

  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);

  display.printf("WALL QA TOL:%.1f\n", toleranceDeg);
  display.printf("Tilt      : %+.1f deg\n", fusedTiltDeg);
  display.printf("Gap Dist  : %.1f cm\n", distanceCm);
  display.printf("Servo Cmd : %d deg\n", servoAngle);
  display.printf("SEQ:#%lu %s", static_cast<unsigned long>(msgSeq), latestResultText);

  display.display();
}

void publishJson(const char* topic,
                 float tiltVal,
                 float gapVal,
                 int servoVal,
                 float tolVal,
                 uint32_t seqVal,
                 const char* resultStatus) {
  char jsonBuf[256];

  if (resultStatus != nullptr && strlen(resultStatus) > 0) {
    snprintf(jsonBuf, sizeof(jsonBuf),
             "{\"tilt\":%.2f,\"distance_cm\":%.1f,\"servo\":%d,\"tolerance\":%.1f,\"seq\":%lu,\"result\":\"%s\"}",
             tiltVal, gapVal, servoVal, tolVal, static_cast<unsigned long>(seqVal), resultStatus);
  } else {
    snprintf(jsonBuf, sizeof(jsonBuf),
             "{\"tilt\":%.2f,\"distance_cm\":%.1f,\"servo\":%d,\"tolerance\":%.1f,\"seq\":%lu}",
             tiltVal, gapVal, servoVal, tolVal, static_cast<unsigned long>(seqVal));
  }

  if (!mqttClient.connected()) return;

  if (!mqttClient.publish(topic, jsonBuf)) {
    Serial.printf("MQTT publish failed on %s (len=%u, state=%d)\n",
                  topic, static_cast<unsigned int>(strlen(jsonBuf)), mqttClient.state());
  }
}

void runWallCheck() {
  msgSeq++;

  float correction = clampFloat(-fusedTiltDeg, -45.0f, 45.0f);
  servoAngle = clampInt(static_cast<int>(roundf(90.0f + correction)), 0, 180);
  wallServo.write(servoAngle);

  bool passed = (fabsf(fusedTiltDeg) <= toleranceDeg);
  const char* statusStr = passed ? "PASS" : "FAIL";
  snprintf(latestResultText, sizeof(latestResultText), "%s", statusStr);

  if (passed) {
    beepPattern(1, 90, 50);
  } else {
    beepPattern(3, 100, 80);
  }

  Serial.printf("Check -> Tilt: %.2f deg | Gap: %.1f cm | Tol: %.1f | Servo: %d | Result: %s\n",
                fusedTiltDeg, distanceCm, toleranceDeg, servoAngle, statusStr);

  publishJson(TOPIC_RESULT, fusedTiltDeg, distanceCm, servoAngle, toleranceDeg, msgSeq, statusStr);
  updateOled();
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  char msgBuf[128];
  size_t copyLen = (length < sizeof(msgBuf) - 1) ? length : (sizeof(msgBuf) - 1);
  memcpy(msgBuf, payload, copyLen);
  msgBuf[copyLen] = '\0';

  char* start = msgBuf;
  while (*start == ' ' || *start == '\r' || *start == '\n' || *start == '\t') {
    start++;
  }
  char* end = start + strlen(start);
  while (end > start && (*(end - 1) == ' ' || *(end - 1) == '\r' || *(end - 1) == '\n' || *(end - 1) == '\t')) {
    end--;
    *end = '\0';
  }

  if (strcmp(topic, TOPIC_CMD_START) == 0) {
    checkRequested = true;
  } else if (strcmp(topic, TOPIC_CMD_TOL) == 0) {
    float parsedTol = strtof(start, nullptr);
    if (start[0] == '{') {
      JsonDocument doc;
      if (!deserializeJson(doc, start)) {
        if (!doc["tolerance"].isNull()) parsedTol = doc["tolerance"].as<float>();
        else if (!doc["tol"].isNull()) parsedTol = doc["tol"].as<float>();
      }
    }

    if (isfinite(parsedTol) && parsedTol >= 0.5f && parsedTol <= 45.0f) {
      toleranceDeg = parsedTol;
      Serial.printf("Updated tolerance via MQTT: %.2f\n", toleranceDeg);
      updateOled();
    } else {
      Serial.printf("Rejected out-of-range tolerance via MQTT: %s\n", start);
    }
  }
}

void serviceWiFi(unsigned long now) {
  wl_status_t status = WiFi.status();
  if (status == WL_CONNECTED) {
    if (!wifiConnectLogged) {
      wifiConnectLogged = true;
      Serial.print("WiFi connected! IP: ");
      Serial.println(WiFi.localIP());
    }
    return;
  }

  wifiConnectLogged = false;

  bool explicitFailure = (status == WL_CONNECT_FAILED || status == WL_CONNECTION_LOST || status == WL_NO_SSID_AVAIL);
  bool initialStart = !wifiBeginCalled;
  bool timedOutRetry = wifiBeginCalled && ((now - lastWifiAttemptMs) >= WIFI_RETRY_INTERVAL_MS);

  if (initialStart || (explicitFailure && timedOutRetry) || timedOutRetry) {
    wifiBeginCalled = true;
    lastWifiAttemptMs = now;
    Serial.printf("Connecting to WiFi (%s)...\n", WIFI_SSID);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }
}

void serviceMqtt(unsigned long now) {
  if (WiFi.status() != WL_CONNECTED) return;

  if (mqttClient.connected()) {
    mqttClient.loop();
    return;
  }

  if (lastMqttAttemptMs == 0 || (now - lastMqttAttemptMs) >= MQTT_RETRY_INTERVAL_MS) {
    lastMqttAttemptMs = now;
    Serial.print("Connecting to MQTT...");
    char clientId[32];
    snprintf(clientId, sizeof(clientId), "wokwi-wallqa-%lu", static_cast<unsigned long>(random(1000, 9999)));
    if (mqttClient.connect(clientId)) {
      Serial.println("connected");
      mqttClient.subscribe(TOPIC_CMD_START);
      mqttClient.subscribe(TOPIC_CMD_TOL);
    } else {
      Serial.printf("failed (rc=%d)\n", mqttClient.state());
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  randomSeed(micros());

  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  analogReadResolution(12);

  Wire.begin(SDA_PIN, SCL_PIN);

  oledOk = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (oledOk) {
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 0);
    display.println("Booting Wall QA...");
    display.display();
  } else {
    Serial.println("SSD1306 init failed");
  }

  mpuOk = mpu.begin();
  if (mpuOk) {
    mpu.setAccelerometerRange(MPU6050_RANGE_4_G);
    mpu.setGyroRange(MPU6050_RANGE_500_DEG);
    mpu.setFilterBandwidth(MPU6050_BAND_21_HZ);
  } else {
    Serial.println("MPU6050 init failed");
  }

  wallServo.setPeriodHertz(50);
  wallServo.attach(SERVO_PIN, 500, 2400);
  wallServo.write(servoAngle);

  WiFi.mode(WIFI_STA);

  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  mqttClient.setBufferSize(512);
  mqttClient.setCallback(mqttCallback);

  unsigned long startNow = millis();
  serviceWiFi(startNow);

  lastLoopMs = startNow;
  updateOled();
}

void loop() {
  unsigned long now = millis();
  float dt = (now - lastLoopMs) / 1000.0f;
  if (dt <= 0.0f || dt > 1.0f) dt = 0.02f;
  lastLoopMs = now;

  serviceWiFi(now);
  serviceMqtt(now);

  int rawPot = analogRead(POT_PIN);
  distanceCm = clampFloat((rawPot / 4095.0f) * 100.0f, 0.0f, 100.0f);

  if (mpuOk) {
    sensors_event_t a, g, temp;
    mpu.getEvent(&a, &g, &temp);

    float accelPitchDeg = atan2f(-a.acceleration.x,
                                 sqrtf(a.acceleration.y * a.acceleration.y +
                                       a.acceleration.z * a.acceleration.z)) * 180.0f / PI;
    float gyroPitchRateDeg = g.gyro.y * 180.0f / PI;

    fusedTiltDeg = 0.96f * (fusedTiltDeg + gyroPitchRateDeg * dt) + 0.04f * accelPitchDeg;
  }

  bool reading = digitalRead(BUTTON_PIN);
  if (reading != lastButtonState) {
    lastButtonDebounceMs = now;
    lastButtonState = reading;
  }
  static bool buttonHandled = false;
  if ((now - lastButtonDebounceMs) > DEBOUNCE_MS) {
    if (reading == LOW && !buttonHandled) {
      checkRequested = true;
      buttonHandled = true;
    } else if (reading == HIGH) {
      buttonHandled = false;
    }
  }

  if (checkRequested) {
    checkRequested = false;
    runWallCheck();
  }

  if (now - lastTelemetryMs >= TELEMETRY_INTERVAL_MS) {
    lastTelemetryMs = now;
    msgSeq++;
    publishJson(TOPIC_DATA, fusedTiltDeg, distanceCm, servoAngle, toleranceDeg, msgSeq, nullptr);
    updateOled();
  }
}
