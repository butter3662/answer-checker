# answer-checker — XIAO ESP32S3 Sense 답 확인 기기

- `firmware/` : PlatformIO 프로젝트 (`pio run`으로 빌드)
- `docs/` : GitHub Pages — 브라우저 설치 페이지(`index.html`), 설치 이미지(`firmware/factory.bin`), 인터넷 업데이트(`ota/latest.json`, `ota/firmware-x.y.z.bin`)

## 현재 버전 0.1.0 (카메라 테스트)
- Wi-Fi 최대 4개 저장, 실패 시 설정용 Wi-Fi `XIAO-SETUP`(비밀번호 `xiao1234`)
- `http://xiao.local` : 사진 찍기(해상도 선택), 업데이트 확인·설치, Wi-Fi 초기화
- BOOT 버튼 3초: 인터넷 업데이트 / 8초: Wi-Fi 초기화

## 새 버전 배포 순서
1. `platformio.ini`의 `FW_VERSION` 올리기 → `pio run`
2. `firmware.bin` → `docs/ota/firmware-x.y.z.bin`, `docs/ota/latest.json` 버전·주소 수정
3. 설치 이미지(`docs/firmware/factory.bin`)와 `docs/manifest.json` 버전도 갱신
