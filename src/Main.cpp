#include <Arduino.h>
#include <math.h>
#include "esp_arduino_version.h"

/*************************************************************
  Blynk library is licensed under MIT license
 *************************************************************
  Projeto refatorado:
  - Rodando sistema operacional de tempo real FreeRTOS
  - No Core 0: as funções de I/O, RTC, Display, Modbus e Supervisor
  - No Core 1: a execução do BlynkEdgent, Wi-Fi e conexão com o Blynk Cloud
  - Logs otimizados com as funções nativas do esp_log

  - Comentada a linha 50 em Setings.h para ignorar o warning do LED não configurado
  - Comentada a linha 125 em Indicator.h para ignorar o warning do LED não configurado

  - >>> LEMBRETE: ajuste em BlynkEdgent.h/ConfigMode.h para manter markBlynkAlive atualizado nos loops de conexão e
                  o supervisor aceitar CONNECTING_NET / CONNECTING_CLOUD como atividade válida.
  #define WIFI_CLOUD_MAX_RETRIES        30    // 500 Maximum number of retries to connect to Blynk cloud 
  #define WIFI_NET_CONNECT_TIMEOUT      20000 // 50000 Maximum time to wait for WiFi connection (ms)
  #define WIFI_CLOUD_CONNECT_TIMEOUT    12000 // 50000 Maximum time to wait for Blynk cloud connection (ms)

   - >>> LEMBRETE:  Ajustes realizados para permitir reconexão automática do Blynk sem reiniciar o ESP em caso de falha de Wi-Fi ou do servidor.

        em ConfigMode.h, função enterConnectNet() (linha ~422), removido o contador de tentativas de conexão Wi-Fi
                     (else if (--connectNetRetries <= 0) -> MODE_ERROR). Antes, ao esgotar as tentativas o
                     enterError() reiniciava o ESP. Agora o estado permanece em CONNECTING_NET e tenta
                     reconectar por tempo indefinido, sem reiniciar o ESP por falha de Wi-Fi ou do servidor.

        em ConfigMode.h, ajuste do timeout do cliente Wi-Fi para evitar bloqueio na escrita TLS quando o servidor não responde.
                     linha 435 em ConfigMode.h adicionada a chamada _blynkWifiClient.setTimeout(6);
                     A biblioteca original Blynk passa milissegundos (6000) para WiFiClientSecure::setTimeout(), que espera segundos
                     (resultado: ~100 min). Isso mantinha a escrita TLS bloqueada quando o servidor deixava de responder (falha de internet).     

        em ConfigMode.h, linhas 482-485, comentada a linha que forçava o erro de conexão com o Blynk,
                     para permitir que o Blynk.run() faça a reconexão automaticamente por tempo indefinido.

- >>> LEMBRETE: Gravar configurações na memória não volátil (NVS) no primeiro boot:
                * valores dos ajustes de mínima, máxima e centro dos ajustes da valvula propocional
                * valores dos ajustes de mínima e máxima do controle de nivel
                * programação de agenda (intervalos de acionamento)

### MODOS DE OPERAÇÃO ###
Local     : não envia pulsos de acionamento para ligar ou desligar o motor, tudo é controlado pelo painel.

Manual app: comando de acionamento para ligar ou desligar o motor pelo aplicativo, salva o comando na memória,
            ao reinicar compara o estado físico, se divergirem, envia ligar ou desligar conforme o registro salvo na memória.

Agenda    : comando de acionamento para desligar o motor conforme o intervalo de hora definido na programação via aplicativo,
            ao reiniciar ou entrar no modo de agenda, espera leitura válida do hardware PFC e RTC,
            calcula o estado esperado e envia pulso ligar ou desligar conforme salvo na memória de agendamento, se houver divergência.

*** Ou seja, se estiver ligado não envia pulso para ligar novamente, e se estiver desligado não envia pulso para desligar novamente.

*** Se a leitura inicial do PCF falhar, o controle aguarda uma leitura válida.

### RELÉ 6 DURANTE ATUALIZAÇÃO OTA ###
    ** Desligado durante a atualização OTA para evitar que a válvula proporcional 
       ligada com o VCC em série nesse relé mude de posição.é

O relé 6 é ativo em nível baixo e utiliza o bit 5 do PCF8574 de saída.
Para desligá-lo durante a atualização, prepareOutputsForOTA() ativa a flag
otaInProgress, coloca o bit 5 em nível alto e grava a saída via writeOutputPLC().
Falhas de escrita no PCF são registradas no log.

Arquivos alterados fora de Main.cpp:
- include/BlynkEdgent.h: declaração de prepareOutputsForOTA().
- include/OTA.h: chamada da função após Update.begin() no OTA pelo Blynk.
- include/ConfigMode.h: chamada da função no início do upload pelo portal.

A TaskIOControl mantém o bit 5 em nível alto enquanto otaInProgress estiver
ativa, evitando que a sinalização normal do estado do motor volte a ligar o
relé durante o OTA. A flag é reinicializada quando o firmware reinicia.

Ao receber o comando OTA pelo Blynk, OTA.h linha 20 coloca "Atualização OTA em execução..." na fila
de logs antes da espera de dois segundos e da desconexão. A mensagem é apenas
informativa e sua entrega ao aplicativo não é garantida, pois
a fila pode estar cheia ou a conexão pode cair antes de a fila ser processada e descartar a mensagem.

Desliga Relé 4 colocando em nível lógico ALTO (1 = Desligado), conforme status de bloquearValvula (sensor de corrente)

Inverter o sensor de nível da boia do Levante

*************************************************************/

#ifdef CONFIG_JACUI                    // HW DE TESTE EM BANCADA
  // 1ª Opção: Jacuí
  uint8_t tempoStart          = 60;    // para dar tempo do wi-fi iniciar no roteador externo
  uint8_t calTemp             = 34;    // Ajuste de calibração da temperatura interna do ESP32 (diminuir sobe no app)
  uint8_t inputNivelSensorPin = 35;    // Leitura analógica no sensor de nível, GPIO36=IN1, GPIO39=IN2, GPIO34=IN3, GPIO35=IN4
  uint8_t voutValveMin        = 0;     // Valor mínimo de saída da válvula
  uint8_t voutValveMax        = 100;   // Valor máximo de saída da válvula
  float   setCorrente         = -1.0f; // 1.2 A - Corrente média (A) abaixo da qual o relé 4 é ligado e válvula é fechada
  const bool enable_phaseLossDetected = true; // Monitor de tensão Modbus, true usa o monitor JSY MK 333G, caso contrário ignora a perda de fase
  #define BLYNK_HEARTBEAT 10           // timeout de queda = 28s, ping ao servidor a cada 10s
  #define BLYNK_TEMPLATE_ID            "TMPL2WSHP95Ku"
  #define BLYNK_TEMPLATE_NAME          "Jacui KC V2"

#elif defined(CONFIG_LEVANTE)          // HW LEVANTE EM USO - instalação em 25.10.2026
  // 2ª Opção: Levante
  uint8_t tempoStart          = 60;    // para dar tempo do wi-fi iniciar no roteador externo
  uint8_t calTemp             = 30;    // Ajuste de calibração da temperatura interna do ESP32
  uint8_t inputNivelSensorPin = 36;    // Leitura analógica no sensor de nível, GPIO36=IN1, GPIO39=IN2, GPIO34=IN3, GPIO35=IN4
  uint8_t voutValveMin        = 100;   // Valor mínimo de saída da válvula (invertida a leitura do sensor boia)
  uint8_t voutValveMax        = 0;     // Valor máximo de saída da válvula, ver linha 2081
  float   setCorrente         = 30.0f; // Corrente média (A) abaixo da qual o relé 4 é ligado e válvula é fechada
  const bool enable_phaseLossDetected = true; // Monitor de tensão Modbus, true usa o monitor JSY MK 333G, caso contrário ignora a perda de fase
  #define BLYNK_HEARTBEAT 10           // timeout de queda = 28s, ping ao servidor a cada 10s
  #define BLYNK_TEMPLATE_ID            "TMPL21lPiXGc6"
  #define BLYNK_TEMPLATE_NAME          "Bomba Levante KC"

#elif defined(CONFIG_COQUEIRO)         // HW COQUEIRO EM USO - instalação em 26.10.2026
  // 3ª Opção: Coqueiro
  uint8_t tempoStart          = 60;    // para dar tempo do wi-fi iniciar no roteador externo
  uint8_t calTemp             = 15;    // Ajuste de calibração da temperatura interna do ESP32
  uint8_t inputNivelSensorPin = 35;    // Leitura analógica no sensor de nível, GPIO36=IN1, GPIO39=IN2, GPIO34=IN3, GPIO35=IN4
  uint8_t voutValveMin        = 0;     // Valor mínimo de saída da válvula
  uint8_t voutValveMax        = 100;   // Valor máximo de saída da válvula
  float   setCorrente         = 20.0f; // Corrente média (A) abaixo da qual o relé 4 é ligado e válvula é fechada
  const bool enable_phaseLossDetected = true; // Monitor de tensão Modbus, true usa o monitor JSY MK 333G, caso contrário ignora a perda de fase
  #define BLYNK_HEARTBEAT 10           // timeout de queda = 28s, ping ao servidor a cada 10s
  #define BLYNK_TEMPLATE_ID            "TMPL24-0ulxu"
  #define BLYNK_TEMPLATE_NAME          "Bomba Coqueiro"

#elif defined(CONFIG_TESTE)            // HW TESTE EM USO - instalação em 09.12.2026
  // 4ª Opção: Teste
  uint8_t tempoStart          = 6;    // para dar tempo do wi-fi iniciar no roteador externo
  uint8_t calTemp             = 30;    // Ajuste de calibração da temperatura interna do ESP32
  uint8_t inputNivelSensorPin = 35;    // Leitura analógica no sensor de nível, GPIO36=IN1, GPIO39=IN2, GPIO34=IN3, GPIO35=IN4
  uint8_t voutValveMin        = 0;     // Valor mínimo de saída da válvula
  uint8_t voutValveMax        = 100;   // Valor máximo de saída da válvula
  float   setCorrente         = 0.02f; // Corrente média (A) abaixo da qual o relé 4 é ligado e válvula é fechada
  const bool enable_phaseLossDetected = true; // Monitor de tensão Modbus, true usa o monitor JSY MK 333G, caso contrário ignora a perda de fase

  #define BLYNK_HEARTBEAT 10           // timeout de queda = 28s, ping ao servidor a cada 10s

  // sem  BLYNK_HEARTBEAT definido     // timeout de queda = 58s, ping ao servidor a cada 40s
  // padrão: BLYNK_HEARTBEAT = 40s
  //         BLYNK_TIMEOUT_MS = 6000 ms
  // cálculo do timeout de queda = 1000 × BLYNK_HEARTBEAT + BLYNK_TIMEOUT_MS × 3  
  // definido em 10 deixa a reação e a indicação no display mais rápidas

  //#define BLYNK_PRINT Serial
  //#define APP_DEBUG                    // Ativa mensagens de debug detalhadas do Blynk
  //#define BLYNK_DEBUG_ALL              // Diagnóstico: mostra "Waiting:" / "Cmd skipped:" do sendCmd

  //#define BLYNK_TEMPLATE_ID            "TMPL2gukxx3FZ".      // ramos.gladimir@gmail.com
  //#define BLYNK_TEMPLATE_NAME          "PUMP KC V2 TESTE"

  #define BLYNK_TEMPLATE_ID              "TMPL2P11cGBsI" // rmtech
  #define BLYNK_TEMPLATE_NAME            "LAB KC"

#else
  // Caso você esqueça de selecionar um ambiente válido
  #error "Por favor, selecione um ambiente de compilação valido no arquivo PlatformIO.ini!"

#endif

#define BLYNK_FIRMWARE_VERSION "0.3.2"

#define USE_ESP32_DEV_MODULE
#define HEARTBEAT_PIN 23  

#include <WiFi.h>
#include "time.h"
#include "BlynkEdgent.h"
#include "HardwareSerial.h"
#include "SPI.h"
#include "RTClib.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "Wire.h"
#include <Preferences.h>
#include "ModbusClientRTU.h"
#include "soc/rtc_wdt.h"
#include "esp_log.h"
#include "driver/rmt.h"
#include <stdarg.h>
#include <string.h>
#include "AgendaPulseRetry.h"
#include "FloatLevelDelay.h"
#include "PhaseLossDebounce.h"
#include "PhaseVoltageMonitor.h"
#include "PhaseAgendaRestore.h"

// =====================================================
// TAGs esp_log
// =====================================================

static const char *TAG_MAIN       = "MAIN";
static const char *TAG_BLYNK      = "BLYNK";
static const char *TAG_IO         = "IO";
static const char *TAG_RTC        = "RTC";
static const char *TAG_DISPLAY    = "DISPLAY";
static const char *TAG_MODBUS     = "MODBUS";
static const char *TAG_WDT        = "WDT";
static const char *TAG_NVS        = "NVS";
static const char *TAG_I2C        = "I2C";
static const char *TAG_SUPERVISOR = "SUPERVISOR";

// ajusta a formatação do log de início de task para alinhar as colunas pelo | no log
// O cálculo do espaçamento leva em consideração o tamanho da string "Task iniciada", o nome da task e o TAG utilizado.
#define LOG_TASK_START(TAG) \
  ESP_LOGI(TAG, "%-*s | core=%d |   task=%s", \
           (int)(sizeof("Task iniciada") - 1 + sizeof("TaskSupervisor") - 1 + \
                 sizeof("SUPERVISOR") - 1) - (int)strlen(__FUNCTION__) - (int)strlen(TAG), \
           "Task iniciada", xPortGetCoreID(), pcTaskGetName(NULL))

#define LOG_HEAP(TAG) \
  ESP_LOGI(TAG, "Memória RAM livre: %lu bytes", (unsigned long)ESP.getFreeHeap()) // Heap livre no ESP32 é a quantidade de memória RAM disponível e dinâmica. 
                                                                                  // O ESP32 possui cerca de 520 KB de SRAM

// =====================================================
// Hardware
// =====================================================

#define I2C_SCL 15
#define I2C_SDA 4
#define DAC_OUTPUT_PIN 26

#define PCF_INPUT_ADDR   0x22
#define PCF_OUTPUT_ADDR  0x24
#define OLED_ADDR        0x3C


/*Faixa prática recomendada para o tempo de timeout do WDT (Watchdog Timer):
    Mais agressivo: 8000 a 10000 ms.
    Equilibrado: 12000 a 15000 ms.
    Conservador: 20000 ms.
*/
#define WDT_TIMEOUT       16000UL // 2 minutos = 120.000 ms (UL)
#define HEARTBEAT_PULSE_US 20000U // 20ms
#define HEARTBEAT_RMT_CHANNEL RMT_CHANNEL_0

Adafruit_SSD1306 display(128, 64, &Wire, -1);
RTC_DS1307 RTC;
Preferences preferences;

// Instanciação do cliente eModbus associado à Serial1
ModbusClientRTU mbClient(Serial1);

unsigned char output_PLC = 0b11111111;
volatile bool otaInProgress = false;

// =====================================================
// NTP
// =====================================================

const char* ntpServer = "br.pool.ntp.org";
const long  gmtOffset_sec = -10800;
const int   daylightOffset_sec = 0;

// =====================================================
// Sensor interno temperatura ESP32
// =====================================================

#ifdef __cplusplus
extern "C" {
#endif
uint8_t temprature_sens_read();
#ifdef __cplusplus
}
#endif

// =====================================================
// FreeRTOS
// =====================================================

TaskHandle_t taskBlynkHandle      = NULL;
TaskHandle_t taskIOHandle         = NULL;
TaskHandle_t taskRTCHandle        = NULL;
TaskHandle_t taskDisplayHandle    = NULL;
TaskHandle_t taskModbusHandle     = NULL;
TaskHandle_t taskSupervisorHandle = NULL;

// Tamanho de pilha para cada tarefa (em bytes)
#define STACK_BLYNK        8192
#define STACK_IO_CONTROL   4096
#define STACK_RTC          4096                    //2048 - CRASH RESET - Guru Meditation Error: Core  0 panic'ed (Unhandled debug exception)
#define STACK_DISPLAY      4096
#define STACK_MODBUS       4096
#define STACK_SUPERVISOR   3072

SemaphoreHandle_t mtxI2C  = NULL;
SemaphoreHandle_t mtxData = NULL;

typedef struct {
  char text[128];
} LogMessage;

QueueHandle_t qLog = NULL;
static bool heartbeatRmtReady = false;

// =====================================================
// Estruturas de dados compartilhados
// =====================================================

struct SystemTimeData {
  int sec;
  int min;
  int hour;
  int day;
  int month;
  int year;
  int wdayBlynk;       // 1 segunda ... 7 domingo
  uint32_t secDay;
  char rtcText[64];
};

struct InputData {
  uint8_t raw;
  bool motorStatus;    // true = motor desligado
  bool modoLocal;      // true = modo local
  bool phaseLossExtern; // true = falta de fase no quadro
};

struct ScheduleData {
  uint32_t horaLigaSec;
  uint32_t horaDesligaSec;
  int remotoOuAgenda;  // 0 manual APP, 1 agenda
  char diasSemana[32]; // Exemplo Blynk: "1,2,3"
};

struct CommandData {
  bool forcaLiga;
  bool forcaDesliga;
  bool requestSetRTC;
  bool requestRestart;
  int rele5;
  uint32_t operatorRevision;
};

struct ModbusData {
  float vR;
  float vS;
  float vT;

  float iR;
  float iS;
  float iT;

  float pR;
  float pS;
  float pT;

  uint16_t status;
  bool phaseLossDetected;
};

struct RuntimeData {
  long rssi;
  bool wifiConnected;
  int temp;
  uint32_t counterRST;
  uint32_t blynkState;
  char blynkStateText[24];
  char modoText[16];
  bool sendResetLog;
  int nivelMedido;
  bool rtcError;  // Sinaliza erro crítico do RTC
};

SystemTimeData gTime;
InputData      gInputs;
ScheduleData   gSchedule;
CommandData    gCmd;
ModbusData     gModbus;
RuntimeData    gRun;

bool ultimoComandoMotorOff = true;
bool bloqueadoPorNivelLastReconcile = false;

int cicloON  = 0;
int cicloOFF = 0;

uint32_t lastAliveBlynk   = 0;
uint32_t lastAliveRTC     = 0;
uint32_t lastAliveModbus  = 0;
uint32_t lastAliveDisplay = 0;
uint32_t lastAliveIO      = 0;

struct AliveSnapshot {
  uint32_t blynk;
  uint32_t rtc;
  uint32_t modbus;
  uint32_t display;
  uint32_t io;
};

portMUX_TYPE mtxAlive = portMUX_INITIALIZER_UNLOCKED;

static inline void markAlive(uint32_t &marker, uint32_t nowMs) {
  portENTER_CRITICAL(&mtxAlive);
  marker = nowMs;
  portEXIT_CRITICAL(&mtxAlive);
}

void markBlynkAlive() {
  markAlive(lastAliveBlynk, millis());
}

static bool gBlynkOnline = false;

void setBlynkOnline(bool online) {
  portENTER_CRITICAL(&mtxAlive);
  gBlynkOnline = online;
  portEXIT_CRITICAL(&mtxAlive);
}

static inline bool getBlynkOnline() {
  portENTER_CRITICAL(&mtxAlive);
  bool online = gBlynkOnline;
  portEXIT_CRITICAL(&mtxAlive);
  return online;
}

static inline AliveSnapshot getAliveSnapshot() {
  AliveSnapshot snap;
  portENTER_CRITICAL(&mtxAlive);
  snap.blynk = lastAliveBlynk;
  snap.rtc = lastAliveRTC;
  snap.modbus = lastAliveModbus;
  snap.display = lastAliveDisplay;
  snap.io = lastAliveIO;
  portEXIT_CRITICAL(&mtxAlive);
  return snap;
}

// Variáveis globais para armazenar o tempo gasto (em microssegundos)
volatile uint32_t tempoTaskBlynk   = 0;
volatile uint32_t tempoTaskRTC     = 0;
volatile uint32_t tempoTaskModbus  = 0;
volatile uint32_t tempoTaskDisplay = 0;
volatile uint32_t tempoTaskIO      = 0;
volatile bool gForceRtcWdtReset    = false;

// Variaveis globais para controle da valvula
bool manualValve    = false;
int minValve        = 0;
int maxValve        = 100;
int adjValve        = 127;
int VoutValve       = 0;
// Variaveis globais para controle do motor em função do nivelMedido pelo sensor de nível
bool Float_Level_CNTRL_Status_ON_OFF = false;
uint8_t Float_Level_MIN = 0;
uint8_t Float_Level_MAX = 100;

// Variáveis globais de controle de calibração dinâmica do sensor de nível
int gSensorMin   = 0;
int gSensorMax   = 4095;
bool gCalibrando = false;

enum PulseType {
  PULSE_NONE,
  PULSE_LIGA,
  PULSE_DESLIGA
};

enum PulseStep {
  PULSE_IDLE,
  PULSE_VALIDATING,
  PULSE_ACTIVE
};

struct PulseController {
  PulseType type;
  PulseStep step;
  TickType_t startedAt;
  TickType_t pulseAt;
  char reason[24];
  bool appCommand;
  bool floatLevelCommand;
  bool agendaLiga;
  bool agendaDesliga;
  bool agendaRetry;
  bool phaseStopCommand;
  bool releaseErrorReported;
  PulseType pendingType;
  char pendingReason[24];
  bool pendingAppCommand;
  bool pendingAgendaLiga;
  bool pendingAgendaDesliga;
  bool pendingPhaseStopCommand;
};

PulseController gPulseCtrl = {};
AgendaPulseRetry gAgendaPulseRetry;
AgendaPulseRetry gAgendaDesligaRetry;

static void startPulseNow(PulseType type, const char *motivo, bool appCommand,
                          bool agendaLiga, bool agendaRetry, bool agendaDesliga = false,
                          bool phaseStopCommand = false) {
  gPulseCtrl.type = type;
  gPulseCtrl.step = PULSE_VALIDATING;
  gPulseCtrl.startedAt = xTaskGetTickCount();
  gPulseCtrl.pulseAt = 0;
  gPulseCtrl.appCommand = appCommand;
  gPulseCtrl.floatLevelCommand = false;
  gPulseCtrl.agendaLiga = agendaLiga;
  gPulseCtrl.agendaDesliga = agendaDesliga;
  gPulseCtrl.agendaRetry = agendaRetry;
  gPulseCtrl.phaseStopCommand = phaseStopCommand;
  gPulseCtrl.releaseErrorReported = false;
  strncpy(gPulseCtrl.reason, (motivo && motivo[0] != '\0') ? motivo : "local", sizeof(gPulseCtrl.reason) - 1);
  gPulseCtrl.reason[sizeof(gPulseCtrl.reason) - 1] = '\0';

  ESP_LOGI(TAG_IO,
           "Pulso %s solicitado. Motivo=%s",
           (type == PULSE_LIGA) ? "LIGAR" : "DESLIGAR",
           gPulseCtrl.reason);
}

static void tryStartPendingPulse() {
  if (gPulseCtrl.step != PULSE_IDLE || gPulseCtrl.pendingType == PULSE_NONE) {
    return;
  }

  PulseType nextType = gPulseCtrl.pendingType;
  bool nextAppCommand = gPulseCtrl.pendingAppCommand;
  bool nextAgendaLiga = gPulseCtrl.pendingAgendaLiga;
  bool nextAgendaDesliga = gPulseCtrl.pendingAgendaDesliga;
  bool nextPhaseStopCommand = gPulseCtrl.pendingPhaseStopCommand;
  char nextReason[24];
  strncpy(nextReason, gPulseCtrl.pendingReason, sizeof(nextReason) - 1);
  nextReason[sizeof(nextReason) - 1] = '\0';

  gPulseCtrl.pendingType = PULSE_NONE;
  gPulseCtrl.pendingReason[0] = '\0';
  gPulseCtrl.pendingAppCommand = false;
  gPulseCtrl.pendingAgendaLiga = false;
  gPulseCtrl.pendingAgendaDesliga = false;
  gPulseCtrl.pendingPhaseStopCommand = false;

  ESP_LOGI(TAG_IO,
           "Executando pulso pendente: %s (%s)",
           (nextType == PULSE_LIGA) ? "LIGAR" : "DESLIGAR",
           nextReason);
  startPulseNow(nextType, nextReason, nextAppCommand, nextAgendaLiga, false, nextAgendaDesliga,
                nextPhaseStopCommand);
}

static void scheduleAgendaLigaRetry() {
  if (!gAgendaPulseRetry.active()) {
    gAgendaPulseRetry.begin(millis());
    ESP_LOGW(TAG_IO, "LIGAR da agenda falhou; novas tentativas por ate 10 minutos");
  }
}

static void scheduleAgendaDesligaRetry() {
  if (!gAgendaDesligaRetry.active()) {
    gAgendaDesligaRetry.begin(millis());
    ESP_LOGW(TAG_IO, "DESLIGAR da agenda falhou; novas tentativas por ate 10 minutos");
  }
}

static void scheduleAgendaRetryIfNeeded(bool agendaLiga, bool agendaDesliga) {
  if (agendaLiga) {
    scheduleAgendaLigaRetry();
  } else if (agendaDesliga) {
    scheduleAgendaDesligaRetry();
  }
}

static bool requestPulse(PulseType type, const char *motivo, bool appCommand,
                         bool agendaLiga = false, bool agendaRetry = false,
                         bool agendaDesliga = false, bool phaseStopCommand = false) {
  if (type == PULSE_NONE) {
    return false;
  }

  if (gPulseCtrl.step != PULSE_IDLE) {
    if (gPulseCtrl.pendingType == PULSE_NONE) {
      gPulseCtrl.pendingType = type;
      gPulseCtrl.pendingAppCommand = appCommand;
      gPulseCtrl.pendingAgendaLiga = agendaLiga;
      gPulseCtrl.pendingAgendaDesliga = agendaDesliga;
      gPulseCtrl.pendingPhaseStopCommand = phaseStopCommand;
      strncpy(gPulseCtrl.pendingReason,
              (motivo && motivo[0] != '\0') ? motivo : "local",
              sizeof(gPulseCtrl.pendingReason) - 1);
      gPulseCtrl.pendingReason[sizeof(gPulseCtrl.pendingReason) - 1] = '\0';

      ESP_LOGW(TAG_IO,
               "Pulso enfileirado: controlador ocupado (%s). Pendente=%s",
               gPulseCtrl.reason,
               (type == PULSE_LIGA) ? "LIGAR" : "DESLIGAR");
      return true;
    }

    ESP_LOGW(TAG_IO,
             "Pulso ignorado: fila pendente cheia. Atual=%s Pendente=%s Novo=%s",
             gPulseCtrl.reason,
             (gPulseCtrl.pendingType == PULSE_LIGA) ? "LIGAR" : "DESLIGAR",
             (type == PULSE_LIGA) ? "LIGAR" : "DESLIGAR");
    scheduleAgendaRetryIfNeeded(agendaLiga, agendaDesliga);
    return false;
  }

  startPulseNow(type, motivo, appCommand, agendaLiga, agendaRetry, agendaDesliga, phaseStopCommand);
  return true;
}

// =====================================================
// Protótipos
// =====================================================

void TaskBlynk(void *pv);
void TaskSupervisor(void *pv);
void TaskRTC(void *pv);
void TaskModbus(void *pv);
void TaskDisplay(void *pv);
void TaskIOControl(void *pv);

void initRtcWdt();
void failMSG(String HW_status);
void initHeartbeatRmt();
void sendHeartbeatPulse();

bool writeOutputPLC();
void pulseLiga(const char *motivo, bool appCommand = false);
void pulseDesliga(const char *motivo, bool appCommand = false);
void processPulseController(bool entradasValidas);
void FloatLevelSensorControl(int nivelMedido, bool motorDesligado,
                             uint8_t nivelMin, uint8_t nivelMax,
                             bool nivelMinConfirmado, bool nivelMaxConfirmado,
                             PulseType &ultimoPulsoNivel);

void queueLogf(const char *fmt, ...);
bool setRTCFromNTP();

void loadCounterAndMotorState(bool &memMotorState);
void loadSettingsFromNVS();
void saveScheduleToNVS();
void saveModoToNVS();
void saveValveToNVS();
void loadValveFromNVS();
void saveFloatLevelControlToNVS(bool ativo);

const char *resetReasonName(esp_reset_reason_t r);
void updateBlynkStateText(uint32_t state, char *buffer, size_t len);
int outputValve(int nivelRaw, int nivelEscalonado, bool forcarZero = false);
void aplicarModoValvulaManual(bool ativo);
void iniciarCalibracaoNivel();
void finalizarCalibracaoNivel();

void travarRelogio();
void destravarRelogio();

// =====================================================
// Blynk callbacks
// =====================================================

// Enumeração para identificar os botões controlados
enum TipoBotao {
  BTN_VALVE_MANUAL,
  BTN_CALIBRA,
  BTN_MANUAL,
  BTN_AGENDA,
  BTN_RESET,
  BTN_LIGA,
  BTN_DESLIGA,
  BTN_Float_Level_CMD_ON,
  BTN_Float_Level_CMD_OFF,
  BTN_COUNT
};

// Estrutura para gerenciar o temporizador de cada botão
struct ControleBotao {
    uint8_t virtualPin;
    unsigned long tempoInicio;
    bool aguardando;
    int valorAtual;
};

// Inicializa a matriz com os pinos virtuais correspondentes
ControleBotao botoes[BTN_COUNT] = {
  {22, 0, false, 0}, // BTN_VALVE_MANUAL
  {26, 0, false, 0}, // BTN_CALIBRA
  {27, 0, false, 0}, // BTN_MANUAL
  {28, 0, false, 0}, // BTN_AGENDA
  {39, 0, false, 0}, // BTN_RESET
  {41, 0, false, 0}, // BTN_LIGA
  {42, 0, false, 0}, // BTN_DESLIGA
  {15, 0, false, 0}, // BTN_Float_Level_CMD_ON
  {16, 0, false, 0}  // BTN_Float_Level_CMD_OFF
};

// Função auxiliar para iniciar a contagem do botão
void gerenciarCallbackBotao(TipoBotao tipo, int valor) {
  if (botoes[tipo].valorAtual == valor) {
    return;
  }

  botoes[tipo].valorAtual = valor;
  botoes[tipo].tempoInicio = millis();
  botoes[tipo].aguardando = true;
  //queueLogf("Botao V%d mudou para %d. Aguardando 5 segundos para confirmar...", botoes[tipo].virtualPin, valor);
}

void aplicarModoValvulaManual(bool ativo) {
  bool estadoAtualizado = false;
  bool estadoMudou = false;

  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
    bool manualValveAnterior = manualValve;
    manualValve = ativo;
    estadoAtualizado = true;
    estadoMudou = (manualValveAnterior != manualValve);
    xSemaphoreGive(mtxData);
  }

  if (estadoAtualizado) {
    saveValveToNVS();
  }

  if (estadoMudou) {
    queueLogf(ativo ? "Valvula em MANUAL" : "Valvula em AUTO");
  }

  // Em MANUAL, habilita ajustes V23/V24/V25. Em AUTO, bloqueia ajustes no app.
  Blynk.setProperty(V23, "isDisabled", ativo ? "false" : "true");
  Blynk.setProperty(V24, "isDisabled", ativo ? "false" : "true");
  Blynk.setProperty(V25, "isDisabled", ativo ? "false" : "true");

  if (ativo) {
    Blynk.syncVirtual(V23, V24, V25);
  }
}

void iniciarCalibracaoNivel() {
  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
    gSensorMin = 4095;
    gSensorMax = 0;
    gCalibrando = true;
    xSemaphoreGive(mtxData);
  }

  queueLogf("Mova o sensor entre os extremos!");
}

void finalizarCalibracaoNivel() {
  int minSalvar = 0;
  int maxSalvar = 4095;
  bool limitesValidos = true;

  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
    gCalibrando = false;

    if (gSensorMin >= gSensorMax) {
      gSensorMin = 0;
      gSensorMax = 4095;
      limitesValidos = false;
    }

    minSalvar = gSensorMin;
    maxSalvar = gSensorMax;
    xSemaphoreGive(mtxData);
  }

  if (limitesValidos) {
    preferences.begin("my-app", false);
    preferences.putInt("sensorMin", minSalvar);
    preferences.putInt("sensorMax", maxSalvar);
    preferences.end();

    queueLogf("Calibracao ok, limites salvos.   Min: %d | Max: %d", minSalvar, maxSalvar);
  } else {
    queueLogf("Cal. falha! Revertido para 0 a 4095");
  }
}

// Callback do botão da valvula manual (V22) com confirmação por tempo.
BLYNK_WRITE(V22) { gerenciarCallbackBotao(BTN_VALVE_MANUAL, param.asInt()); }

BLYNK_WRITE(V23) {
  bool podeCalibrar = false;
  int valor = param.asInt();

  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
    podeCalibrar = manualValve;
    if (podeCalibrar) {
      minValve = valor;
    }
    xSemaphoreGive(mtxData);
  }

  if (podeCalibrar) {
    saveValveToNVS();
    Blynk.virtualWrite(V19, minValve);
  }
}
// ajuste Manual da valvula proporcional (0-100%) via APP Blynk, enquanto o botão V22 estiver pressionado
BLYNK_WRITE(V24) {
  bool podeCalibrar = false;
  int valor = param.asInt();

  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
    podeCalibrar = manualValve;
    if (podeCalibrar) {
      adjValve = valor;
    }
    xSemaphoreGive(mtxData);
  }

  if (podeCalibrar) {
    saveValveToNVS();
  }
}

BLYNK_WRITE(V25) {
  bool podeCalibrar = false;
  int valor = param.asInt();

  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
    podeCalibrar = manualValve;
    if (podeCalibrar) {
      maxValve = valor;
    }
    xSemaphoreGive(mtxData);
  }

  if (podeCalibrar) {
    saveValveToNVS();
    Blynk.virtualWrite(V20, maxValve);
  }
}

// Callback do botão de calibracao (V26) com confirmação por tempo.
BLYNK_WRITE(V26) { gerenciarCallbackBotao(BTN_CALIBRA, param.asInt()); }

//int BotaoRESET = 0; // Mantido caso use em outro local do escopo

BLYNK_WRITE(V27) { gerenciarCallbackBotao(BTN_MANUAL, param.asInt()); }
BLYNK_WRITE(V28) { gerenciarCallbackBotao(BTN_AGENDA, param.asInt()); }
BLYNK_WRITE(V39) { 
    //BotaoRESET = param.asInt();
    gerenciarCallbackBotao(BTN_RESET, param.asInt()); 
}
BLYNK_WRITE(V41) { gerenciarCallbackBotao(BTN_LIGA, param.asInt()); }
BLYNK_WRITE(V42) { gerenciarCallbackBotao(BTN_DESLIGA, param.asInt()); }
BLYNK_WRITE(V15) { gerenciarCallbackBotao(BTN_Float_Level_CMD_ON, param.asInt()); }
BLYNK_WRITE(V16) { gerenciarCallbackBotao(BTN_Float_Level_CMD_OFF, param.asInt()); }

BLYNK_WRITE(V17) {
  int valor = param.asInt();
  if (valor < 0 || valor > UINT8_MAX) {
    ESP_LOGW(TAG_BLYNK, "Valor invalido recebido em V17: %d", valor);
    return;
  }

  uint8_t valorNivel = static_cast<uint8_t>(valor);
  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) != pdTRUE) {
    ESP_LOGW(TAG_BLYNK, "Timeout ao atualizar Float_Level_MIN");
    return;
  }
  Float_Level_MIN = valorNivel;
  xSemaphoreGive(mtxData);

  if (!preferences.begin("my-app", false)) {
    ESP_LOGE(TAG_NVS, "Falha ao abrir NVS para salvar Float_Level_MIN");
    return;
  }
  size_t bytesWritten = preferences.putUChar("floatLvlMin", valorNivel);
  preferences.end();

  if (bytesWritten != sizeof(valorNivel)) {
    ESP_LOGE(TAG_NVS, "Falha ao salvar Float_Level_MIN na NVS");
    return;
  }
  ESP_LOGI(TAG_NVS, "Float_Level_MIN salvo na NVS: %u", (unsigned)valorNivel);
}

BLYNK_WRITE(V18) {
  int valor = param.asInt();
  if (valor < 0 || valor > UINT8_MAX) {
    ESP_LOGW(TAG_BLYNK, "Valor invalido recebido em V18: %d", valor);
    return;
  }

  uint8_t valorNivel = static_cast<uint8_t>(valor);
  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) != pdTRUE) {
    ESP_LOGW(TAG_BLYNK, "Timeout ao atualizar Float_Level_MAX");
    return;
  }
  Float_Level_MAX = valorNivel;
  xSemaphoreGive(mtxData);

  if (!preferences.begin("my-app", false)) {
    ESP_LOGE(TAG_NVS, "Falha ao abrir NVS para salvar Float_Level_MAX");
    return;
  }
  size_t bytesWritten = preferences.putUChar("floatLvlMax", valorNivel);
  preferences.end();

  if (bytesWritten != sizeof(valorNivel)) {
    ESP_LOGE(TAG_NVS, "Falha ao salvar Float_Level_MAX na NVS");
    return;
  }
  ESP_LOGI(TAG_NVS, "Float_Level_MAX salvo na NVS: %u", (unsigned)valorNivel);
}


BLYNK_WRITE(V40)
{
  uint32_t ligaSec    = param[0].asInt();
  uint32_t desligaSec = param[1].asInt();
  String dias         = param[3].asStr();

  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(100)) == pdTRUE) {
    gSchedule.horaLigaSec    = ligaSec;
    gSchedule.horaDesligaSec = desligaSec;

    strncpy(gSchedule.diasSemana, dias.c_str(), sizeof(gSchedule.diasSemana) - 1);
    gSchedule.diasSemana[sizeof(gSchedule.diasSemana) - 1] = '\0';

    xSemaphoreGive(mtxData);
  }

  saveScheduleToNVS();
  // completa "Agenda APP recebida: liga=%lu desliga=%lu dias=%s",
  queueLogf("Agenda recebida do APP",
            (unsigned long)ligaSec,
            (unsigned long)desligaSec,
            dias.c_str());
}

BLYNK_WRITE(V55)
{
  int rele = param.asInt();

  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
    gCmd.rele5 = rele;
    xSemaphoreGive(mtxData);
  }

  queueLogf("Comando Rele 5: %s", rele == 1 ? "Ligado" : "Desligado");
}

// =====================================================
// Função de estatisticas DIAGNÓSTICO DE SAÚDE 
// =====================================================

void imprimirDiagnosticoSistema() {
    // 1. Calculos de Tempo e Memoria
    uint64_t uptime_us = esp_timer_get_time();
    uint32_t uptime_s  = (uint32_t)(uptime_us / 1000000ULL);
    uint32_t dias      = uptime_s / 86400;
    uint32_t horas     = (uptime_s % 86400) / 3600;
    uint32_t minutos   = (uptime_s % 3600) / 60;
    uint32_t segundos  = uptime_s % 60;

    uint32_t free_heap     = esp_get_free_heap_size();
    uint32_t min_free_heap = esp_get_minimum_free_heap_size();

    // 2. Cabecalho Principal
    Serial.println(F("\n===================================================="));
    Serial.println(F("            DIAGNOSTICO DE SAUDE DA CPU             "));
    Serial.println(F("===================================================="));

    // 3. Informacoes do Hardware
    Serial.println(F("--- HARDWARE ---"));
    Serial.printf(" Revision do Chip ESP32   : %d\n", ESP.getChipRevision());
    Serial.printf(" Frequencia da CPU        : %u MHz\n\n", getCpuFrequencyMhz());

    // 4. Tempo de Atividade Formatado
    Serial.println(F("--- SISTEMA ---"));
    Serial.printf(" Uptime (Tempo Ligado)    : %dd %02dh %02dm %02ds\n\n", dias, horas, minutos, segundos);

    // 5. Secao de Memoria RAM com Alertas Textuais
    Serial.println(F("--- MEMORIA RAM (HEAP) ---"));
    Serial.printf(" Memoria RAM Livre Atual  : %u bytes\n", free_heap);
    
    // Status textual baseado no historico minimo de RAM
    if (min_free_heap < 10000) {
        Serial.printf(" Menor RAM Historica      : %u bytes (CRITICO)\n", min_free_heap);
        Serial.println(F("\n[ALERTA] Memoria RAM perigosamente baixa! Risco de Crash."));
    } else if (min_free_heap < 25000) {
        Serial.printf(" Menor RAM Historica      : %u bytes (Atencao)\n", min_free_heap);
    } else {
        Serial.printf(" Menor RAM Historica      : %u bytes (Estavel)\n", min_free_heap);
    }
    Serial.println();

    // 6. Monitoramento de Tasks em Tabela ASCII Limpa
    Serial.println(F("+--------------------------------+------------------+"));
    Serial.println(F("| METRICAS DE MEMORIA POR TASK   | STACK DISPONIVEL |"));
    Serial.println(F("+--------------------------------+------------------+"));

    if (taskBlynkHandle != NULL)   Serial.printf("| TaskBlynk                      |  %6u Bytes    |\n", uxTaskGetStackHighWaterMark(taskBlynkHandle));
    if (taskIOHandle != NULL)      Serial.printf("| TaskIOControl                  |  %6u Bytes    |\n", uxTaskGetStackHighWaterMark(taskIOHandle));
    if (taskRTCHandle != NULL)     Serial.printf("| TaskRTC                        |  %6u Bytes    |\n", uxTaskGetStackHighWaterMark(taskRTCHandle));
    if (taskDisplayHandle != NULL) Serial.printf("| TaskDisplay                    |  %6u Bytes    |\n", uxTaskGetStackHighWaterMark(taskDisplayHandle));
    if (taskModbusHandle != NULL)  Serial.printf("| TaskModbus                     |  %6u Bytes    |\n", uxTaskGetStackHighWaterMark(taskModbusHandle));
    
    Serial.println(F("+--------------------------------+------------------+"));
}

// =====================================================
// Setup
// =====================================================

void initHeartbeatRmt() {
  rmt_config_t config = {};
  config.rmt_mode = RMT_MODE_TX;
  config.channel = HEARTBEAT_RMT_CHANNEL;
  config.gpio_num = (gpio_num_t)HEARTBEAT_PIN;
  config.mem_block_num = 1;
  config.clk_div = 80; // 1 tick = 1us
  config.tx_config.loop_en = false;
  config.tx_config.carrier_en = false;
  config.tx_config.idle_output_en = true;
  config.tx_config.idle_level = RMT_IDLE_LEVEL_LOW;

  esp_err_t err = rmt_config(&config);
  if (err != ESP_OK) {
    heartbeatRmtReady = false;
    ESP_LOGE(TAG_WDT, "Falha rmt_config no heartbeat: %s", esp_err_to_name(err));
    return;
  }

  err = rmt_driver_install(HEARTBEAT_RMT_CHANNEL, 0, 0);
  if (err != ESP_OK) {
    heartbeatRmtReady = false;
    ESP_LOGE(TAG_WDT, "Falha rmt_driver_install no heartbeat: %s", esp_err_to_name(err));
    return;
  }

  heartbeatRmtReady = true;
  ESP_LOGI(TAG_WDT, "Heartbeat via RMT inicializado no GPIO %d", HEARTBEAT_PIN);
}

void sendHeartbeatPulse() {
  if (!heartbeatRmtReady) {
    return;
  }

  rmt_item32_t pulse = {};
  pulse.level0 = 1;
  pulse.duration0 = HEARTBEAT_PULSE_US;
  pulse.level1 = 0;
  pulse.duration1 = 100;

  esp_err_t err = rmt_write_items(HEARTBEAT_RMT_CHANNEL, &pulse, 1, true);
  if (err != ESP_OK) {
    ESP_LOGW(TAG_WDT, "Falha ao enviar pulso heartbeat via RMT: %s", esp_err_to_name(err));
  }
}

void vTaskDisplayInit(void *pvParameters) {
  
  vTaskDelay(pdMS_TO_TICKS(100)); // tempo para o setup() configurar os perifericos
  //int           tempoStart = 6;   // para dar tempo do wi-fi iniciar no roteador externo
  uint32_t ultimoDisplayMs = 0;
  uint32_t ultimoCoracaoMs = 0;
  bool        exibeCoracao = false; // Controla se o coração aparece ou não

  while (tempoStart > 0) {
    // Mantem o DAC travado em 0 ou 127 durante toda a janela de inicializacao.
    //dacWrite(DAC_OUTPUT_PIN, 0); // 0 (válvula fechada), 127 (válvula aberta)
    // Desativa o DAC e força o pino a ir para o GND absoluto
    pinMode(DAC_OUTPUT_PIN, OUTPUT);
    digitalWrite(DAC_OUTPUT_PIN, LOW);

    // Bloqueia a tarefa por 500ms, liberando a CPU
    vTaskDelay(pdMS_TO_TICKS(500)); 

    // Gera pulso para Hardware Watchdog externo via RMT (20ms)
    sendHeartbeatPulse();

    // Atualiza o estado do pisca (ocorre a cada 500ms garantidos)
    exibeCoracao = !exibeCoracao;

    // A cada duas iterações de 500ms, decrementa 1 segundo do tempo de início
    static bool alternaSegundo = false;
    alternaSegundo = !alternaSegundo;

    if (alternaSegundo) {
        ESP_LOGI(TAG_MAIN, "Inicio em %d segundos", tempoStart);
        if (!gForceRtcWdtReset) {
          rtc_wdt_feed();
          ESP_LOGD(TAG_WDT, "Watchdog alimentado");
        }
        tempoStart--;
    }

    if (xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(200)) == pdTRUE) {
            display.clearDisplay();
            
            // Cabeçalho da Empresa
            display.setTextSize(2);
            display.setTextColor(SSD1306_WHITE);
            display.setCursor(33, 5);             // XX, YYY (64, 128)
            display.println("R&M");
            display.setTextSize(1);
            display.setCursor(30, 23);
            display.println("Company");

            // nome do BLYNK_TEMPLATE_NAME
            display.setCursor(5, 40);
            display.print("HW: ");
            display.println(BLYNK_TEMPLATE_NAME);
            
            // Informações de Diagnóstico
            display.setCursor(5, 55);
            display.print("RST:");
            display.println(gRun.counterRST);
            display.setCursor(70, 55);
            display.print("FW:");
            display.println(BLYNK_FIRMWARE_VERSION);

            // Contador de Inicialização
            display.setTextSize(2);
            display.setCursor(88, 16);
            display.print(tempoStart);

            /*
            if (exibeCoracao) {
            // Batida alta: Desenha o coração cheio na posição original
            display.setCursor(96, 0);
            display.write(3);                // desenha o coração cheio
            } else {
            // Batida baixa: Você pode deixar vazio ou desenhar um caractere menor 
            display.setCursor(96, 0);
            display.print(" ");
            }
            */
            
            display.display();
            xSemaphoreGive(mtxI2C);
          } else {
            ESP_LOGW(TAG_DISPLAY, "Timeout ao obter mutex I2C no display de inicializacao");
        }
  }
    //  Ao finalizar os 60 segundos, deleta a task para liberar memória
    //  remover o comentário abaixo se quiser que a task seja deletada 
    //vTaskDelete(NULL);
}

void setup() {
  // Mantem o DAC travado em 0 ou 127 durante toda a janela de inicializacao.
  //dacWrite(DAC_OUTPUT_PIN, 0); // 0 (válvula fechada), 127 (válvula aberta)
  // Desativa o DAC e força o pino a ir para o GND absoluto
  pinMode(DAC_OUTPUT_PIN, OUTPUT);
  digitalWrite(DAC_OUTPUT_PIN, LOW);

  Serial.begin(115200);
  delay(300);

  esp_log_level_set("*", ESP_LOG_INFO);
 
  // Imprime a versão do Arduino Core e SDK do ESP32
  #ifdef ESP_ARDUINO_VERSION_STR
   ESP_LOGI(TAG_MAIN, "ESP32 Arduino Core Version: %s", ESP_ARDUINO_VERSION_STR);
  #else
   ESP_LOGI(TAG_MAIN, "ESP32 Arduino Core Version: 2.x.x (ou inferior)");
  #endif
  ESP_LOGI(TAG_MAIN, "ESP32 SDK Version: %s", ESP.getSdkVersion());

  ESP_LOGI(TAG_MAIN, "Inicializando firmware %s", BLYNK_FIRMWARE_VERSION);
  ESP_LOGI(TAG_MAIN, "Setup rodando no core %d", xPortGetCoreID());
  ESP_LOGI(TAG_IO, "  DAC inicializado no GPIO %d com valor 0 (Válvula Proporcional fechada)", DAC_OUTPUT_PIN);

  initRtcWdt();

  // Criação dos recursos do FreeRTOS
  mtxI2C  = xSemaphoreCreateMutex();
  mtxData = xSemaphoreCreateMutex();
  qLog    = xQueueCreate(20, sizeof(LogMessage));

  if (!mtxI2C || !mtxData || !qLog) {
    ESP_LOGE(TAG_MAIN, "Falha ao criar mutex ou fila");
    while (1) { delay(1000); }
  }

  // Inicialização das estruturas de dados
  memset(&gTime, 0, sizeof(gTime));
  memset(&gInputs, 0, sizeof(gInputs));
  memset(&gSchedule, 0, sizeof(gSchedule));
  memset(&gCmd, 0, sizeof(gCmd));
  memset(&gModbus, 0, sizeof(gModbus));
  memset(&gRun, 0, sizeof(gRun));

  strncpy(gRun.blynkStateText, "START", sizeof(gRun.blynkStateText) - 1);
  strncpy(gRun.modoText, "START", sizeof(gRun.modoText) - 1);

  // Inicializa Barramento I2C
  Wire.begin(I2C_SDA, I2C_SCL);
  ESP_LOGI(TAG_I2C, "I2C iniciado SDA=%d SCL=%d", I2C_SDA, I2C_SCL);

  // Inicializa Display OLED
  if (xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(200)) == pdTRUE) {
    display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
    display.clearDisplay();
    display.display();
    xSemaphoreGive(mtxI2C);
  } else {
    ESP_LOGE(TAG_I2C, "Timeout no mutex I2C durante inicializacao do display");
    failMSG("TIMEOUT DISPLAY");
  }

  // Teste PCF8574 saída
  if (xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(200)) == pdTRUE) {
    Wire.beginTransmission(PCF_OUTPUT_ADDR);
    Wire.write(output_PLC);
    int errorCode_OUTPUT = Wire.endTransmission();
    xSemaphoreGive(mtxI2C);

    if (errorCode_OUTPUT != 0) {
      ESP_LOGE(TAG_I2C, "Falha no PCF8574 de saida. Endereco=0x%02X erro=%d", PCF_OUTPUT_ADDR, errorCode_OUTPUT);
      failMSG("FALHA OUTPUT");
    } else {
      ESP_LOGI(TAG_I2C, "PCF8574 saida OK. Endereco=0x%02X", PCF_OUTPUT_ADDR);
    }
  } else {
    ESP_LOGE(TAG_I2C, "Timeout no mutex I2C durante teste do PCF8574 de saida");
    failMSG("TIMEOUT OUTPUT");
  }
  delay(50);

  // Teste PCF8574 entrada
  if (xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(200)) == pdTRUE) {
    Wire.beginTransmission(PCF_INPUT_ADDR);
    int errorCode_INPUT = Wire.endTransmission();
    xSemaphoreGive(mtxI2C);

    if (errorCode_INPUT != 0) {
      ESP_LOGE(TAG_I2C, "Falha no PCF8574 de entrada. Endereco=0x%02X erro=%d", PCF_INPUT_ADDR, errorCode_INPUT);
      failMSG("FALHA INPUT");
    } else {
      ESP_LOGI(TAG_I2C, "PCF8574 entrada OK. Endereco=0x%02X", PCF_INPUT_ADDR);
    }
  } else {
    ESP_LOGE(TAG_I2C, "Timeout no mutex I2C durante teste do PCF8574 de entrada");
    failMSG("TIMEOUT INPUT");
  }
  delay(50);

  bool memMotorState = true;
  loadCounterAndMotorState(memMotorState);
  loadSettingsFromNVS();
  loadValveFromNVS();

  ESP_LOGI(TAG_NVS, "Quantidade de RESETs: %lu", (unsigned long)gRun.counterRST);
  esp_reset_reason_t reason = esp_reset_reason();
  ESP_LOGI(TAG_WDT, "Reset reason: %d - %s", reason, resetReasonName(reason));

  // =====================================================
  // Inicializa Hardware Watchdog (Heartbeat Pin)
  // =====================================================
  initHeartbeatRmt();
  
  // Gera 3 pulsos de confirmação (boot handshake)
  ESP_LOGI(TAG_WDT, "Iniciando Hardware Watchdog - Gerando pulsos de boot");
  for (int i = 0; i < 3; i++) {
    sendHeartbeatPulse();
    delay(200);
  }
  ESP_LOGI(TAG_WDT, "Hardware Watchdog iniciado  - Pulsos de boot OK");

  // --- NOVA LÓGICA DE TEMPORIZAÇÃO ASSÍNCRONA DE INICIALIZAÇÃO (60s) ---
  ESP_LOGI(TAG_MAIN, "Temporizando inicio do sistema");

  // Executa o display init de forma síncrona (bloqueando pelo tempoStart)
  vTaskDisplayInit(NULL);

// Inicializa RTC Externo
  // Define um timeout de 100 milissegundos em vez de esperar para sempre
  if (xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(100)) == pdTRUE) {
    bool rtcOk = RTC.begin();
    xSemaphoreGive(mtxI2C); // Libera o semáforo imediatamente após o uso
    
    if (!rtcOk) {
      ESP_LOGE(TAG_RTC, " Nao foi possivel encontrar o RTC DS1307");
      failMSG("FALHA RTC");
    } else {
      ESP_LOGI(TAG_RTC, " RTC DS1307 identificado com sucesso");
    }
  } 
  else {
    // TRATAMENTO DE ERRO: O que acontece se o dispositivo RTC não estiver ok e prender o I2C por mais de 100ms
    ESP_LOGE(TAG_RTC, "Timeout: Nao foi possivel obter o semaforo mtxI2C para inicializar o RTC");
    failMSG("TIMEOUT I2C");
  }

  // Inicializa Sincronismo NTP
  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
  ESP_LOGI(TAG_RTC, " NTP configurado. Servidor=%s GMT offset=%ld daylight=%d", ntpServer, gmtOffset_sec, daylightOffset_sec);

  // Inicializa setup de calibaração do sensor de nível (NVS)
  preferences.begin("my-app", false);
  int minCarregado = 0;
  int maxCarregado = 4095;

  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(100)) == pdTRUE) {
    gSensorMin = preferences.getInt("sensorMin", 0);
    gSensorMax = preferences.getInt("sensorMax", 4095);
    minCarregado = gSensorMin;
    maxCarregado = gSensorMax;
    xSemaphoreGive(mtxData);
  }
  preferences.end();
  
  // Setup da resolução do ADC para 9 bits (0 a 511) para reduzir o ruído e melhorar a estabilidade da leitura
  // O ESP32 opera com resolução de 12 bits (valores de 0 a 4095),pode-se usar valores entre 9 e 11 bits.
  analogReadResolution(9); // 9 bits = 0 a 511
  // Imprime os limites gravados de calibração do sensor de nível
  ESP_LOGI(TAG_MAIN, "Limites de calibracao carregados: Min=%d, Max=%d", minCarregado, maxCarregado);

  // Inicializa Serial Modbus/Hardware Secundário
  Serial1.begin(9600, SERIAL_8N1, 14, 27);

  // Se o Heap chegar a zero (falta de memória), o ESP32 vai reiniciar sozinho (Soft WDT ou Panic Core).
  LOG_HEAP(TAG_MAIN);
  ESP_LOGI(TAG_MAIN, "============================== SETUP CONCLUÍDO COM SUCESSO ==============================");

  vTaskDelay(pdMS_TO_TICKS(50)); // Dá tempo para a UART esvaziar o buffer

  // =====================================================
  // Criação e Inicialização das Tarefas do FreeRTOS
  // =====================================================
  
  // Tasks de Hardware/Controle: Rodam no Core 0 para não sofrerem interferência do Wi-Fi

  xTaskCreatePinnedToCore(TaskSupervisor, "TaskSupervisor", STACK_SUPERVISOR, NULL, 5, &taskSupervisorHandle, 0);
  xTaskCreatePinnedToCore(TaskRTC,        "TaskRTC",        STACK_RTC,        NULL, 4, &taskRTCHandle,        0);
  xTaskCreatePinnedToCore(TaskModbus,     "TaskModbus",     STACK_MODBUS,     NULL, 3, &taskModbusHandle,     0);
  xTaskCreatePinnedToCore(TaskDisplay,    "TaskDisplay",    STACK_DISPLAY,    NULL, 2, &taskDisplayHandle,    0);
  xTaskCreatePinnedToCore(TaskIOControl,  "TaskIOControl",  STACK_IO_CONTROL, NULL, 1, &taskIOHandle,         0);

  // Tasks de Comunicação: Rodam no Core 1 para não sofrerem interferência do Hardware
  xTaskCreatePinnedToCore(TaskBlynk,      "TaskBlynk",      STACK_BLYNK,      NULL, 3, &taskBlynkHandle,      1);

}

void loop()
{
  // Tarefa que mostra um diagnóstico de saude do ESP32 a cada 70 segundos, mas está comentada para não poluir o log
  /*
  static uint32_t temporizadorDiagnostico = 0;
  if (millis() - temporizadorDiagnostico > 70000) {
         temporizadorDiagnostico = millis();
         imprimirDiagnosticoSistema();
         }
  vTaskDelay(pdMS_TO_TICKS(100)); 
  */
  vTaskDelay(portMAX_DELAY); //coloca a tarefa do loop() em estado de bloqueio permanente 
}

// =====================================================
// Task Blynk - Core 1
// =====================================================

// Envia ao Blynk apenas valores alterados; reenvia tudo a cada 30 s para manter o app sincronizado.
// Reduz o tráfego e evita encher o buffer do socket quando a conexão com o servidor cai sem o ESP perceber.
#define BLYNK_VW_RESEND_MS 30000UL
static String   gVwCache[64];
static uint32_t gVwLastSent[64];

static void blynkWriteIfChanged(int pin, const String &s) {
  uint32_t now = millis();
  if (gVwLastSent[pin] != 0 && gVwCache[pin] == s && (now - gVwLastSent[pin]) < BLYNK_VW_RESEND_MS) return;
  gVwCache[pin] = s;
  gVwLastSent[pin] = now ? now : 1;
  Blynk.virtualWrite(pin, s);
}
static void blynkWriteIfChanged(int pin, float v)         { blynkWriteIfChanged(pin, String(v, 3)); }
static void blynkWriteIfChanged(int pin, const char *v)   { blynkWriteIfChanged(pin, String(v)); }
static void blynkWriteIfChanged(int pin, int v)           { blynkWriteIfChanged(pin, String(v)); }
static void blynkWriteIfChanged(int pin, long v)          { blynkWriteIfChanged(pin, String(v)); }
static void blynkWriteIfChanged(int pin, unsigned long v) { blynkWriteIfChanged(pin, String(v)); }
static void blynkWriteIfChanged(int pin, uint32_t v)      { blynkWriteIfChanged(pin, String((unsigned long)v)); }
static void blynkInvalidateCache() { memset(gVwLastSent, 0, sizeof(gVwLastSent)); }

static void atualizarPropriedadesNivel(bool ativo) {
  Blynk.setProperty(V17, "isDisabled", ativo ? "true" : "false");
  Blynk.setProperty(V18, "isDisabled", ativo ? "true" : "false");
}

void TaskBlynk(void *pv)
{
  LOG_TASK_START(TAG_BLYNK);

  BlynkEdgent.begin();

  uint32_t lastSendFast = 0;
  uint32_t lastSendSlow = 0;

  LogMessage logMsg;

  for (;;) {
    BlynkEdgent.run();
    markBlynkAlive();
    bool conectado = Blynk.connected();
    setBlynkOnline(conectado);

    static bool conectadoAnterior = false;
    if (conectado != conectadoAnterior) {
      conectadoAnterior = conectado;
      if (conectado) {
        blynkInvalidateCache(); // reconectou: reenvia todos os valores
        atualizarPropriedadesNivel(Float_Level_CNTRL_Status_ON_OFF);
      }
    }

    uint32_t now = millis();

// --- VERIFICAÇÃO DOS BOTÕES POR 5 SEGUNDOS ---
        for (int i = 0; i < BTN_COUNT; i++) {
            if (botoes[i].aguardando && (now - botoes[i].tempoInicio >= 5000)) {
                botoes[i].aguardando = false; // Reseta o estado para não repetir
                
                // Tenta pegar o Mutex para salvar as alterações com segurança
                if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
                    switch (i) {
                        case BTN_VALVE_MANUAL:
                            xSemaphoreGive(mtxData);
                            aplicarModoValvulaManual(botoes[i].valorAtual == 1);
                            break;

                        case BTN_CALIBRA:
                            xSemaphoreGive(mtxData);
                            if (botoes[i].valorAtual == 1) {
                              iniciarCalibracaoNivel();
                            } else {
                              finalizarCalibracaoNivel();
                            }
                            break;

                        case BTN_MANUAL:
                            if (botoes[i].valorAtual == 1) {
                              gSchedule.remotoOuAgenda = 0;
                              gCmd.operatorRevision++;
                              xSemaphoreGive(mtxData);
                              saveModoToNVS();
                              queueLogf("Modo MANUAL APP");
                            } else {
                              xSemaphoreGive(mtxData);
                            }
                            break;

                        case BTN_AGENDA:
                            if (botoes[i].valorAtual == 1) {
                              if (gInputs.phaseLossExtern || gModbus.phaseLossDetected) {
                                xSemaphoreGive(mtxData);
                                queueLogf("Modo AGENDA bloqueado por falta de fase");
                              } else {
                                gSchedule.remotoOuAgenda = 1;
                                gCmd.operatorRevision++;
                                xSemaphoreGive(mtxData);
                                saveModoToNVS();
                                queueLogf("Modo AGENDA");
                              }
                            } else {
                              xSemaphoreGive(mtxData);
                            }
                            break;

                        case BTN_RESET:
                            if (botoes[i].valorAtual == 1) {
                              gCmd.requestSetRTC = true;

                              // Reset intencional: já zera em NVS e mantém a flag para garantir o zero no próximo boot.
                              preferences.begin("my-app", false);    // Ajuste o nome do namespace se for diferente de "my-app"
                              preferences.putUInt("counterRST", -1); // -1 porque já soma 1 ao reiniciar, então vai ficar 0
                              preferences.putBool("counterRSTClearPending", true);
                              preferences.end();

                              // Já estamos com mtxData travado neste case, então atualiza direto em RAM.
                              gRun.counterRST = 0;

                              // 3. Solicita o restart do sistema (WDT vai atuar na TaskRTC)
                              gCmd.requestRestart = true;

                              xSemaphoreGive(mtxData);
                              //queueLogf("Reiniciando e zerando RST...");
                            } else {
                              xSemaphoreGive(mtxData);
                            }
                            break;

                        case BTN_LIGA:
                            if (botoes[i].valorAtual == 1) {
                              gCmd.forcaLiga = true;
                              gCmd.operatorRevision++;
                              xSemaphoreGive(mtxData);
                              //queueLogf("Comando LIGAR");
                              // trava RTC no modo de espera para que o WDT reinicie o sistema
                              //travarRelogio();
                            } else {
                              xSemaphoreGive(mtxData);
                            }
                            break;

                        case BTN_DESLIGA:
                            if (botoes[i].valorAtual == 1) {
                              gCmd.forcaDesliga = true;
                              gCmd.operatorRevision++;
                              xSemaphoreGive(mtxData);
                              //queueLogf("Comando DESLIGAR");
                              // destrava RTC
                              //destravarRelogio();
                            } else {
                              xSemaphoreGive(mtxData);
                            }
                            break;

                        case BTN_Float_Level_CMD_ON:
                        case BTN_Float_Level_CMD_OFF: {
                            if (botoes[i].valorAtual == 1) {
                              bool ativo = i == BTN_Float_Level_CMD_ON;
                              Float_Level_CNTRL_Status_ON_OFF = ativo;
                              xSemaphoreGive(mtxData);
                              saveFloatLevelControlToNVS(ativo);
                              blynkWriteIfChanged(V14, ativo ? 1 : 0);
                              atualizarPropriedadesNivel(ativo);
                              queueLogf(ativo ? "Ativado controle de Nível Min/Max" : "Desativado controle de Nível Min/Max");
                            } else {
                              xSemaphoreGive(mtxData);
                            }
                            break;
                        }
                    }
                } else {
                    ESP_LOGW(TAG_BLYNK, "Timeout ao tentar aplicar comando do botao V%d", botoes[i].virtualPin);
                }
            }
        }

// Envia logs da fila para o Blynk adicionando Data e Hora (máximo 10 por ciclo para evitar stack overflow)
int logsProcessados = 0;
while ((logsProcessados < 10) && (xQueueReceive(qLog, &logMsg, 0) == pdTRUE)) {
    char logComTimestamp[150]; // Buffer para armazenar o log final com o tempo
    SystemTimeData timeCopy;
    bool rtcValido = false;

    // 1. Copia a struct global de tempo de forma segura usando o Mutex
    if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(10)) == pdTRUE) {
        timeCopy = gTime;
        // Aproveita o Mutex para checar se o RTC está saudável (sem erro)
        if (!gRun.rtcError) {
            rtcValido = true;
        }
        xSemaphoreGive(mtxData);
    }

    // 2. Monta o timestamp baseado na validação do RTC
    if (rtcValido) {
        // Usa a string formatada "DD.MM.AAAA - HH:MM:SS" que a TaskRTC já gerou
        snprintf(logComTimestamp, sizeof(logComTimestamp), "%s ", timeCopy.rtcText);
    } else {
        // Caso o RTC esteja com erro ou travado, põe o indicador genérico
        snprintf(logComTimestamp, sizeof(logComTimestamp), "00.00.0000 - 00:00:00 ");
    }
    
    // 3. Concatena o texto original do log que veio da fila
    strncat(logComTimestamp, logMsg.text, sizeof(logComTimestamp) - strlen(logComTimestamp) - 1);
    
    // 4. Replica o log na UART0 (Serial) (funciona mesmo sem Blynk conectado)
    Serial.println(logComTimestamp);

    // 5. Envia para o pino virtual do Terminal/Log no Blynk (apenas se conectado)
    if (Blynk.connected()) {
        Blynk.virtualWrite(V45, logComTimestamp);
    }
    
    logsProcessados++;
}

    // Envio rápido a cada 1000 milisegundos
    if (now - lastSendFast >= 1000) {
      lastSendFast = now;

      SystemTimeData timeCopy;
      InputData inputCopy;
      RuntimeData runCopy;
      ScheduleData scheduleCopy;
      bool manualValveCopy = false;
      int dacValveCopy = 0;
      uint8_t floatLevelMinCopy = 0;
      uint8_t floatLevelMaxCopy = 0;

      if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
         timeCopy      = gTime;
         inputCopy     = gInputs;
         runCopy       = gRun;       // runCopy já vai trazer o nivelMedido atualizado
        scheduleCopy = gSchedule;
        xSemaphoreGive(mtxData);
        }

      if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
        timeCopy     = gTime;
        inputCopy    = gInputs;
        runCopy      = gRun;
        scheduleCopy = gSchedule;
        manualValveCopy = manualValve;
        dacValveCopy = VoutValve;
        floatLevelMinCopy = Float_Level_MIN;
        floatLevelMaxCopy = Float_Level_MAX;
        xSemaphoreGive(mtxData);
      } else {
        ESP_LOGW(TAG_BLYNK, "Timeout ao copiar dados compartilhados");
        vTaskDelay(pdMS_TO_TICKS(10));
        continue;
      }

      uint32_t state = BlynkState::get();
      char stateText[24];
      updateBlynkStateText(state, stateText, sizeof(stateText));

      blynkWriteIfChanged(V46, timeCopy.rtcText);
      blynkWriteIfChanged(V54, (int)runCopy.rssi);
      blynkWriteIfChanged(V52, runCopy.temp);
      blynkWriteIfChanged(V53, runCopy.counterRST);

      blynkWriteIfChanged(V44, inputCopy.motorStatus ? 0 : 1);
      blynkWriteIfChanged(V43, inputCopy.motorStatus ? "MOTOR DESLIGADO" : "MOTOR LIGADO");

      blynkWriteIfChanged(V48, inputCopy.modoLocal ? 1 : 0);
      blynkWriteIfChanged(V12, (int)floatLevelMinCopy);
      blynkWriteIfChanged(V13, (int)floatLevelMaxCopy);
      blynkWriteIfChanged(V14, Float_Level_CNTRL_Status_ON_OFF ? 1 : 0);
      blynkWriteIfChanged(V19, minValve);
      blynkWriteIfChanged(V20, maxValve);
      blynkWriteIfChanged(V56, runCopy.nivelMedido); // <- Publica no pino virtual V56 analogico escalonado de 0 a 100
      blynkWriteIfChanged(V21, dacValveCopy); // <- Publica o valor atual do DAC (0 a 127)
      blynkWriteIfChanged(V29, (int)((~(output_PLC >> 3)) & 0x01)); // Leitura do bit 3: relé 4 (0=ligado, 1=desligado)

      if (inputCopy.modoLocal) {
        blynkWriteIfChanged(V49, 0);
      } else {
        blynkWriteIfChanged(V49, scheduleCopy.remotoOuAgenda == 0 ? 1 : 2);
      }

      ESP_LOGD(TAG_BLYNK,
               "Dados enviados. Estado=%lu %s RSSI=%ld Temp=%d",
               (unsigned long)state,
               stateText,
               runCopy.rssi,
               runCopy.temp);

      // Log do reset uma única vez quando estiver RUNNING
      if (runCopy.sendResetLog && state == 4) {
        char resetMsg[128];

        snprintf(resetMsg,
                 sizeof(resetMsg),
                 "%s %s RST=%lu",
                 timeCopy.rtcText,
                 resetReasonName(esp_reset_reason()),
                 (unsigned long)runCopy.counterRST);

        // Log pós reset, envia mensagem ao Blynk e registra no log local
        Blynk.virtualWrite(V45, resetMsg); // Envia mensagem de motivo e quantidade de resets ao Blynk
        queueLogf("MOTOR STATUS:  %s", inputCopy.motorStatus ? "DESLIGADO" : "LIGADO");

        if (bloqueadoPorNivelLastReconcile) {
          queueLogf("Aguardando o nível do valo subir...");
          bloqueadoPorNivelLastReconcile = false;
        }
        queueLogf(Float_Level_CNTRL_Status_ON_OFF ? "Ativado controle de Nível Min/Max" : "Desativado controle de Nível Min/Max");
        queueLogf(manualValveCopy ? "Válvula Proporcional em Manual" : "Válvula Proporcional em Automático");

        ESP_LOGI(TAG_BLYNK, "Log reset enviado: %s", resetMsg);
        //imprimirDiagnosticoSistema();     // imprime o diagnóstico do sistema usar só para DEBUG


        if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
          gRun.sendResetLog = false;
          xSemaphoreGive(mtxData);
        }
      }
    }

    // Envio Modbus a cada 3 segundos
    if (now - lastSendSlow >= 3000) {
      lastSendSlow = now;

      ModbusData mb;

      if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
        mb = gModbus;
        xSemaphoreGive(mtxData);
      } else {
        ESP_LOGW(TAG_BLYNK, "Timeout ao copiar dados Modbus");
        vTaskDelay(pdMS_TO_TICKS(10));
        continue;
      }

      blynkWriteIfChanged(V30, mb.vR);
      blynkWriteIfChanged(V31, mb.vS);
      blynkWriteIfChanged(V32, mb.vT);

      blynkWriteIfChanged(V33, mb.iR);
      blynkWriteIfChanged(V34, mb.iS);
      blynkWriteIfChanged(V35, mb.iT);

      blynkWriteIfChanged(V36, mb.pR);
      blynkWriteIfChanged(V37, mb.pS);
      blynkWriteIfChanged(V38, mb.pT);

      ESP_LOGD(TAG_BLYNK, "Dados Modbus enviados ao Blynk");
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// =====================================================
// Task RTC - Core 0
// =====================================================

void TaskRTC(void *pv)
{
  // A sincronização NTP deixou de ser chamada duas vezes no mesmo fluxo, e o erro do RTC agora só é liberado depois de 3 leituras válidas consecutivas.
  // Isso reduz falso "RTC ok" quando o barramento oscila e evita a redundância na calibração por NTP.
  LOG_TASK_START(TAG_RTC);
  
  // Mantemos a flag aqui, mas controlamos estritamente suas mudanças
  bool setRTCToday = false; 
  bool logBateriaEnviado = false; // Nova flag para evitar travar o ESP com logs infinitos
  uint8_t lastRtcSecond = 0xFF;
  uint32_t lastRtcProgressMs = 0;
  static const uint8_t RTC_RECOVERY_READS = 3;
  uint8_t rtcRecoveryReads = 0;
  bool rtcFalhaNotificada = false;  // evita enviar a mesma falha ao app a cada segundo

  for (;;) {
    markAlive(lastAliveRTC, millis());

    DateTime now;
    bool rtcSecondAdvanced = false;
    bool rtcSecondsStopped = false;
    bool rtcLeituraValida = false;

    if (xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(100)) == pdTRUE) {
      byte bytesRecebidos = Wire.requestFrom(0x68, 1);
      if (bytesRecebidos == 0) {
        rtcRecoveryReads = 0;
        xSemaphoreGive(mtxI2C);
        ESP_LOGW(TAG_RTC, "RTC com barramento travado");
        if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
          gRun.rtcError = true;
          xSemaphoreGive(mtxData);
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }

      now = RTC.now();
      xSemaphoreGive(mtxI2C);

      uint8_t rtcSecond = now.second();
      rtcSecondAdvanced = (lastRtcSecond == 0xFF || rtcSecond != lastRtcSecond);
      if (rtcSecondAdvanced) {
        lastRtcSecond = rtcSecond;
        lastRtcProgressMs = millis();
      }

      rtcSecondsStopped = (lastRtcSecond != 0xFF && !rtcSecondAdvanced && (millis() - lastRtcProgressMs >= 2000UL));
      rtcLeituraValida = !rtcSecondsStopped && now.year() >= 2026;

      if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (!rtcLeituraValida) {
          rtcRecoveryReads = 0;
          gRun.rtcError = true;

          if (rtcSecondsStopped) {
            ESP_LOGI(TAG_RTC, "RTC travou no segundo: %u", rtcSecond);
            if (!rtcFalhaNotificada) {
              queueLogf("RTC travou no segundo: %u", rtcSecond);
              rtcFalhaNotificada = true;
            }
          } else {
            ESP_LOGI(TAG_RTC, "RTC com ano inválido: %d", now.year());
          }
        } else if (gRun.rtcError) {
          if (++rtcRecoveryReads >= RTC_RECOVERY_READS) {
            gRun.rtcError = false;
            rtcRecoveryReads = 0;
            ESP_LOGI(TAG_RTC, "RTC recuperado após leituras consecutivas válidas");
            queueLogf("RTC recuperado");
            rtcFalhaNotificada = false;
          }
        } else {
          rtcRecoveryReads = 0;
        }
        xSemaphoreGive(mtxData);
      }
    } else {
      ESP_LOGI(TAG_RTC, "Timeout ao acessar I2C para leitura do RTC");
      // Sinaliza erro
      rtcRecoveryReads = 0;
      if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
        gRun.rtcError = true;
        xSemaphoreGive(mtxData);
      }
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }

    SystemTimeData t;

    t.sec   = now.second();
    t.min   = now.minute();
    t.hour  = now.hour();
    t.day   = now.day();
    t.month = now.month();
    t.year  = now.year();

    int rtcWday = now.dayOfTheWeek(); 
    t.wdayBlynk = rtcWday == 0 ? 7 : rtcWday;

    t.secDay = (t.hour * 3600UL) + (t.min * 60UL) + t.sec;

    snprintf(t.rtcText,
             sizeof(t.rtcText),
             "%02d.%02d.%04d - %02d:%02d:%02d",
             t.day,
             t.month,
             t.year,
             t.hour,
             t.min,
             t.sec);

    if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
      gTime = t;
      xSemaphoreGive(mtxData);
    }

    ESP_LOGD(TAG_RTC, "RTC: %s Wday=%d SecDay=%lu",
             t.rtcText,
             t.wdayBlynk,
             (unsigned long)t.secDay);

    // Evita que o log de bateria fraca rode em loop infinito a cada 1 segundo
    // se ano menor e calibração NTP falhar, apenas loga uma vez e espera o ano voltar ao normal para resetar a flag
    if (t.year < 2026) {
      if (setRTCFromNTP()) {
        if (!logBateriaEnviado) {
          queueLogf("Relógio calibrado, ver bateria!");
          logBateriaEnviado = true;
        }
      } else {
        logBateriaEnviado = false;
      }
    } else {
      logBateriaEnviado = false; // Reseta se o ano voltar ao normal
    }

     // Executa a calibração automática apenas se a flag for falsa
    if (t.hour == 5 && t.min == 0 && !setRTCToday) {
      // Só marca como feito se a função retornar 'true' (sucesso)
      if (setRTCFromNTP()) {
        queueLogf("Relógio calibrado automaticamente");
        setRTCToday = true;  
        } else {
          // vai ficar tentando a cada segundo, mas não vai travar o ESP por 1 minuto, apenas loga a falha 
          ESP_LOGE(TAG_RTC, "Tentativa de calibração falhou. Tentando novamente no próximo segundo...");
        }
    }

    // Só reseta a flag se ela estiver marcada como true. Evita processamento inútil no minuto 5:01.
    if (t.hour == 5 && t.min == 1 && setRTCToday) {
      setRTCToday = false; 
    }

    bool doSetRTC  = false;
    bool doRestart = false;

    if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
      doSetRTC  = gCmd.requestSetRTC;
      doRestart = gCmd.requestRestart;

      gCmd.requestSetRTC  = false;
      gCmd.requestRestart = false;

      xSemaphoreGive(mtxData);
    }

    if (doSetRTC) {
      setRTCFromNTP();
      queueLogf("Relógio calibrado por comando APP");
    }

   if (doRestart) {
      queueLogf("Reiniciando por comando APP");
      ESP_LOGW(TAG_RTC, "Reiniciando por comando APP");
      gForceRtcWdtReset = true;
      
      // Inicializa o contador antes de entrar no loop de travamento
      int32_t contador_travamento = (WDT_TIMEOUT/1000)-1; // Inicializa com o tempo de timeout em segundos
      TickType_t lastWake = xTaskGetTickCount();

      while (true)
      {
        // Mostra o contador na sua função queueLogf
        queueLogf("Sistema será reiniciado em: %d", contador_travamento);

        // Mostra o mesmo contador no log nativo do ESP32 (decrementa aqui ao final)
        ESP_LOGI(TAG_WDT, "RTC Watchdog vai atuar para reiniciar o sistema... Contador: %d", contador_travamento--);

        // Periodicidade fixa de 1 segundo para evitar variacao visual no monitor serial.
        vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(1000));
      }
    }

    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

// =====================================================
// Task IO Control - Core 0
// =====================================================

static bool getScheduledMotorOff(const ScheduleData &schedule,
                                 const SystemTimeData &time,
                                 bool &motorOff,
                                 bool &diaAtivo,
                                 bool &dentroHorario)
{
  if (time.year < 2026 || time.wdayBlynk < 1 || time.wdayBlynk > 7) {
    return false;
  }

  char diaAtual[4];
  snprintf(diaAtual, sizeof(diaAtual), "%d", time.wdayBlynk);
  diaAtivo = strstr(schedule.diasSemana, diaAtual) != NULL;

  if (schedule.horaLigaSec <= schedule.horaDesligaSec) {
    dentroHorario =
      time.secDay >= schedule.horaLigaSec &&
      time.secDay < schedule.horaDesligaSec;
  } else {
    dentroHorario =
      time.secDay >= schedule.horaLigaSec ||
      time.secDay < schedule.horaDesligaSec;
  }

  motorOff = diaAtivo && dentroHorario;
  return true;
}

static void cancelarEsperaNivel(FloatLevelDelay &atraso, const char *nivel)
{
  if (atraso.reset()) {
    queueLogf("Espera por nível %s cancelada", nivel);
  }
}

static bool salvarParadaFaseNaNVS()
{
  Preferences phasePreferences;
  if (!phasePreferences.begin("my-app", false)) {
    ESP_LOGE(TAG_NVS, "Falha ao abrir NVS para parada por falta de fase");
    return false;
  }
  size_t motorBytes = phasePreferences.putBool("MemMotorState", true);
  size_t modoBytes = phasePreferences.putUInt("RemotoOuAgenda", 0);
  phasePreferences.end();
  if (motorBytes == 0 || modoBytes == 0) {
    ESP_LOGE(TAG_NVS, "Falha ao salvar parada e modo manual por falta de fase");
    return false;
  }
  ultimoComandoMotorOff = true;
  return true;
}

static bool salvarRetornoAgendaNaNVS()
{
  Preferences phasePreferences;
  if (!phasePreferences.begin("my-app", false)) {
    ESP_LOGE(TAG_NVS, "Falha ao abrir NVS para retorno da agenda");
    return false;
  }
  size_t modoBytes = phasePreferences.putUInt("RemotoOuAgenda", 1);
  phasePreferences.end();
  if (modoBytes == 0) {
    ESP_LOGE(TAG_NVS, "Falha ao salvar retorno da agenda");
    return false;
  }
  return true;
}

void FloatLevelSensorControl(int nivelMedido, bool motorDesligado,
                             uint8_t nivelMin, uint8_t nivelMax,
                             bool nivelMinConfirmado, bool nivelMaxConfirmado,
                             PulseType &ultimoPulsoNivel)
{
  PulseType necessario = PULSE_NONE;
  if (nivelMedido < nivelMin && !motorDesligado && nivelMinConfirmado) {
    necessario = PULSE_DESLIGA;
  } else if (nivelMedido > nivelMax && motorDesligado && nivelMaxConfirmado) {
    necessario = PULSE_LIGA;
  }

  if (necessario == PULSE_NONE) {
    ultimoPulsoNivel = PULSE_NONE;
    return;
  }

  if (necessario == ultimoPulsoNivel ||
      gPulseCtrl.step != PULSE_IDLE || gPulseCtrl.pendingType != PULSE_NONE) {
    return;
  }

  if (requestPulse(necessario, necessario == PULSE_DESLIGA ? "nível mínimo" : "nível máximo", false)) {
    gPulseCtrl.floatLevelCommand = true;
    ultimoPulsoNivel = necessario;
    ESP_LOGI(TAG_IO, "Controle de nivel: nivel=%d minimo=%u maximo=%u, pulso %s solicitado",
             nivelMedido, (unsigned)nivelMin, (unsigned)nivelMax,
             necessario == PULSE_LIGA ? "LIGAR" : "DESLIGAR");
  }
}

void TaskIOControl(void *pv)
{
  LOG_TASK_START(TAG_IO);

  uint32_t lastRead = 0;
  bool motorInputsInitialized = false;
  bool startupMotorReconcilePending = true;
  bool startupMotorAwaitingFeedback = false;
  bool startupMotorTargetOff = true;
  bool agendaAtivaAnterior = false;
  bool nivelControleAtivoAnterior = false;
  bool agendaReconcilePending = false;
  bool manualMotorSolicitadoLigado = !ultimoComandoMotorOff;
  PulseType ultimoPulsoNivel = PULSE_NONE;
  FloatLevelDelay atrasoNivelMin;
  FloatLevelDelay atrasoNivelMax;
  bool limitesNivelInvalidos = false;
  bool leituraNivelValida = false;
  bool entradasValidas = false;
  bool lastPhaseLossExtern = false;
  PhaseLossDebounce phaseLossDebounce;
  bool phaseStopRequested = false;
  bool phaseEventHandled = false;
  bool phaseStopPersistPending = false;
  uint32_t lastPhasePersistAttempt = 0;
  PhaseAgendaRestore phaseAgendaRestore;
  bool phaseAgendaPersistPending = false;
  bool phaseAgendaCancelPending = false;
  uint32_t phaseAgendaOperatorRevision = 0;
  uint32_t phaseAgendaCancelRevision = 0;
  uint32_t lastAgendaPersistAttempt = 0;
  uint32_t ultimoAvisoRtcAgendaMs = 0;

  for (;;) {
    markAlive(lastAliveIO, millis());

    uint32_t nowMs = millis();

    CommandData cmd;
    ScheduleData sch;
    SystemTimeData timeCopy;
    InputData inputCopy;
    ModbusData mbCopy;
    bool rtcErrorCopy = false;
    bool entradaLida = false;
    bool controladorLivreNaLeitura = false;
    bool nivelControleAtivo = false;
    bool nivelCalibrando = false;
    int nivelMedido = 0;
    uint8_t nivelMin = 0;
    uint8_t nivelMax = 0;

    if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
      cmd       = gCmd;
      sch       = gSchedule;
      timeCopy  = gTime;
      inputCopy = gInputs;
      mbCopy    = gModbus;
      rtcErrorCopy = gRun.rtcError;
      nivelControleAtivo = Float_Level_CNTRL_Status_ON_OFF;
      nivelCalibrando = gCalibrando;
      nivelMedido = gRun.nivelMedido;
      nivelMin = Float_Level_MIN;
      nivelMax = Float_Level_MAX;

      gCmd.forcaLiga    = false;
      gCmd.forcaDesliga = false;

      xSemaphoreGive(mtxData);
    } else {
      ESP_LOGW(TAG_IO, "Timeout ao copiar dados compartilhados");
      cancelarEsperaNivel(atrasoNivelMin, "MÍN");
      cancelarEsperaNivel(atrasoNivelMax, "MÁX");
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }

    float mediaCorrente = (mbCopy.iR + mbCopy.iS + mbCopy.iT) / 3.0f;
    bool bloquearValvula =
      mbCopy.status == 0x00 &&
      mediaCorrente < setCorrente &&
      inputCopy.motorStatus == false;

    if (nowMs - lastRead >= 200) {
      lastRead = nowMs;

      uint8_t inputPCF = 0xFF;
      bool readOk = false;
      bool i2cLockAcquired = false;
      // era 100ms, aumentei para 200ms para dar mais tempo na leitura I2C do PCF
      if (xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(200)) == pdTRUE) {
        i2cLockAcquired = true;
        Wire.requestFrom(PCF_INPUT_ADDR, 1);

        if (Wire.available()) {
          inputPCF = Wire.read();
          readOk = true;
        }

        xSemaphoreGive(mtxI2C);
      } else {
        TaskHandle_t mutexOwner = xSemaphoreGetMutexHolder(mtxI2C);
        const char *ownerName = mutexOwner ? pcTaskGetName(mutexOwner) : "desconhecido";
        ESP_LOGW(TAG_IO, "Timeout ao acessar I2C para leitura PCF entrada; mutex em uso por: %s",
                 ownerName);
      }

      if (readOk) {
        entradasValidas = true;
        motorInputsInitialized = true;
        entradaLida = true;
        controladorLivreNaLeitura =
          gPulseCtrl.step == PULSE_IDLE && gPulseCtrl.pendingType == PULSE_NONE;
        InputData in;

        in.raw          = inputPCF;
        in.motorStatus  = inputPCF & (1 << 0); // IN1
        in.modoLocal    = inputPCF & (1 << 1); // IN2
        in.phaseLossExtern = phaseLossDebounce.update(!(inputPCF & (1 << 2)), millis()); // IN3
        if (in.phaseLossExtern != lastPhaseLossExtern) {
          queueLogf(in.phaseLossExtern ? "Falta de fase no quadro!" :
                                        "Fases normalizadas no quadro");
          lastPhaseLossExtern = in.phaseLossExtern;
        }
        inputCopy = in;
        bloquearValvula =
          mbCopy.status == 0x00 &&
          mediaCorrente < setCorrente &&
          in.motorStatus == false;

        // 1. Leitura analógica nativa do sensor de nível, GPIO36=IN1, GPIO39=IN2, GPIO34=IN3, GPIO35=IN4
        int nivelRaw = analogRead(inputNivelSensorPin);
        //ESP_LOGI(TAG_IO, "Leitura analógica do sensor de nível: %d", nivelRaw);

        int minSensorNivel = 0;
        int maxSensorNivel = 4095;
        bool calibrandoLocal = false;
        bool calibracaoLida = false;

        // 2. Acesso seguro para verificar/atualizar a calibração
        if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
          calibrandoLocal = gCalibrando;
          nivelCalibrando = calibrandoLocal;
      
          if (calibrandoLocal) {
           // Alarga os limites dinamicamente se encontrar valores mais extremos
           if (nivelRaw < gSensorMin) gSensorMin = nivelRaw;
           if (nivelRaw > gSensorMax) gSensorMax = nivelRaw;
         }
      
          minSensorNivel = gSensorMin;
          maxSensorNivel = gSensorMax;
          calibracaoLida = true;
          xSemaphoreGive(mtxData);
        }
        leituraNivelValida = calibracaoLida && !calibrandoLocal && minSensorNivel < maxSensorNivel;

      // 3. Aplica o constrain para travar o ruído dentro dos limites estabelecidos
      int leituraTratada = constrain(nivelRaw, minSensorNivel, maxSensorNivel);

      // 4. Mapeia a leitura calibrada entre voutValveMax e voutValveMin, conforme o perfil ativo.
      int nivelEscalonado = map(leituraTratada, minSensorNivel, maxSensorNivel, voutValveMax, voutValveMin);
      //int nivelEscalonado = map(leituraTratada, minSensorNivel, maxSensorNivel, 100, 0);

      // 4.1 Aplica media movel de amostras e escreve no DAC (GPIO26) de forma inversa.
      // Quanto maior o nivel, menor a saida DAC, chama a função a cada 200ms.
      int nivelMediaMovel = outputValve(nivelRaw, nivelEscalonado, bloquearValvula);
      nivelMedido = nivelMediaMovel;

      // 5. Salva de forma segura na estrutura global de execução
        if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
          gInputs = in;
          gRun.nivelMedido = nivelMediaMovel;

          if (in.modoLocal) {
            strncpy(gRun.modoText, "LOCAL", sizeof(gRun.modoText) - 1);
          } else {
            if (gSchedule.remotoOuAgenda == 0) {
              strncpy(gRun.modoText, "MANUAL", sizeof(gRun.modoText) - 1);
            } else {
              strncpy(gRun.modoText, "AGENDA", sizeof(gRun.modoText) - 1);
            }
          }

          gRun.modoText[sizeof(gRun.modoText) - 1] = '\0';

          xSemaphoreGive(mtxData);
        }

        ESP_LOGD(TAG_IO,
                 "Entradas PCF=0x%02X Motor=%s Modo=%s",
                 inputPCF,
                 in.motorStatus ? "DESLIGADO" : "LIGADO",
                 in.modoLocal ? "LOCAL" : "APP");

        if (startupMotorReconcilePending &&
            (in.modoLocal ||
             (!in.phaseLossExtern && !mbCopy.phaseLossDetected))) {
          if (in.modoLocal) {
            startupMotorReconcilePending = false;
            ESP_LOGI(TAG_IO, "Inicializacao em modo LOCAL; restauracao remota do motor ignorada");
          } else if (sch.remotoOuAgenda == 0) {
            startupMotorTargetOff = ultimoComandoMotorOff;
            if (in.motorStatus != startupMotorTargetOff) {
              // Verificação de nível antes de enviar pulso LIGAR
              bool bloqueadoPorNivel = false;
              if (!startupMotorTargetOff && nivelControleAtivo && nivelMedido < nivelMin) {
                // Pulso seria LIGAR, nível ativado, e nível abaixo do mínimo
                bloqueadoPorNivel = true;
                bloqueadoPorNivelLastReconcile = true;
                ESP_LOGW(TAG_IO, "Pulso LIGAR bloqueado: nível do valo (%.0d) abaixo do mínimo (%.0u)",
                         nivelMedido, (unsigned)nivelMin);
                //queueLogf("Aguardando o nível do valo subir...");
              }

              if (!bloqueadoPorNivel) {
                if (startupMotorTargetOff) {
                  pulseDesliga("memoria manual");
                } else {
                  pulseLiga("memoria manual");
                }
                startupMotorAwaitingFeedback = true;
              }
            }
            startupMotorReconcilePending = false;
            ESP_LOGI(TAG_IO,
                     "Restauracao MANUAL: salvo=%s atual=%s",
                     startupMotorTargetOff ? "DESLIGADO" : "LIGADO",
                     in.motorStatus ? "DESLIGADO" : "LIGADO");
          } else if (sch.remotoOuAgenda == 1) {
            startupMotorReconcilePending = false;
          } else {
            startupMotorReconcilePending = false;
            ESP_LOGE(TAG_IO, "Modo de operacao invalido (%d); nenhum pulso de inicializacao enviado",
                     sch.remotoOuAgenda);
          }
        }

        if (startupMotorAwaitingFeedback) {
          if (in.motorStatus == startupMotorTargetOff) {
            startupMotorAwaitingFeedback = false;
            ESP_LOGI(TAG_IO, "Estado do motor confirmado apos pulso de inicializacao");
          }
        }
      } else {
        entradasValidas = false;
        leituraNivelValida = false;
        phaseLossDebounce.cancelPending();
        if (i2cLockAcquired) {
          ESP_LOGW(TAG_IO, "Falha ao ler PCF8574 de entrada");
        }
      }
    }

    bool phaseFault = inputCopy.phaseLossExtern || mbCopy.phaseLossDetected;
    bool wasPhaseAgendaRestored = phaseAgendaRestore.restored();
    bool phaseAgendaReady = phaseAgendaRestore.observe(
      phaseFault, entradasValidas && motorInputsInitialized,
      inputCopy.modoLocal, sch.remotoOuAgenda == 1, cmd.operatorRevision);
    if (wasPhaseAgendaRestored && !phaseAgendaRestore.restored() &&
        (phaseFault || phaseAgendaRestore.cancelled())) {
      phaseAgendaPersistPending = false;
      if (phaseAgendaRestore.cancelled()) {
        phaseAgendaCancelPending = true;
        phaseAgendaCancelRevision = cmd.operatorRevision;
        agendaReconcilePending = false;
      }
    }
    if (phaseAgendaPersistPending && entradasValidas && inputCopy.modoLocal) {
      phaseAgendaPersistPending = false;
      phaseAgendaCancelPending = true;
      phaseAgendaCancelRevision = cmd.operatorRevision;
      agendaReconcilePending = false;
      phaseAgendaRestore.cancel();
    }
    if (!phaseFault) {
      phaseStopRequested = false;
      phaseEventHandled = false;
    }

    if (motorInputsInitialized && (inputCopy.modoLocal || !entradasValidas)) {
      if (gPulseCtrl.pendingPhaseStopCommand) {
        gPulseCtrl.pendingType = PULSE_NONE;
        gPulseCtrl.pendingReason[0] = '\0';
        gPulseCtrl.pendingAppCommand = false;
        gPulseCtrl.pendingAgendaLiga = false;
        gPulseCtrl.pendingAgendaDesliga = false;
        gPulseCtrl.pendingPhaseStopCommand = false;
        phaseStopRequested = false;
      }
      if (gPulseCtrl.phaseStopCommand && gPulseCtrl.step != PULSE_IDLE) {
        if (gPulseCtrl.step == PULSE_ACTIVE) {
          output_PLC |= (1 << 1);
          if (!writeOutputPLC()) {
            ESP_LOGE(TAG_IO, "Falha ao interromper pulso de parada com modo desconhecido ou LOCAL");
          }
        }
        gPulseCtrl.type = PULSE_NONE;
        gPulseCtrl.step = PULSE_IDLE;
        gPulseCtrl.phaseStopCommand = false;
        phaseStopRequested = false;
        ESP_LOGW(TAG_IO, "Pulso de parada por fase cancelado: modo desconhecido ou LOCAL");
      }
    }

    if (phaseFault) {
      gAgendaPulseRetry.cancel();
      gAgendaDesligaRetry.cancel();
      if (gPulseCtrl.pendingType == PULSE_LIGA) {
        gPulseCtrl.pendingType = PULSE_NONE;
        gPulseCtrl.pendingReason[0] = '\0';
        gPulseCtrl.pendingAppCommand = false;
        gPulseCtrl.pendingAgendaLiga = false;
        gPulseCtrl.pendingAgendaDesliga = false;
        gPulseCtrl.pendingPhaseStopCommand = false;
        ESP_LOGW(TAG_IO, "Pulso LIGAR pendente cancelado por falta de fase");
      }
      if (gPulseCtrl.type == PULSE_LIGA && gPulseCtrl.step != PULSE_IDLE) {
        if (gPulseCtrl.step == PULSE_ACTIVE) {
          output_PLC |= (1 << 0);
          if (!writeOutputPLC()) {
            ESP_LOGE(TAG_IO, "Falha ao interromper pulso LIGAR por falta de fase");
          }
        }
        gPulseCtrl.type = PULSE_NONE;
        gPulseCtrl.step = PULSE_IDLE;
        gPulseCtrl.floatLevelCommand = false;
        gPulseCtrl.agendaLiga = false;
        gPulseCtrl.agendaRetry = false;
        ESP_LOGW(TAG_IO, "Pulso LIGAR cancelado por falta de fase");
        tryStartPendingPulse();
      }

      if (motorInputsInitialized && entradasValidas && !inputCopy.modoLocal) {
        manualMotorSolicitadoLigado = false;
        startupMotorReconcilePending = false;
        if (!phaseEventHandled) {
          phaseStopPersistPending = true;
          lastPhasePersistAttempt = millis() - 5000UL;
          phaseEventHandled = true;
        }
        if (!phaseStopRequested) {
          if (gPulseCtrl.type == PULSE_DESLIGA && gPulseCtrl.step != PULSE_IDLE) {
            gPulseCtrl.phaseStopCommand = true;
            phaseStopRequested = true;
          } else if (requestPulse(PULSE_DESLIGA, "falta de fase", false, false, false,
                                  false, true)) {
            phaseStopRequested = true;
          }
          if (phaseStopRequested) {
            queueLogf("Parada solicitada por falta de fase");
          }
        }
        if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
          gInputs.phaseLossExtern = inputCopy.phaseLossExtern;
          if (gSchedule.remotoOuAgenda != 0 && !phaseAgendaRestore.restored()) {
            gSchedule.remotoOuAgenda = 0;
            phaseStopPersistPending = true;
            lastPhasePersistAttempt = millis() - 5000UL;
          }
          sch.remotoOuAgenda = gSchedule.remotoOuAgenda;
          xSemaphoreGive(mtxData);
        } else {
          ESP_LOGW(TAG_IO, "Timeout ao selecionar MANUAL APP por falta de fase");
        }
        if (cmd.forcaLiga) {
          queueLogf("Comando LIGAR ignorado: falta de fase");
        }
      }
    }

    if (phaseStopPersistPending && millis() - lastPhasePersistAttempt >= 5000UL) {
      lastPhasePersistAttempt = millis();
      if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(100)) == pdTRUE) {
        gSchedule.remotoOuAgenda = 0;
        sch.remotoOuAgenda = 0;
        phaseStopPersistPending = !salvarParadaFaseNaNVS();
        xSemaphoreGive(mtxData);
        if (phaseStopPersistPending) {
          queueLogf("Falha ao salvar parada por falta de fase");
        } else {
          queueLogf("Modo MANUAL APP: parada por falta de fase");
        }
      } else {
        ESP_LOGW(TAG_NVS, "Timeout ao salvar parada por falta de fase");
      }
    }
    if (!phaseFault && phaseStopPersistPending && cmd.forcaLiga) {
      queueLogf("Comando LIGAR ignorado: parada ainda não salva");
    }

    if (phaseAgendaCancelPending) {
      if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
        bool newerAgendaCommand = !inputCopy.modoLocal &&
          gCmd.operatorRevision != phaseAgendaCancelRevision &&
          gSchedule.remotoOuAgenda == 1 && !cmd.forcaLiga && !cmd.forcaDesliga &&
          !gCmd.forcaLiga && !gCmd.forcaDesliga;
        if (!newerAgendaCommand) {
          gSchedule.remotoOuAgenda = 0;
        }
        sch.remotoOuAgenda = gSchedule.remotoOuAgenda;
        agendaReconcilePending = newerAgendaCommand;
        phaseAgendaCancelPending = false;
        xSemaphoreGive(mtxData);
        queueLogf("Retorno automático à agenda cancelado");
      } else {
        ESP_LOGW(TAG_IO, "Timeout ao cancelar retorno da agenda");
      }
    }

    if (phaseAgendaReady && !phaseStopPersistPending && !phaseAgendaCancelPending) {
      if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (gCmd.operatorRevision != cmd.operatorRevision) {
          phaseAgendaRestore.cancel();
        } else if (!gInputs.phaseLossExtern && !gModbus.phaseLossDetected) {
          gSchedule.remotoOuAgenda = 1;
          sch.remotoOuAgenda = 1;
          phaseAgendaRestore.markRestored();
          phaseAgendaOperatorRevision = cmd.operatorRevision;
          phaseAgendaPersistPending = true;
          lastAgendaPersistAttempt = millis() - 5000UL;
          agendaReconcilePending = true;
        }
        xSemaphoreGive(mtxData);
        if (phaseAgendaRestore.restored()) {
          queueLogf("Retorno automático ao modo AGENDA");
        }
      } else {
        ESP_LOGW(TAG_IO, "Timeout ao retornar ao modo AGENDA");
      }
    }

    if (phaseAgendaPersistPending && !phaseFault && entradasValidas &&
        !inputCopy.modoLocal && millis() - lastAgendaPersistAttempt >= 5000UL) {
      lastAgendaPersistAttempt = millis();
      bool phaseAgendaSaveFailed = false;
      if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (gCmd.operatorRevision != phaseAgendaOperatorRevision ||
            gSchedule.remotoOuAgenda != 1) {
          if (cmd.forcaLiga || cmd.forcaDesliga || gCmd.forcaLiga || gCmd.forcaDesliga) {
            gSchedule.remotoOuAgenda = 0;
            sch.remotoOuAgenda = 0;
          }
          phaseAgendaPersistPending = false;
          agendaReconcilePending = gSchedule.remotoOuAgenda == 1;
          phaseAgendaRestore.cancel();
        } else if (!gInputs.phaseLossExtern && !gModbus.phaseLossDetected) {
          phaseAgendaPersistPending = !salvarRetornoAgendaNaNVS();
          if (phaseAgendaPersistPending) {
            ESP_LOGE(TAG_NVS, "Retorno da agenda ainda não foi salvo");
            phaseAgendaSaveFailed = true;
          }
        }
        xSemaphoreGive(mtxData);
      } else {
        ESP_LOGW(TAG_NVS, "Timeout ao salvar retorno da agenda");
      }
      if (phaseAgendaSaveFailed) {
        queueLogf("Falha ao salvar retorno da agenda");
      }
    }

    // --- CONTROLE DOS RELÉS POR CORRENTE (SUPERVISOR INTEGRADO) ---
    if (mbCopy.status == 0x00) { // Sensor OK
      if (bloquearValvula) {
        // Liga Relé 3 (Bit 2) e Relé 4 (Bit 3) em nível lógico BAIXO (0 = Ligado)
        //output_PLC &= ~(1 << 2); 
        output_PLC &= ~(1 << 3); 
        //ESP_LOGW(TAG_IO, "Supervisor: Corrente %.2fA < %.2fA. Relés 3 e 4 LIGADOS.", mediaCorrente, setCorrente);
      } else {
        // Desliga Relé 3 e Relé 4 colocando em nível lógico ALTO (1 = Desligado)
        //output_PLC |= (1 << 2);
        output_PLC |= (1 << 3);
      }
    } else {
      // Caso o sensor caia ou dê erro, por segurança desliga os relés 3 e 4
      //output_PLC |= (1 << 2);
      output_PLC |= (1 << 3);
    }

    // --- CONTROLE DO RELÉ 5 ---
    if (cmd.rele5 == 1) {
      output_PLC &= ~(1 << 4);
    } else {
      output_PLC |= (1 << 4);
    }

    // --- SINALIZAÇÃO DO ESTADO DO MOTOR ---
    if (otaInProgress) {
      output_PLC |= (1 << 5);
    } else if (inputCopy.motorStatus) {
      output_PLC |= (1 << 5);
    } else {
      output_PLC &= ~(1 << 5);
    }

    // Envia todas as alterações de bits feitas acima para o PCF8574 físico
    writeOutputPLC();

    if (phaseFault || phaseStopPersistPending || phaseAgendaPersistPending ||
        phaseAgendaCancelPending) {
      cancelarEsperaNivel(atrasoNivelMin, "MÍN");
      cancelarEsperaNivel(atrasoNivelMax, "MÁX");
      processPulseController(entradasValidas);
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }

    const bool comandoManualPermitido =
      sch.remotoOuAgenda == 0 || (sch.remotoOuAgenda == 1 && rtcErrorCopy);

    if (!inputCopy.modoLocal && comandoManualPermitido && cmd.forcaDesliga) {
      manualMotorSolicitadoLigado = false;
    }

    bool motorAutorizadoPorNivel = false;
    if (motorInputsInitialized && !inputCopy.modoLocal) {
      if (comandoManualPermitido) {
        motorAutorizadoPorNivel = manualMotorSolicitadoLigado;
      } else if (sch.remotoOuAgenda == 1 && !rtcErrorCopy) {
        bool motorOffEsperado = false;
        bool diaAtivo = false;
        bool dentroHorario = false;
        motorAutorizadoPorNivel =
          getScheduledMotorOff(sch, timeCopy, motorOffEsperado, diaAtivo, dentroHorario) &&
          !motorOffEsperado;
      }
    }

    bool controleNivelPermitido = nivelControleAtivo && motorAutorizadoPorNivel &&
                                  leituraNivelValida && !nivelCalibrando && nivelMin <= nivelMax;
    if (nivelControleAtivo && nivelMin > nivelMax) {
      if (!limitesNivelInvalidos) {
        ESP_LOGW(TAG_IO, "Controle de nivel suspenso: minimo %u maior que maximo %u",
                 (unsigned)nivelMin, (unsigned)nivelMax);
        limitesNivelInvalidos = true;
      }
    } else {
      limitesNivelInvalidos = false;
    }
    bool nivelMinConfirmado = false;
    bool nivelMaxConfirmado = false;
    if (!controleNivelPermitido) {
      ultimoPulsoNivel = PULSE_NONE;
      cancelarEsperaNivel(atrasoNivelMin, "MÍN");
      cancelarEsperaNivel(atrasoNivelMax, "MÁX");
    } else if (entradaLida) {
      bool iniciouEsperaMin = false;
      bool iniciouEsperaMax = false;
      bool condicaoNivelMin = nivelMedido < nivelMin && !inputCopy.motorStatus;
      bool condicaoNivelMax = nivelMedido > nivelMax && inputCopy.motorStatus;
      if (!condicaoNivelMin) {
        cancelarEsperaNivel(atrasoNivelMin, "MÍN");
      }
      if (!condicaoNivelMax) {
        cancelarEsperaNivel(atrasoNivelMax, "MÁX");
      }
      nivelMinConfirmado = atrasoNivelMin.update(
        condicaoNivelMin, nowMs, iniciouEsperaMin);
      nivelMaxConfirmado = atrasoNivelMax.update(
        condicaoNivelMax, nowMs, iniciouEsperaMax);
      if (iniciouEsperaMin) {
        queueLogf("Nível MÍN atingido, temporizando!");
      }
      if (iniciouEsperaMax) {
        queueLogf("Nível MÁX atingido, temporizando!");
      }
    }

    // Cancela um pulso de nivel ainda em validacao se o comando deixar de ser valido.
    if (gPulseCtrl.floatLevelCommand && gPulseCtrl.step == PULSE_VALIDATING &&
        (!controleNivelPermitido ||
         (gPulseCtrl.type == PULSE_LIGA && (nivelMedido <= nivelMax || !inputCopy.motorStatus)) ||
         (gPulseCtrl.type == PULSE_DESLIGA && (nivelMedido >= nivelMin || inputCopy.motorStatus)))) {
      ESP_LOGI(TAG_IO, "Pulso por nivel cancelado: condicoes alteradas");
      gPulseCtrl.type = PULSE_NONE;
      gPulseCtrl.step = PULSE_IDLE;
      gPulseCtrl.floatLevelCommand = false;
      ultimoPulsoNivel = PULSE_NONE;
      tryStartPendingPulse();
    }

    bool retryMotorOff = false;
    bool retryDiaAtivo = false;
    bool retryDentroHorario = false;
    bool retryAgendaValida = !rtcErrorCopy &&
      getScheduledMotorOff(sch, timeCopy, retryMotorOff, retryDiaAtivo, retryDentroHorario);
    bool retryAgendaAtiva = motorInputsInitialized && !inputCopy.modoLocal &&
                            sch.remotoOuAgenda == 1;
    bool retryNivelPermitido = !nivelControleAtivo ||
                               (leituraNivelValida && !nivelCalibrando &&
                                nivelMin <= nivelMax && nivelMedido >= nivelMin);

    if (gAgendaPulseRetry.active() &&
        (!retryAgendaAtiva || (retryAgendaValida && retryMotorOff))) {
      gAgendaPulseRetry.cancel();
      ESP_LOGI(TAG_IO, "Novas tentativas de LIGAR canceladas: agenda nao solicita LIGAR");
    }

    if (gAgendaDesligaRetry.active() &&
        (!retryAgendaAtiva || (retryAgendaValida && !retryMotorOff) ||
         (motorInputsInitialized && inputCopy.motorStatus))) {
      gAgendaDesligaRetry.cancel();
      ESP_LOGI(TAG_IO, "Novas tentativas de DESLIGAR canceladas: agenda nao solicita DESLIGAR ou motor ja desligado");
    }

    if (gPulseCtrl.agendaRetry && gPulseCtrl.step == PULSE_VALIDATING &&
        gPulseCtrl.type == PULSE_DESLIGA &&
        (!gAgendaDesligaRetry.active() || !retryAgendaValida || !entradasValidas)) {
      ESP_LOGW(TAG_IO, "Nova tentativa de DESLIGAR cancelada: condicoes da agenda invalidas");
      gPulseCtrl.type = PULSE_NONE;
      gPulseCtrl.step = PULSE_IDLE;
      gPulseCtrl.agendaRetry = false;
      tryStartPendingPulse();
    }

    if (gPulseCtrl.agendaRetry && gPulseCtrl.step == PULSE_VALIDATING &&
        gPulseCtrl.type == PULSE_LIGA &&
        (!gAgendaPulseRetry.active() || !retryAgendaValida || !retryNivelPermitido ||
         !entradasValidas)) {
      ESP_LOGW(TAG_IO, "Nova tentativa de LIGAR cancelada: condicoes da agenda ou nivel invalidas");
      gPulseCtrl.type = PULSE_NONE;
      gPulseCtrl.step = PULSE_IDLE;
      gPulseCtrl.agendaRetry = false;
      tryStartPendingPulse();
    }

    if (gAgendaPulseRetry.expired(millis()) &&
        !(gPulseCtrl.agendaRetry && gPulseCtrl.step == PULSE_VALIDATING)) {
      gAgendaPulseRetry.cancel();
      ESP_LOGE(TAG_IO, "Novas tentativas de LIGAR da agenda encerradas apos 10 minutos");
    }

    if (gAgendaDesligaRetry.expired(millis()) &&
        !(gPulseCtrl.agendaRetry && gPulseCtrl.step == PULSE_VALIDATING)) {
      gAgendaDesligaRetry.cancel();
      ESP_LOGE(TAG_IO, "Novas tentativas de DESLIGAR da agenda encerradas apos 10 minutos");
    }

    // Processa pulsos sem bloquear a task de I/O.
    processPulseController(entradasValidas);

    if (!motorInputsInitialized) {
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }

    bool agendaAtiva = !inputCopy.modoLocal && sch.remotoOuAgenda == 1;
    if (agendaAtiva != agendaAtivaAnterior) {
      agendaAtivaAnterior = agendaAtiva;
      agendaReconcilePending = agendaAtiva;
    } else if (agendaAtiva && nivelControleAtivoAnterior && !nivelControleAtivo) {
      agendaReconcilePending = true;
      ESP_LOGI(TAG_IO, "Controle de nivel desativado; reconciliacao da agenda pendente");
    }
    nivelControleAtivoAnterior = nivelControleAtivo;

    // Se está em modo local, não comanda via APP/agenda abaixo
    if (inputCopy.modoLocal) {
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }

    // Modo manual APP (também liberado em AGENDA enquanto o RTC estiver com falha)
    if (comandoManualPermitido) {
      if (cmd.forcaLiga) {
        if (requestPulse(PULSE_LIGA, "APP", true)) {
          manualMotorSolicitadoLigado = true;
        }
        cicloOFF = 0;
        ESP_LOGI(TAG_IO, "Pulso LIGAR solicitado pelo APP");
      }

      if (cmd.forcaDesliga) {
        manualMotorSolicitadoLigado = false;
        pulseDesliga("APP", true);
        cicloON = 0;
        ESP_LOGI(TAG_IO, "Pulso DESLIGAR solicitado pelo APP");
      }
    }

    // Modo agenda
    if (sch.remotoOuAgenda == 1) {
      bool diaAtivo = false;
      bool dentroHorario = false;
      bool motorOffEsperado = false;

      if (agendaReconcilePending &&
          (!entradaLida || !controladorLivreNaLeitura ||
           gPulseCtrl.step != PULSE_IDLE ||
           gPulseCtrl.pendingType != PULSE_NONE)) {
        vTaskDelay(pdMS_TO_TICKS(50));
        continue;
      }

      if (rtcErrorCopy ||
          !getScheduledMotorOff(sch, timeCopy, motorOffEsperado, diaAtivo, dentroHorario)) {
        if (nowMs - ultimoAvisoRtcAgendaMs >= 10000UL) {
          ESP_LOGW(TAG_IO, "RTC indisponivel ou horario invalido. Ignorando controle por agenda.");
          ultimoAvisoRtcAgendaMs = nowMs;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }

      ESP_LOGD(TAG_IO,
               "Agenda: diaAtivo=%d dentroHorario=%d secDay=%lu liga=%lu desliga=%lu dias=%s",
               diaAtivo,
               dentroHorario,
               (unsigned long)timeCopy.secDay,
               (unsigned long)sch.horaLigaSec,
               (unsigned long)sch.horaDesligaSec,
               sch.diasSemana);

      if (agendaReconcilePending) {
        if (inputCopy.motorStatus != motorOffEsperado) {
          // Verificação de nível antes de enviar pulso LIGAR
          bool bloqueadoPorNivel = false;
          if (!motorOffEsperado && nivelControleAtivo && nivelMedido < nivelMin) {
            // Pulso seria LIGAR, nível ativado, e nível abaixo do mínimo
            bloqueadoPorNivel = true;
            bloqueadoPorNivelLastReconcile = true;
            ESP_LOGW(TAG_IO, "Pulso LIGAR bloqueado (agenda): nível do valo (%.0d) abaixo do mínimo (%.0u)",
                     nivelMedido, (unsigned)nivelMin);
            //queueLogf("Aguardando o nível do valo subir...");
          }

          if (!bloqueadoPorNivel) {
            PulseType comando = motorOffEsperado ? PULSE_DESLIGA : PULSE_LIGA;
            if (!requestPulse(comando, "entrada agenda", false, comando == PULSE_LIGA, false,
                              comando == PULSE_DESLIGA)) {
              ESP_LOGW(TAG_IO, "Nao foi possivel solicitar pulso ao entrar em AGENDA");
              vTaskDelay(pdMS_TO_TICKS(50));
              continue;
            }
          }
        }

        cicloOFF = motorOffEsperado ? 1 : 0;
        cicloON = motorOffEsperado ? 0 : 1;
        agendaReconcilePending = false;
        ESP_LOGI(TAG_IO, "Reconciliacao AGENDA: esperado=%s  atual=%s",
                 motorOffEsperado ? "DESLIGADO" : "LIGADO",
                 inputCopy.motorStatus ? "DESLIGADO" : "LIGADO");
      }

      uint32_t retryNow = millis();
      uint8_t retrySlot = gAgendaPulseRetry.dueSlot(retryNow);
      if (retrySlot && !motorOffEsperado && retryNivelPermitido && entradaLida &&
          gPulseCtrl.step == PULSE_IDLE && gPulseCtrl.pendingType == PULSE_NONE) {
        gAgendaPulseRetry.markAttempt(retrySlot, retryNow);
        ESP_LOGI(TAG_IO, "Nova tentativa de LIGAR da agenda: janela %u de 10",
                 (unsigned)retrySlot);
        requestPulse(PULSE_LIGA, "agendamento", false, true, true);
      }

      uint8_t desligaSlot = gAgendaDesligaRetry.dueSlot(retryNow);
      if (desligaSlot && motorOffEsperado && entradaLida &&
          gPulseCtrl.step == PULSE_IDLE && gPulseCtrl.pendingType == PULSE_NONE) {
        gAgendaDesligaRetry.markAttempt(desligaSlot, retryNow);
        ESP_LOGI(TAG_IO, "Nova tentativa de DESLIGAR da agenda: janela %u de 10",
                 (unsigned)desligaSlot);
        requestPulse(PULSE_DESLIGA, "agendamento", false, false, true, true);
      }

      if (motorOffEsperado) {
        // Dentro do horário: DESLIGA
        for (; cicloOFF < 1; cicloOFF++) {
          requestPulse(PULSE_DESLIGA, "agendamento", false, false, false, true);
          cicloON = 0;
          ESP_LOGI(TAG_IO, "Pulso DESLIGAR solicitado por agendamento");
        }
      } else {
        // Fora do horário: LIGA
        for (; cicloON < 1; cicloON++) {
          // Verificação de nível antes de enviar pulso LIGAR
          if (nivelControleAtivo && nivelMedido < nivelMin) {
            bloqueadoPorNivelLastReconcile = true;
            ESP_LOGW(TAG_IO, "Pulso LIGAR bloqueado (agenda ciclo): nível do valo (%.0d) abaixo do mínimo (%.0u)",
                     nivelMedido, (unsigned)nivelMin);
            //queueLogf("Aguardando o nível do valo subir...");
            // Não avança cicloON para manter tentando quando nível subir
            break;
          } else {
            requestPulse(PULSE_LIGA, "agendamento", false, true);
            cicloOFF = 0;
            ESP_LOGI(TAG_IO, "Pulso LIGAR solicitado por agendamento");
          }
        }
      }
    }

    if (controleNivelPermitido && entradaLida) {
      FloatLevelSensorControl(nivelMedido, inputCopy.motorStatus,
                              nivelMin, nivelMax, nivelMinConfirmado,
                              nivelMaxConfirmado, ultimoPulsoNivel);
    }

    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

// =====================================================
// Task Display - Core 0
// =====================================================

static bool sendDisplayBufferInChunks()
{
  uint8_t *buffer = display.getBuffer();
  if (!buffer) {
    ESP_LOGE(TAG_DISPLAY, "Buffer do display indisponivel");
    return false;
  }

  static const uint8_t pageCount = 8;
  static const uint8_t chunkSize = 24;

  for (uint8_t page = 0; page < pageCount; page++) {
    for (uint8_t column = 0; column < 128; column += chunkSize) {
      uint8_t bytesToSend = min((int)chunkSize, 128 - (int)column);
      if (xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGW(TAG_DISPLAY, "Timeout ao obter mutex I2C para atualizar display");
        return false;
      }

      Wire.beginTransmission(OLED_ADDR);
      Wire.write((uint8_t)0x00);
      Wire.write((uint8_t)0x22);
      Wire.write(page);
      Wire.write(page);
      Wire.write((uint8_t)0x21);
      Wire.write(column);
      Wire.write(column + bytesToSend - 1);
      int err = Wire.endTransmission();

      if (err == 0) {
        Wire.beginTransmission(OLED_ADDR);
        Wire.write((uint8_t)0x40);
        size_t bytesWritten = Wire.write(&buffer[page * 128 + column], bytesToSend);
        err = Wire.endTransmission();
        if (bytesWritten != bytesToSend && err == 0) {
          err = -1;
        }
      }

      xSemaphoreGive(mtxI2C);

      if (err != 0) {
        ESP_LOGW(TAG_DISPLAY, "Falha ao atualizar bloco do display. Erro=%d", err);
        return false;
      }

      vTaskDelay(pdMS_TO_TICKS(1));
    }
  }

  return true;
}

void TaskDisplay(void *pv)
{
  LOG_TASK_START(TAG_DISPLAY);

  // Variável estática para guardar o segundo da última atualização válida
  static int ultimoSegundo = -1;
  // Tornar a variável static para manter o estado entre os loops
  static bool heartBeat = false;
  // Variável para controlar o tempo da última batida (em milissegundos)
  static uint32_t ultimoHeartbeatMs = 0;

  for (;;) {
    markAlive(lastAliveDisplay, millis());

    SystemTimeData t;
    RuntimeData r;

    if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
      t = gTime;
      r = gRun;
      xSemaphoreGive(mtxData);
    } else {
      ESP_LOGW(TAG_DISPLAY, "Timeout ao copiar dados compartilhados");
      vTaskDelay(pdMS_TO_TICKS(500)); // Reduzido para tentar novamente mais rápido em caso de falha
      continue;
    }
    
    // Variáveis de controle para decidir se precisamos atualizar o display
    bool segundoMudou = (t.sec != ultimoSegundo);
    bool meioSegundoPassou = (millis() - ultimoHeartbeatMs >= 500);

    // Condição: Atualiza se o segundo mudou OU se já passou 500ms desde o último pulso do coração
    if (segundoMudou || meioSegundoPassou) {
      display.clearDisplay();
      display.setTextColor(SSD1306_WHITE);

      // Hora
      display.setTextSize(2);
      display.setCursor(15, 0);

      if (t.hour < 10) display.print(' ');
      display.print(t.hour);
      display.print(":");

      if (t.min < 10) display.print('0');
      display.print(t.min);
      // Descomente abaixo se quiser exibir os segundos na tela também:
      display.print(":");
      if (t.sec < 10) display.print('0');
      display.print(t.sec);

      // Se a atualização foi motivada pelo tempo (500ms), invertemos o coração
      if (meioSegundoPassou) {
        heartBeat = !heartBeat; // Inverte o estado do heartBeat
        ultimoHeartbeatMs = millis();             // Reseta o cronômetro do heartbeat
      }

      // imprime o coração apenas se o segundo mudou, para não sobrecarregar o display
      /*
      if (heartBeat) {
        // Batida alta: Desenha o coração cheio na posição original
        display.setCursor(96, 3);
        display.write(3);
      } else {
        // Batida baixa: Você pode deixar vazio ou desenhar um caractere menor
        display.setCursor(96, 3);
        display.print(" ");
      }
      */

      // Temperatura
      display.setCursor(0, 50);
      display.cp437(true);
      display.print(r.temp);
      display.write(0xF8);

      // Modo
      display.setCursor(55, 28);
      display.print(r.modoText);

      // RSSI e estado Blynk
      display.setTextSize(1);
      display.setCursor(44, 57);
      display.print(r.rssi);
      display.print(" ");
      display.print(r.blynkStateText);

      // Símbolo Wi-Fi clássico: arcos abertos embaixo e ponto central.
      const int arcRadii[] = {7, 12, 17};
      const int arcCount = r.rssi >= -55 ? 3
                         : r.rssi >= -70 ? 2
                         : r.rssi >= -82 ? 1
                         : 0;
      const int centerX = 29;
      const int centerY = 40;
      const bool belowMinimum = !r.wifiConnected || r.rssi >= 0 || r.rssi < -82;
      display.fillCircle(centerX, centerY, 1, WHITE);
      for (int i = 0; i < (belowMinimum ? 3 : arcCount); i++) {
        for (int stroke = 0; stroke < 2; stroke++) {
          const int radius = arcRadii[i] - stroke;
          int previousX = centerX + (int)roundf(radius * cosf(36.0f * 0.0174533f));
          int previousY = centerY - (int)roundf(radius * sinf(36.0f * 0.0174533f));
          for (int degrees = 39; degrees <= 144; degrees += 3) {
            const float angle = degrees * 0.0174533f;
            const int x = centerX + (int)roundf(radius * cosf(angle));
            const int y = centerY - (int)roundf(radius * sinf(angle));
            display.drawLine(previousX, previousY, x, y, WHITE);
            previousX = x;
            previousY = y;
          }
        }
      }
      if (belowMinimum) {
        display.setTextColor(WHITE, BLACK);
        display.setCursor(centerX + arcRadii[2] - 5, centerY - arcRadii[2]);
        display.write("X"); // display.print(' X');
        display.setTextColor(WHITE);
      }

      // A montagem do quadro altera apenas o buffer RAM; o mutex protege a transmissao I2C.
      if (sendDisplayBufferInChunks()) {
        ultimoSegundo = t.sec;
      }
    }

    // IMPORTANTE: Reduzido de 1000ms para 50ms para que a Task verifique 
    // a mudança de segundo de forma responsiva sem prender o processador.
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

// =====================================================
// Task Modbus - Core 0
// =====================================================

void TaskModbus(void *pv) {
  LOG_TASK_START(TAG_MODBUS);

  // Instanciação do cliente eModbus associado à Serial1
  //ModbusClientRTU mbClient(Serial1);
  // Inicializa a porta serial com os pinos e baudrate definidos (ajuste se necessário)
  //Serial1.begin(9600, SERIAL_8N1, 14, 27);
  
  // Inicializa o cliente eModbus
  mbClient.begin(Serial1);

  // linha abaixo comentada para evitar log desnecessário durante a inicialização
  //ESP_LOGI(TAG_MODBUS, "RS-485 iniciado em Serial1 RX=14 TX=27 baud=9600 slave=1");

  static bool lastModbusError = false;  // Rastreia o estado anterior do erro
  PhaseVoltageMonitor phaseVoltageMonitor;

  for (;;) {
    TickType_t cycleStart = xTaskGetTickCount();
    markAlive(lastAliveModbus, millis());

    // Executa a requisição síncrona (bloqueia apenas esta Task até responder ou dar timeout)
    // Parâmetros: token (millis), serverID (1), functionCode (READ_HOLD_REG), endereço (0x100), quantidade (9)
    //ModbusMessage response = mbClient.syncRequest(millis(), 1, READ_HOLD_REG, 0x100, 9);
    ModbusMessage response = mbClient.syncRequest(millis(), 1, 0x03, 0x100, 9);

    ModbusData mb;
    memset(&mb, 0, sizeof(mb));
    
    // Obtém o código de erro retornado pela eModbus
    Error err = response.getError();
    if (err == SUCCESS && (response.size() != 21 || response[2] != 18)) {
      err = PACKET_LENGTH_ERROR;
    }
    mb.status = err;

    if (err == SUCCESS) {
      uint16_t reg[9];

      // O eModbus armazena a resposta bruta em formato de vetor.
      // No frame RTU de resposta do código 0x03, os dados úteis começam no offset 3:
      // [0]=Slave ID, [1]=Função, [2]=Contagem de Bytes, [3...]=Registradores (High/Low)
      // O método .get() converte automaticamente de Big-Endian (Modbus) para Little-Endian (ESP32)
      for (int i = 0; i < 9; i++) {
        response.get(3 + (i * 2), reg[i]);
      }

      // Aplica as suas equações matemáticas originais com base nos registradores lidos
      mb.vR   = reg[0] / 100.0f;
      mb.vS   = reg[1] / 100.0f;
      mb.vT   = reg[2] / 100.0f;
      mb.iR   = (reg[3] / 100.0f); // - 10;
      mb.iS   = (reg[4] / 100.0f); // - 5;
      mb.iT   = (reg[5] / 100.0f); // - 7;
      mb.pR   = reg[6] / 1000.0f;
      mb.pS   = reg[7] / 1000.0f;
      mb.pT   = reg[8] / 1000.0f;
      if (enable_phaseLossDetected) {
        bool previousPhaseLoss = phaseVoltageMonitor.detected();
        mb.phaseLossDetected = phaseVoltageMonitor.update(mb.vR, mb.vS, mb.vT, millis());
        if (mb.phaseLossDetected != previousPhaseLoss) {
          queueLogf(mb.phaseLossDetected ? "Falta de fase detectada pelo sistema!" :
                                          "Fases normalizadas no sistema");
        }
      }

      // imprime os valores lidos no log para monitoramento
      /*
      ESP_LOGI(TAG_MODBUS,
               "RS-485 OK | V %.2f %.2f %.2f | I %.2f %.2f %.2f | P %.2f %.2f %.2f",
               mb.vR, mb.vS, mb.vT,
               mb.iR, mb.iS, mb.iT,
               mb.pR, mb.pS, mb.pT);
      */
      
      // Se estava em erro e agora voltou ao normal, envia log uma vez
      if (lastModbusError) {
        queueLogf("RS-485 restaurado com sucesso");
        ESP_LOGI(TAG_MODBUS, "RS-485 restaurado");
        lastModbusError = false;
      }
    } else {
      if (enable_phaseLossDetected) {
        phaseVoltageMonitor.cancelPending();
        mb.phaseLossDetected = phaseVoltageMonitor.detected();
      }
      // O ModbusError(err).toStr() converte o código hexadecimal em uma string legível (ex: "TIMEOUT")
      //ESP_LOGW(TAG_MODBUS, "Falha leitura RS-485. Erro: %s", (const char *)ModbusError(err));
      
      // Envia log apenas na primeira vez que o erro ocorre
      if (!lastModbusError) {
        // O ModbusError(err).toStr() converte o código hexadecimal em uma string legível (ex: "TIMEOUT")
        ESP_LOGW(TAG_MODBUS, "Falha leitura RS-485. Erro: %s", (const char *)ModbusError(err));

        queueLogf("RS-485 em falha: %s", (const char *)ModbusError(err));
        lastModbusError = true;
      }
    }

    // Gravação segura dos dados tratados na struct global utilizando seu Semáforo
    if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
      gModbus = mb;
      xSemaphoreGive(mtxData);
    } else {
      ESP_LOGW(TAG_MODBUS, "Timeout ao gravar dados Modbus compartilhados");
    }

    TickType_t elapsed = xTaskGetTickCount() - cycleStart;
    TickType_t period = pdMS_TO_TICKS(200);
    vTaskDelay(elapsed < period ? period - elapsed : 1);
  }
}

// =====================================================
// Task Supervisor - Core 0
// =====================================================

void TaskSupervisor(void *pv) {
   LOG_TASK_START(TAG_SUPERVISOR);

   // O pino agora é controlado pelo driver RMT (configurado no setupRMTWatchdog)
   // Não é mais necessário usar pinMode(HEARTBEAT_PIN, OUTPUT) aqui.

   // Contador para controlar a checagem do Watchdog a cada 1 segundo
   uint8_t ciclosWatchdog = 0; 
  bool logForceResetJaEnviado = false;

   for (;;) {
      // Roda a cada 250ms - só faz a checagem a cada 4 ciclos (4 x 250ms = 1000ms = 1s)
      ciclosWatchdog++;
      if (ciclosWatchdog >= 4) {
         ciclosWatchdog = 0; // Reseta o contador

         uint32_t now = millis();
         AliveSnapshot alive = getAliveSnapshot();

         // 1. Captura o estado atual do Blynk para avaliar a saúde do sistema
         State estadoBlynkAtual = BlynkState::get();
         uint32_t estadoBlynkNum = (uint32_t)estadoBlynkAtual;
         
         // Ignora falha de RTC/Timeout enquanto Blynk estiver em configuração/espera por Wi-Fi
         bool blynkEmConfiguracao = (estadoBlynkNum == 0 || estadoBlynkNum == 1); // WAIT CONFIG / CONFIG
         bool blynkRodandoOnline  = getBlynkOnline();

         // Verifica status do RTC de forma thread-safe
         bool rtcError = false;
         if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
            rtcError = gRun.rtcError;
            xSemaphoreGive(mtxData);
         }

         bool rtcErrorEfetivo = rtcError && !blynkEmConfiguracao;
         /* faz isso nas linhas abaixo... ESP_LOGE(TAG_WDT, "  -> ERRO: RTC_I2C sem resposta física");
         if (rtcErrorEfetivo) {
            ESP_LOGE(TAG_WDT, "Erro crítico no RTC, não respondendo. WDT nao sera alimentado.");
            queueLogf("Erro crítico no RTC!");
         }
         */
         // 2. Cálculo de Saúde isolado para evitar divergências nos logs
        bool blynkSaudavel =  blynkEmConfiguracao || blynkRodandoOnline || (now - alive.blynk < 180000UL);

         bool ok = 
            !rtcErrorEfetivo &&
            blynkSaudavel &&
          (now - alive.io      < 10000UL) &&  // 10 segundos para IO
          (now - alive.rtc     < 50000UL) &&  // 50 segundos para RTC
          (now - alive.display < 15000UL) &&  // 15 segundos para Display
          (now - alive.modbus  < 30000UL);    // 30 segundos para Modbus

        // Em reset forçado, não alimente WDT e não execute diagnóstico pesado.
        if (gForceRtcWdtReset) {
          if (!logForceResetJaEnviado) {
            ESP_LOGW(TAG_WDT, "Reset forcado ativo: Supervisor em modo passivo aguardando RTC WDT");
            logForceResetJaEnviado = true;
          }
        }
        // Gera pulso de heartbeat (20ms via RMT) apenas quando o sistema está saudável
        else if (ok) {
            sendHeartbeatPulse();
            rtc_wdt_feed();
            ESP_LOGD(TAG_WDT, "Watchdog alimentado - Pulso OK (20ms via RMT)");
         } else {
            // Se o sistema falhar, o hardware externo vai resetar o ESP32 (linhas do RMT ficam em LOW por padrão)
            ESP_LOGE(TAG_WDT, "ERRO: Task timeout geral detectado! Analisando culpados:");

            // Impressão individualizada e limpa por linhas no console
            if (rtcErrorEfetivo) {
               ESP_LOGE(TAG_WDT, "  -> ERRO: RTC_I2C sem resposta física");
            }
            if (!blynkSaudavel) {
              ESP_LOGE(TAG_WDT, "  -> ERRO: Blynk timeout (%lums)", (unsigned long)(now - alive.blynk));
            }
            if ((now - alive.io) >= 10000UL) {
              ESP_LOGE(TAG_WDT, "  -> ERRO: IO timeout (%lums)", (unsigned long)(now - alive.io));
            }
            if ((now - alive.rtc) >= 50000UL) {
              ESP_LOGE(TAG_WDT, "  -> ERRO: RTC task timeout (%lums)", (unsigned long)(now - alive.rtc));
            }
            if ((now - alive.display) >= 15000UL) {
              ESP_LOGE(TAG_WDT, "  -> ERRO: Display timeout (%lums)", (unsigned long)(now - alive.display));
            }
            if ((now - alive.modbus) >= 30000UL) {
              ESP_LOGE(TAG_WDT, "  -> ERRO: Modbus timeout (%lums)", (unsigned long)(now - alive.modbus));
            }
            
            // --- Identifica dinamicamente as tasks para a telemetria remota com proteção de estouro ---
            char tasksTravadas[64] = ""; 

            if (rtcErrorEfetivo)                      strncat(tasksTravadas, "RTC_I2C! ", sizeof(tasksTravadas) - strlen(tasksTravadas) - 1);
            if (!blynkSaudavel)                       strncat(tasksTravadas, "Blynk! ",   sizeof(tasksTravadas) - strlen(tasksTravadas) - 1);
            if ((now - alive.io)      >= 10000UL)  strncat(tasksTravadas, "IO! ",      sizeof(tasksTravadas) - strlen(tasksTravadas) - 1);
            if ((now - alive.rtc)     >= 50000UL)  strncat(tasksTravadas, "RTC! ",     sizeof(tasksTravadas) - strlen(tasksTravadas) - 1);
            if ((now - alive.display) >= 15000UL)  strncat(tasksTravadas, "Display! ", sizeof(tasksTravadas) - strlen(tasksTravadas) - 1);
            if ((now - alive.modbus)  >= 30000UL)  strncat(tasksTravadas, "Modbus! ",  sizeof(tasksTravadas) - strlen(tasksTravadas) - 1);

            // Envia para o log remoto/fila especificando o culpado exato
            static uint32_t ultimoLogSupervisorMs = 0;
            if (ultimoLogSupervisorMs == 0 || (now - ultimoLogSupervisorMs) >= 10000UL) {
              queueLogf("Supervisor timeout: %s", tasksTravadas);
              ultimoLogSupervisorMs = now;
            }
         }

         // 3. Atualização das variáveis globais de telemetria de forma segura
         if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
            gRun.wifiConnected = WiFi.status() == WL_CONNECTED;
            gRun.rssi = WiFi.RSSI();
            gRun.temp = ((temprature_sens_read() - 32) / 1.8) - calTemp; 
            gRun.blynkState = estadoBlynkAtual; 
            updateBlynkStateText(gRun.blynkState, gRun.blynkStateText, sizeof(gRun.blynkStateText));
            xSemaphoreGive(mtxData);
         }
      }
      // Bloqueia a task por 250ms liberando o processador
      vTaskDelay(pdMS_TO_TICKS(250)); 
   }
}

// =====================================================
// Saídas PCF8574
// =====================================================

bool writeOutputPLC()
{
  // era 100ms, aumentei para 200ms para dar mais tempo na leitura I2C do PCF
  if (xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(200)) == pdTRUE) {
    Wire.beginTransmission(PCF_OUTPUT_ADDR);
    Wire.write(output_PLC);
    int err = Wire.endTransmission();

    xSemaphoreGive(mtxI2C);

    if (err != 0) {
      ESP_LOGW(TAG_IO, "Falha escrita PCF saida. Erro=%d output=0x%02X", err, output_PLC);
      return false;
    } else {
      ESP_LOGD(TAG_IO, "PCF saida atualizado: 0x%02X", output_PLC);
      return true;
    }
  } else {
    TaskHandle_t mutexOwner = xSemaphoreGetMutexHolder(mtxI2C);
    const char *ownerName = mutexOwner ? pcTaskGetName(mutexOwner) : "desconhecido";
    ESP_LOGW(TAG_IO, "Timeout ao acessar I2C para escrita PCF saida; mutex em uso por: %s",
             ownerName);
    return false;
  }
}

void prepareOutputsForOTA()
{
  otaInProgress = true;
  output_PLC |= (1 << 5);
  if (!writeOutputPLC()) {
    ESP_LOGE(TAG_IO, "Falha ao desligar o rele 6 antes da atualizacao OTA");
  }
}

int outputValve(int nivelRaw, int nivelEscalonado, bool forcarZero)
{
  // Realiza o cálculo do nível considerando a média móvel das últimas amostras
  const int qtdAmostras = 10;  // Define a quantidade de amostras como uma constante local

  // O compilador aceita constantes para definir o tamanho de arrays estáticos
  static int amostras[qtdAmostras] = {0};
  static uint8_t indice = 0;
  static uint8_t totalAmostras = 0;
  static int soma = 0;
  static uint32_t lastLogMs = 0;

  // Inicializa as variáveis locais com valores padrão seguros antes do Mutex
  bool manualValveLocal = false;
  int  adjValveLocal    = 50;
  int  minValveLocal    = 0;
  int  maxValveLocal    = 100;

  // Tenta obter o Mutex. Se falhar, usa os valores padrão acima com segurança
  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(20)) == pdTRUE) {
    manualValveLocal = manualValve;
    adjValveLocal = adjValve;
    minValveLocal = minValve;
    maxValveLocal = maxValve;
    xSemaphoreGive(mtxData);
  }

  nivelEscalonado = constrain(nivelEscalonado, 0, 100);

  // Remove a amostra antiga antes de substituir no buffer circular
  soma -= amostras[indice];
  amostras[indice] = nivelEscalonado;
  soma += amostras[indice];

  // Atualiza a quantidade de amostras ANTES do cálculo da média móvel
  if (totalAmostras < qtdAmostras) {
    totalAmostras++;
  }
  indice = (indice + 1) % qtdAmostras;

  // PROTEÇÃO DIVISÃO POR ZERO: Garante que o divisor seja no mínimo 1
  int divisor = (totalAmostras == 0) ? 1 : totalAmostras;
  int nivelMediaMovel = soma / divisor;

  int dacValue = 0;
  if (manualValveLocal) {                         // True = Modo Manual: DAC segue diretamente o ajuste manual do APP
    int adjConstrain = constrain(adjValveLocal, 0, 100);
    //dacValue = map(adjConstrain, 0, 100, 127, 0);
    dacValue = map(adjConstrain, 0, 100, 0, 127); // Se quiser inverter, use esta linha em vez da anterior

  } else {
    // Modo Automático:
    // Usa adjValveLocal como ponto central e aplica variação inversamente
    // proporcional ao nível, limitada entre minValveLocal e maxValveLocal.
    int valveMin = min(minValveLocal, maxValveLocal);  // trava de segurança para garantir que min seja sempre menor que max
    int valveMax = max(minValveLocal, maxValveLocal);  // trava de segurança para garantir que max seja sempre maior que min
    int valveAdj = constrain(adjValveLocal, valveMin, valveMax);    // trava para garantir que adj esteja sempre entre min e max
    int valvePercent = valveAdj;
     
    if (nivelMediaMovel <= 50) {
      // Nível baixo -> aumenta abertura em direção ao máximo
      valvePercent = valveAdj + ((50 - nivelMediaMovel) * (valveMax - valveAdj)) / 50;
    } else {
      // Nível alto -> reduz abertura em direção ao mínimo
      valvePercent = valveAdj - ((nivelMediaMovel - 50) * (valveAdj - valveMin)) / 50;
    }

    valvePercent = constrain(valvePercent, valveMin, valveMax);
    dacValue = map(valvePercent, 0, 100, 0, 127);
  }

  // Limita a saída dacValue por segurança entre 0 e a máxima de 127
  dacValue = constrain(dacValue, 0, 127);

  // If abaixo força a saida para o modo digital LOW, gerando 0V no pino DAC_OUTPUT_PIN.
  // Recebe o comando via "bloquearValvula" para forçar a saída a zero OU quando o dacValue for abaixo de 1.
  //ESP_LOGW(TAG_IO, "========================> DEBUG forcarZero: %s ", forcarZero ? "true" : "false");
  if (forcarZero || dacValue <= 1) {
    // ESP_LOGW(TAG_IO, "========================> DEBUG forcarZero: true");
    // Força o GPIO para GND enquanto forcarZero estiver ativo.
    dacDisable(DAC_OUTPUT_PIN);
    pinMode(DAC_OUTPUT_PIN, OUTPUT);
    digitalWrite(DAC_OUTPUT_PIN, LOW);
  } else {
    // ESP_LOGW(TAG_IO, "========================> DEBUG forcarZero: false");
    dacWrite(DAC_OUTPUT_PIN, dacValue);
  }

  // Compartilha o último valor aplicado ao DAC em escala percentual (0 a 100), para enviar ao Blynk.
  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(10)) == pdTRUE) {
    VoutValve = forcarZero ? 0 : constrain(map(dacValue, 0, 127, 0, 100), 0, 100);
    xSemaphoreGive(mtxData);
  } else {
    ESP_LOGW(TAG_IO, "Timeout ao atualizar VoutValve");
  }

  // Log temporário de diagnóstico (1x por segundo) para validação em campo.
  /*
  uint32_t nowMs = millis();
  if (nowMs - lastLogMs >= 3000) {
    lastLogMs = nowMs;
    ESP_LOGI(TAG_IO,
             "Valvula: ADC_RAW=%d nivel=%d media=%d",
             nivelRaw,
             nivelEscalonado,
             nivelMediaMovel);
    ESP_LOGI(TAG_IO,
             "Saida: forcarZero=%s tipo=%s DAC_calculado=%d/127 "
             "VoutValve=%d%% modoManual=%s",
             forcarZero ? "true" : "false",
             forcarZero ? "LOW (digital)" : "DAC",
             dacValue,
             forcarZero ? 0 : constrain(map(dacValue, 0, 127, 0, 100), 0, 100),
             manualValveLocal ? "true" : "false");
  } */

  return nivelMediaMovel;
}


void processPulseController(bool entradasValidas) {
  if (gPulseCtrl.step == PULSE_IDLE || gPulseCtrl.type == PULSE_NONE) {
    return;
  }

  TickType_t nowTick = xTaskGetTickCount();

  if (gPulseCtrl.step == PULSE_VALIDATING) {
    if ((nowTick - gPulseCtrl.startedAt) >= pdMS_TO_TICKS(2500)) {
      ESP_LOGW(TAG_IO,
               "Timeout de estabilizacao I2C. Pulso %s cancelado.",
               (gPulseCtrl.type == PULSE_LIGA) ? "LIGAR" : "DESLIGAR");
      scheduleAgendaRetryIfNeeded(gPulseCtrl.agendaLiga, gPulseCtrl.agendaDesliga);
      if (gPulseCtrl.phaseStopCommand) {
        queueLogf("Falha na parada por falta de fase: timeout I2C");
      }
      gPulseCtrl.type = PULSE_NONE;
      gPulseCtrl.step = PULSE_IDLE;
      tryStartPendingPulse();
      return;
    }

    // Mutex ocupado por outra task não indica barramento travado: só falha após esgotar as tentativas.
    bool barramentoOk = false;
    bool mutexObtido = false;
    for (uint8_t tentativa = 0; tentativa < 3 && !barramentoOk; tentativa++) {
      if (xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(100)) == pdTRUE) {
        mutexObtido = true;
        byte bytesRecebidos = Wire.requestFrom(0x68, 1);
        xSemaphoreGive(mtxI2C);
        barramentoOk = (bytesRecebidos > 0);
      }
      if (!barramentoOk && tentativa < 2) {
        vTaskDelay(pdMS_TO_TICKS(20));
      }
    }

    if (!barramentoOk) {
      if (mutexObtido) {
        ESP_LOGE(TAG_IO,
                 "### FALHA CRÍTICA: DS1307 SEM RESPOSTA NO I2C. PULSO %s ABORTADO! ###",
                 (gPulseCtrl.type == PULSE_LIGA) ? "LIGAR" : "DESLIGAR");
      } else {
        TaskHandle_t dono = xSemaphoreGetMutexHolder(mtxI2C);
        ESP_LOGE(TAG_IO,
                 "### FALHA: MUTEX I2C OCUPADO (%s). PULSO %s ABORTADO! ###",
                 dono ? pcTaskGetName(dono) : "desconhecido",
                 (gPulseCtrl.type == PULSE_LIGA) ? "LIGAR" : "DESLIGAR");
      }
      scheduleAgendaRetryIfNeeded(gPulseCtrl.agendaLiga, gPulseCtrl.agendaDesliga);
      if (gPulseCtrl.phaseStopCommand) {
        queueLogf("Falha na parada por falta de fase: I2C indisponível");
      }
      gPulseCtrl.type = PULSE_NONE;
      gPulseCtrl.step = PULSE_IDLE;
      tryStartPendingPulse();
      return;
    }

    if ((nowTick - gPulseCtrl.startedAt) >= pdMS_TO_TICKS(2000)) {
      if (gPulseCtrl.type == PULSE_LIGA) {
        bool phaseBlocked = true;
        if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) == pdTRUE) {
          phaseBlocked = !entradasValidas || gInputs.phaseLossExtern ||
                         gModbus.phaseLossDetected;
          xSemaphoreGive(mtxData);
        } else {
          ESP_LOGW(TAG_IO, "Timeout ao verificar fases; pulso LIGAR cancelado");
        }
        if (phaseBlocked) {
          if (gPulseCtrl.pendingType == PULSE_LIGA) {
            gPulseCtrl.pendingType = PULSE_NONE;
            gPulseCtrl.pendingReason[0] = '\0';
            gPulseCtrl.pendingAppCommand = false;
            gPulseCtrl.pendingAgendaLiga = false;
            gPulseCtrl.pendingAgendaDesliga = false;
            gPulseCtrl.pendingPhaseStopCommand = false;
          }
          ESP_LOGW(TAG_IO, "Pulso LIGAR cancelado: falta de fase ou entradas PCF indisponiveis");
          scheduleAgendaRetryIfNeeded(gPulseCtrl.agendaLiga, gPulseCtrl.agendaDesliga);
          gPulseCtrl.type = PULSE_NONE;
          gPulseCtrl.step = PULSE_IDLE;
          tryStartPendingPulse();
          return;
        }
      }
      bool salvarComandoApp = false;
      if (gPulseCtrl.appCommand) {
        if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(50)) != pdTRUE) {
          ESP_LOGW(TAG_IO, "Timeout ao verificar modo; pulso APP cancelado");
          gPulseCtrl.type = PULSE_NONE;
          gPulseCtrl.step = PULSE_IDLE;
          tryStartPendingPulse();
          return;
        }
        salvarComandoApp = !gInputs.modoLocal && gSchedule.remotoOuAgenda == 0;
        xSemaphoreGive(mtxData);
      }

      uint8_t pulseBit = (gPulseCtrl.type == PULSE_LIGA) ? 0 : 1;
      output_PLC &= ~(1 << pulseBit);
      if (!writeOutputPLC()) {
        output_PLC |= (1 << pulseBit);
        ESP_LOGE(TAG_IO, "Falha ao enviar pulso %s; comando nao salvo",
                 (gPulseCtrl.type == PULSE_LIGA) ? "LIGAR" : "DESLIGAR");
        scheduleAgendaRetryIfNeeded(gPulseCtrl.agendaLiga, gPulseCtrl.agendaDesliga);
        if (gPulseCtrl.phaseStopCommand) {
          queueLogf("Falha ao enviar parada por falta de fase");
        }
        gPulseCtrl.type = PULSE_NONE;
        gPulseCtrl.step = PULSE_IDLE;
        tryStartPendingPulse();
        return;
      }

      gPulseCtrl.pulseAt = nowTick;
      gPulseCtrl.step = PULSE_ACTIVE;

      if (gPulseCtrl.agendaLiga && gAgendaPulseRetry.active()) {
        gAgendaPulseRetry.cancel();
        ESP_LOGI(TAG_IO, "LIGAR da agenda aceito pelo PCF; novas tentativas encerradas");
      }
      if (gPulseCtrl.agendaDesliga && gAgendaDesligaRetry.active()) {
        gAgendaDesligaRetry.cancel();
        ESP_LOGI(TAG_IO, "DESLIGAR da agenda aceito pelo PCF; novas tentativas encerradas");
      }

      if (salvarComandoApp) {
        bool motorOff = gPulseCtrl.type == PULSE_DESLIGA;
        if (!preferences.begin("my-app", false)) {
          ESP_LOGE(TAG_NVS, "Falha ao abrir NVS para salvar comando do motor");
        } else {
          size_t bytesWritten = preferences.putBool("MemMotorState", motorOff);
          preferences.end();
          if (bytesWritten == 0) {
            ESP_LOGE(TAG_NVS, "Falha ao salvar comando do motor na NVS");
          } else {
            ultimoComandoMotorOff = motorOff;
            ESP_LOGI(TAG_NVS, "Comando do motor gravado na NVS: %s",
                     motorOff ? "DESLIGAR" : "LIGAR");
          }
        }
      }
    }
    return;
  }

  if (gPulseCtrl.step == PULSE_ACTIVE) {
    if ((nowTick - gPulseCtrl.pulseAt) >= pdMS_TO_TICKS(1000)) {
      uint8_t pulseBit = (gPulseCtrl.type == PULSE_LIGA) ? 0 : 1;
      output_PLC |= (1 << pulseBit);
      if (!writeOutputPLC()) {
        if (!gPulseCtrl.releaseErrorReported) {
          queueLogf("Falha ao finalizar pulso %s", gPulseCtrl.type == PULSE_LIGA ? "LIGAR" : "DESLIGAR");
          gPulseCtrl.releaseErrorReported = true;
        }
        return;
      }

      queueLogf("Pulso %s por %s", (gPulseCtrl.type == PULSE_LIGA) ? "LIGAR" : "DESLIGAR", gPulseCtrl.reason);
      ESP_LOGI(TAG_IO,
               "Pulso %s finalizado com sucesso. Motivo=%s",
               (gPulseCtrl.type == PULSE_LIGA) ? "LIGAR" : "DESLIGAR",
               gPulseCtrl.reason);

      gPulseCtrl.type = PULSE_NONE;
      gPulseCtrl.step = PULSE_IDLE;
      tryStartPendingPulse();
    }
  }
}

void pulseLiga(const char *motivo, bool appCommand) {
  requestPulse(PULSE_LIGA, motivo, appCommand);
}

void pulseDesliga(const char *motivo, bool appCommand) {
  requestPulse(PULSE_DESLIGA, motivo, appCommand);
}


// =====================================================
// Logs para Serial via esp_log e para Blynk via fila
// =====================================================

void queueLogf(const char *fmt, ...)
{
  if (!qLog) return;

  LogMessage msg;
  memset(&msg, 0, sizeof(msg));

  va_list args;
  va_start(args, fmt);
  vsnprintf(msg.text, sizeof(msg.text), fmt, args);
  va_end(args);

  ESP_LOGI(TAG_BLYNK, "%s", msg.text);

  if (xQueueSend(qLog, &msg, 0) != pdTRUE) {
    ESP_LOGW(TAG_BLYNK, "Fila de logs cheia. Mensagem descartada: %s", msg.text);
  }
}

// =====================================================
// RTC via NTP
// =====================================================

bool setRTCFromNTP() // Alterado de void para bool
{
  struct tm timeinfo;

  ESP_LOGI(TAG_RTC, "Solicitando data/hora via NTP");

  if (!getLocalTime(&timeinfo)) {
    ESP_LOGW(TAG_RTC, "Falha ao sincronizar NTP");
    queueLogf("Falha sincronismo NTP");
    return false; // Retorna falso se falhar a internet/NTP
  }

  int ye = timeinfo.tm_year + 1900;
  int mo = timeinfo.tm_mon + 1;
  int da = timeinfo.tm_mday;

  int ho = timeinfo.tm_hour;
  int mi = timeinfo.tm_min;
  int se = timeinfo.tm_sec;   // era int se = timeinfo.tm_sec + 1;

  ESP_LOGI(TAG_RTC,
           "Hora NTP recebida: %02d/%02d/%04d %02d:%02d:%02d",
           da, mo, ye, ho, mi, se);

  if (xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(1000)) == pdTRUE) {
    RTC.adjust(DateTime(ye, mo, da, ho, mi, se));
    xSemaphoreGive(mtxI2C);

    ESP_LOGI(TAG_RTC, "RTC DS1307 ajustado com sucesso");
  } else {
    ESP_LOGE(TAG_RTC, "Timeout ao tentar ajustar RTC via I2C");
    return false; // Retorna falso se falhar o barramento I2C
  }

  return true; // Retorna verdadeiro se tudo deu certo!
}

// =====================================================
// NVS
// =====================================================

void loadCounterAndMotorState(bool &memMotorState)
{
  preferences.begin("my-app", false);

  bool clearCounterPending = preferences.getBool("counterRSTClearPending", false);

  uint32_t counterRST = 0;
  if (clearCounterPending) {
    preferences.putUInt("counterRST", 0);
    preferences.putBool("counterRSTClearPending", false);
  } else {
    counterRST = preferences.getUInt("counterRST", 0);
    counterRST++;
    preferences.putUInt("counterRST", counterRST);
  }

  memMotorState = preferences.getBool("MemMotorState", true);

  preferences.end();

  if (xSemaphoreTake(mtxData, portMAX_DELAY) == pdTRUE) {
    gRun.counterRST = counterRST;
    gRun.sendResetLog = true;
    xSemaphoreGive(mtxData);
  }

  ultimoComandoMotorOff = memMotorState;

  ESP_LOGI(TAG_NVS,
           "NVS carregada: counterRST=%lu MemMotorState=%s",
           (unsigned long)counterRST,
           memMotorState ? "DESLIGADO" : "LIGADO");
}

void loadSettingsFromNVS()
{
  if (!preferences.begin("my-app", false)) {
    ESP_LOGE(TAG_NVS, "Falha ao abrir NVS para carregar configuracoes");
    return;
  }

  uint32_t liga    = preferences.getUInt("HoraLigaPGM", 0);
  uint32_t desliga = preferences.getUInt("HoraDESLigaPGM", 0);
  int modo         = preferences.getUInt("RemotoOuAgenda", 0);
  String dias      = preferences.getString("DiaSemPGM", "NULL");
  uint8_t floatLevelMin = preferences.getUChar("floatLvlMin", 0);
  uint8_t floatLevelMax = preferences.getUChar("floatLvlMax", 0);
  bool floatLevelControl = preferences.getBool("floatLvlCtrl", false);

  preferences.end();

  if (xSemaphoreTake(mtxData, portMAX_DELAY) == pdTRUE) {
    gSchedule.horaLigaSec    = liga;
    gSchedule.horaDesligaSec = desliga;
    gSchedule.remotoOuAgenda = modo;

    strncpy(gSchedule.diasSemana, dias.c_str(), sizeof(gSchedule.diasSemana) - 1);
    gSchedule.diasSemana[sizeof(gSchedule.diasSemana) - 1] = '\0';

    strncpy(gRun.modoText, "START", sizeof(gRun.modoText) - 1);
    gRun.modoText[sizeof(gRun.modoText) - 1] = '\0';
    Float_Level_MIN = floatLevelMin;
    Float_Level_MAX = floatLevelMax;
    Float_Level_CNTRL_Status_ON_OFF = floatLevelControl;

    xSemaphoreGive(mtxData);
  }

  ESP_LOGI(TAG_NVS,
           "Agenda NVS: liga=%lu desliga=%lu modo=%d dias=%s",
           (unsigned long)liga,
           (unsigned long)desliga,
           modo,
           dias.c_str());
  ESP_LOGI(TAG_NVS,
           "Limites Float Level carregados: MIN=%u MAX=%u",
           (unsigned)floatLevelMin,
           (unsigned)floatLevelMax);
  ESP_LOGI(TAG_NVS, "Controle de nivel carregado: %s", floatLevelControl ? "ATIVADO" : "DESATIVADO");
}

void saveFloatLevelControlToNVS(bool ativo)
{
  Preferences floatLevelPreferences;
  if (!floatLevelPreferences.begin("my-app", false)) {
    ESP_LOGE(TAG_NVS, "Falha ao abrir NVS para salvar controle de nivel");
    return;
  }

  size_t bytesWritten = floatLevelPreferences.putBool("floatLvlCtrl", ativo);
  floatLevelPreferences.end();
  if (bytesWritten != sizeof(uint8_t)) {
    ESP_LOGE(TAG_NVS, "Falha ao salvar controle de nivel na NVS");
    return;
  }

  ESP_LOGI(TAG_NVS, "Controle de nivel salvo na NVS: %s", ativo ? "ATIVADO" : "DESATIVADO");
}

void saveScheduleToNVS()
{
  ScheduleData s;

  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(100)) == pdTRUE) {
    s = gSchedule;
    xSemaphoreGive(mtxData);
  } else {
    ESP_LOGW(TAG_NVS, "Timeout ao copiar agenda para salvar NVS");
    return;
  }

  preferences.begin("my-app", false);

  preferences.putUInt("HoraLigaPGM", s.horaLigaSec);
  preferences.putUInt("HoraDESLigaPGM", s.horaDesligaSec);
  preferences.putString("DiaSemPGM", s.diasSemana);

  preferences.end();

  ESP_LOGI(TAG_NVS,
           "Agenda salva NVS: liga=%lu desliga=%lu dias=%s",
           (unsigned long)s.horaLigaSec,
           (unsigned long)s.horaDesligaSec,
           s.diasSemana);
}

void saveModoToNVS()
{
  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(100)) != pdTRUE) {
    ESP_LOGW(TAG_NVS, "Timeout ao copiar modo para salvar NVS");
    return;
  }

  int modo = gSchedule.remotoOuAgenda;
  Preferences modePreferences;
  if (!modePreferences.begin("my-app", false)) {
    xSemaphoreGive(mtxData);
    ESP_LOGE(TAG_NVS, "Falha ao abrir NVS para salvar modo");
    return;
  }
  size_t bytesWritten = modePreferences.putUInt("RemotoOuAgenda", modo);
  modePreferences.end();
  xSemaphoreGive(mtxData);

  if (bytesWritten == 0) {
    ESP_LOGE(TAG_NVS, "Falha ao salvar modo na NVS");
    return;
  }

  ESP_LOGI(TAG_NVS, "Modo salvo NVS: %d", modo);
}

void saveValveToNVS()
{
  int minLocal = 0;
  int adjValveLocal = 127;
  int maxLocal = 100;
  bool manualLocal = false;

  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(100)) == pdTRUE) {
    manualLocal = manualValve;
    minLocal = minValve;
    adjValveLocal = adjValve;
    maxLocal = maxValve;
    xSemaphoreGive(mtxData);
  } else {
    ESP_LOGW(TAG_NVS, "Timeout ao copiar calibracao da valvula para NVS");
    return;
  }

  preferences.begin("my-app", false);
  preferences.putBool("manualValve", manualLocal);
  preferences.putInt("valveMin", minLocal);
  preferences.putInt("valveCenter", adjValveLocal);
  preferences.putInt("valveMax", maxLocal);
  preferences.end();

  ESP_LOGI(TAG_NVS,
           "Valvula salva NVS: manual=%d min=%d center=%d max=%d",
           manualLocal ? 1 : 0,
           minLocal,
           adjValveLocal,
           maxLocal);
}

void loadValveFromNVS()
{
  int minLocal = 0;
  int adjValveLocal = 127;
  int maxLocal = 100;
  bool manualLocal = false;

  preferences.begin("my-app", false);
  manualLocal = preferences.getBool("manualValve", false);
  minLocal = preferences.getInt("valveMin", 0);
  adjValveLocal = preferences.getInt("valveCenter", 127);
  maxLocal = preferences.getInt("valveMax", 100);
  preferences.end();

  if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(100)) == pdTRUE) {
    manualValve = manualLocal;
    minValve = minLocal;
    adjValve = adjValveLocal;
    maxValve = maxLocal;
    xSemaphoreGive(mtxData);
  } else {
    ESP_LOGW(TAG_NVS, "Timeout ao restaurar calibracao da valvula da NVS");
    return;
  }

  ESP_LOGI(TAG_NVS,
           "Valvula proposicional carregada NVS: Modo=%s min=%d center=%d max=%d",
           manualLocal ? "MANUAL" : "AUTO",
           minLocal,
           adjValveLocal,
           maxLocal);
}

// =====================================================
// Watchdog
// =====================================================

void initRtcWdt()
{
  ESP_LOGI(TAG_WDT, "Configurando RTC Watchdog timeout=%lu ms", (unsigned long)WDT_TIMEOUT);

  rtc_wdt_protect_off();
  rtc_wdt_set_stage(RTC_WDT_STAGE0, RTC_WDT_STAGE_ACTION_RESET_RTC);
  rtc_wdt_set_time(RTC_WDT_STAGE0, WDT_TIMEOUT);
  rtc_wdt_enable();
  rtc_wdt_protect_on();

  ESP_LOGI(TAG_WDT, "RTC Watchdog habilitado");
}

const char *resetReasonName(esp_reset_reason_t r)
{
  switch (r) {
    case ESP_RST_UNKNOWN:   return "UNKNOWN RESET";
    case ESP_RST_POWERON:   return "POWER ON RESET";
    case ESP_RST_EXT:       return "EXTERN PIN RESET";
    case ESP_RST_SW:        return "SOFTWARE REBOOT";
    case ESP_RST_PANIC:     return "CRASH RESET";
    case ESP_RST_INT_WDT:   return "INTERRUPT WATCHDOG";
    case ESP_RST_TASK_WDT:  return "TASK WATCHDOG";
    case ESP_RST_WDT:       return "RTC WATCHDOG";
    case ESP_RST_DEEPSLEEP: return "SLEEP RESET";
    case ESP_RST_BROWNOUT:  return "BROWNOUT RESET";
    case ESP_RST_SDIO:      return "RESET OVER SDIO";
    default:                return "";
  }
}

// =====================================================
// Blynk state text
// =====================================================

void updateBlynkStateText(uint32_t state, char *buffer, size_t len)
{
  const char *txt = "UNKNOWN";

  switch (state) {
    case 0: txt = "WAIT CONFIG"; break;
    case 1: txt = "CONFIG";      break;
    case 2: txt = "NET Conn";    break;
    case 3: txt = "CLOUD Conn";  break;
    case 4: txt = "RUNNING";     break;
    case 5: txt = "OTA";         break;
    case 6: txt = "STATION";     break;
    case 7: txt = "RESET CFG";   break;
    case 8: txt = "ERROR";       break;
    default: txt = "UNKNOWN";    break;
  }

  strncpy(buffer, txt, len - 1);
  buffer[len - 1] = '\0';
}

// =====================================================
// Mensagem de falha crítica
// =====================================================

void failMSG(String HW_status)
{
  ESP_LOGE(TAG_MAIN, "Falha critica de hardware: %s", HW_status.c_str());

  if (mtxI2C && xSemaphoreTake(mtxI2C, pdMS_TO_TICKS(500)) == pdTRUE) {
    display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
    display.clearDisplay();

    display.setTextSize(2);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(45, 7);
    display.println("R&M");

    display.setTextSize(1);
    display.setCursor(42, 27);
    display.println("Company");

    display.setCursor(15, 50);
    display.print("STOP: ");
    display.println(HW_status);

    display.display();

    xSemaphoreGive(mtxI2C);
  }

  // Para a execução. O RTC WDT fará o reset.
  while (1) {
    ESP_LOGE(TAG_MAIN, "Sistema parado por seguranca: %s", HW_status.c_str());
    delay(5000);
  }
}


// Função para TRAVAR o relógio (ativa o bit Clock Halt)
void travarRelogio() {
  Wire.beginTransmission(0x68); // Endereço I2C padrão do DS1307
  Wire.write(0x00);             // Aponta para o registrador 0x00 (Segundos)
  Wire.write(0x80);             // Escreve 0x80 (atribui 1 ao bit CH e zera os segundos)
  Wire.endTransmission();
  Serial.println("Relógio TRAVADO.");
}

// Função para DESTRAVAR o relógio (desativa o bit Clock Halt)
void destravarRelogio() {
  Wire.beginTransmission(0x68);
  Wire.write(0x00);             // Aponta para o registrador de segundos
  Wire.write(0x00);             // Escreve 0x00 (zera o bit CH e limpa os segundos)
  Wire.endTransmission();
  Serial.println("Relógio DESTRAVADO.");
}