// 5MA G2 - MARKIER, BAZAN Y LEWIN
// Programa integrado: pantalla LCD, LDR, botones, LEDs, radar de presencia,
// relé, sensor BMP280, gas (simulado con potenciómetro), envío por MQTT y alertas por Telegram.
// (No incluye el sensor de corriente INA219)

#include <WiFi.h>                  // Permite conectar el ESP32 a una red WiFi
#include <WiFiClientSecure.h>      // Conexión cifrada (SSL/TLS), la que usan MQTT (8883) y Telegram
#include <PubSubClient.h>          // Librería de MQTT
#include <Wire.h>                  // Comunicación I2C (pantalla y BMP280)
#include <LiquidCrystal_I2C.h>     // Pantalla LCD 16x2 con módulo I2C
#include <Adafruit_BMP280.h>       // Temperatura y presión del BMP280
#include <ld2410.h>                // Radar de presencia HLK-LD2410C
#include <ArduinoJson.h>           // Necesaria para Telegram (usar versión 6.x)
#include <UniversalTelegramBot.h>  // Librería del bot de Telegram
#include "time.h"                  // Funciones de hora (NTP)
#include "Arduino.h"               // Funciones básicas de Arduino

const int SDA_PIN = 21;            // Datos del bus I2C
const int SCL_PIN = 22;            // Reloj del bus I2C
const int LED_ROJO = 25;           // LED rojo (alarma)
const int LED_VERDE = 26;          // LED verde (presencia)
const int RELE = 14;               // Relé
const int GAS_PIN = 27;            // Gas (potenciómetro). OJO: el 27 es ADC2 y NO lee con WiFi; usar el 33
const int LDR_PIN = 23;            // LDR (sensor de luz)
const bool LDR_ANALOGICO = false;  // false: el GPIO 23 solo lee alto/bajo porque no tiene ADC
                                   // true: se usaría un pin ADC1 (ej. 34) y habría que cambiar LDR_PIN
const int BTN1 = 18;               // Botón 1: cambia la página de la pantalla
const int BTN2 = 5;                // Botón 2: mientras está apretado simula alarma de gas
const int BTN3 = 15;               // Botón 3: sin función por ahora
const int BTN4 = 2;                // Botón 4: sin función por ahora
const int BTN5 = 4;                // Botón 5: sin función por ahora
const int RADAR_RX = 16;           // GPIO 16 recibe los datos del TX del radar
const int RADAR_TX = 17;           // GPIO 17 manda datos al RX del radar

const float UMBRAL_GAS = 60.0;  // Porcentaje de gas a partir del cual se activa la alarma

const char* ssid = "Telecentro-aa08";
const char* password = "DNXATZEGMFTQ";

const uint8_t name_device = 112;  // Número de dispositivo del grupo
                                  // 5A usa 11x, 5B usa 12x y 5C usa 13x

#define BOT_TOKEN "9126667359:AAFqUZkBrPTg1a1vlu5SdO84728TXcmcYZU"  // Token que te dio BotFather
#define CHAT_ID "9221522874"                                        // Tu chat ID (solo este chat puede pedir "datos")

WiFiClientSecure tgClient;  // Cliente SEPARADO del de MQTT (no compartir espClient)
UniversalTelegramBot bot(BOT_TOKEN, tgClient);

unsigned long lastBotCheck = 0;           // Último chequeo de Telegram
const unsigned long interval_bot = 2000;  // Revisa Telegram cada 2 s
const bool ALERTA_PRESENCIA = false;      // true: también avisa cuando el radar detecta a alguien

bool gasPrev = false, bmpPrev = false, radarPrev = false, presPrev = false;  // Estado anterior de cada alerta

// Variables para controlar el tiempo
unsigned long now = millis();    // Tiempo actual en ms
unsigned long lastMeasure1 = 0;  // Último envío por MQTT
unsigned long lastMeasure2 = 0;  // Última lectura guardada en la cola
unsigned long lastLocal = 0;     // Última lectura rápida (pantalla, LEDs, relé)
unsigned long lastBlink = 0;     // Último cambio del LED verde cuando titila
unsigned long lastWifiTry = 0;   // Último intento de reconectar WiFi
unsigned long lastMqttTry = 0;   // Último intento de reconectar MQTT
unsigned long lastBoton = 0;     // Última pulsación del botón 1 (antirrebote)
unsigned long lastDebug = 0;     // Último resumen en el Serial Monitor

const unsigned long interval_envio = 30000;  // Cada 30 s se envía un dato por MQTT
const unsigned long interval_leeo = 60000;   // Cada 60 s se guarda una lectura en la cola

/// hora
long unsigned int timestamp;                           // Hora en segundos (Unix)
const char* ntpServer = "south-america.pool.ntp.org";  // Servidor NTP
const long gmtOffset_sec = -10800;                     // UTC-3 (Argentina)
const int daylightOffset_sec = 0;                      // Argentina no usa horario de verano

/// variables para manejar la cola de datos
int indice_entra = 0;  // Dónde se guarda el próximo dato
int indice_saca = 0;   // De dónde se saca el próximo dato a enviar
bool flag_vacio = 1;   // 1 = cola vacía, 0 = hay datos para enviar

///// MQTT (EMQX Cloud con SSL/TLS)
#define MQTT_HOST "sa11b75f.ala.us-east-1.emqxsl.com"
#define MQTT_PORT 8883
#define MQTT_USERNAME "esp32"
#define MQTT_PASSWORD "mirko15"
#define MQTT_PUB "/esp32/datos_sensores"

char mqtt_payload[150];  // Texto del mensaje MQTT

WiFiClientSecure espClient;          // Cliente cifrado de MQTT
PubSubClient mqttClient(espClient);  // Cliente MQTT

typedef struct  // Paquete que agrupa una lectura completa
{
  long time;    // Hora de la lectura
  float T1;     // Temperatura
  float P1;     // Presión
  float luz;    // Luz de 0 a 99
  float G1;     // Gas de 0 a 99
  float cor;    // Corriente de 0 a 99
  bool pre;     // Presencia
  bool oct;     // Movimiento
  bool Alarma;  // 1 si se superó el umbral de gas
} estructura;

const int valor_max_struct = 1000;          // Máximo de lecturas en la cola
estructura datos_struct[valor_max_struct];  // Cola circular
estructura aux2;                            // Paquete auxiliar con el dato a enviar

LiquidCrystal_I2C lcd(0x27, 16, 2);  // Pantalla 16x2, dirección 0x27
Adafruit_BMP280 bmp;                 // BMP280
ld2410 radar;                        // Radar de presencia

float temperatura = 0;    // Última temperatura
float presion = 0;        // Última presión (hPa)
float luz = 0;            // Último valor de luz (0 a 99)
float gas = 0;            // Último valor de gas (0 a 99)
bool presencia = false;   // true si el radar detecta presencia
bool movimiento = false;  // true si el radar detecta movimiento
bool alarma = false;      // true si hay alarma de gas
bool bmpOk = false;       // true si el BMP280 respondió al iniciar
bool estadoLed = false;   // Estado del LED verde cuando titila

int pagina = 0;         // Página de la pantalla (0 o 1)
const int PAGINAS = 2;  // Cantidad de páginas

void connectToMqtt();
void fun_saca();

void connectToWifi() {
  if (WiFi.status() == WL_CONNECTED) return;
  Serial.println("Connecting to Wi-Fi...");
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);

  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 10000) {  // Espera hasta 10 s
    delay(500);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi connected");
    Serial.print("IP address: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println("\nNo se pudo conectar al WiFi (se reintenta solo)");
  }
}

void connectToMqtt() {
  if (mqttClient.connected() || WiFi.status() != WL_CONNECTED) return;

  Serial.print("Connecting to MQTT (EMQX Cloud SSL)...");
  String clientId = "ESP32_Grupo_" + String(name_device) + "_" + WiFi.macAddress();

  if (mqttClient.connect(clientId.c_str(), MQTT_USERNAME, MQTT_PASSWORD)) {
    Serial.println(" ¡Conectado a MQTT!");
  } else {
    Serial.print(" Falló conexión, rc=");
    Serial.println(mqttClient.state());
  }
}

void fun_envio_mqtt() {
  fun_saca();           // Intenta sacar un dato de la cola
  if (flag_vacio == 0)  // Si había un dato
  {
    Serial.print("enviando ");
    snprintf(mqtt_payload, sizeof(mqtt_payload),
             "%d&%ld&%.2f&%.2f&%.2f&%.2f&%.2f&%u&%u&%u",  // Valores separados por &
             name_device, aux2.time, aux2.T1, aux2.P1, aux2.luz,
             aux2.G1, aux2.cor, aux2.pre, aux2.oct, aux2.Alarma);

    aux2.T1 = 0;
    aux2.P1 = 0;
    aux2.luz = 0;
    aux2.G1 = 0;
    aux2.cor = 0;
    aux2.pre = 0;
    aux2.oct = 0;
    aux2.Alarma = 0;

    Serial.print("Publish message: ");
    Serial.println(mqtt_payload);

    mqttClient.publish(MQTT_PUB, mqtt_payload);  // Publica en el topic
  } else {
    Serial.println("no hay valores nuevos");
  }
}

void fun_saca() {
  if (indice_saca != indice_entra) {  // Hay datos esperando
    aux2.time = datos_struct[indice_saca].time;
    aux2.T1 = datos_struct[indice_saca].T1;
    aux2.P1 = datos_struct[indice_saca].P1;
    aux2.luz = datos_struct[indice_saca].luz;
    aux2.G1 = datos_struct[indice_saca].G1;
    aux2.cor = datos_struct[indice_saca].cor;
    aux2.pre = datos_struct[indice_saca].pre;
    aux2.oct = datos_struct[indice_saca].oct;
    aux2.Alarma = datos_struct[indice_saca].Alarma;

    flag_vacio = 0;

    if (indice_saca >= (valor_max_struct - 1)) {  // Cola circular
      indice_saca = 0;
    } else {
      indice_saca++;
    }
    Serial.print("saco valores de la struct isaca:");
    Serial.println(indice_saca);
  } else {
    flag_vacio = 1;  // Cola vacía
  }
}

void fun_entra(void) {
  if (indice_entra >= valor_max_struct) {
    indice_entra = 0;  // Cola circular
  }

  Serial.print("> NTP Time:");
  timestamp = time(NULL);
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    Serial.println("Failed to obtain time");
    return;  // Sin hora no guarda nada
  }
  Serial.println(&timeinfo, "%A, %B %d %Y %H:%M:%S");

  datos_struct[indice_entra].time = timestamp;
  datos_struct[indice_entra].T1 = temperatura;
  datos_struct[indice_entra].P1 = presion;
  datos_struct[indice_entra].luz = luz;
  datos_struct[indice_entra].G1 = gas;
  datos_struct[indice_entra].cor = 0;  // Sin sensor de corriente
  datos_struct[indice_entra].pre = presencia;
  datos_struct[indice_entra].oct = movimiento;
  datos_struct[indice_entra].Alarma = alarma;

  indice_entra++;
  Serial.print("guardo valores en la struct ientra: ");
  Serial.println(indice_entra);
}

void leerSensores() {
  // Temperatura y presión (BMP280)
  if (bmpOk) {
    temperatura = bmp.readTemperature();
    presion = bmp.readPressure() / 100.0;  // Pa a hPa
  } else {
    temperatura = 0;
    presion = 0;
  }

  // Luz (0 a 99)
  if (LDR_ANALOGICO) {
    luz = constrain((analogRead(LDR_PIN) / 4095.0) * 100.0, 0.0, 99.0);
  } else {
    luz = digitalRead(LDR_PIN) ? 99 : 0;
  }

  // Gas (potenciómetro) de 0 a 99
  gas = constrain((analogRead(GAS_PIN) / 4095.0) * 100.0, 0.0, 99.0);

  // Radar de presencia
  if (radar.isConnected()) {
    presencia = radar.presenceDetected();
    movimiento = radar.movingTargetDetected();
  } else {
    presencia = false;
    movimiento = false;
  }

  // Alarma: gas alto, o botón 2 apretado (para probar)
  alarma = (gas >= UMBRAL_GAS) || (digitalRead(BTN2) == LOW);
}

void actualizarSalidas() {
  // LED verde: titila si el radar no responde, prendido si hay presencia
  if (!radar.isConnected()) {
    if (now - lastBlink >= 300) {
      lastBlink = now;
      estadoLed = !estadoLed;
      digitalWrite(LED_VERDE, estadoLed);
    }
  } else {
    digitalWrite(LED_VERDE, presencia);
  }

  // LED rojo y relé: se activan con la alarma de gas
  digitalWrite(LED_ROJO, alarma);
  digitalWrite(RELE, alarma);
}

void leerBotones() {
  static int b1Anterior = HIGH;
  int b1 = digitalRead(BTN1);

  // Botón 1: cambia de página (con antirrebote)
  if (b1 == LOW && b1Anterior == HIGH && (now - lastBoton > 200)) {
    lastBoton = now;
    pagina = (pagina + 1) % PAGINAS;
    lcd.clear();
  }
  b1Anterior = b1;
}

void mostrarLinea(int fila, const char* texto) {
  char buf[17];
  snprintf(buf, sizeof(buf), "%-16s", texto);  // Rellena con espacios hasta 16
  lcd.setCursor(0, fila);
  lcd.print(buf);
}

void actualizarPantalla() {
  char l0[24];
  char l1[24];
  if (pagina == 0) {  // Página 0: sensores
    snprintf(l0, sizeof(l0), "T:%.1fC P:%.0f", temperatura, presion);
    if (alarma) {
      snprintf(l1, sizeof(l1), "!ALARMA Gas:%.0f%%", gas);
    } else {
      snprintf(l1, sizeof(l1), "Luz:%.0f%% Gas:%.0f%%", luz, gas);
    }
  } else {  // Página 1: presencia y conexiones
    snprintf(l0, sizeof(l0), "Pres:%s Mov:%s", presencia ? "SI" : "NO", movimiento ? "SI" : "NO");
    snprintf(l1, sizeof(l1), "WiFi:%s MQTT:%s",
             WiFi.status() == WL_CONNECTED ? "OK" : "NO",
             mqttClient.connected() ? "OK" : "NO");
  }

  mostrarLinea(0, l0);
  mostrarLinea(1, l1);
}

void enviarAlerta(const char* sensor) {  // Manda "ALERTA!! Sensor x"
  if (WiFi.status() != WL_CONNECTED) return;
  bot.sendMessage(CHAT_ID, "ALERTA!! Sensor " + String(sensor), "");
}

// Avisa una sola vez cuando la alerta se activa (no spamea mientras dura)
void revisarAlertas() {
  if (now < 10000) return;  // Margen al arrancar para que el radar responda

  bool gasAl = alarma;                          // Gas >= umbral o botón 2 apretado (sirve para probar)
  bool bmpAl = !bmpOk;                          // BMP280 no responde
  bool radarAl = !radar.isConnected();          // Radar no responde
  bool presAl = ALERTA_PRESENCIA && presencia;  // Presencia (opcional)

  if (gasAl && !gasPrev) enviarAlerta("Gas");
  if (bmpAl && !bmpPrev) enviarAlerta("BMP280 (sin comunicacion)");
  if (radarAl && !radarPrev) enviarAlerta("Radar (sin comunicacion)");
  if (presAl && !presPrev) enviarAlerta("Radar (presencia detectada)");

  gasPrev = gasAl;
  bmpPrev = bmpAl;
  radarPrev = radarAl;
  presPrev = presAl;
}

void enviarDatos() {  // Responde con las lecturas actuales
  char buf[300];
  snprintf(buf, sizeof(buf),
           "Lecturas:\nTemperatura: %.1f C\nPresion: %.0f hPa\nLuz: %.0f%%\nGas: %.0f%%\n"
           "Presencia: %s\nMovimiento: %s\nAlarma: %s",
           temperatura, presion, luz, gas,
           presencia ? "SI" : "NO", movimiento ? "SI" : "NO", alarma ? "SI" : "NO");
  bot.sendMessage(CHAT_ID, buf, "");
}

void revisarTelegram() {  // Lee mensajes nuevos y responde a "datos"
  int n = bot.getUpdates(bot.last_message_received + 1);
  while (n) {
    for (int i = 0; i < n; i++) {
      if (bot.messages[i].chat_id != CHAT_ID) continue;  // Ignora a cualquier otro usuario
      String t = bot.messages[i].text;
      t.trim();
      t.toLowerCase();
      if (t == "datos") enviarDatos();
    }
    n = bot.getUpdates(bot.last_message_received + 1);
  }
}

void setup() {
  Serial.begin(115200);

  // Salidas
  pinMode(LED_ROJO, OUTPUT);
  pinMode(LED_VERDE, OUTPUT);
  pinMode(RELE, OUTPUT);
  digitalWrite(LED_ROJO, LOW);
  digitalWrite(LED_VERDE, LOW);
  digitalWrite(RELE, LOW);

  // Entradas
  pinMode(LDR_PIN, INPUT);
  pinMode(GAS_PIN, INPUT);
  pinMode(BTN1, INPUT_PULLUP);
  pinMode(BTN2, INPUT_PULLUP);
  pinMode(BTN3, INPUT_PULLUP);
  pinMode(BTN4, INPUT_PULLUP);  // GPIO 2: se usa el pull-up interno
  pinMode(BTN5, INPUT_PULLUP);

  // I2C y pantalla
  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.init();
  lcd.backlight();
  mostrarLinea(0, "Iniciando...");

  // BMP280 (si no responde, el programa sigue sin él)
  bmpOk = bmp.begin(0x76);
  if (!bmpOk) {
    bmpOk = bmp.begin(0x77);
  }
  if (bmpOk) {
    bmp.setSampling(Adafruit_BMP280::MODE_NORMAL,
                    Adafruit_BMP280::SAMPLING_X2,
                    Adafruit_BMP280::SAMPLING_X16,
                    Adafruit_BMP280::FILTER_X16,
                    Adafruit_BMP280::STANDBY_MS_500);
    Serial.println("BMP280 listo");
  } else {
    Serial.println("Error: no se encontro el BMP280 (se envian ceros)");
  }

  // Radar de presencia
  Serial2.begin(256000, SERIAL_8N1, RADAR_RX, RADAR_TX);
  if (radar.begin(Serial2)) {
    Serial.println("Radar LD2410 conectado");
  } else {
    Serial.println("Error: sin comunicacion con el radar (el LED verde titila)");
  }

  // WiFi, MQTT, Telegram y hora
  connectToWifi();

  espClient.setInsecure();  // MQTT: cifra sin verificar certificado
  tgClient.setInsecure();   // Telegram: igual
  mqttClient.setServer(MQTT_HOST, MQTT_PORT);

  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);  // Hora de Argentina

  lcd.clear();
}

void loop() {
  now = millis();

  radar.read();  // Hay que llamarlo todo el tiempo
  leerBotones();

  // Lectura local rápida: sensores, pantalla, LEDs y relé
  if (now - lastLocal >= 500) {
    lastLocal = now;
    leerSensores();
    actualizarPantalla();
  }
  actualizarSalidas();

  // WiFi y MQTT sin trabar el resto del programa
  if (WiFi.status() != WL_CONNECTED) {
    if (now - lastWifiTry > 10000) {
      lastWifiTry = now;
      Serial.println("Reconectando WiFi...");
      WiFi.disconnect();
      WiFi.begin(ssid, password);
    }
  } else if (!mqttClient.connected()) {
    if (now - lastMqttTry > 5000) {
      lastMqttTry = now;
      connectToMqtt();
    }
  } else {
    mqttClient.loop();
  }

  // Envío por MQTT (solo si hay conexión; si no, los datos esperan en la cola)
  if (now - lastMeasure1 > interval_envio && mqttClient.connected()) {
    lastMeasure1 = now;
    fun_envio_mqtt();
  }

  // Guardado de lecturas en la cola
  if (now - lastMeasure2 > interval_leeo) {
    lastMeasure2 = now;
    fun_entra();
  }

  // Telegram: alertas y comando "datos"
  if (now - lastBotCheck > interval_bot && WiFi.status() == WL_CONNECTED) {
    lastBotCheck = now;
    revisarAlertas();
    revisarTelegram();
  }

  // Resumen por serie cada 5 segundos
  if (now - lastDebug > 5000) {
    lastDebug = now;
    Serial.printf("T=%.1f P=%.0f luz=%.0f gas=%.0f pres=%d mov=%d alarma=%d\n",
                  temperatura, presion, luz, gas, presencia, movimiento, alarma);
  }
}
