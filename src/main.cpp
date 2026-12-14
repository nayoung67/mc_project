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