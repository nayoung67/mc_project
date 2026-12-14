#include <Arduino.h>
#include <Adafruit_NeoPixel.h>
#include <DHT.h>

// ===== 핀 배치 =====
#define PIN_RELAY 2
#define PIN_LED 3 // Active Low: 5V - 1k - LED - D3
#define PIN_NEO 4
#define PIN_PWMA 5 // TB6612 PWMA (Timer0 PWM)
#define PIN_AIN1 6
#define PIN_AIN2 7
#define PIN_BUZZER 8
#define PIN_SERVO 9
#define ADC_POT 0 // A0
#define ADC_CDS 1 // A1
#define PIN_TRIG A2
#define PIN_ECHO A3
#define PIN_DHT A4
#define PIN_STBY A5

#define SW_MASK 0x3C // PB2~PB5 = D10~D13

#define RELAY_ON HIGH // LOW 트리거 모듈이면 두 값을 바꾸기
#define RELAY_OFF LOW

#define NUM_PIXELS 16
#define STANDBY_MS 60000UL
#define HOLD_MS 60000UL

// 두더지 잡기: 정면 기준 위쪽 8칸만 사용 (2칸씩 4구역)
// LED 번호는 코드 기준 0~15 (1번 LED = 0)
#define WHACK_START 16 // 가장 왼쪽 구역의 첫 LED (16번 LED)
#define WHACK_DIR -1   // 왼쪽 → 오른쪽으로 갈 때 번호가 작아짐: 16,15 | 14,13 | 12,11 | 10,9

// 메뉴의 레벨 표시: 13번 LED부터 레벨 수만큼 (13 → 12 → 11)
#define LEVEL_START 14
#define LEVEL_DIR -1

// 조도 → 링 밝기
#define LIGHT_DARK 150   // 이 값 이하면 최소 밝기
#define LIGHT_BRIGHT 850 // 이 값 이상이면 최대 밝기
#define BRIGHT_MIN 3
#define BRIGHT_MAX 80 // 링 최대 밝기 (너무 밝으면 더 낮추기)

// 서보 게이지 범위
#define GAUGE_MAX 90

// 초음파: 게임 중 이 거리(cm)보다 가까우면 게임 정지
#define STOP_CM 1

// 버튼 위치: 왼쪽부터 D13, D12, D11, D10 (비트 3, 2, 1, 0)
#define BTN_START 0x08   // D13: 게임 시작
#define BTN_LV_DOWN 0x04 // D12: 레벨 내리기
#define BTN_LV_UP 0x02   // D11: 레벨 올리기
#define BTN_MODE 0x01    // D10: 모드 전환

// ===== 프로토콜 =====
#define STX 0x02
#define ETX 0x03
#define MAX_LEN 16

enum {
  CMD_PING = 0x01,
  CMD_STATUS = 0x02,
  CMD_START = 0x10,
  CMD_STOP = 0x11,
  CMD_LEVEL = 0x12,
  CMD_GAMETIME = 0x13,
  CMD_FAN = 0x14,
  CMD_BRIGHT = 0x15,
  CMD_POWER = 0x16,
  CMD_HOLD = 0x17
};
enum {
  RSP_ACK = 0x80,
  RSP_NAK = 0x81,
  RSP_SENSOR = 0xA0,
  RSP_STATUS = 0xB0,
  EVT_HIT = 0x90,
  EVT_GAME = 0x91,
  EVT_STATE = 0x92,
  EVT_TICK = 0x93,
  EVT_MENU = 0x94
};
enum { ERR_LEN = 1, ERR_PARAM = 2, ERR_STATE = 3, ERR_CMD = 4 };

enum { ST_STANDBY, ST_MENU, ST_COUNTDOWN, ST_PLAYING, ST_RESULT };
enum { MODE_TIMING = 1, MODE_WHACK = 2 };

Adafruit_NeoPixel ring(NUM_PIXELS, PIN_NEO, NEO_GRBW + NEO_KHZ800); // RGB 링이면 NEO_GRB
DHT dht(PIN_DHT, DHT22);

// ===== 스위치 (PCINT0) =====
volatile uint8_t sw_flags = 0;
volatile uint8_t sw_prev = SW_MASK;
unsigned long sw_edge[4];

// ===== 상태 =====
uint8_t state = ST_MENU;
uint8_t mode = MODE_TIMING;
uint8_t level = 1;
uint8_t game_time = 30;
uint16_t score = 0;
uint16_t best[3] = {0, 0, 0};
bool new_best = false;
bool hold = false;
unsigned long hold_time = 0;
unsigned long state_time = 0;

// ===== 센서·장치 =====
float temp_c = NAN, hum = NAN;
uint16_t pot = 0, pot_ref = 0, light = 0, dist_cm = 0xFFFF;
uint8_t stop_count = 0, warn_count = 0;
unsigned long last_warn = 0;
unsigned long last_input = 0; // 마지막 버튼·PC 조작 시각 (60초 지나면 절전)
uint8_t power_on = 1;
uint8_t bright_auto = 1, bright_val = 60, bright_cur = 60;
uint8_t fan_auto = 1, fan_manual = 0, fan_speed = 0;
bool fan_hot = false;
uint8_t gauge_angle = 255;
unsigned long led_pulse_until = 0;

// ===== 게임 변수 =====
uint8_t cd_last;
uint8_t lives, t_pos, t_target;
uint16_t t_step;
unsigned long t_last;
int8_t mole = -1;
uint8_t last_mole = 255;
bool golden = false;
unsigned long mole_time, mole_up, next_mole, game_end;
uint8_t remain_sec;
uint32_t flash_color[4];
unsigned long flash_until[4];