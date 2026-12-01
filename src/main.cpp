// AS7341 bring-up test (branch as7341-test). Not the capture flow: this just
// turns the MOSFET-driven illumination LED on, reads the Adafruit AS7341
// over I2C, and prints the channels. The camera and LED strip are unused.
//
// Wiring (XIAO ESP32S3): illumination MOSFET gate D0, button D2, AS7341
// SDA D4 / SCL D5 / VIN 3V3 / GND -- see led_handler.h and as7341_handler.h.
#include <Arduino.h>
#include "button_handler.h"
#include "led_handler.h"
#include "as7341_handler.h"

#define BUTTON_PIN 3        // D2
#define BUTTON_DEBOUNCE_MS 30

// LED on-time per lit read ~= LED_SETTLE_MS + 2 passes (~150 ms each, see
// AS7341_ASTEP) ~= 500 ms. Was 50 ms settle + 2 x 50 ms ~= 150 ms.
#define LED_SETTLE_MS 200       // let the LED reach steady output before reading
#define READ_TIMEOUT_MS 2000    // a full read is ~300 ms at the default settings
#define STREAM_MAX_MS 30000     // streaming leaves the LED on, so it can't run forever

TriggerButton triggerButton(BUTTON_PIN, BUTTON_DEBOUNCE_MS);
bool sensorOk = false;
bool streaming = false;
unsigned long streamStartedAt = 0;

void printHelp() {
  Serial.println("Commands: 'r' lit read (LED on, read, LED off) -- the button does this too");
  Serial.println("          'd' dark read (LED stays off: ambient + stray-light baseline)");
  Serial.println("          's' start/stop streaming (LED on, ~30 s max)");
  Serial.println("          '+' / '-' gain up / down        '?' help");
}

// The LED is on only for the read itself, and turned off on every path out
// -- including a failed or timed-out read.
void runLitRead() {
  ledOn();
  delay(LED_SETTLE_MS);
  SpectralReading reading;
  bool ok = readSpectrum(&reading, READ_TIMEOUT_MS);
  ledOff();
  if (!ok) {
    Serial.println("Read failed or timed out.");
    return;
  }
  Serial.println("Lit reading (illumination LED on):");
  printSpectrum(reading);
}

void runDarkRead() {
  SpectralReading reading;
  if (!readSpectrum(&reading, READ_TIMEOUT_MS)) {
    Serial.println("Read failed or timed out.");
    return;
  }
  Serial.println("Dark reading (illumination LED off):");
  printSpectrum(reading);
}

void startStreaming() {
  streaming = true;
  streamStartedAt = millis();
  ledOn();
  delay(LED_SETTLE_MS);
  Serial.println("Streaming (LED on). Send 's' to stop; auto-stops after 30 s. '!' marks a channel at/near full scale.");
}

void stopStreaming(const char* reason) {
  streaming = false;
  ledOff();
  Serial.println(reason);
}

void setup() {
  Serial.begin(115200);

  // Hardware first, then a bounded wait for a USB host (see the same
  // pattern in the neopixel-strip branch's main.cpp).
  initLed();
  triggerButton.begin();
  sensorOk = initAs7341();

  unsigned long serialWaitStart = millis();
  while (!Serial && millis() - serialWaitStart < 3000) {
    delay(10);
  }
  delay(1000);

  Serial.println("AS7341 test ready.");
  if (sensorOk) {
    printAs7341Settings();
  } else {
    Serial.println("AS7341 NOT FOUND at 0x39 -- check wiring: SDA->D4 (GPIO5), "
                   "SCL->D5 (GPIO6), VIN->3V3, GND->GND.");
  }
  printHelp();
}

void loop() {
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    cmd.toLowerCase();
    if (cmd == "?") {
      printHelp();
      if (sensorOk) {
        printAs7341Settings();  // tools/as7341_color.py reads full scale from this
      }
    } else if (!sensorOk) {
      Serial.println("Sensor not initialized -- fix wiring and reset.");
    } else if (cmd == "r" && !streaming) {
      runLitRead();
    } else if (cmd == "d" && !streaming) {
      runDarkRead();
    } else if (cmd == "s") {
      if (streaming) {
        stopStreaming("Stopped streaming. LED off.");
      } else {
        startStreaming();
      }
    } else if (cmd == "+") {
      stepAs7341Gain(+1);
    } else if (cmd == "-") {
      stepAs7341Gain(-1);
    }
  }

  // wasPressed() is read every loop so a press during streaming is
  // discarded rather than queued up to fire later.
  triggerButton.update();
  bool pressed = triggerButton.wasPressed();
  if (pressed && sensorOk && !streaming) {
    runLitRead();
  }

  if (streaming) {
    if (millis() - streamStartedAt > STREAM_MAX_MS) {
      stopStreaming("Stream auto-stopped after 30 s. LED off.");
    } else {
      SpectralReading reading;
      if (readSpectrum(&reading, READ_TIMEOUT_MS)) {
        printSpectrumLine(reading);
      } else {
        stopStreaming("Read failed or timed out; stopped streaming. LED off.");
      }
    }
  }
}
