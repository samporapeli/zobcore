#include <ESP8266WiFi.h>

const char* ssid     = "Zobcore";
const char* password = "Uusipiha";

IPAddress ip(192, 168, 4, 1);
IPAddress gateway(192, 168, 4, 1);
IPAddress subnet(255, 255, 255, 0);

WiFiServer server(9000);

// Buffers for non-blocking line assembly
char tcpBuf[128];
uint8_t tcpBufIdx = 0;
char serBuf[128];
uint8_t serBufIdx = 0;

// Idle timeout — drop connection if no data received for this long.
// Proxy pings every 1s so 10s silence reliably means the client is gone.
const unsigned long IDLE_TIMEOUT_MS = 10000;

void setup() {
  // Single UART — no debug prints in production, all output goes to Arduino
  Serial.begin(115200);

  WiFi.softAPConfig(ip, gateway, subnet);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(ssid, password);
  server.begin();
}

void handleTcpLine(WiFiClient& client, char* line) {
  // PING ESP <timestamp> — respond directly, do not forward to Arduino
  if (strncmp(line, "PING ESP", 8) == 0) {
    String response = "PONG ESP";
    if (strlen(line) > 8) {
      response += String(line + 8); // includes space + timestamp
    }
    client.println(response);
  } else {
    // Forward everything else to Arduino via Serial
    Serial.println(line);
  }
}

void loop() {
  WiFiClient client = server.available();
  if (!client) return;

  // Reset buffers and idle timer on new connection
  tcpBufIdx = 0;
  serBufIdx = 0;
  unsigned long lastDataMs = millis();

  while (client.connected()) {

    // Idle timeout — drop ghost connections
    if (millis() - lastDataMs > IDLE_TIMEOUT_MS) {
      client.stop();
      break;
    }

    // TCP → Serial: read char by char, process on newline
    while (client.available()) {
      lastDataMs = millis(); // reset idle timer on any incoming data
      char c = client.read();
      if (c == '\n' || c == '\r') {
        if (tcpBufIdx > 0) {
          tcpBuf[tcpBufIdx] = '\0';
          handleTcpLine(client, tcpBuf);
          tcpBufIdx = 0;
        }
      } else {
        if (tcpBufIdx < sizeof(tcpBuf) - 1) {
          tcpBuf[tcpBufIdx++] = c;
        }
      }
    }

    // Serial → TCP: read char by char, forward complete lines
    while (Serial.available()) {
      char c = Serial.read();
      if (c == '\n' || c == '\r') {
        if (serBufIdx > 0) {
          serBuf[serBufIdx] = '\0';
          client.println(serBuf);
          serBufIdx = 0;
        }
      } else {
        if (serBufIdx < sizeof(serBuf) - 1) {
          serBuf[serBufIdx++] = c;
        }
      }
    }
  }

  client.stop();
}
