# CrossPoint KO Dual — 소스 검증 및 설계 검토 (2026-11-30)

검증 방법: 아래 저장소를 실제로 clone하여 소스·커밋·platformio.ini를 직접 확인함. 코드 수정·빌드·실기 테스트는 하지 않음.

| 저장소 | 확인한 리비전 |
|---|---|
| crosspoint-reader-ko `release/korean` | `01b23376` (= 사용자 fork `develop`, `release/korean` 동일) |
| crosspoint-diptyx `xteink-link` | `a00b559` (2026-11-05) |
| CrossNext | `395b54d` (2.1.0, 2026-11-24) |
| crossink-cards-anki | `ba4e7356` (2026-10-10) |
| touch-licorice-apps Anki | 웹페이지/README만 확인 |

표기: ✅ 소스로 확인 / ⚠️ 추론·미측정 / ❌ 기존 계획과 다름

---

## 핵심 결론 (요약)

1. ❌ **Diptyx의 듀얼 방식은 "화면 전송"이 아니라 "페이지 동기화"**다. 양쪽 기기가 각자 EPUB을 렌더링하고, 왼쪽이 `State(spine, page)`를 보내면 오른쪽이 `page+1`을 그린다. 책 파일 자체도 링크로 복사해 준다(`FileReq/FileData`).
2. ❌ **"X4가 RAM이 부족해 EPUB을 못 그린다"는 전제는 틀렸다.** 한국판의 기본 타깃(`env:default`)이 바로 X4(ESP32-C3)이며, X4는 이미 단독으로 한국어 EPUB을 렌더링한다. 단독 전자책 기능을 유지해야 하므로 파서/폰트 코드는 어차피 X4 펌웨어에 들어 있다.
3. ✅ → **권장: 페이지 동기화 방식 우선**, 화면 전송은 비권장(이유는 §5·6). 진짜 RAM 위험은 렌더링이 아니라 **리더가 열린 상태에서 Wi-Fi 드라이버(ESP-NOW)를 켜는 비용**이며, 이것을 가장 먼저 측정해야 한다.
4. ❌ Diptyx의 기본 링크는 ESP-NOW가 아니라 **포고 핀(USB D+/D−)을 UART로 쓰는 유선 링크**다. ESP-NOW는 `x4pro-radio` 옵션 빌드. 그리고 **X4 Pro끼리만 지원**(`HalLink::isSupported()`가 X4 Pro 보드만 true) → X4 지원은 새로 추가해야 한다.
5. ❌ Diptyx `xteink-link`은 **CrossPoint 1.6.5 기반**, 한국판은 **2.0.0 기반**. 공통 조상 `149dd532`(10-03) 이후 Diptyx +175커밋, 한국판 +419커밋. **브랜치 병합은 불가능, 모듈 단위 수동 이식**이 맞다.
6. ✅ 한국판 SDK(freeink-sdk)에 이미 ESP-NOW 전송 라이브러리 **`NearbyTransfer`**가 있다(MIT, 1024바이트 청크/224바이트 호환 청크, CRC32, 재전송 세션). 전송 계층 후보로 검토할 가치가 있다.
7. ❌ **일본어 세로쓰기는 한국판에 구현돼 있지 않다**(`writing-mode` 처리 코드 없음). 듀얼 기능과 별개의 대형 과제 → v1.0 범위에서 제외 권장.
8. ✅ 모든 참고 프로젝트가 MIT. 라이선스 충돌 없음. 단 **JLPT N1 단어장(체크북/기출) 데이터는 출판물 저작권 문제가 있으므로 공개 저장소에 올리지 말 것.**

---

## 1. 기반 커밋 01b23376 적절성 — ✅ 적절

- `01b23376` = `release/korean` HEAD. `2.0.0-ko.2` 태그 이후 커밋 3개는 `test:`(들여쓰기 테스트), `style:`(clang-format), `ci:`(cppcheck 러너) → **기능 변화 없음**.
- 한국판은 상위 CrossPoint `master`를 `42d58daa`(2026-11-01)까지 병합한 상태 → 최신 2.0 계열.
- 사용자 fork: `origin/develop` = `01b23376` 이미 Publish 완료 ✅. 로컬 clone도 `develop` 체크아웃, `freeink-sdk` 서브모듈(`5e94fe7`) 초기화 완료 ✅.
- 권장: GitHub Desktop에서 `01b23376`에 태그 `base/2.0.0-ko.2` 생성(History → 커밋 우클릭 → Create Tag). 나중에 한국판 신버전이 나오면 `release/korean`을 upstream에서 갱신 → `develop`에 병합.

## 2. PlatformIO 빌드 환경 — ✅ 확인

공통: 플랫폼 `pioarduino/platform-espressif32 55.03.311`, 16MB 플래시, `freeink-sdk` 서브모듈 필수(없으면 빌드 실패).

| 기기 | 개발용 env | 릴리스 env | 보드/특징 |
|---|---|---|---|
| X4 | `default` | `gh_release` | `esp32-c3-devkitm-1`, PSRAM 없음, `EINK_DISPLAY_SINGLE_BUFFER_MODE=1`, X4+X3 겸용 바이너리, `firmware_tuned_c3`(Arduino 코어 재빌드로 힙 ~32–37KB 확보 → **첫 빌드가 매우 느림**, 이후 캐시) |
| X4 Pro | `x4pro` | `x4pro-gh_release` | `esp32-s3-devkitc1-n16r8`, `dio_opi`, `BOARD_HAS_PSRAM`, USB MSC, SDMMC 1-bit, `base`만 상속(코어 재빌드 안 함) |

- 소스 주석 기준 X4 Pro: ESP32-S3, 16MB flash / 8MB PSRAM, SSD1677 패널 + GT911 터치, 정전식 Home 키, **RTC 있음**(`FREEINK_CAP_RTC`). X4: **RTC 없음**.
- 해상도: 양쪽 모두 패널 800×480(세로 사용 시 480×800), 1bit 버퍼 48,000바이트 ✅ (`FreeInkDisplay.h`).
- ❌ `x4pro-radio` / `UNITLINK_RADIO=1`은 **Diptyx에만 있고 한국판에는 없음**. 한국판에 추가할 env 제안: `x4-link`, `x4pro-link` (기존 env는 손대지 않음).

## 3. Diptyx 무선 통신 모듈 실제 구조 — ✅ 확인

| 파일 | 줄 수 | 역할 |
|---|---|---|
| `lib/UnitLink/UnitLinkProtocol.h` | 495 | 프레임·메시지 정의, 파서 (플랫폼 독립) |
| `lib/UnitLink/UnitLinkSession.{h,cpp}` | 852 | 페어링, 하트비트, ACK/재전송, 상태 머신 (플랫폼 독립) |
| `lib/UnitLink/BookTransfer.{h,cpp}` | 158 | 책 파일 청크 전송 |
| `lib/hal/HalLink.{h,cpp}` | 362 | 전송 계층: UART(포고) 또는 ESP-NOW(`UNITLINK_RADIO`) |
| `src/util/UnitLinkService.{h,cpp}` | 858 | 앱 쪽 서비스(세션 구동, 북마크/레이아웃 동기화) |
| `src/activities/settings/LinkActivity.{h,cpp}` | 198 | 페어링 UI |
| `test/unit_link/*` | — | 프로토콜/세션/책전송 **호스트 테스트** (PC에서 실행 가능) |

- 프레임: `[SOF 0xA5][type][len][payload ≤200][CRC16-CCITT]`, 프로토콜 버전 6.
- 메시지: Hello(역할·버전·책ID·**레이아웃 해시**), State(왼→오 페이지), Key(오→왼 버튼), Ack/KeyAck, Book(책 경로), Marks(북마크), Layout(텍스트 설정 14개 + SD 폰트명 32B), Goto, Close, End, Sleep, FileReq/FileData(책 복사, 24청크 윈도).
- ESP-NOW 구현: 채널 1 고정(AP 연결 중이면 AP 채널), 피어 확정 전엔 브로드캐스트 → 확정 후 유니캐스트(MAC 레벨 ACK/재시도), 수신 링버퍼 8KB, 패킷 ≤205B(ESP-NOW v1 한도 250B 이내).
- 이전 분석의 코드 조각은 **실재함**: `EpubReaderActivity.cpp:1242` `step = (spreadActive() || linkLeader()) ? 2 : 1`, `:2442` `target = remote.page + 1`. 오른쪽은 다른 챕터면 `section.reset()` 후 해당 챕터를 다시 연다.
- 오른쪽 버튼은 `Key`로 왼쪽에 전달되어 **왼쪽이 실행** → 중복 이동 방지 구조가 이미 있음.

## 4. ESP32-C3 ↔ ESP32-S3 ESP-NOW 호환성 — ✅ 호환 (⚠️ 성능은 미측정)

- ESP-NOW는 칩 무관 802.11 vendor action frame 프로토콜이라 C3↔S3 통신 가능. 같은 pioarduino/IDF로 빌드하므로 버전 차이 문제도 없음.
- 조건: 양쪽 같은 채널, Wi-Fi STA 모드. 한쪽이 공유기에 연결 중이면 채널이 바뀌므로 듀얼 모드 중 Wi-Fi 기능(KOReader Sync, 웹서버)은 채널 충돌 처리 필요(Diptyx도 주석으로 언급).
- 패킷 크기: v1 250B. v2(1470B)는 양쪽 v2일 때만 → `NearbyTransfer`가 1024/224 두 청크를 두는 이유.
- ⚠️ 이론 수치(25KB/s)는 측정값이 아님. 페이지 동기화 방식이면 페이지당 수십 바이트라 속도가 사실상 무관해진다.

## 5·6. 최적 듀얼 방식 — 페이지 동기화 vs 화면 전송

| 항목 | 페이지 동기화 (Diptyx 방식) | 화면(프레임) 전송 |
|---|---|---|
| 페이지당 전송량 | 수십 바이트 | 1bit 48KB, **안티앨리어싱 켜면 BW+회색조 2면 ≈ 144KB** |
| X4 RAM | 평소 단독 리더와 동일 + Wi-Fi | 수신 버퍼 + Wi-Fi, 대신 파서 해제 가능 |
| X4 펌웨어 크기 | 변화 거의 없음 | 단독 모드 때문에 파서는 어차피 포함 |
| 지연 | X4 자체 렌더링 시간 | 전송 + 화면 갱신 |
| 핵심 위험 | **양쪽 페이지네이션 일치** | 전송 속도·패킷 손실·RAM 단편화 |
| 기존 코드 | Diptyx에 완성·테스트 존재 | 새로 작성 |

**권장: 페이지 동기화.** 페이지네이션 일치를 위한 필수 조건:
- 양쪽 **같은 `.cpfont` SD 폰트** 사용. ⚠️ TTF/OTF 직접 로드는 PSRAM 기기 전용이라 X4 Pro에서만 가능 → X4 Pro가 TTF를 쓰면 X4와 페이지가 어긋남. 듀얼 모드에서는 TTF 금지 또는 경고.
- 같은 텍스트 설정(Diptyx `Layout` 메시지가 해결), 같은 펌웨어 버전(섹션 캐시 형식), 같은 해상도(✅ 동일).
- 불일치 감지: Hello의 레이아웃 해시(이미 있음).
- 오른쪽 기기 책 파일: `FileReq/FileData`로 X4 Pro → X4 자동 복사 가능.

화면 전송은 "페이지 동기화가 실측에서 실패한 경우"의 대안으로만 남겨 둘 것.

**가장 먼저 측정할 것(⚠️):** X4에서 리더를 연 상태로 `WiFi.mode(WIFI_STA)` + `esp_now_init()` 했을 때의 free heap / largest block. Diptyx 주석에 "독서 세션이 남기는 free heap ~50KB" 언급이 있어, C3에서 Wi-Fi 드라이버를 같이 올리면 빠듯할 수 있다. 이 수치가 전체 설계의 성패를 가른다.

## 7. 한국판 기능을 유지하며 이식하는 방법

1. `feature/unitlink`에서 **플랫폼 독립 부분부터** 그대로 이식: `lib/UnitLink/*` + `test/unit_link/*`. PC 호스트 테스트로 검증(하드웨어 불필요).
2. `HalLink`는 **ESP-NOW 경로만** 이식. 포고 UART 경로는 X4 Pro 전용 핀(GPIO19/20)이고 USB를 끊으므로 제외. `isSupported()`에 X4 추가. (대안: SDK `NearbyTransfer`의 `EspNowTransport`를 `unitlink::Port`로 감싸기.)
3. `UnitLinkService`, `LinkActivity` 이식 → 한국판 설정 메뉴/I18n(한국어 문자열) 구조에 맞춤.
4. 리더 훅은 **수동 재적용**: 한국판 `EpubReaderActivity.cpp`(3618줄)와 Diptyx(3681줄)는 기반이 달라 diff 붙여넣기 불가. `linkLeader()/linkFollower()`, 페이지 step, 원격 State 처리, Key 처리 지점만 최소 삽입.
5. 전부 `#if UNITLINK_RADIO`로 감싸고 새 env에서만 활성화 → 기존 `default`/`x4pro` 빌드는 바이트 단위로 원본과 동일하게 유지 가능.
6. 각 파일 상단 저작권 표기 유지, `NOTICE`에 Diptyx 출처 추가.

## 8. Anki / FSRS 구현 후보

| 후보 | 방식 | 알고리즘 | 대상 기기 | 판단 |
|---|---|---|---|---|
| **CrossNext** `src/apps_local/study/` | 기기 내 오프라인 | **FSRS-5** (19개 가중치, Anki 기본값, 호스트 테스트 벡터 있음) | X4 Pro 전용(학습 화면이 PSRAM 사용) | **`StudyFsrs`(~240줄)·`StudyScheduler`만 추출 이식 권장.** 화면(Activity)은 X4 저메모리용으로 새로 작성 |
| crossink-cards-anki | Docker 브리지 서버가 공식 Anki 엔진으로 스케줄링, 기기는 리뷰 로그(`reviews.ndjson`) 업로드 | 서버 측 | X3/X4 등 | 오프라인 FSRS 요구와 불일치. 추후 AnkiWeb 연동 시 참고 |
| touch-licorice Anki | 순정 XTOS용 Lua 앱 | FSRS 4.5 | X4 Pro(순정 펌웨어) | 코드 이식 불가(Lua). `apkg2cards.py` 변환기 아이디어만 참고 |

- ⚠️ 현재 최신은 **FSRS-6**(가중치 21개, 감쇠 학습). CrossNext는 FSRS-5. 3,539장 개인 학습에는 FSRS-5 기본값으로 충분 → 먼저 FSRS-5로 구현, 나중에 6으로 확장. 공식 구현(open-spaced-repetition의 py-fsrs 등)의 테스트 벡터로 검증할 것(해당 저장소 라이선스는 이번에 직접 확인하지 않음).
- 버튼 2개(다시/보통)는 FSRS의 Again=1, Good=3만 쓰면 되므로 문제없음.
- 날짜: X4는 RTC 없음 → 단독 모드에서는 수동 날짜 보정 또는 Wi-Fi 시 NTP(한국판 `TrustedTime` 라이브러리 존재). 듀얼 모드에서는 X4 Pro(RTC 있음)가 날짜 기준.
- 저장 형식 제안(X4 저메모리 대응): PC에서 TSV → 바이너리 변환. 카드 텍스트 파일 + 오프셋 인덱스 + **고정 길이 상태 레코드**(카드당 ~16B, 3,539장 ≈ 57KB, SD에서 랜덤 접근, 전체를 RAM에 올리지 않음) + 추가 전용 리뷰 로그. 단어장별 폴더로 독립 기록.
- 듀얼 Anki: 오른쪽에 정답 텍스트를 보내는 대신 **카드 ID + 단어장 해시**만 보내고 X4가 자기 사본에서 렌더링(정답 공개 전에는 아무것도 안 보냄). 기록은 X4 Pro만 저장 → 기존 Key/KeyAck 패턴으로 중복 평가 방지.

## 9. 라이선스 호환성 — ✅ 전부 MIT

| 프로젝트 | 라이선스 |
|---|---|
| crosspoint-reader-ko | MIT (CrossPoint Reader organization) |
| freeink-sdk | MIT (+ OpenX4 community-sdk 파생, MIT) |
| crosspoint-diptyx | MIT (CrossPoint 원본 LICENSE) |
| CrossNext | MIT (+ THIRD-PARTY-NOTICES: CrossInk MIT, AnimatedGIF **Apache-2.0** 등) |
| crossink-cards-anki | MIT (Dave Allie) |
| touch-licorice-apps | MIT (+ NOTICE.md) |

MIT끼리 결합 가능. 의무: 원 저작권 표기와 라이선스 문구 유지. Apache-2.0 코드를 가져올 경우 NOTICE 보존. **단어장 콘텐츠(출판사 JLPT 교재 기반)는 별개 저작물 — 개인 SD카드에만 두고 저장소에는 예시용 가짜 데이터만.**

**추가 확인 (2026-11-30):** 소스는 MIT지만 **펌웨어 바이너리에는 wolfSSL(GPL-2.0)이 링크된다.** 한국판 `platformio.ini`에도 `-DFREEINK_NET_WOLFSSL=1`, `wolfssl/Arduino-wolfSSL @ 5.7.2`가 있다(Diptyx `NOTICE`도 같은 점을 명시). 개인 기기 사용은 문제없지만, 빌드한 `.bin`을 남에게 배포하면 GPL-2.0 조건(소스 제공 등)이 붙는다. 이식 작업 때문에 생긴 문제는 아니며 원본 한국판 바이너리도 같다.

## 10. X4 Pro 도착 전 구체적 작업 (권장 순서)

1. 태그 `base/2.0.0-ko.2` 생성. VS Code + PlatformIO 설치.
2. 원본 빌드: `default`(X4), `x4pro`(X4 Pro) 각각 빌드만 하고 바이너리 크기 기록(`docs/firmware-size-budget.md` 참고). X4 첫 빌드는 코어 재빌드로 오래 걸림.
3. X4 백업: 전체 플래시 16MB 덤프(esptool `read_flash`, PlatformIO 터미널에서 1회 실행 필요) + SD카드 전체 복사(숨김 `/.crosspoint/` 포함). 복구 절차는 `docs/fix-bricked-xteink.md` 확인.
4. `feature/diagnostics`: 시리얼 로그에 free heap / largest block / min free heap 출력. **리더 열린 상태 + ESP-NOW 켜기 측정이 1순위.**
5. **ESP32 개발보드 1개(C3 또는 S3, 수천 원대)를 임시 상대 기기로 사용**하면 X4 Pro 없이도 X4의 ESP-NOW PING/PONG, 버튼 전달, 패킷 손실을 시험할 수 있다. (계획의 "X4 Pro 도착 후" 단계 4–6을 앞당김.)
6. `feature/unitlink`: `lib/UnitLink` + 호스트 테스트 이식(하드웨어 불필요).
7. Anki를 앞당기기: 단독 Anki + FSRS는 X4만으로 개발·검증 가능 → 현재 버전 계획의 v0.6–0.7을 X4 Pro 도착 전으로 이동 권장. PC용 TSV 변환 스크립트, FSRS 호스트 테스트 포함.

### 버전 계획 수정 제안

| 버전 | 기능 | 필요 기기 |
|---|---|---|
| v0.0.1 | 원본 빌드·백업 | X4 |
| v0.0.2 | RAM 진단 (+ ESP-NOW 켰을 때) | X4 |
| v0.1.0 | UnitLink 이식 + 개발보드 상대로 ESP-NOW 연결 | X4 + 개발보드 |
| v0.2.0 | 단독 Anki (TSV) | X4 |
| v0.3.0 | FSRS-5 | X4 |
| v0.4.0 | X4 Pro 원본 확인 + 링크 연결 | 양쪽 |
| v0.5.0 | 듀얼 페이지 동기화 (페이지네이션 일치 검증) | 양쪽 |
| v0.6.0 | 북마크·책 복사·재연결·절전 | 양쪽 |
| v0.7.0 | 듀얼 Anki | 양쪽 |
| v0.9.0 | 장시간 안정성 | 양쪽 |
| v1.0.0 | 통합 | — |

(화면 압축 전송 단계는 페이지 동기화가 실패할 때만 추가. 세로쓰기는 v1.0 이후 별도 과제.)

---

## 미검증 / 남은 확인 사항

- X4에서 리더 + ESP-NOW 동시 사용 시 실제 힙 (가장 중요, 측정 필요)
- 실제 ESP-NOW 처리량·지연·패킷 손실률
- X4와 X4 Pro의 동일 설정 시 페이지네이션 완전 일치 여부(같은 코드·같은 폰트라도 실기 확인 필요)
- 챕터 끝이 홀수 페이지일 때 오른쪽 화면 처리(Diptyx `EpubReaderActivity.cpp:1686` 부근 로직 정독 필요)
- 우철(오른쪽→왼쪽) 듀얼 배치: Diptyx 다른 브랜치의 "Spread Order" 커밋이 `xteink-link`에 적용돼 있는지 미확인
- FSRS 공식 구현 저장소들의 라이선스
- 자석(맥세이프)이 X4 Pro의 홀센서/커버 감지 및 GT911 터치에 미치는 영향 — 실기 필요
