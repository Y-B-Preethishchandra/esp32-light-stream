#include <Arduino.h>
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <NimBLEDevice.h>

#include "config.h"

namespace {

constexpr uint32_t SENSOR_SAMPLE_INTERVAL_MS = 25;
constexpr uint8_t SENSOR_DEBOUNCE_SAMPLES = 3;
constexpr uint32_t WIFI_RETRY_INTERVAL_MS = 30000;
constexpr uint32_t SSE_KEEPALIVE_INTERVAL_MS = 15000;
constexpr char BLE_SERVICE_UUID[] = "f4e3b2a1-6d5c-4b3a-9f8e-7d6c5b4a3210";
constexpr char BLE_CHARACTERISTIC_UUID[] = "a1b2c3d4-e5f6-4789-abcd-0123456789ab";

const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>ESP32 Light Sensor</title>
  <style>
    body { font: 16px system-ui, sans-serif; max-width: 38rem; margin: 3rem auto; padding: 0 1rem; color: #17202a; }
    main { border: 1px solid #d5dce3; border-radius: 12px; padding: 1.5rem; }
    #state { font-size: 2rem; font-weight: 700; margin: 1rem 0; }
    #state.on { color: #16803c; } #state.off { color: #586574; }
    .muted { color: #586574; } code { background: #f0f3f5; padding: .15rem .35rem; border-radius: 4px; }
  </style>
</head>
<body>
  <main>
    <h1>Light sensor</h1>
    <p>Live digital state from the ESP32</p>
    <div id="state" class="muted">Connecting…</div>
    <p>Sensor output: <code id="raw">—</code></p>
    <p class="muted">Last update: <span id="updated">—</span></p>
    <p class="muted">Stream: <span id="connection">connecting</span></p>
  </main>
  <script>
    const state = document.querySelector("#state");
    const raw = document.querySelector("#raw");
    const updated = document.querySelector("#updated");
    const connection = document.querySelector("#connection");
    let stream = null;
    let watchdog = null;
    let reconnectTimer = null;

    function show(data) {
      state.textContent = data.lightDetected ? "Light detected" : "No light detected";
      state.className = data.lightDetected ? "on" : "off";
      raw.textContent = data.rawLevel;
      updated.textContent = new Date().toLocaleTimeString();
    }

    function scheduleReconnect() {
      clearTimeout(watchdog);
      if (stream) {
        stream.close();
        stream = null;
      }
      if (!reconnectTimer) {
        reconnectTimer = setTimeout(() => {
          reconnectTimer = null;
          connect();
        }, 2000);
      }
    }

    function resetWatchdog() {
      clearTimeout(watchdog);
      watchdog = setTimeout(() => {
        connection.textContent = "reconnecting…";
        scheduleReconnect();
      }, 35000);
    }

    function connect() {
      if (stream) {
        stream.close();
      }
      resetWatchdog();
      stream = new EventSource("/events");
      stream.onopen = () => {
        connection.textContent = "connected";
        resetWatchdog();
      };
      stream.addEventListener("sensor", event => {
        resetWatchdog();
        try {
          show(JSON.parse(event.data));
        } catch (_) {}
      });
      stream.addEventListener("ping", resetWatchdog);
      stream.onerror = () => {
        if (stream.readyState === EventSource.CLOSED) {
          connection.textContent = "disconnected";
          scheduleReconnect();
        } else {
          connection.textContent = "reconnecting…";
        }
      };
    }

    connect();
  </script>
</body>
</html>
)rawliteral";

AsyncWebServer server(80);
AsyncEventSource events("/events");
NimBLECharacteristic* sensorCharacteristic = nullptr;

struct SensorState {
  bool rawLevel;
  bool lightDetected;
  uint32_t sampledAtMs;
};

portMUX_TYPE stateMux = portMUX_INITIALIZER_UNLOCKED;
bool rawLevel = false;
bool lightDetected = false;
uint32_t lastSampleAt = 0;
uint32_t lastLoopSampleAt = 0;
uint8_t debounceCount = 0;
uint32_t lastKeepaliveAt = 0;
uint32_t lastWiFiAttemptAt = 0;
bool wasWiFiConnected = false;

SensorState getState() {
  SensorState state;
  portENTER_CRITICAL(&stateMux);
  state.rawLevel = rawLevel;
  state.lightDetected = lightDetected;
  state.sampledAtMs = lastSampleAt;
  portEXIT_CRITICAL(&stateMux);
  return state;
}

String stateJson(const SensorState& state) {
  String json;
  json.reserve(80);
  json += "{\"lightDetected\":";
  json += state.lightDetected ? "true" : "false";
  json += ",\"rawLevel\":";
  json += state.rawLevel ? "1" : "0";
  json += ",\"sampledAtMs\":";
  json += state.sampledAtMs;
  json += "}";
  return json;
}

String bleStateJson(const SensorState& state) {
  String json;
  json.reserve(14);
  json += "{\"l\":";
  json += state.lightDetected ? "1" : "0";
  json += ",\"r\":";
  json += state.rawLevel ? "1" : "0";
  json += "}";
  return json;
}

void publishState(const SensorState& state, const String& webJson) {
  events.send(webJson.c_str(), "sensor", state.sampledAtMs);
  if (sensorCharacteristic != nullptr) {
    const String bleJson = bleStateJson(state);
    sensorCharacteristic->setValue(bleJson.c_str());
    sensorCharacteristic->notify();
  }
}

void initWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lastWiFiAttemptAt = millis();
}

void startBluetooth() {
  if (!NimBLEDevice::init("ESP32-Light-Sensor")) {
    Serial.println("BLE initialization failed.");
    return;
  }

  NimBLEServer* bleServer = NimBLEDevice::createServer();
  if (bleServer == nullptr) {
    Serial.println("BLE server creation failed.");
    return;
  }

  NimBLEService* service = bleServer->createService(BLE_SERVICE_UUID);
  if (service == nullptr) {
    Serial.println("BLE service creation failed.");
    return;
  }

  sensorCharacteristic = service->createCharacteristic(
      BLE_CHARACTERISTIC_UUID,
      NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY, 20);
  if (sensorCharacteristic == nullptr) {
    Serial.println("BLE characteristic creation failed.");
    return;
  }

  const String json = bleStateJson(getState());
  sensorCharacteristic->setValue(json.c_str());
  bleServer->advertiseOnDisconnect(true);
  if (!bleServer->start()) {
    Serial.println("BLE GATT server failed to start.");
    sensorCharacteristic = nullptr;
    return;
  }

  NimBLEAdvertising* advertising = NimBLEDevice::getAdvertising();
  if (advertising == nullptr) {
    Serial.println("BLE advertising initialization failed.");
    return;
  }
  advertising->addServiceUUID(BLE_SERVICE_UUID);
  advertising->enableScanResponse(true);
  advertising->setName("ESP32-Light-Sensor");
  if (!advertising->start()) {
    Serial.println("BLE advertising failed to start.");
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  pinMode(LIGHT_SENSOR_PIN, INPUT);

  const int initialLevel = digitalRead(LIGHT_SENSOR_PIN);
  const uint32_t now = millis();
  rawLevel = initialLevel == HIGH;
  lightDetected = initialLevel == LIGHT_DETECTED_LEVEL;
  lastSampleAt = now;
  lastLoopSampleAt = now;
  lastKeepaliveAt = now;

  initWiFi();
  startBluetooth();

  server.on("/", HTTP_GET, [](AsyncWebServerRequest* request) {
    request->send(200, "text/html",
                  reinterpret_cast<const uint8_t*>(INDEX_HTML),
                  sizeof(INDEX_HTML) - 1);
  });
  server.on("/api/state", HTTP_GET, [](AsyncWebServerRequest* request) {
    AsyncWebServerResponse* response =
        request->beginResponse(200, "application/json", stateJson(getState()));
    response->addHeader("Cache-Control", "no-store");
    request->send(response);
  });
  events.onConnect([](AsyncEventSourceClient* client) {
    const SensorState state = getState();
    const String json = stateJson(state);
    client->send(json.c_str(), "sensor", state.sampledAtMs);
  });
  server.addHandler(&events);
  server.begin();

  Serial.println("Light sensor server started.");
  Serial.println("Join the configured Wi-Fi network and open the ESP32's IP address.");
}

void loop() {
  const uint32_t now = millis();
  const bool wifiConnected = WiFi.status() == WL_CONNECTED;
  if (wifiConnected && !wasWiFiConnected) {
    Serial.print("Wi-Fi connected. Open http://");
    Serial.println(WiFi.localIP());
  } else if (!wifiConnected && wasWiFiConnected) {
    Serial.println("Wi-Fi disconnected.");
    lastWiFiAttemptAt = now;
  }
  wasWiFiConnected = wifiConnected;

  if (now - lastLoopSampleAt >= SENSOR_SAMPLE_INTERVAL_MS) {
    lastLoopSampleAt = now;
    const int level = digitalRead(LIGHT_SENSOR_PIN);
    const bool newLightDetected = level == LIGHT_DETECTED_LEVEL;
    bool changed = false;
    SensorState state;

    portENTER_CRITICAL(&stateMux);
    lastSampleAt = now;
    if (newLightDetected != lightDetected) {
      ++debounceCount;
      if (debounceCount >= SENSOR_DEBOUNCE_SAMPLES) {
        rawLevel = level == HIGH;
        lightDetected = newLightDetected;
        debounceCount = 0;
        changed = true;
      }
    } else {
      debounceCount = 0;
    }
    state.rawLevel = rawLevel;
    state.lightDetected = lightDetected;
    state.sampledAtMs = lastSampleAt;
    portEXIT_CRITICAL(&stateMux);

    if (changed) {
      const String webJson = stateJson(state);
      publishState(state, webJson);
      lastKeepaliveAt = now;
      Serial.println(webJson);
    }
  }

  if (now - lastKeepaliveAt >= SSE_KEEPALIVE_INTERVAL_MS) {
    lastKeepaliveAt = now;
    if (events.count() > 0) {
      events.send("", "ping");
    }
  }

  if (!wifiConnected &&
      now - lastWiFiAttemptAt >= WIFI_RETRY_INTERVAL_MS) {
    Serial.println("Wi-Fi disconnected; retrying.");
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    lastWiFiAttemptAt = now;
  }

  delay(10);
}
