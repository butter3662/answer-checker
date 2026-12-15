# answer-checker — 답 확인 기기 (Waveshare ESP32-S3-CAM)

- `firmware/` : PlatformIO 프로젝트 (`pio run -e waveshare`으로 빌드)
- `docs/` : GitHub Pages — 브라우저 설치 페이지(`index.html`), 설치 이미지(`firmware/factory.bin`), 인터넷 업데이트(`ota/latest.json`, `ota/firmware-x.y.z.bin`)

## 현재 버전 0.2.0 (카메라 테스트, Waveshare 보드)
- Wi-Fi 최대 4개 저장, 실패 시 설정용 Wi-Fi `CHECKER-SETUP`(비밀번호 `checker1234`)
- `http://checker.local` : 사진 찍기(해상도 선택), 업데이트 확인·설치, Wi-Fi 초기화
- BOOT 버튼 3초: 인터넷 업데이트 / 8초: Wi-Fi 초기화

## 새 버전 배포 순서
1. `platformio.ini`의 `FW_VERSION` 올리기 → `pio run -e waveshare`
2. `firmware.bin` → `docs/ota/firmware-x.y.z.bin`, `docs/ota/latest.json` 버전·주소 수정
3. 설치 이미지(`docs/firmware/factory.bin`)와 `docs/manifest.json` 버전도 갱신

## 0.3.0 — 정답 모드
- 설정 페이지(`/settings`)에서 MAGI 계정으로 한 번 로그인 → 기기는 refresh 토큰만 저장 (비밀번호 저장 안 함)
- 버튼: BOOT 짧게 = 숫자 +1, PWR 짧게 = 다음 자리/풀기, PWR 1초 = 취소
- 사진(2048×1536)을 개인 서버(pi-gateway → FreeLLMAPI, 모델 auto:smart)로 보내 최종 답만 받아 OLED에 표시
- OLED(SSD1306 128×32, 0x3C)는 I2C(SDA 8, SCL 7)에 연결돼 있을 때만 사용
