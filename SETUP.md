# Nook 노드 셋업 가이드 (ESP32 → 서버 연동)

ESP32 화분 노드를 처음부터 서버(nook-api)에 연결하는 전체 과정입니다.
이 문서 하나만 따라 하면 **센서 전송 + 원격 급수**까지 동작합니다.

> 실제로 이 순서로 2026-07-18에 연동 성공(온습도·토양 → 웹 그래프, 즉시급수 명령 수신).

---

## 0. 준비물

**하드웨어**

- NodeMCU **ESP32-S** (또는 ESP32 계열)
- DHT22 (온습도), HW-080 토양 프로브 + HW-103(LM393) 비교기
- 2채널 릴레이(Low-trigger), 급수 펌프
- 배선은 [README.md](README.md) 배선표 참고

**소프트웨어/계정**

- Arduino IDE (2.x 권장)
- nook-web 계정 (기기 UUID 발급용): https://neulbom-nook-web.vercel.app/
- 2.4GHz WiFi (⚠️ ESP32는 **5GHz 못 잡음**. 공유기가 밴드 분리형이면 2.4G SSID 사용)

---

## 1. Arduino IDE에 ESP32 보드 설치

1. `파일 → 기본설정 → 추가 보드 매니저 URL`에 추가:
   `https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json`
2. `툴 → 보드 → 보드 매니저`에서 **esp32** 검색 → 설치
3. `툴 → 보드`에서 사용하는 ESP32 모델 선택 (예: NodeMCU-32S)

## 2. 라이브러리 설치 (Library Manager, `Ctrl+Shift+I`)

| 검색어 | 만든 이 | 용도 |
| --- | --- | --- |
| `DHT sensor library` | Adafruit | 온습도 (의존 "Adafruit Unified Sensor"도 함께 설치) |
| `PubSubClient` | Nick O'Leary | MQTT |
| `ArduinoJson` | Benoit Blanchon | JSON — **반드시 v7** (v6는 컴파일 안 됨) |

> WiFi는 ESP32 코어 내장이라 설치 불필요.

## 3. 소스 받기

이 저장소(`nook-firmware`)를 클론하거나 내려받아 `nook-node/nook-node.ino`를 Arduino IDE로 엽니다.

## 4. `secrets.h` 만들기 ★필수

`nook-node/secrets.example.h`를 **같은 폴더에 `secrets.h`로 복사**하고 값을 채웁니다.
(`secrets.h`는 `.gitignore`라 커밋되지 않습니다 — WiFi 비번 보호)

```cpp
#pragma once
#define WIFI_SSID       "본인_WiFi_2.4G"
#define WIFI_PASSWORD   "본인_WiFi_비번"
#define DEVICE_ID       "여기에-기기-UUID"      // 아래 4-1 참고
#define MQTT_BROKER     "54.180.153.37"        // 서버 브로커 (평문 1883)
#define MQTT_PORT       1883
#define MQTT_USERNAME   ""                     // 현재 서버는 익명 허용
#define MQTT_PASSWORD   ""
```

### 4-1. DEVICE_ID(UUID) 얻는 법

노드는 **deviceId(UUID)** 로 토픽을 만듭니다 (`nook/<UUID>/sensor`).
⚠️ 웹 기기카드에 보이는 `fb9fa2b3…`(deviceKey)와 **다른 값**입니다.

1. nook-web 로그인 → 기기 등록 → 그 기기 **설정(⚙)** 진입
2. 브라우저 **주소창**을 보면 `/devices/`**`이-부분이-UUID`**`/settings`
3. 그 UUID를 `DEVICE_ID`에 붙여넣기

## 5. 컴파일 & 업로드

1. `툴 → 포트`에서 ESP32가 연결된 COM 포트 선택
2. **컴파일(✓)** → 통과하면 **업로드(→)**
3. 업로드 후 **시리얼 모니터** 열기 (우측 상단 돋보기, 속도 **115200**)

## 6. 동작 확인

시리얼에 이 순서로 뜨면 성공입니다:

```
[WiFi] 연결됨. IP=192.168.x.x
[MQTT] 접속 시도... 연결됨
[대기] 24.0°C / 48.2%   [토양] 41% (raw 2800)   [CH1] ON   [펌프] OFF
[MQTT] 센서 전송: {"temperature":24,"humidity":48.2,"soilMoisture":41}
```

- **서버 도착 확인**: nook-web 홈/기기상세에서 그 기기 온도·습도·토양 값이 갱신되면 끝까지 간 것.
- **원격 급수 확인**: 웹 "즉시 급수" 버튼 → 시리얼에 `[MQTT] 원격 급수 명령 5s` → 펌프 동작.

---

## 7. 토양 캘리브레이션 (실제 급수 전 필수)

기본값은 공기(`RAW_DRY=4095`)·물속(`RAW_WET=1450`) 기준이라, **실제 화분 흙 기준이 아닙니다.**
이대로 두면 토양% 환산이 압축돼 `MOISTURE_ON`/`MOISTURE_OFF` 임계값이 의도대로 안 먹습니다.
(펌프 무한 반복·공회전 같은 사고 자체는 안전장치가 막지만, **급수 타이밍의 정확도는 이 절에 달려 있습니다.**)

스케치 상단 `CALIBRATION_MODE = true` 로 올리고 업로드하면, 급수·전송 로직이 멈추고
1초마다 이렇게만 출력됩니다:

```
raw 3180  ->   35%   [유지 구간]   관측 min 1520 / max 4090
```

1. 프로브를 **바싹 마른 흙**에 꽂고 값이 안정될 때까지 대기 → 그 raw 가 **`RAW_DRY`**
2. 물을 충분히 준 뒤 다시 안정될 때까지 대기 → 그 raw 가 **`RAW_WET`**
   - 연속으로 하면 출력의 `관측 min / max` 가 그대로 후보값이 됩니다
3. 두 값을 스케치 상단 `RAW_DRY` / `RAW_WET` 에 넣고 `CALIBRATION_MODE = false` 로 되돌림
4. `[유지 구간]` / `[급수 ON 구간]` 판정이 상식적으로 나오는지 확인
   - 어긋나면 `MOISTURE_ON`(급수 시작 %) / `MOISTURE_OFF`(정지 %)를 화분에 맞게 조정
5. **마른 흙 raw 가 `SOIL_RAW_AIR`(기본 4000)보다 높게 나왔다면 그 상수를 올릴 것**
   - 안 올리면 마른 흙을 "공기 중"으로 오판해 급수가 영영 안 나갑니다

> 첫 실제 급수는 **펌프 흡입구를 물그릇에 두고 지켜보며** 하세요.
> 급수 로직만 떼어 검증하고 싶으면 `PUMP_DRY_RUN = true`로 올리면 신호 없이 로그만 나옵니다.

---

## 8. 자주 나는 오류

| 증상 | 원인 / 해결 |
| --- | --- |
| `PubSubClient.h: No such file` | 2단계 라이브러리 미설치 |
| `secrets.h: No such file` | 4단계 `secrets.h` 안 만듦 |
| `ArduinoJson` 컴파일 에러 | v6 설치됨 → **v7**로 교체 |
| `[WiFi] 연결 시도.....` 만 반복 | 5GHz에 붙으려 함 / SSID·비번 오타. 2.4G 확인 |
| WiFi는 되는데 `[MQTT] 실패(rc=…)` | 브로커 주소·포트 확인, 서버 `MQTT_ENABLED=true` + EMQX 기동 여부 |
| 센서는 가는데 웹에 안 보임 | `DEVICE_ID`가 **등록 안 된 UUID** |
| `[토양] 0% (raw 4095)` 고정 | 프로브가 **흙에 안 꽂혔거나 미연결** (4095 = 공기 값) |

---

## 부록 — 통신 규격 (서버와 맞춰야 하는 값)

**토픽** (`nook/<DEVICE_ID>/…`)

| 방향        | 토픽                | 내용                          |
| ----------- | ------------------- | ----------------------------- |
| 노드 → 서버 | `…/sensor`          | 센서 JSON (30초 주기)         |
| 노드 → 서버 | `…/status`          | `online`/`offline`(LWT 자동)  |
| 서버 → 노드 | `…/command`         | 제어 명령 JSON (구독)         |

**센서 payload** (camelCase, 없는 센서는 필드 생략)

```json
{ "temperature": 23.4, "humidity": 52.1, "soilMoisture": 41 }
```

**명령**

```json
{"action":"water","duration":5}   {"action":"light_on"}   {"action":"light_off"}
```

- 타임스탬프는 서버가 찍습니다. 노드는 값만 보냅니다.
- 브로커는 평문 TCP `1883` (TLS 아님), 현재 익명 연결 허용.
