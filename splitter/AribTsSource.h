#pragma once
// AribTsSource.h
// 自作 TS ソース＋スプリッタフィルタ本体（DESIGN_PHASE1A_SPLITTER.md §2）。
// 単一フィルタ方式: ファイルを自前で読み、PAT/PMT で番組を選んで
// 映像 / 音声 / 字幕の 3 ピンを出す。
//
// M1 の範囲:
//   - IFileSourceFilter::Load で PAT/PMT 解析と番組選択、
//     メディアタイプの確定までを行う
//   - Demux スレッドで PES を再組立して各ピンへ流す
//   - IMediaSeeking は Duration / CurrentPosition に加え、M4 で
//     SetPositions の比例シークを実装（目標時刻→バイト位置換算→
//     Demux スレッド再開。精度は GOP 単位で粗い）

#include <streams.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "TsDemux.h"
#include "PesAssembler.h"
#include "MediaTypes.h"
#include "SourceOutPin.h"

// {56FE7E8C-090D-433B-BA71-79A0EFA22D6A}
extern const GUID CLSID_AribTsSource;

class CAribTsSource : public CBaseFilter, public IFileSourceFilter, public IMediaSeeking, public IAMStreamSelect
{
public:
    DECLARE_IUNKNOWN;
    static CUnknown* WINAPI CreateInstance(LPUNKNOWN pUnk, HRESULT* phr);
    CAribTsSource(LPUNKNOWN pUnk, HRESULT* phr);
    ~CAribTsSource() override;

    STDMETHODIMP NonDelegatingQueryInterface(REFIID riid, void** ppv) override;

    // CBaseFilter
    int GetPinCount() override;
    CBasePin* GetPin(int n) override;
    STDMETHODIMP Stop() override;
    STDMETHODIMP Pause() override;
    STDMETHODIMP Run(REFERENCE_TIME tStart) override;

    // IFileSourceFilter
    STDMETHODIMP Load(LPCOLESTR pszFileName, const AM_MEDIA_TYPE* pmt) override;
    STDMETHODIMP GetCurFile(LPOLESTR* ppszFileName, AM_MEDIA_TYPE* pmt) override;

    // IMediaSeeking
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

    // IAMStreamSelect
    STDMETHODIMP Count(DWORD* pcStreams) override;
    STDMETHODIMP Info(long lIndex, AM_MEDIA_TYPE** ppmt, DWORD* pdwFlags,
                      LCID* plcid, DWORD* pdwGroup, LPWSTR* ppszName,
                      IUnknown** ppObject, IUnknown** ppUnk) override;
    STDMETHODIMP Enable(long lIndex, DWORD dwFlags) override;

    // ピンから使う内部インタフェース
    CCritSec* GetLock() { return &m_Lock; }
    HRESULT GetPinMediaType(PinKind kind, int iPosition, CMediaType* pMediaType);
    HRESULT CheckPinMediaType(PinKind kind, const CMediaType* pMediaType);
    bool IsPrimarySeekPin(PinKind kind) const;
    void OnPinNewSegmentDelivered(PinKind kind);
    void UpdateDeliveredPosition(REFERENCE_TIME mediaPos);

private:
    HRESULT ProbeFile(const std::wstring& path);
    void EstimateDuration(const std::wstring& path, int64_t firstVideoPts);
    void StartDemuxThread();
    void StopDemuxThread();
    void DemuxThreadProc();
    void OnPes(PinKind kind, const PesPacket& pes,
               REFERENCE_TIME segmentOrigin, double rate,
               int64_t& masterPtsBase, int64_t& lastMasterPts,
               REFERENCE_TIME& currentStreamBase,
               int64_t pesFileOffset = -1);
    void RecordKeyframeOffset(REFERENCE_TIME mediaPos, int64_t fileOffset);
    bool FindNearestKeyframeOffset(REFERENCE_TIME target, int64_t& outOffset,
                                   REFERENCE_TIME& outMatchedPos) const;
    bool PtsToMediaPos(int64_t pts90k, REFERENCE_TIME& outPos) const;
    bool BinarySearchOffsetByPts(REFERENCE_TIME target, int64_t& outOffset,
                                 REFERENCE_TIME& outFoundPos) const;
    void NotifyComplete();

    CCritSec m_Lock;
    CSourceOutPin* m_pins[3] = { nullptr, nullptr, nullptr };

    std::wstring m_fileName;
    bool m_loaded = false;
    TsSelection m_selection;
    std::vector<CMediaType> m_videoTypes;
    std::vector<CMediaType> m_audioTypes;
    std::vector<CMediaType> m_captionTypes;
    VideoFormatInfo m_videoFormat;
    AudioFormatInfo m_audioFormat;
    REFERENCE_TIME m_duration = 0;
    bool m_ptsDurationValid = false;

    std::atomic<int64_t> m_basePts90k { -1 };       // 最初の映像 PTS（正規化の基準）
    std::atomic<REFERENCE_TIME> m_currentPosition { 0 };
    std::atomic<REFERENCE_TIME> m_seekTarget { 0 }; // 直近のシーク目標（Preroll判定用）
    std::atomic<int64_t> m_currentOffset { 0 };     // 現在の Demux 読み出しバイト位置
    std::atomic<int64_t> m_nextStartOffset { -1 };  // 次回 Demux 開始時のバイト位置（-1=前回位置から継続、>=0=シーク）
    std::atomic<REFERENCE_TIME> m_pendingSegmentStart { -1 }; // NewSegment 通知待ちのセグメント開始時刻（-1=なし。Demux スレッドが開始時に消費）
    std::atomic<double> m_rate { 1.0 };             // 再生速度（0.125 〜 8.0）
    std::atomic<bool> m_captionEnabled { true };    // IAMStreamSelect による字幕トラック有効/無効
    int64_t m_fileSizeBytes = 0;                    // Load 時に記録（シークの比例換算用）
    int m_packetSize = 188;                         // 同上（パケット境界への整列用）
    REFERENCE_TIME m_lastStart[3] = { 0, 0, 0 };    // Demux スレッドだけが触る
    int64_t m_sentCount[3] = { 0, 0, 0 };           // ピンへ送ったサンプル数（M3 検証用）
    int m_captionLogged = 0;                        // 字幕サンプルの先頭ダンプ回数

    // 速度変更・微調整シーク時の VBR 比例誤差＆巻き戻り防止用キーフレーム履歴
    struct KeyframeEntry
    {
        REFERENCE_TIME mediaPos = 0;
        int64_t fileOffset = 0;
    };
    mutable std::mutex m_kfHistoryMutex;
    std::vector<KeyframeEntry> m_kfHistory;

    std::thread m_demuxThread;
    std::atomic<bool> m_demuxStop { false };

    // Pause() 時の Preroll 同期: 最初の映像・音声サンプルが投入されるまで
    // Pause() の完了を待つことで、データ未着のまま Run() が走る競合を防ぐ。
    std::mutex m_prerollMutex;
    std::condition_variable m_prerollCv;
    bool m_prerollReady = false;
    bool m_prerollHasVideo = false;
    bool m_prerollHasAudio = false;
    bool m_prerollSegVideo = false;
    bool m_prerollSegAudio = false;
};
