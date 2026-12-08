// SourceOutPin.cpp
#include "SourceOutPin.h"
#include "AribTsSource.h"
#include "Log.h"
#include <algorithm>
#include <cstring>

CSourceOutPin::CSourceOutPin(CAribTsSource* pFilter, HRESULT* phr, PinKind kind, LPCWSTR pName)
    : CBaseOutputPin(TEXT("AribTsSource output pin"), pFilter, pFilter->GetLock(), phr, pName),
      m_pSource(pFilter),
      m_kind(kind)
{
    switch (kind)
    {
    case PinKind::Video:
        m_bufferSize = 1024 * 1024; // 映像 PES は大きいので 1MB 確保する
        m_bufferCount = 8;
        m_maxQueueItems = 150; // 約5秒分（2.0x で約2.5秒）。浅いと倍速・BFR時に音声が飢餓する
        break;
    case PinKind::Audio:
        m_bufferSize = 256000; // LAV の lSampleSize 採取値に合わせる
        m_bufferCount = 16;
        m_maxQueueItems = 300; // 約6.4秒分（2.0x で約3.2秒）
        break;
    case PinKind::Caption:
        m_bufferSize = 64 * 1024;
        m_bufferCount = 16;
        m_maxQueueItems = 150;
        break;
    }
}

CSourceOutPin::~CSourceOutPin()
{
    // 通常は Inactive() で停止済み。念のための後始末。
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_accepting = false;
        m_threadStop = true;
    }
    m_queueCv.notify_all();
    if (m_thread.joinable())
    {
        m_thread.join();
    }
}

STDMETHODIMP CSourceOutPin::NonDelegatingQueryInterface(REFIID riid, void** ppv)
{
    if (riid == IID_IMediaSeeking)
    {
        return GetInterface(static_cast<IMediaSeeking*>(this), ppv);
    }
    return CBaseOutputPin::NonDelegatingQueryInterface(riid, ppv);
}

// ---------------------------------------------------------------------------
// IMediaSeeking（主ピンのみ SetPositions / SetRate を実行、副ピンは S_OK）
// ---------------------------------------------------------------------------

STDMETHODIMP CSourceOutPin::GetCapabilities(DWORD* pCapabilities) { return m_pSource->GetCapabilities(pCapabilities); }
STDMETHODIMP CSourceOutPin::CheckCapabilities(DWORD* pCapabilities) { return m_pSource->CheckCapabilities(pCapabilities); }
STDMETHODIMP CSourceOutPin::IsFormatSupported(const GUID* pFormat) { return m_pSource->IsFormatSupported(pFormat); }
STDMETHODIMP CSourceOutPin::QueryPreferredFormat(GUID* pFormat) { return m_pSource->QueryPreferredFormat(pFormat); }
STDMETHODIMP CSourceOutPin::GetTimeFormat(GUID* pFormat) { return m_pSource->GetTimeFormat(pFormat); }
STDMETHODIMP CSourceOutPin::IsUsingTimeFormat(const GUID* pFormat) { return m_pSource->IsUsingTimeFormat(pFormat); }
STDMETHODIMP CSourceOutPin::SetTimeFormat(const GUID* pFormat) { return m_pSource->SetTimeFormat(pFormat); }
STDMETHODIMP CSourceOutPin::GetDuration(LONGLONG* pDuration) { return m_pSource->GetDuration(pDuration); }
STDMETHODIMP CSourceOutPin::GetStopPosition(LONGLONG* pStop) { return m_pSource->GetStopPosition(pStop); }
STDMETHODIMP CSourceOutPin::GetCurrentPosition(LONGLONG* pCurrent) { return m_pSource->GetCurrentPosition(pCurrent); }
STDMETHODIMP CSourceOutPin::ConvertTimeFormat(LONGLONG* pTarget, const GUID* pTargetFormat,
                                              LONGLONG source, const GUID* pSourceFormat)
{
    return m_pSource->ConvertTimeFormat(pTarget, pTargetFormat, source, pSourceFormat);
}
STDMETHODIMP CSourceOutPin::SetPositions(LONGLONG* pCurrent, DWORD dwCurrentFlags,
                                         LONGLONG* pStop, DWORD dwStopFlags)
{
    if (m_pSource->IsPrimarySeekPin(m_kind))
    {
        return m_pSource->SetPositions(pCurrent, dwCurrentFlags, pStop, dwStopFlags);
    }
    return S_OK;
}
STDMETHODIMP CSourceOutPin::GetPositions(LONGLONG* pCurrent, LONGLONG* pStop) { return m_pSource->GetPositions(pCurrent, pStop); }
STDMETHODIMP CSourceOutPin::GetAvailable(LONGLONG* pEarliest, LONGLONG* pLatest) { return m_pSource->GetAvailable(pEarliest, pLatest); }
STDMETHODIMP CSourceOutPin::SetRate(double dRate)
{
    if (!(dRate >= 0.125 && dRate <= 8.0))
    {
        return E_INVALIDARG;
    }
    AribLog("Pin(kind=%d): SetRate(%.3f)", static_cast<int>(m_kind), dRate);
    // CAribTsSource::SetRate は同一レートの重複呼び出しを弾くため、
    // Audio ピン側が Video ピンより先に呼ばれても即座に m_rate を反映させる。
    return m_pSource->SetRate(dRate);
}
STDMETHODIMP CSourceOutPin::GetRate(double* pdRate) { return m_pSource->GetRate(pdRate); }
STDMETHODIMP CSourceOutPin::GetPreroll(LONGLONG* pllPreroll) { return m_pSource->GetPreroll(pllPreroll); }

HRESULT CSourceOutPin::GetMediaType(int iPosition, CMediaType* pMediaType)
{
    return m_pSource->GetPinMediaType(m_kind, iPosition, pMediaType);
}

HRESULT CSourceOutPin::CheckMediaType(const CMediaType* pmt)
{
    return m_pSource->CheckPinMediaType(m_kind, pmt);
}

HRESULT CSourceOutPin::DecideBufferSize(IMemAllocator* pAlloc, ALLOCATOR_PROPERTIES* pRequest)
{
    CheckPointer(pAlloc, E_POINTER);
    CheckPointer(pRequest, E_POINTER);

    if (pRequest->cBuffers < m_bufferCount)
    {
        pRequest->cBuffers = m_bufferCount;
    }
    if (pRequest->cbBuffer < m_bufferSize)
    {
        pRequest->cbBuffer = m_bufferSize;
    }

    ALLOCATOR_PROPERTIES actual = {};
    HRESULT hr = pAlloc->SetProperties(pRequest, &actual);
    if (FAILED(hr))
    {
        return hr;
    }
    if (actual.cbBuffer < m_bufferSize)
    {
        return E_FAIL;
    }
    return S_OK;
}

HRESULT CSourceOutPin::Active()
{
    HRESULT hr = CBaseOutputPin::Active();
    if (FAILED(hr))
    {
        return hr;
    }
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_queue.clear();
        m_accepting = true;
        m_threadStop = false;
        m_discontinuityNext = false;
    }
    m_queueAborted.store(false);
    m_deliveryErrorLogs.store(0);
    if (!m_thread.joinable())
    {
        m_thread = std::thread(&CSourceOutPin::DeliveryThreadProc, this);
    }
    return hr;
}

HRESULT CSourceOutPin::Inactive()
{
    m_queueAborted.store(true); // 以後の配信失敗は静かに捨てる
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_accepting = false;
        m_threadStop = true;
        m_queue.clear();
    }
    m_queueCv.notify_all();
    if (m_thread.joinable())
    {
        m_thread.join();
    }
    return CBaseOutputPin::Inactive();
}

void CSourceOutPin::AbortQueue()
{
    m_queueAborted.store(true); // 以後の配信失敗は静かに捨てる
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_accepting = false;
        m_queue.clear(); // 停止時は残りを送らず捨てる
    }
    m_queueCv.notify_all();
}

void CSourceOutPin::FlushQueue()
{
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_queue.clear();
        m_discontinuityNext = true;
        m_accepting = true; // AbortQueue で止まった受け付けを再開する
    }
    m_queueAborted.store(false);
    m_deliveryErrorLogs.store(0);
    m_queueCv.notify_all();
}

HRESULT CSourceOutPin::SendNewSegment(REFERENCE_TIME start, REFERENCE_TIME stop, double rate)
{
    if (m_Connected == nullptr)
    {
        return S_OK;
    }
    // DirectShow 規約に従い、NewSegment はサンプル配信と同一スレッド
    // （DeliveryThreadProc）からキュー順で下流へ送出する。
    QueuedItem item;
    item.newSegment = true;
    item.start = start;
    item.stop = stop;
    item.rate = rate;
    {
        std::unique_lock<std::mutex> lock(m_queueMutex);
        m_queueCv.wait(lock, [this] { return m_queue.size() < m_maxQueueItems || !m_accepting; });
        if (!m_accepting)
        {
            return S_OK;
        }
        m_queue.push_back(std::move(item));
    }
    m_queueCv.notify_all();
    return S_OK;
}

void CSourceOutPin::SendBeginFlush()
{
    if (m_Connected == nullptr)
    {
        return;
    }
    HRESULT hr = m_Connected->BeginFlush();
    if (FAILED(hr))
    {
        AribLog("Pin(kind=%d): BeginFlush failed (hr=0x%08lX)",
                static_cast<int>(m_kind), static_cast<unsigned long>(hr));
    }
}

void CSourceOutPin::SendEndFlush()
{
    if (m_Connected == nullptr)
    {
        return;
    }
    HRESULT hr = m_Connected->EndFlush();
    if (FAILED(hr))
    {
        AribLog("Pin(kind=%d): EndFlush failed (hr=0x%08lX)",
                static_cast<int>(m_kind), static_cast<unsigned long>(hr));
    }
}

void CSourceOutPin::PushData(const BYTE* data, size_t length,
                             REFERENCE_TIME start, REFERENCE_TIME stop, bool syncPoint,
                             bool preroll, REFERENCE_TIME mediaPos)
{
    if (data == nullptr || length == 0)
    {
        return;
    }
    QueuedItem item;
    item.data.assign(data, data + length);
    item.start = start;
    item.stop = stop;
    item.mediaPos = mediaPos;
    item.syncPoint = syncPoint;
    item.preroll = preroll;

    {
        std::unique_lock<std::mutex> lock(m_queueMutex);
        // 背圧: キューが上限なら空くまで待つ。停止されたら諦めて捨てる。
        m_queueCv.wait(lock, [this] { return m_queue.size() < m_maxQueueItems || !m_accepting; });
        if (!m_accepting)
        {
            return;
        }
        m_queue.push_back(std::move(item));
    }
    m_queueCv.notify_all();
}

void CSourceOutPin::NotifyEndOfStream()
{
    QueuedItem item;
    item.eos = true;
    {
        std::unique_lock<std::mutex> lock(m_queueMutex);
        m_queueCv.wait(lock, [this] { return m_queue.size() < m_maxQueueItems || !m_accepting; });
        if (!m_accepting)
        {
            return;
        }
        m_queue.push_back(std::move(item));
    }
    m_queueCv.notify_all();
}

void CSourceOutPin::DeliveryThreadProc()
{
    for (;;)
    {
        QueuedItem item;
        {
            std::unique_lock<std::mutex> lock(m_queueMutex);
            m_queueCv.wait(lock, [this] { return !m_queue.empty() || m_threadStop; });
            if (m_threadStop)
            {
                return;
            }
            item = std::move(m_queue.front());
            m_queue.pop_front();
            if (item.newSegment)
            {
                m_discontinuityNext = true; // NewSegment 直後の 1 サンプル目は必ず不連続扱い
            }
            else if (!item.eos)
            {
                item.discontinuity = m_discontinuityNext;
                m_discontinuityNext = false;
            }
        }
        m_queueCv.notify_all(); // 空きができたことを PushData 側へ知らせる

        if (m_queueAborted.load())
        {
            continue; // 停止処理中: 取り出した分も黙って捨てる
        }
        if (item.newSegment)
        {
            if (IsConnected())
            {
                HRESULT hr = DeliverNewSegment(item.start, item.stop, item.rate);
                if (FAILED(hr))
                {
                    AribLog("Pin(kind=%d): DeliverNewSegment failed (hr=0x%08lX)",
                            static_cast<int>(m_kind), static_cast<unsigned long>(hr));
                }
                m_pSource->OnPinNewSegmentDelivered(m_kind);
            }
            continue;
        }
        if (item.eos)
        {
            if (IsConnected())
            {
                DeliverEndOfStream();
            }
            continue;
        }
        if (!IsConnected())
        {
            continue;
        }
        DeliverData(item);
    }
}

void CSourceOutPin::DeliverData(const QueuedItem& item)
{
    size_t offset = 0;
    bool first = true;

    while (offset < item.data.size())
    {
        IMediaSample* pSample = nullptr;
        HRESULT hr = E_FAIL;

        // アロケータが一時的に枯れる場合は少し待って再試行する。
        for (int retry = 0; retry < 100; ++retry)
        {
            hr = GetDeliveryBuffer(&pSample, nullptr, nullptr, 0);
            if (hr != VFW_E_TIMEOUT)
            {
                break;
            }
            Sleep(5);
        }
        if (FAILED(hr) || pSample == nullptr)
        {
            // 停止処理中はアロケータ解放済みで失敗するのが通常動作なので
            // ログに出さず静かに捨てる。通常時も連発を避けるため回数を絞る。
            if (!m_queueAborted.load() && m_deliveryErrorLogs.fetch_add(1) < 5)
            {
                AribLog("Pin(kind=%d): GetDeliveryBuffer failed (hr=0x%08lX), dropping %u bytes",
                        static_cast<int>(m_kind), static_cast<unsigned long>(hr),
                        static_cast<unsigned int>(item.data.size() - offset));
            }
            return;
        }

        BYTE* pBuffer = nullptr;
        pSample->GetPointer(&pBuffer);
        const long capacity = pSample->GetSize();
        if (pBuffer == nullptr || capacity <= 0)
        {
            pSample->Release();
            return;
        }
        const size_t chunk = (std::min)(static_cast<size_t>(capacity), item.data.size() - offset);
        memcpy(pBuffer, item.data.data() + offset, chunk);
        pSample->SetActualDataLength(static_cast<long>(chunk));

        if (first)
        {
            if (m_kind == PinKind::Video && item.mediaPos >= 0)
            {
                m_pSource->UpdateDeliveredPosition(item.mediaPos);
            }
            REFERENCE_TIME start = item.start;
            REFERENCE_TIME stop = item.stop;
            pSample->SetTime(&start, &stop);
            pSample->SetSyncPoint(item.syncPoint ? TRUE : FALSE);
            pSample->SetDiscontinuity(item.discontinuity ? TRUE : FALSE);
            if (item.discontinuity)
            {
                AribLog("Pin(kind=%d): first Deliver after seek: start=%lld ms, stop=%lld ms, sync=%d",
                        static_cast<int>(m_kind),
                        static_cast<long long>(start / 10000),
                        static_cast<long long>(stop / 10000),
                        item.syncPoint ? 1 : 0);
            }
            first = false;
        }
        else
        {
            // バッファに収まらず分割した 2 個目以降は時刻を持たせない。
            pSample->SetTime(nullptr, nullptr);
            pSample->SetSyncPoint(FALSE);
        }
        pSample->SetMediaType(nullptr);
        pSample->SetPreroll(item.preroll ? TRUE : FALSE);

        hr = Deliver(pSample);
        pSample->Release();
        if (FAILED(hr))
        {
            if (!m_queueAborted.load() && m_deliveryErrorLogs.fetch_add(1) < 5)
            {
                AribLog("Pin(kind=%d): Deliver failed (hr=0x%08lX)",
                        static_cast<int>(m_kind), static_cast<unsigned long>(hr));
            }
            return; // 下流が止まった/切断された。以後のデータは捨てる
        }
        offset += chunk;
    }
}
