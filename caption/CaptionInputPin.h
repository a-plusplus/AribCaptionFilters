#pragma once
// CaptionInputPin.h
// AribCaptionRenderer の字幕入力ピン。
// MEDIATYPE_Subtitle / MEDIASUBTYPE_ARIB_CAPTION_PES を受理し、
// 受信サンプル・NewSegment・Flush を CAribCaptionRenderer へ通知する。

#include <streams.h>
#include "AribCaptionType.h"

class CAribCaptionRenderer;

class CCaptionInputPin : public CBaseInputPin
{
public:
    CCaptionInputPin(CAribCaptionRenderer* pFilter, CCritSec* pLock, HRESULT* phr);
    ~CCaptionInputPin() override = default;

    // CBasePin
    HRESULT CheckMediaType(const CMediaType* pmt) override;
    HRESULT SetMediaType(const CMediaType* pmt) override;
    HRESULT CompleteConnect(IPin* pReceivePin) override;
    HRESULT BreakConnect() override;

    // CBaseInputPin / IMemInputPin
    STDMETHODIMP Receive(IMediaSample* pSample) override;
    STDMETHODIMP NewSegment(REFERENCE_TIME tStart, REFERENCE_TIME tStop, double dRate) override;
    STDMETHODIMP BeginFlush() override;
    STDMETHODIMP EndFlush() override;
    STDMETHODIMP EndOfStream() override;

private:
    CAribCaptionRenderer* m_pRenderer = nullptr;
    ARIB_CAPTION_FORMAT m_format = {};
    bool m_hasFormat = false;
};
