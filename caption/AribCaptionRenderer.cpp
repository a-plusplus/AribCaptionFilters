// AribCaptionRenderer.cpp
#include "AribCaptionRenderer.h"
#include "SubRenderFrame.h"
#include "CaptionLog.h"
#include <d3d9.h>
#include <evr.h>
#include <evr9.h>
#include <mfidl.h>
#include <cstring>
#include <string>

namespace
{
    std::string WideToUtf8(const wchar_t* ws)
    {
        if (ws == nullptr || ws[0] == L'\0')
        {
            return {};
        }
        int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
        if (len <= 1)
        {
            return {};
        }
        std::string out(static_cast<size_t>(len - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, ws, -1, &out[0], len, nullptr, nullptr);
        return out;
    }

    HRESULT AllocLocalWideString(const wchar_t* src, LPWSTR* value, int* chars)
    {
        if (value == nullptr)
        {
            return E_POINTER;
        }
        const size_t len = wcslen(src);
        LPWSTR buf = static_cast<LPWSTR>(LocalAlloc(LPTR, (len + 1) * sizeof(wchar_t)));
        if (buf == nullptr)
        {
            return E_OUTOFMEMORY;
        }
        memcpy(buf, src, (len + 1) * sizeof(wchar_t));
        *value = buf;
        if (chars != nullptr)
        {
            *chars = static_cast<int>(len);
        }
        return S_OK;
    }
}

CUnknown* WINAPI CAribCaptionRenderer::CreateInstance(LPUNKNOWN pUnk, HRESULT* phr)
{
    CAribCaptionRenderer* pObj = new CAribCaptionRenderer(pUnk, phr);
    if (pObj == nullptr && phr != nullptr)
    {
        *phr = E_OUTOFMEMORY;
    }
    return pObj;
}

CAribCaptionRenderer::CAribCaptionRenderer(LPUNKNOWN pUnk, HRESULT* phr)
    : CBaseFilter(NAME("AribCaptionRenderer"), pUnk, &m_Lock, CLSID_AribCaptionRenderer)
{
    ZeroMemory(&m_format, sizeof(m_format));
    HRESULT hr = S_OK;
    m_inputPin = new CCaptionInputPin(this, &m_Lock, &hr);
    if (m_inputPin == nullptr)
    {
        hr = E_OUTOFMEMORY;
    }
    if (phr != nullptr)
    {
        *phr = hr;
    }
    m_decoder.Initialize(0, m_combineBitmaps);
    CaptionLog("=== AribCaptionRenderer created (M1/M2 libaribcaption DirectWrite build) ===");
}

CAribCaptionRenderer::~CAribCaptionRenderer()
{
    DisconnectConsumer(true);
    delete m_inputPin;
    m_inputPin = nullptr;
    CaptionLog("=== AribCaptionRenderer destroyed ===");
}

STDMETHODIMP CAribCaptionRenderer::NonDelegatingQueryInterface(REFIID riid, void** ppv)
{
    CheckPointer(ppv, E_POINTER);
    if (riid == IID_ISubRenderProvider)
    {
        return GetInterface(static_cast<ISubRenderProvider*>(this), ppv);
    }
    if (riid == IID_ISubRenderOptions)
    {
        return GetInterface(static_cast<ISubRenderOptions*>(this), ppv);
    }
    if (riid == IID_IAMStreamSelect)
    {
        return GetInterface(static_cast<IAMStreamSelect*>(this), ppv);
    }
    return CBaseFilter::NonDelegatingQueryInterface(riid, ppv);
}

int CAribCaptionRenderer::GetPinCount()
{
    return (m_inputPin != nullptr) ? 1 : 0;
}

CBasePin* CAribCaptionRenderer::GetPin(int n)
{
    return (n == 0) ? m_inputPin : nullptr;
}

STDMETHODIMP CAribCaptionRenderer::JoinFilterGraph(IFilterGraph* pGraph, LPCWSTR pName)
{
    if (pGraph == nullptr)
    {
        CaptionLog("JoinFilterGraph(nullptr): disconnecting consumer");
        DisconnectConsumer(true);
    }
    else
    {
        CaptionLog("JoinFilterGraph(graph=%p, name=%s)",
                   static_cast<void*>(pGraph), WideToUtf8(pName).c_str());
    }
    return CBaseFilter::JoinFilterGraph(pGraph, pName);
}

STDMETHODIMP CAribCaptionRenderer::Stop()
{
    CaptionLog("Stop()");
    HRESULT hr = CBaseFilter::Stop();
    DisconnectConsumer(true);
    return hr;
}

STDMETHODIMP CAribCaptionRenderer::Pause()
{
    CaptionLog("Pause()");
    DiscoverAndConnectConsumer();
    return CBaseFilter::Pause();
}

STDMETHODIMP CAribCaptionRenderer::Run(REFERENCE_TIME tStart)
{
    CaptionLog("Run(tStart=%lld ms)", static_cast<long long>(tStart / 10000));
    DiscoverAndConnectConsumer();
    return CBaseFilter::Run(tStart);
}

// ---------------------------------------------------------------------------
// ISubRenderConsumer 探索 & 接続
// ---------------------------------------------------------------------------

void CAribCaptionRenderer::DiscoverAndConnectConsumer()
{
    {
        std::lock_guard<std::mutex> lock(m_consumerMutex);
        if (m_consumer != nullptr)
        {
            return; // すでに接続済み
        }
    }

    if (m_pGraph == nullptr)
    {
        CaptionLog("DiscoverConsumer: m_pGraph is null");
        return;
    }

    IEnumFilters* pEnum = nullptr;
    HRESULT hr = m_pGraph->EnumFilters(&pEnum);
    if (FAILED(hr) || pEnum == nullptr)
    {
        CaptionLog("DiscoverConsumer: EnumFilters failed (hr=0x%08lX)", hr);
        return;
    }

    ISubRenderConsumer* bestConsumer = nullptr;
    ISubRenderConsumer2* bestConsumer2 = nullptr;
    ULONG bestMerit = 0;
    std::string bestName;

    CaptionLog("DiscoverConsumer: scanning filter graph...");
    IBaseFilter* pFilter = nullptr;
    ULONG fetched = 0;
    int filterIndex = 0;
    while (pEnum->Next(1, &pFilter, &fetched) == S_OK && fetched == 1)
    {
        ++filterIndex;
        if (pFilter == static_cast<IBaseFilter*>(this))
        {
            pFilter->Release();
            continue;
        }

        FILTER_INFO fi = {};
        std::string filterName = "(unknown)";
        if (SUCCEEDED(pFilter->QueryFilterInfo(&fi)))
        {
            filterName = WideToUtf8(fi.achName);
            if (fi.pGraph != nullptr)
            {
                fi.pGraph->Release();
            }
        }

        ISubRenderConsumer* cand = nullptr;
        ISubRenderConsumer2* cand2 = nullptr;
        const char* via = nullptr;

        // 経路 1: フィルタ直接 QI (madVR / MPC Video Renderer 等)
        if (SUCCEEDED(pFilter->QueryInterface(IID_ISubRenderConsumer2, reinterpret_cast<void**>(&cand2))) &&
            cand2 != nullptr)
        {
            cand = cand2;
            cand->AddRef();
            via = "Filter::QI(ISubRenderConsumer2)";
        }
        else if (SUCCEEDED(pFilter->QueryInterface(IID_ISubRenderConsumer, reinterpret_cast<void**>(&cand))) &&
                 cand != nullptr)
        {
            via = "Filter::QI(ISubRenderConsumer)";
        }

        // 経路 2: IMFGetService::GetService(MR_VIDEO_RENDER_SERVICE, ...) (EVR Custom Presenter 等)
        bool hasEvrMixerBitmap = false;
        IMFGetService* pGetSvc = nullptr;
        if (SUCCEEDED(pFilter->QueryInterface(IID_IMFGetService, reinterpret_cast<void**>(&pGetSvc))) &&
            pGetSvc != nullptr)
        {
            if (cand == nullptr)
            {
                if (SUCCEEDED(pGetSvc->GetService(MR_VIDEO_RENDER_SERVICE, IID_ISubRenderConsumer2,
                                                  reinterpret_cast<void**>(&cand2))) &&
                    cand2 != nullptr)
                {
                    cand = cand2;
                    cand->AddRef();
                    via = "IMFGetService(MR_VIDEO_RENDER_SERVICE, ISubRenderConsumer2)";
                }
                else if (SUCCEEDED(pGetSvc->GetService(MR_VIDEO_RENDER_SERVICE, IID_ISubRenderConsumer,
                                                       reinterpret_cast<void**>(&cand))) &&
                         cand != nullptr)
                {
                    via = "IMFGetService(MR_VIDEO_RENDER_SERVICE, ISubRenderConsumer)";
                }
            }

            // 診断用: EVR の IMFVideoMixerBitmap が取れるかも併せて記録
            IMFVideoMixerBitmap* pMixerBmp = nullptr;
            if (SUCCEEDED(pGetSvc->GetService(MR_VIDEO_MIXER_SERVICE, IID_IMFVideoMixerBitmap,
                                              reinterpret_cast<void**>(&pMixerBmp))) &&
                pMixerBmp != nullptr)
            {
                hasEvrMixerBitmap = true;
                pMixerBmp->Release();
            }
            pGetSvc->Release();
        }

        if (cand != nullptr)
        {
            ULONG merit = 0;
            HRESULT hrMerit = cand->GetMerit(&merit);
            CaptionLog("  [%d] '%s': FOUND consumer via %s (merit=0x%08lX, hr=0x%08lX, mixerBmp=%d)",
                       filterIndex, filterName.c_str(), via, merit, hrMerit, hasEvrMixerBitmap ? 1 : 0);

            if (bestConsumer == nullptr || merit > bestMerit)
            {
                if (bestConsumer2 != nullptr) bestConsumer2->Release();
                if (bestConsumer != nullptr) bestConsumer->Release();
                bestConsumer = cand;
                bestConsumer2 = cand2;
                bestMerit = merit;
                bestName = filterName;
                cand = nullptr;
                cand2 = nullptr;
            }
            else
            {
                if (cand2 != nullptr) cand2->Release();
                cand->Release();
            }
        }
        else
        {
            CaptionLog("  [%d] '%s': no ISubRenderConsumer (mixerBmp=%d)",
                       filterIndex, filterName.c_str(), hasEvrMixerBitmap ? 1 : 0);
        }

        pFilter->Release();
    }
    pEnum->Release();

    if (bestConsumer == nullptr)
    {
        CaptionLog("DiscoverConsumer: NO ISubRenderConsumer found in graph!");
        return;
    }

    // 循環参照を安全に管理するため、先にメンバーへセットしてから Connect() する
    {
        std::lock_guard<std::mutex> lock(m_consumerMutex);
        if (m_consumer != nullptr)
        {
            if (bestConsumer2 != nullptr) bestConsumer2->Release();
            bestConsumer->Release();
            return;
        }
        m_consumer = bestConsumer;
        m_consumer2 = bestConsumer2;
    }

    LogConsumerOptions(bestConsumer);

    HRESULT hrConn = bestConsumer->Connect(static_cast<ISubRenderProvider*>(this));
    CaptionLog("DiscoverConsumer: Connect('%s', merit=0x%08lX) -> hr=0x%08lX",
               bestName.c_str(), bestMerit, hrConn);
    if (FAILED(hrConn))
    {
        DisconnectConsumer(false);
        return;
    }
}

void CAribCaptionRenderer::LogConsumerOptions(ISubRenderConsumer* consumer)
{
    if (consumer == nullptr)
    {
        return;
    }
    LPWSTR str = nullptr;
    int chars = 0;
    if (SUCCEEDED(consumer->GetString("name", &str, &chars)) && str != nullptr)
    {
        CaptionLog("  Consumer option name='%s'", WideToUtf8(str).c_str());
        LocalFree(str);
    }
    str = nullptr;
    chars = 0;
    if (SUCCEEDED(consumer->GetString("version", &str, &chars)) && str != nullptr)
    {
        CaptionLog("  Consumer option version='%s'", WideToUtf8(str).c_str());
        LocalFree(str);
    }
    SIZE origSize = {};
    if (SUCCEEDED(consumer->GetSize("originalVideoSize", &origSize)))
    {
        CaptionLog("  Consumer option originalVideoSize=%ldx%ld", origSize.cx, origSize.cy);
    }
    RECT outRect = {};
    if (SUCCEEDED(consumer->GetRect("videoOutputRect", &outRect)))
    {
        CaptionLog("  Consumer option videoOutputRect=(%ld,%ld)-(%ld,%ld)",
                   outRect.left, outRect.top, outRect.right, outRect.bottom);
    }
}

void CAribCaptionRenderer::DisconnectConsumer(bool notifyConsumer)
{
    ISubRenderConsumer* consumer = nullptr;
    ISubRenderConsumer2* consumer2 = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_consumerMutex);
        consumer = m_consumer;
        consumer2 = m_consumer2;
        m_consumer = nullptr;
        m_consumer2 = nullptr;
    }

    if (consumer != nullptr)
    {
        if (notifyConsumer)
        {
            HRESULT hr = consumer->Disconnect();
            CaptionLog("DisconnectConsumer: consumer->Disconnect() -> hr=0x%08lX", hr);
        }
        if (consumer2 != nullptr)
        {
            consumer2->Release();
        }
        consumer->Release();
    }
}

// ---------------------------------------------------------------------------
// ISubRenderOptions
// ---------------------------------------------------------------------------

STDMETHODIMP CAribCaptionRenderer::GetBool(LPCSTR field, bool* value)
{
    if (field == nullptr || value == nullptr) return E_POINTER;
    CaptionLog("Provider::GetBool('%s')", field);
    if (_stricmp(field, "combineBitmaps") == 0)
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        *value = m_combineBitmaps;
        return S_OK;
    }
    return E_FAIL;
}

STDMETHODIMP CAribCaptionRenderer::GetInt(LPCSTR field, int* value)
{
    if (field == nullptr || value == nullptr) return E_POINTER;
    CaptionLog("Provider::GetInt('%s')", field);
    return E_FAIL;
}

STDMETHODIMP CAribCaptionRenderer::GetSize(LPCSTR field, SIZE* value)
{
    if (field == nullptr || value == nullptr) return E_POINTER;
    CaptionLog("Provider::GetSize('%s')", field);
    return E_FAIL;
}

STDMETHODIMP CAribCaptionRenderer::GetRect(LPCSTR field, RECT* value)
{
    if (field == nullptr || value == nullptr) return E_POINTER;
    CaptionLog("Provider::GetRect('%s')", field);
    return E_FAIL;
}

STDMETHODIMP CAribCaptionRenderer::GetUlonglong(LPCSTR field, ULONGLONG* value)
{
    if (field == nullptr || value == nullptr) return E_POINTER;
    CaptionLog("Provider::GetUlonglong('%s')", field);
    return E_FAIL;
}

STDMETHODIMP CAribCaptionRenderer::GetDouble(LPCSTR field, double* value)
{
    if (field == nullptr || value == nullptr) return E_POINTER;
    CaptionLog("Provider::GetDouble('%s')", field);
    return E_FAIL;
}

STDMETHODIMP CAribCaptionRenderer::GetString(LPCSTR field, LPWSTR* value, int* chars)
{
    if (field == nullptr || value == nullptr) return E_POINTER;
    CaptionLog("Provider::GetString('%s')", field);
    if (_stricmp(field, "name") == 0)
    {
        return AllocLocalWideString(L"AribCaptionRenderer", value, chars);
    }
    if (_stricmp(field, "version") == 0)
    {
        return AllocLocalWideString(L"0.2.0-m2", value, chars);
    }
    if (_stricmp(field, "yuvMatrix") == 0)
    {
        return AllocLocalWideString(L"None", value, chars);
    }
    return E_FAIL;
}

STDMETHODIMP CAribCaptionRenderer::GetBin(LPCSTR field, LPVOID* value, int* size)
{
    if (field == nullptr || value == nullptr || size == nullptr) return E_POINTER;
    CaptionLog("Provider::GetBin('%s')", field);
    return E_FAIL;
}

STDMETHODIMP CAribCaptionRenderer::SetBool(LPCSTR field, bool value)
{
    CaptionLog("Provider::SetBool('%s', %d)", field ? field : "(null)", value ? 1 : 0);
    if (field != nullptr && _stricmp(field, "combineBitmaps") == 0)
    {
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            m_combineBitmaps = value;
        }
        m_decoder.SetCombineBitmaps(value);
    }
    return S_OK;
}
STDMETHODIMP CAribCaptionRenderer::SetInt(LPCSTR field, int value)
{
    CaptionLog("Provider::SetInt('%s', %d)", field ? field : "(null)", value);
    return S_OK;
}
STDMETHODIMP CAribCaptionRenderer::SetSize(LPCSTR field, SIZE value)
{
    CaptionLog("Provider::SetSize('%s', %ldx%ld)", field ? field : "(null)", value.cx, value.cy);
    return S_OK;
}
STDMETHODIMP CAribCaptionRenderer::SetRect(LPCSTR field, RECT value)
{
    CaptionLog("Provider::SetRect('%s', (%ld,%ld)-(%ld,%ld))", field ? field : "(null)",
               value.left, value.top, value.right, value.bottom);
    return S_OK;
}
STDMETHODIMP CAribCaptionRenderer::SetUlonglong(LPCSTR field, ULONGLONG value)
{
    CaptionLog("Provider::SetUlonglong('%s', %llu)", field ? field : "(null)",
               static_cast<unsigned long long>(value));
    return S_OK;
}
STDMETHODIMP CAribCaptionRenderer::SetDouble(LPCSTR field, double value)
{
    CaptionLog("Provider::SetDouble('%s', %.6f)", field ? field : "(null)", value);
    return S_OK;
}
STDMETHODIMP CAribCaptionRenderer::SetString(LPCSTR field, LPWSTR value, int chars)
{
    CaptionLog("Provider::SetString('%s', '%s', chars=%d)",
               field ? field : "(null)", WideToUtf8(value).c_str(), chars);
    return S_OK;
}
STDMETHODIMP CAribCaptionRenderer::SetBin(LPCSTR field, LPVOID, int size)
{
    CaptionLog("Provider::SetBin('%s', size=%d)", field ? field : "(null)", size);
    return S_OK;
}

// ---------------------------------------------------------------------------
// ISubRenderProvider
// ---------------------------------------------------------------------------

STDMETHODIMP CAribCaptionRenderer::RequestFrame(REFERENCE_TIME start, REFERENCE_TIME stop, LPVOID context)
{
    ISubRenderConsumer* consumer = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_consumerMutex);
        consumer = m_consumer;
        if (consumer != nullptr)
        {
            consumer->AddRef();
        }
    }
    if (consumer == nullptr)
    {
        return E_UNEXPECTED;
    }

    RECT outRect = { 0, 0, 1920, 1080 };
    if (FAILED(consumer->GetRect("videoOutputRect", &outRect)) ||
        outRect.right <= outRect.left || outRect.bottom <= outRect.top)
    {
        SIZE origSize = {};
        if (SUCCEEDED(consumer->GetSize("originalVideoSize", &origSize)) &&
            origSize.cx > 0 && origSize.cy > 0)
        {
            outRect = { 0, 0, origSize.cx, origSize.cy };
        }
        else
        {
            outRect = { 0, 0, 1920, 1080 };
        }
    }

    REFERENCE_TIME segStart = 0;
    double rate = 1.0;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        segStart = m_segStart;
        rate = (m_rate > 0.0) ? m_rate : 1.0;
    }
    // EVR-CP の RequestFrame(start) は segStart + (1/rate スケーリング済み相対時刻) で渡されるため、
    // segStart を引いてから rate を掛けて 1.0x メディア相対時間 (ms) へ揃える。
    const REFERENCE_TIME streamRel = (start > segStart) ? (start - segStart) : 0;
    const int64_t mediaPtsMs = static_cast<int64_t>((static_cast<double>(streamRel) / 10000.0) * rate);

    CSubRenderFrame* pFrame = m_renderEnabled.load()
                                  ? m_decoder.RenderAt(mediaPtsMs, outRect)
                                  : nullptr;

    const int64_t reqIdx = ++m_requestCount;
    if (reqIdx <= 10 || (reqIdx % 120) == 0)
    {
        int64_t rxCount = 0;
        REFERENCE_TIME lastSample = -1;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            rxCount = m_receivedSamples;
            lastSample = m_lastSampleStart;
        }
        CaptionLog("RequestFrame #%lld: start=%lld ms (rel=%lld ms, media=%lld ms), outRect=(%ld,%ld)-(%ld,%ld), "
                   "segStart=%lld ms, rate=%.3f, rxSamples=%lld, lastSample=%lld ms, hasFrame=%d",
                   static_cast<long long>(reqIdx),
                   static_cast<long long>(start / 10000),
                   static_cast<long long>(streamRel / 10000),
                   static_cast<long long>(mediaPtsMs),
                   outRect.left, outRect.top, outRect.right, outRect.bottom,
                   static_cast<long long>(segStart / 10000),
                   rate,
                   static_cast<long long>(rxCount),
                   static_cast<long long>(lastSample >= 0 ? lastSample / 10000 : -1),
                   pFrame != nullptr ? 1 : 0);
    }

    HRESULT hr = consumer->DeliverFrame(start, stop, context, pFrame);
    if (pFrame != nullptr)
    {
        pFrame->Release();
    }
    consumer->Release();

    if (reqIdx <= 5 || FAILED(hr))
    {
        CaptionLog("  DeliverFrame #%lld (hasFrame=%d) -> hr=0x%08lX",
                   static_cast<long long>(reqIdx), pFrame != nullptr ? 1 : 0, hr);
    }
    return hr;
}

STDMETHODIMP CAribCaptionRenderer::Disconnect()
{
    CaptionLog("ISubRenderProvider::Disconnect() called by consumer");
    DisconnectConsumer(false);
    return S_OK;
}

// ---------------------------------------------------------------------------
// IAMStreamSelect（標準 DirectShow 字幕表示 ON/OFF 切替）
// ---------------------------------------------------------------------------

STDMETHODIMP CAribCaptionRenderer::Count(DWORD* pcStreams)
{
    CheckPointer(pcStreams, E_POINTER);
    *pcStreams = 2; // 0: Japanese (ARIB Caption), 1: No subtitles
    return S_OK;
}

STDMETHODIMP CAribCaptionRenderer::Info(long lIndex, AM_MEDIA_TYPE** ppmt, DWORD* pdwFlags,
                                        LCID* plcid, DWORD* pdwGroup, LPWSTR* ppszName,
                                        IUnknown** ppObject, IUnknown** ppUnk)
{
    if (lIndex < 0 || lIndex > 1)
    {
        return S_FALSE;
    }

    const bool enabled = m_renderEnabled.load();
    const bool isCaption = (lIndex == 0);

    if (ppmt != nullptr)
    {
        *ppmt = nullptr;
    }
    if (pdwFlags != nullptr)
    {
        *pdwFlags = (isCaption ? enabled : !enabled) ? AMSTREAMSELECTINFO_ENABLED : 0;
    }
    if (plcid != nullptr)
    {
        *plcid = isCaption ? 0x0411 : 0;
    }
    if (pdwGroup != nullptr)
    {
        *pdwGroup = 2; // DirectShow 標準の字幕グループ
    }
    if (ppszName != nullptr)
    {
        const wchar_t* label = isCaption ? L"Japanese (ARIB Caption)" : L"No subtitles";
        const size_t count = wcslen(label) + 1;
        LPWSTR dst = static_cast<LPWSTR>(CoTaskMemAlloc(count * sizeof(WCHAR)));
        if (dst == nullptr)
        {
            return E_OUTOFMEMORY;
        }
        wcscpy_s(dst, count, label);
        *ppszName = dst;
    }
    if (ppObject != nullptr)
    {
        *ppObject = nullptr;
    }
    if (ppUnk != nullptr)
    {
        *ppUnk = nullptr;
    }
    return S_OK;
}

STDMETHODIMP CAribCaptionRenderer::Enable(long lIndex, DWORD dwFlags)
{
    if (lIndex < 0 || lIndex > 1)
    {
        return E_INVALIDARG;
    }

    const bool newEnabled = (lIndex == 0)
                                ? ((dwFlags & AMSTREAMSELECTENABLE_ENABLE) != 0)
                                : ((dwFlags & AMSTREAMSELECTENABLE_ENABLE) == 0);
    const bool oldEnabled = m_renderEnabled.exchange(newEnabled);
    CaptionLog("IAMStreamSelect::Enable(index=%ld, flags=0x%lX): render %d -> %d",
               lIndex, dwFlags, oldEnabled ? 1 : 0, newEnabled ? 1 : 0);

    if (oldEnabled != newEnabled)
    {
        ISubRenderConsumer2* consumer2 = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_consumerMutex);
            consumer2 = m_consumer2;
            if (consumer2 != nullptr)
            {
                consumer2->AddRef();
            }
        }
        if (consumer2 != nullptr)
        {
            consumer2->Clear(0);
            consumer2->Release();
        }
    }
    return S_OK;
}

// ---------------------------------------------------------------------------
// CCaptionInputPin からのコールバック
// ---------------------------------------------------------------------------

void CAribCaptionRenderer::OnFormatChanged(const ARIB_CAPTION_FORMAT& fmt, bool hasFormat)
{
    bool combine = true;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_format = fmt;
        m_hasFormat = hasFormat;
        combine = m_combineBitmaps;
    }
    m_decoder.Initialize(hasFormat ? fmt.dwProfile : 0, combine);
}

void CAribCaptionRenderer::OnPinConnected()
{
    DiscoverAndConnectConsumer();
}

void CAribCaptionRenderer::OnCaptionSample(const BYTE* data, size_t length,
                                           REFERENCE_TIME rtStart, REFERENCE_TIME rtStop, bool hasTime)
{
    int64_t count = 0;
    double rate = 1.0;
    REFERENCE_TIME effectiveStart = 0;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        ++m_receivedSamples;
        count = m_receivedSamples;
        rate = (m_rate > 0.0) ? m_rate : 1.0;
        if (hasTime)
        {
            m_lastSampleStart = rtStart;
            effectiveStart = rtStart;
        }
        else if (m_lastSampleStart >= 0)
        {
            effectiveStart = m_lastSampleStart;
        }
    }

    const int64_t mediaPtsMs = static_cast<int64_t>((static_cast<double>(effectiveStart) / 10000.0) * rate);
    m_decoder.FeedPes(data, length, mediaPtsMs);

    if (count <= 10 || (count % 50) == 0)
    {
        CaptionLog("OnCaptionSample #%lld: len=%u, hasTime=%d, start=%lld ms (media=%lld ms), stop=%lld ms, "
                   "head=%02X %02X %02X %02X %02X %02X %02X %02X",
                   static_cast<long long>(count),
                   static_cast<unsigned int>(length),
                   hasTime ? 1 : 0,
                   static_cast<long long>(hasTime ? rtStart / 10000 : -1),
                   static_cast<long long>(mediaPtsMs),
                   static_cast<long long>(hasTime ? rtStop / 10000 : -1),
                   length > 0 ? data[0] : 0, length > 1 ? data[1] : 0,
                   length > 2 ? data[2] : 0, length > 3 ? data[3] : 0,
                   length > 4 ? data[4] : 0, length > 5 ? data[5] : 0,
                   length > 6 ? data[6] : 0, length > 7 ? data[7] : 0);
    }
}

void CAribCaptionRenderer::OnNewSegment(REFERENCE_TIME tStart, REFERENCE_TIME tStop, double dRate)
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    m_segStart = tStart;
    m_segStop = tStop;
    m_rate = dRate;
}

void CAribCaptionRenderer::OnBeginFlush()
{
    m_decoder.Flush();
    ISubRenderConsumer2* consumer2 = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_consumerMutex);
        consumer2 = m_consumer2;
        if (consumer2 != nullptr)
        {
            consumer2->AddRef();
        }
    }
    if (consumer2 != nullptr)
    {
        HRESULT hr = consumer2->Clear(0);
        CaptionLog("OnBeginFlush: ISubRenderConsumer2::Clear(0) -> hr=0x%08lX", hr);
        consumer2->Release();
    }
}

void CAribCaptionRenderer::OnEndFlush()
{
    // M1 以降でデコーダリセット・再同期処理を追加する
}
