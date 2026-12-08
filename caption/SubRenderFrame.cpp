// SubRenderFrame.cpp
#include "SubRenderFrame.h"
#include <algorithm>
#include <utility>

CSubRenderFrame::CSubRenderFrame(const RECT& outputRect, const RECT& clipRect,
                                 std::vector<SubBitmapRect>&& bitmaps)
    : m_outputRect(outputRect)
    , m_clipRect(clipRect)
    , m_bitmaps(std::move(bitmaps))
{
}

STDMETHODIMP CSubRenderFrame::QueryInterface(REFIID riid, void** ppv)
{
    if (ppv == nullptr)
    {
        return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == IID_ISubRenderFrame)
    {
        *ppv = static_cast<ISubRenderFrame*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) CSubRenderFrame::AddRef()
{
    return ++m_refCount;
}

STDMETHODIMP_(ULONG) CSubRenderFrame::Release()
{
    ULONG c = --m_refCount;
    if (c == 0)
    {
        delete this;
    }
    return c;
}

STDMETHODIMP CSubRenderFrame::GetOutputRect(RECT* outputRect)
{
    if (outputRect == nullptr)
    {
        return E_POINTER;
    }
    *outputRect = m_outputRect;
    return S_OK;
}

STDMETHODIMP CSubRenderFrame::GetClipRect(RECT* clipRect)
{
    if (clipRect == nullptr)
    {
        return E_POINTER;
    }
    *clipRect = m_clipRect;
    return S_OK;
}

STDMETHODIMP CSubRenderFrame::GetBitmapCount(int* count)
{
    if (count == nullptr)
    {
        return E_POINTER;
    }
    *count = static_cast<int>(m_bitmaps.size());
    return S_OK;
}

STDMETHODIMP CSubRenderFrame::GetBitmap(int index, ULONGLONG* id, POINT* position, SIZE* size,
                                        LPCVOID* pixels, int* pitch)
{
    if (index < 0 || static_cast<size_t>(index) >= m_bitmaps.size())
    {
        return E_INVALIDARG;
    }
    const SubBitmapRect& bmp = m_bitmaps[static_cast<size_t>(index)];
    if (id != nullptr) *id = bmp.id;
    if (position != nullptr) *position = bmp.position;
    if (size != nullptr) *size = bmp.size;
    if (pixels != nullptr) *pixels = bmp.pixels.data();
    if (pitch != nullptr) *pitch = bmp.pitch;
    return S_OK;
}

CSubRenderFrame* CSubRenderFrame::CreateTestBannerFrame(const RECT& outputRect, ULONGLONG id)
{
    const LONG outW = (std::max)(outputRect.right - outputRect.left, 320L);
    const LONG outH = (std::max)(outputRect.bottom - outputRect.top, 180L);

    const int bmpW = (std::max)(static_cast<int>(outW * 55 / 100), 160);
    const int bmpH = (std::max)(static_cast<int>(outH * 10 / 100), 48);
    const int posX = static_cast<int>(outputRect.left + (outW - bmpW) / 2);
    const int posY = static_cast<int>(outputRect.bottom - bmpH - (outH * 8 / 100));

    SubBitmapRect bmp;
    bmp.id = id;
    bmp.position = { posX, posY };
    bmp.size = { bmpW, bmpH };
    bmp.pitch = bmpW * 4;
    bmp.pixels.resize(static_cast<size_t>(bmp.pitch) * static_cast<size_t>(bmpH), 0);

    const int border = (std::max)(bmpH / 12, 3);
    for (int y = 0; y < bmpH; ++y)
    {
        uint8_t* row = bmp.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(bmp.pitch);
        const bool isBorderY = (y < border || y >= bmpH - border);
        for (int x = 0; x < bmpW; ++x)
        {
            const bool isBorderX = (x < border || x >= bmpW - border);
            uint8_t r = 0, g = 0, b = 0, a = 0;
            if (isBorderY || isBorderX)
            {
                // 不透明の白枠
                r = 255; g = 255; b = 255; a = 255;
            }
            else if (x < bmpW / 2)
            {
                // 左半分: 半透明の赤（Premultiplied BGRA 確認用）
                r = 220; g = 30; b = 30; a = 200;
            }
            else
            {
                // 右半分: 半透明の青
                r = 30; g = 80; b = 220; a = 200;
            }
            // Premultiplied BGRA (B, G, R, A)
            row[x * 4 + 0] = static_cast<uint8_t>((static_cast<int>(b) * a + 127) / 255);
            row[x * 4 + 1] = static_cast<uint8_t>((static_cast<int>(g) * a + 127) / 255);
            row[x * 4 + 2] = static_cast<uint8_t>((static_cast<int>(r) * a + 127) / 255);
            row[x * 4 + 3] = a;
        }
    }

    std::vector<SubBitmapRect> list;
    list.push_back(std::move(bmp));
    return new CSubRenderFrame(outputRect, outputRect, std::move(list));
}
