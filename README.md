# DeskLink 0.1

회사 PC에서 클래식 Outlook과 VS Code의 기존 Copilot 세션을 연결하는 Windows x64 시험판입니다. 처음 사용한다면 [빠른 시작](시작하기.txt)을 먼저 읽어 보세요.

## 다운로드와 체험

- **Windows x64**용 실행 파일은 저장소의 Releases에서 `DeskLink_Windows.zip`을 받아 압축을 모두 풀어 사용합니다. GitHub의 Code 메뉴에서 받는 ZIP에는 소스와 테스트가 들어 있습니다.
- [오프라인 데모](DeskLink_demo.html)를 내려받아 브라우저에서 열면 휴대폰으로 요청 메일, 상태 조회, 답장 초안을 체험할 수 있습니다. 실제 메일은 전송하지 않습니다.
- [검증 내역](docs/verification.txt)에서 시험한 기능과 실제 환경에서 확인할 항목을 볼 수 있습니다.

## 기능

| 동작 | PC에서 시작하는 곳 | 자동으로 일어나는 일 |
|---|---|---|
| 오프라인 체험 | 실행 직후 또는 모의 체험 | 고정 예시만 표시 |
| 연결 진단 | 회사 PC 연결 확인 | 클래식 Outlook 기본 계정 및 로컬 VS Code 세션 목록 조회 |
| 일반 질문 | 요청 조회 → 메일 선택 → 대화 확인 → Copilot에 질문 | 확인한 본문을 선택한 기본 대화에 한 번 전달 |
| 일반 답장 | 답변 확인 → 내용 편집 → Outlook 초안 열기 | 본인에게 보내는 작성 창 표시. 사용자가 직접 전송 |
| 폰 상태 조회 1회 | PC에서 대상 확인 후 예약 | 30분 이내 전용 제목의 본인 메일을 확인하면 고정 상태 한 줄을 한 번 발송 |
| 상태 알림 1회 | 진행 중인 대화에서 예약 | 최대 2시간 동안 진행 상태를 벗어나면 고정 상태 한 줄을 한 번 발송 |

별도 서버, 앱 등록, Microsoft Graph, Power Automate, VS Code 확장 설치, 키보드·마우스 조작은 사용하지 않습니다. 휴대폰에서 실사용하려면 **같은 회사 사서함에서 본인에게 새 메일을 쓸 수 있어야 합니다**. Teams만 허용된 휴대폰에서는 메일 기능을 사용할 수 없습니다.

## 회사 PC에서 확인할 내용

| 화면 결과나 증상 | 의미와 다음 단계 |
|---|---|
| Outlook 계정이 표시됨 | 주소가 본인 기본 회사 주소인지 확인합니다. 메일 조회와 발송 권한은 아직 별도입니다. |
| 클래식 Outlook을 열라는 안내 | 같은 Windows 로그인으로 받은 편지함을 열고 다시 확인합니다. 새 Outlook은 이 프로그램에서 사용하는 Outlook Object Model을 지원하지 않습니다. |
| Outlook 확인 창 또는 접근 거절 | 앱이나 회사 정책이 접근을 제한할 수 있습니다. 보안 설정을 변경하지 않습니다. 발송이 불확실하면 보낸 편지함을 확인합니다. |
| 확인된 VS Code 호스트 없음 | Microsoft 서명 정식 Code.exe, 기본 사용자 데이터 위치, 같은 Windows 계정 및 로그인 세션, 지원되는 로컬 AHP 게시가 필요합니다. 일반 채팅창의 존재만으로 확인되지 않습니다. |
| AHP 연결됨, 세션 없음 | 보관되지 않은 Copilot 세션이 이 호스트에 공개돼 있는지 확인합니다. 다른 창에서 연 대화라면 해당 세션을 열고 다시 조회합니다. |
| 대화가 바뀌었다는 안내 | 같은 제목이라도 다른 대화일 수 있습니다. 선택한 세션과 기본 대화를 다시 확인합니다. |
| 질문 버튼 비활성 | 질문 본문, 세션 선택, 대화 확인, 처리 중인 요청, 초안, 승인 대기, 예약, 실행 중 중복 여부를 확인합니다. 새 요청에는 ‘새 질문’을 사용합니다. |
| 요청 메일이 없음 | 본인의 기본 주소 한 명에게 새 메일을 작성하고 제목 표기와 동기화를 확인합니다. 회신, 전달, 별칭, 첨부와 인라인 서명 이미지를 제외하세요. |
| 답변이 비어 있음 | ‘답변 확인’은 해당 요청 ID와 일치하는 완료 응답에서 Markdown 본문만 가져옵니다. 도구 결과, 취소된 응답, 오래된 기록 등은 VS Code에서 확인합니다. |
| 상태 회신이 없음 | PC 절전, 앱 종료, 다른 사서함, 유효시간, 새 메일의 제목, 메일 동기화와 Outlook 확인 창을 점검합니다. 자동 재전송은 하지 않습니다. |

## 권한과 데이터

- 사용자가 직접 연결을 시작합니다. 로컬 프로그램은 상주 서비스, 자동 실행 항목, 외부 수신 포트를 만들지 않습니다. 프로그램 자체에 계정 암호를 입력하지 않습니다.
- 기본 Inbox 최신 60개와 Sent 최신 120개 범위에서 발신자, 유일한 수신자, 동일한 제목과 인터넷 Message-ID를 대조합니다. ID만으로 발신자를 인증하지 않습니다. 일반 질문은 보낸 편지함 사본의 본문을 사용합니다. 자동 상태 조회는 메일 본문을 가져오지 않습니다.
- 기본 SMTP 주소가 단순 ASCII 형식이고 Exchange 주소 정보가 조회되어야 합니다. 메일 크기 2 MiB, 제목 255자, 본문 16,384 UTF-16 코드 단위까지 처리합니다. 제목은 정확히 `[DeskLink]` 또는 그 뒤에 공백과 제목이 오는 형태입니다.
- 두 상태 기능은 매번 PC에서 별도 선택해야 합니다. 상태 출력에는 프로젝트명, 대화 본문, 파일, 승인 링크가 없습니다. 발송 전 계정과 수신자를 확인합니다. 자동 상태 회신은 회사 메일 서비스의 서명이나 보존 정책을 따릅니다.
- 기존 세션의 도구 권한을 변경하거나 승인을 대신하지 않습니다. 일반 문장도 실제 수정 작업을 유발할 수 있으므로 대상과 권한을 검토합니다. 편집된 질문이 ! 또는 / 로 시작하면 전송을 막습니다.
- 앱은 요청 ID, 중복 방지 기록과 예약을 메모리에만 유지합니다. 종료하거나 새 인스턴스를 열면 이전 시도 기록을 공유하지 않습니다. 응답이 끊기면 다시 보내기 전에 VS Code에서 확인합니다. ‘새 질문’은 로컬 추적을 끝내며 진행 중인 Copilot 작업은 계속될 수 있습니다.
- 회사의 Outlook·Copilot 사용 정책은 그대로 적용됩니다. 클립보드 복사, 메일 초안 동기화, 이미 보낸 메일, 서비스 사용 내역과 VS Code 자체 로그는 각 제품의 설정을 따릅니다. 실제 업무 자료 대신 예시 문장으로 먼저 검증하세요.

## 구현 범위

- `src/local.cpp`에서 기본 로컬 프로필의 스키마 2 편집기 항목을 검사합니다. 동일 사용자·로그인 세션, Microsoft 서명과 제품명, 파이프 서버 PID를 확인합니다. 이름 있는 파이프의 WebSocket을 사용합니다. 원격 TCP, Insiders, 별도 데이터 경로, 리디렉션과 독립 CLI 호스트는 대상에서 제외했습니다.
- `src/ahp.cpp`에서 AHP 1.1.0 및 1.0.0 협상을 시도합니다. 최대 8개 호스트에서 각 3페이지, 최대 150개 세션을 확인합니다. 여러 대화가 있는 세션에서는 기본 대화를 사용합니다. 기본 대화가 바뀌면 전달을 중단합니다.
- 상태 확인에는 최근 완료 대화 1건, 요청 추적에는 최대 16건을 요청합니다. 호스트가 이 요청보다 많거나 적은 기록을 반환할 수 있습니다. 개별 JSON 응답은 16 MiB, 표시할 답변은 UTF-8 128 KiB로 제한합니다. 대화가 매우 길거나 나중에 다른 작업을 많이 했다면 실제 VS Code에서 확인하세요.
- `src/outlook.cpp`는 실행 중인 클래식 Outlook을 Windows COM으로 사용합니다. `src/mail_policy.hpp`와 `src/ticket.hpp`에서 일반 메일과 1회용 조회를 구분합니다.
- `DeskLink_demo.html`은 예시 데이터로만 작동합니다. 실제 알림과 메일을 전송하지 않습니다.

## 직접 빌드하기

Visual Studio 2022 C++ 데스크톱 개발 도구, Windows SDK와 CMake 3.20 이상을 사용할 수 있는 환경에서 압축을 푼 폴더의 터미널로 실행합니다. CMake는 설치된 nlohmann/json 3.12.0을 먼저 찾고, 없으면 첫 빌드 구성 시 [공식 배포 파일](https://github.com/nlohmann/json/releases/tag/v3.12.0)을 받아 SHA-256을 검증합니다. 오프라인 빌드 시에는 nlohmann/json 3.12.0의 include/nlohmann 폴더 전체를 vendor/nlohmann에 놓아도 됩니다. 실행 파일은 이 다운로드가 필요 없습니다.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

결과물은 build/Release/DeskLink.exe입니다. Linux에서는 같은 CMake 프로젝트의 휴대 가능한 테스트만 빌드합니다. 배포한 실행 파일은 Zig 0.14.1의 C++17 Windows x64 타깃으로 교차 빌드했습니다. Visual Studio 재빌드, 실제 Windows UI와 회사 Outlook 및 VS Code 접속은 검증하지 않았습니다.

## 검증 자료와 공식 문서

- tests/protocol.cpp는 모의 호스트로 다른 세션·예약 메시지·승인 대기·읽기 전용 상태, 수신 확인 손실, 다른 질문 또는 도구 기록의 혼입을 점검합니다.
- tests/ticket.cpp는 일회용 제목 일치, 만료, 재사용 거부 및 중지를 점검합니다.
- tests/mail.cpp는 주소, 제목, 문자, 메시지 ID 및 계정별 중복 차단을 점검합니다.
- [VS Code 로컬 Agent Host 연결](https://github.com/microsoft/vscode/blob/main/src/vs/platform/agentHost/LOCAL_ENDPOINT.md)
- [Agent Host Protocol](https://microsoft.github.io/agent-host-protocol/)
- [Microsoft의 Outlook 버전별 지원 기능](https://support.microsoft.com/en-us/outlook/getstarted/feature-comparison-between-new-outlook-and-classic-outlook)
- [Outlook 프로그램 접근 경고](https://learn.microsoft.com/en-us/office/vba/outlook/how-to/security/outlook-object-model-security-warnings)
