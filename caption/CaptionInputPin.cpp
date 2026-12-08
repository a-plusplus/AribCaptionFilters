// CaptionInputPin.cpp
#include "CaptionInputPin.h"
#include "AribCaptionRenderer.h"
#include "CaptionLog.h"
#include <cstring>

CCaptionInputPin::CCaptionInputPin(CAribCaptionRenderer* pFilter, CCritSec* pLock, HRESULT* phr)
    : CBaseInputPin(NAME("CaptionInputPin"), pFilter, pLock, phr, L"Caption")
    , m_pRenderer(pFilter)
{
    ZeroMemory(&m_format, sizeof(m_format));
}

HRESULT CCaptionInputPin::CheckMediaType(const CMediaType* pmt)
{
    CheckPointer(pmt, E_POINTER);
    if (pmt->majortype == kMediaTypeSubtitle &&
        pmt->subtype == MEDIASUBTYPE_ARIB_CAPTION_PES)
    {
        return S_OK;
    }
    return VFW_E_TYPE_NOT_ACCEPTED;
}

HRESULT CCaptionInputPin::SetMediaType(const CMediaType* pmt)
{
    HRESULT hr = CBaseInputPin::SetMediaType(pmt);
    if (FAILED(hr))
    {
        return hr;
    }

    m_hasFormat = false;
    ZeroMemory(&m_format, sizeof(m_format));
    if (pmt->pbFormat != nullptr && pmt->cbFormat >= sizeof(ARIB_CAPTION_FORMAT))
    {
        memcpy(&m_format, pmt->pbFormat, sizeof(ARIB_CAPTION_FORMAT));
        m_hasFormat = true;
        char lang[5] = {};
        memcpy(lang, m_format.szLanguage, 4);
        CaptionLog("SetMediaType: profile=%lu, program=%lu, pid=0x%04lX, tag=0x%02lX, lang=%s",
                   m_format.dwProfile, m_format.dwProgramNumber,
                   m_format.dwCaptionPid, m_format.dwComponentTag, lang);
    }
    else
    {
        CaptionLog("SetMediaType: accepted without ARIB_CAPTION_FORMAT (cbFormat=%lu)", pmt->cbFormat);
    }

    if (m_pRenderer != nullptr)
    {
        m_pRenderer->OnFormatChanged(m_format, m_hasFormat);
    }
    return S_OK;
}

HRESULT CCaptionInputPin::CompleteConnect(IPin* pReceivePin)
{
    HRESULT hr = CBaseInputPin::CompleteConnect(pReceivePin);
    if (SUCCEEDED(hr))
    {
        CaptionLog("CaptionInputPin::CompleteConnect OK");
        if (m_pRenderer != nullptr)
        {
            m_pRenderer->OnPinConnected();
        }
    }
    return hr;
}

HRESULT CCaptionInputPin::BreakConnect()
{
    CaptionLog("CaptionInputPin::BreakConnect");
    return CBaseInputPin::BreakConnect();
}

STDMETHODIMP CCaptionInputPin::Receive(IMediaSample* pSample)
{
    CheckPointer(pSample, E_POINTER);
    HRESULT hr = CBaseInputPin::Receive(pSample);
    if (hr != S_OK)
    {
        return hr;
    }

    BYTE* pBuf = nullptr;
    hr = pSample->GetPointer(&pBuf);
    if (FAILED(hr) || pBuf == nullptr)
    {
        return hr;
    }
    const long cbData = pSample->GetActualDataLength();

    REFERENCE_TIME rtStart = 0;
    REFERENCE_TIME rtStop = 0;
    const HRESULT hrTime = pSample->GetTime(&rtStart, &rtStop);
    const bool hasTime = SUCCEEDED(hrTime);

    if (m_pRenderer != nullptr && cbData > 0)
    {
        m_pRenderer->OnCaptionSample(pBuf, static_cast<size_t>(cbData), rtStart, rtStop, hasTime);
    }
    return S_OK;
}

STDMETHODIMP CCaptionInputPin::NewSegment(REFERENCE_TIME tStart, REFERENCE_TIME tStop, double dRate)
{
    HRESULT hr = CBaseInputPin::NewSegment(tStart, tStop, dRate);
    CaptionLog("NewSegment: tStart=%lld ms, tStop=%lld ms, rate=%.3f",
               static_cast<long long>(tStart / 10000),
               static_cast<long long>(tStop / 10000),
               dRate);
    if (m_pRenderer != nullptr)
    {
        m_pRenderer->OnNewSegment(tStart, tStop, dRate);
    }
    return hr;
}

STDMETHODIMP CCaptionInputPin::BeginFlush()
{
    CaptionLog("BeginFlush");
    HRESULT hr = CBaseInputPin::BeginFlush();
    if (m_pRenderer != nullptr)
    {
        m_pRenderer->OnBeginFlush();
    }
    return hr;
}

STDMETHODIMP CCaptionInputPin::EndFlush()
{
    CaptionLog("EndFlush");
    HRESULT hr = CBaseInputPin::EndFlush();
    if (m_pRenderer != nullptr)
    {
        m_pRenderer->OnEndFlush();
    }
    return hr;
}

STDMETHODIMP CCaptionInputPin::EndOfStream()
{
    CaptionLog("EndOfStream");
    return CBaseInputPin::EndOfStream();
}
