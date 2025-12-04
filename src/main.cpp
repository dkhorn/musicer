#include <Arduino.h>
#include <vector>
#include <algorithm>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>

#include "SD_MMC.h"
#include "Audio.h"


#ifndef OTA_HOSTNAME
#define OTA_HOSTNAME "esp32s3_musicer"
#endif
#ifndef OTA_PASSWORD
#define OTA_PASSWORD "changeme"
#endif
#ifndef APP_VERSION
#define APP_VERSION "0.0.0"
#endif

// ---- WiFi creds ----
static const char* WIFI_SSID = "HAWI";
static const char* WIFI_PASS = "murphalurf18";

#define LED_PIN 48

// -------- Pin config --------
// Left side: 3V3, EN, 4, 5, 6, 7, 15, 16, 17, 18, ...
// I2S to PCM5102
static const int I2S_LRCK_PIN = 15;  // to PCM5102 LRCK
static const int I2S_DATA_PIN = 16;  // to PCM5102 DIN
static const int I2S_BCLK_PIN = 17;  // to PCM5102 BCK
static const int I2S_MCLK_PIN = 18;  // to PCM5102 SCK (optional, lib doesn't use)

// Buttons (active-low to GND)
static const int NEXT_BTN_PIN = 4;
static const int PLAY_BTN_PIN = 5;

// -------- Audio + playlist state --------
Audio audio;

std::vector<String> playlist;
int  currentTrack = -1;

enum PlayerState {
  STATE_STOPPED,
  STATE_PLAYING,
  STATE_PAUSED
};

PlayerState playerState = STATE_STOPPED;

// -------- Button debounce helper --------
struct Button {
  int pin;
  bool lastPhysical;
  unsigned long lastChange;
};

Button btnNext { NEXT_BTN_PIN, false, 0 };
Button btnPlay { PLAY_BTN_PIN, false, 0 };

const unsigned long DEBOUNCE_MS = 30;

// Forward decls
void playTrack(int index);
void playNextTrack();
void handlePlayPause();
void handleNextButton();

// -------- Small helpers --------
bool endsWithIgnoreCase(const String &s, const char *suffix) {
  size_t sl = s.length();
  size_t tl = strlen(suffix);
  if (tl > sl) return false;
  String tail = s.substring(sl - tl);
  return tail.equalsIgnoreCase(suffix);
}

void scanPlaylist() {
  playlist.clear();
  File root = SD_MMC.open("/");
  if (!root) {
    Serial.println("Failed to open SD root");
    return;
  }

  while (true) {
    File entry = root.openNextFile();
    if (!entry) break;

    if (!entry.isDirectory()) {
      String name = entry.name();    // "TRACK1.MP3"
      if (!name.startsWith("/")) name = "/" + name;
      if (endsWithIgnoreCase(name, ".mp3")) {
        playlist.push_back(name);
        Serial.printf("Found track: %s\n", name.c_str());
      }
    }
    entry.close();
  }
  root.close();

  std::sort(playlist.begin(), playlist.end());
  Serial.printf("Total MP3 tracks: %d\n", (int)playlist.size());
}

// -------- Player control --------
void playTrack(int index) {
  if (playlist.empty()) {
    Serial.println("No tracks in playlist.");
    playerState = STATE_STOPPED;
    currentTrack = -1;
    digitalWrite(LED_PIN, LOW);
    return;
  }

  if (index < 0) index = 0;
  if (index >= (int)playlist.size()) index = 0;

  audio.stopSong();

  String path = playlist[index];
  Serial.printf("Playing track %d: %s\n", index, path.c_str());

  if (!audio.connecttoFS(SD_MMC, path.c_str())) {
    Serial.println("Failed to open track, skipping.");
    currentTrack = index;
    playNextTrack();
    return;
  }

  currentTrack = index;
  playerState  = STATE_PLAYING;
  digitalWrite(LED_PIN, HIGH);
}

void playNextTrack() {
  if (playlist.empty()) return;

  if (currentTrack < 0) {
    playTrack(0);
  } else {
    int nextIndex = (currentTrack + 1) % (int)playlist.size();
    playTrack(nextIndex);
  }
}

void handlePlayPause() {
  if (playlist.empty()) {
    Serial.println("Play/Pause: no tracks.");
    return;
  }

  if (playerState == STATE_STOPPED || currentTrack < 0) {
    playTrack(0);
    return;
  }

  if (playerState == STATE_PLAYING) {
    audio.pauseResume();
    playerState = STATE_PAUSED;
    Serial.println("Paused.");
    digitalWrite(LED_PIN, LOW);
  } else if (playerState == STATE_PAUSED) {
    audio.pauseResume();
    playerState = STATE_PLAYING;
    Serial.println("Resumed.");
    digitalWrite(LED_PIN, HIGH);
  }
}

void handleNextButton() {
  if (playlist.empty()) {
    Serial.println("Next: no tracks.");
    return;
  }

  if (playerState == STATE_STOPPED && currentTrack < 0) {
    playTrack(0);
    return;
  }

  playNextTrack();
}

// -------- Button reading --------
void updateButton(Button &btn, void (*onPress)()) {
  unsigned long now = millis();
  bool physicalPressed = (digitalRead(btn.pin) == LOW); // active-low

  if (physicalPressed != btn.lastPhysical &&
      (now - btn.lastChange) > DEBOUNCE_MS) {

    btn.lastChange  = now;
    btn.lastPhysical = physicalPressed;

    if (physicalPressed) {
      onPress();
    }
  }
}

// -------- Audio callbacks --------
void audio_eof_mp3(const char *info) {
  Serial.println("End of MP3, advancing to next track.");
  playNextTrack();
}

// Others can be left empty or for debugging
void audio_info(const char *info)        { Serial.print("info: "); Serial.println(info); }
void audio_id3data(const char *info)     { }
void audio_showstation(const char *info) { }
void audio_showstreaminfo(const char *info) { }
void audio_showstreamtitle(const char *info) { }
void audio_bitrate(const char *info) { }
void audio_commercial(const char *info) { }
void audio_icyurl(const char *info) { }
void audio_lasthost(const char *info) { }
void audio_eof_speech(const char *info) { }


static void wifi_connect() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("Connecting to WiFi");
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(200);
    Serial.print(".");
    if ((millis() - t0) > 15000) {
      Serial.println(" timeout!");
      return;
    }
  }
  Serial.println(" connected!");
}

static void ota_begin() {
  ArduinoOTA.setHostname(OTA_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([] {
    audio.stopSong();
    Serial.println("OTA Start");
  });
  ArduinoOTA.onEnd([] {
    Serial.println("\nOTA End");
  });
  ArduinoOTA.onProgress([](unsigned int prog, unsigned int total) {
    // Quick blink as progress indicator
    digitalWrite(LED_PIN, (prog / 16) & 1);
    Serial.printf("Progress: %u%%\r", (prog * 100) / total);
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("OTA Error[%u]: ", error);
    if (error == OTA_AUTH_ERROR) Serial.println("Auth Failed");
    else if (error == OTA_BEGIN_ERROR) Serial.println("Begin Failed");
    else if (error == OTA_CONNECT_ERROR) Serial.println("Connect Failed");
    else if (error == OTA_RECEIVE_ERROR) Serial.println("Receive Failed");
    else if (error == OTA_END_ERROR) Serial.println("End Failed");
  });
  ArduinoOTA.begin();

  if (!MDNS.begin(OTA_HOSTNAME)) {
    Serial.println("mDNS failed (OTA still works by IP)");
  } else {
    MDNS.addService("arduino", "tcp", 3232);
    Serial.println("mDNS started");
  }
}



// -------- Setup & loop --------
void setup() {
  Serial.begin(115200);
  delay(500);

  // Buttons
  pinMode(NEXT_BTN_PIN, INPUT_PULLUP);
  pinMode(PLAY_BTN_PIN, INPUT_PULLUP);
  btnNext.lastPhysical = (digitalRead(NEXT_BTN_PIN) == LOW);
  btnPlay.lastPhysical = (digitalRead(PLAY_BTN_PIN) == LOW);

  // Tell SD_MMC which pins to use (CLK, CMD, D0)
  SD_MMC.setPins(39, 38, 40);   // clk = 40, cmd = 39, d0 = 38

  // SD card: onboard, 1-bit mode
  if (!SD_MMC.begin("/sdcard", true)) {
    Serial.println("SD_MMC.begin failed.");
  } else {
    Serial.println("SD card mounted.");
    scanPlaylist();
  }

  // I2S / Audio
  audio.setPinout(I2S_BCLK_PIN, I2S_LRCK_PIN, I2S_DATA_PIN);
  audio.setVolume(12);   // 0..21
    
  wifi_connect();
  
  if (WiFi.status() == WL_CONNECTED) {
    ota_begin();
    Serial.printf("IP: %s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("IP: Not connected");
  }
 
  Serial.println("Ready.");
}

void loop() {
  audio.loop();

  updateButton(btnNext, handleNextButton);
  updateButton(btnPlay, handlePlayPause);

    // Handle telnet connections
  if (WiFi.status() == WL_CONNECTED) {
    // Handle OTA
    ArduinoOTA.handle();
  }
}
