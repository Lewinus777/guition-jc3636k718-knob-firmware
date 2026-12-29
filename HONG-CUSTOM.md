# hong-custom — personal build on top of leeyj 1.4.2

[한국어](#한국어) | [English](#english)

Based on [leeyj/guition-jc3636k718-knob-firmware](https://github.com/leeyj/guition-jc3636k718-knob-firmware) 1.4.2
(MIT). The browser auto-scroll idea and the slide / flip animation looks come from
[javara999's fork](https://github.com/javara999/guition-jc3636k718-knob-firmware) (MIT); the code here was rewritten
without its audio parts. Branch: `hong-custom`, one commit per step (h1 … h10). Firmware version `1.4.2-h10`.

---

## 한국어

### 기능

| 단계 | 기능 | 펌웨어 | 에이전트 |
|---|---|---|---|
| h1 | **브라우저 자동 스크롤**: 등록한 사이트(웨일·크롬·엣지 등 크로미움)가 앞에 있으면 노브가 Scroll 로, 벗어나면 원래 모드로. USB·블루투스 모두 | ✓ | ✓ 설정 창 '자동 스크롤' |
| h2 | **모드 전환 애니메이션**: 원판 회전·줌. Radial 이 아닌 화면에서 위·아래 스와이프로 모드 전환 | ✓ | ✓ 다이얼 설정 |
| h3 | **PC 래디얼 메뉴를 노브 화면에 표시**: 아이콘·선택 칸·이름·단축키·조절 모드. PC 메뉴가 닫혀 있으면 Radial 에서도 스와이프로 모드 전환 | ✓ | ✓ |
| h4 | **테두리 글로우**: 돌리는 방향으로 빛 흐름, 실행 성공 초록 / 실패 빨강 링, 메뉴 열린 동안 글로우 | ✓ | ✓ |
| h5 | 글로우 효과별 켜기·끄기 (PC 설정 창) | ✓ | ✓ |
| h6 | 화면보호기 고양이 테두리에 숨 쉬는 글로우 | ✓ | ✓ |
| h7 | 글로우 3시 방향 색 끊김 수정 | ✓ | |
| h8 | 애니메이션 추가: 세로 슬라이드, 가로축 3D 플립 | ✓ | ✓ |
| h9 | **스크롤 대상 고정**: 창 위에서 `Ctrl+Alt+S` → 마우스를 움직이지 않고 그 창(예: 세컨 모니터 문서)을 노브로 스크롤. USB·블루투스 모두 | ✓ | ✓ |
| h10 | 3D 플립 방향 반대로 | ✓ | |

### 블루투스에서도 되는 이유 (전송량)

화면을 통째로 보내면 360×360 한 장이 약 259KB, 63바이트 보고서로 4,548개 → 블루투스로는 불가능.
그래서 그림 대신 재료와 상태만 보낸다.

- 세트가 바뀔 때만 한 번: 세트 이름, 슬롯 이름·단축키, 아이콘(32×32, 2비트 회색조). 슬롯 5개 기준 보고서 36개(약 2KB). 노브가 기억한다
- 노브를 돌릴 때: "몇 번 칸" 상태 보고서 1개(63바이트)
- 원형 메뉴는 노브가 LVGL 로 직접 그린다 → 돌려도 즉시 반응
- 노브에 세트가 없으면 노브가 PC 에 요청 (이벤트 kind 9). 6개씩 나눠 보내 수신 버퍼가 넘치지 않게
- 애니메이션·글로우는 노브가 직접 계산 (전송량 0). 화면 사본(PSRAM)을 두고 테두리 고리만 다시 계산해 바뀐 띠만 패널로 보내는 부분 갱신
- 스크롤 대상 고정: 노브는 "몇 칸 돌렸음" 이벤트만 보내고 휠은 에이전트가 넣는다

### 설치

`tools/flash.ps1 -Bin <app.bin>` 로 app 영역만 굽는다 (설정·블루투스 페어링 유지). 에이전트는 `pc_agent/` 의 바뀐
파일을 설치 폴더에 덮어쓴다. 원본 1.4.2 로 되돌리려면 원본 `app.bin` 을 같은 방법으로 굽는다.

### 원본 규칙과 다른 점 (검토용)

- PC → 노브 보고서가 **화면과 모드**를 바꾼다: 메뉴 표시(h3), 브라우저 자동 스크롤로 Scroll 전환(h1). 어느 쪽도
  PC 입력(키·휠)을 만들지 않는다.
- 손 동작이 아닌 `agent_send` 두 곳: 메뉴 세트 요청(kind 9, 입력 없음), 자동 스크롤로 Radial 을 떠날 때 PC 메뉴
  닫기(SWIPE_V +1, 오버레이만 닫음).
- AgentHID 수신 버퍼 8 → 16 보고서 (내부 RAM 약 0.5KB 증가). LCD 그리기 버퍼는 그대로, 큰 버퍼(화면 사본 2장,
  각도/거리 표, 메뉴 세트)는 모두 PSRAM.
- HID 리포트 디스크립터·GATT 표는 바꾸지 않았다 → 다시 페어링할 필요 없음.
- 설정 보고서 byte 58/59 사용 (javara999 포크와 같은 자리): 58 = 0x41 애니메이션만 / 0x42 애니메이션 + 글로우 비트.
- 심볼 검사(code-map §7): 해당 심볼 없음.

---

## English

| Step | Feature |
|---|---|
| h1 | Browser auto Scroll on listed sites (Chromium browsers), back to the previous mode after. USB and BLE |
| h2 | Mode change animation (rotate, zoom); vertical swipes change mode outside Radial |
| h3 | The PC radial menu drawn on the knob screen; Radial swipe changes mode while the PC menu is closed |
| h4 | Rim glow: follows the turn, green / red run ring, glow while the menu is open |
| h5 | Glow effects on / off from the PC settings window |
| h6 | Breathing glow around the idle cat |
| h7 | Fix a glow colour seam at 3 o'clock |
| h8 | Vertical slide and 3D flip animations |
| h9 | Pinned scroll target (`Ctrl+Alt+S`): the knob scrolls a chosen window without moving the mouse. USB and BLE |
| h10 | 3D flip turns the other way |

Bluetooth works because only pieces and state go over the link: the menu set once per set change (about 36 reports
for 5 slots, icons as 32×32 2-bit alpha), then one 63-byte state report per turn; the knob draws the menu itself.
Animations and glow are computed on the knob, over a PSRAM copy of the screen, sending only the changed strips.

Deviations from the upstream rules are listed in the Korean section above (PC reports change screen and mode, two
non-hand `agent_send` calls that cause no PC input, AgentHID rx buffer 8 → 16, settings bytes 58/59). No HID descriptor
or GATT change, so no re-pairing.
