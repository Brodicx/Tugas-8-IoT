#include <WiFi.h>
#include <PubSubClient.h>
#include <ESP32Servo.h>
#include <math.h>

// Konfigurasi Wi-Fi Virtual Wokwi
const char* ssid = "Wokwi-GUEST";
const char* password = "";

// Konfigurasi MQTT Broker Publik
const char* mqtt_server = "broker.hivemq.com";
const int mqtt_port = 1883;

// ID Perangkat Unik (samakan dengan input di Web Dashboard)
const String DEVICE_ID = "arm_iot_01";

WiFiClient espClient;
PubSubClient client(espClient);

// Objek 4 Motor Servo
Servo servoBase;
Servo servoShoulder;
Servo servoElbow;
Servo servoGripper;

// Pemetaan Pin GPIO ESP32
const int pinBase = 13;
const int pinShoulder = 14;
const int pinElbow = 27;
const int pinGripper = 26;
const int pinPushButton = 32;   // Tombol Home Position lokal
const int pinLimitSwitch = 33;  // Sakelar pengaman batas ruang kerja
const int pinLedStatus = 2;

// Variabel Sudut Aktual & Sudut Target (Smooth Movement)
int curBase = 90, curShoulder = 90, curElbow = 90, curGripper = 45;
int targetBase = 90, targetShoulder = 90, targetElbow = 90, targetGripper = 45;

// Variabel Urutan Preset (0 = bebas, 1 = Base, 2 = Shoulder, 3 = Elbow, 4 = Gripper)
int presetPhase = 0;
int seqBase = 90, seqShoulder = 90, seqElbow = 90, seqGripper = 45;

// Parameter Dimensi Lengan Virtual untuk Kinematika Maju (cm)
const float L1 = 10.0; // Tinggi tiang Base
const float L2 = 12.0; // Panjang lengan Shoulder
const float L3 = 12.0; // Panjang lengan Elbow

// Status Sistem & Pewaktu Non-Blocking
bool limitReached = false;
bool lastLimitState = false;
unsigned long lastServoStepTime = 0;
unsigned long lastTelemetryTime = 0;
unsigned long lastButtonTime = 0;
unsigned long lastBlinkTime = 0;
bool ledBlinkState = false;

const unsigned long servoStepInterval = 15;   // Kecepatan gerak halus (ms per 1 derajat)
const unsigned long telemetryInterval = 1000; // Interval kirim telemetri rutin (ms)

void setup_wifi() {
  delay(10);
  Serial.println();
  Serial.print("Menghubungkan ke Wi-Fi: ");
  Serial.println(ssid);

  WiFi.begin(ssid, password, 6);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }

  Serial.println("\nWi-Fi Terhubung!");
  Serial.print("Alamat IP: ");
  Serial.println(WiFi.localIP());
}

// Mengirim data telemetri sudut aktual, koordinat (X,Y,Z), dan status limit ke Web Dashboard
void publishTelemetry() {
  if (!client.connected()) return;

  // Perhitungan Kinematika Maju (Forward Kinematics) ke koordinat spasial (X, Y, Z)
  float rad1 = radians(curBase - 90.0);
  float rad2 = radians(curShoulder);
  float rad3 = radians(curShoulder + (curElbow - 90.0));

  float r = L2 * cos(rad2) + L3 * cos(rad3);
  float posX = r * sin(rad1);
  float posY = r * cos(rad1);
  float posZ = L1 + L2 * sin(rad2) + L3 * sin(rad3);

  String payload = "{";
  payload += "\"base\":" + String(curBase) + ",";
  payload += "\"shoulder\":" + String(curShoulder) + ",";
  payload += "\"elbow\":" + String(curElbow) + ",";
  payload += "\"gripper\":" + String(curGripper) + ",";
  payload += "\"x\":" + String(posX, 1) + ",";
  payload += "\"y\":" + String(posY, 1) + ",";
  payload += "\"z\":" + String(posZ, 1) + ",";
  payload += "\"limit\":" + String(limitReached ? "true" : "false") + ",";
  payload += "\"status\":\"" + String(limitReached ? "LIMIT REACHED" : "AMAN") + "\"";
  payload += "}";

  String pubTopic = "praktikum/" + DEVICE_ID + "/telemetry";
  client.publish(pubTopic.c_str(), payload.c_str());
}

// Memulai eksekusi preset secara berurutan (Base -> Shoulder -> Elbow -> Gripper)
void startPresetSequence(int b, int s, int e, int g) {
  if (limitReached) {
    Serial.println("[PERINGATAN] Preset ditolak karena Limit Switch aktif!");
    return;
  }
  seqBase = constrain(b, 0, 180);
  seqShoulder = constrain(s, 0, 180);
  seqElbow = constrain(e, 0, 180);
  seqGripper = constrain(g, 0, 180);
  presetPhase = 1;
}

// Callback MQTT saat menerima perintah dari Web Dashboard
void callback(char* topic, byte* payload, unsigned int length) {
  String topikStr = String(topic);
  String pesanStr = "";

  for (unsigned int i = 0; i < length; i++) {
    pesanStr += (char)payload[i];
  }
  pesanStr.trim();

  if (limitReached) {
    Serial.println("[BAHAYA] Limit Switch aktif! Perintah dari dashboard diabaikan.");
    publishTelemetry();
    return;
  }

  // Perintah Mode Preset Otomatis
  if (topikStr.endsWith("/preset")) {
    Serial.println("Menjalankan Preset Sequence: " + pesanStr);
    if (pesanStr == "home") {
      startPresetSequence(90, 90, 90, 45);
    } else if (pesanStr == "pick") {
      startPresetSequence(45, 135, 60, 20);
    } else if (pesanStr == "place") {
      startPresetSequence(140, 80, 110, 150);
    }
    return;
  }

  // Perintah Kendali Sendi Individual (Slider / Input Angka)
  int sudut = constrain(pesanStr.toInt(), 0, 180);
  presetPhase = 0; // Hentikan mode urutan preset jika user menggeser slider manual

  Serial.print("Topik: ");
  Serial.print(topikStr);
  Serial.print(" | Target Sudut: ");
  Serial.println(sudut);

  if (topikStr.endsWith("/base")) {
    targetBase = sudut;
  } else if (topikStr.endsWith("/shoulder")) {
    targetShoulder = sudut;
  } else if (topikStr.endsWith("/elbow")) {
    targetElbow = sudut;
  } else if (topikStr.endsWith("/gripper")) {
    targetGripper = sudut;
  }
}

void reconnect() {
  while (!client.connected()) {
    digitalWrite(pinLedStatus, LOW);
    Serial.print("Menghubungkan ke MQTT Broker...");

    String clientId = "ESP32Arm-" + DEVICE_ID + "-" + String(random(0xffff), HEX);

    if (client.connect(clientId.c_str())) {
      Serial.println("Terhubung!");
      digitalWrite(pinLedStatus, HIGH);

      String subCmd = "praktikum/" + DEVICE_ID + "/cmd/#";
      String subPreset = "praktikum/" + DEVICE_ID + "/preset";
      client.subscribe(subCmd.c_str());
      client.subscribe(subPreset.c_str());

      Serial.println("Subscribe ke: " + subCmd + " & " + subPreset);
      publishTelemetry();
    } else {
      Serial.print("Gagal, rc=");
      Serial.print(client.state());
      Serial.println(" mencoba lagi dalam 2 detik...");
      delay(2000);
    }
  }
}

void setup() {
  Serial.begin(115200);

  pinMode(pinLedStatus, OUTPUT);
  pinMode(pinPushButton, INPUT_PULLUP);
  pinMode(pinLimitSwitch, INPUT_PULLUP);

  // Inisialisasi Servo pada Pin PWM ESP32
  servoBase.attach(pinBase, 500, 2400);
  servoShoulder.attach(pinShoulder, 500, 2400);
  servoElbow.attach(pinElbow, 500, 2400);
  servoGripper.attach(pinGripper, 500, 2400);

  // Posisi Awal (Home Position)
  servoBase.write(curBase);
  servoShoulder.write(curShoulder);
  servoElbow.write(curElbow);
  servoGripper.write(curGripper);

  setup_wifi();
  client.setServer(mqtt_server, mqtt_port);
  client.setCallback(callback);
}

void loop() {
  if (!client.connected()) {
    reconnect();
  }
  client.loop();

  unsigned long now = millis();

  // 1. Pembacaan Sensor Pengaman Limit Switch (Aktif LOW)
  limitReached = (digitalRead(pinLimitSwitch) == LOW);
  if (limitReached != lastLimitState) {
    lastLimitState = limitReached;
    if (limitReached) {
      // Hentikan seluruh pergerakan servo secara seketika
      targetBase = curBase;
      targetShoulder = curShoulder;
      targetElbow = curElbow;
      targetGripper = curGripper;
      presetPhase = 0;
      Serial.println("[ALARM] LIMIT SWITCH TERPICU! Semua servo dihentikan.");
    } else {
      digitalWrite(pinLedStatus, HIGH);
      Serial.println("[INFO] Limit Switch dilepas. Sistem kembali normal.");
    }
    publishTelemetry();
  }

  // Kedipkan LED indikator jika status Limit Switch aktif
  if (limitReached && (now - lastBlinkTime >= 200)) {
    lastBlinkTime = now;
    ledBlinkState = !ledBlinkState;
    digitalWrite(pinLedStatus, ledBlinkState);
  }

  // 2. Pembacaan Push Button Lokal (Mengembalikan semua sendi ke 90 derajat secara serentak)
  if (digitalRead(pinPushButton) == LOW && (now - lastButtonTime > 300)) {
    lastButtonTime = now;
    if (!limitReached) {
      presetPhase = 0;
      targetBase = 90;
      targetShoulder = 90;
      targetElbow = 90;
      targetGripper = 90;
      Serial.println("[LOKAL] Tombol HOME ditekan -> Seluruh sendi menuju 90 derajat.");
    } else {
      Serial.println("[PERINGATAN] Tombol HOME diabaikan karena Limit Switch aktif!");
    }
  }

  // 3. Pengaturan Tahapan Urutan Preset (Sequential Movement)
  if (!limitReached && presetPhase > 0) {
    if (presetPhase == 1) {
      targetBase = seqBase;
      if (curBase == seqBase) presetPhase = 2;
    } else if (presetPhase == 2) {
      targetShoulder = seqShoulder;
      if (curShoulder == seqShoulder) presetPhase = 3;
    } else if (presetPhase == 3) {
      targetElbow = seqElbow;
      if (curElbow == seqElbow) presetPhase = 4;
    } else if (presetPhase == 4) {
      targetGripper = seqGripper;
      if (curGripper == seqGripper) {
        presetPhase = 0;
        Serial.println("[INFO] Urutan Preset selesai.");
      }
    }
  }

  // 4. Eksekusi Pergerakan Halus (Smooth Movement 1 derajat per interval)
  if (!limitReached && (now - lastServoStepTime >= servoStepInterval)) {
    lastServoStepTime = now;
    bool moved = false;

    if (curBase != targetBase) {
      curBase += (targetBase > curBase) ? 1 : -1;
      servoBase.write(curBase);
      moved = true;
    }
    if (curShoulder != targetShoulder) {
      curShoulder += (targetShoulder > curShoulder) ? 1 : -1;
      servoShoulder.write(curShoulder);
      moved = true;
    }
    if (curElbow != targetElbow) {
      curElbow += (targetElbow > curElbow) ? 1 : -1;
      servoElbow.write(curElbow);
      moved = true;
    }
    if (curGripper != targetGripper) {
      curGripper += (targetGripper > curGripper) ? 1 : -1;
      servoGripper.write(curGripper);
      moved = true;
    }

    // Kirim pembaruan sudut setiap kelipatan 3 derajat saat bergerak agar telemetri mulus
    if (moved && ((curBase + curShoulder + curElbow + curGripper) % 3 == 0 ||
        (curBase == targetBase && curShoulder == targetShoulder && curElbow == targetElbow && curGripper == targetGripper))) {
      publishTelemetry();
    }
  }

  // 5. Kirim Telemetri Rutin (Heartbeat setiap 1 detik)
  if (now - lastTelemetryTime >= telemetryInterval) {
    lastTelemetryTime = now;
    publishTelemetry();
  }
}
