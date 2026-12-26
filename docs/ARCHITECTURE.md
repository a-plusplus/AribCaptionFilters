# AribCaptionFilters アーキテクチャ & 技術仕様

本ドキュメントは、DirectShow ベースの ARIB 字幕対応スプリッタ **`AribTsSplitter`** と非破壊オーバーレイ字幕レンダラ **`AribCaptionRenderer`** の設計・実装上の技術知見をまとめたものです。同様の DirectShow フィルタや放送波 TS 処理を開発する際の参考資料として整理しています。

---

## 1. 全体アーキテクチャ（非破壊オーバーレイ構成）

```mermaid
flowchart LR
    File[TS / TTS File] --> Split[AribTsSplitter.ax]
    Split -->|Video: MPEG-2 / HEVC| DecV[Video Decoder]
    DecV --> PostV["Frame Rate Converter (Optional)"]
    PostV --> EVR["Video Renderer\n(ISubRenderConsumer2)"]
    Split -->|Audio: AAC ADTS| DecA[Audio Decoder]
    DecA --> AudRend[Audio Renderer]
    Split -->|Caption: ARIB B24 PES| CapRend[AribCaptionRenderer.ax]
    CapRend -.->|"SubRenderIntf\n(ISubRenderProvider <-> ISubRenderConsumer2)"| EVR
```

### 映像パス分離（Decoupled Subtitle Rendering）を採用した理由
映像ストリームの途中にインライン合成フィルタを挿入する方式では、DXVA2 / D3D11 ハードウェアデコードやフレーム補間フィルタ（Bluesky Frame Rate Converter 等）のパイプラインを阻害しやすく、また映像の元解像度（1440×1080 等）に引きずられて字幕が滲みます。

本プロジェクトでは、madVR / XySubFilter / MPC-BE EVR-CP / MPC Video Renderer 間で広く使われている **`SubRenderIntf`**（`ISubRenderProvider` / `ISubRenderConsumer` / `ISubRenderConsumer2`）を採用し、映像パスに一切割り込まずにビデオレンダラ側へ表示解像度の Premultiplied BGRA ビットマップを直接渡す構成としています。

---

## 2. 日本の放送波 TS（ARIB / MPEG-2 TS）の実装上の注意点

日本の地上波（ISDB-T）・衛星（ISDB-S）録画 TS は、一般的な MP4 / MKV とは異なる以下の特性を持つため、スプリッタ側で明示的な対処が必要です。

1. **188 バイト TS / 192 バイト TTS の自動判定**
   - レコーダ録画等のタイムスタンプ付き TS（192B）は先頭 4 バイトにタイムスタンプが付加され、同期バイト `0x47` がオフセット 4 に現れます。先頭スキャンでパケット長とスキップオフセットを自動検出します。
2. **スクランブルパケット検知**
   - `transport_scrambling_control != 0` の暗号化パケットはデコード不能なためスキップします。
3. **PTS 33-bit 空間と番組・CM 境界での不連続（Discontinuity）**
   - 放送波の PTS は 90kHz 基準の 33-bit カウンタ（約 26.5 時間で折り返し）で任意値から開始し、番組／CM 境界でリセット・ジャンプが発生します。
   - **総尺推定（`EstimateDuration`）**: 20GB 未満のファイルで `lastPts < firstPts` の場合は 33-bit 折り返しではなく PTS リセットと判定します。また、ファイルサイズから物理的に妥当なビットレート範囲（`0.4 Mbps 〜 50 Mbps`、高圧縮 HEVC 対応）を外れた場合はファイルサイズベースのフォールバック推定値へ切り替えます。
   - **再生中リベース**: 累積時間ではなく **直前映像 PTS とのステップ差分**（`-5s` 未満または `+10s` 超）で不連続を検知し、ストリーム基準時刻を滑らかにリベースします。
4. **PES 非整列・またぎ ADTS 音声の再構築**
   - 一部の放送波では音声 PES の先頭に ADTS 同期ワードが無く、さらに 1 ADTS フレームが複数 PES をまたいで分断されます。
   - `ProbeFile` 時に複数 PES をまたいで **2 連続の ADTS 同期ワード（`0xFF 0xFx` + `layer == 00` + フレーム長整合）** を探索してフォーマットを確定し、再生時は `CAdtsFramer` により 1 サンプル = 1 ADTS フレーム（1024 サンプル = 21.33ms）へ整列して送出します。
5. **MPEG-2 (`0x02`) および `tsreplace` H.265 / HEVC (`0x24`) 対応**
   - PMT で `stream_type == 0x02` と `0x24` の双方を受理します。
   - HEVC では Annex-B から VPS(32) / SPS(33) / PPS(34) を抽出し、SPS RBSP（Exp-Golomb + conformance window cropping）を解析して解像度・アスペクト比を構築し、`MEDIASUBTYPE_HEVC` + `FORMAT_VideoInfo2`（第 1 候補）で接続します。
   - シーク時の頭出し（キーフレーム判定）は、MPEG-2 では Sequence Header (`00 00 01 B3`) / I ピクチャ、HEVC では IRAP (NAL `16..21`) / VPS / SPS を検出します。
6. **極端な VBR へのシーク精度＆倍速切替時の巻き戻り防止**
   - `tsreplace` 変換済みの H.265 TS 等では、前半 7 Mbps・後半 1.5 Mbps のような極端な VBR になり、単純なファイルサイズ比例シークでは数分単位のズレが発生します。
   - **`PTS 二分探索シーク`**: `m_ptsDurationValid` が有効なファイルでは、履歴外のシーク時に最大 12 回の二分探索で目標 PTS 直前のバイト位置をピンポイントに特定します（PTS 不連続ファイルは従来の比例換算へ自動フォールバック）。
   - **キーフレーム履歴＆実 PTS 統一**: 再生中に通過したキーフレームの `(mediaPos, fileOffset)` をリングバッファ（最大 1024 件）に記録し、速度変更や近傍シーク時は最寄りキーフレームへ直接着地します。さらに `NewSegment` の開始位置を要求値ではなく「実際のキーフレーム PTS − 先頭 PTS」へ統一することで、連続速度変更時のズレ蓄積を防ぎます。
7. **録画マージン・CM 区間に字幕 ES が無い TS への中盤 PMT 追加スキャン**
   - 録画開始直後（前番組・CM 等）の PMT には文字スーパー（`componentTag 0x38`）しか含まれず、本編開始後に通常字幕（`componentTag 0x30`〜`0x37`）が追加される TS があります。
   - `ProbeFile` で先頭 PMT に通常字幕が見つからなかった場合のみ、ファイル中盤（`15% / 40% / 70%`）の PMT を追加スキャンして本編の字幕 PID を特定し、`Load` 時点で `Caption` ピンを確実に有効化します（先頭から字幕がある TS では追加スキャンは走らずオーバーヘッドゼロ）。

---

## 3. DirectShow マルチピンスプリッタの実装規約

1. **`IMediaSeeking` は出力ピンからのみ公開（主ピン制御）**
   - フィルタ本体と出力ピンの両方で `IID_IMediaSeeking` を公開すると、Filter Graph Manager から 1 回のシークで複数回 `SetPositions` が呼ばれます。
   - マルチピンスプリッタの標準規約に従い、出力ピン（`CSourceOutPin`）のみから `IMediaSeeking` を公開し、書き込み系（`SetPositions` / `SetRate`）は主ピン（Video 優先、未接続時は Audio）のみ実行、副ピンは `S_OK` を返します。
2. **シーク直列化と `NewSegment` 送出順序**
   - 再生・一時停止中のシークは `SendBeginFlush` → `StopDemuxThread`（完全 `join`）→ `FlushQueue` → `SendEndFlush` の順で直列化します。
   - `NewSegment` は各ピンの配信スレッド（`DeliveryThreadProc`）のキュー経由でサンプルと同一スレッド・厳密順序（`DeliverNewSegment` → `Deliver(Discontinuity=TRUE)`）で送出します。
   - `Stopped → Paused` 遷移時にも全ピンへ `BeginFlush` / `EndFlush` を送り、さらに初期映像・音声サンプルの投入完了まで最大 500ms Preroll 待機することで、速度変更直後の競合を防ぎます。
3. **サンプル時刻の 0 始まり規約と `1/rate` スケーリング**
   - DirectShow 規約に従い、`NewSegment(segStart, duration, rate)` 後のサンプルタイムスタンプは **セグメント先頭 = `0 ms` 始まり** の相対時刻とし、倍速再生時（`rate != 1.0`）は下流へ渡すサンプル時刻のみ `1/rate` にスケーリングします。
   - 映像キーフレーム（`masterPtsBase`）より過去の先行音声や Open GOP 先頭 B フレームは `0 ms` へクランプせず破棄し、同一タイムスタンプ連打によるレンダラ異常を防ぎます。
4. **`IAMStreamSelect` による汎用的な字幕 ON/OFF**
   - 特定プレイヤーに依存しない DirectShow 標準インターフェース `IAMStreamSelect` をスプリッタ・字幕レンダラ双方に実装し、Group 2（字幕）として `Japanese (ARIB Caption)` と `No subtitles` を公開しています。

---

## 4. `SubRenderIntf` × `libaribcaption`（DirectWrite）連携

1. **Consumer 検出と Handshake**
   - `AribCaptionRenderer` はグラフ内フィルタを走査し、直接 `QueryInterface(IID_ISubRenderConsumer2 / IID_ISubRenderConsumer)` および `IMFGetService::GetService(MR_VIDEO_RENDER_SERVICE, ...)` の 2 経路で最高 Merit のビデオレンダラを自動検出して接続します。
   - ビデオレンダラ（例: MPC-BE EVR-CP）は `Connect()` 内部で `ISubRenderOptions::SetBool("combineBitmaps", true)` を呼び出すため、`E_NOTIMPL` ではなく `S_OK` を返して `libaribcaption::Renderer::SetMergeRegionImages` へ連動させる必要があります。
2. **ピクセルフォーマット変換**
   - `libaribcaption`（DirectWrite バックエンド）は **Straight RGBA8888** を出力しますが、`SubRenderIntf` のビデオレンダラは **Premultiplied BGRA（32bpp）** を要求するため、変換して `ISubRenderFrame` へ渡します。
3. **シーク・倍速時のタイムスタンプ同期**
   - `OnCaptionSample` で受け取るサンプル時刻はセグメント先頭 `0 ms` 基準の `1/rate` スケーリング済み時刻であるため、`rate` を掛けて 1.0x メディア相対ミリ秒へ変換して `libaribcaption` へ投入します。
   - 一方、EVR-CP が `RequestFrame(start, stop, context)` へ渡す `start` は `segStart + (1/rate スケーリング済み相対時刻)` であるため、`streamRel = (start > segStart) ? (start - segStart) : 0` を算出してから `rate` を掛けることで、シーク後・倍速再生時ともに完全同期します。
   - シーク時（`OnBeginFlush`）および字幕 OFF 切替時は `ISubRenderConsumer2::Clear(0)` を呼び出して残留字幕を即座に消去します。

---

## 5. ビルド環境・依存ライブラリ上の注意点

- **DirectShow BaseClasses（`StrmBase.vcxproj`）**:
  - Microsoft `Windows-classic-samples` の古い DirectShow BaseClasses を VS 2022（MSVC）でビルドするため、`StrmBase.vcxproj` および各フィルタ `.vcxproj` では **適合モード（`/permissive-`）を OFF（`<ConformanceMode>false</ConformanceMode>`）** にし、**`NOMINMAX` を定義しない** 設定を維持する必要があります。
- **外部ランタイム不要の静的リンク（`/MT`）**:
  - `libaribcaption` は `-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DARIBCC_USE_DIRECTWRITE=ON -DARIBCC_SHARED_LIBRARY=OFF` で静的ライブラリビルドし、両 `.ax` とも CRT を含め `/MT` で静的リンクしています。配布時は `AribTsSplitter.ax` と `AribCaptionRenderer.ax` のみで動作します。
