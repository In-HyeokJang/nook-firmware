// ============================================================================
//  secrets.example.h  —  자격증명/기기 설정 템플릿
// ----------------------------------------------------------------------------
//  이 파일을 같은 폴더에 secrets.h 로 복사한 뒤 값을 채우세요.
//    (secrets.h 는 .gitignore 에 등록되어 커밋되지 않습니다 — WiFi 비번이 새지 않게)
//
//  Arduino IDE 는 스케치 폴더의 .h 를 자동으로 함께 컴파일하므로
//  별도 설정 없이 nook-node.ino 옆에 두기만 하면 됩니다.
// ============================================================================
#pragma once

// ---------- WiFi ----------
#define WIFI_SSID       "your-wifi-ssid"
#define WIFI_PASSWORD   "your-wifi-password"

// ---------- 기기 식별자 ----------
// nook-web 에서 기기를 등록하면 발급되는 UUID.  MQTT 토픽이 이 값으로 구성됩니다.
//   예: nook/9d2esd6e0-f2s8-4384-a5e2-3c46c3211e436/sensor
#define DEVICE_ID       "00000000-0000-0000-0000-000000000000"
// MQTT 인증용 device key. 발급된 device key(비밀 — 노출 금지).
// 관리자 발급 페이지의 device key 값으로 채우세요.
#define DEVICE_KEY      "0000000000000000000000000000000000000000"

// ---------- MQTT 브로커 (EMQX) ----------
// 서버는 평문 TCP 1883 을 씁니다 (TLS/8883 미설정 — WiFiClientSecure 불필요).
#define MQTT_BROKER     "54.380.123.77"   // 브로커 호스트 또는 IP
#define MQTT_PORT       1883
