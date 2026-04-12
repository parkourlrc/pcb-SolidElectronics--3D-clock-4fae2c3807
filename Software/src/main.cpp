/*
 *  NeoPixel (SK6812) clock driver
 *  Gets time from NTP and drives an array of addressable LEDs arranged into
 *  a 7-segment display.
 *  Uses Adafruit NeoPixel library with proper RGBW support for SK6812.
 *  WiFiManager is include for initial network setup, and as a method to store configuration settings in a local JSON file.
 *  Additional configuration via an integrated web server
 *
 *  OTA does not work from Arduino IDE.  Need to compile then run espota.py manually.
 *  python %localappdata%\arduino15\packages\esp8266\hardware\esp8266\3.1.2\tools\espota.py -i <IP> -p 8266 -a admin -f %localappdata%\arduino\sketches\8EE9282865CDFAE64D7C44327B4C9E9A\3D_clock.ino.bin -d
 */

#include <Arduino.h>    // Needed for PlatformIO
#include <LittleFS.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <WiFiManager.h>
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <Adafruit_NeoPixel.h>

// Forward declarations
void setupWebServer();
void setupOTA();
void setupNTP();
void setupWiFiManager();
void wifimanager_read_config();
void wifimanager_save_config();
void timeSyncCallback(bool from_sntp);
uint32_t getRandomColor(int palette);
uint32_t hexToWRGB(String hexColor);
void setDigit(int digitPosition, int number, uint32_t color);
void setColon(bool on, uint32_t color);

// Colors in WRGB format
// Adjusted to have a normalized luminance (Luminance = 0.299*R + 0.587*G + 0.114*B)
#define COLOR_RED     0x00FF0000  // Baseline
#define COLOR_GREEN   0x0000B300
#define COLOR_BLUE    0x500000FF
#define COLOR_YELLOW  0x00CCCC00
#define COLOR_MAGENTA 0x30FF00FF
#define COLOR_CYAN    0x0000CCCC
#define COLOR_ORANGE  0x00FF6000
#define COLOR_PURPLE  0x509000FF
#define COLOR_PINK    0x00FF0060
#define COLOR_LTGREEN 0x0000FF60
#define COLOR_WHITE   0x80000000

// Number of color palettes available (defined in getRandomColor)
#define NUM_PALETTES 2

// "proleptic format" timezone spec for small systems without a TZ database
#define TIMEZONE "EST5EDT,M3.2.0,M11.1.0"

// Clock hardware definition
#define DIGITS 4
#define PIXELS_PER_SEGMENT 2
#define COLON_PIXELS 2
#define NUM_LEDS COLON_PIXELS + (7 * PIXELS_PER_SEGMENT * DIGITS)
#define DATA_PIN D2 // GPIO4
#define LDR_PIN A0
#define wifi_wait 10  // Time to wait in seconds for WiFi config portal

// Light sensor config - defaults
#define LDR_UPDATE_INTERVAL 200
#define LDR_SAMPLES 10
#define MIN_BRIGHTNESS 2
#define MAX_BRIGHTNESS 128
#define LDR_MIN 0
#define LDR_MAX 800

// Global variables
Adafruit_NeoPixel pixels(NUM_LEDS, DATA_PIN, NEO_GRBW + NEO_KHZ800);
WiFiManager wifiManager;
ESP8266WebServer webserver(80);

char deviceName[40];
static bool ntp_sync_complete;
static uint32_t digitColors[1+DIGITS];
bool color_needs_update = true;

// WiFi Manager Config Settings
bool shouldSaveConfig = false;
char ntp_server1[64];
char ntp_server2[64];
char ntp_server3[64];
bool mode_24h = false;
bool mode_random_colors = true;
bool mode_blink = true;
bool mode_12h_zeros = false;
uint32_t default_color = COLOR_PURPLE;  // Default static color
int color_change_interval = 6; // seconds
int ldr_min_value = LDR_MIN;
int ldr_max_value = LDR_MAX;
int bright_min = MIN_BRIGHTNESS;
int bright_max = MAX_BRIGHTNESS;
uint16_t current_ldr_reading = 0;
int selected_palette = 0;


// ---------------------------------------- Ambient Light Functions ----------------------------------------

// Read LDR and calculate appropriate brightness
uint8_t getAutoBrightness() {
  uint32_t total = 0;
  
  // Take multiple samples and average them to reduce noise
  for (int i = 0; i < LDR_SAMPLES; i++) {
    total += analogRead(LDR_PIN);
    delay(2);  // Small delay between samples
  }
  
  uint16_t avgValue = total / LDR_SAMPLES;
  
  // Store raw value into global for web display
  current_ldr_reading = avgValue;
  
  // ESP8266 ADC is 10-bit (0-1023)
  // Map the ADC value to brightness range
  // Lower light = lower ADC value = lower brightness
  // Higher light = higher ADC value = higher brightness
  avgValue = constrain(avgValue, ldr_min_value, ldr_max_value);
  uint8_t brightness = map(avgValue, ldr_min_value, ldr_max_value, bright_min, bright_max);
  
  // Optional: Add some smoothing to prevent flickering
  static uint8_t lastBrightness = brightness;
  brightness = (lastBrightness * 3 + brightness) / 4;  // Simple low-pass filter
  lastBrightness = brightness;
  
  return brightness;
}

// ---------------------------------------- Network Functions ----------------------------------------

// Set deviceName from chip ID
void setup_devicename() {
  Serial.println();

  // Set device name to include six byte MAC address
  sprintf(deviceName, "3DClock-%06X", ESP.getChipId());

  Serial.print("Device Name: ");
  Serial.println(deviceName);
}


// ---------------------------------------- Web Server Functions ----------------------------------------
// Add to setup(), after setupOTA():
void setupWebServer() {
  webserver.on("/", HTTP_GET, []() {
    // Calculate current color to initialize color wheel
    uint32_t w = (default_color >> 24) & 0xFF;
    uint32_t r = min(((default_color >> 16) & 0xFF) + w, (uint32_t)255);
    uint32_t g = min(((default_color >> 8) & 0xFF) + w, (uint32_t)255);
    uint32_t b = min((default_color & 0xFF) + w, (uint32_t)255);
    char rgbHex[7];
    sprintf(rgbHex, "%02X%02X%02X", r, g, b);

    String html = "<!DOCTYPE html><html><head>";
    html += "<meta name='viewport' content='width=device-width, initial-scale=1'>";
      html += "<script src='https://cdn.jsdelivr.net/npm/@jaames/iro@5'></script>";
    html += "<title>" + String(deviceName) + "</title>";
    html += "<style>body{font-family:Arial;margin:20px;}";
    html += "label{display:block;margin:10px 0;}";
    html += "input[type=checkbox]{width:20px;height:20px;}";
    html += "input[type=number]{width:80px;padding:5px;}";
    html += "button{padding:10px 20px;margin-top:20px;}";
      html += "#picker-container{margin:20px 0;}";
    html += ".ldr-section{border:1px solid #ccc;padding:15px;margin:20px 0;background:#f9f9f9;}";
    html += ".ldr-reading{font-size:20px;font-weight:bold;color:#0066cc;margin:10px 0;}";
    html += "</style></head><body>";

    html += "<h1>Clock Settings</h1>";
    html += "<form action='/save' method='POST'>";   
    // Checkboxes
    html += "<label><input type='checkbox' name='mode_24h' " + String(mode_24h ? "checked" : "") + "> 24-hour mode</label>";
    html += "<label><input type='checkbox' name='mode_12h_zeros' " + String(mode_12h_zeros ? "checked" : "") + "> Show leading zeros in 12-hour mode</label>";
    html += "<label><input type='checkbox' name='mode_blink' " + String(mode_blink ? "checked" : "") + "> Blinking colons</label>";
    html += "<label><input type='checkbox' name='mode_random_colors' " + String(mode_random_colors ? "checked" : "") + "> Random colors</label>";
    // Slider
    html += "<input type='range' name='color_change_interval' id='interval-slider' value='" + String(color_change_interval) + "' min='1' max='60' style='width:300px;'><br>";
    html += "<label>Color change interval: <span id='interval-value'>" + String(color_change_interval) + "</span> seconds</label>";
    // NTP server text inputs
    html += "<br>";
    html += "<br>NTP Server 1: <input type='text' name='ntp1' value='" + String(ntp_server1) + "'><br>";
    html += "NTP Server 2: <input type='text' name='ntp2' value='" + String(ntp_server2) + "'><br>";
    html += "NTP Server 3: <input type='text' name='ntp3' value='" + String(ntp_server3) + "'><br>";
    // Color palette options
    html += "<br><label>Color palette for random colors mode</label>";
    for (int i = 0; i < NUM_PALETTES; i++) {
      html += "<div class='palette-option'>";
      html += "<input type='radio' name='color_palette' value='" + String(i) + "' ";
      if (i == selected_palette) html += "checked";
      html += "> " + String(i + 1);  // Display as 1, 2, 3, etc.
      html += "</div>";
    }
    // Color picker
      html += "<div id='picker-container'></div>";
      html += "<input type='hidden' name='default_color' id='colorValue' value='" + String(rgbHex) + "'>";
    // LDR Calibration Section
    html += "<div class='ldr-section'>";
    html += "<h3>Light Sensor Calibration</h3>";
    html += "<div class='ldr-reading'>Current LDR Reading: <span id='ldr-current'>--</span></div>";
    html += "<p><i>These should represent the values observed in the darkest and brightest ambient light levels.</i></p>";
    html += "<label>Minimum LDR Value (darkest): <input type='number' name='ldr_min' value='" + String(ldr_min_value) + "' min='0' max='1023'></label>";
    html += "<label>Maximum LDR Value (brightest): <input type='number' name='ldr_max' value='" + String(ldr_max_value) + "' min='0' max='1023'></label>";
    html += "<label>Minimum LED brightness: <input type='number' name='bright_min' value='" + String(bright_min) + "' min='0' max='255'></label>";
    html += "<label>Maximum LED brightness: <input type='number' name='bright_max' value='" + String(bright_max) + "' min='0' max='255'></label>";
    html += "</div>";

    // Save/restart buttons
    html += "<button type='submit'>Save Settings</button>";
    html += "</form>";
    html += "<br><br><a href='/restart'>Restart Device</a>";

      // Initialize iro.js color picker
      html += "<script>";

      // Convert WRGB (uint32_t) to RGB hex for display
      // Format: 0xWWRRGGBB - we need to extract RR, GG, BB, and add white back into RGB for the picker.
      html += "var currentColor = 0x" + String(default_color, HEX) + ";";
      html += "var w = (currentColor >> 24) & 0xFF;";
      html += "var r = ((currentColor >> 16) & 0xFF) + w;";
      html += "var g = ((currentColor >> 8) & 0xFF) + w;";
      html += "var b = (currentColor & 0xFF) + w;";
      // Clamp values to 255
      html += "r = Math.min(r, 255);";
      html += "g = Math.min(g, 255);";
      html += "b = Math.min(b, 255);";

      html += "var rgbHex = '#' + ";
      html += "  r.toString(16).padStart(2,'0') + ";
      html += "  g.toString(16).padStart(2,'0') + ";
      html += "  b.toString(16).padStart(2,'0');";
      html += "console.log('Loading saved color:', rgbHex);";  // Debug output

      html += "var colorPicker = new iro.ColorPicker('#picker-container', {";
      html += "  width: 200,";
      html += "  color: rgbHex,";
      html += "  layout: [";
      html += "    { component: iro.ui.Wheel, options: {} },";
      html += "    { component: iro.ui.Slider, options: { sliderType: 'value' } }";
      html += "  ]";
      html += "});";

      // Update hidden input on color change
      html += "colorPicker.on('color:change', function(color) {";
      html += "  var hexValue = color.hexString.substring(1);";
      html += "  document.getElementById('colorValue').value = hexValue;";
      // Also call /updatecolor to change device color in real-time (if random color is disabled)
      html += "  fetch('/updatecolor', {";
      html += "    method: 'POST',";
      html += "    headers: {'Content-Type': 'application/x-www-form-urlencoded'},";
      html += "    body: 'color=' + hexValue";
      html += "  });";
      html += "});";
      html += "</script>";

    // Update slider value display
    html += "<script>";
    html += "document.getElementById('interval-slider').addEventListener('input', function() {";
    html += "  document.getElementById('interval-value').textContent = this.value;";
    html += "});";
    html += "</script>";

    // Auto-update LDR reading
    html += "<script>";
    html += "function updateLDR() {";
    html += "  fetch('/ldr_reading')";
    html += "    .then(response => response.text())";
    html += "    .then(data => {";
    html += "      document.getElementById('ldr-current').textContent = data;";
    html += "    });";
    html += "}";
    html += "updateLDR();";  // Initial update
    html += "setInterval(updateLDR, 1000);";  // Update every second
    html += "</script>";

    html += "</body></html>";
    
    webserver.send(200, "text/html", html);
  });

  // New endpoint to get current LDR reading
  webserver.on("/ldr_reading", HTTP_GET, []() {
    webserver.send(200, "text/plain", String(current_ldr_reading));
  });

  webserver.on("/save", HTTP_POST, []() {
    // Read checkbox states (unchecked boxes don't send values)
    mode_24h = webserver.hasArg("mode_24h");
    mode_random_colors = webserver.hasArg("mode_random_colors");
    mode_blink = webserver.hasArg("mode_blink");
    mode_12h_zeros = webserver.hasArg("mode_12h_zeros");
    
    // Read number inputs
    if (webserver.hasArg("color_change_interval")) {
      color_change_interval = webserver.arg("color_change_interval").toInt();
      if (color_change_interval < 1) color_change_interval = 1;
      if (color_change_interval > 300) color_change_interval = 300;
    }
    if (webserver.hasArg("ldr_min")) {
      ldr_min_value = webserver.arg("ldr_min").toInt();
      if (ldr_min_value < 0) ldr_min_value = 0;
      if (ldr_min_value > 1023) ldr_min_value = 1023;
    }
    if (webserver.hasArg("ldr_max")) {
      ldr_max_value = webserver.arg("ldr_max").toInt();
      if (ldr_max_value < 0) ldr_max_value = 0;
      if (ldr_max_value > 1023) ldr_max_value = 1023;
    }
    if (webserver.hasArg("bright_min")) {
      bright_min = webserver.arg("bright_min").toInt();
      if (bright_min < 0) bright_min = 0;
      if (bright_min > 255) bright_min = 255;
    }
    if (webserver.hasArg("bright_max")) {
      bright_max = webserver.arg("bright_max").toInt();
      if (bright_max < 0) bright_max = 0;
      if (bright_max > 255) bright_max = 255;
    }
    if (webserver.hasArg("color_palette")) {
      selected_palette = webserver.arg("color_palette").toInt();
      if (selected_palette < 0) selected_palette = 0;
      if (selected_palette >= NUM_PALETTES) selected_palette = NUM_PALETTES - 1;
    }

    // Read text inputs
    if (webserver.hasArg("ntp1")) strcpy(ntp_server1, webserver.arg("ntp1").c_str());
    if (webserver.hasArg("ntp2")) strcpy(ntp_server2, webserver.arg("ntp2").c_str());
    if (webserver.hasArg("ntp3")) strcpy(ntp_server3, webserver.arg("ntp3").c_str());
    
    // Read color value
    if (webserver.hasArg("default_color")) {
      String colorHex = webserver.arg("default_color");
      default_color = hexToWRGB(colorHex);
      Serial.print("New default color: 0x");
      Serial.println(default_color, HEX);
    }

    // Save to filesystem
    shouldSaveConfig = true;
    wifimanager_save_config();
    
    // If NTP servers changed, reinitialize NTP
    setupNTP();
    
    char colorStr[11];
    sprintf(colorStr, "0x%08X", default_color);

    String html = "<!DOCTYPE html><html><body>";
    html += "<h2>Settings saved!</h2>";
    html += "Default WRGB color: " + String(colorStr) + "<br>";
    html += "<a href='/'>Back to settings</a>";
    html += "</body></html>";
    webserver.send(200, "text/html", html);

    color_needs_update = true;
  });

  webserver.on("/updatecolor", HTTP_POST, []() {
    if (webserver.hasArg("color")) {
      String colorHex = webserver.arg("color");
      default_color = hexToWRGB(colorHex);
      color_needs_update = true;
      Serial.print("New default color: 0x");
      Serial.println(default_color, HEX);
    }
    webserver.send(200, "text/html", "OK");
  });

  webserver.on("/restart", HTTP_GET, []() {
    webserver.send(200, "text/html", "Restarting...");
    delay(1000);
    ESP.restart();
  });

  webserver.begin();
  Serial.println("Web server started");
  Serial.print("Configuration page: http://");
  Serial.println(WiFi.localIP());
}


// ---------------------------------------- WiFiManager Config Functions ----------------------------------------

// Callback notifying us of the need to save config
void saveConfigCallback() {
  Serial.println("Should save config");
  shouldSaveConfig = true;
}

// Read configuration from filesystem JSON
void wifimanager_read_config() {
  Serial.println("mounting FS...");

  if (LittleFS.begin()) {
    Serial.println("mounted file system");
    if (LittleFS.exists("/config.json")) {
      //file exists, reading and loading
      Serial.println("reading config file");
      File configFile = LittleFS.open("/config.json", "r");
      if (configFile) {
        Serial.println("opened config file");
        JsonDocument doc;

        DeserializationError error = deserializeJson(doc, configFile);
        
        if (error) {
          Serial.print("failed to load json config: ");
          Serial.println(error.c_str());
        } else {
          Serial.println("parsed json");
          serializeJson(doc, Serial);
          Serial.println();
          
          // Extract values to local variables if they exist in JSON
          if (!doc["ntp_server1"].isNull()) {
            strcpy(ntp_server1, doc["ntp_server1"]);
          }
          if (!doc["ntp_server2"].isNull()) {
            strcpy(ntp_server2, doc["ntp_server2"]);
          }
          if (!doc["ntp_server3"].isNull()) {
            strcpy(ntp_server3, doc["ntp_server3"]);
          }
          if (!doc["mode_24h"].isNull()) {
            mode_24h = doc["mode_24h"];
          }
          if (!doc["mode_random_colors"].isNull()) {
            mode_random_colors = doc["mode_random_colors"];
          }
          if (!doc["mode_blink"].isNull()) {
            mode_blink = doc["mode_blink"];
          }
          if (!doc["mode_12h_zeros"].isNull()) {
            mode_12h_zeros = doc["mode_12h_zeros"];
          }
          if (!doc["default_color"].isNull()) {
            default_color = doc["default_color"];
          }
          if (!doc["color_change_interval"].isNull()) {
            color_change_interval = doc["color_change_interval"];
          }
          if (!doc["ldr_min_value"].isNull()) {
            ldr_min_value = doc["ldr_min_value"];
          }
          if (!doc["ldr_max_value"].isNull()) {
            ldr_max_value = doc["ldr_max_value"];
          }
          if (!doc["bright_min"].isNull()) {
            bright_min = doc["bright_min"];
          }
          if (!doc["bright_max"].isNull()) {
            bright_max = doc["bright_max"];
          }
          if (!doc["color_palette"].isNull()) {
            selected_palette = doc["color_palette"];
          }
        }
        configFile.close();
      }
    }
  } else {
    Serial.println("failed to mount FS");
  }
}

// Save the custom parameters to filesystem JSON
void wifimanager_save_config() {
  if (shouldSaveConfig) {
    Serial.println("saving config");
    JsonDocument docnew;
    docnew["ntp_server1"] = ntp_server1;
    docnew["ntp_server2"] = ntp_server2;
    docnew["ntp_server3"] = ntp_server3;
    docnew["mode_24h"] = mode_24h;
    docnew["mode_random_colors"] = mode_random_colors;
    docnew["mode_blink"] = mode_blink;
    docnew["mode_12h_zeros"] = mode_12h_zeros;
    docnew["default_color"] = default_color;
    docnew["color_change_interval"] = color_change_interval;
    docnew["ldr_min_value"] = ldr_min_value;
    docnew["ldr_max_value"] = ldr_max_value;
    docnew["bright_min"] = bright_min;
    docnew["bright_max"] = bright_max;
    docnew["color_palette"] = selected_palette;

    File configFile = LittleFS.open("/config.json", "w");
    if (!configFile) {
      Serial.println("failed to open config file for writing");
    } else {
      // Serialize to Serial and file
      serializeJson(docnew, Serial);
      Serial.println();
      serializeJson(docnew, configFile);
      configFile.close();
    }
  } else {
    Serial.println("wifimanager_save_config: Nothing to save.");
  }
}

// Wipe settings and restart
void factoryReset() {
  Serial.println("Factory reset initiated...");
  WiFiManager wifiManager;
  wifiManager.resetSettings();
  LittleFS.format();
  delay(1000);
  ESP.restart();
}

// Setup WiFiManager and connect to WiFi or run setup AP
void setupWiFiManager() {
  //clean FS, for testing
  //SPIFFS.format();
  //factoryReset();

  // Init default NTP servers
  strcpy(ntp_server1, "0.pool.ntp.org");
  strcpy(ntp_server2, "1.pool.ntp.org");
  strcpy(ntp_server3, "2.pool.ntp.org");

  // Load saved config (if it exists)
  wifimanager_read_config();

  // Init WifiManager
  WiFiManager wifiManager;
  wifiManager.setSaveConfigCallback(saveConfigCallback);

  // Set timeouts
  wifiManager.setConnectTimeout(wifi_wait);   // Try saved WiFi for this long
  wifiManager.setConfigPortalTimeout(300);    // Fallback AP runs for five minutes

  // Connect or start AP
  WiFi.hostname(deviceName);

  // If autoConnect fails (no wifi and no config portal action), we need to reboot.
  if (!wifiManager.autoConnect(deviceName)) {
    Serial.println("WiFi config portal timed out — rebooting.");
    delay(1000);
    ESP.restart();
  } else {
    Serial.println("WiFi Connected.");
  }

  // Save config
  wifimanager_save_config();
}

// ---------------------------------------- OTA Functions ----------------------------------------
void setupOTA() {
  ArduinoOTA.setPort(8266);
  ArduinoOTA.setHostname(deviceName);
  ArduinoOTA.setPassword("admin");

  ArduinoOTA.onStart([]() {
    String type;
    if (ArduinoOTA.getCommand() == U_FLASH) {
      type = "sketch";
    } else { // U_FS
      type = "filesystem";
    }
    // NOTE: if updating filesystem this would be the place to unmount using SPIFFS.end()
    Serial.println("Start updating " + type);
    
    // Clear display and show update indicator
    pixels.clear();
    pixels.fill(pixels.Color(0, 255, 0, 0), 0, NUM_LEDS); // Green for update
    pixels.show();
  });
  
  ArduinoOTA.onEnd([]() {
    Serial.println("\nOTA Update Complete!");
    pixels.clear();
    pixels.show();
  });

  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    static unsigned long lastUpdate = 0;
    unsigned long now = millis();
    
    // Update LED display every 100ms to avoid timing issues
    if (now - lastUpdate > 100) {
      lastUpdate = now;
      
      /*
      // Light up each LED sequentially
      int numLit = (progress * (NUM_LEDS)) / total;
      pixels.clear();
      for (int i = 0; i < numLit; i++) {
        pixels.fill(COLOR_GREEN, 0, numLit);
      }*/

      // Show percentage
      int percent = (progress * 100) / total;
      pixels.clear();
      if (percent < 99) {
        setDigit(DIGITS-2, (percent / 10), COLOR_GREEN);
        setDigit(DIGITS-1, (percent % 10), COLOR_GREEN);
      } else {
        setColon(true, COLOR_GREEN);
      }

      pixels.show();
      
    }
  });

  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("Error[%u]: ", error);
    if (error == OTA_AUTH_ERROR) {
      Serial.println("Auth Failed");
    } else if (error == OTA_BEGIN_ERROR) {
      Serial.println("Begin Failed");
      // Print actual update error
      Serial.printf("Update error: %s\n", Update.getErrorString().c_str());
    } else if (error == OTA_CONNECT_ERROR) {
      Serial.println("Connect Failed");
      Serial.printf("Update error: %s\n", Update.getErrorString().c_str());
    } else if (error == OTA_RECEIVE_ERROR) {
      Serial.println("Receive Failed");
      Serial.printf("Update error: %s\n", Update.getErrorString().c_str());
    } else if (error == OTA_END_ERROR) {
      Serial.println("End Failed");
      Serial.printf("Update error: %s\n", Update.getErrorString().c_str());
    }
    
    // Show error on display
    for (int i = 0; i < 5; i++) {
      pixels.fill(pixels.Color(255, 0, 0, 0), 0, NUM_LEDS);
      pixels.show();
      delay(200);
      pixels.clear();
      pixels.show();
      delay(200);
    }
  });
  
  ArduinoOTA.begin();
  Serial.println("OTA Ready");
  Serial.print("IP address: ");
  Serial.println(WiFi.localIP());
}

// ---------------------------------------- Time Functions ----------------------------------------

// Setup NTP service - Set onboard clock from NTP, and re-check once per hour
void setupNTP() {
  Serial.print("NTP init: ");
  Serial.print(ntp_server1);
  Serial.print(", ");
  Serial.print(ntp_server2);
  Serial.print(", ");
  Serial.println(ntp_server3);

  settimeofday_cb(timeSyncCallback);
  configTime(TIMEZONE, ntp_server1, ntp_server2, ntp_server3);
  while ( !time(nullptr)) {
    Serial.print(".");
    delay(100);
  }
}

// Callback for when time sync occurs
void timeSyncCallback(bool from_sntp) {
  Serial.println("NTP sync callback");
  // Set flag that we have sync established
  ntp_sync_complete = true;
}


// ---------------------------------------- Display Functions ----------------------------------------

// Function to get segment pattern for a digit (0-9)
// Returns a byte where each bit represents a segment (1 = on, 0 = off)
// Bit positions: [unused][G][F][E][D][C][B][A]
uint8_t getSegmentPattern(int digit) {
  const uint8_t patterns[10] = {
    0b00111111,  // 0: A,B,C,D,E,F
    0b00000110,  // 1: B,C
    0b01011011,  // 2: A,B,D,E,G
    0b01001111,  // 3: A,B,C,D,G
    0b01100110,  // 4: B,C,F,G
    0b01101101,  // 5: A,C,D,F,G
    0b01111101,  // 6: A,C,D,E,F,G
    0b00000111,  // 7: A,B,C
    0b01111111,  // 8: A,B,C,D,E,F,G
    0b01101111   // 9: A,B,C,D,F,G
  };
  
  if (digit < 0 || digit > 9) {
    return 0b00000000;  // All off for invalid input
  }
  
  return patterns[digit];
}

// Set a digit to a particular number
void setDigit(int digitPosition, int number, uint32_t color) {
  // Validate inputs
  if (digitPosition < 0 || digitPosition >= DIGITS) {
    return;
  }
  if (number < 0 || number > 9) {
    return;
  }

  // Calculate starting position of this digit
  int startPixel = COLON_PIXELS + (digitPosition * PIXELS_PER_SEGMENT * 7);

  // Lookup segment pattern for this number
  uint8_t pattern = getSegmentPattern(number);

  // Set each segment in this digit
  for (int seg=0; seg < 7; seg++) {
    for (int seg_led=0; seg_led < PIXELS_PER_SEGMENT; seg_led++) {
      int pixel_idx = startPixel + (PIXELS_PER_SEGMENT * seg) + seg_led;

      if (pattern & (1 << seg)) {
        // Turn on
        pixels.setPixelColor(pixel_idx, color);
      } else {
        // Turn off
        pixels.setPixelColor(pixel_idx, 0);
      }
    }
    
  }
}

// Overload with default color if none specified
void setDigit(int digitPosition, int number) {
  setDigit(digitPosition, number, default_color);
}

// Turn off digit
void clearDigit(int digitPosition) {
  // Validate input
  if (digitPosition < 0 || digitPosition >= DIGITS) {
    return;
  }

  int startPixel = COLON_PIXELS + (digitPosition * PIXELS_PER_SEGMENT * 7);
  for (int seg=0; seg < 7; seg++) {
    for (int seg_led=0; seg_led < PIXELS_PER_SEGMENT; seg_led++) {
      int pixel_idx = startPixel + (PIXELS_PER_SEGMENT * seg) + seg_led;
      pixels.setPixelColor(pixel_idx, 0);
    }
  }
}

void setColon(bool on, uint32_t color) {
  if (on) {
    for (int i=0; i<COLON_PIXELS; i++) {
      pixels.setPixelColor(i, color);
    }
  } else {
    for (int i=0; i<COLON_PIXELS; i++) {
      pixels.setPixelColor(i, 0);
    }
  }
}

// Overload with default color if none specified
void setColon(bool on) {
  setColon(on, default_color);
}

// Update digit colors
void pickNewColors() {
  for (int i=0; i < 1+DIGITS; i++) {
    if (mode_random_colors) {
      digitColors[i] = getRandomColor(selected_palette);
    } else {
      digitColors[i] = default_color;
    }
  }
}

// Display the current time on the LED digits
void displayTime() {
  time_t now = time(nullptr);
  struct tm* timeinfo = localtime(&now);
  
  int hour = timeinfo->tm_hour;
  int minute = timeinfo->tm_min;
  #if DIGITS >= 6
    int second = timeinfo->tm_sec;
  #endif
  
  // Convert to 12-hour format if desired
  if (!mode_24h) {
    if (hour > 12) hour -= 12;
    if (hour == 0) hour = 12;
  }

  // Handling for different digit configurations
  #if DIGITS >= 4
    // Blank leading zero in 12-hour mode if desired
    if (!mode_24h && !mode_12h_zeros && hour < 10) {
      clearDigit(0);
    } else {
      setDigit(0, hour / 10, digitColors[0]);
    }
    setDigit(1, hour % 10, digitColors[1]);
    setDigit(2, minute / 10, digitColors[2]);
    setDigit(3, minute % 10, digitColors[3]);
  #endif
  #if DIGITS >=6
    setDigit(4, second / 10, digitColors[4]);
    setDigit(5, second % 10, digitColors[5]);
  #endif

  // Handle colons
  if (mode_blink) {
    // Blinking
    if (mode_random_colors) {
      setColon(timeinfo->tm_sec % 2 == 0, digitColors[DIGITS]);
    } else {
      setColon(timeinfo->tm_sec % 2 == 0);
    }
  } else {
    // Solid
    if (mode_random_colors) {
      setColon(true, digitColors[DIGITS]);
    } else {
      setColon(true);
    }
  }

  // Just call pixels.show() once here after setting all the values above.
  pixels.show();
}


// Waiting indicator at startup until NTP sync established
void displayWait() {
  static uint8_t led_state = 1;
  led_state = led_state << 1;
  if (led_state > 1<<5) {
    led_state = 1;
  }

  // Use first digit to show waiting pattern
  int i=0;
  int startPixel = COLON_PIXELS + (i * PIXELS_PER_SEGMENT * 7);
  for (int seg=0; seg < 7; seg++) {
    for (int seg_led=0; seg_led < PIXELS_PER_SEGMENT; seg_led++) {
      int pixel_idx = startPixel + (PIXELS_PER_SEGMENT * seg) + seg_led;

      if (led_state & (1 << seg)) {
        pixels.setPixelColor(pixel_idx, pixels.Color(255, 0, 0, 0));
      } else {
        pixels.setPixelColor(pixel_idx, 0);
      }
    }
  }
  // Other digits blank
  for (int i=1; i<DIGITS; i++) {
    clearDigit(i);
  }
  pixels.show();
}

void printTime() {
  time_t now = time(nullptr);
  struct tm* timeinfo = localtime(&now);
  
  int hour = timeinfo->tm_hour;
  int minute = timeinfo->tm_min;
  int second = timeinfo->tm_sec;

  Serial.printf("%02d:%02d:%02d\n", hour, minute, second);
}

// Choose one of several random colors
uint32_t getRandomColor(int palette_selector) {
  const uint32_t* colors;
  uint8_t numColors;

  switch (palette_selector) {
    case 1:
      static const uint32_t color_palette1[] = {
        // Custom color set 1
        0x0000ffff, // cyan
        0x00ff66ff, // pink
        0x00b366ff, // purple
        0x008533ff, // midnight purple
        0x009966ff, // twilight
        0x00ff4d88, // ruby pink
        0x003377ff, // cornflower
        0x00ffb3ff  // very light
      };
      colors = color_palette1;
      numColors = sizeof(color_palette1) / sizeof(color_palette1[0]);
      break;
    default:
      static const uint32_t color_palette0[] = {
        // These names are defined at the top of this file.
        COLOR_RED,
        COLOR_GREEN,
        COLOR_BLUE,
        COLOR_YELLOW,
        COLOR_MAGENTA,
        COLOR_CYAN,
        COLOR_ORANGE,
        COLOR_PURPLE,
        COLOR_PINK,
        COLOR_LTGREEN,
        COLOR_WHITE
      };
      colors = color_palette0;
      numColors = sizeof(color_palette0) / sizeof(color_palette0[0]);
      break;
  }
  return colors[random(numColors)];
}

// Convert RGB hex string to WRGB uint32_t
// Should work with color pickers that output hex strings like "#RRGGBB"
uint32_t hexToWRGB(String hexColor) {
  // Remove # if present
  if (hexColor.startsWith("#")) {
    hexColor = hexColor.substring(1);
  }
  
  uint32_t r = strtol(hexColor.substring(0,2).c_str(), NULL, 16);
  uint32_t g = strtol(hexColor.substring(2,4).c_str(), NULL, 16);
  uint32_t b = strtol(hexColor.substring(4,6).c_str(), NULL, 16);
  
  // Extract white component
  uint8_t w = min(r, min(g, b));
  r -= w;
  g -= w;
  b -= w;
  
  return (w << 24) | (r << 16) | (g << 8) | b;
}


// ---------------------------------------- Setup ----------------------------------------
void setup() {
  Serial.begin(115200);
  setup_devicename();
  ntp_sync_complete = false;

  // Initialize LEDs
  pixels.begin();
  pixels.clear();
  pixels.setBrightness(20);
  pixels.fill(pixels.Color(255, 0, 0, 0), 0, COLON_PIXELS + (DIGITS * PIXELS_PER_SEGMENT * 7) );
  pixels.show();

  setupWiFiManager();
  setupWebServer();
  setupNTP();
  setupOTA();
}


// ---------------------------------------- Main loop ----------------------------------------
void loop() {
  // Main loop needs to be fast or else OTA will timeout.  Can't have big delays being called all the time.
  static unsigned long lastUpdate = 0;
  static unsigned long lastBrightnessUpdate = 0;
  unsigned long currentMillis = millis();

  ArduinoOTA.handle();
  webserver.handleClient();

  // Update brightness based on ambient light
  if (currentMillis - lastBrightnessUpdate >= LDR_UPDATE_INTERVAL) {
    lastBrightnessUpdate = currentMillis;
    uint8_t brightness = getAutoBrightness();
    pixels.setBrightness(brightness);
  }

  // Update display
  if (! ntp_sync_complete) {
    // Waiting for NTP sync
    if (currentMillis - lastUpdate >= 100) {
      lastUpdate = currentMillis;
      displayWait();
    }
  } else {
    if (currentMillis - lastUpdate >= 250) {
      lastUpdate = currentMillis;
    
      // Handle color changes
      static int lastColorChangeSecond = -1;
      time_t now = time(nullptr);
      struct tm* timeinfo = localtime(&now);
      int currentSecond = timeinfo->tm_sec;

      bool intervalElapsed;
      // Special handling to align color changes with minute rollover if interval is a divisor of 60
      if (color_change_interval % 60 == 0) {
        intervalElapsed = (currentSecond == 0);
      } else {
        intervalElapsed = (lastColorChangeSecond == -1) ||
                          ((currentSecond - lastColorChangeSecond + 60) % 60 >= color_change_interval);
      }
      bool shouldChangeColor = color_needs_update ||
                               (currentSecond != lastColorChangeSecond && intervalElapsed);
      
      // Update colors at specified interval
      if (shouldChangeColor) {
        pickNewColors();
        lastColorChangeSecond = currentSecond;
        color_needs_update = false;
      }

      // And finally, display the time
      displayTime();  
    }
  }
}