#pragma once
// SourceOutPin.h
// 出力ピン。Demux スレッドから PES ペイロードを受け取る簡易キューを持ち、
// ピンごとの送出スレッドが IMediaSample 化して Deliver する。
// キューが上限に達したら PushData 側が待つ（＝簡易の背圧）。

#include <streams.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

class CAribTsSource;

enum class PinKind
{
    Video = 0,
    Audio = 1,
    Caption = 2,
};

class CSourceOutPin : public CBaseOutputPin, public IMediaSeeking
{
public:
    DECLARE_IUNKNOWN;
    CSourceOutPin(CAribTsSource* pFilter, HRESULT* phr, PinKind kind, LPCWSTR pName);
    ~CSourceOutPin();

    STDMETHODIMP NonDelegatingQueryInterface(REFIID riid, void** ppv) override;

    // CBaseOutputPin
    HRESULT GetMediaType(int iPosition, CMediaType* pMediaType) override;
    HRESULT CheckMediaType(const CMediaType* pmt) override;
    HRESULT DecideBufferSize(IMemAllocator* pAlloc, ALLOCATOR_PROPERTIES* pRequest) override;
    HRESULT Active() override;
    HRESULT Inactive() override;

    // IMediaSeeking（下流の MPC Audio Renderer / Audio Switcher 等から参照される。
    // SetPositions / SetRate は主ピンのみ実行し、副ピンは S_OK で重複実行を防ぐ）
    STDMETHODIMP GetCapabilities(DWORD* pCapabilities) override;
    STDMETHODIMP CheckCapabilities(DWORD* pCapabilities) override;
    STDMETHODIMP IsFormatSupported(const GUID* pFormat) override;
    STDMETHODIMP QueryPreferredFormat(GUID* pFormat) override;
    STDMETHODIMP GetTimeFormat(GUID* pFormat) override;
    STDMETHODIMP IsUsingTimeFormat(const GUID* pFormat) override;
    STDMETHODIMP SetTimeFormat(const GUID* pFormat) override;
    STDMETHODIMP GetDuration(LONGLONG* pDuration) override;
    STDMETHODIMP GetStopPosition(LONGLONG* pStop) override;
    STDMETHODIMP GetCurrentPosition(LONGLONG* pCurrent) override;
    STDMETHODIMP ConvertTimeFormat(LONGLONG* pTarget, const GUID* pTargetFormat,
                                   LONGLONG source, const GUID* pSourceFormat) override;
    STDMETHODIMP SetPositions(LONGLONG* pCurrent, DWORD dwCurrentFlags,
                              LONGLONG* pStop, DWORD dwStopFlags) override;
    STDMETHODIMP GetPositions(LONGLONG* pCurrent, LONGLONG* pStop) override;
    STDMETHODIMP GetAvailable(LONGLONG* pEarliest, LONGLONG* pLatest) override;
    STDMETHODIMP SetRate(double dRate) override;
    STDMETHODIMP GetRate(double* pdRate) override;
    STDMETHODIMP GetPreroll(LONGLONG* pllPreroll) override;

    PinKind Kind() const { return m_kind; }

    // Demux スレッドから呼ぶ。未接続なら捨てる。キュー満杯なら待つ。
    void PushData(const BYTE* data, size_t length,
                  REFERENCE_TIME start, REFERENCE_TIME stop, bool syncPoint,
                  bool preroll = false, REFERENCE_TIME mediaPos = -1);
    // 全データを送り終えた後に EOS を通知させる。
    void NotifyEndOfStream();
    // フィルタ Stop 時: キュー受け付けを止めて待っているスレッドを起こす。
    // 溜まっているデータは送らずに捨て、配信側も静かに破棄モードへ入る。
    void AbortQueue();
    // シーク時: 溜まっているデータを捨て、受け付けを再開する。
    // 次に送るサンプルには不連続フラグを立てる。
    void FlushQueue();
    // シーク時: 接続先ピンへ NewSegment を送り、新しいセグメントの開始を
    // 通知する。未接続なら何もしない。
    HRESULT SendNewSegment(REFERENCE_TIME start, REFERENCE_TIME stop, double rate);
    // シーク時: 接続先ピンへ BeginFlush / EndFlush を送る。下流で詰まった
    // Deliver をほどき、フラッシュ状態を閉じるためのもの。未接続なら何もしない。
    void SendBeginFlush();
    void SendEndFlush();

private:
    struct QueuedItem
    {
        std::vector<BYTE> data;
        REFERENCE_TIME start = 0;
        REFERENCE_TIME stop = 0;
        REFERENCE_TIME mediaPos = -1;
        double rate = 1.0;
        bool syncPoint = false;
        bool discontinuity = false;
        bool preroll = false;
        bool newSegment = false;
        bool eos = false;
    };

    void DeliveryThreadProc();
    void DeliverData(const QueuedItem& item);

    CAribTsSource* m_pSource;
    PinKind m_kind;

    long m_bufferSize = 0;   // DecideBufferSize で要求する 1 サンプルのサイズ
    long m_bufferCount = 0;  // 同 バッファ数
    size_t m_maxQueueItems = 0;

    std::mutex m_queueMutex;
    std::condition_variable m_queueCv;
    std::deque<QueuedItem> m_queue;
    bool m_accepting = false;  // Active の間だけ true
    bool m_threadStop = false;
    bool m_discontinuityNext = false; // 次に送るサンプルへ不連続フラグ（m_queueMutex で保護）
    std::thread m_thread;

    // 停止処理中フラグ。立っている間、配信側は失敗をログに出さず静かに捨てる。
    std::atomic<bool> m_queueAborted { false };
    // GetDeliveryBuffer 失敗ログの回数制限（Active ごとにリセット）。
    std::atomic<int> m_deliveryErrorLogs { 0 };
};
