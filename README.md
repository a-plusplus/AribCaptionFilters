# AribCaptionFilters

MPC-BE（x64）向けの **ARIB 字幕対応 MPEG-2 TS スプリッタ + 非破壊オーバーレイ字幕レンダラ** DirectShow フィルタ群です。

- **`AribTsSplitter.ax`** (`Arib TS Splitter`): 日本の地上波・BS デジタル放送 TS（188B / 192B TTS、MPEG-2 / `tsreplace` H.265 (HEVC) 映像）向けのソース＆スプリッタ。放送波特有の PTS 不連続・PES 非整列 ADTS 音声・極端な VBR 向け PTS 二分探索シーク・キーフレーム頭出し＆履歴同期・倍速再生（0.5x〜2.0x）に対応。
- **`AribCaptionRenderer.ax`** (`Arib Caption Renderer`): `libaribcaption`（DirectWrite バックエンド）と `SubRenderIntf`（`ISubRenderProvider` / `ISubRenderConsumer2`、XySubFilter 互換）による非破壊オーバーレイ字幕レンダラ。映像パス（DXVA2 / D3D11 / Bluesky Frame Rate Converter）に一切割り込まず、高精細な ARIB 字幕（DRCS 外字・縦書き・ルビ・縁取り・透過）を描画します。

> **外部 DLL・VC++ 再頒布可能パッケージ不要**: 両 `.ax` とも CRT・`libaribcaption` を静的リンク（`/MT`）し、Windows 標準の DirectWrite / Direct2D のみで動作します。

---

## 動作環境

- **OS**: Windows 10 / 11 (64bit / x64)
- **対象ストリーム**: スクランブル解除済みの MPEG-2 TS（188B / 192B TTS）。映像は MPEG-2 / H.265 (HEVC) に対応（H.264 は未対応）
- **プレイヤー**: MPC-BE x64（検証済み: v1.9.3）
- **対応ビデオレンダラ**: `ISubRenderConsumer` / `ISubRenderConsumer2` 対応レンダラ
  - Enhanced Video Renderer (custom presenter) ※Bluesky Frame Rate Converter 共存確認済み
  - MPC Video Renderer / madVR 等

---

## 導入・セットアップ手順（ローカル運用）

普段使いには、`C:\Tools\AribCaptionFilters\` のような **固定フォルダへ配布パッケージを展開** して運用することをおすすめします（`.ts` 等のファイル拡張子関連付けは変更しません）。

> [!NOTE]
> 配布バイナリ（`.ax`）およびバッチファイルはコード署名されていないため、GitHub Releases からダウンロードした直後の実行時に Windows SmartScreen の警告が表示される場合があります。気になる場合は下部の手順でソースからビルドしてご利用ください。

### 方法 A: `install.bat` でフィルタ登録（推奨）

1. 配布フォルダ（`AribCaptionFilters-x64`）を任意の固定パス（例: `C:\Tools\AribCaptionFilters\`）へ配置します。
2. **`install.bat` を右クリック →「管理者として実行」**（`AribTsSplitter.ax` と `AribCaptionRenderer.ax` を `regsvr32` 登録）。
3. MPC-BE を起動し、**表示 → オプション → 外部フィルター** を開きます。
4. 「フィルターの追加...」から以下 2 つを追加し、どちらも **「優先する」** に設定して OK を押します：
   - **`Arib TS Splitter`**
   - **`Arib Caption Renderer`**
5. 録画 TS ファイルを再生すると、映像・音声と同期して ARIB 字幕がオーバーレイ表示されます。

### 方法 B: レジストリ登録なし（MPC-BE 直接参照・管理者権限不要）

1. 任意のフォルダへ `AribTsSplitter.ax` と `AribCaptionRenderer.ax` を配置します。
2. MPC-BE の **外部フィルター → フィルターの追加... → 「参照...」** から上記 2 ファイルを直接選択し、どちらも **「優先する」** に設定します。
   - ※この方法ではレジストリを一切触らずに利用できます（GraphStudioNext 等からは自動検出されません）。

### アンインストール

1. MPC-BE の外部フィルターから `Arib TS Splitter` と `Arib Caption Renderer` を削除します。
2. 方法 A で登録した場合は、**`uninstall.bat` を右クリック →「管理者として実行」**（または管理者コマンドプロンプトで `regsvr32 /u`）して登録解除し、フォルダを削除してください。

---

## 字幕の表示 ON/OFF 切替

両フィルタは DirectShow 標準の **`IAMStreamSelect`** を実装しています。再生中に字幕を一時的に消したい場合は、以下のいずれかから切り替えてください：

- **右クリック → フィルター → `Arib Caption Renderer`** → `Japanese (ARIB Caption)` / `No subtitles`（推奨：ON に戻した瞬間に現在の字幕が即座に復帰します）
- **右クリック → フィルター → `Arib TS Splitter`** → `Japanese (ARIB Caption)` / `No subtitles`

> [!NOTE]
> MPC-BE トップメニューの「字幕トラック → 表示する」は MPC-BE 内部字幕レンダラ用のスイッチであり、OFF にすると EVR-CP 側の外部字幕描画が止まり再生中に復帰しなくなる場合があります。字幕の ON/OFF には上記のフィルターメニューをご利用ください。

---

## トラブルシューティング（デバッグログ）

通常時はパフォーマンス保護のため **ログ出力は既定 OFF** です。不具合調査時は以下のいずれかで有効化できます：

- **方法 1（簡単）**: `.ax` と同じフォルダに空ファイル **`AribCaption.log.enable`** を作成して MPC-BE を起動する。
- **方法 2**: 環境変数 **`ARIB_CAPTION_LOG=1`** を設定して起動する。

有効化すると、`.ax` と同じフォルダ（書き込み不可時は `%TEMP%`）に `AribTsSplitter.log` と `AribCaptionRenderer.log` が出力されます。

---

## ビルド・自動テスト手順（開発者向け）

### 必要環境
- Visual Studio 2022 または Build Tools for Visual Studio 2022（「C++ によるデスクトップ開発」ワークロード + CMake）
- Git for Windows（依存ライブラリ自動取得用）

### ワンクリックビルド（依存取得含む）
```bat
build_release.bat
```
初回実行時に `..\third_party\` へ `Windows-classic-samples`（DirectShow BaseClasses）と `libaribcaption` を自動取得・ビルドし、`x64\Release\AribTsSplitter.ax` と `x64\Release\AribCaptionRenderer.ax` を生成します。

### テストハーネス含む一括ビルド & 自動回帰テスト
```bat
tools\build_all.bat
```
```powershell
# スプリッタ回帰テスト (Load / Seek / SetRate 0.5x-2.0x: 7/7 PASS)
.\x64\Release\DsTestHarness.exe <sample.ts> --mode sink --rates 0.5,1.0,1.5,2.0

# スプリッタ + 字幕レンダラ結合テスト (ISubRenderConsumer2 / DirectWrite / Seek / 1.5x: 4/4 PASS)
.\x64\Release\DsTestHarness.exe <sample.ts> --mode caption
```

### 配布パッケージ（フォルダ + ZIP）生成
```bat
tools\pack_release.bat
```
`dist\AribCaptionFilters-x64\` と `dist\AribCaptionFilters-x64.zip` を生成します。

### 技術ドキュメント
- アーキテクチャ・放送波 TS / DirectShow / `SubRenderIntf` 実装知見: [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)

---

## 採番 GUID 一覧

| 対象 | GUID |
| :--- | :--- |
| `CLSID_AribTsSource` (`Arib TS Splitter`) | `{56FE7E8C-090D-433B-BA71-79A0EFA22D6A}` |
| `CLSID_AribCaptionRenderer` (`Arib Caption Renderer`) | `{8C6A2E41-9F3B-4D72-B815-3E4C9A17D502}` |
| `MEDIASUBTYPE_ARIB_CAPTION_PES` | `{56081E96-AC75-48B7-9D92-0FBDB5E8A921}` |

---

## ライセンス・サードパーティ謝辞

本プロジェクトは **MIT License** のもとで公開されています（詳細は [`LICENSE`](LICENSE) を参照してください）。

また、以下のオープンソースライブラリ・公開仕様を利用しています。詳細は [`THIRD_PARTY_LICENSES.txt`](THIRD_PARTY_LICENSES.txt) を参照してください。

- **libaribcaption** (MIT License) — ARIB STD-B24 字幕デコード＆DirectWrite 描画
- **SubRenderIntf** — ビデオレンダラとの非破壊字幕オーバーレイ COM インターフェース仕様
- **Microsoft Windows-classic-samples (DirectShow BaseClasses)**
