# 듀얼 리더 동기화 문제 분석 (2026-11-30)

X4 Pro 두 대로 Diptyx(`xteink-link`, a00b559b) 듀얼 리더를 돌린 실제 구동 영상을 0.25초 간격 프레임으로 측정하고, 원인을 Diptyx 소스에서 찾음. 코드 수정·실기 측정은 아직 하지 않음. Diptyx 리더를 이 저장소로 옮길 때 아래 수정을 함께 넣는 것이 목표.

## 1. 책장 넘김: 오른쪽이 1.25~1.5초 늦음

| | 탭 | 왼쪽 바뀜 | 오른쪽 바뀜 |
|---|---|---|---|
| 1회차 | 19.5초 | 20.0초 | 21.5초 |
| 2회차 | 22.75초 | 23.25초 | 24.5초 |

왼쪽은 탭 후 0.25~0.5초로 정상. 오른쪽이 왼쪽보다 1.25~1.5초 늦음.

### 원인

`src/activities/reader/EpubReaderActivity.cpp`(왼쪽 기기)에서 위치를 알리는 순서:

1. `renderContents(...)` — 페이지를 그리고 e-ink 갱신
2. `saveProgress(...)` — SD에 진행 위치 저장
3. `linkPosition.store(...)`, `linkPositionDirty.store(true)`
4. 다음 루프의 `serviceLink()`에서 `session.publish(...)`

오른쪽은 왼쪽 화면 갱신과 저장이 끝난 뒤에야 `State`를 받아 그리기 시작함. 두 화면이 동시가 아니라 차례로 그려짐.

### 수정안

- 넘길 페이지(spine, page)가 정해지는 즉시, 그리기 전에 `linkPosition`을 기록하고 `requestUpdate(true)` 수준으로 바로 `publish`.
- 오른쪽은 `State`를 받으면 바로 렌더를 시작(대기 루프 없이).
- 기대 효과: 시차 0.2~0.3초 정도(추정, 미측정).
- 주의: 왼쪽 렌더가 실패하거나 챕터 로드가 늦을 때 오른쪽이 먼저 앞서 가는 경우를 처리(왼쪽이 최종 위치를 다시 publish하면 오른쪽이 따라가므로 큰 문제는 아님).

## 2. 야간 모드: 한 번은 맞고, 한 번은 약 3.5초 어긋남

- 27~32초: 오른쪽에서 켬 → 왼쪽 약 0.25초 뒤 따라옴(정상).
- 41~43초: 오른쪽 프런트라이트 패널에서 밝기 슬라이더 조절.
- 약 44.5초: 오른쪽에서 야간 모드 끔 → 오른쪽만 밝아지고 왼쪽은 반전 상태 유지.
- 약 47.5초: 오른쪽 패널을 다시 조작 → 약 48.5초에 왼쪽이 따라옴.

### 동기화 구조 (Diptyx)

- 표시 상태 `DisplayState{night, lightOn, brightness, warmth, locked}`는 Hello에 실려 감(`UnitLinkProtocol.h`).
- 바뀌면 `Session::setDisplay()`가 즉시 Hello 전송, 연결 중에는 `HELLO_LINKED_MS` = 1000ms마다 다시 보냄.
- 로컬 변화는 `UnitLinkService::tick()`이 최대 150ms(`DISPLAY_SEND_MS`)마다 보냄.
- 받는 쪽은 `news = displayDiff(peer, peerDisplay) & displayDiff(peer, cfg.display)`인 부분만 `applyDisplay()`로 적용.

패킷 하나를 잃어도 1초 안에 다시 오므로, 3.5초 어긋남은 전송 손실만으로는 설명되지 않음.

### 의심 원인

1. **화면 갱신 누락(유력):** `applyDisplay()`는 `SETTINGS.screenInverted`를 바꾸고 `activityManager.requestUpdate()`를 부름. 그런데 리더의 `discardOverlayPage()`는 그 뒤 `serviceLink()`에서 `takeNightApplied()`로 처리됨. 렌더가 먼저 돌면 이전 반전 상태의 페이지 사본으로 그려지고, 다음 갱신 요청(오른쪽의 다음 변경)이 올 때까지 그대로 남을 수 있음. 영상 흐름(다시 만지자 그제야 바뀜)과 맞음.
2. **슬라이더 되돌림 충돌:** 슬라이더를 끄는 동안 A가 25로 움직였는데, B가 조금 전 A 값 30을 적용하고 되돌려 보내면, A에서는 `peerDisplay`와도 `cfg.display`와도 달라서 30을 적용함 → 방금 움직인 값이 덮어써짐. 어느 쪽 값이 이길지 정해져 있지 않음.

### 수정안

- 상대 기기에서 야간 모드가 바뀌면 사본을 먼저 버리고 전체 다시 그리기를 확실히 요청(`applyDisplay` 안에서 플래그와 갱신 요청 순서를 맞추거나, 리더가 `takeNightApplied()` 직후 다시 `requestUpdate()`).
- `DisplayState`에 변경 카운터(또는 마지막 변경 시각+unitId)를 넣어 **마지막으로 바뀐 쪽이 이기게** 함. 자기 변경의 되돌림(echo)은 무시.
- 야간 모드 같은 단발 변경은 Hello 하트비트에 기대지 말고 확인 응답(ack) 있는 메시지로 보내는 것도 검토(프로토콜 버전 올림).

### 확인 방법 (X4 Pro 도착 후)

두 기기 시리얼 로그에서 `Night mode off, as on the other unit` 시각과 리더의 렌더 로그 시각을 비교. 로그가 바로 찍히는데 화면이 늦으면 원인 1, 로그 자체가 늦거나 값이 되돌아가면 원인 2.
