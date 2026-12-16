# R Weather

[English](README.md) | [한국어](README.ko.md) | [日本語](README.ja.md)

Haiku OS 用の Deskbar トレイ天気アイテムです。時計の隣に現在の天気と気温を表示し、
クリックすると詳しい天気と短い予報が出ます。

- **オフライン:** 最後の予報を `~/config/settings/RWeather_cache` に保存します。
  アイテムの起動時にはそれをすぐに表示し、ネットワークにつながらないときは、
  どれだけ前の情報かを示したまま表示し続けます ("Updated 3 h ago, offline")。
- **バッテリー駆動時:** 15 分ごとではなく 1 時間ごとに更新し、AC 電源に戻ると
  15 分ごとに戻ります (バッテリーがなければ AC とみなします)。

![Deskbar トレイの R Weather](docs/deskbar-tray.png)

## pkgman でインストール

| Haiku | リポジトリの追加 |
| --- | --- |
| 32 ビット x86 (x86_gcc2) | `pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2` |
| x86_64 | `pkgman add-repo https://pkgman.rainygirl.com/x86_64` |
| arm64 | `pkgman add-repo http://pkgman.rainygirl.com/arm64` |

```sh
pkgman install rweather
rweather            # トレイに追加します。再起動後も表示されます
```

トレイから外すには `rweather --remove` を実行します。

`pkgman add-repo` が `Operation not supported` で失敗する場合、そのイメージの
ネットワークキットに TLS がありません。アドレスの `https://` を `http://` に変えてください。

または 1 行のコマンドでも入れられます。アーキテクチャに合うリポジトリを自動で選びます ([説明](https://github.com/rainygirl/renkuos-rappmarket/blob/main/README.ja.md)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rweather
```

## ソースからインストール

Haiku のマシンで:

```sh
make deploy         # ビルドして ~/config/non-packaged/bin にコピーし、トレイに追加します
```

地域はアイテムのメニューの **Location...** で変更します。天気データ:
[Open-Meteo.com](https://open-meteo.com) (CC BY 4.0)。

## AI の利用について

R Weather の一部は AI コーディングツール (Anthropic の Claude) の支援を受けて開発しました。
すべてのコードは作者がレビューし、テストしています。

## ライセンス

MIT。
