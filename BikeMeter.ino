/*
 * BikeMeter - ESP8266 Bike Trainer with Web Interface
 * 
 * Features:
 * - Wi-Fi AP + Captive Portal
 * - Speed/Distance/Average/Max tracking
 * - Training timer with goal (minutes)
 * - Auto-start on movement, Auto-pause on idle
 * - Sound/vibration and LED blinking on goal achievement
 * - Web interface embedded in PROGMEM
 * 
 * Hardware:
 * - Sensor pin: D5 (GPIO14) - Reed switch (геркон)
 * - LED: LED_BUILTIN (D4/GPIO2)
 * - Magnet radius: 63.5 mm
 */

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>

// ===== Configuration =====
const char* WIFI_SSID = "BikeMeter";
const char* WIFI_PASSWORD = "12345678";

const int SENSOR_PIN = D5;  // GPIO14
const int LED_PIN = LED_BUILTIN;  // GPIO2

// Physics constants
const float MAGNET_RADIUS_MM = 63.5;
const float WHEEL_CIRCUMFERENCE = 2.0 * PI * MAGNET_RADIUS_MM / 1000.0;  // meters
const float K_SPEED_PER_RPM = 0.02394;  // km/h per RPM

// Timing constants
const unsigned long IDLE_TIMEOUT = 3000;  // Auto-pause after 3 seconds
const unsigned long DEBOUNCE_TIME = 50;   // 50ms debounce
const unsigned long UPDATE_INTERVAL = 100;  // Update stats every 100ms

// DNS Server for Captive Portal
DNSServer dnsServer;
const byte DNS_PORT = 53;

// Web Server
ESP8266WebServer server(80);

// ===== Global Variables =====
volatile unsigned long lastPulseTime = 0;
volatile unsigned long pulseInterval = 0;
volatile unsigned long revolutionCount = 0;
volatile bool newPulse = false;

// Stats
float currentSpeed = 0.0;     // km/h
float totalDistance = 0.0;    // km
float maxSpeed = 0.0;         // km/h
float avgSpeed = 0.0;         // km/h
unsigned long trainingStartTime = 0;
unsigned long trainingElapsedTime = 0;
unsigned long lastUpdateTime = 0;

// Timer state
bool isTraining = false;
bool isPaused = false;
int goalMinutes = 0;
bool goalReached = false;

// LED blink state
unsigned long lastBlinkTime = 0;
bool ledState = false;

// ===== ISR - Interrupt Service Routine =====
ICACHE_RAM_ATTR void handlePulse() {
  unsigned long currentTime = millis();
  
  // Debounce
  if (currentTime - lastPulseTime < DEBOUNCE_TIME) {
    return;
  }
  
  pulseInterval = currentTime - lastPulseTime;
  lastPulseTime = currentTime;
  revolutionCount++;
  newPulse = true;
}

// ===== HTML Web Interface =====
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
    }
    .container {
      max-width: 600px;
      margin: 0 auto;
      background: white;
      border-radius: 20px;
      padding: 30px;
      box-shadow: 0 20px 60px rgba(0,0,0,0.3);
    }
    h1 {
      text-align: center;
      color: #667eea;
      margin-bottom: 30px;
      font-size: 2.5em;
      text-shadow: 2px 2px 4px rgba(0,0,0,0.1);
    }
    .stats-grid {
      display: grid;
      grid-template-columns: repeat(2, 1fr);
      gap: 15px;
      margin-bottom: 30px;
    }
    .stat-card {
      background: linear-gradient(135deg, #f5f7fa 0%, #c3cfe2 100%);
      padding: 20px;
      border-radius: 15px;
      text-align: center;
      box-shadow: 0 4px 6px rgba(0,0,0,0.1);
    }
    .stat-label {
      font-size: 0.9em;
      color: #666;
      margin-bottom: 5px;
      text-transform: uppercase;
      letter-spacing: 1px;
    }
    .stat-value {
      font-size: 2em;
      font-weight: bold;
      color: #667eea;
    }
    .stat-unit {
      font-size: 0.7em;
      color: #999;
    }
    .timer-section {
      background: linear-gradient(135deg, #ffecd2 0%, #fcb69f 100%);
      padding: 20px;
      border-radius: 15px;
      margin-bottom: 20px;
      box-shadow: 0 4px 6px rgba(0,0,0,0.1);
    }
    .timer-display {
      font-size: 3em;
      font-weight: bold;
      text-align: center;
      color: #ff6b6b;
      margin: 10px 0;
      font-family: 'Courier New', monospace;
    }
    .goal-section {
      display: flex;
      align-items: center;
      justify-content: center;
      gap: 10px;
      margin-top: 15px;
    }
    .goal-section label {
      font-weight: 600;
    }
    .goal-section input {
      width: 80px;
      padding: 8px;
      border: 2px solid #ff6b6b;
      border-radius: 8px;
      font-size: 1.1em;
      text-align: center;
    }
    .controls {
      display: flex;
      gap: 10px;
      margin-bottom: 20px;
    }
    .btn {
      flex: 1;
      padding: 15px;
      border: none;
      border-radius: 10px;
      font-size: 1.1em;
      font-weight: 600;
      cursor: pointer;
      transition: all 0.3s;
      text-transform: uppercase;
      letter-spacing: 1px;
    }
    .btn:active {
      transform: scale(0.95);
    }
    .btn-start {
      background: linear-gradient(135deg, #56ab2f 0%, #a8e063 100%);
      color: white;
    }
    .btn-pause {
      background: linear-gradient(135deg, #f093fb 0%, #f5576c 100%);
      color: white;
    }
    .btn-reset {
      background: linear-gradient(135deg, #4b6cb7 0%, #182848 100%);
      color: white;
    }
    .status {
      text-align: center;
      padding: 10px;
      border-radius: 10px;
      font-weight: 600;
      margin-top: 20px;
    }
    .status.active {
      background: #d4edda;
      color: #155724;
    }
    .status.paused {
      background: #fff3cd;
      color: #856404;
    }
    .status.stopped {
      background: #f8d7da;
      color: #721c24;
    }
    .goal-alert {
      display: none;
      background: linear-gradient(135deg, #f093fb 0%, #f5576c 100%);
      color: white;
      padding: 20px;
      border-radius: 15px;
      text-align: center;
      font-size: 1.5em;
      font-weight: bold;
      margin-top: 20px;
      animation: pulse 1s infinite;
    }
    @keyframes pulse {
      0%, 100% { transform: scale(1); }
      50% { transform: scale(1.05); }
    }
  </style>
</head>
<body>
  <div class="container">
    <h1>🚴 BikeMeter</h1>
    
    <div class="stats-grid">
      <div class="stat-card">
        <div class="stat-label">Скорость</div>
        <div class="stat-value"><span id="speed">0.0</span> <span class="stat-unit">км/ч</span></div>
      </div>
      <div class="stat-card">
        <div class="stat-label">Дистанция</div>
        <div class="stat-value"><span id="distance">0.00</span> <span class="stat-unit">км</span></div>
      </div>
      <div class="stat-card">
        <div class="stat-label">Средняя</div>
        <div class="stat-value"><span id="avgSpeed">0.0</span> <span class="stat-unit">км/ч</span></div>
      </div>
      <div class="stat-card">
        <div class="stat-label">Максимум</div>
        <div class="stat-value"><span id="maxSpeed">0.0</span> <span class="stat-unit">км/ч</span></div>
      </div>
    </div>
    
    <div class="timer-section">
      <div class="stat-label" style="text-align: center;">Время тренировки</div>
      <div class="timer-display" id="timer">00:00</div>
      <div class="goal-section">
        <label>Цель:</label>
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
    <div class="goal-alert" id="goalAlert">🎉 Цель достигнута! 🎉</div>
  </div>

  <script>
    let goalReached = false;
    let audioContext = null;
    
    function updateStats() {
      fetch('/stats')
        .then(response => response.json())
        .then(data => {
          document.getElementById('speed').textContent = data.speed.toFixed(1);
          document.getElementById('distance').textContent = data.distance.toFixed(2);
          document.getElementById('avgSpeed').textContent = data.avgSpeed.toFixed(1);
          document.getElementById('maxSpeed').textContent = data.maxSpeed.toFixed(1);
          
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
          
          // Check for goal achievement
          if (data.goalReached && !goalReached) {
            goalReached = true;
            showGoalAlert();
            playSound();
            vibrate();
          } else if (!data.goalReached) {
            goalReached = false;
            document.getElementById('goalAlert').style.display = 'none';
          }
        })
        .catch(err => console.error('Error fetching stats:', err));
    }
    
    function showGoalAlert() {
      document.getElementById('goalAlert').style.display = 'block';
    }
    
    function playSound() {
      try {
        if (!audioContext) {
          audioContext = new (window.AudioContext || window.webkitAudioContext)();
        }
        const oscillator = audioContext.createOscillator();
        const gainNode = audioContext.createGain();
        
        oscillator.connect(gainNode);
        gainNode.connect(audioContext.destination);
        
        oscillator.frequency.value = 800;
        oscillator.type = 'sine';
        
        gainNode.gain.setValueAtTime(0.3, audioContext.currentTime);
        gainNode.gain.exponentialRampToValueAtTime(0.01, audioContext.currentTime + 0.5);
        
        oscillator.start(audioContext.currentTime);
        oscillator.stop(audioContext.currentTime + 0.5);
        
        // Play multiple beeps
        setTimeout(() => {
          const osc2 = audioContext.createOscillator();
          const gain2 = audioContext.createGain();
          osc2.connect(gain2);
          gain2.connect(audioContext.destination);
          osc2.frequency.value = 1000;
          gain2.gain.setValueAtTime(0.3, audioContext.currentTime);
          gain2.gain.exponentialRampToValueAtTime(0.01, audioContext.currentTime + 0.5);
          osc2.start();
          osc2.stop(audioContext.currentTime + 0.5);
        }, 200);
      } catch (e) {
        console.log('Audio not supported:', e);
      }
    }
    
    function vibrate() {
      if ('vibrate' in navigator) {
        navigator.vibrate([200, 100, 200, 100, 200]);
      }
    }
    
    function startTraining() {
      const goal = parseInt(document.getElementById('goalInput').value);
      fetch('/start?goal=' + goal)
        .then(() => updateStats())
        .catch(err => console.error('Error starting:', err));
    }
    
    function pauseTraining() {
      fetch('/pause')
        .then(() => updateStats())
        .catch(err => console.error('Error pausing:', err));
    }
    
    function resetTraining() {
      goalReached = false;
      fetch('/reset')
        .then(() => updateStats())
        .catch(err => console.error('Error resetting:', err));
    }
    
    // Update stats every 500ms
    setInterval(updateStats, 500);
    updateStats();
  </script>
</body>
</html>
)rawliteral";

// ===== Setup =====
void setup() {
  Serial.begin(115200);
  Serial.println("\n\n=== BikeMeter Starting ===");
  
  // Configure pins
  pinMode(SENSOR_PIN, INPUT_PULLUP);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);  // LED off (inverted logic)
  
  // Attach interrupt
  attachInterrupt(digitalPinToInterrupt(SENSOR_PIN), handlePulse, FALLING);
  
  // Configure WiFi AP
  WiFi.mode(WIFI_AP);
  WiFi.softAP(WIFI_SSID, WIFI_PASSWORD);
  
  IPAddress IP = WiFi.softAPIP();
  Serial.print("AP IP address: ");
  Serial.println(IP);
  
  // Start DNS Server for Captive Portal
  dnsServer.start(DNS_PORT, "*", IPAddress(192, 168, 4, 1));
  Serial.println("DNS Server started");
  
  // Configure web server routes
  server.on("/", HTTP_GET, handleRoot);
  server.on("/stats", HTTP_GET, handleStats);
  server.on("/start", HTTP_GET, handleStart);
  server.on("/pause", HTTP_GET, handlePause);
  server.on("/reset", HTTP_GET, handleReset);
  server.onNotFound(handleRoot);  // Captive portal redirect
  
  server.begin();
  Serial.println("HTTP server started");
  Serial.println("=== Ready ===");
  
  lastUpdateTime = millis();
}

// ===== Main Loop =====
void loop() {
  dnsServer.processNextRequest();
  server.handleClient();
  
  unsigned long currentTime = millis();
  
  // Update stats periodically
  if (currentTime - lastUpdateTime >= UPDATE_INTERVAL) {
    updateStats();
    lastUpdateTime = currentTime;
  }
  
  // LED blinking when goal is reached
  if (goalReached) {
    if (currentTime - lastBlinkTime >= 250) {
      ledState = !ledState;
      digitalWrite(LED_PIN, ledState ? LOW : HIGH);  // Inverted logic
      lastBlinkTime = currentTime;
    }
  } else {
    digitalWrite(LED_PIN, HIGH);  // LED off
  }
}

// ===== Stats Update =====
void updateStats() {
  unsigned long currentTime = millis();
  
  // Calculate current speed
  if (newPulse) {
    newPulse = false;
    if (pulseInterval > 0) {
      float rpm = 60000.0 / pulseInterval;  // RPM
      currentSpeed = rpm * K_SPEED_PER_RPM;  // km/h
      
      if (currentSpeed > maxSpeed) {
        maxSpeed = currentSpeed;
      }
      
      // Auto-start if not training
      if (!isTraining && currentSpeed > 0.5) {
        isTraining = true;
        isPaused = false;
        trainingStartTime = currentTime;
      }
    }
  }
  
  // Check for idle (auto-pause)
  if (currentTime - lastPulseTime > IDLE_TIMEOUT) {
    if (currentSpeed > 0.1) {
      currentSpeed = 0.0;
    }
    
    // Auto-pause if training and idle
    if (isTraining && !isPaused && currentTime - lastPulseTime > IDLE_TIMEOUT) {
      isPaused = true;
    }
  }
  
  // Update training time
  if (isTraining && !isPaused) {
    trainingElapsedTime = (currentTime - trainingStartTime) / 1000;
  }
  
  // Calculate distance
  totalDistance = revolutionCount * WHEEL_CIRCUMFERENCE / 1000.0;  // km
  
  // Calculate average speed
  if (trainingElapsedTime > 0) {
    avgSpeed = (totalDistance / trainingElapsedTime) * 3600.0;  // km/h
  }
  
  // Check goal achievement
  if (isTraining && goalMinutes > 0) {
    if (trainingElapsedTime >= goalMinutes * 60 && !goalReached) {
      goalReached = true;
    }
  }
}

// ===== Web Server Handlers =====
void handleRoot() {
  server.send(200, "text/html", INDEX_HTML);
}

void handleStats() {
  String json = "{";
  json += "\"speed\":" + String(currentSpeed, 1) + ",";
  json += "\"distance\":" + String(totalDistance, 3) + ",";
  json += "\"avgSpeed\":" + String(avgSpeed, 1) + ",";
  json += "\"maxSpeed\":" + String(maxSpeed, 1) + ",";
  json += "\"time\":" + String(trainingElapsedTime) + ",";
  json += "\"isTraining\":" + String(isTraining ? "true" : "false") + ",";
  json += "\"isPaused\":" + String(isPaused ? "true" : "false") + ",";
  json += "\"goalReached\":" + String(goalReached ? "true" : "false");
  json += "}";
  
  server.send(200, "application/json", json);
}

void handleStart() {
  if (server.hasArg("goal")) {
    goalMinutes = server.arg("goal").toInt();
  }
  
  if (!isTraining) {
    // Start new training
    isTraining = true;
    isPaused = false;
    trainingStartTime = millis();
    trainingElapsedTime = 0;
    goalReached = false;
  } else if (isPaused) {
    // Resume from pause
    isPaused = false;
    trainingStartTime = millis() - (trainingElapsedTime * 1000);
  }
  
  server.send(200, "text/plain", "OK");
}

void handlePause() {
  if (isTraining && !isPaused) {
    isPaused = true;
    trainingElapsedTime = (millis() - trainingStartTime) / 1000;
  }
  
  server.send(200, "text/plain", "OK");
}

void handleReset() {
  isTraining = false;
  isPaused = false;
  trainingElapsedTime = 0;
  trainingStartTime = 0;
  currentSpeed = 0.0;
  totalDistance = 0.0;
  maxSpeed = 0.0;
  avgSpeed = 0.0;
  revolutionCount = 0;
  goalReached = false;
  lastPulseTime = 0;
  pulseInterval = 0;
  
  server.send(200, "text/plain", "OK");
}
