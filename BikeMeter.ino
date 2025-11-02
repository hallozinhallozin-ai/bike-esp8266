/*
  ESP8266 BikeMeter — Wi-Fi AP + Captive + RU Web UI + Pulse (BPM)
  Функции:
    - Скорость/Дистанция/Ср/Макс
    - Таймер (цель мин), Старт/Пауза/Сброс
    - Автозапуск при движении, Автопауза при простое
    - Пульс (BPM) через оптопару от двухпроводного импульсного датчика
    - По финишу: мигает страница/звук/вибра, мигает LED на плате
    - Сетевые фиксы: no-sleep Wi-Fi, no-cache, captive probes, абсолютный IP в JS
*/

#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>

// ===== Конфигурация сети =====
const char* WIFI_SSID = "BikeMeter";
const char* WIFI_PASSWORD = "12345678";

const IPAddress AP_IP(192, 168, 4, 1);
const IPAddress AP_GATEWAY(192, 168, 4, 1);
const IPAddress AP_SUBNET(255, 255, 255, 0);

// ===== Пины =====
const uint8_t PIN_SENSOR = D5;  // GPIO14 - скорость
const uint8_t PIN_PULSE = D7;   // GPIO13 - пульс
const uint8_t LED_PIN = LED_BUILTIN;  // D4 / GPIO2

// ===== Физика =====
const float MAGNET_RADIUS_MM = 63.5f;
const float WHEEL_CIRCUMFERENCE = 2.0f * PI * MAGNET_RADIUS_MM / 1000.0f;  // метры
const float K_SPEED_PER_RPM = 0.02394f;  // км/ч на RPM

// ===== Временные константы =====
const unsigned long SPEED_DEBOUNCE_MS = 50;
const unsigned long PULSE_DEBOUNCE_MS = 40;
const unsigned long UPDATE_INTERVAL_MS = 100;
const unsigned long IDLE_TIMEOUT_MS = 3000;   // авто-пауза через 3 сек
const unsigned long PULSE_TIMEOUT_MS = 3000;  // тайм-аут сигнала пульса

// ===== Пульс =====
const size_t RR_BUFFER_SIZE = 5;
const int PULSE_MIN_BPM = 30;
const int PULSE_MAX_BPM = 200;

// ===== Сеть =====
DNSServer dnsServer;
const byte DNS_PORT = 53;
ESP8266WebServer server(80);

// ===== Глобальные переменные скорости =====
volatile unsigned long lastSpeedPulseTime = 0;
volatile unsigned long speedPulseInterval = 0;
volatile bool speedPulseReady = false;
volatile unsigned long revolutionCount = 0;

// ===== Глобальные переменные пульса =====
volatile unsigned long lastPulseBeatTime = 0;
volatile unsigned long pulseBeatInterval = 0;
volatile bool pulseBeatReady = false;

// ===== Статистика =====
float currentSpeed = 0.0f;     // км/ч
float totalDistance = 0.0f;    // км
float maxSpeed = 0.0f;         // км/ч
float avgSpeed = 0.0f;         // км/ч
float currentBpm = 0.0f;       // уд/мин

unsigned long trainingStartTime = 0;
unsigned long trainingElapsedTime = 0;
unsigned long lastUpdateTime = 0;

bool isTraining = false;
bool isPaused = false;
int goalMinutes = 0;
bool goalReached = false;

unsigned long lastBlinkTime = 0;
bool ledState = false;

unsigned long rrIntervals[RR_BUFFER_SIZE] = {0};
size_t rrCount = 0;
size_t rrIndex = 0;
unsigned long lastPulseValidTime = 0;
bool pulseActive = false;

// ===== Прототипы =====
void handleRoot();
void handleStats();
void handleStart();
void handlePause();
void handleReset();
void handleCaptive();
void updateStats();
void sendNoCacheHeaders();

// ===== ISR - импульсы скорости =====
ICACHE_RAM_ATTR void handleSpeedPulse() {
  unsigned long now = millis();

  if (lastSpeedPulseTime != 0 && (now - lastSpeedPulseTime) < SPEED_DEBOUNCE_MS) {
    return;
  }

  if (lastSpeedPulseTime != 0) {
    speedPulseInterval = now - lastSpeedPulseTime;
    speedPulseReady = true;
  }

  lastSpeedPulseTime = now;
  revolutionCount++;
}

// ===== ISR - импульсы пульса =====
ICACHE_RAM_ATTR void handlePulseBeat() {
  unsigned long now = millis();

  if (lastPulseBeatTime != 0 && (now - lastPulseBeatTime) < PULSE_DEBOUNCE_MS) {
    return;
  }

  if (lastPulseBeatTime != 0) {
    pulseBeatInterval = now - lastPulseBeatTime;
    pulseBeatReady = true;
  }

  lastPulseBeatTime = now;
}

// ===== HTML UI =====
const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="ru">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title>BikeMeter</title>
  <style>
    * {
      margin: 0;
      padding: 0;
      box-sizing: border-box;
    }
    body {
      font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif;
      background: linear-gradient(135deg, #667eea 0%, #764ba2 100%);
      min-height: 100vh;
      padding: 20px;
      color: #333;
      transition: background 0.5s ease;
    }
    body.goal-active {
      background: linear-gradient(135deg, #ff9a9e 0%, #fad0c4 100%);
    }
    .container {
      max-width: 680px;
      margin: 0 auto;
      background: rgba(255,255,255,0.95);
      border-radius: 24px;
      padding: 32px 28px;
      box-shadow: 0 24px 70px rgba(0,0,0,0.25);
      transition: transform 0.4s ease;
    }
    body.goal-active .container {
      animation: goalFlash 1.2s infinite;
    }
    h1 {
      text-align: center;
      color: #4b6cb7;
      margin-bottom: 28px;
      font-size: 2.6em;
      text-shadow: 2px 2px 4px rgba(0,0,0,0.1);
    }
    .stats-grid {
      display: grid;
      grid-template-columns: repeat(auto-fit, minmax(150px, 1fr));
      gap: 16px;
      margin-bottom: 28px;
    }
    .stat-card {
      background: linear-gradient(135deg, #f5f7fa 0%, #c3cfe2 100%);
      padding: 22px;
      border-radius: 18px;
      text-align: center;
      box-shadow: 0 8px 22px rgba(0,0,0,0.12);
      transition: transform 0.3s ease;
    }
    .stat-card:hover {
      transform: translateY(-4px);
    }
    .pulse-card {
      background: linear-gradient(135deg, #ffecd2 0%, #fcb69f 100%);
    }
    .stat-label {
      font-size: 0.95em;
      color: #666;
      margin-bottom: 6px;
      text-transform: uppercase;
      letter-spacing: 1px;
    }
    .stat-value {
      font-size: 2.2em;
      font-weight: 700;
      color: #4b6cb7;
    }
    .pulse-card .stat-value {
      color: #ff6b6b;
    }
    .stat-unit {
      font-size: 0.7em;
      color: #666;
      margin-left: 4px;
    }
    .pulse-status {
      margin-top: 8px;
      font-size: 0.9em;
      font-weight: 600;
      color: #b23;
      text-transform: uppercase;
      letter-spacing: 1px;
    }
    .pulse-status.active {
      color: #256029;
    }
    .timer-section {
      background: linear-gradient(135deg, #d4fc79 0%, #96e6a1 100%);
      padding: 24px;
      border-radius: 18px;
      margin-bottom: 24px;
      box-shadow: 0 10px 24px rgba(0,0,0,0.12);
    }
    .timer-display {
      font-size: 3em;
      font-weight: bold;
      text-align: center;
      color: #2d3436;
      margin: 12px 0;
      font-family: 'Courier New', monospace;
    }
    .goal-section {
      display: flex;
      align-items: center;
      justify-content: center;
      gap: 12px;
      flex-wrap: wrap;
    }
    .goal-section label {
      font-weight: 600;
    }
    .goal-section input {
      width: 90px;
      padding: 10px;
      border: 2px solid #2d3436;
      border-radius: 10px;
      font-size: 1.1em;
      text-align: center;
      font-weight: 600;
    }
    .controls {
      display: grid;
      grid-template-columns: repeat(3, minmax(0, 1fr));
      gap: 14px;
      margin-bottom: 22px;
    }
    .btn {
      padding: 16px;
      border: none;
      border-radius: 14px;
      font-size: 1.05em;
      font-weight: 700;
      cursor: pointer;
      transition: all 0.3s ease;
      text-transform: uppercase;
      letter-spacing: 1px;
      color: white;
    }
    .btn:active {
      transform: scale(0.97);
    }
    .btn-start {
      background: linear-gradient(135deg, #56ab2f 0%, #a8e063 100%);
    }
    .btn-pause {
      background: linear-gradient(135deg, #f093fb 0%, #f5576c 100%);
    }
    .btn-reset {
      background: linear-gradient(135deg, #4b6cb7 0%, #182848 100%);
    }
    .status {
      text-align: center;
      padding: 12px;
      border-radius: 12px;
      font-weight: 600;
      margin-top: 12px;
      background: rgba(255,255,255,0.7);
      box-shadow: inset 0 0 0 2px rgba(0,0,0,0.05);
    }
    .status.active {
      background: rgba(212, 237, 218, 0.9);
      color: #155724;
    }
    .status.paused {
      background: rgba(255, 243, 205, 0.9);
      color: #856404;
    }
    .status.stopped {
      background: rgba(248, 215, 218, 0.9);
      color: #721c24;
    }
    .goal-alert {
      display: none;
      margin-top: 22px;
      padding: 20px;
      border-radius: 18px;
      text-align: center;
      font-size: 1.2em;
      font-weight: 700;
      background: linear-gradient(135deg, #f093fb 0%, #f5576c 100%);
      color: white;
      box-shadow: 0 12px 26px rgba(245, 124, 0, 0.3);
    }
    .goal-alert.active {
      display: block;
      animation: bounce 1.2s infinite;
    }
    @keyframes bounce {
      0%, 100% { transform: translateY(0); }
      50% { transform: translateY(-6px); }
    }
    @keyframes goalFlash {
      0%, 100% { transform: scale(1); }
      50% { transform: scale(1.01); }
    }
    @media (max-width: 580px) {
      .container {
        padding: 24px 18px;
      }
      .controls {
        grid-template-columns: 1fr;
      }
    }
  </style>
</head>
<body>
  <div class="container">
    <h1>BikeMeter</h1>
    <div class="stats-grid">
      <div class="stat-card">
        <div class="stat-label">Скорость</div>
        <div class="stat-value"><span id="speed">0.0</span><span class="stat-unit">км/ч</span></div>
      </div>
      <div class="stat-card">
        <div class="stat-label">Дистанция</div>
        <div class="stat-value"><span id="distance">0.000</span><span class="stat-unit">км</span></div>
      </div>
      <div class="stat-card">
        <div class="stat-label">Средняя</div>
        <div class="stat-value"><span id="avgSpeed">0.0</span><span class="stat-unit">км/ч</span></div>
      </div>
      <div class="stat-card">
        <div class="stat-label">Максимум</div>
        <div class="stat-value"><span id="maxSpeed">0.0</span><span class="stat-unit">км/ч</span></div>
      </div>
      <div class="stat-card pulse-card">
        <div class="stat-label">Пульс</div>
        <div class="stat-value"><span id="bpm">--</span><span class="stat-unit">уд/мин</span></div>
        <div class="pulse-status" id="pulseStatus">нет сигнала</div>
      </div>
    </div>
    <div class="timer-section">
      <div class="stat-label" style="text-align:center;">Время тренировки</div>
      <div class="timer-display" id="timer">00:00</div>
      <div class="goal-section">
        <label for="goalInput">Цель:</label>
        <input type="number" id="goalInput" value="30" min="1" max="999">
        <span>минут</span>
      </div>
    </div>
    <div class="controls">
      <button class="btn btn-start" onclick="startTraining()">Старт</button>
      <button class="btn btn-pause" onclick="pauseTraining()">Пауза</button>
      <button class="btn btn-reset" onclick="resetTraining()">Сброс</button>
    </div>
    <div class="status stopped" id="status">Готов к тренировке</div>
    <div class="goal-alert" id="goalAlert">🎉 Цель достигнута! Отличная работа! 🎉</div>
  </div>
  <script>
    const BASE_URL = 'http://192.168.4.1';
    let goalState = false;
    let audioContext = null;

    function request(path) {
      const url = `${BASE_URL}${path}${path.includes('?') ? '&' : '?'}t=${Date.now()}`;
      return fetch(url, { cache: 'no-store' });
    }

    function updateStats() {
      request('/stats')
        .then(response => response.json())
        .then(data => {
          document.getElementById('speed').textContent = data.speed.toFixed(1);
          document.getElementById('distance').textContent = data.distance.toFixed(3);
          document.getElementById('avgSpeed').textContent = data.avgSpeed.toFixed(1);
          document.getElementById('maxSpeed').textContent = data.maxSpeed.toFixed(1);

          const bpmEl = document.getElementById('bpm');
          const pulseStatus = document.getElementById('pulseStatus');
          if (data.pulseActive) {
            bpmEl.textContent = data.bpm.toFixed(0);
            pulseStatus.textContent = 'сигнал есть';
            pulseStatus.classList.add('active');
          } else {
            bpmEl.textContent = '--';
            pulseStatus.textContent = 'нет сигнала';
            pulseStatus.classList.remove('active');
          }

          const minutes = Math.floor(data.time / 60);
          const seconds = data.time % 60;
          document.getElementById('timer').textContent =
            String(minutes).padStart(2, '0') + ':' + String(seconds).padStart(2, '0');

          const statusEl = document.getElementById('status');
          statusEl.className = 'status';
          if (data.isTraining) {
            if (data.isPaused) {
              statusEl.classList.add('paused');
              statusEl.textContent = '⏸ Пауза';
            } else {
              statusEl.classList.add('active');
              statusEl.textContent = '🚴 Тренировка идёт';
            }
          } else {
            statusEl.classList.add('stopped');
            statusEl.textContent = 'Готов к тренировке';
          }

          document.body.classList.toggle('goal-active', data.goalReached);

          const alert = document.getElementById('goalAlert');
          if (data.goalReached) {
            alert.classList.add('active');
            if (!goalState) {
              goalState = true;
              playSound();
              vibrate();
            }
          } else {
            alert.classList.remove('active');
            goalState = false;
          }
        })
        .catch(err => console.error('Ошибка получения статистики:', err));
    }

    function playSound() {
      try {
        if (!audioContext) {
          audioContext = new (window.AudioContext || window.webkitAudioContext)();
        }
        const duration = 0.4;
        const beep = (freq, start) => {
          const osc = audioContext.createOscillator();
          const gain = audioContext.createGain();
          osc.type = 'triangle';
          osc.frequency.value = freq;
          osc.connect(gain);
          gain.connect(audioContext.destination);
          const t = audioContext.currentTime + start;
          gain.gain.setValueAtTime(0.001, t);
          gain.gain.exponentialRampToValueAtTime(0.35, t + 0.05);
          gain.gain.exponentialRampToValueAtTime(0.001, t + duration);
          osc.start(t);
          osc.stop(t + duration);
        };
        beep(880, 0);
        beep(1180, 0.3);
        beep(980, 0.6);
      } catch (e) {
        console.log('AudioContext error:', e);
      }
    }

    function vibrate() {
      if ('vibrate' in navigator) {
        navigator.vibrate([250, 120, 250, 120, 300]);
      }
    }

    function startTraining() {
      const goalInput = document.getElementById('goalInput');
      let goal = parseInt(goalInput.value, 10);
      if (isNaN(goal) || goal < 1) {
        goal = 1;
        goalInput.value = goal;
      }
      request(`/start?goal=${goal}`)
        .then(() => {
          goalState = false;
          updateStats();
        })
        .catch(err => console.error('Ошибка старта:', err));
    }

    function pauseTraining() {
      request('/pause')
        .then(() => updateStats())
        .catch(err => console.error('Ошибка паузы:', err));
    }

    function resetTraining() {
      goalState = false;
      request('/reset')
        .then(() => updateStats())
        .catch(err => console.error('Ошибка сброса:', err));
    }

    setInterval(updateStats, 600);
    updateStats();
  </script>
</body>
</html>
)rawliteral;

// ===== Служебные функции =====
void sendNoCacheHeaders() {
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
  server.sendHeader("Pragma", "no-cache");
  server.sendHeader("Expires", "-1");
}

bool isCaptivePortalRequest() {
  String host = server.hostHeader();
  if (!host.length()) {
    return false;
  }
  return host != AP_IP.toString();
}

void handleRoot() {
  sendNoCacheHeaders();
  server.send(200, "text/html; charset=utf-8", INDEX_HTML);
}

void handleCaptive() {
  if (isCaptivePortalRequest()) {
    sendNoCacheHeaders();
    String redirect = String("http://") + AP_IP.toString();
    server.sendHeader("Location", redirect, true);
    server.send(302, "text/plain", "");
    return;
  }
  handleRoot();
}

void handleStats() {
  sendNoCacheHeaders();
  String json = "{";
  json += "\"speed\":" + String(currentSpeed, 1) + ",";
  json += "\"distance\":" + String(totalDistance, 3) + ",";
  json += "\"avgSpeed\":" + String(avgSpeed, 1) + ",";
  json += "\"maxSpeed\":" + String(maxSpeed, 1) + ",";
  json += "\"bpm\":" + String(currentBpm, 0) + ",";
  json += "\"pulseActive\":" + String(pulseActive ? "true" : "false") + ",";
  json += "\"time\":" + String(trainingElapsedTime) + ",";
  json += "\"isTraining\":" + String(isTraining ? "true" : "false") + ",";
  json += "\"isPaused\":" + String(isPaused ? "true" : "false") + ",";
  json += "\"goalReached\":" + String(goalReached ? "true" : "false");
  json += "}";
  server.send(200, "application/json", json);
}

void handleStart() {
  if (server.hasArg("goal")) {
    goalMinutes = max(0, server.arg("goal").toInt());
  }

  unsigned long now = millis();
  goalReached = false;

  if (!isTraining) {
    isTraining = true;
    isPaused = false;
    trainingElapsedTime = 0;
    trainingStartTime = now;
  } else if (isPaused) {
    isPaused = false;
    trainingStartTime = now - (trainingElapsedTime * 1000UL);
  }

  sendNoCacheHeaders();
  server.send(200, "text/plain", "OK");
}

void handlePause() {
  if (isTraining && !isPaused) {
    isPaused = true;
    trainingElapsedTime = (millis() - trainingStartTime) / 1000UL;
  }
  sendNoCacheHeaders();
  server.send(200, "text/plain", "OK");
}

void handleReset() {
  isTraining = false;
  isPaused = false;
  goalReached = false;
  trainingElapsedTime = 0;
  trainingStartTime = 0;

  currentSpeed = 0.0f;
  totalDistance = 0.0f;
  maxSpeed = 0.0f;
  avgSpeed = 0.0f;

  currentBpm = 0.0f;
  pulseActive = false;
  rrCount = 0;
  rrIndex = 0;
  lastPulseValidTime = 0;

  revolutionCount = 0;
  lastSpeedPulseTime = 0;
  speedPulseInterval = 0;
  speedPulseReady = false;

  lastPulseBeatTime = 0;
  pulseBeatInterval = 0;
  pulseBeatReady = false;

  sendNoCacheHeaders();
  server.send(200, "text/plain", "OK");
}

// ===== Обновление статистики =====
void updateStats() {
  unsigned long now = millis();

  if (speedPulseReady) {
    unsigned long interval = 0;
    noInterrupts();
    if (speedPulseReady) {
      interval = speedPulseInterval;
      speedPulseReady = false;
    }
    interrupts();

    if (interval > 0) {
      float rpm = 60000.0f / interval;
      currentSpeed = rpm * K_SPEED_PER_RPM;
      if (currentSpeed > maxSpeed) {
        maxSpeed = currentSpeed;
      }
    }

    if (!isTraining) {
      isTraining = true;
      isPaused = false;
      trainingElapsedTime = 0;
      trainingStartTime = now;
      goalReached = false;
    } else if (isPaused) {
      isPaused = false;
      trainingStartTime = now - (trainingElapsedTime * 1000UL);
    }
  }

  if (lastSpeedPulseTime != 0 && (now - lastSpeedPulseTime) > IDLE_TIMEOUT_MS) {
    if (currentSpeed > 0.1f) {
      currentSpeed = 0.0f;
    }
    if (isTraining && !isPaused) {
      isPaused = true;
      trainingElapsedTime = (now - trainingStartTime) / 1000UL;
    }
  }

  if (isTraining && !isPaused) {
    trainingElapsedTime = (now - trainingStartTime) / 1000UL;
  }

  totalDistance = (revolutionCount * WHEEL_CIRCUMFERENCE) / 1000.0f;

  if (trainingElapsedTime > 0) {
    avgSpeed = (totalDistance * 3600.0f) / trainingElapsedTime;
  } else {
    avgSpeed = 0.0f;
  }

  if (pulseBeatReady) {
    unsigned long interval = 0;
    noInterrupts();
    if (pulseBeatReady) {
      interval = pulseBeatInterval;
      pulseBeatReady = false;
    }
    interrupts();

    if (interval > 0) {
      float bpm = 60000.0f / interval;
      if (bpm >= PULSE_MIN_BPM && bpm <= PULSE_MAX_BPM) {
        rrIntervals[rrIndex] = interval;
        rrIndex = (rrIndex + 1) % RR_BUFFER_SIZE;
        if (rrCount < RR_BUFFER_SIZE) {
          rrCount++;
        }
        unsigned long sum = 0;
        for (size_t i = 0; i < rrCount; i++) {
          sum += rrIntervals[i];
        }
        if (rrCount > 0) {
          float avgInterval = sum / static_cast<float>(rrCount);
          if (avgInterval > 0) {
            currentBpm = 60000.0f / avgInterval;
            pulseActive = true;
            lastPulseValidTime = now;
          }
        }
      }
    }
  }

  if (pulseActive && (now - lastPulseValidTime) > PULSE_TIMEOUT_MS) {
    pulseActive = false;
    currentBpm = 0.0f;
    rrCount = 0;
    rrIndex = 0;
  }

  if (isTraining && goalMinutes > 0 && !goalReached) {
    if (trainingElapsedTime >= static_cast<unsigned long>(goalMinutes) * 60UL) {
      goalReached = true;
    }
  }
}

// ===== Настройка =====
void setup() {
  Serial.begin(115200);
  delay(50);
  Serial.println();
  Serial.println(F("=== BikeMeter ESP8266 стартует ==="));

  pinMode(PIN_SENSOR, INPUT_PULLUP);
  pinMode(PIN_PULSE, INPUT_PULLUP);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);  // инверсная логика (LED off)

  attachInterrupt(digitalPinToInterrupt(PIN_SENSOR), handleSpeedPulse, FALLING);
  attachInterrupt(digitalPinToInterrupt(PIN_PULSE), handlePulseBeat, FALLING);

  WiFi.mode(WIFI_AP);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.softAPConfig(AP_IP, AP_GATEWAY, AP_SUBNET);
  WiFi.softAP(WIFI_SSID, WIFI_PASSWORD);

  Serial.print(F("AP IP address: "));
  Serial.println(WiFi.softAPIP());

  dnsServer.start(DNS_PORT, "*", AP_IP);
  Serial.println(F("DNS сервер запущен"));

  server.on("/", HTTP_GET, handleRoot);
  server.on("/index.html", HTTP_GET, handleRoot);
  server.on("/stats", HTTP_GET, handleStats);
  server.on("/start", HTTP_GET, handleStart);
  server.on("/pause", HTTP_GET, handlePause);
  server.on("/reset", HTTP_GET, handleReset);

  server.on("/generate_204", HTTP_GET, handleCaptive);
  server.on("/gen_204", HTTP_GET, handleCaptive);
  server.on("/fwlink", HTTP_GET, handleCaptive);
  server.on("/hotspot-detect.html", HTTP_GET, handleCaptive);
  server.on("/connecttest.txt", HTTP_GET, handleCaptive);
  server.on("/wpad.dat", HTTP_GET, handleCaptive);
  server.onNotFound(handleCaptive);

  server.begin();
  Serial.println(F("HTTP сервер запущен"));

  lastUpdateTime = millis();
}

// ===== Главный цикл =====
void loop() {
  dnsServer.processNextRequest();
  server.handleClient();

  unsigned long now = millis();
  if (now - lastUpdateTime >= UPDATE_INTERVAL_MS) {
    updateStats();
    lastUpdateTime = now;
  }

  if (goalReached) {
    if (now - lastBlinkTime > 250) {
      ledState = !ledState;
      digitalWrite(LED_PIN, ledState ? LOW : HIGH);
      lastBlinkTime = now;
    }
  } else {
    digitalWrite(LED_PIN, HIGH);
    ledState = false;
  }
}
