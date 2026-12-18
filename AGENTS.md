\# AGENTS.md — mediatap-live-suite (OBS 33 Native Plugin)



\## 1. Project Overview

\- \*\*Project Name:\*\* `mediatap-live-suite`

\- \*\*Goal:\*\* 라이브 커머스(네이버 쇼핑라이브 등) 차별화 연출을 위한 모듈형 \*\*단일 `.dll` OBS 33 네이티브 플러그인\*\*

\- \*\*Key Features (Roadmap):\*\*

&#x20; 1. \*\*Base Skeleton:\*\* Qt6 커스텀 독(Dock) UI + `data/presets.json` 설정 로드/저장

&#x20; 2. \*\*AI Clip Seamless Cue:\*\* AI 9:16 클립 재생 시 BGM 오디오 덕킹, `media\_ended` 콜백 감지 후 실사 씬 자동 복귀

&#x20; 3. \*\*Smart Loupe / Split:\*\* ME1·ME2 연동 원형/라운드 크롭 및 스케일 보간 애니메이션

&#x20; 4. \*\*Live Pulse HUD \& Mood Shift:\*\* 셰이더 기반 테두리 글로우 및 코너별 색보정(LUT)·비네팅 전환



\## 2. Tech Stack \& Environment

\- \*\*OS:\*\* Windows 11 (x64)

\- \*\*IDE / Build:\*\* Visual Studio 2022 + CMake (`>= 3.24`), `RelWithDebInfo`

\- \*\*Target Host:\*\* OBS Studio 33 (`libobs`, `obs-frontend-api`)

\- \*\*UI Framework:\*\* Qt6 (`Core`, `Widgets`, `CMAKE\_AUTOMOC ON`, `AUTOUIC ON`, `AUTORCC ON`)

\- \*\*Language:\*\* C++17, UTF-8 (`/utf-8`)



\## 3. Repository Structure

```text

mediatap-live-suite/

├── AGENTS.md

├── CMakeLists.txt

├── CMakePresets.json

├── data/

│   ├── locale/ko-KR.ini

│   └── presets.json              # 브랜드/스튜디오별 좌표·볼륨·씬 이름 통합 관리

└── src/

&#x20;   ├── plugin-main.cpp           # OBS 모듈 진입점 (obs\_module\_load / unload)

&#x20;   ├── plugin-support.hpp/.cpp   # 로그 매크로(blog), 경로 헬퍼, 버전 상수

&#x20;   ├── dock-widget.hpp/.cpp      # Qt6 커스텀 독(Dock) UI

&#x20;   └── modules/                  # 기능별 독립 모듈 (ai-clip-mixer, smart-loupe 등)

