# R Weather

[English](README.md) | [한국어](README.ko.md) | [日本語](README.ja.md)

Haiku OS용 Deskbar 트레이 날씨 항목입니다. 시계 옆에 현재 날씨와 기온을 보여주고,
누르면 자세한 날씨와 짧은 예보가 나옵니다.

- **오프라인:** 마지막 예보를 `~/config/settings/RWeather_cache`에 저장합니다.
  항목이 시작되면 그것을 바로 보여주고, 네트워크에 연결할 수 없을 때는 얼마나 지난
  정보인지 표시하여 계속 보여줍니다("Updated 3 h ago, offline").
- **배터리 사용 중:** 15분 대신 1시간마다 새로 고치고, AC 전원으로 돌아오면 다시
  15분마다 새로 고칩니다(배터리가 없으면 AC로 봅니다).
- **앞으로 24시간:** 메뉴에 시간별 기온(선)과 강수 확률(막대)을 그린 작은 그래프가
  있습니다.
- **기상특보(대한민국):** 그 지역의 시·도에 발효 중인 기상청 특보(호우, 폭염, 태풍 등)가
  있으면 트레이 아이콘에 빨간 표시가 붙고, 메뉴에 목록이 나오며, 특보마다 한 번씩
  알림을 보냅니다. 전국 목록을 받아 시·도를 직접 고르므로 요청에 위치가 담기지
  않습니다. 다른 지역에는 키 없이 쓸 수 있는 출처가 없어서, 메뉴에 특보를 볼 수 없는
  지역이라고 표시합니다.

![Deskbar 트레이의 R Weather](docs/deskbar-tray.png)

## pkgman으로 설치

| Haiku | 저장소 추가 |
| --- | --- |
| 32비트 x86 (x86_gcc2) | `pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2` |
| x86_64 | `pkgman add-repo https://pkgman.rainygirl.com/x86_64` |
| arm64 | `pkgman add-repo http://pkgman.rainygirl.com/arm64` |

```sh
pkgman install rweather
rweather            # 트레이에 추가합니다. 재부팅해도 다시 나타납니다
```

트레이에서 빼려면 `rweather --remove`를 실행하십시오.

`pkgman add-repo`가 `Operation not supported`로 실패하면 그 이미지의 네트워크 킷에
TLS가 없는 것입니다. 주소의 `https://`를 `http://`로 바꿔 쓰십시오.

또는 명령 한 줄로 설치할 수도 있습니다. 아키텍처에 맞는 저장소를 알아서 고릅니다([설명](https://github.com/rainygirl/renkuos-rappmarket/blob/main/README.ko.md)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rweather
```

## 소스에서 설치

Haiku 기기에서:

```sh
make deploy         # 빌드하고 ~/config/non-packaged/bin에 복사한 뒤 트레이에 추가합니다
```

지역은 항목 메뉴의 **Location...** 에서 바꿉니다. 날씨 데이터:
[Open-Meteo.com](https://open-meteo.com) (CC BY 4.0). 기상특보: 기상청([날씨누리](https://www.weather.go.kr)).

## AI 사용 고지

R Weather의 일부는 AI 코딩 도구(Anthropic Claude)의 도움을 받아 개발했습니다.
모든 코드는 작성자가 검토하고 테스트했습니다.

## 라이선스

MIT.
