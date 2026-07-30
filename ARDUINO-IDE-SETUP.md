# Arduino IDE 설치 체크리스트 (nook-node)

`nook-node.ino`를 빌드·업로드하기 위해 **Arduino IDE에 무엇을 깔아야 하는지**만 모은 문서입니다.
배선·캘리브레이션·서버 연동 전체 흐름은 [SETUP.md](SETUP.md), 하드웨어는 [README.md](README.md) 참고.

> 아래 목록은 `nook-node/nook-node.ino`의 `#include` 를 직접 읽어서 도출한 것입니다.
> 스케치의 include가 바뀌면 이 문서도 같이 고쳐야 합니다.

---

## 0. 한눈에 보기

| # | 설치 대상 | 종류 | 필수 |
| --- | --- | --- | --- |
| 1 | ESP32 보드 패키지 (espressif) | 보드 매니저 | ✅ |
| 2 | DHT sensor library (Adafruit) | 라이브러리 | ✅ |
| 3 | Adafruit Unified Sensor | 라이브러리 (2번 의존) | ✅ |
| 4 | PubSubClient (Nick O'Leary) | 라이브러리 | ✅ |
| 5 | ArduinoJson (Benoit Blanchon) **v7** | 라이브러리 | ✅ |
| 6 | WiFiManager (tzapu) | 라이브러리 | ✅ |
| — | WiFi | ESP32 코어 내장 | ❌ 설치 불필요 |
| — | `secrets.h` | 직접 생성하는 파일 | ✅ |

---

## 1. ESP32 보드 패키지

`파일 → 기본설정 → 추가 보드 매니저 URL` 에 붙여넣기:

```
https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json
```

그다음 `툴 → 보드 → 보드 매니저` 에서 **esp32** 검색 → 설치.

설치 후 `툴 → 보드 → esp32` 에서 **NodeMCU-32S** 선택 (이 프로젝트 기준 보드).

> 이게 없으면 `WiFi.h` 부터 못 찾습니다. WiFi는 별도 라이브러리가 아니라 **ESP32 코어에 내장**이라,
> 보드 패키지 설치가 곧 WiFi 설치입니다.

## 2~5. 라이브러리 (`툴 → 라이브러리 관리`, `Ctrl+Shift+I`)

검색창에 아래 이름을 넣고 **만든 이(author)까지 확인**하고 설치하세요. 이름이 비슷한 다른 라이브러리가 많습니다.

### DHT sensor library — Adafruit

- 스케치의 `#include <DHT.h>` 가 이걸 씁니다.
- 설치 시 **"Install all"** 로 의존 라이브러리까지 함께 설치하세요.
  → `Adafruit Unified Sensor` 가 따라 들어옵니다. 이걸 빼면 컴파일이 깨집니다.
- 온습도 센서는 DHT22 (`#define DHTTYPE DHT22`).

### PubSubClient — Nick O'Leary

- `#include <PubSubClient.h>` — MQTT 클라이언트.
- 버퍼 크기 조정 **불필요**. 스케치가 보내는 센서 JSON은 `char buf[128]` 이고
  PubSubClient 기본 버퍼가 256바이트라 여유가 있습니다.

### ArduinoJson — Benoit Blanchon ⚠️ 반드시 v7

- **v6를 깔면 컴파일이 실패합니다.** 스케치가 v7 전용 API를 씁니다:

  ```cpp
  JsonDocument doc;     // v7 문법
  ```

  v6에서는 `StaticJsonDocument<N>` / `DynamicJsonDocument` 로 크기를 명시해야 했고,
  템플릿 인자 없는 맨 `JsonDocument` 는 **v7에만 존재**합니다.
  (`nook-node.ino:191`, `nook-node.ino:242` 두 곳)

- Library Manager에서 버전 드롭다운이 `7.x` 인지 확인하고 설치하세요.
- 이미 v6가 깔려 있으면 같은 드롭다운에서 7.x로 올리면 됩니다.

### WiFiManager — tzapu

- `#include <WiFiManager.h>` — SoftAP 캡티브 포털로 WiFi 자격증명을 받습니다.
- **WiFi SSID/비밀번호를 코드에 넣지 않습니다.** 저장된 자격증명이 없으면 부팅 시
  `Nook-Setup` 이라는 AP가 뜨고, 휴대폰으로 접속해 WiFi를 선택·입력하면 기기에 저장됩니다.
- 같은 이름의 다른 라이브러리가 많습니다. **만든 이가 `tzapu`** 인지 확인하세요.

---

## 6. `secrets.h` 생성 (라이브러리 아님, 하지만 없으면 컴파일 실패)

`nook-node/secrets.example.h` 를 **같은 폴더에** `secrets.h` 로 복사하고 값을 채웁니다.

```cpp
#define DEVICE_ID       "14993cf6-..."   // 하이픈 포함 36자 UUID
#define DEVICE_KEY      "f477e250..."    // 하이픈 없는 32자 (MQTT 인증 비밀)
#define MQTT_BROKER     "54.180.153.37"
#define MQTT_PORT       1883
```

- **WiFi 항목은 없습니다.** SoftAP 포털이 관리합니다.
- `secrets.h` 는 `.gitignore` 에 등록돼 있어 커밋되지 않습니다.
- Arduino IDE는 스케치 폴더의 `.h` 를 자동으로 함께 컴파일하므로, `.ino` 옆에 두기만 하면 됩니다.
- `DEVICE_ID`(UUID)와 `DEVICE_KEY`는 **다른 값**입니다. 관리자 발급 화면에서 둘 다 받습니다.
  구분법과 흔한 실수는 [TROUBLESHOOTING.md](TROUBLESHOOTING.md) 6번 참고.

---

## 7. 업로드

1. `툴 → 포트` 에서 ESP32의 COM 포트 선택
2. 컴파일(✓) → 업로드(→)
3. `툴 → 시리얼 모니터`, 속도 **115200**

---

## 설치 관련 오류 대응

| 증상 | 원인 / 해결 |
| --- | --- |
| `WiFi.h: No such file` | 1번 ESP32 보드 패키지 미설치, 또는 보드가 ESP32로 선택 안 됨 |
| `DHT.h: No such file` | 2번 DHT sensor library 미설치 |
| `Adafruit_Sensor.h: No such file` | 3번 의존 라이브러리 누락 — DHT 설치 시 "Install all" 안 누른 경우 |
| `PubSubClient.h: No such file` | 4번 미설치 |
| `WiFiManager.h: No such file` | 6번 미설치 (만든 이 `tzapu` 확인) |
| `secrets.h: No such file` | 6번 안 만듦 |
| `DEVICE_KEY was not declared` | 옛 `secrets.h` 사용 중 — `secrets.example.h` 기준으로 다시 생성 |
| `JsonDocument` 관련 컴파일 에러 | **ArduinoJson v6 설치됨** → 7.x로 교체 |
| 보드 목록에 ESP32가 안 보임 | 보드 매니저 URL 오타 / IDE 재시작 필요 |

---

## 부록 — arduino-cli 로 한 번에 (선택)

IDE 클릭 대신 명령으로 끝내고 싶을 때. Arduino IDE와 라이브러리 폴더를 공유하므로
여기서 설치하면 IDE에서도 그대로 보입니다.

```powershell
# arduino-cli 설치 (Windows)
winget install ArduinoSA.CLI

# ESP32 보드 패키지
arduino-cli config init
arduino-cli config add board_manager.additional_urls https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json
arduino-cli core update-index
arduino-cli core install esp32:esp32

# 라이브러리 4종 (Adafruit Unified Sensor는 DHT 의존으로 자동 설치되지만 명시)
arduino-cli lib install "DHT sensor library"
arduino-cli lib install "Adafruit Unified Sensor"
arduino-cli lib install "PubSubClient"
arduino-cli lib install "WiFiManager"
arduino-cli lib install "ArduinoJson@7.4.2"   # v7 고정 — v6 설치 방지

# 확인
arduino-cli lib list
```

컴파일 / 업로드:

```powershell
arduino-cli compile --fqbn esp32:esp32:nodemcu-32s nook-node
arduino-cli upload  -p COM3 --fqbn esp32:esp32:nodemcu-32s nook-node   # COM3은 실제 포트로
arduino-cli monitor -p COM3 --config baudrate=115200
```

> `ArduinoJson@7.4.2` 는 버전 고정 예시입니다. 최신 7.x를 쓰려면 `arduino-cli lib install ArduinoJson`
> 로 두고 `arduino-cli lib list` 에서 7 계열인지만 확인하세요.
