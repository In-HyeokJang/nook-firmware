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
8. [ ] 30초 뒤 `sensor_data` 조회 → 행이 쌓이면 완료
9. [ ] 토양 캘리브레이션 끝나기 전까지 `PUMP_DRY_RUN = true` 유지
