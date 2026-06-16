#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

// ===== WiFi =====
const char* WIFI_SSID = "PatrolY60";      // Имя точки доступа в машине
const char* WIFI_PASS = "y601990rd28";     // Пароль

// ===== MQTT =====
const char* MQTT_BROKER = "broker.hivemq.com";  // Бесплатный MQTT-брокер
const int   MQTT_PORT = 1883;
const char* MQTT_USER = "";
const char* MQTT_PASS = "";

const char* TOPIC_CMD     = "patroly60/command";    // Входящие команды
const char* TOPIC_STATUS  = "patroly60/status";     // Исходящий статус (ESP32 → все)
const char* TOPIC_SYNC    = "patroly60/sync";       // Синхронизация (все ↔ все)
const char* TOPIC_SENTRY  = "patroly60/sentry";     // Оповещения Sentry
const char* TOPIC_MEDIA   = "patroly60/media";      // Управление музыкой/радио

// ===== Уникальный ID устройства =====
#define DEVICE_ID "y60-1990"

// ===== Реле (активный LOW для модуля с оптронной развязкой) =====
// Если реле активные HIGH — замените LOW на HIGH
#define RELAY_ACTIVE LOW

// Свечи накала (RD28 diesel glow plugs)
#define PIN_GLOW     26
  
// Стартер
#define PIN_STARTER  27

// Замки: импульс на открытие/закрытие (реле на 1 сек)
#define PIN_LOCK     14

// Сигнализация: переключение (поставить/снять)
#define PIN_ALARM    12

// Sentry Mode: питание видеорегистратора
#define PIN_SENTRY   13

// Аудио: управление источником (реле переключения AUX)
#define PIN_AUDIO_SEL  25  // HIGH = Радио, LOW = Телефон (AUX)
#define PIN_AMP        33  // Управление усилителем (активный HIGH)

// ===== Аудио-состояние =====
struct {
  bool play  = false;   // Воспроизведение с телефона
  int  cur   = 0;       // Текущий трек
  bool radio = false;   // Радио включено
} audioState;

// ===== Состояние =====
struct {
  bool engine = false;
  bool lock   = true;
  bool alarm  = false;
  bool sentry  = false;
  float voltage = 0;
} carState;

WiFiClient espClient;
PubSubClient mqtt(espClient);

unsigned long lastStatusPub = 0;
unsigned long lastPing = 0;
unsigned long engineRunTime = 0;
bool glowActive = false;
unsigned long glowStartTime = 0;

// ===== Прототипы =====
void setupPins();
void connectWiFi();
void connectMQTT();
void callback(char* topic, byte* payload, unsigned int length);
void publishStatus();
void publishSentryAlert(const char* msg);
float readBatteryVoltage();
void engineStart();
void engineStop();
void toggleLock();
void toggleAlarm();
void glowPlugs();

// ===== SETUP =====
void setup() {
  Serial.begin(115200);
  Serial.println("\n=== Patrol Y60 — ESP32 Controller ===");
  Serial.printf("Device: %s\n", DEVICE_ID);

  setupPins();
  connectWiFi();
  mqtt.setServer(MQTT_BROKER, MQTT_PORT);
  mqtt.setCallback(callback);

  // Первичная публикация статуса
  delay(1000);
  publishStatus();
}

void loop() {
  if (!mqtt.connected()) {
    connectMQTT();
  }
  mqtt.loop();

  // Пинг каждые 30 сек
  if (millis() - lastPing > 30000) {
    lastPing = millis();
    Serial.println("[PING]");
  }

  // Публикация статуса каждые 60 сек
  if (millis() - lastStatusPub > 60000) {
    lastStatusPub = millis();
    publishStatus();
  }

  // Авто-отключение двигателя через 30 минут
  if (carState.engine && (millis() - engineRunTime > 1800000)) {
    Serial.println("[AUTO-STOP] Engine timeout 30 min");
    engineStop();
  }

  // Свечи накала: отключить через 10 сек
  if (glowActive && (millis() - glowStartTime > 10000)) {
    digitalWrite(PIN_GLOW, !RELAY_ACTIVE);
    glowActive = false;
    Serial.println("[GLOW] Off after 10s");
  }

  // Чтение напряжения каждые 5 сек
  static unsigned long lastVolt = 0;
  if (millis() - lastVolt > 5000) {
    lastVolt = millis();
    carState.voltage = readBatteryVoltage();
  }

  delay(10);
}

// ===== ПИНЫ =====
void setupPins() {
  pinMode(PIN_GLOW, OUTPUT);
  pinMode(PIN_STARTER, OUTPUT);
  pinMode(PIN_LOCK, OUTPUT);
  pinMode(PIN_ALARM, OUTPUT);
  pinMode(PIN_SENTRY, OUTPUT);
  pinMode(PIN_AUDIO_SEL, OUTPUT);
  pinMode(PIN_AMP, OUTPUT);

  // Все реле выключены
  digitalWrite(PIN_GLOW, !RELAY_ACTIVE);
  digitalWrite(PIN_STARTER, !RELAY_ACTIVE);
  digitalWrite(PIN_LOCK, !RELAY_ACTIVE);
  digitalWrite(PIN_ALARM, !RELAY_ACTIVE);
  digitalWrite(PIN_SENTRY, !RELAY_ACTIVE);
  digitalWrite(PIN_AUDIO_SEL, LOW);  // Телефон (AUX) по умолчанию
  digitalWrite(PIN_AMP, LOW);        // Усилитель выключен

  Serial.println("[PINS] All relays OFF");
}

// ===== WiFi =====
void connectWiFi() {
  Serial.printf("[WiFi] Connecting to %s", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 40) {
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n[WiFi] Connected");
    Serial.printf("[WiFi] IP: %s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("\n[WiFi] FAILED — проверьте SSID/пароль");
  }
}

// ===== MQTT =====
void connectMQTT() {
  while (!mqtt.connected()) {
    Serial.print("[MQTT] Connecting...");
    if (mqtt.connect(DEVICE_ID, MQTT_USER, MQTT_PASS, TOPIC_STATUS, 1, true, "{\"online\":false}")) {
      Serial.println(" OK");
      mqtt.subscribe(TOPIC_CMD);
      mqtt.subscribe(TOPIC_SYNC);
      mqtt.subscribe(TOPIC_MEDIA);
      Serial.printf("[MQTT] Subscribed to: %s, %s, %s\n", TOPIC_CMD, TOPIC_SYNC, TOPIC_MEDIA);

      // online = true
      publishStatus();
    } else {
      Serial.printf(" FAILED (rc=%d), retry in 5s\n", mqtt.state());
      delay(5000);
    }
  }
}

// ===== ОБРАБОТКА КОМАНД =====
void callback(char* topic, byte* payload, unsigned int length) {
  char msg[length + 1];
  memcpy(msg, payload, length);
  msg[length] = '\0';

  Serial.printf("[MQTT] Received on %s: %s\n", topic, msg);

  // Парсим JSON
  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, msg);

  if (error) {
    Serial.printf("[MQTT] JSON parse error: %s\n", error.c_str());
    return;
  }

  // Если пришёл sync (от телефона) — обновить состояние и разослать всем
  // Обработка медиа-команд (от телефона)
  const char* topicMedia = TOPIC_MEDIA;
  if (strcmp(topic, topicMedia) == 0) {
    const char* cmd = doc["cmd"] | "";
    Serial.printf("[MEDIA] Command: %s\n", cmd);

    if (strcmp(cmd, "play") == 0) {
      audioState.play = true;
      audioState.radio = false;
      digitalWrite(PIN_AUDIO_SEL, LOW);  // Телефон на AUX
      digitalWrite(PIN_AMP, HIGH);       // Усилитель вкл
    } else if (strcmp(cmd, "pause") == 0) {
      audioState.play = false;
      digitalWrite(PIN_AMP, LOW);        // Усилитель выкл
    } else if (strcmp(cmd, "next") == 0) {
      audioState.cur = (audioState.cur + 1) % 50;  // Циклически
    } else if (strcmp(cmd, "prev") == 0) {
      audioState.cur = (audioState.cur - 1 + 50) % 50;
    } else if (strcmp(cmd, "radio_on") == 0) {
      audioState.radio = true;
      audioState.play = false;
      digitalWrite(PIN_AUDIO_SEL, HIGH); // Радио на AUX
      digitalWrite(PIN_AMP, HIGH);       // Усилитель вкл
    } else if (strcmp(cmd, "radio_off") == 0) {
      audioState.radio = false;
      digitalWrite(PIN_AUDIO_SEL, LOW);
      digitalWrite(PIN_AMP, LOW);
    }

    publishStatus();
    return;
  }

  const char* type = doc["type"] | "";
  if (strcmp(type, "sync") == 0) {
    JsonObject car = doc["car"];
    if (!car.isNull()) {
      if (car["engine"].is<bool>()) carState.engine = car["engine"];
      if (car["lock"].is<bool>())   carState.lock   = car["lock"];
      if (car["alarm"].is<bool>())  carState.alarm  = car["alarm"];
      if (car["sentry"].is<bool>()) carState.sentry = car["sentry"];
      digitalWrite(PIN_SENTRY, carState.sentry ? RELAY_ACTIVE : !RELAY_ACTIVE);
      Serial.printf("[SYNC] State applied from %s\n", sender);
      publishStatus();
    }
    JsonObject audio = doc["audio"];
    if (!audio.isNull()) {
      if (audio["play"].is<bool>())  audioState.play  = audio["play"];
      if (audio["cur"].is<int>())    audioState.cur   = audio["cur"];
      if (audio["radio"].is<bool>()) audioState.radio = audio["radio"];
      digitalWrite(PIN_AUDIO_SEL, audioState.radio ? HIGH : LOW);
      digitalWrite(PIN_AMP, (audioState.play || audioState.radio) ? HIGH : LOW);
    }
    return;
  }

  const char* command = doc["cmd"] | "";
  bool value = doc["val"] | false;
  const char* sender = doc["from"] | "unknown";

  // Подтверждение команды
  Serial.printf("[CMD] %s from %s (val=%d)\n", command, sender, value);

  if (strcmp(command, "engine") == 0) {
    if (value && !carState.engine) {
      engineStart();
    } else if (!value && carState.engine) {
      engineStop();
    }

  } else if (strcmp(command, "lock") == 0) {
    toggleLock();

  } else if (strcmp(command, "alarm") == 0) {
    toggleAlarm();

  } else if (strcmp(command, "sentry") == 0) {
    carState.sentry = value;
    digitalWrite(PIN_SENTRY, value ? RELAY_ACTIVE : !RELAY_ACTIVE);
    Serial.printf("[SENTRY] %s\n", value ? "ON" : "OFF");

  } else if (strcmp(command, "status") == 0) {
    publishStatus();

  } else if (strcmp(command, "ping") == 0) {
    // Просто пинг — статус уже публикуется
    Serial.println("[PONG]");

  } else {
    Serial.printf("[WARN] Unknown command: %s\n", command);
  }

  // Публикуем обновлённый статус
  publishStatus();
}

// ===== ЗАПУСК ДВИГАТЕЛЯ (RD28 дизель) =====
void engineStart() {
  if (carState.engine) {
    Serial.println("[ENGINE] Already running");
    return;
  }

  Serial.println("[START] Sequence begin (RD28 diesel)");

  // 1. Включить свечи накала на 8 секунд
  Serial.println("[GLOW] ON (8s pre-heat)");
  digitalWrite(PIN_GLOW, RELAY_ACTIVE);
  glowActive = true;
  glowStartTime = millis();
  delay(8000);

  // 2. Включить стартер на 3 секунды
  Serial.println("[STARTER] ON (3s crank)");
  digitalWrite(PIN_STARTER, RELAY_ACTIVE);
  delay(3000);
  digitalWrite(PIN_STARTER, !RELAY_ACTIVE);
  
  // 3. Отключить свечи через 2 секунды после стартера
  delay(2000);
  digitalWrite(PIN_GLOW, !RELAY_ACTIVE);
  glowActive = false;
  Serial.println("[GLOW] OFF");

  // 4. Пометить двигатель как заведённый
  carState.engine = true;
  engineRunTime = millis();
  Serial.println("[START] Sequence complete — engine ON");
}

// ===== ОСТАНОВ ДВИГАТЕЛЯ =====
void engineStop() {
  if (!carState.engine) {
    Serial.println("[ENGINE] Already stopped");
    return;
  }

  // Для дизеля: просто прекратить подачу топлива
  // Здесь: импульс на реле остановки (если есть)
  Serial.println("[STOP] Engine OFF");
  carState.engine = false;
}

// ===== ЗАМКИ =====
void toggleLock() {
  carState.lock = !carState.lock;

  // Импульс: 500 мс на реле замков
  Serial.printf("[LOCK] %s\n", carState.lock ? "LOCKING" : "UNLOCKING");
  digitalWrite(PIN_LOCK, RELAY_ACTIVE);
  delay(500);
  digitalWrite(PIN_LOCK, !RELAY_ACTIVE);
}

// ===== СИГНАЛИЗАЦИЯ =====
void toggleAlarm() {
  carState.alarm = !carState.alarm;

  // Импульс 300 мс
  Serial.printf("[ALARM] %s\n", carState.alarm ? "ARMING" : "DISARMING");
  digitalWrite(PIN_ALARM, RELAY_ACTIVE);
  delay(300);
  digitalWrite(PIN_ALARM, !RELAY_ACTIVE);
}

// ===== ПУБЛИКАЦИЯ СТАТУСА =====
void publishStatus() {
  JsonDocument doc;
  doc["id"] = DEVICE_ID;
  doc["type"] = "car_status";
  doc["online"] = true;

  JsonObject car = doc["car"].to<JsonObject>();
  car["engine"] = carState.engine;
  car["lock"] = carState.lock;
  car["alarm"] = carState.alarm;
  car["sentry"] = carState.sentry;
  car["voltage"] = carState.voltage;

  doc["wifi"] = WiFi.RSSI();

  // Состояние аудио
  JsonObject audio = doc["audio"].to<JsonObject>();
  audio["play"]  = audioState.play;
  audio["cur"]   = audioState.cur;
  audio["radio"] = audioState.radio;

  char buffer[320];
  serializeJson(doc, buffer);
  Serial.printf("[MQTT] Publish: %s\n", buffer);

  // Публикуем в оба топика: статус (для долгосрочного) и sync (для мгновенной синхронизации)
  mqtt.publish(TOPIC_STATUS, buffer, true);
  mqtt.publish(TOPIC_SYNC, buffer);
}

// ===== SENTRY =====
void publishSentryAlert(const char* msg) {
  if (!carState.sentry) return;

  JsonDocument doc;
  doc["type"] = "alert";
  doc["msg"] = msg;
  doc["time"] = millis() / 1000;

  char buffer[128];
  serializeJson(doc, buffer);
  Serial.printf("[SENTRY] Alert: %s\n", buffer);

  mqtt.publish(TOPIC_SENTRY, buffer, true);
}

// ===== ЧТЕНИЕ НАПРЯЖЕНИЯ АКБ =====
float readBatteryVoltage() {
  // Вход: делитель на ADC (GPIO34)
  // R1=100k, R2=10k  ->   Vin = ADC * 5.0 * (R1+R2)/R2 / 4095
  // При 12.6V на ADC ~ 2.29V
  const float R1 = 100000.0;
  const float R2 = 10000.0;
  const float REF = 3.3;
  const float ADC_MAX = 4095.0;

  int raw = analogRead(34);
  float vADC = raw * REF / ADC_MAX;
  float vBatt = vADC * (R1 + R2) / R2;

  // Фильтр от дребезга
  static float filtered = 12.0;
  filtered = filtered * 0.7 + vBatt * 0.3;

  return filtered;
}
