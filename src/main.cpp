#include <Arduino.h>
#include <Update.h>

#define TINY_GSM_MODEM_SIM7080
#include <TinyGsmClient.h>

TinyGsm modem(Serial2);
// HTTP (no SSL): use TinyGsmClient on port 80 for public S3 or presigned URLs
TinyGsmClient httpClient(modem);

#define SIM_PWR_KEY   5
#define OTA_APN           "hologram"
#define FW_VERSION        "1.0.0"
uint8_t lte_available = 0;

// AWS S3 OTA over HTTP (no HTTPS/certificates needed)
// Host = bucket + region only, NO "https://" prefix. Path = object key with leading /
// For public object: make object public in S3, use host + path below.
// For private: use presigned URL — path = "/key?X-Amz-Algorithm=...&...&X-Amz-Signature=..."
#define OTA_S3_HOST   "esp32-ota-zynt.s3.us-east-1.amazonaws.com"
#define OTA_S3_PATH   "/firmware.bin"
#define OTA_S3_PORT   80
#define OTA_CHECK_INTERVAL_MS  (60 * 60 * 1000)  // check every 1 hour

bool setupSIM7080()
{
  Serial.println("Initiate SIM module");
  pinMode(SIM_PWR_KEY, OUTPUT);
  digitalWrite(SIM_PWR_KEY, LOW);
  Serial2.begin(115200, SERIAL_8N1, 1, 2);
  delay(100);  // allow UART to stabilise
  if (!Serial2) {
    Serial.println("ERROR: Serial2 not ready");
    return false;
  }
  Serial.println("Serial2 OK");
  return true;
}

void powerUp(){
  Serial.println("Turning on the SIM7080G...");
  digitalWrite(SIM_PWR_KEY,HIGH);
  delay(3000);
  digitalWrite(SIM_PWR_KEY,LOW);
  delay(3000);
}

void powerDown(){
  Serial.println("Turning off the SIM7080G...");
  digitalWrite(SIM_PWR_KEY,HIGH);
  delay(2000);
  digitalWrite(SIM_PWR_KEY,LOW);
  delay(2000);
}

bool send_at(const char *p_char, int timeout, const char *r_char){
  char i=0,j=0;
  char r_buf[1024];
  bool ret = false;

  Serial.println(p_char);
  
  Serial2.println(p_char);
  
  delay(timeout);
  
  i = Serial2.available();
  for(j=0;j<i;j++){
    r_buf[j]= Serial2.read();
  }
  r_buf[j]=0;
  Serial.println(r_buf);

  if(strstr(r_buf, r_char) == NULL){
    ret = false;
  } else {
    ret = true;
  }

  return ret;
}

void checkATCommand(){
  Serial.println("Checking the power status");
  int cnt = 0;
  char i=0,j=0;
  char r_buf[100]; 
  bool ret = true;
  for (uint8_t k = 0; k <15; k++){
    Serial2.println("AT\r\n");
    delay(1000);
    i = Serial2.available();
    for(j=0;j<i;j++){
      r_buf[j]= Serial2.read();
    }
    r_buf[j]=0;
    Serial.println(r_buf);  
    if(strstr(r_buf, "OK") != NULL){
      delay(1000);
      break;
    } else {
      cnt = cnt + 1;
    }
  }
  if (cnt == 15) {
     powerUp();

    Serial.println("Waiting for 10 seconds... \n");
    delay(10000);
  }
}

bool activeSimModule(){
  Serial.println("Activating the SIM module...");  

  send_at("AT+CPIN?\r\n", 2000, "OK"); 
  send_at("AT+CIMI=?\r\n", 2000, "OK");
  send_at("AT+CIMI\r\n", 2000, "OK");
  send_at("AT+CNMP=2\r\n", 2000, "OK"); 
  send_at("AT+CMNB=3\r\n", 2000, "OK"); 
  send_at("AT+CSQ\r\n", 2000, "OK");
  if (send_at("AT+CNACT=0,1\r\n", 3000, "ACTIVE") == false){
    return false;
  }
  send_at("AT+CNACT?\r\n", 2000, "OK"); 
  return true;
}

bool configureSIM7080G(const char* apn, const char* user = "", const char* pass = "") {
  Serial.println("Configuring SIM7080G with TinyGSM...");

  // Initialize modem
  if (!modem.init()) {
    Serial.println("Modem init failed");
    return false;
  }

  // Optional: print modem info
  String modemInfo = modem.getModemInfo();
  Serial.print("Modem info: ");
  Serial.println(modemInfo);

  // Wait for network registration
  Serial.println("Waiting for network...");
  if (!modem.waitForNetwork(60000L)) {   // up to 60 s
    Serial.println("Network registration failed");
    return false;
  }
  if (!modem.isNetworkConnected()) {
    Serial.println("Network is not connected");
    return false;
  }
  Serial.println("Network registered");

  // Attach data (APN is still called via gprsConnect in TinyGSM)
  if (apn && strlen(apn) > 0) {
    Serial.print("Connecting data with APN: ");
    Serial.println(apn);
    if (!modem.gprsConnect(apn, user, pass)) {
      Serial.println("APN attach failed");
      return false;
    }
  }

  IPAddress ip = modem.localIP();
  Serial.print("Local IP: ");
  Serial.println(ip);

  Serial.println("SIM7080G configured successfully");
  return true;
}

// Parse header value (e.g. "Content-Length: 12345" -> "12345")
static String getHeaderValue(const String& line, const String& headerName) {
  int start = line.indexOf(headerName);
  if (start < 0) return "";
  start += headerName.length();
  return line.substring(start);
}

// Download firmware from S3 over LTE (HTTP, no SSL) and perform OTA update
bool performOTAFromS3() {
  if (!lte_available) {
    Serial.println("OTA: LTE not available");
    return false;
  }

  Serial.println("OTA: Connecting to S3 (HTTP)...");
  httpClient.setTimeout(30);

  if (!httpClient.connect(OTA_S3_HOST, OTA_S3_PORT, 75)) {
    Serial.println("OTA: Connection to S3 failed");
    return false;
  }

  // Send HTTP GET request
  String request = String("GET ") + OTA_S3_PATH + " HTTP/1.1\r\n"
                  "Host: " + OTA_S3_HOST + "\r\n"
                  "Connection: close\r\n\r\n";
  httpClient.print(request);

  // Wait for response
  unsigned long timeout = millis();
  while (!httpClient.available() && (millis() - timeout < 10000)) {
    delay(10);
    modem.maintain();
  }
  if (!httpClient.available()) {
    Serial.println("OTA: No response from S3");
    httpClient.stop();
    return false;
  }

  // Parse HTTP headers
  long contentLength = 0;
  bool isValidContentType = false;
  bool got200 = false;

  while (httpClient.connected() || httpClient.available()) {
    String line = httpClient.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) break;  // end of headers

    if (line.startsWith("HTTP/")) {
      if (line.indexOf("200") >= 0) got200 = true;
    } else if (line.startsWith("Content-Length: ")) {
      contentLength = atol(getHeaderValue(line, "Content-Length: ").c_str());
      Serial.print("OTA: Size ");
      Serial.println(contentLength);
    } else if (line.startsWith("Content-Type: ")) {
      String ct = getHeaderValue(line, "Content-Type: ");
      ct.trim();
      if (ct.indexOf("application/octet-stream") >= 0) isValidContentType = true;
    }
  }

  if (!got200) {
    Serial.println("OTA: Non-200 response");
    httpClient.stop();
    return false;
  }
  if (contentLength <= 0 || !isValidContentType) {
    Serial.println("OTA: Invalid content (need Content-Length and application/octet-stream)");
    httpClient.stop();
    return false;
  }

  if (!Update.begin((size_t)contentLength, U_FLASH)) {
    Serial.println("OTA: Update.begin failed");
    httpClient.stop();
    return false;
  }

  Serial.println("OTA: Writing firmware...");
  size_t written = Update.writeStream(httpClient);
  httpClient.stop();

  if (written != (size_t)contentLength) {
    Serial.print("OTA: Wrote ");
    Serial.print(written);
    Serial.print("/");
    Serial.println(contentLength);
    Update.abort();
    return false;
  }

  if (!Update.end(true)) {
    Serial.println("OTA: Update.end failed: " + String(Update.errorString()));
    return false;
  }

  Serial.println("OTA: Success, rebooting...");
  delay(500);
  ESP.restart();
  return true;
}

static unsigned long lastOtaCheck = 0;

void setup() {
  Serial.begin(115200);
  delay(1000);  // allow UART to stabilise
  Serial.println("\nOTA Firmware Update, Version: " + String(FW_VERSION));

  if (!setupSIM7080()) {
    Serial.println("SIM7080 init failed, halting");
    while (1) { delay(10); }
  }
  checkATCommand();
  lte_available = configureSIM7080G(OTA_APN);

  if (lte_available) {
    Serial.println("LTE was activated");
    // Optional: check for OTA once at startup
    // performOTAFromS3();
  } else {
    Serial.println("LTE activation failed");
  }

  lastOtaCheck = millis();
}

void loop() {
  // Periodically check for OTA update when LTE is available
  performOTAFromS3();
  delay(1000);
}