// Receiver init - configure the GOAT base-station GNSS board as an RTK rover
// over the same UART the bridge then uses. Port of the PC-side setup scripts,
// so the receiver no longer needs a laptop before a survey.
//
// Two boards ship in GOAT base stations; GNSS_RECEIVER in config.h picks one:
//   GNSS_RX_K803     ComNav SinoGNSS K803 Lite
//   GNSS_RX_BY5019C  Bynav BY5019C (M10)

#include <Arduino.h>
#include <ctype.h>
#include <string.h>

#include "config.h"
#include "gnss_init.h"

#if GNSS_RECEIVER != GNSS_RX_NONE

#if DEBUG_USB
#define DBG(...) Serial.printf(__VA_ARGS__)
#else
#define DBG(...) ((void)0)
#endif

#if GNSS_RECEIVER == GNSS_RX_K803
// ---------------------------------------------------------------------------
// ComNav K803 Lite - wired to COM1
// ---------------------------------------------------------------------------
#define GNSS_START_MSG "K803 Lite rover init on " GNSS_CMD_PORT

// A previous run left the port in RTCM auto-detect, where it ignores ASCII.
// This is the escape hatch back to the command console, so it has to go first
// even on a cold receiver, where it is simply a no-op.
static const char *const kPreamble[] = {
    "INTERFACEMODE COMPASS COMPASS ON",
    "LOG VERSION",
};

// Order matters. INTERFACEMODE ... AUTO AUTO ON is the point of no return: it
// puts the port into RTCM auto-detect, after which it no longer parses ASCII,
// so every LOG and every setting has to be in place before it.
static const char *const kCommands[] = {
    "UNLOGALL COM1",
    "UNLOGALL COM2",
    "UNLOGALL COM3",

    "FIX NONE",          // clear a leftover base coordinate
    "RTKOBSMODE 0",      // rover
    "RTKDYNAMICS FOOT",  // land / air / foot / auto / static
    "UNLOCKOUTALL",

    "LOG " GNSS_CMD_PORT " GPGGA ONTIME 1",
    "LOG " GNSS_CMD_PORT " GPGST ONTIME 1",
    "LOG " GNSS_CMD_PORT " GPGSA ONTIME 1",
    "LOG " GNSS_CMD_PORT " GPGSV ONTIME 1",
    "LOG " GNSS_CMD_PORT " GPRMC ONTIME 1",
    "LOG " GNSS_CMD_PORT " GPVTG ONTIME 1",
    "LOG " GNSS_CMD_PORT " GPZDA ONTIME 1",

    "LOG COMCONFIG",  // verify BEFORE the port goes into diff mode

    // LAST - after this the port no longer takes commands
    "INTERFACEMODE " GNSS_CMD_PORT " AUTO AUTO ON",
    "INTERFACEMODE SAVECONFIG",
};

#define GNSS_DONE_MSG GNSS_CMD_PORT " is in RTCM auto-detect mode"

#elif GNSS_RECEIVER == GNSS_RX_BY5019C
// ---------------------------------------------------------------------------
// Bynav BY5019C (M10) - first boot on COM1, then COM2 for good
// ---------------------------------------------------------------------------
// Factory COM2 does not take commands, so the very first init has to be typed
// into COM1 (RX1/TX1). It points every NMEA log at COM2 and puts COM2 into
// AUTO receive - RTCM in, Bynav ASCII commands still accepted. After that one
// boot the ESP32 moves to COM2 (RX2/TX2), and every later boot replays the
// same sequence there, which keeps the receiver in a known state.
#define GNSS_START_MSG \
  "Bynav BY5019C rover init (first boot on COM1, then " BYNAV_DATA_PORT ")"

static const char *const kPreamble[] = {
    "LOG VERSION",  // proves the link; harmless if this build rejects it
};

static const char *const kCommands[] = {
    "UNLOGALL",
    "FIX NONE",  // clear a leftover base coordinate
    "RTKTYPE ROVER",
    "INTERFACEMODE " BYNAV_DATA_PORT " AUTO BYNAV",
    "ASSIGNALL GPS AUTO",
    "ASSIGNALL BDS AUTO",
    "ASSIGNALL GLO AUTO",
    "ASSIGNALL GAL AUTO",
    "ASSIGNALL QZSS AUTO",
    "NMEATALKER AUTO",
    "ECUTOFF 10",

    "LOG " BYNAV_DATA_PORT " GPGGA ONTIME 0.2",
    "LOG " BYNAV_DATA_PORT " GPRMC ONTIME 0.2",
    "LOG " BYNAV_DATA_PORT " GPVTG ONTIME 0.2",
    "LOG " BYNAV_DATA_PORT " GPGST ONTIME 1",
    "LOG " BYNAV_DATA_PORT " GPGSA ONTIME 1",
    "LOG " BYNAV_DATA_PORT " GPGSV ONTIME 1",

    // Kept last: runs after the async "LORADEFAULT: SUCCESS" that RTKTYPE ROVER
    // triggers, which would otherwise re-enable the base's radio port.
    "INTERFACEMODE COM3 NONE NONE",

    // Persist all of the above, so COM2 still talks after a power cycle even
    // before the ESP32 gets to replay this sequence.
    "SAVECONFIG",
};

#define GNSS_DONE_MSG "NMEA on " BYNAV_DATA_PORT ", RTCM accepted there"

#else
#error "Unknown GNSS_RECEIVER - use GNSS_RX_NONE, GNSS_RX_K803 or GNSS_RX_BY5019C"
#endif

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static char resp[512];  // a VERSION reply is a few hundred bytes

static bool containsNoCase(const char *hay, const char *needle) {
  for (; *hay; ++hay) {
    const char *h = hay;
    const char *n = needle;
    while (*n && toupper((unsigned char)*h) == toupper((unsigned char)*n)) {
      ++h;
      ++n;
    }
    if (!*n) return true;
  }
  return false;
}

// Mirrors the script's send(): drop whatever was streaming, write the command,
// then collect for the whole window rather than stopping at the first newline -
// the receiver may still be emitting a log while it answers.
static void sendCmd(HardwareSerial &ser, const char *cmd, uint32_t waitMs) {
  while (ser.available()) ser.read();

  ser.write((const uint8_t *)cmd, strlen(cmd));
  ser.write((const uint8_t *)"\r\n", 2);
  ser.flush();
  DBG("[>] %s\n", cmd);

  size_t n = 0;
  const uint32_t deadline = millis() + waitMs;
  while ((int32_t)(millis() - deadline) < 0) {
    while (ser.available()) {
      int c = ser.read();
      if (n < sizeof(resp) - 1) resp[n++] = (char)c;
    }
    delay(2);
  }
  resp[n] = '\0';
  while (n && (resp[n - 1] == '\r' || resp[n - 1] == '\n' || resp[n - 1] == ' '))
    resp[--n] = '\0';

  DBG("[<] %s\n", n ? resp : "(no response)");
  if (n && (strstr(resp, "Invalid") || containsNoCase(resp, "ERROR")))
    DBG("    ^^ REJECTED: %s\n", cmd);
}

void gnssInit(HardwareSerial &ser) {
  DBG("\n[GNSS] " GNSS_START_MSG "\n");

  for (size_t i = 0; i < COUNT(kPreamble); ++i) sendCmd(ser, kPreamble[i], 1000);

  for (size_t i = 0; i < COUNT(kCommands); ++i)
    sendCmd(ser, kCommands[i], GNSS_CMD_WAIT_MS);

  while (ser.available()) ser.read();  // drop the echo tail before bridging

  DBG("[GNSS] init done - " GNSS_DONE_MSG "\n");
}

#else   // GNSS_RECEIVER == GNSS_RX_NONE

void gnssInit(HardwareSerial &) {}

#endif  // GNSS_RECEIVER
