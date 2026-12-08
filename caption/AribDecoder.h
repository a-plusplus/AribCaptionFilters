#pragma once
// AribDecoder.h
// libaribcaption (DirectWrite バックエンド) のスレッド安全なラッパー。
// 受信した ARIB STD-B24 PES ペイロードをデコードして字幕タイムラインへ蓄積し、
// RequestFrame 時に該当時刻の Premultiplied BGRA ビットマップフレーム (CSubRenderFrame) を返す。

#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include "SubRenderFrame.h"

namespace aribcaption
{
    class Context;
    class Decoder;
    class Renderer;
}

class CAribDecoder
{
public:
    CAribDecoder();
    ~CAribDecoder();

    CAribDecoder(const CAribDecoder&) = delete;
    CAribDecoder& operator=(const CAribDecoder&) = delete;

    // profile: 0 = Profile A (地上波/BS), 1 = Profile C (ワンセグ)
    bool Initialize(DWORD profile = 0, bool combineBitmaps = true);
    void SetCombineBitmaps(bool combine);

    // 受信した PES ペイロード（data_identifier 0x80 始まり）をデコードし、
    // 字幕が得られたら Renderer のタイムラインへ追加する。
    // ptsMs は 1.0x メディア時間換算のミリ秒。
    void FeedPes(const BYTE* data, size_t length, int64_t ptsMs);

    // 指定時刻 ptsMs (1.0x メディア時間換算 ms) の字幕フレームを返す。
    // 字幕が無い場合は nullptr を返す。
    // 戻り値が非 nullptr の場合、呼び出し側が Release() する責任を持つ。
    CSubRenderFrame* RenderAt(int64_t ptsMs, const RECT& outputRect);

    // シーク・フラッシュ時にデコーダ状態・タイムライン・キャッシュをクリアする。
    void Flush();

private:
    void ClearCachedFrameLocked();

    std::mutex m_mutex;

    // 破棄順序に注意: Context は Decoder / Renderer より後に破棄される必要がある
    std::unique_ptr<aribcaption::Context> m_context;
    std::unique_ptr<aribcaption::Decoder> m_decoder;
    std::unique_ptr<aribcaption::Renderer> m_renderer;

    bool m_initialized = false;
    bool m_combineBitmaps = true;
    int m_frameWidth = 0;
    int m_frameHeight = 0;

    // 直近描画結果のキャッシュ（TryRender == kGotImageUnchanged 時に再利用）
    CSubRenderFrame* m_cachedFrame = nullptr;
    RECT m_cachedOutputRect = { 0, 0, 0, 0 };
    ULONGLONG m_nextBitmapId = 100;
    int64_t m_decodedCaptions = 0;
};
