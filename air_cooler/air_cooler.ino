#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>

// --- Pin Definitions ---
const int PIN_LED_MODE    = 8;   // Built-in LED on GPIO 8 (Active LOW)
const int PIN_LED_LOW_WTR = 3;   // External Low-Water Alert LED (Active HIGH)
const int PIN_BTN_MODE    = 4;   // Pump mode toggle / AP push button
const int PIN_BTN_SWING   = 10;  // Swing toggle push button
const int PIN_FLOAT_SW    = 5;   // Float switch (LOW = Water OK)
const int PIN_OVERFLOW    = 6;   // Conductivity probe (LOW = Overflow detected)
const int PIN_RELAY_PUMP  = 1;   // Pump relay (Open-Drain output)
const int PIN_RELAY_SWING = 0;  // Swing motor relay (Open-Drain output)

// --- Default Timer Settings (Stored in Seconds) ---
unsigned long runTimeSec        = 12; 
unsigned long restTimeSec       = 12; 
unsigned long overflowCoolSec   = 10; 
bool rememberLastMode           = false;

// --- Operational States ---
bool pumpingMode = false;
bool swingMode   = true; // Defaults to ON
bool pumpCycleRunning = false;
unsigned long timerStageStart = 0;
unsigned long overflowTriggerTime = 0;
bool inOverflowLockout = false;

// --- Mode Button Timing & State Machine ---
int lastBtnModeState = HIGH;
unsigned long btnPressStartTime = 0;
bool isBtnPressed = false;
bool longPressHandled = false;

// --- Swing Button Debouncing ---
int lastBtnSwingState = HIGH;
int stableBtnSwingState = HIGH;
unsigned long lastSwingDebounceTime = 0;
const unsigned long debounceDelay = 50;

// --- AP Mode, Captive Portal & Watchdog ---
bool apModeActive = false;
bool androidPortalValidated = false;
const byte DNS_PORT = 53;
DNSServer dnsServer;
WebServer server(80);
Preferences prefs;
unsigned long apStartTime = 0;
const unsigned long AP_TIMEOUT = 3UL * 60UL * 1000UL; // 3-minute auto-exit

// --- Telemetry & Blink Timers ---
unsigned long lastLogTime = 0;
const unsigned long logInterval = 1000;
unsigned long lastBlinkTime = 0;
bool blinkState = false;

// Low-water LED Blink Tracker
unsigned long lastWaterBlinkTime = 0;
bool waterLedBlinkState = false;

// High-impedance Open-Drain driver for 5V Active-LOW relay modules
void setRelay(int pin, bool turnOn) {
  if (turnOn) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, LOW);  // Sinks current to GND -> Relay turns ON
  } else {
    pinMode(pin, INPUT);     // Floats pin -> Breaks optocoupler leakage -> Relay turns OFF
  }
}

// Router-Style Web Interface
String getHtmlPage() {
  bool waterPresent = (digitalRead(PIN_FLOAT_SW) == LOW);
  bool rawOverflow = (digitalRead(PIN_OVERFLOW) == LOW);

  String html = "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width, initial-scale=1'>";
  html += "<title>Air Cooler Setup</title>";
  html += "<style>";
  html += "*{box-sizing:border-box;font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,Helvetica,sans-serif;}";
  html += "body{background:#f0f2f5;margin:0;padding:20px;display:flex;justify-content:center;}";
  html += ".card{background:#fff;padding:24px;border-radius:12px;box-shadow:0 4px 14px rgba(0,0,0,0.08);width:100%;max-width:380px;}";
  html += "h2{margin:0 0 6px 0;color:#1a1a1a;font-size:22px;}";
  html += "p.sub{color:#666;font-size:13px;margin:0 0 16px 0;}";
  html += ".notice{background:#fff3cd;color:#856404;padding:10px;border-radius:6px;font-size:12px;margin-bottom:14px;}";
  html += ".alert-card{background:#ffebee;border:1.5px solid #ef5350;color:#c62828;padding:12px;border-radius:8px;font-size:13px;font-weight:600;margin-bottom:14px;display:flex;align-items:center;}";
  html += ".diag-card{background:#f8f9fa;border:1px solid #e9ecef;border-radius:8px;padding:12px;margin-bottom:18px;}";
  html += ".diag-title{font-size:12px;text-transform:uppercase;color:#888;font-weight:700;margin-bottom:8px;letter-spacing:0.5px;}";
  html += ".diag-row{display:flex;justify-content:space-between;padding:4px 0;font-size:13px;}";
  html += ".badge{font-weight:700;padding:2px 8px;border-radius:4px;font-size:11px;}";
  html += ".badge-ok{background:#e8f5e9;color:#2e7d32;}";
  html += ".badge-err{background:#ffebee;color:#c62828;}";
  html += ".group{margin-bottom:14px;}";
  html += "label{display:block;font-size:13px;font-weight:600;color:#333;margin-bottom:5px;}";
  html += "input[type='number']{width:100%;padding:10px;border:1px solid #dcdfe6;border-radius:6px;font-size:15px;}";
  html += ".toggle-group{display:flex;align-items:center;justify-content:space-between;padding:12px 0;border-top:1px solid #eee;border-bottom:1px solid #eee;margin:18px 0;}";
  html += ".toggle-label{font-size:14px;font-weight:600;color:#333;}";
  html += "input[type='checkbox']{width:20px;height:20px;accent-color:#0066ff;}";
  html += ".btn-save{background:#0066ff;color:#fff;border:none;width:100%;padding:12px;border-radius:6px;font-size:15px;font-weight:600;cursor:pointer;}";
  html += ".btn-exit{display:block;text-align:center;color:#666;text-decoration:none;font-size:13px;margin-top:15px;}";
  html += "</style></head><body><div class='card'>";
  html += "<h2>Air Cooler Setup</h2><p class='sub'>Sensor status & operational configuration</p>";
  
  if (!waterPresent) {
    html += "<div class='alert-card'>WARNING: Water Level is LOW! Tank needs refilling.</div>";
  }

  html += "<div class='diag-card'>";
  html += "<div class='diag-title'>Diagnostics</div>";
  html += "<div class='diag-row'><span>Water Level:</span><span class='badge " + String(waterPresent ? "badge-ok'>NORMAL (OK)" : "badge-err'>EMPTY / LOW") + "</span></div>";
  html += "<div class='diag-row'><span>Overflow Probe:</span><span class='badge " + String(rawOverflow ? "badge-err'>TRIGGERED" : "badge-ok'>SAFE") + "</span></div>";
  html += "<div class='diag-row'><span>Swing Motor:</span><span class='badge " + String(swingMode ? "badge-ok'>ENABLED" : "badge-err'>DISABLED") + "</span></div>";
  html += "</div>";

  html += "<div class='notice'>Safety Mode Active: Pump is held OFF while in setup.</div>";
  html += "<form action='/save' method='POST'>";
  
  html += "<div class='group'><label>Pump Run Duration (Seconds)</label>";
  html += "<input type='number' name='run' value='" + String(runTimeSec) + "' min='1' required></div>";
  
  html += "<div class='group'><label>Pump Rest Duration (Seconds)</label>";
  html += "<input type='number' name='rest' value='" + String(restTimeSec) + "' min='1' required></div>";
  
  html += "<div class='group'><label>Overflow Cooldown (Seconds)</label>";
  html += "<input type='number' name='cool' value='" + String(overflowCoolSec) + "' min='1' required></div>";
  
  html += "<div class='toggle-group'><span class='toggle-label'>Remember Last States (Pump & Swing)</span>";
  html += "<input type='checkbox' name='remember' value='1' " + String(rememberLastMode ? "checked" : "") + "></div>";
  
  html += "<input type='submit' class='btn-save' value='Save & Apply'>";
  html += "</form>";
  html += "<a class='btn-exit' href='/exit'>Done / Exit Setup</a>";
  html += "</div></body></html>";
  return html;
}

void handleRoot() {
  apStartTime = millis();
  server.send(200, "text/html", getHtmlPage());
}

void handleSave() {
  if (server.hasArg("run"))  runTimeSec = server.arg("run").toInt();
  if (server.hasArg("rest")) restTimeSec = server.arg("rest").toInt();
  if (server.hasArg("cool")) overflowCoolSec = server.arg("cool").toInt();
  rememberLastMode = server.hasArg("remember");

  prefs.begin("cooler_cfg", false);
  prefs.putULong("runSec", runTimeSec);
  prefs.putULong("restSec", restTimeSec);
  prefs.putULong("coolSec", overflowCoolSec);
  prefs.putBool("remMode", rememberLastMode);
  prefs.end();

  String resp = "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width, initial-scale=1'>";
  resp += "<style>body{font-family:sans-serif;text-align:center;padding:30px;background:#f0f2f5;}";
  resp += ".card{background:#fff;padding:20px;border-radius:10px;max-width:320px;margin:auto;}";
  resp += "a{display:inline-block;margin-top:14px;color:#0066ff;text-decoration:none;font-weight:bold;}</style></head>";
  resp += "<body><div class='card'><h3>Settings Saved</h3><p>Flash updated successfully.</p>";
  resp += "<a href='/exit'>Exit & Resume Cooler</a></div></body></html>";
  server.send(200, "text/html", resp);
  Serial.println("[CONFIG] Saved to NVS flash.");
}

void stopAccessPoint() {
  dnsServer.stop();
  server.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  apModeActive = false;

  pumpCycleRunning = true;
  timerStageStart = millis();

  Serial.println("\n[AP] Closed. Cooler resumed.");
}

void handleExit() {
  String resp = "<!DOCTYPE html><html><body style='font-family:sans-serif;text-align:center;padding:30px;'>";
  resp += "<h3>Resuming...</h3><p>Setup closed. The cooler has resumed normal operation.</p></body></html>";
  server.send(200, "text/html", resp);
  delay(500);
  stopAccessPoint();
}

void handleCaptivePortal() {
  server.sendHeader("Location", "http://192.168.4.1/", true);
  server.send(302, "text/plain", "");
}

void handleGenerate204() {
  apStartTime = millis();
  if (!androidPortalValidated) {
    androidPortalValidated = true;
    server.sendHeader("Location", "http://192.168.4.1/", true);
    server.send(302, "text/plain", "");
  } else {
    server.send(204, "text/plain", "");
  }
}

void startAccessPoint() {
  apModeActive = true;
  apStartTime = millis();
  androidPortalValidated = false;

  // Cut pump immediately for safety
  setRelay(PIN_RELAY_PUMP, false);

  WiFi.disconnect(true);
  delay(100);
  WiFi.mode(WIFI_AP);

  IPAddress local_ip(192, 168, 4, 1);
  IPAddress gateway(192, 168, 4, 1);
  IPAddress subnet(255, 255, 255, 0);
  WiFi.softAPConfig(local_ip, gateway, subnet);

  WiFi.softAP("AirCooler-Setup", "12345678", 1);
  delay(300);

  dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
  dnsServer.start(DNS_PORT, "*", local_ip);

  server.on("/", HTTP_GET, handleRoot);
  server.on("/save", HTTP_POST, handleSave);
  server.on("/exit", HTTP_GET, handleExit);

  server.on("/generate_204", HTTP_GET, handleGenerate204);
  server.on("/hotspot-detect.html", HTTP_GET, handleCaptivePortal);
  server.on("/ncsi.txt", HTTP_GET, handleCaptivePortal);
  server.onNotFound(handleCaptivePortal);

  server.begin();
  
  Serial.println("\n--- AP Mode Active (PUMP FORCED OFF) ---");
  Serial.println("SSID: AirCooler-Setup | Password: password is 12345678");
  Serial.print("IP: ");
  Serial.println(WiFi.softAPIP());
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("--- Air Cooler Initialized ---");

  // Load configuration from NVS flash
  prefs.begin("cooler_cfg", false);
  runTimeSec        = prefs.getULong("runSec", 12);
  restTimeSec       = prefs.getULong("restSec", 12);
  overflowCoolSec   = prefs.getULong("coolSec", 10);
  rememberLastMode  = prefs.getBool("remMode", false);

  if (rememberLastMode) {
    pumpingMode = prefs.getBool("lastMode", false);
    swingMode   = prefs.getBool("lastSwing", true);
  }
  prefs.end();

  pinMode(PIN_LED_MODE, OUTPUT);
  digitalWrite(PIN_LED_MODE, HIGH); // Built-in LED OFF (Active LOW)

  pinMode(PIN_LED_LOW_WTR, OUTPUT);
  digitalWrite(PIN_LED_LOW_WTR, LOW);

  setRelay(PIN_RELAY_PUMP, false);
  setRelay(PIN_RELAY_SWING, swingMode);

  pinMode(PIN_BTN_MODE, INPUT_PULLUP);
  pinMode(PIN_BTN_SWING, INPUT_PULLUP);
  pinMode(PIN_FLOAT_SW, INPUT_PULLUP);
  pinMode(PIN_OVERFLOW, INPUT_PULLUP);

  if (pumpingMode) {
    pumpCycleRunning = true;
    timerStageStart = millis();
  }
}

void loop() {
  unsigned long currentMillis = millis();

  // 1. AP Mode Server & Watchdog Processing
  if (apModeActive) {
    dnsServer.processNextRequest();
    server.handleClient();

    if (millis() - apStartTime >= AP_TIMEOUT) {
      Serial.println("[TIMEOUT] Inactivity reached. Resuming cooler operation.");
      stopAccessPoint();
    }

    if (currentMillis - lastBlinkTime >= 100) {
      lastBlinkTime = currentMillis;
      blinkState = !blinkState;
      digitalWrite(PIN_LED_MODE, blinkState ? LOW : HIGH);
    }
  }

  // 2. Mode Button Handling (Short: Pump Toggle | Long 5s: Toggle AP Mode)
  int readingMode = digitalRead(PIN_BTN_MODE);

  if (readingMode == LOW && lastBtnModeState == HIGH) {
    btnPressStartTime = currentMillis;
    isBtnPressed = true;
    longPressHandled = false;
  } else if (readingMode == LOW && isBtnPressed) {
    if (!longPressHandled && (currentMillis - btnPressStartTime >= 5000)) {
      longPressHandled = true;
      if (!apModeActive) {
        startAccessPoint();
      } else {
        stopAccessPoint();
      }
    }
  } else if (readingMode == HIGH && lastBtnModeState == LOW) {
    if (isBtnPressed) {
      unsigned long pressDuration = currentMillis - btnPressStartTime;
      if (pressDuration >= 50 && pressDuration < 5000 && !longPressHandled && !apModeActive) {
        pumpingMode = !pumpingMode;
        if (pumpingMode) {
          pumpCycleRunning = true;
          timerStageStart = currentMillis;
        }

        if (rememberLastMode) {
          prefs.begin("cooler_cfg", false);
          prefs.putBool("lastMode", pumpingMode);
          prefs.end();
        }

        Serial.print("[EVENT] Pump Mode Toggled: ");
        Serial.println(pumpingMode ? "ENABLED" : "DISABLED");
      }
      isBtnPressed = false;
    }
  }
  lastBtnModeState = readingMode;

  // 3. Swing Button Handling (Debounced Toggle)
  int readingSwing = digitalRead(PIN_BTN_SWING);
  if (readingSwing != lastBtnSwingState) {
    lastSwingDebounceTime = currentMillis;
  }

  if ((currentMillis - lastSwingDebounceTime) > debounceDelay) {
    if (readingSwing != stableBtnSwingState) {
      stableBtnSwingState = readingSwing;
      if (stableBtnSwingState == LOW) { // Button Pressed
        swingMode = !swingMode;
        setRelay(PIN_RELAY_SWING, swingMode);

        if (rememberLastMode) {
          prefs.begin("cooler_cfg", false);
          prefs.putBool("lastSwing", swingMode);
          prefs.end();
        }

        Serial.print("[EVENT] Swing Motor Toggled: ");
        Serial.println(swingMode ? "ON" : "OFF");
      }
    }
  }
  lastBtnSwingState = readingSwing;

  // 4. Sensor Readings
  bool waterPresent = (digitalRead(PIN_FLOAT_SW) == LOW);
  bool rawOverflow = (digitalRead(PIN_OVERFLOW) == LOW);

  // 5. Low-Water LED Alert Blinker (GPIO 3)
  if (!waterPresent) {
    if (currentMillis - lastWaterBlinkTime >= 500) {
      lastWaterBlinkTime = currentMillis;
      waterLedBlinkState = !waterLedBlinkState;
      digitalWrite(PIN_LED_LOW_WTR, waterLedBlinkState ? HIGH : LOW);
    }
  } else {
    digitalWrite(PIN_LED_LOW_WTR, LOW);
  }

  // 6. Overflow Detection & Cooldown Lockout
  if (rawOverflow) {
    if (!inOverflowLockout) {
      Serial.println("[ALERT] Overflow detected! Pump stopped.");
    }
    inOverflowLockout = true;
    overflowTriggerTime = currentMillis;
  } else if (inOverflowLockout) {
    if (currentMillis - overflowTriggerTime >= (overflowCoolSec * 1000UL)) {
      inOverflowLockout = false;
      Serial.println("[INFO] Overflow cleared and cooldown expired.");
    }
  }

  bool waterSafe = waterPresent && !inOverflowLockout;

  // 7. Mode LED Indicator (Built-in)
  if (!apModeActive) {
    digitalWrite(PIN_LED_MODE, pumpingMode ? LOW : HIGH);
  }

  // 8. Pump Duty Cycle Engine
  bool pumpShouldBeOn = false;

  if (!apModeActive && pumpingMode && waterSafe) {
    if (pumpCycleRunning) {
      if (currentMillis - timerStageStart >= (runTimeSec * 1000UL)) {
        pumpCycleRunning = false;
        timerStageStart = currentMillis;
        Serial.println("[TIMER] Run period finished -> Resting.");
      } else {
        pumpShouldBeOn = true;
      }
    } else {
      if (currentMillis - timerStageStart >= (restTimeSec * 1000UL)) {
        pumpCycleRunning = true;
        timerStageStart = currentMillis;
        Serial.println("[TIMER] Rest period finished -> Starting Pump.");
        pumpShouldBeOn = true;
      }
    }
  } else {
    pumpCycleRunning = false;
    timerStageStart = currentMillis;
  }

  // 9. Drive Relays
  setRelay(PIN_RELAY_PUMP, pumpShouldBeOn);
  setRelay(PIN_RELAY_SWING, swingMode);

  // 10. Serial Telemetry
  if (currentMillis - lastLogTime >= logInterval) {
    lastLogTime = currentMillis;
    Serial.print("[STATUS] Pump Mode: ");
    Serial.print(pumpingMode ? "ON" : "OFF");
    Serial.print(" | Swing: ");
    Serial.print(swingMode ? "ON" : "OFF");
    Serial.print(" | Water: ");
    Serial.print(waterPresent ? "OK" : "EMPTY (BLINKING)");
    Serial.print(" | Overflow: ");
    if (inOverflowLockout) {
      unsigned long elapsed = (currentMillis - overflowTriggerTime) / 1000;
      Serial.print("LOCKOUT (");
      Serial.print(elapsed);
      Serial.print("s)");
    } else {
      Serial.print("SAFE");
    }
    Serial.print(" | Pump Relay: ");
    if (apModeActive) {
      Serial.println("LOCKED OFF (AP ACTIVE)");
    } else {
      Serial.println(pumpShouldBeOn ? "RUNNING" : "OFF");
    }
  }
}