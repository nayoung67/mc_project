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
#define STOP_CM 20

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

// ===== 상태 전환 =====
void go_menu() {
  stop_count = 0;
  gauge_set(0);
  set_state(ST_MENU);
  send_menu();
}

void start_countdown() {
  score = 0;
  new_best = false;
  cd_last = 255;
  set_state(ST_COUNTDOWN);
}

void start_play() {
  unsigned long now = millis();
  score = 0;
  for (uint8_t q = 0; q < 4; q++)
    flash_until[q] = 0;
  set_state(ST_PLAYING);
  send_game(0);
  if (mode == MODE_TIMING) {
    lives = 3;
    t_step = level == 1 ? 110 : (level == 2 ? 80 : 55);
    t_pos = 0;
    t_last = now;
    t_target = random(6, NUM_PIXELS);
    gauge_set(0);
    send_tick(lives);
  } else {
    game_end = now + game_time * 1000UL;
    remain_sec = game_time;
    mole = -1;
    last_mole = 255;
    next_mole = now + 600;
    gauge_set(GAUGE_MAX);
    send_tick(remain_sec);
  }
  PLAY(SND_GO);
}

void game_over() {
  new_best = score > best[mode];
  if (new_best)
    best[mode] = score;
  if (new_best)
    PLAY(SND_BEST);
  else
    PLAY(SND_OVER);
  send_game(1);
  set_state(ST_RESULT);
}

void abort_game() {
  sound_stop();
  new_best = false;
  send_game(2);
  go_menu();
}

void near_stop() {
  stop_count = 0;
  sound_stop();
  new_best = false;
  send_game(3);
  go_menu();
  PLAY(SND_STOP);
}

void enter_standby() {
  if (state == ST_PLAYING || state == ST_COUNTDOWN)
    abort_game();
  sound_stop();
  ring.clear();
  ring.show();
  power_on = 0;
  fan_apply();
  digitalWrite(PIN_STBY, LOW);
  digitalWrite(PIN_RELAY, RELAY_OFF);
  servo_stop();
  set_state(ST_STANDBY);
}

void wake_up() {
  digitalWrite(PIN_RELAY, RELAY_ON);
  power_on = 1;
  digitalWrite(PIN_STBY, HIGH);
  fan_apply();
  servo_start();
  gauge_angle = 255;
  last_input = millis();
  PLAY(SND_WAKE);
  go_menu();
}

// ===== 명령 처리 =====
bool in_game() {
  return state == ST_PLAYING || state == ST_COUNTDOWN;
}

void handle_packet(uint8_t cmd, const uint8_t* d, uint8_t len) {
  led_pulse_until = millis() + 60;
  last_input = millis();
  switch (cmd) {
  case CMD_PING:
    if (len != 0) {
      send_nak(cmd, ERR_LEN);
      return;
    }
    send_ack(cmd);
    break;

  case CMD_STATUS:
    if (len != 0) {
      send_nak(cmd, ERR_LEN);
      return;
    }
    send_status();
    break;

  case CMD_START:
    if (len != 2) {
      send_nak(cmd, ERR_LEN);
      return;
    }
    if (d[0] < MODE_TIMING || d[0] > MODE_WHACK || d[1] < 1 || d[1] > 3) {
      send_nak(cmd, ERR_PARAM);
      return;
    }
    if (in_game()) {
      send_nak(cmd, ERR_STATE);
      return;
    }
    send_ack(cmd);
    mode = d[0];
    level = d[1];
    if (state == ST_STANDBY)
      wake_up();
    else if (state == ST_RESULT)
      go_menu();
    else
      send_menu();
    start_countdown();
    break;

  case CMD_STOP:
    if (len != 0) {
      send_nak(cmd, ERR_LEN);
      return;
    }
    if (!in_game()) {
      send_nak(cmd, ERR_STATE);
      return;
    }
    send_ack(cmd);
    abort_game();
    break;

  case CMD_LEVEL:
    if (len != 1) {
      send_nak(cmd, ERR_LEN);
      return;
    }
    if (d[0] < 1 || d[0] > 3) {
      send_nak(cmd, ERR_PARAM);
      return;
    }
    if (in_game()) {
      send_nak(cmd, ERR_STATE);
      return;
    }
    send_ack(cmd);
    level = d[0];
    send_menu();
    break;

  case CMD_GAMETIME:
    if (len != 1) {
      send_nak(cmd, ERR_LEN);
      return;
    }
    if (d[0] < 10 || d[0] > 120) {
      send_nak(cmd, ERR_PARAM);
      return;
    }
    if (in_game()) {
      send_nak(cmd, ERR_STATE);
      return;
    }
    send_ack(cmd);
    game_time = d[0];
    send_menu();
    break;

  case CMD_FAN:
    if (len != 2) {
      send_nak(cmd, ERR_LEN);
      return;
    }
    if (d[0] > 1) {
      send_nak(cmd, ERR_PARAM);
      return;
    }
    send_ack(cmd);
    fan_auto = d[0] == 0;
    if (!fan_auto)
      fan_manual = d[1];
    fan_apply();
    break;

  case CMD_BRIGHT:
    if (len != 2) {
      send_nak(cmd, ERR_LEN);
      return;
    }
    if (d[0] > 1 || (d[0] == 1 && d[1] < 5)) {
      send_nak(cmd, ERR_PARAM);
      return;
    }
    send_ack(cmd);
    bright_auto = d[0] == 0;
    if (!bright_auto)
      bright_val = d[1];
    update_brightness();
    break;

  case CMD_HOLD:
    if (len != 1) {
      send_nak(cmd, ERR_LEN);
      return;
    }
    if (d[0] > 1) {
      send_nak(cmd, ERR_PARAM);
      return;
    }
    send_ack(cmd);
    hold = d[0] == 1;
    hold_time = millis();
    break;

  case CMD_POWER:
    if (len != 1) {
      send_nak(cmd, ERR_LEN);
      return;
    }
    if (d[0] > 1) {
      send_nak(cmd, ERR_PARAM);
      return;
    }
    send_ack(cmd);
    if (d[0] == 0 && state != ST_STANDBY)
      enter_standby();
    else if (d[0] == 1 && state == ST_STANDBY)
      wake_up();
    break;

  default:
    send_nak(cmd, ERR_CMD);
    break;
  }
}

// ===== 패킷 수신 (상태기계) =====
enum { P_STX, P_CMD, P_LEN, P_DATA, P_ETX };
uint8_t p_state = P_STX, p_cmd, p_len, p_idx;
uint8_t p_buf[MAX_LEN];
unsigned long p_time;

void serial_update() {
  while (Serial.available()) {
    uint8_t c = Serial.read();
    p_time = millis();
    switch (p_state) {
    case P_STX:
      if (c == STX)
        p_state = P_CMD;
      break;
    case P_CMD:
      p_cmd = c;
      p_state = P_LEN;
      break;
    case P_LEN:
      if (c > MAX_LEN) {
        p_state = P_STX;
        break;
      }
      p_len = c;
      p_idx = 0;
      p_state = p_len ? P_DATA : P_ETX;
      break;
    case P_DATA:
      p_buf[p_idx++] = c;
      if (p_idx >= p_len)
        p_state = P_ETX;
      break;
    case P_ETX:
      if (c == ETX)
        handle_packet(p_cmd, p_buf, p_len);
      p_state = P_STX;
      break;
    }
  }
  if (p_state != P_STX && millis() - p_time > 100)
    p_state = P_STX;
}

// ===== 센서 주기 측정 =====
void sensors_update(unsigned long now) {
  static unsigned long t_adc = 0, t_dist = 0, t_dht = 0;

  if (now - t_adc >= 100) {
    t_adc = now;
    pot = adc_read(ADC_POT);
    light = adc_read(ADC_CDS);
    update_brightness();
  }

  if (state == ST_STANDBY)
    return; // 절전 중에는 초음파·온습도 측정과 전송을 멈춤

  // 초음파는 접근 경고용: 게임 중 너무 가까우면 게임 정지 + 경고음
  if (now - t_dist >= 150) {
    t_dist = now;
    if (in_game()) {
      dist_cm = read_distance(6000);
      if (dist_cm < STOP_CM) {
        if (++stop_count >= 2)
          near_stop();
      } else {
        stop_count = 0;
      }
    } else {
      dist_cm = read_distance(25000);
      if (dist_cm < STOP_CM) {
        if (++warn_count >= 2 && now - last_warn >= 1000) {
          last_warn = now;
          PLAY(SND_STOP);
        }
      } else {
        warn_count = 0;
      }
    }
  }

  if (now - t_dht >= 2000) {
    t_dht = now;
    temp_c = dht.readTemperature();
    hum = dht.readHumidity();
    fan_apply();
    send_sensor();
  }
}

// ===== 상태별 동작 =====
void standby_update(uint8_t sw) {
  if (sw)
    wake_up(); // 절전 해제는 버튼 또는 PC 명령으로만
}

void menu_update(unsigned long now, uint8_t sw) {
  int diff = (int)pot - (int)pot_ref;
  if (diff > 60 || diff < -60) {
    pot_ref = pot;
    uint8_t m = pot < 512 ? MODE_TIMING : MODE_WHACK;
    if (m != mode) {
      mode = m;
      PLAY(SND_SELECT);
      send_menu();
    }
  }
  if ((sw & BTN_LV_DOWN) && level > 1) {
    level--;
    PLAY(SND_SELECT);
    send_menu();
  }
  if ((sw & BTN_LV_UP) && level < 3) {
    level++;
    PLAY(SND_SELECT);
    send_menu();
  }
  if (sw & BTN_MODE) {
    mode = mode == MODE_TIMING ? MODE_WHACK : MODE_TIMING;
    PLAY(SND_SELECT);
    send_menu();
  }

  if (hold)
    return;
  if (sw & BTN_START) {
    start_countdown();
    return;
  }
  if (now - last_input > STANDBY_MS)
    enter_standby();
}

void countdown_update(unsigned long now) {
  uint8_t sec = (now - state_time) / 1000;
  if (sec >= 3) {
    start_play();
    return;
  }
  if (sec != cd_last) {
    cd_last = sec;
    PLAY(SND_COUNT);
  }
}

void flash_all(uint32_t c, unsigned long ms) {
  unsigned long until = millis() + ms;
  for (uint8_t q = 0; q < 4; q++) {
    flash_color[q] = c;
    flash_until[q] = until;
  }
}

uint8_t zone_of_bit(uint8_t i) {
  return 3 - i;
} // 비트 3(D13) = 왼쪽 구역 0

uint8_t first_button(uint8_t sw) {
  for (int8_t i = 3; i >= 0; i--)
    if (sw & (1 << i))
      return zone_of_bit(i);
  return 0;
}

void timing_update(unsigned long now, uint8_t sw) {
  while (now - t_last >= t_step) {
    t_last += t_step;
    t_pos = (t_pos + 1) % NUM_PIXELS;
  }
  if (!sw)
    return;

  uint8_t btn = first_button(sw);
  bool hit = (t_pos == t_target) || (t_pos == (t_target + 1) % NUM_PIXELS && now - t_last < 40);
  if (hit) {
    score += 10 * level;
    t_step = t_step * 9 / 10;
    if (t_step < 25)
      t_step = 25;
    t_target = (t_pos + random(5, 12)) % NUM_PIXELS;
    flash_all(ring.Color(0, 255, 0), 120);
    PLAY(SND_HIT);
    send_hit(1, btn + 1);
    gauge_set((uint32_t)(score > 300 ? 300 : score) * GAUGE_MAX / 300);
  } else {
    lives--;
    flash_all(ring.Color(255, 0, 0), 200);
    PLAY(SND_MISS);
    send_hit(0, btn + 1);
    send_tick(lives);
    if (lives == 0)
      game_over();
  }
}

void whack_update(unsigned long now, uint8_t sw) {
  long left = (long)(game_end - now);
  if (left <= 0) {
    remain_sec = 0;
    send_tick(0);
    game_over();
    return;
  }

  uint8_t sec = (left + 999) / 1000;
  if (sec != remain_sec) {
    remain_sec = sec;
    send_tick(sec);
    if (sec <= 5)
      PLAY(SND_TICK);
  }
  unsigned long total = game_time * 1000UL;
  gauge_set((uint32_t)left * GAUGE_MAX / total);

  if (mole < 0 && (long)(now - next_mole) >= 0) {
    uint8_t m;
    do {
      m = random(4);
    } while (m == last_mole);
    mole = m;
    last_mole = m;
    golden = random(10) == 0;
    unsigned long base = level == 1 ? 1100 : (level == 2 ? 850 : 650);
    unsigned long elapsed = total - left;
    mole_up = base - base * 3 / 10 * elapsed / total;
    mole_time = now;
  }

  if (mole >= 0 && now - mole_time >= mole_up) {
    mole = -1;
    next_mole = now + random(150, 450);
  }

  for (uint8_t i = 0; i < 4; i++) {
    if (!(sw & (1 << i)))
      continue;
    uint8_t z = zone_of_bit(i);
    if (mole == z) {
      unsigned long used = now - mole_time;
      uint8_t bonus = used < mole_up ? (mole_up - used) * 10 / mole_up : 0;
      score += (golden ? 30 : 10) + bonus;
      flash_color[z] = ring.Color(0, 255, 0);
      flash_until[z] = now + 150;
      if (golden)
        PLAY(SND_GOLD);
      else
        PLAY(SND_HIT);
      send_hit(golden ? 2 : 1, z + 1);
      mole = -1;
      next_mole = now + random(150, 400);
    } else {
      score = score >= 5 ? score - 5 : 0;
      flash_color[z] = ring.Color(255, 0, 0);
      flash_until[z] = now + 200;
      PLAY(SND_MISS);
      send_hit(0, z + 1);
    }
  }
}

// ===== 화면 =====
uint8_t whack_pixel(uint8_t q, uint8_t k) {
  int idx = WHACK_START + WHACK_DIR * (q * 2 + k);
  return (uint8_t)((idx % NUM_PIXELS + NUM_PIXELS) % NUM_PIXELS);
}

void fill_quad(uint8_t q, uint32_t c) {
  ring.setPixelColor(whack_pixel(q, 0), c);
  ring.setPixelColor(whack_pixel(q, 1), c);
}

void render_menu(unsigned long now) {
  uint8_t phase = (now / 8) % 200;
  uint8_t k = 40 + (phase < 100 ? phase : 200 - phase);
  uint32_t c = mode == MODE_TIMING ? ring.Color(0, k / 3, k) : ring.Color(k, k / 3, 0);
  for (uint8_t i = 0; i < NUM_PIXELS; i++)
    ring.setPixelColor(i, c);
  for (uint8_t i = 0; i < level; i++)
    ring.setPixelColor((LEVEL_START + LEVEL_DIR * i + NUM_PIXELS) % NUM_PIXELS,
                       ring.Color(200, 200, 200));
}

void render_countdown(unsigned long now) {
  uint8_t n = 3 - (now - state_time) / 1000;
  uint8_t count = (n * NUM_PIXELS + 2) / 3;
  for (uint8_t i = 0; i < count && i < NUM_PIXELS; i++)
    ring.setPixelColor(i, ring.Color(255, 160, 0));
}

void render_timing(unsigned long now) {
  if (now < flash_until[0]) {
    for (uint8_t i = 0; i < NUM_PIXELS; i++)
      ring.setPixelColor(i, flash_color[0]);
    return;
  }
  ring.setPixelColor(t_target, ring.Color(0, 180, 0));
  ring.setPixelColor(t_pos,
                     t_pos == t_target ? ring.Color(0, 255, 255) : ring.Color(255, 255, 255));
}

void render_whack(unsigned long now) {
  for (uint8_t q = 0; q < 4; q++) {
    uint32_t c;
    if (now < flash_until[q])
      c = flash_color[q];
    else if (mole == q)
      c = golden ? ((now / 80) % 2 ? ring.Color(255, 220, 40) : ring.Color(255, 255, 160))
                 : ring.Color(255, 70, 0);
    else
      c = ring.Color(2, 2, 8);
    fill_quad(q, c);
  }
}

void render_result(unsigned long now) {
  if (new_best) {
    for (uint8_t i = 0; i < NUM_PIXELS; i++) {
      uint16_t hue = i * (65536UL / NUM_PIXELS) + now * 64;
      ring.setPixelColor(i, ring.gamma32(ring.ColorHSV(hue)));
    }
  } else {
    uint8_t n = score / 20;
    if (n > NUM_PIXELS)
      n = NUM_PIXELS;
    if (n == 0)
      n = 1;
    uint32_t c = mode == MODE_TIMING ? ring.Color(0, 80, 255) : ring.Color(255, 90, 0);
    for (uint8_t i = 0; i < n; i++)
      ring.setPixelColor(i, c);
  }
}

void render(unsigned long now) {
  if (state == ST_STANDBY)
    return;
  ring.setBrightness(bright_cur);
  ring.clear();
  switch (state) {
  case ST_MENU:
    render_menu(now);
    break;
  case ST_COUNTDOWN:
    render_countdown(now);
    break;
  case ST_PLAYING:
    if (mode == MODE_TIMING)
      render_timing(now);
    else
      render_whack(now);
    break;
  case ST_RESULT:
    render_result(now);
    break;
  }
  ring.show();
}

// ===== setup / loop =====
void setup() {
  Serial.begin(115200);

  digitalWrite(PIN_RELAY, RELAY_ON);
  pinMode(PIN_RELAY, OUTPUT);
  digitalWrite(PIN_LED, HIGH);
  pinMode(PIN_LED, OUTPUT);

  digitalWrite(PIN_AIN1, LOW);
  digitalWrite(PIN_AIN2, LOW);
  pinMode(PIN_AIN1, OUTPUT);
  pinMode(PIN_AIN2, OUTPUT);
  pinMode(PIN_PWMA, OUTPUT);
  analogWrite(PIN_PWMA, 0);
  pinMode(PIN_STBY, OUTPUT);
  digitalWrite(PIN_STBY, HIGH);

  pinMode(PIN_TRIG, OUTPUT);
  pinMode(PIN_ECHO, INPUT);

  adc_init();
  switch_init();

  ring.begin();
  ring.setBrightness(bright_cur);
  ring.clear();
  ring.show();

  servo_init();
  gauge_set(0);

  dht.begin();

  pot = adc_read(ADC_POT);
  pot_ref = pot;
  light = adc_read(ADC_CDS);
  update_brightness();
  mode = pot < 512 ? MODE_TIMING : MODE_WHACK;
  randomSeed(((uint32_t)light << 10) ^ pot ^ micros());

  last_input = millis();
  PLAY(SND_WAKE);
  go_menu();
}

void loop() {
  static unsigned long last_frame = 0;
  unsigned long now = millis();

  serial_update();
  sensors_update(now);

  uint8_t sw = take_switches();
  if (sw)
    last_input = now;
  if (hold && now - hold_time > HOLD_MS)
    hold = false;

  switch (state) {
  case ST_STANDBY:
    standby_update(sw);
    break;
  case ST_MENU:
    menu_update(now, sw);
    break;
  case ST_COUNTDOWN:
    countdown_update(now);
    break;
  case ST_PLAYING:
    if (mode == MODE_TIMING)
      timing_update(now, sw);
    else
      whack_update(now, sw);
    break;
  case ST_RESULT:
    if (!hold && now - state_time >= 3500)
      go_menu();
    break;
  }

  sound_update();

  if (now - last_frame >= 20) {
    last_frame = now;
    render(now);
    led_update(now);
  }
}
