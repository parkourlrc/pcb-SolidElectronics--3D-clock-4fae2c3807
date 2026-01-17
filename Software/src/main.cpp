/*
 *  NeoPixel (SK6812) clock driver
 *  Gets time from NTP and drives an array of addressable LEDs arranged into
 *  a 7-segment display.
 *  Uses Adafruit NeoPixel library with proper RGBW support for SK6812.
 *  Network settings and NTP servers are configured through WiFiManager.
 *
 *  TODO: Add LDR on A0 to get ambient light level and adjust pixel brightness
 *
 *  OTA does not work from Arduino IDE.  Need to compile then run espota.py manually.
 *  python %localappdata%\arduino15\packages\esp8266\hardware\esp8266\3.1.2\tools\espota.py -i <IP> -p 8266 -a admin -f %localappdata%\arduino\sketches\8EE9282865CDFAE64D7C44327B4C9E9A\3D_clock.ino.bin -d
 */

#include <Arduino.h>    // Needed for PlatformIO
#include <LittleFS.h>
#include <ESP8266WiFi.h>
#include <DNSServer.h>
#include <WiFiManager.h>
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <Adafruit_NeoPixel.h>

// Colors in WRGB format
#define COLOR_RED     0x00FF0000
#define COLOR_GREEN   0x0000FF00
#define COLOR_BLUE    0x000000FF
#define COLOR_YELLOW  0x00FFFF00
#define COLOR_MAGENTA 0x00FF00FF
#define COLOR_CYAN    0x0000FFFF
#define COLOR_ORANGE  0x00FF8000
#define COLOR_PURPLE  0x008000FF
#define COLOR_PINK    0x00FF0080
#define COLOR_LTGREEN 0x0000FF80
#define COLOR_WHITE   0xFF000000

// Clock config
#define TIMEZONE "EST5EDT,M3.2.0,M11.1.0"   // This is a "proleptic format" timezone spec for small systems without a TZ database
#define DIGITS 4
#define PIXELS_PER_SEGMENT 2
#define COLON_PIXELS 2
#define COLONS_BLINK
#define NUM_LEDS COLON_PIXELS + (7 * PIXELS_PER_SEGMENT * DIGITS)
#define DATA_PIN D2 // GPIO4

#define USE_RANDOM_COLORS
#define DEFAULT_COLOR COLOR_PURPLE

// Light sensor config
#define LDR_PIN A0
#define MIN_BRIGHTNESS 2
#define MAX_BRIGHTNESS 128
#define LDR_MIN_INPUT 0
#define LDR_MAX_INPUT 800
#define LDR_SAMPLES 10
#define LDR_UPDATE_INTERVAL 200

char deviceName[40];
Adafruit_NeoPixel pixels(NUM_LEDS, DATA_PIN, NEO_GRBW + NEO_KHZ800);
static bool ntp_sync_complete;

// WiFi AP stuff
bool shouldSaveConfig = false;
char ntp_server1[64];
char ntp_server2[64];
char ntp_server3[64];

// Declare functions
void timeSyncCallback(bool from_sntp);
uint32_t getRandomColor();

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
  
  // ESP8266 ADC is 10-bit (0-1023)
  // Map the ADC value to brightness range
  // Lower light = lower ADC value = lower brightness
  // Higher light = higher ADC value = higher brightness
  avgValue = constrain(avgValue, LDR_MIN_INPUT, LDR_MAX_INPUT);
  uint8_t brightness = map(avgValue, LDR_MIN_INPUT, LDR_MAX_INPUT, MIN_BRIGHTNESS, MAX_BRIGHTNESS);
  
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

  // Set device name to six byte MAC address
  sprintf(deviceName, "Clock-esp8266-%06X", ESP.getChipId());

  Serial.print("Device Name: ");
  Serial.println(deviceName);
}

// ---------------------------------------- WiFiManager Config Functions ----------------------------------------

// callback notifying us of the need to save config
void saveConfigCallback () {
  Serial.println("Should save config");
  shouldSaveConfig = true;
}

// read configuration from filesystem JSON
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
          
          // Access the value
          //strcpy(output, doc["output"]);
          // Load values from config
          if (!doc["ntp_server1"].isNull()) {
            strcpy(ntp_server1, doc["ntp_server1"]);
          }
          if (!doc["ntp_server2"].isNull()) {
            strcpy(ntp_server2, doc["ntp_server2"]);
          }
          if (!doc["ntp_server3"].isNull()) {
            strcpy(ntp_server3, doc["ntp_server3"]);
          }
        }
        configFile.close();
      }
    }
  } else {
    Serial.println("failed to mount FS");
  }
  //end read
}

// save the custom parameters to filesystem JSON
void wifimanager_save_config() {
  if (shouldSaveConfig) {
    Serial.println("saving config");
    JsonDocument docnew;
    docnew["ntp_server1"] = ntp_server1;
    docnew["ntp_server2"] = ntp_server2;
    docnew["ntp_server3"] = ntp_server3;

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
    //end save
  } else {
    Serial.println("wifimanager_save_config: Nothing to save.");
  }
}

void factoryReset() {
  Serial.println("Factory reset initiated...");
  WiFiManager wifiManager;
  wifiManager.resetSettings();
  LittleFS.format();
  delay(1000);
  ESP.restart();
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
      
      // Note: NUM_LEDS needs to be in brackets so it's evaluated properly.
      int numLit = (progress * (NUM_LEDS)) / total;
      pixels.clear();
      for (int i = 0; i < numLit; i++) {
        pixels.fill(COLOR_GREEN, 0, numLit);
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
  setDigit(digitPosition, number, DEFAULT_COLOR);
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
  setColon(on, DEFAULT_COLOR);
}


void displayTime() {
  time_t now = time(nullptr);
  struct tm* timeinfo = localtime(&now);
  
  #if DIGITS > 2
    int hour = timeinfo->tm_hour;
    int minute = timeinfo->tm_min;
  #endif
  int second = timeinfo->tm_sec;

  // Track digit colors (add one for colon)
  static uint32_t digitColors[1+DIGITS];
  
  // Pick new colors once per minute at second 0
  static bool colorsInitialized = false;
  static int lastSecond = -1;
  //if ((lastSecond != second && second == 0) || !colorsInitialized) {
  if ((lastSecond != second && second % 10 == 0) || !colorsInitialized) {
    for (int i=0; i < 1+DIGITS; i++) {
      #ifdef USE_RANDOM_COLORS
        // Random colors
        digitColors[i] = getRandomColor();
      #else
        // Static color
        digitColors[i] = DEFAULT_COLOR;
      #endif
    }
    colorsInitialized = true;
  }
  lastSecond = second;
  
  // Convert to 12-hour format if desired
  // if (hour > 12) hour -= 12;
  // if (hour == 0) hour = 12;

  // Handling for different digit configurations
  #if DIGITS >= 4
    setDigit(0, hour / 10, digitColors[0]);
    setDigit(1, hour % 10, digitColors[1]);
    setDigit(2, minute / 10, digitColors[2]);
    setDigit(3, minute % 10, digitColors[3]);
  #endif
  #if DIGITS >=6
    setDigit(4, second / 10, digitColors[4]);
    setDigit(5, second % 10, digitColors[5]);
  #endif
  #if DIGITS == 2
    // Seconds only
    setDigit(0, second / 10, digitColors[0]);
    setDigit(1, second % 10, digitColors[1]);
  #endif

  // Handle colons
  #ifdef COLONS_BLINK
    // Blinking
    #ifdef USE_RANDOM_COLORS
      setColon(timeinfo->tm_sec % 2 == 0, digitColors[DIGITS]);
    #else
      setColon(timeinfo->tm_sec % 2 == 0);
    #endif
  #else
    // Solid
    #ifdef USE_RANDOM_COLORS
      setColon(true, digitColors[DIGITS]);
    #else
      setColon(true);
    #endif
  #endif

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

  for (int i=0; i<DIGITS; i++) {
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
uint32_t getRandomColor() {
  static const uint32_t colors[] = {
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
  
  const uint8_t numColors = sizeof(colors) / sizeof(colors[0]);
  return colors[random(numColors)];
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
  wifiManager.setConnectTimeout(30);          // Try saved WiFi for 30 seconds
  wifiManager.setConfigPortalTimeout(300);    // Fallback AP runs for five minutes

  // Add custom config options
  WiFiManagerParameter custom_ntp1("server1", "NTP server 1", ntp_server1, 64);
  WiFiManagerParameter custom_ntp2("server2", "NTP server 2", ntp_server2, 64);
  WiFiManagerParameter custom_ntp3("server3", "NTP server 3", ntp_server3, 64);
  wifiManager.addParameter(&custom_ntp1);
  wifiManager.addParameter(&custom_ntp2);
  wifiManager.addParameter(&custom_ntp3);

  // Startup AP
  wifiManager.autoConnect(deviceName);
  Serial.println("WiFi Connected.");

  // Get updated config settings from WifiManager
  strcpy(ntp_server1, custom_ntp1.getValue());
  strcpy(ntp_server2, custom_ntp2.getValue());
  strcpy(ntp_server3, custom_ntp3.getValue());

  // Fallback to defaults if empty
  if (strlen(ntp_server1) == 0) strcpy(ntp_server1, "0.pool.ntp.org");
  if (strlen(ntp_server2) == 0) strcpy(ntp_server2, "1.pool.ntp.org");
  if (strlen(ntp_server3) == 0) strcpy(ntp_server3, "2.pool.ntp.org");

  // Save config
  wifimanager_save_config();
  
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

  // Update brightness based on ambient light
  if (currentMillis - lastBrightnessUpdate >= LDR_UPDATE_INTERVAL) {
    lastBrightnessUpdate = currentMillis;
    uint8_t brightness = getAutoBrightness();
    pixels.setBrightness(brightness);
    /*
    // Optional: Print brightness for debugging
    static uint8_t lastPrintedBrightness = 0;
    if (abs(brightness - lastPrintedBrightness) > 5) {  // Only print when significant change
      Serial.print("Brightness: ");
      Serial.print(brightness);
      Serial.print(" (LDR: ");
      Serial.print(analogRead(LDR_PIN));
      Serial.println(")");
      lastPrintedBrightness = brightness;
    }
    */
  }

  if (! ntp_sync_complete) {
    // Waiting for NTP sync
    if (currentMillis - lastUpdate >= 100) {
      lastUpdate = currentMillis;
      displayWait();
    }
  } else {
    if (currentMillis - lastUpdate >= 500) {
      lastUpdate = currentMillis;
      displayTime();  
    }
  }
}