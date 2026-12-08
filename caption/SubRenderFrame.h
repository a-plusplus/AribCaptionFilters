#pragma once
// SubRenderFrame.h
// ISubRenderFrame の実装。Premultiplied BGRA (32bpp) ビットマップ矩形群を保持し、
// ビデオレンダラ (ISubRenderConsumer) へ受け渡す。

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <vector>
#include "SubRenderIntf.h"

struct SubBitmapRect
{
    ULONGLONG id = 0;
    POINT position = { 0, 0 };
    SIZE size = { 0, 0 };
    int pitch = 0;
    std::vector<uint8_t> pixels; // Premultiplied BGRA (B, G, R, A)
};

class CSubRenderFrame final : public ISubRenderFrame
{
public:
    CSubRenderFrame(const RECT& outputRect, const RECT& clipRect, std::vector<SubBitmapRect>&& bitmaps);
    ~CSubRenderFrame() = default;

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // ISubRenderFrame
    STDMETHODIMP GetOutputRect(RECT* outputRect) override;
    STDMETHODIMP GetClipRect(RECT* clipRect) override;
    STDMETHODIMP GetBitmapCount(int* count) override;
    STDMETHODIMP GetBitmap(int index, ULONGLONG* id, POINT* position, SIZE* size,
                           LPCVOID* pixels, int* pitch) override;

    // M0 検証用: 左半分赤・右半分青・白枠のテスト矩形フレームを生成する。
    // 色チャンネルの向き (BGRA vs RGBA) と配置座標を 1 発で目視確認できる。
    static CSubRenderFrame* CreateTestBannerFrame(const RECT& outputRect, ULONGLONG id);

private:
    std::atomic<ULONG> m_refCount { 1 };
    RECT m_outputRect = { 0, 0, 0, 0 };
    RECT m_clipRect = { 0, 0, 0, 0 };
    std::vector<SubBitmapRect> m_bitmaps;
};
