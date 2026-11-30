# Anki 듀얼·기기 간 기록 동기화 설계 (초안, 2026-11-30)

기반: 사용자의 X4 Anki **UI v7** (`docs/anki.md`, `src/anki/*`). 듀얼 화면 연결은 아래 구현 상태를 참고한다. 독립 학습 기록 병합과 영속 일지는 아직 설계 단계다.

## Current implementation (protocol 8)

Available only in `x4-link` and `x4pro-link`. In the Anki library, select the study-mode
row to cycle Single / Dual left / Dual right, then open the same deck or language's
Combined profile on both devices. The choice is session-local, not a saved setting.
The left unit confirms the date and owns scheduling, evaluation and card selection.
It keeps the question visible; the right unit hides the answer until Reveal and then
renders its local deck copy. Answer pages are local to each screen's geometry.
Both units can reveal and select/confirm Again or Good. Presses include the displayed
card sequence, so an old screen cannot rate the next card. Selected-rating flags return
to the right display. Both devices must use protocol 8.

Pairing includes a fingerprint of verified deck content/index and ID, in sorted profile
order. Different decks, profiles or roles fail pairing. This is a compact 32-bit identity,
not cryptographic authentication. The receiver looks up card IDs in the sorted index.

After evaluation the left saves its normal X4PRG2 state and sends that encoded state.
It waits before advancing. The right validates, writes and reads back the state before
confirming delivery. SD failure retains the pending evaluation on the left for retry.
Each new evaluation is saved immediately; only a failed write waits one second before retry.
Duplicate state installation is idempotent; newer/conflicting local progress is rejected
rather than overwritten. A follower can accept a sequence gap while preserving its last
valid physical slot, without changing the 64-byte/two-slot format.

The radio and checked session allocation belong to the study activity and are released
on exit or fatal error. Serial radio diagnostics refuse to take over an active study.
Accepted remote study events refresh inactivity; heartbeats alone do not. Pending
progress writes keep both devices awake until saved or the user leaves study.
No worker, extra framebuffer, persistent mode or external library is added.
The activity's Link allocation is 7,080 bytes on the ESP32-C3 compiler (Session itself:
7,064 bytes; compile-time sizeof, not a runtime heap measurement). It and the 6,144-byte
receive ring coexist with the radio driver, fonts and storage buffers. Device heap,
largest-block, stack and power measurements remain pending; host tests cannot establish
the C3 resource margin.

Limits: the sender's retry queue is RAM-only. A sender power loss or forced Home/exit
before the peer confirms leaves the local SD record but does not guarantee a peer copy.
Back can leave while waiting, retaining only the leader's local SD record. If the leader
restarts, re-enter study on both devices; the right stops on a changed leader session token
instead of confusing reset packet counters with old confirmations.
Daily new-card counters remain local; the remote card state is replicated, not the
daily counter file. End-link notification is best effort. This is not AnkiWeb sync.

### Journal exchange (protocol 9, implemented 2026-11-30)

Merging progress studied separately. Every evaluation a unit saves on its own (Single, or as
Dual left) is appended to `/Anki/sync/journal.bin` (160-byte entries: unit id, per-unit seq,
deck fingerprint, profile, day, rating, card state before and after, CRC32). Unit ids live in
`/Anki/sync/device.bin`, per-peer marks in `/Anki/sync/peers/<id>.bin` (received = the
peer's entries applied here, sent = this unit's entries the peer holds; two CRC slots).
Hello carries the unit id. When Dual left links, it runs `anki::JournalSync` on the date
screen and starts study only when it is Done:
1. Pull: `JournalReq`/`JournalData`/`JournalEnd` fetch the right unit's entries after the
   mark, a window of 4, re-asked on loss. `mergeRemote()` per entry: Skipped (already held),
   Adopted (this unit still had the entry's start: its result is taken bit for bit), Merged
   (both studied the card: the rating is applied on top, on the later day; approximate).
   Merged results go to the right unit as storage-confirmed `AnkiCommit`s.
2. Push: the current state of every card in the left journal after the sent mark.
3. Marks: an `ANKI_COMMIT_MARKS` commit stores the right unit's marks, then the left saves its own.
Each `AnkiCommit` also names the left journal entry it carries (`journalSeq`); the right unit
advances its received mark with it, so dual-study entries are never pulled back and counted
twice after a role swap. Entries for a deck one SD card lacks are skipped, not fatal.
Limits: the pull position is saved every window, so a power cut can repeat up to 4 entries
(a repeated Merged entry counts its rating twice); journals are never pruned.
Host check `sync-test` covers separate study, exact adoption, a conflict merge, marks, an
immediate repeat, a role swap, a lossy cable, dual-study marks and a missing deck. The X4
showed no regression in Single study or the Right waiting screen (58,428 B free, largest
block 55,284 B); an actual two-device sync is untested.

Hardware checks (before publication): back up progress; use `sample-ja`. Verify reveal
privacy, two-press evaluations from each device and SD equality; remove/reinsert the
right SD while saving, restart the right before confirmation, and reconnect after loss.
Check single/combined profiles, mismatched decks, all four orientations and remapped
keys. Repeat enter/exit and long cards while measuring internal free bytes (>50 KB C3
target), largest blocks, render stack and radio cleanup. Verify standalone reading after exit.

## 목표

1. 듀얼로 공부할 때: 왼쪽에 문제, 오른쪽에 정답. 정답 공개 전에는 오른쪽에 정답을 보이지 않는다. 양쪽 버튼으로 공개·평가할 수 있다. 평가는 한 번만 기록된다.
2. 듀얼로 쓰다가 **어느 기기든 단독으로** 이어 공부할 수 있다.
3. **두 기기를 각자 단독으로 쓰다가** 다시 연결하면 기록이 합쳐진다.
4. **기존 v7 진도(`X4PRG2`)를 지우거나 형식을 바꾸지 않는다.** 이미 SD에 있는 학습 기록이 그대로 이어져야 한다.

## v7 저장 구조 (변경하지 않음)

```text
/Anki/progress/individual/<deck_id>/<card_id>.bin   # 카드별 64바이트 슬롯 2개
/Anki/progress/combined/<deck_id>/<card_id>.bin
/Anki/progress/calendar.bin                         # 마지막 확인 날짜
```

슬롯 내용: `X4PRG2`, cardId, stability, difficulty, lastDay, dueDay, reviews, lapses, sequence, pendingAgain, CRC32. 바이트 53~59는 v2 디코더가 0을 요구하므로 **쓰지 않는다**(쓰면 기존 펌웨어가 손상으로 판단).

v7은 카드마다 **FSRS 결과만** 저장하고 복습 이력은 없다. 그래서 "모든 복습 기록을 모아 처음부터 다시 계산"은 기존 기록에 대해서는 불가능하다.

## 방식: 카드 상태 = 기준, 옆에 변경 일지(journal)

### 새 파일 (v7 펌웨어는 읽지 않으므로 무해)

```text
/Anki/sync/device.bin                       # 이 기기 ID(MAC 6바이트) + 일지 순번 카운터
/Anki/sync/journal/<profile>/<deck_id>.log  # 이 기기에서 확정한 평가, 추가만
/Anki/sync/peers/<peer_mac>.bin             # 상대별 "어디까지 주고받았나"
```

일지 한 줄(고정 32바이트 안팎): 기기 ID, 기기별 순번, 카드 ID, 날짜(day), 평가(Again/Good), 평가 직후 카드 상태의 `sequence`, CRC.

- 평가 확정 시 v7과 똑같이 카드 상태를 먼저 저장하고, 성공한 뒤 일지에 한 줄을 추가한다. 일지 쓰기가 실패해도 학습은 막지 않는다(다음 동기화 때 그 카드는 "상태만" 비교로 처리).
- 일지는 동기화가 끝난 앞부분을 잘라낼 수 있다(용량 관리).

### 연결했을 때 합치기

1. 서로 `peers/<상대>.bin`의 순번 이후 일지를 요청해 받는다(UnitLink 책 전송과 같은 청크 방식).
2. 받은 일지의 카드마다:
   - **이 기기에서는 그 카드가 마지막 동기화 이후 바뀌지 않았다:** 상대가 보낸 **카드 상태 64바이트**를 그대로 채택한다. 정확하다. 대부분의 경우가 여기에 해당한다(각자 다른 카드를 공부했거나 한쪽만 공부함).
   - **양쪽 모두 그 카드를 따로 평가했다(충돌):** 이 기기 상태 위에 상대의 평가들을 날짜순으로 FSRS에 다시 적용한다. 두 기기의 복습 날짜가 섞이지 않으면 정확하고, 섞이면 근사다. 평가 횟수(`reviews`, `lapses`)는 양쪽 합으로 맞춘다.
3. 양쪽이 같은 규칙과 같은 입력으로 계산하므로 결과 상태가 같아진다. 마지막에 카드 상태 CRC를 교환해 검증한다.
4. 완료 후 `peers/`의 순번을 갱신한다. 중간에 끊기면 다음 연결 때 같은 지점부터 다시 한다(멱등: 기기 ID + 순번으로 중복 제거).

### 듀얼 학습 중

- 평가는 왼쪽(메인)이 확정·저장하고, 같은 일지 줄과 새 카드 상태를 즉시 오른쪽으로 보낸다. 오른쪽은 받은 상태를 그대로 저장한다. → 듀얼 중에는 양쪽 기록이 항상 같다.
- 오른쪽 버튼 입력은 UnitLink `Key`처럼 왼쪽으로 전달되고, 왼쪽이 두 번 누르기 확정 규칙을 그대로 적용한다(중복 평가 방지).
- 정답 공개 전 오른쪽 화면: 빈 화면 또는 "정답 대기". 공개 후 정답 영역(읽기·뜻·예문)을 오른쪽이 자기 덱 사본에서 읽어 그린다. 전송량은 카드 ID뿐이다.

### UnitLink 메시지

**2026-11-30 구현(프로토콜 버전 7):** `AnkiCard`/`AnkiCardAck`, `AnkiKey`/`AnkiKeyAck`, `AnkiCommit`/`AnkiCommitAck` (타입 18~23, `lib/UnitLink`). 날짜는 별도 메시지 대신 `AnkiCard`에 포함했다. 동작 규칙:

- `AnkiCard`: 최신 하나만 유지, 확인될 때까지 재전송, 링크가 다시 살아나거나 오른쪽이 재시작하면 다시 보냄.
- `AnkiKey`: 최대 4개 순서대로, 각 한 번만. 링크가 끊기면 버림(늦은 입력 방지).
- `AnkiCommit`: 최대 8개 순서대로, 각 정확히 한 번. 링크가 끊겨도 버리지 않음. 오른쪽 수신함이 가득 차면 확인하지 않아 왼쪽이 계속 재전송(유실 없음).
- PC 테스트 12개: 프레임 왕복·잘못된 값 거부, 역할 검사, 최신 카드 대체, 링크 전 게시, 재시작, 덱 불일치, 손실 25% 버튼 순서, 링크 끊김 버튼 폐기, 손실 30%·손상 10%에서 기록 40개 정확히 한 번 순서대로, 링크 끊김 중 기록 보존, 가득 찬 수신함, 송신 큐 한도.
- `JournalReq`/`JournalData`(따로 공부한 기록 합치기)는 아직 없음.

처음 설계안:

| 메시지 | 방향 | 내용 |
|---|---|---|
| `AnkiCard` | 왼→오 | 덱 ID, 프로필, 카드 ID, 면(문제/정답), 정답 페이지 |
| `AnkiKey` | 오→왼 | 공개/다시/보통/페이지/Back (순번 + 확인) |
| `AnkiCommit` | 왼→오 | 일지 한 줄 + 새 카드 상태 64바이트 |
| `JournalReq` / `JournalData` | 양방향 | 마지막 동기화 이후 일지·상태 청크 |
| `AnkiDate` | 왼→오 | 오늘 날짜(day). X4 Pro RTC가 기준 |

같은 단어장 확인: Hello 또는 `AnkiCard`에 덱 manifest 해시를 넣어, 양쪽 덱이 다르면 듀얼 Anki를 시작하지 않는다.

## 날짜

- v7은 날짜를 사용자가 직접 확인(YY/MM/DD)하고 마지막 확인 날짜보다 이전으로는 못 간다.
- 듀얼: 왼쪽 기기의 날짜를 쓴다. X4 Pro는 RTC가 있어 자동, X4는 v7 방식(수동)과 `TrustedTime`(딥슬립 유지, Wi-Fi NTP)을 함께 고려.
- 합치기 순서는 day 단위. 같은 날 안의 순서는 기기 ID와 순번으로 고정한다.

## 하지 않는 것

- 기존 v7 진도 파일의 형식 변경·초기화.
- AnkiWeb 동기화(별도 과제).

## 미정·확인 필요

- 일지 줄 형식과 잘라내기 정책의 세부.
- 충돌 시 FSRS 재적용이 당일 재출제(`pendingAgain`) 규칙과 어떻게 맞물리는지. 당일 재출제는 2026-11-30에 "다른 카드 5장 뒤"에서 "1분 뒤"(`AnkiStorage::AGAIN_DELAY_MS`)로 바뀌었다. 대기 시각은 RAM에만 있고 SD에는 `pendingAgain` 표시만 남으므로, 듀얼에서는 왼쪽 기기의 대기 목록이 기준이다.
- X4 단독 사용 시 날짜 자동화 범위(v7은 의도적으로 수동).
