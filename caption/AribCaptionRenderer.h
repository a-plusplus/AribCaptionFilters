#pragma once
// AribCaptionRenderer.h
// ARIB 字幕レンダラフィルタ本体 (M0: SubRenderIntf 非破壊オーバーレイ実証)。
// 1 入力ピン (CCaptionInputPin) を持ち、グラフ内のビデオレンダラから
// ISubRenderConsumer / ISubRenderConsumer2 を検出して字幕ビットマップを渡す。

#include <streams.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include "AribCaptionType.h"
#include "SubRenderIntf.h"
#include "CaptionInputPin.h"
#include "AribDecoder.h"

// {8C6A2E41-9F3B-4D72-B815-3E4C9A17D502}
extern const GUID CLSID_AribCaptionRenderer;

class CAribCaptionRenderer : public CBaseFilter, public ISubRenderProvider, public IAMStreamSelect
{
public:
    DECLARE_IUNKNOWN;
    static CUnknown* WINAPI CreateInstance(LPUNKNOWN pUnk, HRESULT* phr);
    CAribCaptionRenderer(LPUNKNOWN pUnk, HRESULT* phr);
    ~CAribCaptionRenderer() override;

    STDMETHODIMP NonDelegatingQueryInterface(REFIID riid, void** ppv) override;

    // CBaseFilter
    int GetPinCount() override;
    CBasePin* GetPin(int n) override;
    STDMETHODIMP JoinFilterGraph(IFilterGraph* pGraph, LPCWSTR pName) override;
    STDMETHODIMP Stop() override;
    STDMETHODIMP Pause() override;
    STDMETHODIMP Run(REFERENCE_TIME tStart) override;

    // ISubRenderOptions (ISubRenderProvider の基底)
    STDMETHODIMP GetBool(LPCSTR field, bool* value) override;
    STDMETHODIMP GetInt(LPCSTR field, int* value) override;
    STDMETHODIMP GetSize(LPCSTR field, SIZE* value) override;
    STDMETHODIMP GetRect(LPCSTR field, RECT* value) override;
    STDMETHODIMP GetUlonglong(LPCSTR field, ULONGLONG* value) override;
    STDMETHODIMP GetDouble(LPCSTR field, double* value) override;
    STDMETHODIMP GetString(LPCSTR field, LPWSTR* value, int* chars) override;
    STDMETHODIMP GetBin(LPCSTR field, LPVOID* value, int* size) override;

    STDMETHODIMP SetBool(LPCSTR field, bool value) override;
    STDMETHODIMP SetInt(LPCSTR field, int value) override;
    STDMETHODIMP SetSize(LPCSTR field, SIZE value) override;
    STDMETHODIMP SetRect(LPCSTR field, RECT value) override;
    STDMETHODIMP SetUlonglong(LPCSTR field, ULONGLONG value) override;
    STDMETHODIMP SetDouble(LPCSTR field, double value) override;
    STDMETHODIMP SetString(LPCSTR field, LPWSTR value, int chars) override;
    STDMETHODIMP SetBin(LPCSTR field, LPVOID value, int size) override;

    // ISubRenderProvider
    STDMETHODIMP RequestFrame(REFERENCE_TIME start, REFERENCE_TIME stop, LPVOID context) override;
    STDMETHODIMP Disconnect() override;

    // IAMStreamSelect（標準 DirectShow 字幕表示 ON/OFF 切替）
    STDMETHODIMP Count(DWORD* pcStreams) override;
    STDMETHODIMP Info(long lIndex, AM_MEDIA_TYPE** ppmt, DWORD* pdwFlags,
                      LCID* plcid, DWORD* pdwGroup, LPWSTR* ppszName,
                      IUnknown** ppObject, IUnknown** ppUnk) override;
    STDMETHODIMP Enable(long lIndex, DWORD dwFlags) override;

    // CCaptionInputPin からのコールバック
    void OnFormatChanged(const ARIB_CAPTION_FORMAT& fmt, bool hasFormat);
    void OnPinConnected();
    void OnCaptionSample(const BYTE* data, size_t length,
                         REFERENCE_TIME rtStart, REFERENCE_TIME rtStop, bool hasTime);
    void OnNewSegment(REFERENCE_TIME tStart, REFERENCE_TIME tStop, double dRate);
    void OnBeginFlush();
    void OnEndFlush();

private:
    void DiscoverAndConnectConsumer();
    void DisconnectConsumer(bool notifyConsumer);
    void LogConsumerOptions(ISubRenderConsumer* consumer);

    CCritSec m_Lock;
    CCaptionInputPin* m_inputPin = nullptr;

    // Consumer 接続管理（m_Lock とは独立させてデッドロックを防ぐ）
    std::mutex m_consumerMutex;
    ISubRenderConsumer* m_consumer = nullptr;
    ISubRenderConsumer2* m_consumer2 = nullptr;

    // 受信状態・診断カウンタ
    std::mutex m_stateMutex;
    ARIB_CAPTION_FORMAT m_format = {};
    bool m_hasFormat = false;
    bool m_combineBitmaps = true;
    REFERENCE_TIME m_segStart = 0;
    REFERENCE_TIME m_segStop = 0;
    double m_rate = 1.0;
    int64_t m_receivedSamples = 0;
    REFERENCE_TIME m_lastSampleStart = -1;
    std::atomic<int64_t> m_requestCount { 0 };
    std::atomic<bool> m_renderEnabled { true };

    CAribDecoder m_decoder;
};
