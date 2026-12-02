/*
  WaterIA - ESP32 + JSN-SR04T + LCD 16x2 I2C
  Leituras reais para backend Flask, sem simulacao.

  TRIG GPIO26, ECHO GPIO27 (ECHO 5V: usar divisor resistivo comprovado).
  LCD SDA GPIO13, SCL GPIO14.
  LCD alimentado em 5V: usar conversor de nivel I2C bidirecional 5V/3V3.
  SR04M-2 precisa estar configurado no modo TRIG/ECHO.
*/
#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Wire.h>

enum Alarm { NORMAL, LOW_LEVEL, CRITICAL, FULL_LEVEL, DROP };
Alarm classify(float p, Alarm old);
const char* alarmLabel(Alarm a);

// Configure localmente. Nao compartilhe a senha em capturas de tela.
const char* WIFI_SSID = "Adriano.carv10";
const char* WIFI_PASSWORD = "adriano007";
const char* API_URL = "http://10.147.183.4:5000/api/readings";

const int TRIG_PIN = 26;
const int ECHO_PIN = 27;
const int LCD_SDA_PIN = 13;
const int LCD_SCL_PIN = 14;

const float MIN_DISTANCE_CM = 25.0f;
const float MAX_DISTANCE_CM = 450.0f;
const unsigned long SEND_EVERY_MS = 3000UL;
const unsigned long WIFI_RETRY_MS = 15000UL;
unsigned long lastSend = 0;
unsigned long lastWifiRetry = 0;

uint8_t lcdAddress = 0;
const uint8_t LCD_RS = 0x01;
const uint8_t LCD_EN = 0x04;
const uint8_t LCD_BACKLIGHT = 0x08;

bool lcdWrite(uint8_t value) {
  if (lcdAddress == 0) return false;
  Wire.beginTransmission(lcdAddress);
  Wire.write(value | LCD_BACKLIGHT);
  return Wire.endTransmission() == 0;
}
void lcdPulse(uint8_t value) {
  lcdWrite(value | LCD_EN);
  delayMicroseconds(2);
  lcdWrite(value & (uint8_t)~LCD_EN);
  delayMicroseconds(60);
}
void lcdNibble(uint8_t nibble, bool rs) {
  lcdPulse((uint8_t)((nibble << 4) | (rs ? LCD_RS : 0)));
}
void lcdByte(uint8_t value, bool rs) {
  lcdNibble(value >> 4, rs);
  lcdNibble(value & 0x0F, rs);
}
void lcdCommand(uint8_t value) {
  lcdByte(value, false);
  if (value == 0x01 || value == 0x02) delay(2);
}
void lcdPrint(const String& value) {
  for (size_t i = 0; i < value.length(); i++) lcdByte((uint8_t)value[i], true);
}
void lcdLine(uint8_t row, String value) {
  if (lcdAddress == 0) return;
  if (value.length() > 16) value.remove(16);
  while (value.length() < 16) value += ' ';
  lcdCommand(row == 0 ? 0x80 : 0xC0);
  lcdPrint(value);
}

bool lcdInit() {
  Wire.begin(LCD_SDA_PIN, LCD_SCL_PIN);
  Wire.setClock(100000);
  Serial.printf("I2C: procurando dispositivos em SDA=%d, SCL=%d...\n", LCD_SDA_PIN, LCD_SCL_PIN);
  uint8_t count = 0;
  for (uint8_t addr = 0x08; addr <= 0x77; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      count++;
      Serial.printf("I2C: dispositivo encontrado em 0x%02X\n", addr);
      // Faixas usuais do PCF8574 (0x20-0x27) e PCF8574A (0x38-0x3F).
      if (lcdAddress == 0 && ((addr >= 0x20 && addr <= 0x27) ||
                              (addr >= 0x38 && addr <= 0x3F))) {
        lcdAddress = addr;
      }
    }
  }
  if (count == 0) Serial.println("I2C: nenhum dispositivo respondeu. Verifique SDA/SCL, alimentacao e conversor de nivel.");
  if (lcdAddress == 0) {
    Serial.println("LCD: nenhum PCF8574/PCF8574A detectado. LCD desabilitado.");
    return false;
  }

  delay(50);
  lcdNibble(0x03, false); delay(5);
  lcdNibble(0x03, false); delayMicroseconds(150);
  lcdNibble(0x03, false); delayMicroseconds(150);
  lcdNibble(0x02, false);
  lcdCommand(0x28);
  lcdCommand(0x08);
  lcdCommand(0x01);
  lcdCommand(0x06);
  lcdCommand(0x0C);
  Serial.printf("LCD: PCF encontrado em 0x%02X; inicializacao enviada.\n", lcdAddress);
  Serial.println("Se aparecerem apenas quadradinhos, confira contraste e mapeamento do backpack.");
  lcdLine(0, "WaterIA ESP32");
  lcdLine(1, "Iniciando...");
  return true;
}

float readDistanceCm() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(5);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(20);
  digitalWrite(TRIG_PIN, LOW);
  unsigned long duration = pulseIn(ECHO_PIN, HIGH, 30000UL);
  if (duration == 0) return -1.0f;
  float distance = duration * 0.0343f / 2.0f;
  if (distance < MIN_DISTANCE_CM || distance > MAX_DISTANCE_CM) return -1.0f;
  return distance;
}

void beginWiFi() {
  lastWifiRetry = millis();
  Serial.printf("WiFi: iniciando conexao com '%s' (rede 2.4 GHz necessaria).\n", WIFI_SSID);
  WiFi.disconnect(false, false);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}
void checkWiFi() {
  static bool announcedConnected = false;
  if (WiFi.status() == WL_CONNECTED) {
    if (!announcedConnected) {
      announcedConnected = true;
      Serial.print("WiFi conectado. IP do ESP32: ");
      Serial.println(WiFi.localIP());
      lcdLine(1, "WiFi conectado");
    }
    return;
  }
  announcedConnected = false;
  if (millis() - lastWifiRetry >= WIFI_RETRY_MS) {
    Serial.printf("WiFi sem conexao (status %d). Nova tentativa.\n", (int)WiFi.status());
    lcdLine(1, "Sem WiFi");
    beginWiFi();
  }
}

void sendReading(float distance) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Sem WiFi. Envio cancelado.");
    lcdLine(1, "Sem WiFi");
    return;
  }
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(2500);
  if (!http.begin(client, API_URL)) {
    Serial.println("HTTP: falha ao preparar URL.");
    lcdLine(1, "Erro URL API");
    return;
  }
  http.addHeader("Content-Type", "application/json");
  String payload = "{\"distance_cm\":" + String(distance, 2) +
                   ",\"device_id\":\"wateria-esp32\",\"source\":\"esp32\"}";
  int code = http.POST(payload);
  Serial.printf("HTTP POST: %d | Distancia: %.1f cm\n", code, distance);
  if (code > 0) Serial.println(http.getString());
  else Serial.println(http.errorToString(code));
  http.end();
  lcdLine(1, code == 201 ? "Enviado: OK" : "HTTP: " + String(code));
}

// Calibracao local provisoria; manter igual a do backend.
const float EMPTY_CM=38.0f, FULL_CM=27.7f;
const int BUZZER_PIN=25;
float levelPercent(float d) {
  if(d<=FULL_CM)return 100; if(d>=EMPTY_CM)return 0;
  float p=100.0f*(EMPTY_CM-d)/(EMPTY_CM-FULL_CM);
  return p<0?0:p>100?100:p;
}
Alarm classify(float p, Alarm old) {
  if(p<=10 || (old==CRITICAL && p<13)) return CRITICAL;
  if(p<=20 || ((old==LOW_LEVEL || old==CRITICAL) && p<23)) return LOW_LEVEL;
  if(p>=95 || (old==FULL_LEVEL && p>92)) return FULL_LEVEL;
  return NORMAL;
}
struct AlarmState {
  Alarm current=NORMAL, candidate=NORMAL;
  int count=0;
  bool update(Alarm next) {
    if(next==current){count=0;candidate=next;return false;}
    if(next!=candidate){candidate=next;count=1;}else ++count;
    if(count<3)return false;
    current=next;count=0;return true;
  }
  void reset(){current=candidate=NORMAL;count=0;}
};
AlarmState waterAlarm;
unsigned long lastValidReading=0, confirmationStart=0;
bool hasValidReading=false;
float history[11]; unsigned long historyTime[11]; int histCount=0, histPos=0;
unsigned long lastCriticalBurst=0;
const unsigned long CRITICAL_REPEAT_MS=3000UL;
int remaining=0; bool sounding=false; unsigned long phaseStart=0, onMs=120;
void stopSound(){digitalWrite(BUZZER_PIN,LOW);remaining=0;sounding=false;}
void startSound(int n,unsigned long duration=120){
  stopSound();remaining=n;onMs=duration;sounding=true;phaseStart=millis();digitalWrite(BUZZER_PIN,HIGH);
}
void serviceSound(){
  if(!remaining)return;
  if(millis()-phaseStart < (sounding?onMs:150UL))return;
  phaseStart=millis();
  if(sounding){digitalWrite(BUZZER_PIN,LOW);sounding=false;--remaining;}
  else {digitalWrite(BUZZER_PIN,HIGH);sounding=true;}
}
const char* alarmLabel(Alarm a){switch(a){case LOW_LEVEL:return "Nivel baixo";case CRITICAL:return "Nivel critico";case FULL_LEVEL:return "Quase cheio";case DROP:return "Queda rapida";default:return "Nivel normal";}}
void updateAlarm(float p){
  unsigned long now=millis(); bool drop=false;
  for(int i=0;i<histCount;i++)if(now-historyTime[i]<=30000UL && history[i]-p>=12)drop=true;
  history[histPos]=p;historyTime[histPos]=now;histPos=(histPos+1)%11;if(histCount<11)++histCount;
  Alarm next=classify(p,waterAlarm.current);if(drop && next!=CRITICAL)next=DROP;
  if(waterAlarm.count && (next!=waterAlarm.candidate || now-confirmationStart>30000UL)) waterAlarm.count=0;
  if(!waterAlarm.count) confirmationStart=now;
  if(waterAlarm.update(next)){
    switch(waterAlarm.current){case LOW_LEVEL:startSound(2);break;case CRITICAL:lastCriticalBurst=millis();startSound(3,300);break;case FULL_LEVEL:startSound(1,350);break;case DROP:startSound(5,80);break;default:stopSound();}
  }
}

void setup() {
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  Serial.begin(115200);
  delay(700);
  Serial.println("\nWaterIA - ESP32 / JSN-SR04T / LCD I2C");
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  digitalWrite(TRIG_PIN, LOW);
  lcdInit();
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false); // Repeticao controlada apenas por checkWiFi().
  beginWiFi();
  lcdLine(1, "Conectando WiFi");
}

void loop() {
  serviceSound();
  // Nao iniciar operacoes HTTP enquanto um padrao sonoro estiver ativo.
  if(remaining){delay(5);return;}
  if(Serial.available() && Serial.read()=='T'){startSound(2);return;}
  checkWiFi();
  if (millis() - lastSend < SEND_EVERY_MS) {
    if (hasValidReading && waterAlarm.current==CRITICAL &&
        millis()-lastValidReading<=30000UL &&
        millis()-lastCriticalBurst>=CRITICAL_REPEAT_MS) {
      lastCriticalBurst=millis();
      startSound(3,300);
    }
    delay(20);
    return;
  }
  lastSend = millis();
  float distance = readDistanceCm();
  if (distance < 0) {
    Serial.println("JSN-SR04T: sem eco valido ou fora da faixa.");
    stopSound();
    if(!hasValidReading || millis()-lastValidReading>30000UL){
      waterAlarm.reset(); histCount=histPos=0; hasValidReading=false;
      lcdLine(0, "Sensor sem eco");
      lcdLine(1, "Verifique sensor");
    } else {
      lcdLine(0, "Eco intermitente");
      lcdLine(1, waterAlarm.count ? "Confirmando..." : alarmLabel(waterAlarm.current));
    }
    return;
  }
  Serial.printf("Distancia real: %.1f cm\n", distance);
  if(hasValidReading && millis()-lastValidReading>30000UL){waterAlarm.reset();histCount=histPos=0;}
  lastValidReading=millis(); hasValidReading=true;
  float p=levelPercent(distance);
  sendReading(distance);
  lcdLine(0, "Nivel: " + String(p,0) + "%");
  updateAlarm(p);
  const char* status = waterAlarm.count ? "Confirmando..." : alarmLabel(waterAlarm.current);
  lcdLine(1, status);
  Serial.printf("Nivel: %.1f%% | %s | Confirmacao: %d/3\n",p,status,waterAlarm.count);
}
