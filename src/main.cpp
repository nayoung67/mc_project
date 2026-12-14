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

// ===== 소리 (논블로킹 시퀀서) =====
struct Note {
  uint16_t f;
  uint16_t ms;
};
const Note SND_SELECT[] = {{1319, 40}};
const Note SND_COUNT[] = {{880, 120}};
const Note SND_GO[] = {{1760, 250}};
const Note SND_HIT[] = {{1319, 50}, {1760, 70}};
const Note SND_GOLD[] = {{1568, 50}, {2093, 50}, {2637, 90}};
const Note SND_MISS[] = {{196, 160}};
const Note SND_TICK[] = {{1000, 40}};
const Note SND_OVER[] = {{784, 150}, {659, 150}, {523, 150}, {392, 350}};
const Note SND_BEST[] = {{523, 110}, {659, 110}, {784, 110}, {1047, 140},
                         {0, 60},    {784, 110}, {1047, 350}};
const Note SND_WAKE[] = {{523, 80}, {784, 120}};
const Note SND_STOP[] = {{1568, 120}};
const Note* snd_seq = NULL;
uint8_t snd_len = 0, snd_idx = 0;
unsigned long snd_last = 0, snd_wait = 0;
#define PLAY(s) play(s, sizeof(s) / sizeof(s[0]))

void play(const Note* s, uint8_t n) {
  snd_seq = s;
  snd_len = n;
  snd_idx = 0;
  snd_wait = 0;
  snd_last = millis();
}

void sound_update() {
  if (snd_seq == NULL)
    return;
  unsigned long now = millis();
  if (now - snd_last < snd_wait)
    return;
  if (snd_idx >= snd_len) {
    noTone(PIN_BUZZER);
    snd_seq = NULL;
    return;
  }
  Note n = snd_seq[snd_idx++];
  if (n.f)
    tone(PIN_BUZZER, n.f, n.ms > 15 ? n.ms - 10 : n.ms);
  else
    noTone(PIN_BUZZER);
  snd_last = now;
  snd_wait = n.ms;
}

void sound_stop() {
  snd_seq = NULL;
  noTone(PIN_BUZZER);
}

// ===== 패킷 송신 =====
void send_packet(uint8_t cmd, const uint8_t* data, uint8_t len) {
  Serial.write(STX);
  Serial.write(cmd);
  Serial.write(len);
  if (len)
    Serial.write(data, len);
  Serial.write(ETX);
}

void send_ack(uint8_t cmd) {
  send_packet(RSP_ACK, &cmd, 1);
}

void send_nak(uint8_t cmd, uint8_t err) {
  uint8_t d[2] = {cmd, err};
  send_packet(RSP_NAK, d, 2);
}

uint8_t info_value() {
  if (state != ST_PLAYING)
    return 0;
  return mode == MODE_TIMING ? lives : remain_sec;
}

void send_status() {
  uint8_t d[12] = {state,
                   mode,
                   level,
                   (uint8_t)(score >> 8),
                   (uint8_t)score,
                   info_value(),
                   game_time,
                   power_on,
                   (uint8_t)(bright_auto ? 0 : 1),
                   bright_cur,
                   (uint8_t)(fan_auto ? 0 : 1),
                   fan_speed};
  send_packet(RSP_STATUS, d, 12);
}

void send_sensor() {
  int16_t t = isnan(temp_c) ? 0x7FFF : (int16_t)(temp_c * 10);
  uint16_t h = isnan(hum) ? 0xFFFF : (uint16_t)(hum * 10);
  uint8_t d[10] = {(uint8_t)(t >> 8),
                   (uint8_t)t,
                   (uint8_t)(h >> 8),
                   (uint8_t)h,
                   (uint8_t)(light >> 8),
                   (uint8_t)light,
                   (uint8_t)(dist_cm >> 8),
                   (uint8_t)dist_cm,
                   fan_speed,
                   bright_cur};
  send_packet(RSP_SENSOR, d, 10);
}

void send_hit(uint8_t result, uint8_t button) {
  uint8_t d[4] = {result, button, (uint8_t)(score >> 8), (uint8_t)score};
  send_packet(EVT_HIT, d, 4);
}

void send_game(uint8_t kind) {
  uint8_t d[6] = {
      kind, mode, level, (uint8_t)(score >> 8), (uint8_t)score, (uint8_t)(new_best ? 1 : 0)};
  send_packet(EVT_GAME, d, 6);
}

void send_tick(uint8_t v) {
  send_packet(EVT_TICK, &v, 1);
}

void send_menu() {
  uint8_t d[3] = {mode, level, game_time};
  send_packet(EVT_MENU, d, 3);
}

void set_state(uint8_t s) {
  state = s;
  state_time = millis();
  send_packet(EVT_STATE, &s, 1);
}

// ===== 스위치 인터럽트 =====
ISR(PCINT0_vect) {
  uint8_t now = PINB & SW_MASK;
  uint8_t changed = sw_prev ^ now;
  uint8_t fell = sw_prev & ~now;
  sw_prev = now;
  unsigned long t = millis();
  for (uint8_t i = 0; i < 4; i++) {
    uint8_t bit = 1 << (i + 2);
    if (changed & bit) {
      if ((fell & bit) && t - sw_edge[i] >= 20)
        sw_flags |= (1 << i);
      sw_edge[i] = t;
    }
  }
}

void switch_init() {
  DDRB &= ~SW_MASK;
  PORTB |= SW_MASK;
  sw_prev = PINB & SW_MASK;
  PCICR |= (1 << PCIE0);
  PCMSK0 |= SW_MASK;
}

uint8_t take_switches() {
  noInterrupts();
  uint8_t f = sw_flags;
  sw_flags = 0;
  interrupts();
  return f;
}

// ===== ADC (레지스터 직접 제어) =====
void adc_init() {
  ADMUX = (1 << REFS0);
  ADCSRA = (1 << ADEN) | (1 << ADPS2) | (1 << ADPS1) | (1 << ADPS0);
}

uint16_t adc_read(uint8_t ch) {
  ADMUX = (ADMUX & 0xF0) | (ch & 0x0F);
  ADCSRA |= (1 << ADSC);
  while (ADCSRA & (1 << ADSC))
    ;
  uint8_t low = ADCL;
  uint8_t high = ADCH;
  return ((uint16_t)high << 8) | low;
}

// ===== 초음파 =====
uint16_t read_distance(unsigned long timeout) {
  digitalWrite(PIN_TRIG, LOW);
  delayMicroseconds(2);
  digitalWrite(PIN_TRIG, HIGH);
  delayMicroseconds(10);
  digitalWrite(PIN_TRIG, LOW);
  unsigned long t = pulseIn(PIN_ECHO, HIGH, timeout);
  if (t == 0)
    return 0xFFFF;
  return t / 58;
}

// ===== 팬 (TB6612) =====
uint8_t fan_auto_speed() {
  if (isnan(temp_c))
    return 0;
  if (!fan_hot && temp_c >= 27.0)
    fan_hot = true;
  else if (fan_hot && temp_c < 26.0)
    fan_hot = false;
  if (!fan_hot)
    return 0;
  float x = (temp_c - 26.0) / 6.0;
  if (x < 0)
    x = 0;
  if (x > 1)
    x = 1;
  return 120 + (uint8_t)(x * 135);
}

void fan_apply() {
  uint8_t s;
  if (!power_on)
    s = 0;
  else if (fan_auto)
    s = fan_auto_speed();
  else
    s = fan_manual;
  if (s == 0) {
    digitalWrite(PIN_AIN1, LOW);
    digitalWrite(PIN_AIN2, LOW);
    analogWrite(PIN_PWMA, 0);
  } else {
    digitalWrite(PIN_AIN1, HIGH);
    digitalWrite(PIN_AIN2, LOW);
    analogWrite(PIN_PWMA, s);
  }
  fan_speed = s;
}

// ===== 서보 (Timer1 Fast PWM, 모드 14, D9 = OC1A) =====
// 16MHz / 8 = 2MHz → 1틱 0.5us, ICR1 = 39999 → 20ms(50Hz)
// 0도 = 0.5ms = 1000틱, 180도 = 2.4ms = 4800틱
void servo_init() {
  DDRB |= (1 << PB1);
  TCCR1A = (1 << COM1A1) | (1 << WGM11);
  TCCR1B = (1 << WGM13) | (1 << WGM12) | (1 << CS11);
  ICR1 = 39999;
  OCR1A = 999;
}

void servo_write(uint8_t angle) {
  OCR1A = 999 + (uint32_t)angle * 3800 / 180;
}

void servo_start() {
  TCCR1A |= (1 << COM1A1);
}

void servo_stop() {
  TCCR1A &= ~(1 << COM1A1);
  PORTB &= ~(1 << PB1);
}

// ===== 밝기·서보·LED =====
void update_brightness() {
  if (!bright_auto) {
    bright_cur = bright_val;
    return;
  }
  uint16_t l = light < LIGHT_DARK ? LIGHT_DARK : (light > LIGHT_BRIGHT ? LIGHT_BRIGHT : light);
  int target = BRIGHT_MIN +
               (int32_t)(l - LIGHT_DARK) * (BRIGHT_MAX - BRIGHT_MIN) / (LIGHT_BRIGHT - LIGHT_DARK);
  int d = target - bright_cur;
  if (d > 0)
    bright_cur += (d + 1) / 2;
  else if (d < 0)
    bright_cur += (d - 1) / 2;
}

void gauge_set(uint8_t a) {
  if (a > GAUGE_MAX)
    a = GAUGE_MAX;
  if (a == gauge_angle)
    return;
  gauge_angle = a;
  if (power_on)
    servo_write(a);
}

void led_update(unsigned long now) {
  bool on;
  switch (state) {
  case ST_STANDBY:
    on = false;
    break;
  case ST_MENU:
    on = (now / 500) % 2;
    break;
  case ST_COUNTDOWN:
    on = (now / 100) % 2;
    break;
  default:
    on = true;
    break;
  }
  if (now < led_pulse_until)
    on = !on;
  digitalWrite(PIN_LED, on ? LOW : HIGH);
}
