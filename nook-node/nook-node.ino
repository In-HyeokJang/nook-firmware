#include <DHT.h>
#include <WiFi.h>
#include <WiFiManager.h>    // Library Manager: "WiFiManager" by tzapu (SoftAP 캡티브 포털)
#include <PubSubClient.h>   // Library Manager: "PubSubClient" by Nick O'Leary
#include <ArduinoJson.h>    // Library Manager: "ArduinoJson" by Benoit Blanchon (v7)
#include <Preferences.h>    // ESP32 내장 — NVS(전원이 끊겨도 남는 저장소). 듀티 이력 보존용.
#include <esp_task_wdt.h>   // ESP32 내장 — 태스크 워치독. loop()이 멈추면 재부팅시킨다.
#include "secrets.h"        // 기기/브로커 설정 — secrets.example.h 복사해서 생성 (WiFi는 SoftAP 포털이 관리)

// ============================================================================
//  Nook 노드 펌웨어
//  - 로컬: DHT22 온습도 + 토양수분 측정, 릴레이로 조명(CH1)/펌프(CH2) 자동급수
//  - 네트워크: MQTT(EMQX)로 센서 전송 + 원격 명령 수신
//
//  ★ 설계 원칙: 네트워크는 부가기능이다. WiFi/MQTT가 끊겨도 아래 로컬 자동급수는
//    계속 동작한다(화분은 인터넷 없이도 살아야 한다). 네트워크 코드는 로컬 로직을
//    막지 않도록 전부 non-blocking 으로 처리한다.
// ============================================================================

// ---------- 배선 맵 ----------
// ★ 신호선은 전부 보드 "왼쪽 열"에 모아 배선이 보드를 가로지르지 않게 배치했다.
//   왼쪽 열 순서(위→아래): 3V3 EN 36 39 [34] 35 [32] 33 [25] 26 [27] [14] 12 GND 13 … 5V
//   → 위쪽=센서 / 아래쪽=릴레이, 그룹 사이에 빈 핀을 한 칸씩 둬서 구분한다.
//
//   GPIO 34 ← HW-103 AO        : 토양수분 아날로그 입력 (ADC1 / 입력 전용 핀)
//   GPIO 32 → HW-103 VCC       : 토양센서 전원. 측정 순간에만 ON (전극 부식 방지)
//   GPIO 25 ↔ DHT22 DATA       : 온습도 (단선 양방향이라 입력 전용 핀 불가)
//   GPIO 27 → 2CH 릴레이 IN2   : 펌프 (CH2), Low-trigger
//   GPIO 14 → 2CH 릴레이 IN1   : 조명 (CH1), Low-trigger
//   3V3     → DHT22 VCC, 릴레이 VCC (옵토커플러 로직 측)
//   GND     → DHT22 GND, HW-103 GND   ← 이 두 가닥만. 릴레이 GND는 연결하지 않는다.
//
// ★ 릴레이는 JD-VCC 점퍼캡을 제거하고 코일/로직 전원을 분리한다.
//     JD-VCC = 5V(별도 어댑터), 릴레이 GND = 그 어댑터의 GND, VCC = ESP32 3V3.
//   VCC를 5V로 주면 안 된다:
//     (1) IN을 3.3V HIGH로 올려도 옵토 LED 양단에 1.7V가 남는다(Vf≈1.2V).
//         잔류 전류로 릴레이가 확실히 안 꺼진다 → 펌프가 안 멈추는 사고.
//     (2) IN 핀이 모듈 내부에서 5V로 풀업돼 있어, GPIO가 High-Z가 되는 부팅/리셋
//         순간 5V가 GPIO로 역유입된다. ESP32는 5V 톨러런트가 아니다.
//   로직 측은 3V3 → LED → IN → GPIO 싱크로 루프가 닫히므로 ESP32 GND를 릴레이
//   모듈에 물릴 필요가 없다. 물리면 코일 노이즈가 ESP32 전원에 올라타 리셋이 난다.
const int PIN_RELAY_LIGHT = 14;
const int PIN_RELAY_PUMP  = 27;
const int PIN_DHT         = 25;
const int PIN_SOIL_AO     = 34;
const int PIN_SOIL_PWR    = 32;

// 배선을 다시 만질 때 잘못된 핀으로 옮기는 걸 컴파일 단계에서 막는다.
// WiFi는 GPIO를 전혀 쓰지 않지만, 켜져 있는 동안 ADC2 핀(0/2/4/12~15/25~27)의
// analogRead()가 실패한다. 그래서 토양 AO만은 반드시 ADC1(32~39)이어야 한다.
static_assert(PIN_SOIL_AO >= 32 && PIN_SOIL_AO <= 39,
              "PIN_SOIL_AO must be ADC1 (GPIO32-39): ADC2 reads fail while WiFi is on");
// GPIO34~39는 입력 전용이라 출력/양방향 용도로 쓸 수 없다.
static_assert(PIN_SOIL_PWR    < 34 || PIN_SOIL_PWR    > 39, "PIN_SOIL_PWR must be output-capable (not GPIO34-39)");
static_assert(PIN_DHT         < 34 || PIN_DHT         > 39, "PIN_DHT is bidirectional; GPIO34-39 are input-only");
static_assert(PIN_RELAY_LIGHT < 34 || PIN_RELAY_LIGHT > 39, "PIN_RELAY_LIGHT must be output-capable (not GPIO34-39)");
static_assert(PIN_RELAY_PUMP  < 34 || PIN_RELAY_PUMP  > 39, "PIN_RELAY_PUMP must be output-capable (not GPIO34-39)");
// GPIO6~11 은 내장 플래시 전용 — 물리면 부팅 자체가 안 된다.
constexpr bool notFlashPin(int p) { return p < 6 || p > 11; }
static_assert(notFlashPin(PIN_RELAY_LIGHT) && notFlashPin(PIN_RELAY_PUMP)
           && notFlashPin(PIN_DHT)         && notFlashPin(PIN_SOIL_PWR),
              "GPIO6-11 are reserved for the internal SPI flash");

#define DHTTYPE DHT22
DHT dht(PIN_DHT, DHTTYPE);

// ---------- 운영 스위치 ----------
// ★★ 지금은 "임시 눈금 + 펌프 무장 해제" 상태다 (2026-08-09). ★★
//
//   CALIBRATION_MODE 를 false 로 내린 이유:
//     이 모드는 loop() 첫머리에서 return 하므로 MQTT 접속·센서 전송이 **한 줄도 실행되지 않는다.**
//     서버 파이프라인(기기 → EMQX → API → 웹 그래프)이 살아 있는지 확인할 방법이 없어진다.
//     눈금이 정확하지 않아도 파이프라인 검증은 지금 할 수 있어야 해서 먼저 내렸다.
//
//   그래도 안전한 이유:
//     PUMP_DRY_RUN=true 가 릴레이 출력을 차단한다(relayWrite 참조). 눈금이 틀려 급수 판단이
//     어긋나도 **신호 자체가 안 나가므로 물은 한 방울도 나오지 않는다.**
//     즉 지금 위험한 것은 "잘못된 %가 화면에 보이는 것"뿐이다.
//
//   ⚠ 남은 일 — 흙이 마르면 반드시 끝낼 것
//     1) 시리얼(115200)에서 바싹 마른 흙 raw / 충분히 물 준 흙 raw 를 관측
//     2) 아래 RAW_DRY / RAW_WET 를 실측값으로 교체 (지금 값은 임시 추정치다)
//     3) SOIL_RAW_AIR 를 새 RAW_DRY 보다 크게 조정 (아래 static_assert 가 강제한다)
//     4) 그 눈금이 상식적인지 확인한 뒤에야 PUMP_DRY_RUN=false
//     ※ 다시 관측하고 싶으면 CALIBRATION_MODE 를 true 로 올리면 된다.
//       (단, 그동안 센서 전송은 멈춘다 — 서버에서 이 기기는 OFFLINE 으로 보인다)
const bool CALIBRATION_MODE = false;  // true면 soil raw 값만 출력하고 나머지 로직 정지
const bool LIGHT_ALWAYS_ON  = true;   // CH1 상시 ON (나중에 스케줄 붙이면 false)
// ★★ 2026-08-09 실운영 전환 — 펌프 무장 ★★
//
//   눈금(RAW_DRY/RAW_WET)이 아직 추정치인데도 켜는 이유와, 그럼에도 안전한 근거를 남긴다.
//
//   ▸ 왜 지금 켜나: 기기가 실제 화분(상토)에 들어갔고 서버까지 값이 흐른다. 자동급수가
//     동작하지 않으면 제품으로서 하는 일이 없다.
//
//   ▸ 왜 눈금이 틀려도 과습으로 가지 않나 — **오차 방향이 안전한 쪽이다.**
//     RAW_DRY 를 실제 마른 흙 raw 보다 **높게** 잡아 두면(3000), 흙은 실제보다 항상
//     **더 젖은 것으로** 계산된다. 즉 급수가 덜 나가는 쪽으로 틀린다.
//     반대(RAW_DRY 를 낮게 잡음)라야 과습이 되는데, 그쪽이 아니다.
//     현재 눈금에서 급수가 시작되는 지점은 raw 2640 이다.  (3000 + 0.30 x (1800-3000))
//
//   ▸ 그래도 남는 위험: 눈금이 크게 어긋나면 "물이 필요한데 안 주는" 상태가 될 수 있다.
//     식물이 마르는 것은 되돌릴 수 있지만 뿌리가 썩는 과습은 되돌릴 수 없으므로,
//     확정 전까지는 이 방향이 옳다.
//
//   ▸ 첫 급수는 반드시 지켜볼 것. 펌프 흡입구를 물그릇에, 토출구를 계량컵에 두고
//     실토출량(mL/초)을 재 두면 듀티 예산(240초/일)이 몇 L 인지 확정된다.
//
//   ▸ 남은 일: 흙이 마르면 CALIBRATION_MODE 로 마른 흙 raw 를 실측해 RAW_DRY 를 교체.
const bool PUMP_DRY_RUN     = false;  // true면 릴레이에 신호를 안 보내고 로그만 (안전장치)

// ---------- 캘리브레이션 ----------
// 0%=RAW_DRY, 100%=RAW_WET 기준점. CALIBRATION_MODE=true로 올려 실측한 값으로 채운다.
//
// ★ 반드시 "실제 화분 흙" 기준이어야 한다. 공기/물속 값을 그대로 두면 흙에서의 판정이
//   어긋나 물이 넘친다. 측정 절차는 아래 calibrationTick() 주석 참고.
//
// ⚠ 아래 두 값은 **임시 추정치다 (2026-08-09).** 실측이 아니다.
//   근거: 젖은 화분 흙에서 관측된 raw 가 2202~2347 이었다(min/max). 그 구간이 눈금 중간쯤
//   오도록 위아래로 벌려 놓은 값일 뿐이다. 표시되는 %는 대략적인 값이고 신뢰 대상이 아니다.
//   PUMP_DRY_RUN=true 인 동안에는 이 부정확함이 급수로 이어지지 않으므로 안전하다.
//   흙이 마르면 실측해서 반드시 교체할 것. 교체 전에 PUMP_DRY_RUN 을 내리면 안 된다.
const int RAW_DRY = 3000;   // 바싹 마른 흙  ※ 임시 추정치 — 흙으로 재측정 필요
const int RAW_WET = 1800;   // 방금 물 준 흙 ※ 임시 추정치 — 흙으로 재측정 필요

// ---------- 급수 정책 ----------
// ★ 작물: 케일 (2026-08-09 확정)
//   케일은 흙이 마르는 걸 싫어한다 — 마르면 잎이 질겨지고 쓴맛이 올라오며 꽃대가 빨리 선다.
//   "겉흙이 마르면 준다"가 기준이라, 바싹 마를 때까지 기다리는 30%는 케일에겐 늦다.
//
//   ▸ 30 -> 40 으로 올린 두 번째 이유: **현재 눈금의 오차 방향이 "젖은 쪽"이다.**
//     RAW_DRY 를 실제보다 높게(3000) 잡아 뒀으므로 화면의 %는 실제보다 항상 높게 나온다.
//     즉 표시가 35%여도 실제 흙은 그보다 마른 상태일 수 있다. 임계를 올려 그만큼 상쇄한다.
//
//   ▸ 그래도 과습으로 가지 않는 이유: 1회 8초(PUMP_MAX_MS) · 쿨다운 30분 · 듀티 240초/일 ·
//     무효급수 3회면 자동 잠금이 전부 그대로 살아 있다. 임계는 "언제 시작하나"만 바꾼다.
//
//   ▸ 흙 실측으로 RAW_DRY 를 확정하면 이 값도 다시 볼 것. 눈금이 정확해지면 40 이 과할 수 있다.
const int MOISTURE_ON  = 40;   // 이 % 미만이면 급수  (케일: 겉흙 마르면 급수)
const int MOISTURE_OFF = 60;   // 이 % 넘으면 정지
const unsigned long PUMP_MAX_MS      = 8UL * 1000;         // 자동급수 1회 최대 8초
const unsigned long PUMP_HARD_MAX_MS = 30UL * 1000;        // 원격 명령도 절대 이 이상 못 돌린다(안전)
const unsigned long PUMP_COOLDOWN    = 30UL * 60 * 1000;   // 급수 후 30분 대기
const unsigned long READ_INTERVAL    = 5000;               // 측정 주기 5초

// ---------- 급수 안전장치 ----------
// ★ 실제 펌프를 돌리는 순간부터 "센서가 틀렸을 때 무슨 일이 나는가"가 실제 사고가 된다.
//   아래 셋은 전부 그 대비다. 하나라도 빼면 물이 넘치거나 펌프가 탄다.

// (1) 프로브가 흙에 안 꽂혔거나 선이 빠지면 raw 가 풀스케일에 붙는다. 이때 %는 0으로
//     읽혀 급수 조건(30% 미만)이 영구히 성립하고, 물을 줘도 %가 안 올라 무한 반복된다.
//     RAW_DRY 와 별개인 "절대 raw" 기준이어야 한다(캘리브레이션 값이 바뀌어도 유효하도록).
//     ※ 캘리브레이션에서 마른 흙 raw 가 이 값보다 높게 나오면 이 상수를 그만큼 올릴 것.
const int SOIL_RAW_AIR = 4000;

// SOIL_RAW_AIR 는 "가장 마른 흙"과 "공기" 사이에 있어야 한다. RAW_DRY 보다 작으면 마른 흙을
// 공기로 오진해 자동급수가 영영 안 나간다 — 조용히 죽는 고장이라 컴파일 타임에 막는다.
// 지금은 RAW_DRY(4095) > SOIL_RAW_AIR(4000) 이라 이 조건이 깨져 있다. CALIBRATION_MODE 인
// 동안만 통과시키는 이유는, 이 조건을 고칠 실측값을 얻으려면 먼저 그 모드로 플래시해야 하기
// 때문이다(캘리브레이션 모드에서는 급수 로직 자체가 돌지 않으므로 오진해도 무해).
static_assert(CALIBRATION_MODE || SOIL_RAW_AIR > RAW_DRY,
              "SOIL_RAW_AIR must exceed RAW_DRY: recalibrate in soil and raise it before arming the pump");

// (2) 부팅 직후엔 토양센서가 아직 안정되지 않았다. 그 값으로 급수를 시작하지 않는다.
const unsigned long BOOT_GRACE_MS = 60UL * 1000;

// (3) 물통이 비었거나 호스가 빠지면 급수를 해도 토양%가 오르지 않는다. 그대로 두면
//     쿨다운마다 펌프가 공회전해 모터가 탄다. 쿨다운이 끝나 "다시 급수할까"를 판단하는
//     시점이 곧 "직전 급수가 먹혔나"를 볼 시점이므로, 그 자리에서 상승폭을 확인한다.
const int PUMP_RISE_MIN_PCT = 3;   // 직전 급수 대비 최소 이만큼은 올라야 "효과 있음"
const int PUMP_FAIL_LIMIT   = 3;   // 연속 무효 급수 N회면 자동급수 잠금(원격 급수로 해제)

// (4) 롤링 듀티 상한 — 위 세 장치는 전부 토양센서 판독이 맞다는 전제 위에 서 있다.
//     눈금이 또 틀리면 셋 다 같이 무너진다. 이 상한만은 센서와 무관하게 "단위 시간당 나간
//     물의 총량"만 보므로, 캘리브레이션이 틀려도 살아남는 마지막 방어선이다.
//     소스(자동/원격/스케줄)를 구분하지 않고 전부 합산한다.
//     초과 시 거부가 아니라 "남은 예산만큼 잘라서" 돌린다 — 물을 아예 못 주는 것보다 낫다.
//
//     회계 방식은 **누수 버킷(leaky bucket)**이다. 급수하면 그만큼 통에 물이 차고,
//     시간이 지나면 일정 속도로 빠진다. 통이 가득 차면 더 못 준다.
//
//     예전에는 급수 이력을 링버퍼 32칸에 적어 두고 창 안의 합을 셌는데 두 가지가 샜다.
//       * 24시간에 32번을 넘기면 오래된 칸이 덮여서 **덜 쓴 것으로 계산**됐다.
//         짧은 명령을 반복하면 상한이 그만큼 헐거워진다.
//       * RAM 이라 재부팅하면 전부 0 이 됐다. 펌프 기동 전류로 브라운아웃이 나는 상황이면
//         "급수 → 리셋 → 예산 초기화 → 급수" 가 물리적으로 성립한다.
//     버킷은 칸 수라는 개념이 없어 첫 번째 구멍이 사라지고, NVS 에 남겨 두 번째를 막는다.
const unsigned long DUTY_WINDOW_1H   = 60UL * 60 * 1000;
const unsigned long DUTY_BUDGET_1H   = 60UL * 1000;         // 1시간에 총 60초
const unsigned long DUTY_WINDOW_24H  = 24UL * 60 * 60 * 1000;
const unsigned long DUTY_BUDGET_24H  = 240UL * 1000;        // 24시간에 총 240초

// NVS 저장 키. 값이 바뀌면 기존 기기의 저장분을 못 읽으니 바꾸지 않는다.
const char* NVS_NAMESPACE   = "nook";
const char* NVS_KEY_DUTY_1H = "duty1h";
const char* NVS_KEY_DUTY_24H = "duty24h";

// (5) 태스크 워치독 — loop()이 멈추면 펌프도 멈추지 못한다.
//     펌프를 끄는 것은 loop() 안의 "최대시간 도달" 검사뿐이라, loop()이 어디선가 걸리면
//     릴레이는 켜진 채로 남는다. 위 (1)~(4)는 전부 loop()이 돌고 있다는 전제 위에 있다.
//     워치독은 그 전제 자체가 깨졌을 때 마지막으로 개입한다 — 재부팅하면 setup() 맨 앞에서
//     펌프 릴레이를 OFF 로 확정하므로, 리셋 자체가 곧 급수 중단이다.
//
//     타임아웃은 loop() 한 바퀴의 최악 시간보다 넉넉해야 한다. 가장 오래 걸리는 구간은
//       readSoilRaw()  전원 안정화 300ms + 20ms x 11회  ≈ 520ms
//       DHT 읽기                                        ≈ 250ms
//       mqttEnsure()   TCP 연결 + CONNACK 대기          ≤ 2 x MQTT_CONNECT_TIMEOUT_SEC
//     합쳐서 약 5초. 8초면 정상 동작을 건드리지 않으면서 "확실히 멈춘" 상태만 잡는다.
//
//     ⚠ MQTT 타임아웃을 늘리려면 이 값도 같이 늘려야 한다. 라이브러리 기본값(소켓 15초 /
//       TCP 30초)을 그대로 쓰면 브로커에 못 붙는 것만으로 워치독에 물려 무한 리부트가 된다.
const unsigned long WDT_TIMEOUT_MS = 8UL * 1000;

// MQTT 접속 시도 하나가 쓸 수 있는 최대 시간(초). 위 워치독 예산에서 역산한 값이다.
// 못 붙으면 MQTT_RETRY_MS 뒤에 다시 시도하므로 짧아서 손해 볼 것이 없다.
const int MQTT_CONNECT_TIMEOUT_SEC = 2;

// ★ WiFi STA 접속 시도 하나가 쓸 수 있는 최대 시간(초). MQTT와 완전히 같은 이유의 값이다.
//   위 ⚠ 경고는 MQTT만 이야기하지만, WiFiManager 쪽이 사실 더 위험하다.
//
//   WiFiManager 는 _connectTimeout 기본값이 0 이고, 0 이면 ESP32 의
//   WiFi.waitForConnectResult() 로 넘어가 **60초**를 그 자리에서 블로킹한다
//   (WiFiManager.cpp:1231-1235). 포털에서 자격증명을 저장하면 그 60초가
//   loop() 안의 wm.process() → processConfigPortal() → connectWifi()
//   (WiFiManager.cpp:890) 에서 통째로 소모된다 → 워치독(8초)에 물려 리부트.
//   사용자 눈에는 "WiFi 입력만 하면 그 뒤로 연결이 안 된다"로 보인다.
//
//   예산: 저장 직전 _cpclosedelay 2초(고정) + 접속 대기 이 값.
//         2 + 4 = 6초 < 8초. 이 값을 5 이상으로 올리려면 워치독도 같이 올려야 한다.
//   짧아도 손해가 없는 것도 MQTT와 같다 — 실패하면 포털이 그대로 열려 있어 다시 입력하면 된다.
const int WIFI_CONNECT_TIMEOUT_SEC = 4;

// ---------- 네트워크 정책 ----------
const unsigned long SEND_INTERVAL   = 30UL * 1000;   // 센서 전송 주기 30초 (측정 5초와 별개)
const unsigned long MQTT_RETRY_MS   = 3000;          // MQTT 재접속 시도 간격

// MQTT 토픽 — DEVICE_ID(secrets.h)로 컴파일 타임에 결합.  예: nook/<uuid>/sensor
const char* TOPIC_SENSOR  = "nook/" DEVICE_ID "/sensor";
const char* TOPIC_STATUS  = "nook/" DEVICE_ID "/status";
const char* TOPIC_COMMAND = "nook/" DEVICE_ID "/command";

// ---------- 상태 ----------
unsigned long lastRead = 0, pumpStartAt = 0, pumpEndedAt = 0, lastSend = 0, lastMqttTry = 0;
bool pumpOn = false;
unsigned long pumpRunMs = PUMP_MAX_MS;   // 이번 급수의 최대 지속시간(원격 명령이 덮어씀)

// 무효 급수 감시 — 직전 자동급수 시작 시점의 토양%를 들고 있다가 쿨다운 후 비교한다.
int  pctAtPumpStart = -1;      // -1 = 비교할 직전 급수 없음
int  pumpFailStreak = 0;       // 연속 무효 급수 횟수
bool pumpLockout    = false;   // true면 자동급수 정지(원격 급수 명령이 해제)

// 롤링 듀티 회계 — 누수 버킷.
//
// level 은 "최근에 쓴 급수 시간(ms)"이고, window 동안 budget 만큼의 속도로 빠진다.
// 즉 level 이 budget 에 닿으면 그 창의 예산을 다 쓴 것이다.
struct LeakyBucket {
  unsigned long level;     // 현재 차 있는 양 (ms)
  unsigned long lastLeak;  // 마지막으로 누수를 계산한 시각 (millis)
  unsigned long budget;    // 창 하나 분량의 예산 (ms)
  unsigned long window;    // 이 시간이면 budget 만큼 빠진다 (ms)
};

// 배열 + 인덱스로 다루는 이유: .ino 는 함수 원형을 파일 맨 위에 자동 생성하는데, 그 자리는
// 이 struct 정의보다 앞이다. 그래서 LeakyBucket* 를 인자로 받는 함수를 두면
// "'LeakyBucket' does not name a type" 로 컴파일이 깨진다. int 인덱스면 그 문제가 없다.
const int BUCKET_1H  = 0;
const int BUCKET_24H = 1;
const int BUCKET_N   = 2;

LeakyBucket buckets[BUCKET_N] = {
  { 0, 0, DUTY_BUDGET_1H,  DUTY_WINDOW_1H  },
  { 0, 0, DUTY_BUDGET_24H, DUTY_WINDOW_24H },
};

unsigned long pumpChargedMs = 0;   // 이번 급수로 통에 미리 넣어 둔 양 (정지 시 실제값으로 정정)

// 마지막 측정값 — 전송 시점에 사용 (측정 5초 / 전송 30초라 분리 보관)
float lastT = NAN, lastH = NAN;
int   lastPercent = -1;
bool  lastSoilOk  = false;

WiFiClient   net;
PubSubClient mqtt(net);
WiFiManager  wm;

// ================= 릴레이 =================
void relayWrite(int pin, bool on) { digitalWrite(pin, on ? LOW : HIGH); }

// CH1 조명 — 지금은 상시 ON. 나중에 여기에 스케줄 로직 추가
void updateLight() {
  if (LIGHT_ALWAYS_ON) return;   // setup에서 켠 상태 유지(원격 light_on/off는 이 상태를 덮어씀)
  // TODO: NTP 시간 기반 작물별 점등 스케줄
}

// ================= 듀티 회계 (누수 버킷) =================
//
// millis() 오버플로(약 49일)는 unsigned 뺄셈이 알아서 처리하므로, 누수 계산 간격이
// 49일 미만이면 그대로 안전하다. 루프가 도는 한 그보다 훨씬 자주 계산된다.
void bucketLeak(int i) {
  unsigned long now = millis();
  unsigned long elapsed = now - buckets[i].lastLeak;
  if (elapsed == 0) return;

  // elapsed * budget 은 32비트를 쉽게 넘는다(4.29e9 * 2.4e5). 64비트로 계산한다.
  unsigned long leaked = (unsigned long)(((uint64_t)elapsed * buckets[i].budget) / buckets[i].window);
  if (leaked == 0) return;   // 아직 1ms 도 못 뺐다 — lastLeak 을 그대로 둬야 나머지가 쌓인다

  buckets[i].level = (leaked >= buckets[i].level) ? 0 : buckets[i].level - leaked;

  // lastLeak 을 now 로 밀지 않고 "실제로 뺀 만큼"만 전진시킨다. now 로 밀면 매번 버려지는
  // 나머지(1ms 미만)가 누적돼, 자주 호출될수록 통이 영영 안 비는 고전적인 버그가 된다.
  // (leaked 가 내림이므로 되돌린 값도 항상 elapsed 이하다 — lastLeak 이 미래로 가지 않는다.)
  buckets[i].lastLeak += (unsigned long)(((uint64_t)leaked * buckets[i].window) / buckets[i].budget);
}

/** 이 창에서 앞으로 더 쓸 수 있는 시간(ms). */
unsigned long bucketRemaining(int i) {
  bucketLeak(i);
  return (buckets[i].level >= buckets[i].budget) ? 0 : buckets[i].budget - buckets[i].level;
}

/** 두 창(1시간/24시간) 중 더 빡빡한 쪽의 남은 예산. */
unsigned long dutyRemaining() {
  unsigned long r1  = bucketRemaining(BUCKET_1H);
  unsigned long r24 = bucketRemaining(BUCKET_24H);
  return r1 < r24 ? r1 : r24;
}

/** 통에 사용량을 더한다(급수 시작). */
void dutyCharge(unsigned long ms) {
  for (int i = 0; i < BUCKET_N; i++) {
    bucketLeak(i);
    buckets[i].level += ms;
  }
}

/** 예상보다 일찍 멈춘 만큼 되돌린다(급수 종료). */
void dutyRefund(unsigned long ms) {
  for (int i = 0; i < BUCKET_N; i++) {
    buckets[i].level = (ms >= buckets[i].level) ? 0 : buckets[i].level - ms;
  }
}

// ---------- NVS 영속화 ----------
//
// 저장하는 것은 **level 뿐**이고 시각은 저장하지 않는다. 재부팅하면 millis() 가 0 부터
// 다시 시작해 예전 시각이 아무 의미가 없기 때문이다.
//
// 그래서 꺼져 있던 동안의 누수는 인정하지 않는다 — 부팅 시점부터 다시 빠지기 시작한다.
// 손해 보는 방향이지만 의도한 것이다. 반대로 하면 "급수 → 브라운아웃 → 예산 초기화 →
// 급수" 라는 되먹임이 성립하는데, 그 되먹임을 만드는 것이 바로 펌프 기동 전류다.
// 통에 든 것은 어차피 "실제로 쓴 양"이라, 조금 썼으면 조금만 들고 시작한다.
Preferences dutyStore;

void dutyLoad() {
  if (!dutyStore.begin(NVS_NAMESPACE, false)) {
    Serial.println("!! NVS 열기 실패 — 듀티 이력을 복원하지 못했습니다(예산이 비어 있는 상태로 시작).");
    return;
  }
  buckets[BUCKET_1H].level  = dutyStore.getULong(NVS_KEY_DUTY_1H, 0);
  buckets[BUCKET_24H].level = dutyStore.getULong(NVS_KEY_DUTY_24H, 0);

  // 저장값이 예산보다 크면 그대로 둔다(예산 축소 후 첫 부팅 등). 어차피 빠지면서 정상화된다.
  unsigned long now = millis();
  buckets[BUCKET_1H].lastLeak = now;
  buckets[BUCKET_24H].lastLeak = now;

  if (buckets[BUCKET_1H].level > 0 || buckets[BUCKET_24H].level > 0) {
    Serial.printf("듀티 이력 복원: 1h %lus / 24h %lus 사용 중 (꺼져 있던 시간은 인정하지 않음)\n",
                  buckets[BUCKET_1H].level / 1000, buckets[BUCKET_24H].level / 1000);
  }
}

void dutySave() {
  // 급수할 때만 부른다. 펌프가 도는 빈도(많아야 하루 수십 번)라 NVS 수명에 문제가 없다.
  dutyStore.putULong(NVS_KEY_DUTY_1H, buckets[BUCKET_1H].level);
  dutyStore.putULong(NVS_KEY_DUTY_24H, buckets[BUCKET_24H].level);
}

// ================= 펌프 =================

// runMs: 이번 급수의 최대 지속시간. 자동급수는 PUMP_MAX_MS, 원격은 요청 duration(단 HARD 상한).
// 어떤 경로로 들어오든 마지막에 듀티 예산으로 한 번 더 잘린다.
void pumpStart(unsigned long runMs) {
  if (pumpOn) return;

  unsigned long budget = dutyRemaining();
  if (budget == 0) {
    Serial.printf("!! 급수 거부 — 듀티 예산 소진 (1h %lu/%lus, 24h %lu/%lus)\n",
                  buckets[BUCKET_1H].level / 1000, DUTY_BUDGET_1H / 1000,
                  buckets[BUCKET_24H].level / 1000, DUTY_BUDGET_24H / 1000);
    return;
  }
  if (runMs > budget) {
    Serial.printf("!! 듀티 예산으로 %lus -> %lus 로 단축\n", runMs / 1000, budget / 1000);
    runMs = budget;
  }

  pumpOn = true; pumpStartAt = millis();
  pumpRunMs = runMs;

  // 먼저 "요청한 만큼 다 썼다"고 통에 넣고 **바로 저장한다.** 일찍 멈추면 pumpStop에서
  // 실제값으로 되돌린다. 이 순서라야 기록 전에 리셋이 나도 예산을 과소평가하지 않는다
  // (안전한 방향으로 틀린다). 릴레이를 켜기 전에 저장하는 것도 같은 이유다 —
  // 펌프 기동 전류로 브라운아웃이 나는 그 순간이 바로 기록이 필요한 순간이다.
  pumpChargedMs = runMs;
  dutyCharge(runMs);
  dutySave();

  if (!PUMP_DRY_RUN) relayWrite(PIN_RELAY_PUMP, true);
  Serial.printf(">> 펌프 ON (%lus)%s\n", runMs / 1000, PUMP_DRY_RUN ? " (모의 - 신호 미출력)" : "");
}

void pumpStop(const char* reason) {
  if (!pumpOn) return;
  pumpOn = false; pumpEndedAt = millis();
  relayWrite(PIN_RELAY_PUMP, false);   // 정지는 dry-run이어도 무조건 실행

  if (pumpChargedMs > 0) {             // 실제 가동시간으로 정정
    unsigned long actual = pumpEndedAt - pumpStartAt;
    if (pumpChargedMs > actual) dutyRefund(pumpChargedMs - actual);
    pumpChargedMs = 0;
    dutySave();
  }
  Serial.printf(">> 펌프 OFF (%s)%s\n", reason, PUMP_DRY_RUN ? " (모의)" : "");
}

// ================= 토양수분 =================
int readSoilRaw() {
  const int N = 11;
  int s[N];
  digitalWrite(PIN_SOIL_PWR, HIGH); delay(300);      // 전원 ON + 안정화
  for (int i = 0; i < N; i++) { s[i] = analogRead(PIN_SOIL_AO); delay(20); }
  digitalWrite(PIN_SOIL_PWR, LOW);                   // 전원 OFF (부식 방지)

  for (int i = 1; i < N; i++) {                      // 중앙값 필터
    int k = s[i], j = i - 1;
    while (j >= 0 && s[j] > k) { s[j + 1] = s[j]; j--; }
    s[j + 1] = k;
  }
  return s[N / 2];
}

int rawToPercent(int raw) {
  return (int)constrain(map(raw, RAW_DRY, RAW_WET, 0, 100), 0, 100);
}

// 아래(합선)와 위(공기/미장착·단선)를 모두 막는다. 위쪽 상한이 없으면 프로브가 빠졌을 때
// 0%로 읽혀 자동급수가 영구히 성립한다 — 실제 펌프를 돌리는 이상 이쪽이 더 위험하다.
bool isSoilSane(int raw) { return raw > 20 && raw < SOIL_RAW_AIR; }

// ================= 캘리브레이션 보조 =================
// CALIBRATION_MODE=true일 때 1초마다 호출된다. 펌프 신호는 절대 나가지 않는다(측정 중 급수 방지).
//
// 측정 절차
//   1) 프로브를 "바싹 마른 흙"에 꽂고 값이 안정될 때까지 기다린다 → 그 raw 가 RAW_DRY
//   2) 물을 충분히 주고 다시 안정될 때까지 기다린다              → 그 raw 가 RAW_WET
//   3) 위 두 값을 RAW_DRY / RAW_WET 에 넣고 CALIBRATION_MODE=false 로 되돌린다
//   4) 그 상태에서 % 가 상식적으로 나오는지 확인한 뒤 PUMP_DRY_RUN=false
//
// 출력의 min/max 는 부팅 후 관측된 극값이라 1)~2)를 연속으로 하면 그대로 후보값이 된다.
// 판정 문구는 "지금 기준값이라면 펌프가 어떻게 동작할지"를 미리 보여준다.
int calMin = 4095;
int calMax = 0;
unsigned long lastCalTick  = 0;
unsigned long lastCalPrint = 0;

// 측정과 출력의 주기를 나눈다.
//   측정(1초)을 촘촘히 해야 프로브를 꽂고 뽑는 순간의 극값을 min/max 가 놓치지 않는다.
//   출력(5초)은 사람이 읽는 속도에 맞춘다 — 1초마다 찍으면 스크롤이 흘러가 오히려 못 읽는다.
const unsigned long CAL_SAMPLE_MS = 1000;
const unsigned long CAL_PRINT_MS  = 5000;

// ★ 이 함수는 delay() 로 주기를 만들지 않는다. 호출자가 millis() 로 1초 간격을 잰다.
//   여기서 delay(1000) 을 하면 loop() 이 그만큼 멈추고, 그 사이 wm.process() 가 못 돌아
//   SoftAP 는 뜨는데 설정 페이지가 안 열린다(포털 왕복 1회당 1.5초 → 폰이 먼저 포기).
void calibrationTick() {
  int raw = readSoilRaw();
  if (raw < calMin) calMin = raw;
  if (raw > calMax) calMax = raw;

  // 측정은 매번 하고(위 min/max), 출력만 솎아낸다.
  if (millis() - lastCalPrint < CAL_PRINT_MS) return;
  lastCalPrint = millis();

  if (!isSoilSane(raw)) {
    // 어느 쪽 한계에 걸렸는지 구분해서 알려준다 — 원인이 정반대라 진단이 달라진다.
    const char* why = (raw >= SOIL_RAW_AIR) ? "공기 중/미장착·단선 의심" : "합선 의심";
    Serial.printf("raw %4d  ->  센서 이상(%s)   관측 min %4d / max %4d\n",
                  raw, why, calMin, calMax);
    return;
  }

  int pct = rawToPercent(raw);
  const char* verdict = (pct <  MOISTURE_ON)  ? "급수 ON 구간"
                      : (pct >= MOISTURE_OFF) ? "급수 정지 구간"
                                              : "유지 구간";

  Serial.printf("raw %4d  ->  %3d%%   [%s]   관측 min %4d / max %4d\n",
                raw, pct, verdict, calMin, calMax);
}

// ================= 급수 판단 =================
// 정지 조건은 전부 먼저 본다 — "못 켜는 이유"보다 "꺼야 하는 이유"가 항상 우선이다.
void updatePump(int percent, bool soilOk) {
  // [정지 1] 센서를 못 믿으면 급수도 못 믿는다. 공기/합선 모두 여기서 걸린다.
  if (!soilOk) { pumpStop("센서 이상"); return; }

  if (pumpOn) {
    // [정지 2] 최대시간 — 다른 모든 판단이 실패해도 이건 반드시 걸린다
    if (millis() - pumpStartAt >= pumpRunMs) { pumpStop("최대시간 도달"); return; }
    // [정지 3] 목표 도달. 물이 프로브까지 스미는 데 시간이 걸려 보통은 최대시간이 먼저다.
    if (percent >= MOISTURE_OFF) { pumpStop("목표 도달"); return; }
    return;
  }

  // ---- 여기부터는 "자동급수를 새로 시작할까" 판단 ----
  if (pumpLockout) return;                    // 무효 급수로 잠김 — 원격 명령이 풀어준다
  if (millis() < BOOT_GRACE_MS) return;       // 부팅 직후 센서 안정화 대기
  if (pumpEndedAt != 0 && millis() - pumpEndedAt < PUMP_COOLDOWN) return;   // 쿨다운

  if (percent >= MOISTURE_ON) {               // 충분히 젖어 있음 = 직전 급수가 먹혔다
    pumpFailStreak = 0;
    pctAtPumpStart = -1;                      // 다음 급수는 새 기준으로 판정
    return;
  }

  // 쿨다운이 끝났는데도 여전히 마르다. 직전 급수가 효과가 있었는지 지금 판정한다.
  if (pctAtPumpStart >= 0) {
    if (percent < pctAtPumpStart + PUMP_RISE_MIN_PCT) {
      pumpFailStreak++;
      Serial.printf("!! 급수 효과 없음 (%d%% -> %d%%, %d/%d회)\n",
                    pctAtPumpStart, percent, pumpFailStreak, PUMP_FAIL_LIMIT);
      if (pumpFailStreak >= PUMP_FAIL_LIMIT) {
        pumpLockout = true;
        Serial.println("!! 자동급수 잠금 — 물통이 비었거나 호스가 빠졌는지 확인하세요.");
        Serial.println("   (펌프 공회전 방지. 원격 급수 명령 또는 재부팅으로 해제됩니다.)");
        return;
      }
    } else {
      pumpFailStreak = 0;                     // 오르긴 올랐다 = 급수 경로는 살아 있다
    }
  }

  pctAtPumpStart = percent;
  pumpStart(PUMP_MAX_MS);
}

// ================= 네트워크: WiFi (SoftAP 프로비저닝) =================
// SoftAP SSID는 기기마다 달라야 한다. 한 공간에 여러 대를 설치하면 폰의 WiFi 목록에
// 같은 이름이 여러 개 떠서 어느 기기를 설정하는지 알 수 없기 때문이다.
// DEVICE_ID 끝 4자리를 접미사로 붙인다.  예: Nook-Setup-5f67
//   → 이 4자리는 관리자 발급 목록의 device id 끝과 같으므로, 포장 라벨에 인쇄해 두면
//     사용자가 "본인 기기 번호"와 대조해 고를 수 있다.
char apSsid[32];

void buildApSsid() {
  const size_t n = strlen(DEVICE_ID);
  const char* tail = (n >= 4) ? (DEVICE_ID + n - 4) : DEVICE_ID;
  snprintf(apSsid, sizeof(apSsid), "Nook-Setup-%s", tail);
}

// 저장된 WiFi 자격증명이 있으면 STA로 자동접속, 없으면 SoftAP 캡티브 포털을 연다.
// non-blocking: 포털 대기 중에도 loop()의 로컬 급수 로직이 멈추지 않는다.
void wifiSetup() {
  buildApSsid();
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);         // WiFi 끊기면 자동 재연결(무인 동작 — 라우터 재부팅 등)
  wm.setConfigPortalBlocking(false);   // 포털을 백그라운드로 — 로컬 급수 방해 금지
  wm.setConfigPortalTimeout(0);        // 설정 완료 전까지 포털 유지

  // ★ 접속 대기 시간을 워치독 예산 안으로 끌어내린다. 두 개를 다 걸어야 한다 —
  //   setConnectTimeout 은 autoConnect(부팅 시 저장된 자격증명) 경로,
  //   setSaveConnectTimeout 은 포털에서 저장한 직후 경로(_saveTimeout)를 각각 본다.
  //   후자를 빼먹으면 _saveTimeout=0 이라 저장 경로만 60초로 남아, 정작 문제가 되는
  //   "폰으로 WiFi 입력한 직후"에 그대로 리부트된다(WiFiManager.cpp:1051-1056).
  wm.setConnectTimeout(WIFI_CONNECT_TIMEOUT_SEC);
  wm.setSaveConnectTimeout(WIFI_CONNECT_TIMEOUT_SEC);

  if (wm.autoConnect(apSsid)) {
    Serial.printf("[WiFi] 연결됨. IP=%s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.printf("[WiFi] 설정 포털 열림(SSID: %s). 폰으로 접속해 집 WiFi를 입력하세요.\n", apSsid);
    Serial.println("       (설정 전까지 오프라인 로컬 급수로 계속 동작합니다.)");
  }
}

// ================= 네트워크: MQTT 명령 수신 =================
// 서버가 nook/<id>/command 로 보내는 JSON을 파싱해 처리.
//   {"action":"water","duration":5,"src":"manual"}  {"action":"light_on"}  {"action":"light_off"}
//
// ★ src 로 "사람"과 "서버 크론"을 가른다.
//   이 둘은 같은 water 명령이지만 의미가 정반대다. 사람이 누른 건 센서 판단을 덮어쓰겠다는
//   의사 표시고, 크론은 그냥 시계가 울린 것이다. 크론에 사람의 권한을 주면 흙이 젖어 있어도
//   시간마다 물을 붓는다. 그래서 게이트는 schedule 에만 건다.
//
//   src 가 없으면 manual 로 본다. 서버가 롤백돼 필드가 사라졌을 때 "사람의 버튼이 죽는" 쪽보다
//   "자동화가 덜 도는" 쪽으로 실패하는 게 낫기 때문이다. 그때 열리는 위험은 듀티 상한이 막는다.
void onCommand(char* topic, byte* payload, unsigned int len) {
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, payload, len);
  if (err) { Serial.printf("[MQTT] 명령 파싱 실패: %s\n", err.c_str()); return; }

  const char* action = doc["action"] | "";

  if (strcmp(action, "water") == 0) {
    const char* src = doc["src"] | "manual";
    bool fromSchedule = (strcmp(src, "schedule") == 0);

    int dur = doc["duration"] | 5;   // duration 없으면 기본 5초
    // 방어: 0/음수/과대값 차단. 음수를 unsigned로 캐스팅하면 거대한 값이 되어
    //       상한(30초)까지 급수될 수 있다 → 1~30초로 clamp.
    dur = constrain(dur, 1, (int)(PUMP_HARD_MAX_MS / 1000));
    unsigned long ms = (unsigned long)dur * 1000UL;
    Serial.printf("[MQTT] 원격 급수 명령 %ds (src=%s)\n", dur, src);

    if (fromSchedule) {
      // 시간표 급수 — 자동급수와 똑같은 게이트를 받는다. 통과 못 하면 조용히 건너뛴다.
      if (pumpLockout)                       { Serial.println("   -> 건너뜀: 자동급수 잠금 상태"); return; }
      if (millis() < BOOT_GRACE_MS)          { Serial.println("   -> 건너뜀: 부팅 유예 중"); return; }
      if (!lastSoilOk)                       { Serial.println("   -> 건너뜀: 토양센서 이상"); return; }
      if (pumpEndedAt != 0 && millis() - pumpEndedAt < PUMP_COOLDOWN) {
        Serial.println("   -> 건너뜀: 쿨다운 중"); return;
      }
      if (lastPercent >= MOISTURE_ON)        { Serial.printf("   -> 건너뜀: 흙이 충분히 젖음 (%d%%)\n", lastPercent); return; }

      // 무효 급수 판정에 참여시킨다 — 물통이 비면 시간표 급수도 3회 뒤 잠긴다.
      // (잠금을 해제하지는 않는다. 크론은 물통을 채웠다는 증거가 아니다.)
      pctAtPumpStart = lastPercent;
    } else {
      // 사람이 누른 급수 — 쿨다운·토양 판단을 덮어쓴다. 과습 방어는 웹의 확인 다이얼로그가 한다.
      // 물통을 채우고 눌렀다는 뜻이므로 무효 급수 잠금을 해제한다.
      // 여전히 물이 없다면 다음 3회 무효 급수에서 다시 잠기므로 안전하다.
      if (pumpLockout) {
        pumpLockout = false; pumpFailStreak = 0; pctAtPumpStart = -1;
        Serial.println("   -> 자동급수 잠금 해제 (사람이 요청한 급수)");
      }
    }
    pumpStart(ms);                   // pumpOn이면 무시됨. 듀티 예산은 pumpStart가 본다.
  } else if (strcmp(action, "light_on") == 0) {
    Serial.println("[MQTT] 원격 조명 ON");
    relayWrite(PIN_RELAY_LIGHT, true);
  } else if (strcmp(action, "light_off") == 0) {
    Serial.println("[MQTT] 원격 조명 OFF");
    relayWrite(PIN_RELAY_LIGHT, false);
  } else {
    Serial.printf("[MQTT] 알 수 없는 명령 무시: %s\n", action);
  }
}

// ================= 네트워크: MQTT 접속 =================
// non-blocking. 끊겨 있으면 MQTT_RETRY_MS 간격으로 한 번씩만 재시도한다.
void mqttEnsure() {
  if (mqtt.connected()) return;
  if (millis() - lastMqttTry < MQTT_RETRY_MS) return;
  lastMqttTry = millis();

  // 어디로 붙는지를 매번 찍는다 — "값이 안 들어온다"의 첫 질문이 항상 "어느 서버로 보냈나"였다.
  Serial.printf("[MQTT] 접속 시도 -> %s:%d (id=%s) ... ", MQTT_BROKER, MQTT_PORT, DEVICE_ID);
  // device_key를 비밀번호로 인증(username=DEVICE_ID). 익명 접속 제거.
  // LWT: 노드가 죽으면 브로커가 status=offline(retain)을 대신 발행한다.
  bool ok = mqtt.connect(DEVICE_ID, DEVICE_ID, DEVICE_KEY, TOPIC_STATUS, 1, true, "offline");

  if (ok) {
    mqtt.publish(TOPIC_STATUS, "online", true);   // retain: 대시보드가 언제 붙어도 최신 상태
    mqtt.subscribe(TOPIC_COMMAND, 1);
    Serial.println("연결됨");
    Serial.printf("       발행 토픽: %s  (%lu초마다)\n", TOPIC_SENSOR, SEND_INTERVAL / 1000);
    Serial.printf("       구독 토픽: %s\n", TOPIC_COMMAND);
  } else {
    // rc 값의 뜻을 같이 찍는다. 숫자만 보고 다시 찾아보는 일이 없도록.
    const char* why;
    switch (mqtt.state()) {
      case -4: why = "타임아웃 — 브로커 주소/포트/방화벽 확인";        break;
      case -2: why = "TCP 연결 실패 — WiFi는 붙었나? 주소가 맞나?";     break;
      case  4: why = "인증 거부 — DEVICE_KEY 불일치";                  break;
      case  5: why = "권한 없음 — 서버에 이 기기가 등록/활성 상태인가"; break;
      default: why = "";                                               break;
    }
    Serial.printf("실패(rc=%d) %s\n", mqtt.state(), why);
  }
}

// ================= 네트워크: 센서 전송 =================
void publishSensor() {
  if (!mqtt.connected()) return;

  JsonDocument doc;
  if (!isnan(lastT)) doc["temperature"]  = lastT;
  if (!isnan(lastH)) doc["humidity"]     = lastH;
  if (lastSoilOk)    doc["soilMoisture"] = lastPercent;
  // light, co2 는 이 노드에 센서가 없으므로 필드 자체를 생략(서버 nullable)

  char buf[128];
  size_t n = serializeJson(doc, buf, sizeof(buf));
  bool ok = mqtt.publish(TOPIC_SENSOR, (const uint8_t*)buf, n, false);

  // 발행 성공/실패를 구분해서 찍는다. 예전에는 실패해도 같은 줄이 나가서
  // "보냈다는 로그는 있는데 서버엔 없다"가 됐다.
  if (ok) Serial.printf("[MQTT] 전송 OK -> %s@%s:%d  %s\n",
                        TOPIC_SENSOR, MQTT_BROKER, MQTT_PORT, buf);
  else    Serial.printf("[MQTT] !! 전송 실패 -> %s  (버퍼 초과 또는 연결 끊김)\n", TOPIC_SENSOR);
}

// ================= 배선 점검용 핀맵 =================
// 보드 왼쪽 열을 실제 물리 순서 그대로 출력한다. 부팅 직후 시리얼 출력과 눈앞의
// 보드를 위에서부터 한 줄씩 대조하면 어느 칸이 잘못 꽂혔는지 바로 보인다.
// 역할은 위쪽 핀 상수에서 끌어오므로, 상수를 바꾸면 이 출력도 자동으로 따라간다.
// (오른쪽 열은 의도적으로 전부 비워둔다 — 배선이 보드를 가로지르지 않게 하려고)
void printPinMap() {
  struct Slot { const char* label; int gpio; };   // gpio<0 : 전원/특수 핀
  static const Slot LEFT[] = {
    {"3V3", -1}, {"EN ", -1}, {"36 ", 36}, {"39 ", 39}, {"34 ", 34},
    {"35 ", 35}, {"32 ", 32}, {"33 ", 33}, {"25 ", 25}, {"26 ", 26},
    {"27 ", 27}, {"14 ", 14}, {"12 ", 12}, {"GND", -1}, {"13 ", 13},
  };

  Serial.println("---- 배선 점검: 보드 왼쪽 열 (위 -> 아래) ----");
  for (const Slot& s : LEFT) {
    const char* role = ".";
    if      (s.gpio >= 0 && s.gpio == PIN_SOIL_AO)     role = "<--  HW-103 AO    (토양 아날로그, ADC1)";
    else if (s.gpio >= 0 && s.gpio == PIN_SOIL_PWR)    role = "-->  HW-103 VCC   (측정 순간만 ON)";
    else if (s.gpio >= 0 && s.gpio == PIN_DHT)         role = "<->  DHT22 DATA";
    else if (s.gpio >= 0 && s.gpio == PIN_RELAY_PUMP)  role = "-->  릴레이 IN2   (펌프)";
    else if (s.gpio >= 0 && s.gpio == PIN_RELAY_LIGHT) role = "-->  릴레이 IN1   (조명)";
    else if (strcmp(s.label, "3V3") == 0)              role = "-->  DHT22 VCC + 릴레이 VCC(로직 측)";
    else if (strcmp(s.label, "GND") == 0)              role = "<--  DHT22 GND + HW-103 GND  ※릴레이 GND 연결 금지";
    Serial.printf("  %s  %s\n", s.label, role);
  }
  Serial.println("  ...");
  Serial.println("  5V   .    (미사용 — 릴레이 코일은 별도 5V 어댑터의 JD-VCC로)");
  Serial.println("  보드 오른쪽 열: 전부 미사용");
  Serial.println("--------------------------------------------");
}

// ================= 메인 =================
void setup() {
  // ★ 부팅하면 무엇보다 먼저 펌프 릴레이를 OFF로 확정한다.
  //   Low-trigger 릴레이라 핀이 floating이면 부팅 순간 펌프가 잠깐 돌 수 있다.
  //   실펌프가 물려 있으므로 Serial/센서 초기화보다 이걸 앞세운다.
  //   (모듈 VCC=3V3이면 IN이 내부에서 3.3V로 풀업돼 부팅 시 OFF 쪽으로 쏠리지만,
  //    IN2–3V3 사이 10k 풀업 저항을 외부에 다는 것이 확실하다. GPIO14(IN1)는
  //    부팅 시 디버그 펄스가 나가는 핀이라 조명이 순간 딸깍할 수 있다 — 무해.
  //    이 이유로 펌프는 GPIO14가 아닌 GPIO27에 둔다.)
  pinMode(PIN_RELAY_PUMP, OUTPUT);
  relayWrite(PIN_RELAY_PUMP, false);             // 펌프 OFF 먼저
  pinMode(PIN_RELAY_LIGHT, OUTPUT);
  relayWrite(PIN_RELAY_LIGHT, LIGHT_ALWAYS_ON);  // CH1 상시 ON

  Serial.begin(115200);
  delay(200);

  pinMode(PIN_SOIL_PWR, OUTPUT);
  digitalWrite(PIN_SOIL_PWR, LOW);

  analogSetPinAttenuation(PIN_SOIL_AO, ADC_11db);   // 0~3.3V
  analogReadResolution(12);                         // 0~4095

  // 듀티 이력을 NVS 에서 되살린다. 급수보다 먼저여야 한다 —
  // 부팅 유예(60초)가 있어 여유는 있지만, 순서 자체를 코드로 못 박아 둔다.
  dutyLoad();

  dht.begin();

  // --- 네트워크 초기화 (실패해도 로컬 로직은 계속) ---
  wifiSetup();
  mqtt.setServer(MQTT_BROKER, MQTT_PORT);
  mqtt.setCallback(onCommand);
  mqtt.setKeepAlive(20);

  // ★ 접속 시도가 워치독보다 오래 걸리면 안 된다.
  //   PubSubClient 의 소켓 타임아웃 기본값은 15초, ESP32 WiFiClient 의 TCP 연결 타임아웃
  //   기본값은 30초다. 둘 다 워치독(8초)보다 길어서, 브로커에 못 붙는 상황이면
  //   mqttEnsure() 안에서 워치독에 물려 **무한 리부트**가 된다.
  //   못 붙는 건 다음 주기에 다시 시도하면 그만이므로, 짧게 끊고 loop 을 돌려주는 게 맞다.
  //   (두 setTimeout 모두 인자 단위가 '초'다.)
  net.setTimeout(MQTT_CONNECT_TIMEOUT_SEC);         // TCP 연결
  mqtt.setSocketTimeout(MQTT_CONNECT_TIMEOUT_SEC);  // CONNACK 대기

  Serial.println("== Nook 노드 시작 ==");
  Serial.printf("기기 토픽: nook/%s/*\n", DEVICE_ID);
  Serial.printf("설정용 AP 이름: %s   <- 포장 라벨에 인쇄할 값\n", apSsid);
  Serial.printf("CH1 조명 (IN1/GPIO%d): %s\n", PIN_RELAY_LIGHT, LIGHT_ALWAYS_ON ? "상시 ON" : "스케줄");
  Serial.printf("CH2 펌프 (IN2/GPIO%d): %s\n", PIN_RELAY_PUMP, PUMP_DRY_RUN ? "모의 모드" : "실제 동작");
  Serial.printf("토양센서 (AO/GPIO%d, PWR/GPIO%d)\n", PIN_SOIL_AO, PIN_SOIL_PWR);
  Serial.printf("DHT22   (DATA/GPIO%d)\n", PIN_DHT);
  Serial.printf("급수 기준: %d%% 미만 -> ON / %d%% 이상 -> OFF\n", MOISTURE_ON, MOISTURE_OFF);
  Serial.printf("토양 기준점: RAW_DRY=%d (0%%) / RAW_WET=%d (100%%)\n", RAW_DRY, RAW_WET);
  Serial.printf("급수 안전장치: 부팅유예 %lu초 / 공기감지 raw>=%d / 무효급수 %d회면 자동급수 잠금\n",
                BOOT_GRACE_MS / 1000, SOIL_RAW_AIR, PUMP_FAIL_LIMIT);
  Serial.printf("듀티 상한: 1시간 %lu초 / 24시간 %lu초 (모든 급수 경로 합산, 재부팅해도 유지)\n",
                DUTY_BUDGET_1H / 1000, DUTY_BUDGET_24H / 1000);
  Serial.printf("워치독: %lu초 내에 loop()이 돌지 않으면 재부팅\n", WDT_TIMEOUT_MS / 1000);
  if (SOIL_RAW_AIR <= RAW_DRY) {
    Serial.println("!! SOIL_RAW_AIR <= RAW_DRY — 마른 흙을 공기로 오진합니다. 흙 캘리브레이션이 아직 안 끝났습니다.");
  }
  if (PUMP_DRY_RUN) {
    Serial.println("!! PUMP_DRY_RUN=true — 펌프 신호가 나가지 않습니다. 배선 확정 후 false로 되돌리세요.");
  } else {
    Serial.println("!! 실제 급수 활성화 — 첫 동작은 펌프 흡입구를 물그릇에 두고 지켜보세요.");
  }
  if (CALIBRATION_MODE) {
    Serial.println("!! CALIBRATION_MODE=true — 토양 raw/% 만 출력하고 급수·전송 로직은 정지합니다.");
    Serial.println("   마른 흙 -> RAW_DRY, 물 준 흙 -> RAW_WET 로 채운 뒤 false 로 되돌리세요.");
  }
  // 워치독은 **setup 이 다 끝난 뒤에** 무장한다. wifiSetup() 의 STA 접속 시도는 라우터가
  // 없거나 느리면 타임아웃까지 수 초를 쓰는데, 그 전에 켜 두면 부팅이 워치독에 걸려
  // 리셋 루프가 된다 — 고치려는 문제보다 나쁜 상태다.
  // setup 구간을 안 지켜도 되는 이유: 펌프를 켜는 코드는 loop() 안에만 있고,
  // 부팅 맨 앞에서 릴레이를 이미 OFF 로 확정했다.
  //
  // (Arduino core 3.x 는 구조체, 2.x 는 (초, panic) 인자를 받는다. 두 쪽 다 되게 둔다.)
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t wdtConfig = {
    .timeout_ms = (uint32_t)WDT_TIMEOUT_MS,
    .idle_core_mask = 0,
    .trigger_panic = true,   // 물리면 패닉 → 리셋. 리셋되면 setup 맨 앞에서 펌프가 OFF 로 확정된다.
  };
  esp_task_wdt_reconfigure(&wdtConfig);
#else
  esp_task_wdt_init(WDT_TIMEOUT_MS / 1000, true);
#endif
  esp_task_wdt_add(NULL);   // 이 태스크(loopTask)를 감시 대상에 넣는다

  printPinMap();
}

void loop() {
  // 워치독에게 "아직 살아 있다"고 알린다. 한 바퀴에 한 번, 맨 앞에서 한 번만 한다 —
  // 중간중간 뿌리면 "loop 이 끝까지 돌았는가"가 아니라 "어딘가는 지나갔는가"를 재게 되어
  // 정작 잡아야 할 상태(한 지점에 갇힌 채 그 앞만 반복)를 못 잡는다.
  esp_task_wdt_reset();

  // --- 설정 경로는 캘리브레이션과 무관하게 항상 돌아야 한다 ---
  //
  // ★ 이 두 줄은 아래 CALIBRATION_MODE 분기보다 **위에** 있어야 한다.
  //   비블로킹 포털은 wm.process() 가 웹서버·DNS 요청을 처리해 줘야 동작한다.
  //   예전에는 이게 분기 아래에 있어서, 캘리브레이션 모드로 플래시하면
  //   AP(Nook-Setup-XXXX)는 목록에 뜨는데 접속해도 설정 페이지가 안 열렸다.
  //   기기를 처음 굽는 사람은 캘리브레이션과 WiFi 설정을 같이 해야 하는데,
  //   한쪽을 켜면 다른 쪽이 죽는 상태였다.
  wm.process();   // 비블로킹 SoftAP 포털 처리 (열려있을 때만 동작)

  // ★ WiFi 연결 상태가 "바뀔 때만" 한 줄 찍는다.
  //   wifiSetup() 의 로그는 부팅 시 딱 한 번이라, 포털에서 자격증명을 저장해 연결된 경우
  //   시리얼에 아무것도 안 남았다. 사용자는 AP 가 사라진 것만 보고 성공인지 실패인지
  //   판단할 방법이 없었다. 캘리브레이션 분기보다 위에 둬야 그 모드에서도 보인다.
  static bool wifiWasUp = false;
  bool wifiIsUp = (WiFi.status() == WL_CONNECTED);
  if (wifiIsUp != wifiWasUp) {
    wifiWasUp = wifiIsUp;
    if (wifiIsUp) Serial.printf("[WiFi] 연결됨. IP=%s  (RSSI %d dBm)\n",
                                WiFi.localIP().toString().c_str(), WiFi.RSSI());
    else          Serial.println("[WiFi] 연결 끊김 — 자동 재연결 시도 중");
  }

  // WiFi 재설정: 시리얼에 'r' 입력 시 저장된 자격증명 초기화 후 재부팅(테스트/재배포용)
  if (Serial.available() && Serial.read() == 'r') {
    Serial.println("[WiFi] 설정 초기화 후 재부팅");
    wm.resetSettings();
    ESP.restart();
  }

  // --- 재캘리브레이션용 ---
  // 여기서부터 아래(급수·센서 전송)는 캘리브레이션 중에는 돌지 않는다.
  //
  // ★ 주기는 delay() 가 아니라 millis() 로 잰다. wm.process() 를 분기 위로 올려도
  //   여기서 loop() 을 1.5초씩 붙잡으면 포털은 여전히 죽는다 — 비블로킹 포털은
  //   process() 1회당 DNS 1건·HTTP 1건만 처리하는데, 설정 페이지 한 장에 그 왕복이
  //   여러 번 필요해서 폰의 캡티브 포털 감지가 먼저 타임아웃되기 때문이다.
  //   아래 정상 경로가 쓰는 패턴(READ_INTERVAL + delay(50))과 같은 모양이다.
  if (CALIBRATION_MODE) {
    if (millis() - lastCalTick >= CAL_SAMPLE_MS) {
      lastCalTick = millis();
      calibrationTick();      // readSoilRaw() 의 520ms 는 1초에 한 번만 물린다
    }
    delay(5);                 // 포털 응답성 확보 (초당 ~200회 process)
    return;
  }

  // --- 네트워크 유지 (non-blocking) ---
  if (WiFi.status() == WL_CONNECTED) {
    // ★ 펌프가 도는 동안에는 재접속을 시도하지 않는다.
    //   mqttEnsure()는 "non-blocking"이라고 적혀 있지만 그건 재시도 간격 이야기고,
    //   mqtt.connect() 자체는 TCP 핸드셰이크 + CONNACK 대기라 브로커가 죽어 있거나
    //   WiFi가 흔들리면 수 초를 그 안에서 보낸다. 그 사이 loop()이 돌지 못하고,
    //   loop()이 못 돌면 아래 "펌프 타임아웃" 검사도 못 한다 —
    //   즉 펌프가 예정 시간을 넘겨 계속 도는 유일한 경로가 여기다.
    //   기다렸다 붙어도 잃는 것은 몇 초의 연결 지연뿐이지만, 반대는 물이 넘친다.
    if (!pumpOn) mqttEnsure();
    mqtt.loop();                                  // 수신 콜백(onCommand) 처리
    if (mqtt.connected() && millis() - lastSend >= SEND_INTERVAL) {
      lastSend = millis();
      publishSensor();
    }
  }

  // 펌프 타임아웃은 매 루프 체크 (5초 주기에 갇히면 안 됨)
  if (pumpOn && millis() - pumpStartAt >= pumpRunMs) pumpStop("최대시간 도달");
  updateLight();

  if (millis() - lastRead < READ_INTERVAL) { delay(50); return; }
  lastRead = millis();

  float h = dht.readHumidity();
  float t = dht.readTemperature();
  int  raw     = readSoilRaw();
  bool soilOk  = isSoilSane(raw);
  int  percent = soilOk ? rawToPercent(raw) : -1;

  // 전송용으로 마지막 측정값 보관 (온습도 읽기 실패 시 NAN → 전송에서 필드 생략)
  lastT = isnan(t) ? NAN : t;
  lastH = isnan(h) ? NAN : h;
  lastPercent = percent;
  lastSoilOk  = soilOk;

  if (isnan(h) || isnan(t)) Serial.print("[DHT22] 읽기 실패   ");
  else                      Serial.printf("[대기] %.1f°C / %.1f%%   ", t, h);

  if (soilOk)                    Serial.printf("[토양] %d%% (raw %d)   ", percent, raw);
  else if (raw >= SOIL_RAW_AIR)  Serial.printf("[토양] 공기중/미장착 (raw %d)   ", raw);
  else                           Serial.printf("[토양] 이상 (raw %d)   ", raw);

  // 펌프가 왜 안 도는지가 로그에서 바로 보여야 현장에서 진단할 수 있다.
  const char* pumpState = pumpOn      ? "ON"
                        : pumpLockout ? "OFF (잠금)"
                                      : "OFF";
  Serial.printf("[CH1] %s   [펌프] %s\n",
                digitalRead(PIN_RELAY_LIGHT) == LOW ? "ON" : "OFF",
                pumpState);

  updatePump(percent, soilOk);
}
