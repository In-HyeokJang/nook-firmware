# 트러블슈팅 기록 — ESP32 ↔ 서버 연동

2026-07-31, 신규 기기(프로비저닝 발급분) 첫 연동에서 실제로 겪은 문제와 해결을 남깁니다.
전부 **재발하기 쉬운 것들**이라 증상 → 원인 → 재발 방지 순으로 정리했습니다.

셋업 절차는 [SETUP.md](SETUP.md), 라이브러리 설치는 [ARDUINO-IDE-SETUP.md](ARDUINO-IDE-SETUP.md) 참고.

> **문서 기준은 `dev` 브랜치입니다.** 트러블슈팅 당시 기기에는 `main` 펌웨어가 올라가 있었고,
> `dev`는 그 사이 **SoftAP WiFi 프로비저닝**과 **MQTT device_key 인증**이 들어가 구조가 다릅니다.
> 버전에 따라 달라지는 항목은 각 절에 표시했습니다.

---

## 요약

| # | 증상 | 진짜 원인 | 헛짚기 쉬운 것 |
| --- | --- | --- | --- |
| 1 | 웹에 값 안 뜸, 기기 OFFLINE | `secrets.h` 고치고 **재업로드 안 함** | 서버/네트워크 |
| 2 | 온도 125.0°C 고정 | DHT22 VCC를 **5V**에 연결 | 센서 불량, 풀업 저항 |
| 3 | 부팅 로그 `[WiFi] 연결 실패` | 15초 타임아웃 후 **정정 로그가 없음** | 실제 WiFi 장애 |
| 4 | `[토양] 공기중/미장착 (raw 4095)` | 프로브가 흙에 안 꽂힘 | 로직 버그 |
| 4-1 | `[펌프] OFF (잠금)` | 급수해도 %가 안 오름 = 물통 빔 | 펌프 고장 |
| 5 | `/actuator/health` = DOWN | 헬스 인디케이터 오작동 | MQTT 실제 장애 |
| 6 | 어떤 값을 `DEVICE_ID`에 넣나 | device id(UUID) ≠ device key | 웹 화면 안내문 |
| 7 | AP는 뜨는데 **설정 페이지가 안 열림** | `calibrationTick()`의 `delay()`가 `wm.process()`를 굶김 | 라우터·폰·WiFiManager 버전 |
| 8 | WiFi 입력하면 **그 뒤로 연결이 안 됨** | WiFiManager 접속 대기 60초 > 워치독 8초 → 리부트 루프 | 비밀번호 오타, 공유기 |
| 8-1 | 폰에 "인터넷 연결 확실치 않음" | **정상 동작** (포털 AP는 인터넷이 없음) | 기기 고장 |

---

## 1. ★ `secrets.h`를 고쳐도 반영되지 않는다 — 재업로드 필수

**이번 사건의 진짜 원인.** 나머지를 다 고쳐도 이것 때문에 끝까지 안 됐습니다.

### 증상

- 시리얼: `[WiFi] 연결됨` → `[MQTT] 연결됨` → `[MQTT] 센서 전송` **전부 정상**
- 그런데 웹에 값이 안 뜨고 기기는 계속 OFFLINE
- `sensor_data` 0건, `devices.last_seen_at` NULL

### 원인

`DEVICE_ID`는 `#define`이라 **컴파일 시점에 바이너리로 박힙니다.**

```cpp
const char* TOPIC_SENSOR = "nook/" DEVICE_ID "/sensor";   // nook-node.ino
```

문자열 결합이 런타임이 아니라 **전처리기 단계**에서 끝납니다.
→ `secrets.h`를 저장만 하고 업로드하지 않으면 기기 안의 값은 옛날 그대로입니다.

### 확정 방법

서버 로그에 30초(= `SEND_INTERVAL`)마다 한 줄씩:

```
WARN c.n.n.api.global.mqtt.MqttSubscriber : MQTT 토픽에서 deviceId 파싱 실패: <옛값>
```

EMQX 클라이언트 목록의 **클라이언트 ID가 곧 기기에 박힌 `DEVICE_ID`** 입니다
(펌웨어가 `mqtt.connect(DEVICE_ID, ...)`로 접속하기 때문).

```bash
docker exec -it nook-emqx emqx ctl clients list
```

### 해결 / 재발 방지

- Arduino IDE에서 **컴파일 → 업로드**.
- 업로드 직후 시리얼 **첫 화면**에서 이 줄을 반드시 확인:

  ```
  기기 토픽: nook/14993cf6-.../*
  ```

  → **하이픈이 보이는지**, 의도한 UUID가 맞는지 여기서 바로 판별됩니다.
- `secrets.h`를 만졌다면 **무조건 재업로드**. 예외 없음.

---

## 2. 온도가 125.0°C로 고정된다 — DHT22를 5V에 연결

### 증상

```
[대기] 125.0°C / 13.5%   [토양] 0% (raw 4095)   [CH1] ON   [펌프] OFF
```

온도는 소수점까지 125.0 고정, 습도만 13.3~13.6%로 미세하게 흔들림.

### 원인

**DHT22 VCC를 3.3V가 아닌 5V에 연결.** 배선표대로 `3V3`에 물리자 정상값이 나왔습니다.

### 진단 포인트 (다음에 빨리 찾는 법)

- **`[DHT22] 읽기 실패`가 안 뜨고 숫자가 나온다** = 40비트 프레임 수신 + 체크섬 통과.
  → 통신은 정상이므로 **풀업 저항·핀 배선을 의심할 단계가 아닙니다.**
  (체크섬이 깨지면 라이브러리가 `NaN`을 반환하고 `읽기 실패`가 찍힙니다)
- **값이 규격 범위 밖이면 전원을 먼저 본다.** DHT22 규격은 **−40 ~ +80°C**.
  125°C는 범위 밖 → 실제 온도가 아니라 센서가 비정상 상태라는 신호.

> 순서: **전원(3.3V?) → 센서 종류(AM2302/DHT22?) → 핀 → 풀업**
> 이번처럼 통신이 되는 상태에서는 전원이 1순위입니다.

### 관련 주의

- HW-103(토양)도 **3.3V 전용**입니다. 5V(VIN)를 물리면 AO가 5V까지 올라가 **GPIO34 ADC가 손상**됩니다.
- 릴레이 `VCC`도 **3V3**입니다(`JD-VCC`만 5V). 자세한 건 [README.md](README.md) 주의사항.

---

## 3. `[WiFi] 연결 실패`가 떠도 실제로는 연결돼 있다

> ⚠️ 이 사례는 **구버전(`main`) 펌웨어**에서 겪은 것입니다.
> 현재 `dev`는 SoftAP 캡티브 포털(WiFiManager)로 바뀌어 `WIFI_WAIT_MS` 자체가 없습니다.
> 아직 구버전이 올라간 기기가 있으므로 기록으로 남깁니다.

### 증상

부팅 로그에 `[WiFi] 연결 실패 — 오프라인 로컬 급수로 계속 동작합니다.`
그런데 이후 `[MQTT] 센서 전송`이 정상적으로 찍힘.

### 원인

구버전 `setup()`은 `WIFI_WAIT_MS = 15000`(15초)만 기다리고 실패 로그를 남깁니다.
이후 `WiFi.setAutoReconnect(true)`로 백그라운드 재시도가 이어져 곧 연결되지만,
**그 사실을 알리는 로그가 `loop()`에 없어서** 첫 메시지가 정정되지 않습니다.

### 판별법 (버전 무관하게 유효)

**`[MQTT] 센서 전송`이 찍히면 WiFi는 연결된 것입니다.**
해당 코드 블록의 진입 조건이 `WiFi.status() == WL_CONNECTED`이기 때문에,
연결이 없으면 애초에 도달할 수 없습니다. 로그 문구만 보고 WiFi 문제로 시간 쓰지 말 것.

### 현재(`dev`) 방식

WiFi 자격증명은 `secrets.h`에 없습니다. 저장된 값이 없으면 부팅 시 **`Nook-Setup`** AP가 뜨고,
휴대폰으로 접속해 WiFi를 선택·입력하면 기기에 저장됩니다.
→ **연결이 안 되면 `Nook-Setup` AP가 떠 있는지부터 확인**하세요. 여전히 **2.4GHz만** 잡힙니다.

---

## 4. `[토양] 공기중/미장착 (raw 4095)` — 프로브를 확인하세요

프로브가 **공기 중**이거나 **미연결**일 때 나오는 값입니다.

`SOIL_RAW_AIR = 4000` 상한에 걸려 **센서 이상으로 판정**되므로, 이 상태에서는 자동급수가
나가지 않습니다. 예전에는 `RAW_DRY = 4095` 때문에 0%로 환산돼 급수 조건(`MOISTURE_ON = 30`)이
영구히 성립했고, 프로브가 공기 중이라 %가 안 올라 **쿨다운 30분마다 펌프가 무한 반복**됐습니다.
지금은 그 경로가 구조적으로 막혀 있습니다.

프로브를 흙에 제대로 꽂았는데도 이 메시지가 계속 나온다면:

1. AO 선이 **GPIO34**에 꽂혀 있는지 (다른 핀이면 항상 풀스케일)
2. 센서 VCC가 **GPIO32**에 꽂혀 있는지 (전원이 안 들어가면 측정이 안 됨)
3. 캘리브레이션에서 **마른 흙 raw가 4000을 넘는지** → 넘으면 `SOIL_RAW_AIR`를 그만큼 올릴 것

**권장 순서:** 프로브 배선 → DHT 정상화 → 캘리브레이션(`CALIBRATION_MODE = true`) →
`RAW_DRY`/`RAW_WET` 조정 → 첫 실제 급수는 **펌프 흡입구를 물그릇에 두고 지켜보며**.

---

## 4-1. `!! 자동급수 잠금` / `[펌프] OFF (잠금)`

급수를 했는데 토양%가 3% 이상 오르지 않는 일이 **3회 연속** 발생하면 자동급수가 잠깁니다.
펌프 공회전으로 모터가 타는 것을 막는 장치입니다. 아래를 순서대로 확인하세요.

1. **물통이 비었는지** — 가장 흔한 원인
2. 호스가 펌프/화분에서 **빠졌는지**
3. 프로브가 물길에서 먼 곳에 꽂혀 있는지 (물은 나가는데 센서가 못 느끼는 경우)
4. 펌프 릴레이 딸깍 소리가 나는지 → 안 나면 IN2(GPIO27) 배선 / JD-VCC 5V 확인

**해제:** 원격 급수 명령(`{"action":"water","duration":5}`) 또는 재부팅.
원인을 안 고치고 해제하면 3회 뒤 다시 잠깁니다.

---

## 5. `/actuator/health`가 DOWN인데 MQTT는 정상 동작 중

### 증상

```bash
curl -s https://<API_HOST>/actuator/health
# 503  {"groups":["liveness","readiness"],"status":"DOWN"}
```

그런데 EMQX 클라이언트 목록을 보면 API가 멀쩡히 붙어 있고 메시지도 받고 있음:

```
Client(nook-api-prod-inbound, subscriptions=2, delivered_msgs=57, connected=true)
```

### 원인

`MqttHealthIndicator`는 `MqttSubscribedEvent`를 받을 때만 UP으로 바뀝니다.
EMQX 세션이 `clean_start=false, session_expiry_interval=7200`이라
**재연결 시 브로커가 구독을 유지하면 재구독 이벤트가 발생하지 않습니다.**
→ 한 번 DOWN으로 떨어지면 실제로는 정상인데도 복구되지 않습니다.

### 재발 방지

- **health만 보고 MQTT 장애로 단정하지 말 것.** 반드시 클라이언트 목록으로 교차 확인:

  ```bash
  docker exec -it nook-emqx emqx ctl clients list
  ```

  `delivered_msgs`가 증가하고 `subscriptions=2`면 API는 정상입니다.
- (미해결 과제) 헬스 인디케이터를 연결 상태 기준으로 고치거나, 영속 세션에서도
  재구독이 일어나도록 조정 필요. **현재 헬스체크는 신뢰할 수 없는 상태입니다.**

---

## 6. device id(UUID)와 device key를 서로 바꿔 넣지 말 것

관리자 발급 화면이 주는 세 값의 용도가 각각 다릅니다. **둘 다 `secrets.h`에 들어가지만 자리가 다릅니다.**

| 값 | 형태 | 들어가는 곳 | 역할 |
| --- | --- | --- | --- |
| **device id** | 36자, **하이픈 4개** | `DEVICE_ID` | MQTT **토픽** 구성 |
| **device key** | 32자, 하이픈 없음 | `DEVICE_KEY` | MQTT **인증 비밀** |
| 등록 코드 | `XXXX-XXXX` | (펌웨어 아님) | 웹에서 기기 등록(claim) |

```cpp
// dev 펌웨어: id는 토픽, key는 비밀번호로 각각 쓰인다
mqtt.connect(DEVICE_ID, DEVICE_ID, DEVICE_KEY, TOPIC_STATUS, 1, true, "offline");
```

### 왜 헷갈리나

device key는 `UUID.randomUUID().toString().replace("-", "")` 로 생성됩니다.
**UUID에서 하이픈만 뗀 형태**라 눈으로는 거의 구분이 안 됩니다.
→ **길이(36 vs 32)와 하이픈 유무**로 판별하세요.

### 바꿔 넣으면 생기는 일

- `DEVICE_ID`에 device key를 넣으면 → 서버가 토픽을 `UUID.fromString()`으로 파싱하다 실패.
  **`deviceId 파싱 실패` WARN만 남고 조용히 버려집니다.** (1번 사례 참고)
- device key에 하이픈만 끼워 넣어도 안 됩니다 — 그건 key 생성에 쓰고 버린 난수라
  `devices.id`와 무관합니다. 파싱은 통과하고 "그런 기기 없음"으로 버려져 더 헷갈립니다.

> **구버전(`main`) 펌웨어는 MQTT 익명 접속이라 `DEVICE_KEY` 항목이 없었습니다.**
> 구버전 `secrets.h`를 그대로 쓰면 `DEVICE_KEY was not declared` 컴파일 에러가 납니다.
> `secrets.example.h`를 다시 복사해서 채우세요.

---

## 7. ★ `Nook-Setup-XXXX` AP는 뜨는데 설정 페이지가 안 열린다

> **2026-08-09 발생.** `dev` 최신(`6c226b6`)을 받아 굽고 나서 재현. 이전 버전(`b4c6db3`)에서는 정상이었습니다.

### 증상

- 폰 WiFi 목록에 `Nook-Setup-XXXX`가 **정상적으로 뜨고, 접속도 된다**
- 그런데 WiFi ID/비밀번호를 입력하는 **설정 화면(Configure WiFi)이 안 나온다**
- 폰이 "로그인/사인인 필요" 알림을 띄우기도 하지만 눌러도 페이지가 안 뜨거나 타임아웃
- 결과적으로 집 WiFi를 등록할 방법이 없어 기기가 계속 오프라인

### 원인

**`CALIBRATION_MODE = true`가 캡티브 포털을 굶겨 죽입니다.**

`wm.setConfigPortalBlocking(false)`(비블로킹 포털)는 `loop()`이 **`wm.process()`를 자주 불러줘야만**
동작합니다. 이 함수는 **1회 호출당 DNS 요청 1건 + HTTP 클라이언트 1건**만 처리하는데,
캘리브레이션 경로가 `loop()`을 통째로 잡고 있었습니다:

| 블로킹 지점 | 시간 |
| --- | --- |
| `readSoilRaw()` — `delay(300)` + 11 × `delay(20)` | 520ms |
| `calibrationTick()` 끝의 `delay(1000)` | 1000ms |
| **1회전 합계** | **~1520ms** |

→ `wm.process()`가 **1.5초에 한 번**만 도는 상태(초당 0.66회).
설정 페이지 한 장을 띄우려면 이 왕복이 여러 번 필요한데, **폰의 캡티브 포털 감지가 먼저 타임아웃**됩니다.

**SoftAP는 왜 멀쩡히 뜨나:** AP 비컨·연결(association)은 ESP32 WiFi 스택이 별도로 처리해서
`loop()`이 멈춰도 영향이 없습니다. 그래서 **"AP는 보이는데 페이지만 안 뜨는"** 형태로 나타납니다.
이게 라우터·폰 문제로 헛짚기 쉬운 이유입니다.

### 왜 갑자기 생겼나

`b4c6db3` → `6c226b6`에서 **`CALIBRATION_MODE`가 `false` → `true`로 바뀌었습니다.**
(흙 기준 `RAW_DRY`/`RAW_WET` 재측정이 필요해서 업스트림이 의도적으로 켠 것)

이전에는 `false`라서 정상 경로로 빠졌고, 거기 블로킹은 `delay(50)`뿐이라
`wm.process()`가 **초당 20회** 돌아 문제가 없었습니다.

같은 커밋이 `wm.process()`를 `CALIBRATION_MODE` 분기 **위로** 올려 고치려 했지만
**절반만 고친 상태**였습니다. 포털을 *살려는* 놨지만 *응답하게* 만들진 못했습니다.
당시 주석의 "포털 응답이 1~1.5초쯤 느려지지만 낫다"는 가정이 틀렸습니다 — 폰이 그걸 못 기다립니다.

### 해결

주기를 `delay()`가 아니라 `millis()`로 재도록 바꿉니다. 정상 경로가 이미 쓰는 패턴과 같은 모양입니다.

```cpp
// calibrationTick(): 끝의 delay(1000) 제거 (2곳)

// loop():
if (CALIBRATION_MODE) {
  if (millis() - lastCalTick >= 1000) {
    lastCalTick = millis();
    calibrationTick();
  }
  delay(5);          // 포털 응답성 확보
  return;
}
```

| | `wm.process()` 호출 빈도 |
| --- | --- |
| 수정 전 | 초당 **0.66회** |
| 수정 후 | 초당 **~96회** |
| 정상 모드(참고) | 초당 ~20회 |

### ⚠️ `CALIBRATION_MODE = false`로 되돌리는 건 답이 아니다

컴파일이 **실패합니다.**

```cpp
static_assert(CALIBRATION_MODE || SOIL_RAW_AIR > RAW_DRY, ...);
```

현재 `RAW_DRY = 4095` > `SOIL_RAW_AIR = 4000`이라, **흙에서 실측한 `RAW_DRY`를 채워 넣기 전에는**
이 모드를 끌 수 없습니다(4번 사례 참고). 위 비블로킹 수정이 지금 WiFi를 살리는 유일한 경로입니다.

### 재발 방지 — 규칙

> **`loop()`에 `delay()`를 새로 넣을 때는 "그 사이 `wm.process()`가 못 돈다"를 항상 같이 생각한다.**
> 주기가 필요하면 `delay()`가 아니라 `millis()` 비교로 만든다.
> 새 모드·분기를 추가할 때는 **그 경로에서도 포털이 응답하는지**를 별도로 확인한다.

### 판별법 (다음에 빨리 찾는 법)

1. **AP는 뜨는데 페이지만 안 뜬다** → 라우터·폰이 아니라 **`loop()` 블로킹**을 먼저 의심
2. 시리얼에 `raw ... -> ...%` 가 **1초마다 규칙적으로** 찍히고 있으면 캘리브레이션 경로에 갇힌 상태
3. `loop()`에서 `wm.process()`까지 도달하는 경로에 `delay()` 총합이 얼마인지 센다 —
   **합이 수백 ms를 넘으면 포털은 사실상 죽은 것**

---

## 8. ★ 폰에서 WiFi를 입력하면 그 뒤로 연결이 안 된다 — 워치독 리부트 루프

> **2026-08-09 발생.** 7번을 고쳐 설정 페이지까지는 열렸는데, 자격증명을 저장하면 그 뒤가 안 됐습니다.
> **7번과는 다른 원인입니다.** 7번은 "페이지가 안 열림", 8번은 "입력은 했는데 저장이 안 됨".

### 증상

- 설정 페이지가 열리고 WiFi ID/비밀번호를 입력·저장까지 한다
- 그런데 연결이 안 되고, 잠시 뒤 `Nook-Setup-XXXX` AP가 **다시** 뜬다
- 시리얼에 부팅 로그가 처음부터 다시 흐른다 (재부팅됨)
- 반복해도 같은 자리에서 계속 돈다

### 결정적 로그

```
*wm:AutoConnect: FAILED for  60503 ms
*wm:StartAP with SSID:  Nook-Setup-fc2d
*wm:AP IP address: 192.168.4.1
```

**`60503 ms`** 이 진단의 핵심입니다. 이 숫자는 우연이 아니라 ESP32 기본값 60,000ms입니다.

### 원인

**WiFiManager의 접속 대기 60초가 워치독 8초를 넘깁니다.**

WiFiManager는 `_connectTimeout` 기본값이 **0**이고, 0이면 ESP32의 `WiFi.waitForConnectResult()`로 넘어가 **60초를 그 자리에서 블로킹**합니다.

| 위치 | 코드 | 블로킹 |
| --- | --- | --- |
| `WiFiManager.h:546` | `_connectTimeout = 0` (기본값) | — |
| `WiFiManager.cpp:1231-1235` | `if (timeout == 0) return WiFi.waitForConnectResult();` | **60,000ms** |
| `WiFiManager.h:547` | `_saveTimeout = 0` (저장 경로 전용, 역시 기본 0) | — |
| `WiFiManager.cpp:880` | 저장 직전 `delay(_cpclosedelay)` | 2,000ms |

포털에서 자격증명을 저장하면 이 경로를 탑니다:

```
loop() → wm.process() → processConfigPortal()
       → delay(2000)                      (WiFiManager.cpp:880)
       → connectWifi(_ssid, _pass, ...)   (WiFiManager.cpp:890)
       → waitForConnectResult()           (_saveTimeout=0 → :1055)
       → WiFi.waitForConnectResult()      (60초 블로킹, :1235)
```

**한 번의 `loop()`이 최대 62초를 씁니다. 워치독은 8초입니다.** → 8초에 패닉 리셋.

재부팅하면 자격증명은 NVS에 남아 있으므로 `autoConnect()`가 그걸로 60초를 또 시도합니다.
이건 `setup()` 안이라 워치독 무장 전이어서 **살아남고**, 그래서 위 `FAILED for 60503 ms` 로그가 보입니다.
실패하면 포털이 다시 열립니다 — 사용자 눈에는 "입력만 하면 원점"으로 보입니다.

### 왜 갑자기 생겼나 — 워치독이 이번 업데이트에서 처음 들어왔다

**60초 블로킹은 예전부터 있었습니다. 바뀐 건 워치독입니다.**

`b4c6db3`(업데이트 전)에는 `esp_task_wdt` 문자열이 **0건** — 워치독 자체가 없었습니다.
`5aa6d80` (`fix(pump): 급수 중 MQTT 재접속 차단 + 태스크 워치독 (FW-3, FW-4)`)가 처음 넣었습니다.

| | 워치독 | 60초 블로킹 | 결과 |
| --- | --- | --- | --- |
| `b4c6db3` (이전) | **없음** | 있음 | 60초를 그냥 기다렸다가 저장·연결 성공 → **정상 동작** |
| `6c226b6` (현재) | **8초** | 있음 | 8초에 패닉 리셋 → **저장 직후 리부트** |

`wifiSetup()` 함수 자체는 두 버전이 **완전히 동일**합니다(비블로킹 포털도 예전부터 그대로).
포털 구조가 바뀐 게 아니라, **원래 무해했던 60초가 워치독이 생기면서 치명적이 된 것**입니다.

> 이 업데이트는 WiFi 설정 경로를 **두 단계에서 각각** 깨뜨렸습니다.
> `CALIBRATION_MODE` 전환 → **7번**(설정 페이지가 안 열림) / 워치독 추가 → **8번**(입력해도 저장이 안 됨).
> 7번을 고쳐야 8번이 드러나서, 한 번에 하나씩 나왔습니다.

### 왜 놓쳤나 — 같은 함정을 MQTT에서는 이미 막아뒀다

`nook-node.ino:162-163` 주석:

> ⚠ MQTT 타임아웃을 늘리려면 이 값도 같이 늘려야 한다. 라이브러리 기본값(소켓 15초 /
> TCP 30초)을 그대로 쓰면 브로커에 못 붙는 것만으로 워치독에 물려 무한 리부트가 된다.

**정확히 같은 사고를 MQTT에 대해서는 예견하고 `MQTT_CONNECT_TIMEOUT_SEC = 2`로 막아뒀는데, WiFiManager에는 적용하지 않았습니다.** 그런데 WiFiManager 기본값(60초)이 MQTT 기본값(15/30초)보다 더 깁니다.

### 해결

MQTT와 똑같은 방식으로 접속 대기를 워치독 예산 안으로 끌어내립니다.

```cpp
const int WIFI_CONNECT_TIMEOUT_SEC = 4;   // 2초(_cpclosedelay) + 4초 = 6초 < 8초

// wifiSetup() 안, autoConnect() 호출 전
wm.setConnectTimeout(WIFI_CONNECT_TIMEOUT_SEC);      // 부팅 시 저장된 자격증명 경로
wm.setSaveConnectTimeout(WIFI_CONNECT_TIMEOUT_SEC);  // 포털 저장 직후 경로
```

> **두 개를 다 걸어야 합니다.** `setConnectTimeout`만 걸면 `_saveTimeout`이 0으로 남아
> **저장 경로만 60초 그대로**입니다 — 정작 문제가 되는 "폰으로 WiFi 입력한 직후"가 안 고쳐집니다.
> (`WiFiManager.cpp:1051-1056` — 저장 경로는 `_saveTimeout`을 우선해서 봅니다)

### ⚠️ 값을 올릴 때

`WIFI_CONNECT_TIMEOUT_SEC`를 **5 이상으로 올리려면 `WDT_TIMEOUT_MS`도 같이 올려야 합니다.**
예산이 `2초(고정) + 이 값`이기 때문입니다. 워치독을 올리면 펌프 보호가 그만큼 늦어지므로
공유기가 느려서 4초로 부족한 경우가 아니면 건드리지 마세요.
4초로 실패하면 시리얼에 `[ERROR] Connect to new AP Failed`가 찍히고 **포털은 그대로 열려 있으므로
다시 입력하면 됩니다** — 리부트되는 것보다 훨씬 낫습니다.

### 저장된 자격증명 초기화

리부트 루프를 돌면서 잘못된 자격증명이 남아 있을 수 있습니다. 시리얼 모니터에 **`r`** 을 보내면
`wm.resetSettings()` 후 재부팅합니다 (`nook-node.ino` loop 안).

---

## 8-1. 폰에 "인터넷 연결 확실치 않음"이 뜬다 — 정상입니다

`Nook-Setup-XXXX` 는 **인터넷이 없는 설정 전용 AP**입니다. 안드로이드가 인터넷 연결을 확인하지
못해 띄우는 경고이고, **기기 고장이 아닙니다.**

### 해야 할 것

1. **"이번만 연결" 또는 "항상 연결"** 을 누릅니다. — **"연결 해제"를 누르면 안 됩니다.**
2. 브라우저에서 **`http://192.168.4.1`** 로 직접 들어갑니다 (자동으로 안 열릴 때).

### ⚠️ "항상 연결"을 누르면 설정 화면이 **자동으로 안 뜹니다**

안드로이드는 "항상 연결"을 누른 네트워크를 *"사용자가 인터넷 없음을 이미 수락한 망"* 으로 표시하고,
그 뒤로는 **로그인/사인인 알림을 더 이상 띄우지 않습니다.** 캡티브 포털 자동 팝업이 그 알림에
얹혀 있으므로, 같이 사라집니다.

**연결은 정상인데 아무것도 안 뜨고 멈춘 것처럼 보이는 상태**가 이것입니다.
이때는 **브라우저 주소창에 `192.168.4.1` 을 직접 입력**하면 설정 화면이 그대로 나옵니다.

### 연결 자체가 됐는지 확인하는 법

폰의 WiFi 상세 화면에서 **IP 주소**를 봅니다.

```
IP 주소  192.168.4.2      ← 이 값이 보이면 AP 접속·DHCP 정상
```

`192.168.4.x` 를 받았다면 무선 구간은 문제가 없습니다. 게이트웨이(`192.168.4.1`)가 곧 기기입니다.
이 상태에서 `192.168.4.1` 이 안 열리면 무선이 아니라 **기기의 웹서버가 응답을 못 하는 것**이므로
**7번(포털 굶김)** 을 보세요.

### 삼성폰에서 특히 주의

`설정 > 연결 > Wi-Fi > Intelligent Wi-Fi > 모바일 데이터로 전환`

이 기능이 켜져 있으면 **인터넷 없는 네트워크에서 자동으로 모바일 데이터로 갈아탑니다.**
그러면 `192.168.4.1` 에 닿지 못해 설정 화면이 열리지 않습니다. 설정 중에는 이 옵션을 끄거나,
경고창 안내대로 이 AP를 **예외 네트워크**로 추가하세요. (모바일 데이터를 잠깐 끄는 것도 방법입니다)

---

## 진단 순서 — 어디가 끊겼는지 4단계로 좁히기

값이 웹에 안 보일 때 **위에서부터** 확인하면 한 번에 좁혀집니다.

| # | 구간 | 확인 방법 | 정상 신호 |
| --- | --- | --- | --- |
| 1 | ESP32 → EMQX | 시리얼 모니터(115200) | `[MQTT] 연결됨` + `센서 전송` |
| 2 | EMQX 도달 | `emqx ctl clients list` | 기기 UUID가 클라이언트로 보임 |
| 3 | EMQX → API | `docker logs nook-api \| grep -i mqtt` | WARN 없음 / `delivered_msgs` 증가 |
| 4 | API → DB → 웹 | 아래 SQL | `last_seen_at` 갱신 + `sensor_data` 행 |

### 결정적 SQL 3종

```sql
-- ① 기기 상태: 소유권 · 마지막 수신
SELECT id, name, user_id, status, last_seen_at, is_active
  FROM devices WHERE id = '<DEVICE_ID>';

-- ② 데이터가 쌓이고 있나
SELECT time, temperature, humidity, soil_moisture
  FROM sensor_data WHERE device_id = '<DEVICE_ID>'
 ORDER BY time DESC LIMIT 5;

-- ③ claim(등록) 됐나
SELECT claim_code, claimed_at, claimed_device_id
  FROM device_provisioning WHERE device_key = '<DEVICE_KEY>';
```

### 해석표

| ① `last_seen_at` | ② 행 | 결론 |
| --- | --- | --- |
| NULL | 0건 | **API가 메시지를 못 받는 중** → 3단계 로그 확인. `deviceId 파싱 실패`면 **1번 사례(재업로드)** |
| 최근 시각 | 있음 | 파이프라인 정상. ①의 `user_id`가 NULL이면 **claim 안 된 것** |
| NULL | 있음 | 이론상 불가 (같은 핸들러에서 처리) |

> **`user_id`가 NULL이면 데이터는 쌓이는데 웹에는 안 보입니다.**
> 수집은 주인 없이도 저장하지만(`findById`), 조회는 소유자 일치를 요구합니다(`findByIdAndUserId`).
> 프로비저닝 도입 후 새로 생긴 함정이며, **에러도 로그도 남지 않아** 찾기 어렵습니다.

---

## 자주 쓰는 명령

```bash
# 컨테이너 상태
docker ps

# API 로그에서 MQTT만
docker logs nook-api --tail 300 | grep -i -E "mqtt|paho|refused|timeout"
docker logs nook-api -f | grep -i mqtt          # 실시간

# EMQX 접속 클라이언트 (클라이언트 ID = 기기의 DEVICE_ID)
docker exec -it nook-emqx emqx ctl clients list

# API의 MQTT 환경변수 (MQTT_ENABLED=true / BROKER_URL=tcp://emqx:1883 여야 함)
docker exec nook-api env | grep -i mqtt

# DB 접속
docker exec -it nook-postgres psql -U nook -d nook
```

---

## 여러 대를 배포할 때 — SoftAP 이름 구분

기기를 나눠줄 때 사용자는 **PC·클론·컴파일이 필요 없습니다.** 굽는 건 제조자(관리자)가 합니다.

| 단계 | 하는 사람 | 내용 |
| --- | --- | --- |
| 1 | 관리자 | 관리자 화면에서 배치 발급 → (device id, device key, 등록 코드) 목록 확보 |
| 2 | 관리자 | 기기마다 `secrets.h`의 id/key를 바꿔 **한 대씩 굽는다** (`#define`이라 재컴파일 필요) |
| 3 | 관리자 | 포장에 **등록 코드**와 **설정용 AP 이름**을 인쇄 |
| 4 | 사용자 | 전원 ON → 폰으로 해당 AP 접속 → 집 WiFi 입력 |
| 5 | 사용자 | 웹에서 등록 코드로 claim |

### ⚠️ AP 이름은 기기마다 달라야 한다

한 공간에 여러 대를 두면 폰 WiFi 목록에 **같은 이름이 여러 개** 떠서 어느 기기를 설정하는지
알 수 없습니다. 그래서 SoftAP SSID에 `DEVICE_ID` 끝 4자리를 붙입니다:

```
Nook-Setup-5f67
```

이 4자리는 관리자 발급 목록의 device id 끝과 같으므로, **포장 라벨에 인쇄해 두면**
사용자가 본인 기기 것을 골라낼 수 있습니다.

굽는 단계에서 부팅 로그에 그대로 찍히니 그 값을 라벨로 옮기면 됩니다:

```
설정용 AP 이름: Nook-Setup-5f67   <- 포장 라벨에 인쇄할 값
```

> WiFi 비밀번호가 소스코드에 들어가지 않는 것도 이 방식의 핵심입니다.
> 사용자에게 `secrets.h`를 편집하게 하면 **남의 WiFi 비밀번호가 저장소 형식 파일에 적히게** 됩니다.

---

## 다음에 기기 하나 붙일 때 체크리스트

1. [ ] `secrets.example.h` → `secrets.h` 복사 (옛 파일 재사용 금지)
2. [ ] **device id(하이픈 O)** → `DEVICE_ID`, **device key(하이픈 X)** → `DEVICE_KEY`
3. [ ] 웹에서 **등록 코드로 claim** — 안 하면 `user_id` NULL이라 화면에 안 뜸
4. [ ] 배선: DHT22 VCC / HW-103 VCC / 릴레이 VCC 전부 **3.3V** (5V 금지)
5. [ ] **컴파일 → 업로드** (파일 수정만으로는 반영 안 됨)
6. [ ] 시리얼 첫 화면 `기기 토픽: nook/<UUID>/*` 에 **하이픈 확인**
7. [ ] `Nook-Setup` AP에 접속해 **2.4GHz** WiFi 등록 (ESP32는 5GHz 못 잡음)
   - AP는 뜨는데 **설정 페이지가 안 열리면 7번 사례** — 라우터·폰 의심 전에 `loop()` 블로킹부터 확인
8. [ ] 30초 뒤 `sensor_data` 조회 → 행이 쌓이면 완료
9. [ ] 토양 캘리브레이션 끝나기 전까지 `PUMP_DRY_RUN = true` 유지
