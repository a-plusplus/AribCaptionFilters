// DsTestHarness.cpp
// Standalone DirectShow automated test harness for AribTsSource.ax
// Loads AribTsSource.ax directly via LoadLibrary + DllGetClassObject (no regsvr32 needed).
// Supports:
//   --mode sink    : Connect lightweight capture sink to Video/Audio/Caption pins,
//                    test Load, Pause/Run, Seek (forward/backward/start), SetRate (0.5/1.0/1.5/2.0),
//                    and assert DirectShow timestamp / NewSegment / Discontinuity invariants.
//   --mode compare : Compare AribTsSource output against registered splitters (LAV/MPC) if present.
//   --mode graph   : Build a real DirectShow graph (decoders + NullRenderer) to measure real-time rate progression.
//   --list-filters : List registered DirectShow filters matching common splitter/decoder/renderer keywords.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dshow.h>
#include <mmsystem.h>
#include <initguid.h>
#include "SubRenderIntf.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "winmm.lib")

// {56FE7E8C-090D-433B-BA71-79A0EFA22D6A}
static const GUID CLSID_AribTsSource =
    { 0x56fe7e8c, 0x090d, 0x433b, { 0xBA, 0x71, 0x79, 0xA0, 0xEF, 0xA2, 0x2D, 0x6A } };

// {8C6A2E41-9F3B-4D72-B815-3E4C9A17D502}
static const GUID CLSID_AribCaptionRenderer =
    { 0x8c6a2e41, 0x9f3b, 0x4d72, { 0xb8, 0x15, 0x3e, 0x4c, 0x9a, 0x17, 0xd5, 0x02 } };

// Common registered splitter CLSIDs for optional comparison
// LAV Splitter Source: {B98D13E7-55DB-4385-A33D-09FD1BA26338}
static const GUID CLSID_LavSplitterSource =
    { 0xB98D13E7, 0x55DB, 0x4385, { 0xA3, 0x3D, 0x09, 0xFD, 0x1B, 0xA2, 0x63, 0x38 } };

// MPC MPEG Source: {1365BE7A-C86A-473C-9A41-C0A6E82C9FA3}
static const GUID CLSID_MpcMpegSource =
    { 0x1365BE7A, 0xC86A, 0x473C, { 0x9A, 0x41, 0xC0, 0xA6, 0xE8, 0x2C, 0x9F, 0xA3 } };

// Null Renderer: {C1F400A4-3F08-11D3-9F0B-006008039E37}
static const GUID CLSID_NullRenderer =
    { 0xC1F400A4, 0x3F08, 0x11D3, { 0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37 } };

// LAV Video Decoder: {EE30215D-164F-4A92-A4EB-9D4C13390F9F}
static const GUID CLSID_LavVideoDecoder =
    { 0xEE30215D, 0x164F, 0x4A92, { 0xA4, 0xEB, 0x9D, 0x4C, 0x13, 0x39, 0x0F, 0x9F } };

// LAV Audio Decoder: {E8E73B6B-4CB3-44A4-BE99-4F7BCB96E491}
static const GUID CLSID_LavAudioDecoder =
    { 0xE8E73B6B, 0x4CB3, 0x44A4, { 0xBE, 0x99, 0x4F, 0x7B, 0xCB, 0x96, 0xE4, 0x91 } };

static double NowMs()
{
    static const auto t0 = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(now - t0).count();
}

static std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &s[0], len, nullptr, nullptr);
    return s;
}

static std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &w[0], len);
    return w;
}

static void FreeMediaTypeLocal(AM_MEDIA_TYPE& mt)
{
    if (mt.cbFormat != 0)
    {
        CoTaskMemFree(mt.pbFormat);
        mt.cbFormat = 0;
        mt.pbFormat = nullptr;
    }
    if (mt.pUnk != nullptr)
    {
        mt.pUnk->Release();
        mt.pUnk = nullptr;
    }
}

static HRESULT CopyMediaTypeLocal(AM_MEDIA_TYPE* pDst, const AM_MEDIA_TYPE* pSrc)
{
    *pDst = *pSrc;
    if (pSrc->cbFormat != 0 && pSrc->pbFormat != nullptr)
    {
        pDst->pbFormat = static_cast<BYTE*>(CoTaskMemAlloc(pSrc->cbFormat));
        if (!pDst->pbFormat) return E_OUTOFMEMORY;
        memcpy(pDst->pbFormat, pSrc->pbFormat, pSrc->cbFormat);
    }
    if (pDst->pUnk) pDst->pUnk->AddRef();
    return S_OK;
}

static std::string GuidToStr(const GUID& g)
{
    char buf[64];
    snprintf(buf, sizeof(buf), "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
             g.Data1, g.Data2, g.Data3,
             g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
             g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return buf;
}

static void DumpPinMediaType(IPin* pPin, const std::wstring& pinName)
{
    AM_MEDIA_TYPE mt = {};
    if (FAILED(pPin->ConnectionMediaType(&mt))) return;
    std::cout << "    MediaType[" << WideToUtf8(pinName) << "]: major=" << GuidToStr(mt.majortype)
              << " sub=" << GuidToStr(mt.subtype)
              << " fmt=" << GuidToStr(mt.formattype)
              << " fixed=" << mt.bFixedSizeSamples
              << " tempComp=" << mt.bTemporalCompression
              << " sampleSz=" << mt.lSampleSize
              << " cbFmt=" << mt.cbFormat << "\n";
    if (mt.formattype == FORMAT_WaveFormatEx && mt.cbFormat >= sizeof(WAVEFORMATEX) && mt.pbFormat)
    {
        auto* w = reinterpret_cast<const WAVEFORMATEX*>(mt.pbFormat);
        std::cout << "      WFX: tag=0x" << std::hex << w->wFormatTag << std::dec
                  << " ch=" << w->nChannels
                  << " sr=" << w->nSamplesPerSec
                  << " avgBps=" << w->nAvgBytesPerSec
                  << " align=" << w->nBlockAlign
                  << " bps=" << w->wBitsPerSample
                  << " cbSize=" << w->cbSize << "\n";
    }
    FreeMediaTypeLocal(mt);
}

// ---------------------------------------------------------------------------
// Recorded events from each connected pin
// ---------------------------------------------------------------------------
struct SampleRecord
{
    double wallMs = 0.0;
    bool hasTime = false;
    REFERENCE_TIME start = 0;
    REFERENCE_TIME stop = 0;
    bool syncPoint = false;
    bool discontinuity = false;
    bool preroll = false;
    long length = 0;
};

struct SegmentRecord
{
    double wallMs = 0.0;
    REFERENCE_TIME start = 0;
    REFERENCE_TIME stop = 0;
    double rate = 1.0;
    size_t sampleIndexAtSegment = 0;
};

struct PinCaptureLog
{
    std::wstring pinName;
    std::mutex mtx;
    std::vector<SegmentRecord> segments;
    std::vector<SampleRecord> samples;
    int beginFlushCount = 0;
    int endFlushCount = 0;
    int eosCount = 0;
    int maxSamplesToStore = 2000;
    std::atomic<int> totalSamplesReceived { 0 };
    std::atomic<bool> flushing { false };

    void Reset()
    {
        std::lock_guard<std::mutex> lock(mtx);
        segments.clear();
        samples.clear();
        beginFlushCount = 0;
        endFlushCount = 0;
        eosCount = 0;
        totalSamplesReceived.store(0);
    }
};

// ---------------------------------------------------------------------------
// Lightweight COM Capture Sink Filter (no BaseClasses dependency)
// ---------------------------------------------------------------------------
class CCaptureSinkFilter;
class CCaptureInputPin;

class CSimpleEnumMediaTypes : public IEnumMediaTypes
{
public:
    CSimpleEnumMediaTypes() : m_ref(1) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumMediaTypes)
        {
            *ppv = static_cast<IEnumMediaTypes*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override
    {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP Next(ULONG cMediaTypes, AM_MEDIA_TYPE** ppMediaTypes, ULONG* pcFetched) override
    {
        if (pcFetched) *pcFetched = 0;
        return S_FALSE;
    }
    STDMETHODIMP Skip(ULONG) override { return S_FALSE; }
    STDMETHODIMP Reset() override { return S_OK; }
    STDMETHODIMP Clone(IEnumMediaTypes** ppEnum) override
    {
        if (!ppEnum) return E_POINTER;
        *ppEnum = new CSimpleEnumMediaTypes();
        return S_OK;
    }
private:
    LONG m_ref;
};

class CCaptureInputPin : public IPin, public IMemInputPin
{
public:
    CCaptureInputPin(CCaptureSinkFilter* pFilter, const std::wstring& name, PinCaptureLog* pLog);
    ~CCaptureInputPin();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // IPin
    STDMETHODIMP Connect(IPin*, const AM_MEDIA_TYPE*) override { return E_NOTIMPL; }
    STDMETHODIMP ReceiveConnection(IPin* pConnector, const AM_MEDIA_TYPE* pmt) override;
    STDMETHODIMP Disconnect() override;
    STDMETHODIMP ConnectedTo(IPin** pPin) override;
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE* pmt) override;
    STDMETHODIMP QueryPinInfo(PIN_INFO* pInfo) override;
    STDMETHODIMP QueryDirection(PIN_DIRECTION* pPinDir) override;
    STDMETHODIMP QueryId(LPWSTR* Id) override;
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE* pmt) override;
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes** ppEnum) override;
    STDMETHODIMP QueryInternalConnections(IPin**, ULONG*) override { return E_NOTIMPL; }
    STDMETHODIMP EndOfStream() override;
    STDMETHODIMP BeginFlush() override;
    STDMETHODIMP EndFlush() override;
    STDMETHODIMP NewSegment(REFERENCE_TIME tStart, REFERENCE_TIME tStop, double dRate) override;

    // IMemInputPin
    STDMETHODIMP GetAllocator(IMemAllocator** ppAllocator) override;
    STDMETHODIMP NotifyAllocator(IMemAllocator* pAllocator, BOOL bReadOnly) override;
    STDMETHODIMP GetAllocatorRequirements(ALLOCATOR_PROPERTIES* pProps) override;
    STDMETHODIMP Receive(IMediaSample* pSample) override;
    STDMETHODIMP ReceiveMultiple(IMediaSample** pSamples, long nSamples, long* nSamplesProcessed) override;
    STDMETHODIMP ReceiveCanBlock() override { return S_FALSE; }

private:
    LONG m_ref = 1;
    CCaptureSinkFilter* m_pFilter;
    std::wstring m_name;
    PinCaptureLog* m_pLog;
    IPin* m_pConnected = nullptr;
    IMemAllocator* m_pAllocator = nullptr;
    AM_MEDIA_TYPE m_mt = {};
    bool m_hasMt = false;

public:
    IPin* ConnectedPinRaw() const { return m_pConnected; }
};

class CSimpleEnumPins : public IEnumPins
{
public:
    CSimpleEnumPins(IPin* pPin, ULONG pos = 0) : m_ref(1), m_pPin(pPin), m_pos(pos)
    {
        if (m_pPin) m_pPin->AddRef();
    }
    ~CSimpleEnumPins()
    {
        if (m_pPin) m_pPin->Release();
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumPins)
        {
            *ppv = static_cast<IEnumPins*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override
    {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP Next(ULONG cPins, IPin** ppPins, ULONG* pcFetched) override
    {
        if (!ppPins) return E_POINTER;
        ULONG fetched = 0;
        if (m_pos == 0 && cPins > 0 && m_pPin)
        {
            ppPins[0] = m_pPin;
            m_pPin->AddRef();
            m_pos = 1;
            fetched = 1;
        }
        if (pcFetched) *pcFetched = fetched;
        return (fetched == cPins) ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG cPins) override
    {
        m_pos += cPins;
        return (m_pos <= 1) ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override { m_pos = 0; return S_OK; }
    STDMETHODIMP Clone(IEnumPins** ppEnum) override
    {
        if (!ppEnum) return E_POINTER;
        *ppEnum = new CSimpleEnumPins(m_pPin, m_pos);
        return S_OK;
    }
private:
    LONG m_ref;
    IPin* m_pPin;
    ULONG m_pos;
};

class CCaptureSinkFilter : public IBaseFilter, public IMediaSeeking
{
public:
    CCaptureSinkFilter(const std::wstring& name, PinCaptureLog* pLog)
        : m_ref(1), m_name(name), m_state(State_Stopped)
    {
        m_pPin = new CCaptureInputPin(this, L"In", pLog);
    }
    ~CCaptureSinkFilter()
    {
        if (m_pClock) m_pClock->Release();
        if (m_pPin) m_pPin->Release();
    }

    CCaptureInputPin* Pin() const { return m_pPin; }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IPersist || riid == IID_IMediaFilter || riid == IID_IBaseFilter)
        {
            *ppv = static_cast<IBaseFilter*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IMediaSeeking)
        {
            *ppv = static_cast<IMediaSeeking*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override
    {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }

    // IPersist
    STDMETHODIMP GetClassID(CLSID* pClsID) override
    {
        if (!pClsID) return E_POINTER;
        *pClsID = GUID_NULL;
        return S_OK;
    }

    // IMediaFilter
    STDMETHODIMP Stop() override { m_state = State_Stopped; return S_OK; }
    STDMETHODIMP Pause() override { m_state = State_Paused; return S_OK; }
    STDMETHODIMP Run(REFERENCE_TIME) override { m_state = State_Running; return S_OK; }
    STDMETHODIMP GetState(DWORD, FILTER_STATE* State) override
    {
        if (!State) return E_POINTER;
        *State = m_state;
        return S_OK;
    }
    STDMETHODIMP SetSyncSource(IReferenceClock* pClock) override
    {
        if (m_pClock) m_pClock->Release();
        m_pClock = pClock;
        if (m_pClock) m_pClock->AddRef();
        return S_OK;
    }
    STDMETHODIMP GetSyncSource(IReferenceClock** pClock) override
    {
        if (!pClock) return E_POINTER;
        *pClock = m_pClock;
        if (m_pClock) m_pClock->AddRef();
        return S_OK;
    }

    // IBaseFilter
    STDMETHODIMP EnumPins(IEnumPins** ppEnum) override
    {
        if (!ppEnum) return E_POINTER;
        *ppEnum = new CSimpleEnumPins(m_pPin);
        return S_OK;
    }
    STDMETHODIMP FindPin(LPCWSTR Id, IPin** ppPin) override
    {
        if (!ppPin) return E_POINTER;
        if (Id && wcscmp(Id, L"In") == 0)
        {
            *ppPin = m_pPin;
            m_pPin->AddRef();
            return S_OK;
        }
        *ppPin = nullptr;
        return VFW_E_NOT_FOUND;
    }
    STDMETHODIMP QueryFilterInfo(FILTER_INFO* pInfo) override
    {
        if (!pInfo) return E_POINTER;
        wcsncpy_s(pInfo->achName, m_name.c_str(), _TRUNCATE);
        pInfo->pGraph = m_pGraph;
        if (m_pGraph) m_pGraph->AddRef();
        return S_OK;
    }
    STDMETHODIMP JoinFilterGraph(IFilterGraph* pGraph, LPCWSTR pName) override
    {
        m_pGraph = pGraph; // weak ref per DirectShow spec
        if (pName) m_name = pName;
        return S_OK;
    }
    STDMETHODIMP QueryVendorInfo(LPWSTR* pVendorInfo) override
    {
        if (!pVendorInfo) return E_POINTER;
        *pVendorInfo = nullptr;
        return E_NOTIMPL;
    }

    // IMediaSeeking pass-through to upstream connected pin (standard DirectShow renderer behavior)
    IMediaSeeking* UpstreamSeeking() const
    {
        if (!m_pPin) return nullptr;
        IPin* pUp = m_pPin->ConnectedPinRaw();
        if (!pUp) return nullptr;
        IMediaSeeking* pMS = nullptr;
        pUp->QueryInterface(IID_IMediaSeeking, reinterpret_cast<void**>(&pMS));
        return pMS;
    }
    STDMETHODIMP GetCapabilities(DWORD* p) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->GetCapabilities(p); u->Release(); return hr; }
    STDMETHODIMP CheckCapabilities(DWORD* p) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->CheckCapabilities(p); u->Release(); return hr; }
    STDMETHODIMP IsFormatSupported(const GUID* p) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->IsFormatSupported(p); u->Release(); return hr; }
    STDMETHODIMP QueryPreferredFormat(GUID* p) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->QueryPreferredFormat(p); u->Release(); return hr; }
    STDMETHODIMP GetTimeFormat(GUID* p) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->GetTimeFormat(p); u->Release(); return hr; }
    STDMETHODIMP IsUsingTimeFormat(const GUID* p) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->IsUsingTimeFormat(p); u->Release(); return hr; }
    STDMETHODIMP SetTimeFormat(const GUID* p) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->SetTimeFormat(p); u->Release(); return hr; }
    STDMETHODIMP GetDuration(LONGLONG* p) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->GetDuration(p); u->Release(); return hr; }
    STDMETHODIMP GetStopPosition(LONGLONG* p) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->GetStopPosition(p); u->Release(); return hr; }
    STDMETHODIMP GetCurrentPosition(LONGLONG* p) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->GetCurrentPosition(p); u->Release(); return hr; }
    STDMETHODIMP ConvertTimeFormat(LONGLONG* a, const GUID* b, LONGLONG c, const GUID* d) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->ConvertTimeFormat(a, b, c, d); u->Release(); return hr; }
    STDMETHODIMP SetPositions(LONGLONG* a, DWORD b, LONGLONG* c, DWORD d) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->SetPositions(a, b, c, d); u->Release(); return hr; }
    STDMETHODIMP GetPositions(LONGLONG* a, LONGLONG* b) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->GetPositions(a, b); u->Release(); return hr; }
    STDMETHODIMP GetAvailable(LONGLONG* a, LONGLONG* b) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->GetAvailable(a, b); u->Release(); return hr; }
    STDMETHODIMP SetRate(double r) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->SetRate(r); u->Release(); return hr; }
    STDMETHODIMP GetRate(double* r) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->GetRate(r); u->Release(); return hr; }
    STDMETHODIMP GetPreroll(LONGLONG* p) override { auto* u = UpstreamSeeking(); if (!u) return E_NOTIMPL; HRESULT hr = u->GetPreroll(p); u->Release(); return hr; }

private:
    LONG m_ref;
    std::wstring m_name;
    FILTER_STATE m_state;
    IFilterGraph* m_pGraph = nullptr;
    IReferenceClock* m_pClock = nullptr;
    CCaptureInputPin* m_pPin = nullptr;
};

CCaptureInputPin::CCaptureInputPin(CCaptureSinkFilter* pFilter, const std::wstring& name, PinCaptureLog* pLog)
    : m_pFilter(pFilter), m_name(name), m_pLog(pLog)
{
}

CCaptureInputPin::~CCaptureInputPin()
{
    if (m_pConnected) m_pConnected->Release();
    if (m_pAllocator) m_pAllocator->Release();
    if (m_hasMt) FreeMediaTypeLocal(m_mt);
}

STDMETHODIMP CCaptureInputPin::QueryInterface(REFIID riid, void** ppv)
{
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IPin)
    {
        *ppv = static_cast<IPin*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IMemInputPin)
    {
        *ppv = static_cast<IMemInputPin*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) CCaptureInputPin::AddRef() { return InterlockedIncrement(&m_ref); }
STDMETHODIMP_(ULONG) CCaptureInputPin::Release()
{
    ULONG r = InterlockedDecrement(&m_ref);
    if (r == 0) delete this;
    return r;
}

STDMETHODIMP CCaptureInputPin::ReceiveConnection(IPin* pConnector, const AM_MEDIA_TYPE* pmt)
{
    if (!pConnector || !pmt) return E_POINTER;
    if (m_pConnected) return VFW_E_ALREADY_CONNECTED;
    m_pConnected = pConnector;
    m_pConnected->AddRef();
    if (m_hasMt) FreeMediaTypeLocal(m_mt);
    HRESULT hr = CopyMediaTypeLocal(&m_mt, pmt);
    if (SUCCEEDED(hr)) m_hasMt = true;
    return hr;
}

STDMETHODIMP CCaptureInputPin::Disconnect()
{
    if (m_pConnected)
    {
        m_pConnected->Release();
        m_pConnected = nullptr;
    }
    if (m_pAllocator)
    {
        m_pAllocator->Release();
        m_pAllocator = nullptr;
    }
    if (m_hasMt)
    {
        FreeMediaTypeLocal(m_mt);
        m_hasMt = false;
    }
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::ConnectedTo(IPin** pPin)
{
    if (!pPin) return E_POINTER;
    *pPin = m_pConnected;
    if (m_pConnected)
    {
        m_pConnected->AddRef();
        return S_OK;
    }
    return VFW_E_NOT_CONNECTED;
}

STDMETHODIMP CCaptureInputPin::ConnectionMediaType(AM_MEDIA_TYPE* pmt)
{
    if (!pmt) return E_POINTER;
    if (!m_hasMt) return VFW_E_NOT_CONNECTED;
    return CopyMediaTypeLocal(pmt, &m_mt);
}

STDMETHODIMP CCaptureInputPin::QueryPinInfo(PIN_INFO* pInfo)
{
    if (!pInfo) return E_POINTER;
    pInfo->pFilter = m_pFilter;
    if (m_pFilter) m_pFilter->AddRef();
    pInfo->dir = PINDIR_INPUT;
    wcsncpy_s(pInfo->achName, m_name.c_str(), _TRUNCATE);
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::QueryDirection(PIN_DIRECTION* pPinDir)
{
    if (!pPinDir) return E_POINTER;
    *pPinDir = PINDIR_INPUT;
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::QueryId(LPWSTR* Id)
{
    if (!Id) return E_POINTER;
    size_t sz = (m_name.size() + 1) * sizeof(WCHAR);
    *Id = static_cast<LPWSTR>(CoTaskMemAlloc(sz));
    if (!*Id) return E_OUTOFMEMORY;
    memcpy(*Id, m_name.c_str(), sz);
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::QueryAccept(const AM_MEDIA_TYPE*)
{
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::EnumMediaTypes(IEnumMediaTypes** ppEnum)
{
    if (!ppEnum) return E_POINTER;
    *ppEnum = new CSimpleEnumMediaTypes();
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::EndOfStream()
{
    std::lock_guard<std::mutex> lock(m_pLog->mtx);
    m_pLog->eosCount++;
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::BeginFlush()
{
    m_pLog->flushing.store(true);
    std::lock_guard<std::mutex> lock(m_pLog->mtx);
    m_pLog->beginFlushCount++;
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::EndFlush()
{
    m_pLog->flushing.store(false);
    std::lock_guard<std::mutex> lock(m_pLog->mtx);
    m_pLog->endFlushCount++;
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::NewSegment(REFERENCE_TIME tStart, REFERENCE_TIME tStop, double dRate)
{
    std::lock_guard<std::mutex> lock(m_pLog->mtx);
    SegmentRecord seg;
    seg.wallMs = NowMs();
    seg.start = tStart;
    seg.stop = tStop;
    seg.rate = dRate;
    seg.sampleIndexAtSegment = m_pLog->samples.size();
    m_pLog->segments.push_back(seg);
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::GetAllocator(IMemAllocator** ppAllocator)
{
    if (!ppAllocator) return E_POINTER;
    if (!m_pAllocator)
    {
        HRESULT hr = CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_IMemAllocator, reinterpret_cast<void**>(&m_pAllocator));
        if (FAILED(hr)) return hr;
    }
    *ppAllocator = m_pAllocator;
    m_pAllocator->AddRef();
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::NotifyAllocator(IMemAllocator* pAllocator, BOOL)
{
    if (m_pAllocator) m_pAllocator->Release();
    m_pAllocator = pAllocator;
    if (m_pAllocator) m_pAllocator->AddRef();
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::GetAllocatorRequirements(ALLOCATOR_PROPERTIES* pProps)
{
    if (!pProps) return E_POINTER;
    ZeroMemory(pProps, sizeof(ALLOCATOR_PROPERTIES));
    return E_NOTIMPL;
}

STDMETHODIMP CCaptureInputPin::Receive(IMediaSample* pSample)
{
    if (!pSample) return E_POINTER;
    if (m_pLog->flushing.load()) return S_FALSE;

    SampleRecord rec;
    rec.wallMs = NowMs();
    HRESULT hrTime = pSample->GetTime(&rec.start, &rec.stop);
    rec.hasTime = SUCCEEDED(hrTime);
    rec.syncPoint = (pSample->IsSyncPoint() == S_OK);
    rec.discontinuity = (pSample->IsDiscontinuity() == S_OK);
    rec.preroll = (pSample->IsPreroll() == S_OK);
    rec.length = pSample->GetActualDataLength();

    m_pLog->totalSamplesReceived.fetch_add(1);
    {
        std::lock_guard<std::mutex> lock(m_pLog->mtx);
        if (static_cast<int>(m_pLog->samples.size()) < m_pLog->maxSamplesToStore)
        {
            m_pLog->samples.push_back(rec);
        }
    }
    return S_OK;
}

STDMETHODIMP CCaptureInputPin::ReceiveMultiple(IMediaSample** pSamples, long nSamples, long* nSamplesProcessed)
{
    long processed = 0;
    for (long i = 0; i < nSamples; ++i)
    {
        HRESULT hr = Receive(pSamples[i]);
        if (FAILED(hr))
        {
            if (nSamplesProcessed) *nSamplesProcessed = processed;
            return hr;
        }
        processed++;
    }
    if (nSamplesProcessed) *nSamplesProcessed = processed;
    return S_OK;
}

// ---------------------------------------------------------------------------
// Load filter directly from DLL (.ax) via DllGetClassObject
// ---------------------------------------------------------------------------
typedef HRESULT(STDAPICALLTYPE* FnDllGetClassObject)(REFCLSID, REFIID, LPVOID*);

struct LoadedFilter
{
    HMODULE hMod = nullptr;
    IBaseFilter* pFilter = nullptr;

    void Release()
    {
        if (pFilter) { pFilter->Release(); pFilter = nullptr; }
        // Note: intentionally keep DLL loaded until process exit or FreeLibrary after graph release
    }
};

static HRESULT LoadFilterFromDll(const std::wstring& dllPath, REFCLSID clsid, LoadedFilter& out)
{
    HMODULE hMod = LoadLibraryW(dllPath.c_str());
    if (!hMod)
    {
        DWORD err = GetLastError();
        std::cerr << "[ERROR] LoadLibrary failed for " << WideToUtf8(dllPath) << " (err=" << err << ")\n";
        return HRESULT_FROM_WIN32(err);
    }
    auto fn = reinterpret_cast<FnDllGetClassObject>(GetProcAddress(hMod, "DllGetClassObject"));
    if (!fn)
    {
        std::cerr << "[ERROR] DllGetClassObject not found in " << WideToUtf8(dllPath) << "\n";
        FreeLibrary(hMod);
        return E_FAIL;
    }
    IClassFactory* pCF = nullptr;
    HRESULT hr = fn(clsid, IID_IClassFactory, reinterpret_cast<void**>(&pCF));
    if (FAILED(hr) || !pCF)
    {
        std::cerr << "[ERROR] DllGetClassObject failed hr=0x" << std::hex << hr << std::dec << "\n";
        FreeLibrary(hMod);
        return hr;
    }
    IBaseFilter* pFilter = nullptr;
    hr = pCF->CreateInstance(nullptr, IID_IBaseFilter, reinterpret_cast<void**>(&pFilter));
    pCF->Release();
    if (FAILED(hr) || !pFilter)
    {
        std::cerr << "[ERROR] CreateInstance(IBaseFilter) failed hr=0x" << std::hex << hr << std::dec << "\n";
        FreeLibrary(hMod);
        return hr;
    }
    out.hMod = hMod;
    out.pFilter = pFilter;
    return S_OK;
}

static HRESULT LoadSourceFile(IBaseFilter* pFilter, const std::wstring& tsPath)
{
    IFileSourceFilter* pFileSrc = nullptr;
    HRESULT hr = pFilter->QueryInterface(IID_IFileSourceFilter, reinterpret_cast<void**>(&pFileSrc));
    if (FAILED(hr) || !pFileSrc) return hr;
    hr = pFileSrc->Load(tsPath.c_str(), nullptr);
    pFileSrc->Release();
    return hr;
}

// ---------------------------------------------------------------------------
// List registered DirectShow filters matching keywords
// ---------------------------------------------------------------------------
static void ListRegisteredFilters()
{
    ICreateDevEnum* pDevEnum = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_ICreateDevEnum, reinterpret_cast<void**>(&pDevEnum));
    if (FAILED(hr))
    {
        std::cerr << "Failed to create CLSID_SystemDeviceEnum hr=0x" << std::hex << hr << "\n";
        return;
    }
    IEnumMoniker* pEnum = nullptr;
    hr = pDevEnum->CreateClassEnumerator(CLSID_LegacyAmFilterCategory, &pEnum, 0);
    pDevEnum->Release();
    if (hr != S_OK || !pEnum)
    {
        std::cout << "No filters found.\n";
        return;
    }

    const wchar_t* keywords[] = { L"MPC", L"LAV", L"Arib", L"MPEG", L"Splitter", L"Audio", L"Bluesky", L"Null" };
    IMoniker* pMoniker = nullptr;
    while (pEnum->Next(1, &pMoniker, nullptr) == S_OK)
    {
        IPropertyBag* pBag = nullptr;
        if (SUCCEEDED(pMoniker->BindToStorage(nullptr, nullptr, IID_IPropertyBag, reinterpret_cast<void**>(&pBag))))
        {
            VARIANT varName, varClsid;
            VariantInit(&varName);
            VariantInit(&varClsid);
            if (SUCCEEDED(pBag->Read(L"FriendlyName", &varName, nullptr)) && varName.vt == VT_BSTR)
            {
                std::wstring name(varName.bstrVal);
                bool match = false;
                for (auto* kw : keywords)
                {
                    if (name.find(kw) != std::wstring::npos) { match = true; break; }
                }
                if (match)
                {
                    std::wstring clsidStr = L"";
                    if (SUCCEEDED(pBag->Read(L"CLSID", &varClsid, nullptr)) && varClsid.vt == VT_BSTR)
                    {
                        clsidStr = varClsid.bstrVal;
                    }
                    std::cout << "  " << WideToUtf8(name) << "  " << WideToUtf8(clsidStr) << "\n";
                }
            }
            VariantClear(&varName);
            VariantClear(&varClsid);
            pBag->Release();
        }
        pMoniker->Release();
    }
    pEnum->Release();
}

// ---------------------------------------------------------------------------
// Print summary & assertions for captured pins
// ---------------------------------------------------------------------------
struct ScenarioResult
{
    std::string name;
    bool passed = true;
    std::vector<std::string> errors;
};

static void DumpPinSamples(const PinCaptureLog& log, int maxDump)
{
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(log.mtx));
    std::cout << "  [" << WideToUtf8(log.pinName) << "] total=" << log.totalSamplesReceived.load()
              << " segments=" << log.segments.size()
              << " flush(B/E)=" << log.beginFlushCount << "/" << log.endFlushCount
              << " eos=" << log.eosCount << "\n";
    for (size_t i = 0; i < log.segments.size(); ++i)
    {
        const auto& s = log.segments[i];
        std::cout << "    NewSegment#" << i << ": start=" << (s.start / 10000.0)
                  << "ms, stop=" << (s.stop / 10000.0)
                  << "ms, rate=" << std::fixed << std::setprecision(3) << s.rate
                  << " (at sample #" << s.sampleIndexAtSegment << ")\n";
    }
    int n = (std::min)(maxDump, static_cast<int>(log.samples.size()));
    for (int i = 0; i < n; ++i)
    {
        const auto& smp = log.samples[i];
        double st = smp.start / 10000.0;
        double sp = smp.stop / 10000.0;
        double dur = sp - st;
        double delta = (i > 0 && smp.hasTime && log.samples[i - 1].hasTime)
                           ? ((smp.start - log.samples[i - 1].start) / 10000.0)
                           : 0.0;
        std::cout << "    #" << std::setw(2) << i
                  << " t=[" << std::fixed << std::setprecision(2) << std::setw(8) << st
                  << ", " << std::setw(8) << sp << "]ms"
                  << " dur=" << std::setw(6) << dur << "ms"
                  << " dt=" << std::setw(6) << delta << "ms"
                  << " len=" << std::setw(6) << smp.length
                  << (smp.syncPoint ? " SYNC" : "     ")
                  << (smp.discontinuity ? " DISC" : "     ")
                  << (smp.preroll ? " PRE" : "")
                  << "\n";
    }
}

static void CheckPinInvariants(const std::string& scenario, const PinCaptureLog& log,
                               double expectedRate, bool expectNewSegment,
                               ScenarioResult& res)
{
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(log.mtx));
    std::string pname = WideToUtf8(log.pinName);

    if (pname == "Caption") return; // Caption is sparse

    if (log.samples.empty())
    {
        res.passed = false;
        res.errors.push_back(scenario + "/" + pname + ": 0 samples received");
        return;
    }

    if (expectNewSegment && log.segments.empty())
    {
        res.passed = false;
        res.errors.push_back(scenario + "/" + pname + ": expected NewSegment but none received");
    }

    if (!log.segments.empty())
    {
        const auto& lastSeg = log.segments.back();
        if (std::abs(lastSeg.rate - expectedRate) > 1e-3)
        {
            res.passed = false;
            std::ostringstream oss;
            oss << scenario << "/" << pname << ": NewSegment rate mismatch (got "
                << lastSeg.rate << ", expected " << expectedRate << ")";
            res.errors.push_back(oss.str());
        }
    }

    // Determine the starting index for checks: if expectNewSegment, inspect samples from last NewSegment onward
    size_t startIdx = 0;
    if (expectNewSegment && !log.segments.empty())
    {
        startIdx = log.segments.back().sampleIndexAtSegment;
    }
    if (startIdx >= log.samples.size())
    {
        res.passed = false;
        res.errors.push_back(scenario + "/" + pname + ": 0 samples received after NewSegment");
        return;
    }

    // Check first non-preroll sample timestamp starts near 0ms (within 1000ms)
    for (size_t i = startIdx; i < log.samples.size(); ++i)
    {
        if (!log.samples[i].preroll && log.samples[i].hasTime)
        {
            double firstMs = log.samples[i].start / 10000.0;
            if (firstMs < -100.0 || firstMs > 1000.0)
            {
                res.passed = false;
                std::ostringstream oss;
                oss << scenario << "/" << pname << ": first non-preroll sample start=" << firstMs << "ms (expected near 0ms)";
                res.errors.push_back(oss.str());
            }
            break;
        }
    }

    // Check monotonic timestamps for Audio (Video can have B-frame reordering, so check Audio strictly)
    if (pname == "Audio")
    {
        int backwardCount = 0;
        int zeroRepeatCount = 0;
        double minDt = 1e9, maxDt = -1e9, sumDt = 0.0;
        int dtCount = 0;
        double minDur = 1e9, maxDur = -1e9;
        for (size_t i = startIdx; i < log.samples.size(); ++i)
        {
            if (log.samples[i].hasTime)
            {
                double dur = (log.samples[i].stop - log.samples[i].start) / 10000.0;
                if (dur < minDur) minDur = dur;
                if (dur > maxDur) maxDur = dur;
            }
            if (i > startIdx && log.samples[i].hasTime && log.samples[i - 1].hasTime)
            {
                double dt = (log.samples[i].start - log.samples[i - 1].start) / 10000.0;
                if (dt < minDt) minDt = dt;
                if (dt > maxDt) maxDt = dt;
                sumDt += dt;
                dtCount++;
                if (log.samples[i].start < log.samples[i - 1].start) backwardCount++;
                if (log.samples[i].start == log.samples[i - 1].start) zeroRepeatCount++;
            }
        }
        if (dtCount > 0)
        {
            std::cout << "    [Audio stats] n=" << (log.samples.size() - startIdx)
                      << " dur=[" << std::fixed << std::setprecision(2) << minDur << ", " << maxDur << "]ms"
                      << " dt=[" << minDt << ", " << maxDt << "]ms avg=" << (sumDt / dtCount) << "ms\n";
        }
        if (backwardCount > 0)
        {
            res.passed = false;
            res.errors.push_back(scenario + "/Audio: timestamp went backward " + std::to_string(backwardCount) + " times");
        }
        if (zeroRepeatCount > 2)
        {
            res.passed = false;
            res.errors.push_back(scenario + "/Audio: duplicate timestamps " + std::to_string(zeroRepeatCount) + " times");
        }
    }
}

// ---------------------------------------------------------------------------
// Run a sink-based test suite against a given source filter
// ---------------------------------------------------------------------------
static int RunSinkTestSuite(const std::string& filterLabel, IBaseFilter* pSource,
                            const std::wstring& tsPath, const std::vector<double>& rates,
                            int dumpCount)
{
    std::cout << "\n============================================================\n";
    std::cout << " Sink Test Suite: " << filterLabel << "\n";
    std::cout << " File: " << WideToUtf8(tsPath) << "\n";
    std::cout << "============================================================\n";

    IGraphBuilder* pGraph = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IGraphBuilder, reinterpret_cast<void**>(&pGraph));
    if (FAILED(hr))
    {
        std::cerr << "[FAIL] CoCreateInstance(FilterGraph) hr=0x" << std::hex << hr << "\n";
        return 1;
    }

    hr = pGraph->AddFilter(pSource, L"Source");
    if (FAILED(hr))
    {
        std::cerr << "[FAIL] AddFilter(Source) hr=0x" << std::hex << hr << "\n";
        pGraph->Release();
        return 1;
    }

    hr = LoadSourceFile(pSource, tsPath);
    if (FAILED(hr))
    {
        std::cerr << "[FAIL] IFileSourceFilter::Load hr=0x" << std::hex << hr << "\n";
        pGraph->Release();
        return 1;
    }

    // Enumerate output pins and connect a CCaptureSinkFilter to each
    struct ConnectedPin
    {
        std::wstring name;
        PinCaptureLog* log = nullptr;
        CCaptureSinkFilter* sink = nullptr;
    };
    std::vector<ConnectedPin> connected;

    IEnumPins* pEnumPins = nullptr;
    if (SUCCEEDED(pSource->EnumPins(&pEnumPins)))
    {
        IPin* pOutPin = nullptr;
        while (pEnumPins->Next(1, &pOutPin, nullptr) == S_OK)
        {
            PIN_INFO pi = {};
            pOutPin->QueryPinInfo(&pi);
            if (pi.pFilter) pi.pFilter->Release();
            if (pi.dir == PINDIR_OUTPUT)
            {
                auto* log = new PinCaptureLog();
                log->pinName = pi.achName;
                auto* sink = new CCaptureSinkFilter(std::wstring(L"Sink_") + pi.achName, log);
                pGraph->AddFilter(sink, (std::wstring(L"Sink_") + pi.achName).c_str());
                HRESULT hrConn = pGraph->ConnectDirect(pOutPin, sink->Pin(), nullptr);
                std::cout << "  Connect pin '" << WideToUtf8(pi.achName) << "': hr=0x"
                          << std::hex << hrConn << std::dec << "\n";
                if (SUCCEEDED(hrConn))
                {
                    DumpPinMediaType(pOutPin, pi.achName);
                    connected.push_back({ pi.achName, log, sink });
                }
                else
                {
                    sink->Release();
                    delete log;
                }
            }
            pOutPin->Release();
        }
        pEnumPins->Release();
    }

    IMediaControl* pMC = nullptr;
    IMediaSeeking* pMS = nullptr;
    IBasicAudio* pBA = nullptr;
    pGraph->QueryInterface(IID_IMediaControl, reinterpret_cast<void**>(&pMC));
    pGraph->QueryInterface(IID_IMediaSeeking, reinterpret_cast<void**>(&pMS));
    if (SUCCEEDED(pGraph->QueryInterface(IID_IBasicAudio, reinterpret_cast<void**>(&pBA))) && pBA)
    {
        pBA->put_Volume(-10000); // Silent test
        pBA->Release();
    }

    LONGLONG duration = 0;
    if (pMS) pMS->GetDuration(&duration);
    std::cout << "  Duration: " << (duration / 10000.0) << " ms\n";

    std::vector<ScenarioResult> results;

    auto waitForSamples = [&](int minVideo, int timeoutMs) {
        double tStart = NowMs();
        while (NowMs() - tStart < timeoutMs)
        {
            int vCount = 0;
            int aCount = 0;
            for (auto& cp : connected)
            {
                if (cp.name == L"Video" || cp.name.find(L"Video") != std::wstring::npos)
                    vCount = cp.log->totalSamplesReceived.load();
                if (cp.name == L"Audio" || cp.name.find(L"Audio") != std::wstring::npos)
                    aCount = cp.log->totalSamplesReceived.load();
            }
            if (vCount >= minVideo && aCount >= minVideo) break;
            Sleep(10);
        }
    };

    auto resetLogs = [&]() {
        for (auto& cp : connected) cp.log->Reset();
    };

    // --- Scenario 1: Initial playback at 1.0x ---
    {
        ScenarioResult sr;
        sr.name = "Initial 1.0x";
        std::cout << "\n--- Scenario: " << sr.name << " ---\n";
        resetLogs();
        pMC->Pause();
        pMC->Run();
        waitForSamples(300, 2000);
        pMC->Stop();

        for (auto& cp : connected)
        {
            DumpPinSamples(*cp.log, dumpCount);
            CheckPinInvariants(sr.name, *cp.log, 1.0, false, sr);
        }
        results.push_back(sr);
    }

    // --- Scenario 2: Seek forward (25%) while running ---
    if (duration > 0)
    {
        ScenarioResult sr;
        sr.name = "Seek 25% (Running)";
        std::cout << "\n--- Scenario: " << sr.name << " ---\n";
        pMC->Run();
        Sleep(50);
        resetLogs();
        LONGLONG target = duration / 4;
        HRESULT hrSeek = pMS->SetPositions(&target, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning);
        std::cout << "  SetPositions(25% = " << (target / 10000.0) << "ms): hr=0x" << std::hex << hrSeek << std::dec << "\n";
        waitForSamples(40, 2000);
        pMC->Stop();

        for (auto& cp : connected)
        {
            DumpPinSamples(*cp.log, dumpCount);
            CheckPinInvariants(sr.name, *cp.log, 1.0, true, sr);
        }
        results.push_back(sr);
    }

    // --- Scenario 2b: SetRate while Running (test quartz.dll CFGControl::SetRate behavior) ---
    {
        ScenarioResult sr;
        sr.name = "SetRate 2.00x (While Running)";
        std::cout << "\n--- Scenario: " << sr.name << " ---\n";
        pMC->Stop();
        pMS->SetRate(1.0);
        pMC->Pause();
        pMC->Run();
        Sleep(100);
        resetLogs();
        HRESULT hrRate = pMS->SetRate(2.0);
        double gotRate = 0.0;
        pMS->GetRate(&gotRate);
        std::cout << "  SetRate(2.00 while Running) hr=0x" << std::hex << hrRate
                  << " | GetRate=" << std::dec << gotRate << "\n";
        waitForSamples(100, 2000);
        pMC->Stop();
        for (auto& cp : connected)
        {
            DumpPinSamples(*cp.log, dumpCount);
            CheckPinInvariants(sr.name, *cp.log, 2.0, true, sr);
        }
        results.push_back(sr);
    }

    // --- Scenario 3: MPC-BE style SetRate sequence (Stop -> SetPositions -> SetRate -> Pause -> Run) ---
    for (double r : rates)
    {
        ScenarioResult sr;
        std::ostringstream oss;
        oss << "SetRate " << std::fixed << std::setprecision(2) << r << "x (MPC-BE seq)";
        sr.name = oss.str();
        std::cout << "\n--- Scenario: " << sr.name << " ---\n";

        pMC->Stop();
        resetLogs();

        LONGLONG pos = (duration > 0) ? (duration / 8) : 0;
        HRESULT hrPos = pMS->SetPositions(&pos, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning);
        HRESULT hrRate = pMS->SetRate(r);
        double gotRate = 0.0;
        pMS->GetRate(&gotRate);
        std::cout << "  SetPositions(" << (pos / 10000.0) << "ms) hr=0x" << std::hex << hrPos
                  << " | SetRate(" << std::dec << r << ") hr=0x" << std::hex << hrRate
                  << " | GetRate=" << std::dec << gotRate << "\n";

        pMC->Pause();
        pMC->Run();
        waitForSamples(300, 2000);
        pMC->Stop();

        for (auto& cp : connected)
        {
            DumpPinSamples(*cp.log, dumpCount);
            CheckPinInvariants(sr.name, *cp.log, r, true, sr);
        }
        results.push_back(sr);
    }

    // Summary
    int failCount = 0;
    std::cout << "\n==================== TEST SUMMARY (" << filterLabel << ") ====================\n";
    for (const auto& sr : results)
    {
        std::cout << "  [" << (sr.passed ? "PASS" : "FAIL") << "] " << sr.name << "\n";
        if (!sr.passed)
        {
            failCount++;
            for (const auto& e : sr.errors)
            {
                std::cout << "         -> " << e << "\n";
            }
        }
    }

    if (pMC) pMC->Release();
    if (pMS) pMS->Release();
    pGraph->Release();
    for (auto& cp : connected)
    {
        cp.sink->Release();
        delete cp.log;
    }
    return failCount;
}

// ---------------------------------------------------------------------------
// Decode mode: Splitter -> LAV Video/Audio Decoder -> CCaptureSinkFilter
// Inspects decoded PCM and Video timestamps + NewSegment after decoders!
// ---------------------------------------------------------------------------
static IPin* FindPinByDir(IBaseFilter* pFilter, PIN_DIRECTION dir)
{
    IEnumPins* pEnum = nullptr;
    if (FAILED(pFilter->EnumPins(&pEnum))) return nullptr;
    IPin* pPin = nullptr;
    while (pEnum->Next(1, &pPin, nullptr) == S_OK)
    {
        PIN_DIRECTION d;
        if (SUCCEEDED(pPin->QueryDirection(&d)) && d == dir)
        {
            pEnum->Release();
            return pPin;
        }
        pPin->Release();
    }
    pEnum->Release();
    return nullptr;
}

static int RunDecodedCompareTest(const std::string& filterLabel, IBaseFilter* pSource,
                                 const std::wstring& tsPath, const std::vector<double>& rates,
                                 int dumpCount)
{
    std::cout << "\n============================================================\n";
    std::cout << " Decoded Output Test (via LAV Decoders): " << filterLabel << "\n";
    std::cout << "============================================================\n";

    IGraphBuilder* pGraph = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IGraphBuilder, reinterpret_cast<void**>(&pGraph))))
        return 1;

    pGraph->AddFilter(pSource, L"Source");
    if (FAILED(LoadSourceFile(pSource, tsPath)))
    {
        std::cerr << "[FAIL] Load failed\n";
        pGraph->Release();
        return 1;
    }

    IBaseFilter* pLavVid = nullptr;
    IBaseFilter* pLavAud = nullptr;
    CoCreateInstance(CLSID_LavVideoDecoder, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter, reinterpret_cast<void**>(&pLavVid));
    CoCreateInstance(CLSID_LavAudioDecoder, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter, reinterpret_cast<void**>(&pLavAud));
    if (pLavVid) pGraph->AddFilter(pLavVid, L"LAV Video");
    if (pLavAud) pGraph->AddFilter(pLavAud, L"LAV Audio");

    PinCaptureLog vidLog, audLog;
    vidLog.pinName = L"VideoDecoded";
    audLog.pinName = L"AudioDecoded";
    auto* vidSink = new CCaptureSinkFilter(L"SinkVidDec", &vidLog);
    auto* audSink = new CCaptureSinkFilter(L"SinkAudDec", &audLog);
    pGraph->AddFilter(vidSink, L"SinkVidDec");
    pGraph->AddFilter(audSink, L"SinkAudDec");

    IEnumPins* pEnumPins = nullptr;
    if (SUCCEEDED(pSource->EnumPins(&pEnumPins)))
    {
        IPin* pOut = nullptr;
        while (pEnumPins->Next(1, &pOut, nullptr) == S_OK)
        {
            PIN_INFO pi = {};
            pOut->QueryPinInfo(&pi);
            if (pi.pFilter) pi.pFilter->Release();
            if (pi.dir == PINDIR_OUTPUT)
            {
                std::wstring n(pi.achName);
                if ((n == L"Video" || n.find(L"Video") != std::wstring::npos) && pLavVid)
                {
                    IPin* pIn = FindPinByDir(pLavVid, PINDIR_INPUT);
                    IPin* pDecOut = FindPinByDir(pLavVid, PINDIR_OUTPUT);
                    HRESULT hr1 = pGraph->ConnectDirect(pOut, pIn, nullptr);
                    HRESULT hr2 = SUCCEEDED(hr1) ? pGraph->Connect(pDecOut, vidSink->Pin()) : hr1;
                    std::cout << "  Video chain: src->dec=0x" << std::hex << hr1 << " dec->sink=0x" << hr2 << std::dec << "\n";
                    if (pIn) pIn->Release();
                    if (pDecOut) pDecOut->Release();
                }
                else if ((n == L"Audio" || n.find(L"Audio") != std::wstring::npos) && pLavAud)
                {
                    IPin* pIn = FindPinByDir(pLavAud, PINDIR_INPUT);
                    IPin* pDecOut = FindPinByDir(pLavAud, PINDIR_OUTPUT);
                    HRESULT hr1 = pGraph->ConnectDirect(pOut, pIn, nullptr);
                    HRESULT hr2 = SUCCEEDED(hr1) ? pGraph->Connect(pDecOut, audSink->Pin()) : hr1;
                    std::cout << "  Audio chain: src->dec=0x" << std::hex << hr1 << " dec->sink=0x" << hr2 << std::dec << "\n";
                    if (pIn) pIn->Release();
                    if (pDecOut) pDecOut->Release();
                }
            }
            pOut->Release();
        }
        pEnumPins->Release();
    }

    IMediaControl* pMC = nullptr;
    IMediaSeeking* pMS = nullptr;
    IBasicAudio* pBA = nullptr;
    pGraph->QueryInterface(IID_IMediaControl, reinterpret_cast<void**>(&pMC));
    pGraph->QueryInterface(IID_IMediaSeeking, reinterpret_cast<void**>(&pMS));
    if (SUCCEEDED(pGraph->QueryInterface(IID_IBasicAudio, reinterpret_cast<void**>(&pBA))) && pBA)
    {
        pBA->put_Volume(-10000); // Silent test
        pBA->Release();
    }

    LONGLONG dur = 0;
    if (pMS) pMS->GetDuration(&dur);

    for (double r : rates)
    {
        std::cout << "\n--- Decoded Rate " << std::fixed << std::setprecision(2) << r << "x ---\n";
        pMC->Stop();
        vidLog.Reset();
        audLog.Reset();
        LONGLONG pos = dur / 8;
        pMS->SetPositions(&pos, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning);
        pMS->SetRate(r);
        pMC->Pause();
        pMC->Run();
        double t0 = NowMs();
        while (NowMs() - t0 < 2000.0)
        {
            if (vidLog.totalSamplesReceived.load() >= 40 && audLog.totalSamplesReceived.load() >= 40) break;
            Sleep(10);
        }
        pMC->Stop();
        DumpPinSamples(vidLog, dumpCount);
        DumpPinSamples(audLog, dumpCount);
    }

    if (pMC) pMC->Release();
    if (pMS) pMS->Release();
    if (pLavVid) pLavVid->Release();
    if (pLavAud) pLavAud->Release();
    pGraph->Release();
    vidSink->Release();
    audSink->Release();
    return 0;
}

// ---------------------------------------------------------------------------
// Real Graph mode: connect AribTsSource to system decoders + renderers and
// measure actual media-time progress vs wall-clock at each rate.
// ---------------------------------------------------------------------------
static int RunRealGraphTest(IBaseFilter* pSource, const std::wstring& tsPath,
                            const std::vector<double>& rates, double runSeconds)
{
    std::cout << "\n============================================================\n";
    std::cout << " Real Graph Rate Progression Test\n";
    std::cout << "============================================================\n";

    IGraphBuilder* pGraph = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IGraphBuilder, reinterpret_cast<void**>(&pGraph));
    if (FAILED(hr)) return 1;

    pGraph->AddFilter(pSource, L"AribTsSource");
    hr = LoadSourceFile(pSource, tsPath);
    if (FAILED(hr))
    {
        std::cerr << "[FAIL] Load hr=0x" << std::hex << hr << "\n";
        pGraph->Release();
        return 1;
    }

    // Render Video and Audio pins using Intelligent Connect
    IEnumPins* pEnumPins = nullptr;
    if (SUCCEEDED(pSource->EnumPins(&pEnumPins)))
    {
        IPin* pPin = nullptr;
        while (pEnumPins->Next(1, &pPin, nullptr) == S_OK)
        {
            PIN_INFO pi = {};
            pPin->QueryPinInfo(&pi);
            if (pi.pFilter) pi.pFilter->Release();
            if (pi.dir == PINDIR_OUTPUT && (wcscmp(pi.achName, L"Video") == 0 || wcscmp(pi.achName, L"Audio") == 0))
            {
                HRESULT hrR = pGraph->Render(pPin);
                std::cout << "  Render(" << WideToUtf8(pi.achName) << "): hr=0x"
                          << std::hex << hrR << std::dec << "\n";
            }
            pPin->Release();
        }
        pEnumPins->Release();
    }

    // Print filters in graph
    std::cout << "  Filters in graph:\n";
    IEnumFilters* pEF = nullptr;
    if (SUCCEEDED(pGraph->EnumFilters(&pEF)))
    {
        IBaseFilter* pF = nullptr;
        while (pEF->Next(1, &pF, nullptr) == S_OK)
        {
            FILTER_INFO fi = {};
            pF->QueryFilterInfo(&fi);
            if (fi.pGraph) fi.pGraph->Release();
            std::cout << "    - " << WideToUtf8(fi.achName) << "\n";
            pF->Release();
        }
        pEF->Release();
    }

    IMediaControl* pMC = nullptr;
    IMediaSeeking* pMS = nullptr;
    IBasicAudio* pBA = nullptr;
    pGraph->QueryInterface(IID_IMediaControl, reinterpret_cast<void**>(&pMC));
    pGraph->QueryInterface(IID_IMediaSeeking, reinterpret_cast<void**>(&pMS));
    if (SUCCEEDED(pGraph->QueryInterface(IID_IBasicAudio, reinterpret_cast<void**>(&pBA))) && pBA)
    {
        pBA->put_Volume(-10000); // Silent test
        pBA->Release();
    }

    LONGLONG dur = 0;
    pMS->GetDuration(&dur);

    for (double r : rates)
    {
        pMC->Stop();
        LONGLONG startPos = dur / 8;
        pMS->SetPositions(&startPos, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning);
        HRESULT hrRate = pMS->SetRate(r);
        pMC->Pause();
        OAFilterState st;
        pMC->GetState(2000, &st);

        LONGLONG pos0 = 0;
        pMS->GetCurrentPosition(&pos0);
        double t0 = NowMs();
        pMC->Run();
        Sleep(static_cast<DWORD>(runSeconds * 1000));
        double t1 = NowMs();
        LONGLONG pos1 = 0;
        pMS->GetCurrentPosition(&pos1);
        pMC->Stop();

        double wallSec = (t1 - t0) / 1000.0;
        double mediaSec = (pos1 - pos0) / 1e7;
        double actualSpeed = (wallSec > 0.0) ? (mediaSec / wallSec) : 0.0;
        std::cout << "  Rate=" << std::fixed << std::setprecision(2) << r
                  << "x (hr=0x" << std::hex << hrRate << std::dec << ")"
                  << " | wall=" << wallSec << "s"
                  << " | mediaDelta=" << mediaSec << "s"
                  << " | effectiveSpeed=" << actualSpeed << "x\n";
    }

    if (pMC) pMC->Release();
    if (pMS) pMS->Release();
    pGraph->Release();
    return 0;
}

static std::vector<double> ParseRates(const std::string& s)
{
    std::vector<double> out;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ','))
    {
        if (!item.empty()) out.push_back(std::stod(item));
    }
    return out;
}

// ---------------------------------------------------------------------------
// Mock ISubRenderConsumer2 Filter for AribCaptionRenderer integration testing
// ---------------------------------------------------------------------------
class CMockSubRenderConsumerFilter : public IBaseFilter, public ISubRenderConsumer2
{
public:
    CMockSubRenderConsumerFilter() = default;
    virtual ~CMockSubRenderConsumerFilter()
    {
        if (m_provider)
        {
            m_provider->Release();
            m_provider = nullptr;
        }
    }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IBaseFilter || riid == IID_IMediaFilter || riid == IID_IPersist)
        {
            *ppv = static_cast<IBaseFilter*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_ISubRenderConsumer2)
        {
            *ppv = static_cast<ISubRenderConsumer2*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_ISubRenderConsumer)
        {
            *ppv = static_cast<ISubRenderConsumer*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_ISubRenderOptions)
        {
            *ppv = static_cast<ISubRenderOptions*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override
    {
        ULONG c = InterlockedDecrement(&m_ref);
        if (c == 0) delete this;
        return c;
    }

    // IPersist
    STDMETHODIMP GetClassID(CLSID* pClsID) override
    {
        if (!pClsID) return E_POINTER;
        *pClsID = GUID_NULL;
        return S_OK;
    }

    // IMediaFilter
    STDMETHODIMP Stop() override { m_state = State_Stopped; return S_OK; }
    STDMETHODIMP Pause() override { m_state = State_Paused; return S_OK; }
    STDMETHODIMP Run(REFERENCE_TIME) override { m_state = State_Running; return S_OK; }
    STDMETHODIMP GetState(DWORD, FILTER_STATE* State) override
    {
        if (!State) return E_POINTER;
        *State = m_state;
        return S_OK;
    }
    STDMETHODIMP SetSyncSource(IReferenceClock*) override { return S_OK; }
    STDMETHODIMP GetSyncSource(IReferenceClock** pClock) override
    {
        if (!pClock) return E_POINTER;
        *pClock = nullptr;
        return S_OK;
    }

    // IBaseFilter
    STDMETHODIMP EnumPins(IEnumPins** ppEnum) override
    {
        if (!ppEnum) return E_POINTER;
        *ppEnum = nullptr;
        return E_NOTIMPL;
    }
    STDMETHODIMP FindPin(LPCWSTR, IPin** ppPin) override
    {
        if (!ppPin) return E_POINTER;
        *ppPin = nullptr;
        return VFW_E_NOT_FOUND;
    }
    STDMETHODIMP QueryFilterInfo(FILTER_INFO* pInfo) override
    {
        if (!pInfo) return E_POINTER;
        wcscpy_s(pInfo->achName, L"Mock EVR Consumer");
        pInfo->pGraph = m_graph;
        if (m_graph) m_graph->AddRef();
        return S_OK;
    }
    STDMETHODIMP JoinFilterGraph(IFilterGraph* pGraph, LPCWSTR) override
    {
        m_graph = pGraph;
        return S_OK;
    }
    STDMETHODIMP QueryVendorInfo(LPWSTR* pVendorInfo) override
    {
        if (pVendorInfo) *pVendorInfo = nullptr;
        return E_NOTIMPL;
    }

    // ISubRenderOptions
    STDMETHODIMP GetBool(LPCSTR, bool*) override { return E_FAIL; }
    STDMETHODIMP GetInt(LPCSTR, int*) override { return E_FAIL; }
    STDMETHODIMP GetSize(LPCSTR field, SIZE* value) override
    {
        if (!field || !value) return E_POINTER;
        if (_stricmp(field, "originalVideoSize") == 0) { *value = { 1440, 1080 }; return S_OK; }
        return E_FAIL;
    }
    STDMETHODIMP GetRect(LPCSTR field, RECT* value) override
    {
        if (!field || !value) return E_POINTER;
        if (_stricmp(field, "videoOutputRect") == 0) { *value = { 0, 0, 1920, 1080 }; return S_OK; }
        return E_FAIL;
    }
    STDMETHODIMP GetUlonglong(LPCSTR, ULONGLONG*) override { return E_FAIL; }
    STDMETHODIMP GetDouble(LPCSTR, double*) override { return E_FAIL; }
    STDMETHODIMP GetString(LPCSTR field, LPWSTR* value, int* chars) override
    {
        if (!field || !value) return E_POINTER;
        const wchar_t* s = nullptr;
        if (_stricmp(field, "name") == 0) s = L"Mock EVR Consumer";
        else if (_stricmp(field, "version") == 0) s = L"1.0.0";
        if (!s) return E_FAIL;
        size_t len = wcslen(s);
        LPWSTR buf = static_cast<LPWSTR>(LocalAlloc(LPTR, (len + 1) * sizeof(wchar_t)));
        if (!buf) return E_OUTOFMEMORY;
        memcpy(buf, s, (len + 1) * sizeof(wchar_t));
        *value = buf;
        if (chars) *chars = static_cast<int>(len);
        return S_OK;
    }
    STDMETHODIMP GetBin(LPCSTR, LPVOID*, int*) override { return E_FAIL; }
    STDMETHODIMP SetBool(LPCSTR, bool) override { return S_OK; }
    STDMETHODIMP SetInt(LPCSTR, int) override { return S_OK; }
    STDMETHODIMP SetSize(LPCSTR, SIZE) override { return S_OK; }
    STDMETHODIMP SetRect(LPCSTR, RECT) override { return S_OK; }
    STDMETHODIMP SetUlonglong(LPCSTR, ULONGLONG) override { return S_OK; }
    STDMETHODIMP SetDouble(LPCSTR, double) override { return S_OK; }
    STDMETHODIMP SetString(LPCSTR, LPWSTR, int) override { return S_OK; }
    STDMETHODIMP SetBin(LPCSTR, LPVOID, int) override { return S_OK; }

    // ISubRenderConsumer
    STDMETHODIMP GetMerit(ULONG* merit) override
    {
        if (!merit) return E_POINTER;
        *merit = 0x00040000;
        return S_OK;
    }
    STDMETHODIMP Connect(ISubRenderProvider* subtitleRenderer) override
    {
        if (!subtitleRenderer) return E_POINTER;
        // Mirror MPC-BE EVR-CP behavior: call SetBool("combineBitmaps", true) during Connect
        HRESULT hrOpt = subtitleRenderer->SetBool("combineBitmaps", true);
        if (FAILED(hrOpt)) return hrOpt;
        if (m_provider) m_provider->Release();
        m_provider = subtitleRenderer;
        m_provider->AddRef();
        ++m_connectCount;
        return S_OK;
    }
    STDMETHODIMP Disconnect() override
    {
        if (m_provider)
        {
            m_provider->Release();
            m_provider = nullptr;
        }
        ++m_disconnectCount;
        return S_OK;
    }
    STDMETHODIMP DeliverFrame(REFERENCE_TIME, REFERENCE_TIME, LPVOID, ISubRenderFrame* subtitleFrame) override
    {
        ++m_deliverCount;
        m_lastBitmapCount = 0;
        m_lastNonZeroAlpha = 0;
        if (subtitleFrame)
        {
            int count = 0;
            if (SUCCEEDED(subtitleFrame->GetBitmapCount(&count)))
            {
                m_lastBitmapCount = count;
                for (int i = 0; i < count; ++i)
                {
                    ULONGLONG id = 0;
                    POINT pos = {};
                    SIZE sz = {};
                    LPCVOID pixels = nullptr;
                    int pitch = 0;
                    if (SUCCEEDED(subtitleFrame->GetBitmap(i, &id, &pos, &sz, &pixels, &pitch)) && pixels && sz.cx > 0 && sz.cy > 0)
                    {
                        const uint8_t* base = static_cast<const uint8_t*>(pixels);
                        for (int y = 0; y < sz.cy; ++y)
                        {
                            const uint8_t* row = base + static_cast<size_t>(y) * static_cast<size_t>(pitch);
                            for (int x = 0; x < sz.cx; ++x)
                            {
                                if (row[x * 4 + 3] > 0) ++m_lastNonZeroAlpha;
                            }
                        }
                    }
                }
            }
        }
        return S_OK;
    }

    // ISubRenderConsumer2
    STDMETHODIMP Clear(REFERENCE_TIME) override
    {
        ++m_clearCount;
        return S_OK;
    }

    ISubRenderProvider* Provider() const { return m_provider; }
    int ConnectCount() const { return m_connectCount; }
    int DisconnectCount() const { return m_disconnectCount; }
    int ClearCount() const { return m_clearCount; }
    int DeliverCount() const { return m_deliverCount; }
    int LastBitmapCount() const { return m_lastBitmapCount; }
    int64_t LastNonZeroAlpha() const { return m_lastNonZeroAlpha; }

private:
    LONG m_ref = 1;
    FILTER_STATE m_state = State_Stopped;
    IFilterGraph* m_graph = nullptr;
    ISubRenderProvider* m_provider = nullptr;
    int m_connectCount = 0;
    int m_disconnectCount = 0;
    int m_clearCount = 0;
    int m_deliverCount = 0;
    int m_lastBitmapCount = 0;
    int64_t m_lastNonZeroAlpha = 0;
};

static int RunCaptionIntegrationTest(IBaseFilter* pSplitter, IBaseFilter* pCaptionRenderer, const wchar_t* tsPath)
{
    std::cout << "\n============================================================\n";
    std::cout << " Caption Integration Test: AribTsSplitter.ax + AribCaptionRenderer.ax\n";
    std::cout << " File: " << WideToUtf8(tsPath) << "\n";
    std::cout << "============================================================\n";

    IGraphBuilder* pGraph = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IGraphBuilder, reinterpret_cast<void**>(&pGraph));
    if (FAILED(hr) || !pGraph)
    {
        std::cerr << "[FAIL] CoCreateInstance(FilterGraph) failed: 0x" << std::hex << hr << std::dec << "\n";
        return 1;
    }

    auto* pMockConsumer = new CMockSubRenderConsumerFilter();
    std::vector<std::unique_ptr<PinCaptureLog>> sinkLogs;
    std::vector<CCaptureSinkFilter*> sinks;

    pGraph->AddFilter(pSplitter, L"Arib TS Splitter");
    pGraph->AddFilter(pCaptionRenderer, L"Arib Caption Renderer");
    pGraph->AddFilter(pMockConsumer, L"Mock EVR Consumer");

    IFileSourceFilter* pFileSrc = nullptr;
    hr = pSplitter->QueryInterface(IID_IFileSourceFilter, reinterpret_cast<void**>(&pFileSrc));
    if (FAILED(hr) || !pFileSrc)
    {
        std::cerr << "[FAIL] QueryInterface(IFileSourceFilter) failed\n";
        pMockConsumer->Release();
        pGraph->Release();
        return 1;
    }
    hr = pFileSrc->Load(tsPath, nullptr);
    pFileSrc->Release();
    if (FAILED(hr))
    {
        std::cerr << "[FAIL] Load(ts) failed: 0x" << std::hex << hr << std::dec << "\n";
        pMockConsumer->Release();
        pGraph->Release();
        return 1;
    }

    // Connect Video/Audio to CaptureSink, Caption to AribCaptionRenderer
    IPin* pCaptionIn = nullptr;
    {
        IEnumPins* pEnum = nullptr;
        if (SUCCEEDED(pCaptionRenderer->EnumPins(&pEnum)) && pEnum)
        {
            IPin* pPin = nullptr;
            if (pEnum->Next(1, &pPin, nullptr) == S_OK && pPin)
            {
                pCaptionIn = pPin;
            }
            pEnum->Release();
        }
    }

    bool captionConnected = false;
    {
        IEnumPins* pEnum = nullptr;
        if (SUCCEEDED(pSplitter->EnumPins(&pEnum)) && pEnum)
        {
            IPin* pPin = nullptr;
            while (pEnum->Next(1, &pPin, nullptr) == S_OK && pPin)
            {
                PIN_INFO pi = {};
                pPin->QueryPinInfo(&pi);
                if (pi.pFilter) pi.pFilter->Release();
                std::wstring name = pi.achName;
                if (name == L"Caption" && pCaptionIn)
                {
                    hr = pGraph->ConnectDirect(pPin, pCaptionIn, nullptr);
                    std::cout << "  Connect Caption -> AribCaptionRenderer: hr=0x" << std::hex << hr << std::dec << "\n";
                    captionConnected = SUCCEEDED(hr);
                }
                else
                {
                    auto log = std::make_unique<PinCaptureLog>();
                    auto* pSink = new CCaptureSinkFilter(L"Sink_" + name, log.get());
                    pGraph->AddFilter(pSink, (L"Sink_" + name).c_str());
                    hr = pGraph->ConnectDirect(pPin, pSink->Pin(), nullptr);
                    std::cout << "  Connect " << WideToUtf8(name) << " -> Sink: hr=0x" << std::hex << hr << std::dec << "\n";
                    sinks.push_back(pSink);
                    sinkLogs.push_back(std::move(log));
                }
                pPin->Release();
            }
            pEnum->Release();
        }
    }
    if (pCaptionIn) pCaptionIn->Release();

    IMediaControl* pMC = nullptr;
    IMediaSeeking* pMS = nullptr;
    pGraph->QueryInterface(IID_IMediaControl, reinterpret_cast<void**>(&pMC));
    pGraph->QueryInterface(IID_IMediaSeeking, reinterpret_cast<void**>(&pMS));

    int passCount = 0;
    int totalChecks = 4;

    // Check 1: Connect & Consumer Handshake
    if (pMC) pMC->Pause();
    Sleep(150);
    bool chk1 = captionConnected && (pMockConsumer->ConnectCount() >= 1) && (pMockConsumer->Provider() != nullptr);
    std::cout << "  [" << (chk1 ? "PASS" : "FAIL") << "] Check 1: Pin Connect & ISubRenderConsumer2 Handshake"
              << " (connects=" << pMockConsumer->ConnectCount() << ")\n";
    if (chk1) ++passCount;

    // Check 2: Initial 1.0x Render produces non-empty ARIB caption bitmap
    // Keep graph Paused (back-pressured) so CaptureSink does not race to EOF past the 60s retention window
    bool gotBitmap1x = false;
    int64_t bitmapPtsMs = -1;
    int64_t nonZeroAlpha1x = 0;
    if (pMockConsumer->Provider())
    {
        for (int ms = 0; ms <= 8000; ms += 250)
        {
            REFERENCE_TIME t = static_cast<REFERENCE_TIME>(ms) * 10000;
            pMockConsumer->Provider()->RequestFrame(t, t + 166667, nullptr);
            if (pMockConsumer->LastBitmapCount() > 0 && pMockConsumer->LastNonZeroAlpha() > 0)
            {
                gotBitmap1x = true;
                bitmapPtsMs = ms;
                nonZeroAlpha1x = pMockConsumer->LastNonZeroAlpha();
                break;
            }
        }
    }
    std::cout << "  [" << (gotBitmap1x ? "PASS" : "FAIL") << "] Check 2: Initial 1.0x ARIB Render"
              << " (firstBitmapAt=" << bitmapPtsMs << "ms, nonZeroAlphaPx=" << nonZeroAlpha1x << ")\n";
    if (gotBitmap1x) ++passCount;

    // Check 3: Seek 25% -> Clear() called & relative-time sync renders caption
    LONGLONG dur = 0;
    if (pMS) pMS->GetDuration(&dur);
    LONGLONG seekTarget = dur / 4;
    int clearBefore = pMockConsumer->ClearCount();
    if (pMS) pMS->SetPositions(&seekTarget, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning);
    Sleep(150);
    int clearAfter = pMockConsumer->ClearCount();
    bool seekRendered = false;
    int64_t seekBitmapRelMs = -1;
    if (pMockConsumer->Provider())
    {
        // Query using EVR-CP convention: start = segStart + rel
        for (int relMs = 0; relMs <= 12000; relMs += 250)
        {
            REFERENCE_TIME t = seekTarget + static_cast<REFERENCE_TIME>(relMs) * 10000;
            pMockConsumer->Provider()->RequestFrame(t, t + 166667, nullptr);
            if (pMockConsumer->LastBitmapCount() > 0 && pMockConsumer->LastNonZeroAlpha() > 0)
            {
                seekRendered = true;
                seekBitmapRelMs = relMs;
                break;
            }
        }
    }
    bool chk3 = (clearAfter > clearBefore) && seekRendered;
    std::cout << "  [" << (chk3 ? "PASS" : "FAIL") << "] Check 3: Seek 25% Clear & Timing Sync"
              << " (clearDelta=" << (clearAfter - clearBefore)
              << ", firstBitmapRel=" << seekBitmapRelMs << "ms)\n";
    if (chk3) ++passCount;

    // Check 4: SetRate 1.5x (MPC-BE Stop -> SetPositions -> SetRate -> Pause)
    if (pMC) pMC->Stop();
    LONGLONG ratePos = dur / 4;
    if (pMS)
    {
        pMS->SetPositions(&ratePos, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning);
        pMS->SetRate(1.5);
    }
    if (pMC)
    {
        pMC->Pause();
    }
    Sleep(150);
    bool rateRendered = false;
    int64_t rateBitmapRelMs = -1;
    if (pMockConsumer->Provider())
    {
        for (int relMs = 0; relMs <= 10000; relMs += 200)
        {
            REFERENCE_TIME t = ratePos + static_cast<REFERENCE_TIME>(relMs) * 10000;
            pMockConsumer->Provider()->RequestFrame(t, t + 166667, nullptr);
            if (pMockConsumer->LastBitmapCount() > 0 && pMockConsumer->LastNonZeroAlpha() > 0)
            {
                rateRendered = true;
                rateBitmapRelMs = relMs;
                break;
            }
        }
    }
    bool chk4 = (pMockConsumer->ConnectCount() >= 2) && rateRendered;
    std::cout << "  [" << (chk4 ? "PASS" : "FAIL") << "] Check 4: SetRate 1.5x Reconnect & Render"
              << " (connects=" << pMockConsumer->ConnectCount()
              << ", firstBitmapRel=" << rateBitmapRelMs << "ms)\n";
    if (chk4) ++passCount;

    if (pMC) pMC->Stop();
    if (pMC) pMC->Release();
    if (pMS) pMS->Release();
    pGraph->RemoveFilter(pCaptionRenderer);
    pGraph->RemoveFilter(pSplitter);
    pGraph->RemoveFilter(pMockConsumer);
    for (auto* pSink : sinks)
    {
        pGraph->RemoveFilter(pSink);
        pSink->Release();
    }
    pMockConsumer->Release();
    pGraph->Release();

    std::cout << "\n==================== CAPTION TEST SUMMARY ====================\n";
    std::cout << "  Passed: " << passCount << "/" << totalChecks << "\n";
    return (passCount == totalChecks) ? 0 : 1;
}

int wmain(int argc, wchar_t** argv)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    std::wstring tsFile;
    std::wstring axPath = L"x64\\Release\\AribTsSplitter.ax";
    std::wstring captionAxPath = L"x64\\Release\\AribCaptionRenderer.ax";
    std::string mode = "sink";
    std::vector<double> rates = { 1.0, 0.5, 1.5, 2.0 };
    double runSeconds = 2.0;
    int dumpCount = 8;

    for (int i = 1; i < argc; ++i)
    {
        std::wstring warg = argv[i];
        std::string arg = WideToUtf8(warg);
        if (arg == "--list-filters")
        {
            ListRegisteredFilters();
            CoUninitialize();
            return 0;
        }
        else if (arg == "--ax" && i + 1 < argc) axPath = argv[++i];
        else if (arg == "--caption-ax" && i + 1 < argc) captionAxPath = argv[++i];
        else if (arg == "--mode" && i + 1 < argc) mode = WideToUtf8(argv[++i]);
        else if (arg == "--rates" && i + 1 < argc) rates = ParseRates(WideToUtf8(argv[++i]));
        else if (arg == "--seconds" && i + 1 < argc) runSeconds = std::stod(WideToUtf8(argv[++i]));
        else if (arg == "--dump" && i + 1 < argc) dumpCount = std::stoi(WideToUtf8(argv[++i]));
        else if (!warg.empty() && warg[0] != L'-') tsFile = warg;
    }

    if (tsFile.empty())
    {
        std::cout << "Usage: DsTestHarness.exe <ts_file> [--ax path] [--caption-ax path] [--mode sink|caption|compare|graph] [--rates 1.0,0.5,1.5,2.0] [--dump 8]\n";
        std::cout << "       DsTestHarness.exe --list-filters\n";
        CoUninitialize();
        return 1;
    }

    // Resolve full path for TS and AX
    wchar_t fullTs[MAX_PATH] = {};
    GetFullPathNameW(tsFile.c_str(), MAX_PATH, fullTs, nullptr);
    wchar_t fullAx[MAX_PATH] = {};
    GetFullPathNameW(axPath.c_str(), MAX_PATH, fullAx, nullptr);

    LoadedFilter arib;
    HRESULT hr = LoadFilterFromDll(fullAx, CLSID_AribTsSource, arib);
    if (FAILED(hr))
    {
        CoUninitialize();
        return 2;
    }

    int rc = 0;
    if (mode == "sink" || mode == "compare")
    {
        rc = RunSinkTestSuite("AribTsSplitter.ax", arib.pFilter, fullTs, rates, dumpCount);
    }
    else if (mode == "decode")
    {
        rc = RunDecodedCompareTest("AribTsSplitter.ax", arib.pFilter, fullTs, rates, dumpCount);
    }
    else if (mode == "graph")
    {
        rc = RunRealGraphTest(arib.pFilter, fullTs, rates, runSeconds);
    }
    else if (mode == "caption")
    {
        wchar_t fullCapAx[MAX_PATH] = {};
        GetFullPathNameW(captionAxPath.c_str(), MAX_PATH, fullCapAx, nullptr);
        LoadedFilter cap;
        HRESULT hrCap = LoadFilterFromDll(fullCapAx, CLSID_AribCaptionRenderer, cap);
        if (FAILED(hrCap))
        {
            rc = 2;
        }
        else
        {
            rc = RunCaptionIntegrationTest(arib.pFilter, cap.pFilter, fullTs);
            cap.Release();
        }
    }
    arib.Release();

    if (mode == "graph")
    {
        IBaseFilter* pRef = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_LavSplitterSource, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_IBaseFilter, reinterpret_cast<void**>(&pRef))) && pRef)
        {
            std::cout << "\n[Reference: LAV Splitter Source]\n";
            RunRealGraphTest(pRef, fullTs, rates, runSeconds);
            pRef->Release();
        }
    }

    if (mode == "compare" || mode == "decode")
    {
        // Try registered LAV Splitter Source and MPC MPEG Source
        const struct { const char* name; CLSID clsid; } refs[] = {
            { "LAV Splitter Source", CLSID_LavSplitterSource },
            { "MPC MPEG Source", CLSID_MpcMpegSource },
        };
        for (const auto& ref : refs)
        {
            IBaseFilter* pRef = nullptr;
            if (SUCCEEDED(CoCreateInstance(ref.clsid, nullptr, CLSCTX_INPROC_SERVER,
                                           IID_IBaseFilter, reinterpret_cast<void**>(&pRef))) && pRef)
            {
                if (mode == "decode")
                    RunDecodedCompareTest(ref.name, pRef, fullTs, rates, dumpCount);
                else
                    RunSinkTestSuite(ref.name, pRef, fullTs, rates, dumpCount);
                pRef->Release();
            }
            else
            {
                std::cout << "\n[INFO] Reference splitter not registered: " << ref.name << "\n";
            }
        }
    }

    CoUninitialize();
    return rc;
}
