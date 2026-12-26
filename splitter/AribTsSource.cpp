// AribTsSource.cpp
#include "AribTsSource.h"
#include "PesAssembler.h"
#include "Log.h"
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>

// {56FE7E8C-090D-433B-BA71-79A0EFA22D6A}
const GUID CLSID_AribTsSource =
    { 0x56fe7e8c, 0x090d, 0x433b, { 0xBA, 0x71, 0x79, 0xA0, 0xEF, 0xA2, 0x2D, 0x6A } };

namespace
{
    // 映像 PES が同期ポイント（キーフレーム先頭）かどうかを判定する。
    // MPEG-2 (0x02): シーケンスヘッダ (0xB3) または I ピクチャ
    // HEVC   (0x24): VPS (32) / SPS (33) または IRAP NAL (16..21: BLA/IDR/CRA)
    bool IsVideoSyncPoint(const std::vector<BYTE>& payload, BYTE streamType)
    {
        if (streamType == 0x24)
        {
            for (size_t i = 0; i + 4 <= payload.size(); ++i)
            {
                if (payload[i] != 0x00 || payload[i + 1] != 0x00 || payload[i + 2] != 0x01)
                {
                    continue;
                }
                const BYTE nalType = static_cast<BYTE>((payload[i + 3] >> 1) & 0x3F);
                if (nalType == 32 || nalType == 33 || (nalType >= 16 && nalType <= 21))
                {
                    return true;
                }
                i += 3;
            }
            return false;
        }

        for (size_t i = 0; i + 4 <= payload.size(); ++i)
        {
            if (payload[i] != 0x00 || payload[i + 1] != 0x00 || payload[i + 2] != 0x01)
            {
                continue;
            }
            const BYTE code = payload[i + 3];
            if (code == 0xB3)
            {
                return true; // シーケンスヘッダ
            }
            if (code == 0x00)
            {
                // ピクチャヘッダ: temporal_reference(10bit) の次が
                // picture_coding_type(3bit)。1 = I ピクチャ。
                if (i + 6 <= payload.size())
                {
                    const int codingType = (payload[i + 5] >> 3) & 0x07;
                    return codingType == 1;
                }
                return false;
            }
            // それ以外の開始コードは読み飛ばしてよい（次の候補も大抵すぐ来る）。
            i += 3;
        }
        return false;
    }

    // 音声 PES が ADTS フレーム境界に整列していない放送波に対応するため、
    // バイト列から 2 連続同期チェック付きで完全な ADTS フレーム（0xFF 0xFx 始まり）を
    // 切り出すフレーマ。既に整列済みの PES はゼロコピーの高速パスでそのまま通す。
    class CAdtsFramer
    {
    public:
        void Reset()
        {
            m_buf.clear();
            m_ptsMarks.clear();
            m_lastPts = -1;
            m_hasSynced = false;
        }

        template <typename Callback>
        void Feed(const std::vector<BYTE>& payload, int64_t rawPts, int sampleRate, Callback&& cb)
        {
            if (payload.empty())
            {
                return;
            }
            const int sr = (sampleRate > 0) ? sampleRate : 48000;
            const int64_t ticksPerFrame = (1024LL * 90000) / sr; // 48kHz = 1920 ticks (21.33ms)

            // 高速パス: バッファ空 & 先頭からちょうど 1 ADTS フレームに一致（地上波の標準ケース）
            AudioFormatInfo hdr;
            if (m_buf.empty() && ParseAdtsHeader(payload.data(), payload.size(), hdr) &&
                static_cast<size_t>(hdr.firstFrameLength) == payload.size())
            {
                m_hasSynced = true;
                m_lastPts = rawPts;
                cb(payload.data(), payload.size(), rawPts);
                return;
            }

            const size_t baseOff = m_buf.size();
            m_buf.insert(m_buf.end(), payload.begin(), payload.end());
            if (rawPts >= 0)
            {
                m_ptsMarks.push_back({ baseOff, rawPts });
            }

            // 壊れたデータが続いた場合の肥大化防止
            if (m_buf.size() > 64 * 1024)
            {
                EraseFront(m_buf.size() - 8192);
            }

            while (m_buf.size() >= 7)
            {
                size_t syncPos = 0;
                bool found = false;
                AudioFormatInfo info;

                for (; syncPos + 7 <= m_buf.size(); ++syncPos)
                {
                    if (!ParseAdtsHeader(m_buf.data() + syncPos, m_buf.size() - syncPos, info))
                    {
                        continue;
                    }
                    const size_t flen = static_cast<size_t>(info.firstFrameLength);
                    if (syncPos + flen > m_buf.size())
                    {
                        // フレーム全体がまだ届いていない: 先頭のゴミだけ捨てて次 PES を待つ
                        if (syncPos > 0)
                        {
                            EraseFront(syncPos);
                        }
                        return;
                    }
                    // 次フレーム先頭も確認できる場合は 2 連続同期チェック（偽同期を弾く）
                    if (syncPos + flen + 2 <= m_buf.size())
                    {
                        const BYTE b0 = m_buf[syncPos + flen];
                        const BYTE b1 = m_buf[syncPos + flen + 1];
                        if (b0 != 0xFF || (b1 & 0xF6) != 0xF0)
                        {
                            continue; // 偽同期: 1 バイト進めて再探索
                        }
                    }
                    else if (!m_hasSynced)
                    {
                        // 初回同期前は次フレーム先頭 2 バイトが届くまで待つ
                        if (syncPos > 0)
                        {
                            EraseFront(syncPos);
                        }
                        return;
                    }
                    found = true;
                    break;
                }

                if (!found)
                {
                    if (m_buf.size() > 6)
                    {
                        EraseFront(m_buf.size() - 6);
                    }
                    return;
                }

                if (syncPos > 0)
                {
                    EraseFront(syncPos);
                }

                const size_t flen = static_cast<size_t>(info.firstFrameLength);
                const int64_t framePts = PopPtsForFrame(ticksPerFrame);
                m_hasSynced = true;
                cb(m_buf.data(), flen, framePts);
                EraseFront(flen);
            }
        }

    private:
        struct PtsMark
        {
            size_t offset = 0;
            int64_t pts = -1;
        };

        void EraseFront(size_t n)
        {
            if (n == 0)
            {
                return;
            }
            if (n >= m_buf.size())
            {
                m_buf.clear();
            }
            else
            {
                m_buf.erase(m_buf.begin(), m_buf.begin() + static_cast<std::ptrdiff_t>(n));
            }

            // offset を前に詰める。0 に潰れたマークが複数あれば最新の 1 つだけ残す。
            for (auto& m : m_ptsMarks)
            {
                m.offset = (m.offset > n) ? (m.offset - n) : 0;
            }
            while (m_ptsMarks.size() >= 2 && m_ptsMarks[0].offset == 0 && m_ptsMarks[1].offset == 0)
            {
                m_ptsMarks.pop_front();
            }
        }

        int64_t PopPtsForFrame(int64_t ticksPerFrame)
        {
            if (!m_ptsMarks.empty() && m_ptsMarks.front().offset == 0)
            {
                m_lastPts = m_ptsMarks.front().pts;
                m_ptsMarks.pop_front();
                return m_lastPts;
            }
            if (m_lastPts >= 0)
            {
                m_lastPts = (m_lastPts + ticksPerFrame) & ((1LL << 33) - 1);
                return m_lastPts;
            }
            return -1;
        }

        std::vector<BYTE> m_buf;
        std::deque<PtsMark> m_ptsMarks;
        int64_t m_lastPts = -1;
        bool m_hasSynced = false;
    };
}

// ---------------------------------------------------------------------------
// 生成・破棄
// ---------------------------------------------------------------------------

CUnknown* WINAPI CAribTsSource::CreateInstance(LPUNKNOWN pUnk, HRESULT* phr)
{
    CAribTsSource* pFilter = new CAribTsSource(pUnk, phr);
    if (pFilter == nullptr && phr != nullptr)
    {
        *phr = E_OUTOFMEMORY;
    }
    return pFilter;
}

CAribTsSource::CAribTsSource(LPUNKNOWN pUnk, HRESULT* phr)
    : CBaseFilter(TEXT("Arib TS Splitter"), pUnk, &m_Lock, CLSID_AribTsSource)
{
    HRESULT hr = S_OK;
    m_pins[0] = new CSourceOutPin(this, &hr, PinKind::Video, L"Video");
    m_pins[1] = new CSourceOutPin(this, &hr, PinKind::Audio, L"Audio");
    m_pins[2] = new CSourceOutPin(this, &hr, PinKind::Caption, L"Caption");

    if (phr != nullptr)
    {
        if (m_pins[0] == nullptr || m_pins[1] == nullptr || m_pins[2] == nullptr)
        {
            *phr = E_OUTOFMEMORY;
        }
        else if (FAILED(hr))
        {
            *phr = hr;
        }
    }
}

CAribTsSource::~CAribTsSource()
{
    StopDemuxThread();
    for (auto*& pin : m_pins)
    {
        delete pin;
        pin = nullptr;
    }
}

STDMETHODIMP CAribTsSource::NonDelegatingQueryInterface(REFIID riid, void** ppv)
{
    CheckPointer(ppv, E_POINTER);
    if (riid == IID_IFileSourceFilter)
    {
        return GetInterface(static_cast<IFileSourceFilter*>(this), ppv);
    }
    if (riid == IID_IAMStreamSelect)
    {
        return GetInterface(static_cast<IAMStreamSelect*>(this), ppv);
    }
    // DirectShow マルチピンスプリッタの標準規約に従い、IMediaSeeking は
    // 出力ピン（CSourceOutPin）側からのみ公開する（フィルタ本体とピンの
    // 両方で公開すると、1 回のシークで SetPositions が 2 回呼ばれるため）。
    return CBaseFilter::NonDelegatingQueryInterface(riid, ppv);
}

// ---------------------------------------------------------------------------
// CBaseFilter
// ---------------------------------------------------------------------------

int CAribTsSource::GetPinCount()
{
    return 3;
}

CBasePin* CAribTsSource::GetPin(int n)
{
    if (n < 0 || n >= 3)
    {
        return nullptr;
    }
    return m_pins[n];
}

STDMETHODIMP CAribTsSource::Stop()
{
    AribLog("Filter: Stop() begin (state=%d)", static_cast<int>(m_State));
    m_demuxStop.store(true);
    for (auto* pin : m_pins)
    {
        if (pin != nullptr)
        {
            pin->AbortQueue();
        }
    }
    HRESULT hr = CBaseFilter::Stop();
    StopDemuxThread();
    if (m_nextStartOffset.load() < 0)
    {
        m_currentOffset.store(0);
        m_seekTarget.store(0);
        m_currentPosition.store(0);
    }
    AribLog("Filter: Stop() end (hr=0x%08lX)", static_cast<unsigned long>(hr));
    return hr;
}

STDMETHODIMP CAribTsSource::Pause()
{
    const bool fromStopped = (m_State == State_Stopped);
    AribLog("Filter: Pause() begin (state=%d)", static_cast<int>(m_State));
    HRESULT hr = CBaseFilter::Pause();
    if (SUCCEEDED(hr) && m_loaded)
    {
        if (fromStopped)
        {
            // LAV Splitter 等と同様に、Stopped -> Paused 遷移時の新セグメント開始前に
            // BeginFlush / EndFlush を送出して下流デコーダ・レンダラの内部状態を確実にリセットする。
            for (auto* pin : m_pins)
            {
                if (pin != nullptr)
                {
                    pin->SendBeginFlush();
                }
            }
            for (auto* pin : m_pins)
            {
                if (pin != nullptr)
                {
                    pin->SendEndFlush();
                }
            }
        }
        StartDemuxThread();
        if (fromStopped)
        {
            // 最初のキーフレーム検出〜NewSegment 送出・初期サンプル（映像・音声）投入まで最大 500ms 待機し、
            // データ未着のまま下流へ Run() が走るレースコンディションを防ぐ。
            std::unique_lock<std::mutex> lock(m_prerollMutex);
            const bool ready = m_prerollCv.wait_for(
                lock, std::chrono::milliseconds(500),
                [this] { return m_prerollReady || m_demuxStop.load(); });
            AribLog("Filter: Pause() preroll wait done (ready=%d)", ready ? 1 : 0);
        }
    }
    AribLog("Filter: Pause() end (hr=0x%08lX)", static_cast<unsigned long>(hr));
    return hr;
}

STDMETHODIMP CAribTsSource::Run(REFERENCE_TIME tStart)
{
    AribLog("Filter: Run(tStart=%lld ms) begin (state=%d)",
            static_cast<long long>(tStart / 10000), static_cast<int>(m_State));
    HRESULT hr = CBaseFilter::Run(tStart);
    if (SUCCEEDED(hr) && m_loaded)
    {
        StartDemuxThread();
    }
    AribLog("Filter: Run() end (hr=0x%08lX)", static_cast<unsigned long>(hr));
    return hr;
}

// ---------------------------------------------------------------------------
// ピン側メディアタイプ（Load で構築した一覧をそのまま返す）
// ---------------------------------------------------------------------------

HRESULT CAribTsSource::GetPinMediaType(PinKind kind, int iPosition, CMediaType* pMediaType)
{
    CheckPointer(pMediaType, E_POINTER);
    if (iPosition < 0)
    {
        return E_INVALIDARG;
    }
    const std::vector<CMediaType>* types = nullptr;
    switch (kind)
    {
    case PinKind::Video: types = &m_videoTypes; break;
    case PinKind::Audio: types = &m_audioTypes; break;
    case PinKind::Caption: types = &m_captionTypes; break;
    }
    if (!m_loaded || types == nullptr || iPosition >= static_cast<int>(types->size()))
    {
        return VFW_S_NO_MORE_ITEMS;
    }
    *pMediaType = (*types)[static_cast<size_t>(iPosition)];
    return S_OK;
}

HRESULT CAribTsSource::CheckPinMediaType(PinKind kind, const CMediaType* pMediaType)
{
    CheckPointer(pMediaType, E_POINTER);
    const std::vector<CMediaType>* types = nullptr;
    switch (kind)
    {
    case PinKind::Video: types = &m_videoTypes; break;
    case PinKind::Audio: types = &m_audioTypes; break;
    case PinKind::Caption: types = &m_captionTypes; break;
    }
    if (types != nullptr)
    {
        for (const auto& candidate : *types)
        {
            // M1 では major/subtype/format の一致で判定する。
            // TODO(M2): フォーマットブロックの中身（解像度や周波数）まで見る。
            if (candidate.majortype == pMediaType->majortype &&
                candidate.subtype == pMediaType->subtype &&
                candidate.formattype == pMediaType->formattype)
            {
                return S_OK;
            }
        }
    }
    return VFW_E_INVALIDMEDIATYPE;
}

bool CAribTsSource::IsPrimarySeekPin(PinKind kind) const
{
    if (m_pins[0] != nullptr && m_pins[0]->IsConnected())
    {
        return kind == PinKind::Video;
    }
    if (m_pins[1] != nullptr && m_pins[1]->IsConnected())
    {
        return kind == PinKind::Audio;
    }
    return kind == PinKind::Caption;
}

void CAribTsSource::OnPinNewSegmentDelivered(PinKind kind)
{
    if (kind != PinKind::Video && kind != PinKind::Audio)
    {
        return;
    }
    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(m_prerollMutex);
        if (!m_prerollReady)
        {
            if (kind == PinKind::Video) m_prerollSegVideo = true;
            if (kind == PinKind::Audio) m_prerollSegAudio = true;
            const bool needVideo = (m_pins[0] != nullptr && m_pins[0]->IsConnected());
            const bool needAudio = (m_pins[1] != nullptr && m_pins[1]->IsConnected());
            if ((!needVideo || (m_prerollHasVideo && m_prerollSegVideo)) &&
                (!needAudio || (m_prerollHasAudio && m_prerollSegAudio)))
            {
                m_prerollReady = true;
                notify = true;
            }
        }
    }
    if (notify)
    {
        m_prerollCv.notify_all();
    }
}

void CAribTsSource::UpdateDeliveredPosition(REFERENCE_TIME mediaPos)
{
    m_currentPosition.store(mediaPos);
}

// ---------------------------------------------------------------------------
// IFileSourceFilter
// ---------------------------------------------------------------------------

STDMETHODIMP CAribTsSource::Load(LPCOLESTR pszFileName, const AM_MEDIA_TYPE* pmt)
{
    UNREFERENCED_PARAMETER(pmt);
    CheckPointer(pszFileName, E_POINTER);

    CAutoLock lock(&m_Lock);
    if (m_loaded)
    {
        AribLog("Load: already loaded (%ls)", m_fileName.c_str());
        return E_UNEXPECTED;
    }

    AribLog("Load: %ls", pszFileName);
    AribLog("AribTsSplitter build v36"); // ログで実行中バイナリの版を判別する目印
    m_ptsDurationValid = false;
    m_captionEnabled.store(true);
    m_currentOffset.store(0);
    m_nextStartOffset.store(-1);
    {
        std::lock_guard<std::mutex> kfLock(m_kfHistoryMutex);
        m_kfHistory.clear();
    }
    HRESULT hr = ProbeFile(std::wstring(pszFileName));
    if (FAILED(hr))
    {
        AribLog("Load: probe failed (hr=0x%08lX)", static_cast<unsigned long>(hr));
        return hr;
    }

    m_fileName = pszFileName;
    m_loaded = true;
    AribLog("Load: done. duration=%lld ms", static_cast<long long>(m_duration / 10000));
    return S_OK;
}

STDMETHODIMP CAribTsSource::GetCurFile(LPOLESTR* ppszFileName, AM_MEDIA_TYPE* pmt)
{
    CheckPointer(ppszFileName, E_POINTER);
    if (!m_loaded)
    {
        return E_UNEXPECTED;
    }
    const size_t count = m_fileName.size() + 1;
    LPOLESTR pCopy = static_cast<LPOLESTR>(CoTaskMemAlloc(count * sizeof(WCHAR)));
    if (pCopy == nullptr)
    {
        return E_OUTOFMEMORY;
    }
    wcscpy_s(pCopy, count, m_fileName.c_str());
    *ppszFileName = pCopy;

    if (pmt != nullptr)
    {
        ZeroMemory(pmt, sizeof(AM_MEDIA_TYPE));
        if (!m_videoTypes.empty())
        {
            CopyMediaType(pmt, &m_videoTypes[0]);
        }
    }
    return S_OK;
}

// ---------------------------------------------------------------------------
// ファイルの事前調査（Load の実体）
// ---------------------------------------------------------------------------

HRESULT CAribTsSource::ProbeFile(const std::wstring& path)
{
    CTsFileReader reader;
    if (!reader.Open(path.c_str()))
    {
        return E_FAIL;
    }
    m_fileSizeBytes = reader.FileSize();
    m_packetSize = reader.PacketSize();

    // フェーズ 1: PAT/PMT を集めて番組を確定する。
    CTsDemux demux;
    const BYTE* packet = nullptr;
    const int kMaxSiPackets = 200000; // 約 37MB 分。PAT/PMT は繰り返し送られる
    int scanned = 0;
    while (scanned < kMaxSiPackets && reader.NextPacket(&packet))
    {
        ++scanned;
        if (demux.FeedSiPacket(packet))
        {
            break;
        }
    }
    if (!demux.HasSelection() && !demux.FinalizeSelection())
    {
        AribLog("Probe: no program could be selected");
        return E_FAIL;
    }
    m_selection = demux.Selection();

    // フェーズ 1b: 録画マージン・前番組・CM 等でファイル先頭の PMT に通常字幕 (0x30..0x37) が
    // 含まれていないケースに備え、中盤の PMT を追加スキャンして本編の字幕 ES を探す。
    if (!m_selection.hasCaption && m_fileSizeBytes > 0)
    {
        CTsFileReader midReader;
        if (midReader.Open(path.c_str()))
        {
            static constexpr int kProbePercents[] = { 15, 40, 70 };
            static constexpr int kMaxMidSiPackets = 20000; // 約 3.7MB（通常数百パケットで PAT/PMT 到達）
            for (int pct : kProbePercents)
            {
                const int64_t probeOffset = (m_fileSizeBytes * pct) / 100;
                if (!midReader.SeekToPacketOffset(probeOffset))
                {
                    continue;
                }
                CTsDemux midDemux;
                const BYTE* midPkt = nullptr;
                int midScanned = 0;
                while (midScanned < kMaxMidSiPackets && midReader.NextPacket(&midPkt))
                {
                    ++midScanned;
                    if (midDemux.FeedSiPacket(midPkt))
                    {
                        break;
                    }
                }
                if (!midDemux.HasSelection())
                {
                    midDemux.FinalizeSelection();
                }
                if (midDemux.HasSelection() && midDemux.Selection().hasCaption)
                {
                    const TsSelection& midSel = midDemux.Selection();
                    m_selection.hasCaption = true;
                    m_selection.captionPid = midSel.captionPid;
                    m_selection.captionComponentTag = midSel.captionComponentTag;
                    memcpy(m_selection.captionLanguage, midSel.captionLanguage,
                           sizeof(m_selection.captionLanguage));
                    AribLog("Probe: late caption found at %d%% (program=%d, PID=0x%04X, tag=0x%02X)",
                            pct, midSel.programNumber, m_selection.captionPid,
                            m_selection.captionComponentTag);
                    break;
                }
            }
            if (!m_selection.hasCaption)
            {
                AribLog("Probe: mid-file PMT scan (15%%/40%%/70%%) found no caption ES");
            }
        }
    }

    // フェーズ 2: メディアタイプ構築に必要な最初の PES を拾う。
    // （シーケンスヘッダは GOP ごとに繰り返されるので、SI の直後からでも拾える）
    CPesAssembler asmVideo;
    CPesAssembler asmAudio;
    std::vector<BYTE> videoEs;
    std::vector<BYTE> audioEs;
    bool gotAudioPes = false;
    bool loggedFirstAudio = false;
    int64_t firstVideoPts = -1;

    auto onVideoPes = [&](const PesPacket& pes) {
        if (pes.hasPts && firstVideoPts < 0)
        {
            firstVideoPts = pes.pts90k;
        }
        // シーケンスヘッダは GOP 先頭（約 0.5 秒間隔 ≒ 12Mbps で約 750KB）に
        // しか無い。録画開始直後が GOP の途中だと最初の数 PES には含まれない
        // ため、蓄積上限は GOP 間隔より十分大きく取る（旧値 256KB では不足し、
        // 実際に S1 で「NOT found」になった）。
        if (videoEs.size() < 8 * 1024 * 1024)
        {
            videoEs.insert(videoEs.end(), pes.payload.begin(), pes.payload.end());
        }
        if (!m_videoFormat.valid)
        {
            ExtractVideoFormat(videoEs.data(), videoEs.size(), m_videoFormat, m_selection.videoStreamType);
        }
    };
    auto onAudioPes = [&](const PesPacket& pes) {
        if (gotAudioPes || pes.payload.empty())
        {
            return;
        }
        if (!loggedFirstAudio)
        {
            loggedFirstAudio = true;
            const BYTE* p = pes.payload.data();
            const size_t n = pes.payload.size();
            AribLog("First audio PES payload: %02X %02X %02X %02X (len=%u)",
                    n > 0 ? p[0] : 0, n > 1 ? p[1] : 0, n > 2 ? p[2] : 0, n > 3 ? p[3] : 0,
                    static_cast<unsigned int>(n));
        }

        // 一部放送波では音声 PES 先頭が ADTS フレーム境界と一致しない場合があるため、
        // 複数 PES にまたがって 2 連続 ADTS 同期ワードを探索する。
        if (audioEs.size() < 64 * 1024)
        {
            audioEs.insert(audioEs.end(), pes.payload.begin(), pes.payload.end());
        }
        for (size_t i = 0; i + 7 <= audioEs.size(); ++i)
        {
            AudioFormatInfo parsed;
            if (!ParseAdtsHeader(audioEs.data() + i, audioEs.size() - i, parsed))
            {
                continue;
            }
            const size_t flen = static_cast<size_t>(parsed.firstFrameLength);
            // 1 PES でちょうど 1 フレーム完結、または次フレーム先頭も ADTS 同期なら確定
            const bool exactSingle = (i == 0 && flen == audioEs.size());
            const bool nextSynced = (i + flen + 2 <= audioEs.size() &&
                                     audioEs[i + flen] == 0xFF &&
                                     (audioEs[i + flen + 1] & 0xF6) == 0xF0);
            if (exactSingle || nextSynced)
            {
                m_audioFormat.channels = parsed.channels;
                m_audioFormat.sampleRate = parsed.sampleRate;
                m_audioFormat.firstFrameLength = parsed.firstFrameLength;
                gotAudioPes = true;
                AribLog("ADTS sync OK at offset=%u: channels=%d, sampleRate=%d, firstFrameLength=%d",
                        static_cast<unsigned int>(i),
                        parsed.channels, parsed.sampleRate, parsed.firstFrameLength);
                return;
            }
        }
        if (audioEs.size() >= 32 * 1024)
        {
            gotAudioPes = true;
            AribLog("ADTS sync NOT found in %u bytes of audio ES (head: %02X %02X %02X %02X %02X %02X %02X %02X)",
                    static_cast<unsigned int>(audioEs.size()),
                    audioEs[0], audioEs[1], audioEs[2], audioEs[3],
                    audioEs[4], audioEs[5], audioEs[6], audioEs[7]);
        }
    };

    const int kMaxProbePackets = 400000;
    scanned = 0;
    bool loggedProbeScrambled = false;
    while (scanned < kMaxProbePackets && reader.NextPacket(&packet))
    {
        ++scanned;
        TsPacketView view;
        if (!ParseTsPacket(packet, view) || !view.hasPayload)
        {
            continue;
        }
        if (view.scrambled)
        {
            if (!loggedProbeScrambled)
            {
                loggedProbeScrambled = true;
                AribLog("Probe: scrambled TS packet detected (PID=0x%04X), skipping", view.pid);
            }
            continue;
        }
        if (m_selection.hasVideo && view.pid == m_selection.videoPid)
        {
            asmVideo.Feed(view.payload, view.payloadLength, view.payloadUnitStart, onVideoPes);
        }
        else if (m_selection.hasAudio && view.pid == m_selection.audioPid)
        {
            asmAudio.Feed(view.payload, view.payloadLength, view.payloadUnitStart, onAudioPes);
        }
        if (m_videoFormat.valid && gotAudioPes && firstVideoPts >= 0)
        {
            break;
        }
    }

    m_videoFormat.streamType = m_selection.videoStreamType;
    if (m_videoFormat.valid)
    {
        AribLog("Video header OK (type=0x%02X): %dx%d, DAR %d:%d, avgTimePerFrame=%lld, seqHdr %u bytes",
                m_videoFormat.streamType,
                m_videoFormat.width, m_videoFormat.height,
                m_videoFormat.darNum, m_videoFormat.darDen,
                static_cast<long long>(m_videoFormat.avgTimePerFrame),
                static_cast<unsigned int>(m_videoFormat.sequenceHeader.size()));
    }
    else
    {
        AribLog("Video header NOT found (type=0x%02X, fallback media type will be offered)",
                m_videoFormat.streamType);
    }
    if (firstVideoPts >= 0)
    {
        m_basePts90k.store(firstVideoPts);
    }

    BuildVideoMediaTypes(m_videoFormat, m_videoTypes);
    BuildAudioMediaTypes(m_audioFormat, m_audioTypes);
    BuildCaptionMediaType(m_selection, m_captionTypes);

    EstimateDuration(path, firstVideoPts);
    return S_OK;
}

void CAribTsSource::EstimateDuration(const std::wstring& path, int64_t firstVideoPts)
{
    m_duration = 0;

    CTsFileReader reader;
    if (!reader.Open(path.c_str()))
    {
        AribLog("Duration: cannot open file to estimate duration");
        return;
    }
    const int64_t fileSize = reader.FileSize();

    // 映像フォーマットを考慮した想定ビットレート
    int64_t nominalBitrate = (m_selection.videoStreamType == 0x24) ? 5000000 : 16500000;
    if (m_videoFormat.valid && m_selection.videoStreamType != 0x24)
    {
        if (m_videoFormat.width >= 1920)
        {
            nominalBitrate = 20000000;
        }
        else if (m_videoFormat.width < 1280)
        {
            nominalBitrate = 9000000;
        }
    }
    const REFERENCE_TIME fallbackDuration = static_cast<REFERENCE_TIME>(
        fileSize * 8 * UNITS / nominalBitrate);

    // 物理的にあり得る Duration の許容範囲（最速 50Mbps 〜 最遅 0.4Mbps、HEVC 高圧縮 TS 対応）
    const REFERENCE_TIME minDuration = static_cast<REFERENCE_TIME>(
        fileSize * 8 * UNITS / 50000000);
    const REFERENCE_TIME maxDuration = static_cast<REFERENCE_TIME>(
        fileSize * 8 * UNITS / 400000);

    bool ptsDurationValid = false;

    if (m_selection.hasVideo && firstVideoPts >= 0)
    {
        const int64_t kTailBytes = 8LL * 1024 * 1024;
        const int64_t start = (fileSize > kTailBytes) ? (fileSize - kTailBytes) : 0;
        if (reader.SeekToPacketOffset(start))
        {
            CPesAssembler asmVideo;
            int64_t lastPts = -1;
            auto onPes = [&lastPts](const PesPacket& pes) {
                if (pes.hasPts)
                {
                    lastPts = pes.pts90k;
                }
            };
            const BYTE* packet = nullptr;
            while (reader.NextPacket(&packet))
            {
                TsPacketView view;
                if (!ParseTsPacket(packet, view) || !view.hasPayload)
                {
                    continue;
                }
                if (view.pid == m_selection.videoPid)
                {
                    asmVideo.Feed(view.payload, view.payloadLength, view.payloadUnitStart, onPes);
                }
            }
            asmVideo.Flush(onPes);

            if (lastPts >= 0)
            {
                int64_t delta = lastPts - firstVideoPts;
                // 33bit（約26.5時間）の折り返しが 1 ファイル内で発生するには、
                // 最低 2Mbps でも約 24GB のファイルサイズが必要。
                // 20GB 未満で delta < 0 の場合は折り返しではなく、
                // 番組境界・録画マージンでの PTS リセット（不連続）と判断して補正しない。
                if (delta < 0 && fileSize >= (20LL * 1024 * 1024 * 1024))
                {
                    delta += (1LL << 33);
                }

                if (delta > 0)
                {
                    const REFERENCE_TIME measuredDuration = static_cast<REFERENCE_TIME>(delta * 1000 / 9);
                    // ファイルサイズと照合して妥当なビットレート範囲内か検証する。
                    // 範囲外なら PTS リセット等の異常値とみなして破棄する。
                    if (measuredDuration >= minDuration && measuredDuration <= maxDuration)
                    {
                        m_duration = measuredDuration;
                        ptsDurationValid = true;
                        m_ptsDurationValid = true;
                        AribLog("Duration: %lld ms (from first/last video PTS, bitrate=%.2f Mbps)",
                                static_cast<long long>(m_duration / 10000),
                                (fileSize * 8.0 / (static_cast<double>(m_duration) / UNITS)) / 1000000.0);
                    }
                    else
                    {
                        AribLog("Duration: PTS delta %lld ms is out of plausible range [%lld, %lld] ms, discarded",
                                static_cast<long long>(measuredDuration / 10000),
                                static_cast<long long>(minDuration / 10000),
                                static_cast<long long>(maxDuration / 10000));
                    }
                }
            }
        }
    }

    if (!ptsDurationValid)
    {
        m_duration = fallbackDuration;
        AribLog("Duration: fallback estimate %lld ms (file size based, nominal=%lld bps)",
                static_cast<long long>(m_duration / 10000),
                static_cast<long long>(nominalBitrate));
    }
}

// ---------------------------------------------------------------------------
// Demux スレッド
// ---------------------------------------------------------------------------

void CAribTsSource::StartDemuxThread()
{
    if (m_demuxThread.joinable())
    {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_prerollMutex);
        m_prerollReady = false;
        m_prerollHasVideo = false;
        m_prerollHasAudio = false;
        m_prerollSegVideo = false;
        m_prerollSegAudio = false;
    }
    m_demuxStop.store(false);
    m_demuxThread = std::thread(&CAribTsSource::DemuxThreadProc, this);
}

void CAribTsSource::StopDemuxThread()
{
    m_demuxStop.store(true);
    {
        std::lock_guard<std::mutex> lock(m_prerollMutex);
        m_prerollReady = true;
    }
    m_prerollCv.notify_all();
    for (auto* pin : m_pins)
    {
        if (pin != nullptr)
        {
            pin->AbortQueue();
        }
    }
    if (m_demuxThread.joinable())
    {
        m_demuxThread.join();
    }
}

void CAribTsSource::DemuxThreadProc()
{
    AribLog("Demux: thread start");

    CTsFileReader reader;
    if (!reader.Open(m_fileName.c_str()))
    {
        AribLog("Demux: cannot open file");
        {
            std::lock_guard<std::mutex> lock(m_prerollMutex);
            m_prerollReady = true;
        }
        m_prerollCv.notify_all();
        return;
    }

    // シークで指定された開始位置があればそこから読む。
    // 指定が無ければ（一時停止からの再開など）前回のオフセットから継続する。
    int64_t startOffset = m_nextStartOffset.exchange(-1);
    if (startOffset < 0)
    {
        startOffset = m_currentOffset.load();
    }
    if (startOffset > 0)
    {
        if (reader.SeekToPacketOffset(startOffset))
        {
            AribLog("Demux: start at offset %lld (seek/resume)",
                    static_cast<long long>(startOffset));
            m_currentOffset.store(startOffset);
        }
        else
        {
            AribLog("Demux: seek to offset %lld failed, reading from start",
                    static_cast<long long>(startOffset));
            m_currentOffset.store(0);
        }
    }
    else
    {
        AribLog("Demux: start at offset 0");
        m_currentOffset.store(0);
    }

    // シーク由来の起動なら、新セグメントの開始を下流へ通知してから
    // サンプルを流し始める。SetPositions（フィルタロック保持中・呼び出し
    // 元スレッド）から直接送るとデッドロックするため、Demux スレッド側で
    // 送る（v11）。この時点ではまだ何も PushData していないので、
    // 「NewSegment → 新しいサンプル」の順序が保たれる。
    const REFERENCE_TIME segStart = m_pendingSegmentStart.exchange(-1);
    const bool isSeek = (segStart >= 0);
    REFERENCE_TIME segmentOrigin = isSeek ? segStart : 0;
    const double rate = m_rate.load();
    // DirectShow 規約: NewSegment(segStart) 後のサンプル時刻はセグメント先頭を 0 とする相対時刻。
    // 絶対再生位置は NewSegment.tStart (= segmentOrigin) + サンプル時刻で算出される。
    REFERENCE_TIME currentStreamBase = 0;
    int64_t masterPtsBase = -1;
    int64_t lastMasterPts = -1;
    bool waitingForKeyframe = isSeek;
    int keyframeSearchPackets = 0;
    const int kMaxKeyframeSearchPackets = 200000; // 約37MB（通常は2〜3万パケットで見つかる）

    // 初回再生（シークなし）でも常に NewSegment を送出し、LAV Splitter 等と同様に
    // 下流デコーダ・レンダラへセグメント範囲と再生レートを確実に通知する。
    if (!isSeek)
    {
        for (auto* pin : m_pins)
        {
            if (pin != nullptr)
            {
                pin->SendNewSegment(0, m_duration, rate);
            }
        }
        AribLog("Demux: initial NewSegment sent (start=0 ms, rate=%.3f)", rate);
    }

    int64_t packetCursorOffset = (startOffset > 0) ? startOffset : 0;
    int64_t pendingVideoPesOffset = -1;
    int64_t completedVideoPesOffset = -1;

    CPesAssembler asmVideo;
    CPesAssembler asmAudio;
    CPesAssembler asmCaption;
    CAdtsFramer adtsFramer;
    bool loggedScrambled = false;
    auto onVideo = [this, &segmentOrigin, rate, &masterPtsBase, &lastMasterPts, &currentStreamBase,
                    &waitingForKeyframe, segStart, &completedVideoPesOffset](const PesPacket& pes) {
        if (waitingForKeyframe)
        {
            if (!IsVideoSyncPoint(pes.payload, m_selection.videoStreamType))
            {
                return; // キーフレーム（Sequence Header / I-Frame / HEVC IRAP）以外は破棄
            }
            waitingForKeyframe = false;
            AribLog("Demux: Keyframe found at seek! (pts=%lld)", pes.hasPts ? pes.pts90k : -1);

            REFERENCE_TIME actualSegStart = segStart;
            if (pes.hasPts && PtsToMediaPos(pes.pts90k, actualSegStart))
            {
                segmentOrigin = actualSegStart;
                m_currentPosition.store(actualSegStart);
            }
            else
            {
                actualSegStart = segStart;
            }

            // キーフレームが見つかった瞬間に NewSegment を下流へ通知する
            for (auto* pin : m_pins)
            {
                if (pin != nullptr)
                {
                    pin->SendNewSegment(actualSegStart, m_duration, rate);
                }
            }
            AribLog("Demux: NewSegment sent (start=%lld ms, req=%lld ms, rate=%.3f)",
                    static_cast<long long>(actualSegStart / 10000),
                    static_cast<long long>(segStart / 10000), rate);
        }
        OnPes(PinKind::Video, pes, segmentOrigin, rate, masterPtsBase, lastMasterPts,
              currentStreamBase, completedVideoPesOffset);
    };
    auto onAudio = [this, &segmentOrigin, rate, &masterPtsBase, &lastMasterPts, &currentStreamBase, &waitingForKeyframe, &adtsFramer](const PesPacket& pes) {
        if (waitingForKeyframe)
        {
            return; // キーフレーム前の音声は捨てる
        }
        const int64_t rawPts = pes.hasPts ? pes.pts90k : (pes.hasDts ? pes.dts90k : -1);
        adtsFramer.Feed(pes.payload, rawPts, m_audioFormat.sampleRate,
                        [&](const BYTE* frameData, size_t frameLen, int64_t framePts) {
                            PesPacket framePes;
                            framePes.streamId = pes.streamId;
                            framePes.hasPts = (framePts >= 0);
                            framePes.pts90k = framePts;
                            framePes.payload.assign(frameData, frameData + frameLen);
                            OnPes(PinKind::Audio, framePes, segmentOrigin, rate, masterPtsBase, lastMasterPts, currentStreamBase);
                        });
    };
    auto onCaption = [this, &segmentOrigin, rate, &masterPtsBase, &lastMasterPts, &currentStreamBase, &waitingForKeyframe](const PesPacket& pes) {
        if (waitingForKeyframe)
        {
            return; // キーフレーム前の字幕は捨てる
        }
        OnPes(PinKind::Caption, pes, segmentOrigin, rate, masterPtsBase, lastMasterPts, currentStreamBase);
    };

    const BYTE* packet = nullptr;
    while (!m_demuxStop.load())
    {
        if (!reader.NextPacket(&packet))
        {
            break; // EOF
        }
        const int64_t currentPacketOffset = packetCursorOffset;
        packetCursorOffset += m_packetSize;

        if (waitingForKeyframe)
        {
            ++keyframeSearchPackets;
            if (keyframeSearchPackets > kMaxKeyframeSearchPackets)
            {
                AribLog("Demux: Keyframe search timeout (%d packets), forcing start", keyframeSearchPackets);
                waitingForKeyframe = false;
                for (auto* pin : m_pins)
                {
                    if (pin != nullptr)
                    {
                        pin->SendNewSegment(segStart, m_duration, rate);
                    }
                }
            }
        }

        TsPacketView view;
        if (!ParseTsPacket(packet, view) || !view.hasPayload)
        {
            continue;
        }
        if (view.scrambled)
        {
            if (!loggedScrambled)
            {
                loggedScrambled = true;
                AribLog("Demux: scrambled TS packet detected (PID=0x%04X), skipping", view.pid);
            }
            continue;
        }
        if (m_selection.hasVideo && view.pid == m_selection.videoPid)
        {
            if (view.payloadUnitStart)
            {
                completedVideoPesOffset = (pendingVideoPesOffset >= 0) ? pendingVideoPesOffset : currentPacketOffset;
                pendingVideoPesOffset = currentPacketOffset;
            }
            asmVideo.Feed(view.payload, view.payloadLength, view.payloadUnitStart, onVideo);
        }
        else if (m_selection.hasAudio && view.pid == m_selection.audioPid)
        {
            asmAudio.Feed(view.payload, view.payloadLength, view.payloadUnitStart, onAudio);
        }
        else if (m_selection.hasCaption && view.pid == m_selection.captionPid)
        {
            asmCaption.Feed(view.payload, view.payloadLength, view.payloadUnitStart, onCaption);
        }
        // PAT/PMT や他番組のパケットは読み捨てる。
        // TODO(M2): 未接続ピンしか無い場合は実時間に合わせてペースを落とす
        // （現状はキューの背圧のみで、接続ピンが無いと最後まで一気に進む）。
    }

    if (!m_demuxStop.load())
    {
        asmVideo.Flush(onVideo);
        asmAudio.Flush(onAudio);
        asmCaption.Flush(onCaption);
        for (auto* pin : m_pins)
        {
            if (pin != nullptr)
            {
                pin->NotifyEndOfStream();
            }
        }
        NotifyComplete();
    }

    AribLog("Demux: sent samples video=%lld audio=%lld caption=%lld",
            static_cast<long long>(m_sentCount[0]),
            static_cast<long long>(m_sentCount[1]),
            static_cast<long long>(m_sentCount[2]));
    {
        std::lock_guard<std::mutex> lock(m_prerollMutex);
        m_prerollReady = true;
    }
    m_prerollCv.notify_all();
    AribLog("Demux: thread end");
}

void CAribTsSource::OnPes(PinKind kind, const PesPacket& pes,
                          REFERENCE_TIME segmentOrigin, double rate,
                          int64_t& masterPtsBase, int64_t& lastMasterPts,
                          REFERENCE_TIME& currentStreamBase,
                          int64_t pesFileOffset)
{
    CSourceOutPin* pin = m_pins[static_cast<int>(kind)];
    if (pin == nullptr || !pin->IsConnected())
    {
        return;
    }
    if (kind == PinKind::Caption && !m_captionEnabled.load())
    {
        return;
    }

    const int64_t rawPts = pes.hasPts ? pes.pts90k : (pes.hasDts ? pes.dts90k : -1);

    // 映像の PTS が確定するまでは、他ピン（音声・字幕）はタイムライン同期が
    // 取れないためスキップする（映像基準での Lip-Sync 厳守）。
    if (masterPtsBase < 0)
    {
        if (kind == PinKind::Video && rawPts >= 0)
        {
            masterPtsBase = rawPts;
            lastMasterPts = rawPts;
            AribLog("Demux: master PTS established = %lld (segmentOrigin=%lld ms, sampleTimeBase=%lld ms)",
                    rawPts,
                    static_cast<long long>(segmentOrigin / 10000),
                    static_cast<long long>(currentStreamBase / 10000));
        }
        else
        {
            return;
        }
    }

    REFERENCE_TIME start = 0;
    if (rawPts >= 0)
    {
        // 直前 PTS とのステップ差分で、放送波 PTS 不連続（Discontinuity）を検知する。
        // 累積経過時間（rawPts - masterPtsBase）ではなく直前 PTS との比較にすることで、
        // 通常再生の 10 秒経過による誤リベースを防ぐ。
        int64_t stepPts = (rawPts - lastMasterPts) & ((1LL << 33) - 1);
        if (stepPts >= (1LL << 32))
        {
            stepPts -= (1LL << 33);
        }

        const int64_t kPts90kPerSec = 90000;
        if (stepPts < -5 * kPts90kPerSec || stepPts > 10 * kPts90kPerSec)
        {
            REFERENCE_TIME prev = m_lastStart[static_cast<int>(kind)];
            if (prev <= 0)
            {
                prev = m_lastStart[static_cast<int>(PinKind::Video)];
            }
            REFERENCE_TIME frameStep = (kind == PinKind::Video && m_videoFormat.avgTimePerFrame > 0)
                                           ? m_videoFormat.avgTimePerFrame
                                           : (UNITS / 30);
            currentStreamBase = prev + frameStep;
            masterPtsBase = rawPts;
            lastMasterPts = rawPts;
            AribLog("Demux: PTS Discontinuity on kind=%d (rawPts=%lld, stepPts=%lld), rebasing sampleTime to %lld ms",
                    static_cast<int>(kind), rawPts, stepPts,
                    static_cast<long long>(currentStreamBase / 10000));
        }
        else if (kind == PinKind::Video)
        {
            lastMasterPts = rawPts;
        }

        // 33bit 空間（90kHz）でのセグメント基準 PTS からのモジュロ循環差分
        int64_t deltaPts = (rawPts - masterPtsBase) & ((1LL << 33) - 1);
        if (deltaPts >= (1LL << 32))
        {
            deltaPts -= (1LL << 33);
        }

        REFERENCE_TIME offset = static_cast<REFERENCE_TIME>(deltaPts * 1000 / 9);
        start = currentStreamBase + offset;
        // セグメント先頭の映像キーフレーム（masterPtsBase）より過去のパケット
        // （音声の先行インターリーブや Open GOP 先頭の B フレーム）を 0ms にクランプすると、
        // 同一タイムスタンプ（0ms）のサンプルが連続送出されて MPC Audio Renderer や
        // Bluesky Frame Rate Converter がクロック同期異常・冒頭倍速途切れ・停止を起こす。
        // 過去のパケットはクランプせず破棄し、0ms 以降の単調増加するパケットのみ送出する。
        if (start < currentStreamBase)
        {
            return;
        }
    }
    else
    {
        start = m_lastStart[static_cast<int>(kind)];
    }
    m_lastStart[static_cast<int>(kind)] = start;

    REFERENCE_TIME stop = start + 1;
    switch (kind)
    {
    case PinKind::Video:
        stop = start + (m_videoFormat.avgTimePerFrame > 0 ? m_videoFormat.avgTimePerFrame : UNITS / 30);
        break;
    case PinKind::Audio:
        {
            // CAdtsFramer により 1 サンプル = 1 ADTS フレーム（1024 サンプル）に整列済み。
            const int rate = (m_audioFormat.sampleRate > 0) ? m_audioFormat.sampleRate : 48000;
            stop = start + (static_cast<REFERENCE_TIME>(UNITS) * 1024 / rate);
        }
        break;
    case PinKind::Caption:
        // TODO(M3): 表示の持続時間は字幕データ側の情報で決まる。受け手が
        // 解釈する前提で、ここでは仮に 0.5 秒としておく。
        stop = start + UNITS / 2;
        break;
    }

    const bool syncPoint = (kind == PinKind::Video) ? IsVideoSyncPoint(pes.payload, m_selection.videoStreamType) : true;
    const REFERENCE_TIME mediaPos = (kind == PinKind::Video) ? (segmentOrigin + start) : -1;
    if (kind == PinKind::Video && syncPoint && mediaPos >= 0 && pesFileOffset >= 0)
    {
        RecordKeyframeOffset(mediaPos, pesFileOffset);
    }

    // 倍速再生時は下流へ渡すサンプル時刻のみ 1/rate にスケーリングする
    REFERENCE_TIME deliveredStart = start;
    REFERENCE_TIME deliveredStop = stop;
    if (rate > 0.0 && std::abs(rate - 1.0) > 1e-6)
    {
        deliveredStart = static_cast<REFERENCE_TIME>(static_cast<double>(start) / rate);
        deliveredStop = static_cast<REFERENCE_TIME>(static_cast<double>(stop) / rate);
        if (deliveredStop <= deliveredStart)
        {
            deliveredStop = deliveredStart + 1;
        }
    }
    pin->PushData(pes.payload.data(), pes.payload.size(), deliveredStart, deliveredStop, syncPoint, false, mediaPos);

    // Pause() の Preroll 同期完了通知（接続済みの映像・音声の NewSegment 送出＋初回サンプル投入が揃ったら起床）
    if (!m_prerollReady && (kind == PinKind::Video || kind == PinKind::Audio))
    {
        bool notify = false;
        {
            std::lock_guard<std::mutex> lock(m_prerollMutex);
            if (!m_prerollReady)
            {
                if (kind == PinKind::Video) m_prerollHasVideo = true;
                if (kind == PinKind::Audio) m_prerollHasAudio = true;
                const bool needVideo = (m_pins[0] != nullptr && m_pins[0]->IsConnected());
                const bool needAudio = (m_pins[1] != nullptr && m_pins[1]->IsConnected());
                if ((!needVideo || (m_prerollHasVideo && m_prerollSegVideo)) &&
                    (!needAudio || (m_prerollHasAudio && m_prerollSegAudio)))
                {
                    m_prerollReady = true;
                    notify = true;
                }
            }
        }
        if (notify)
        {
            m_prerollCv.notify_all();
        }
    }

    // M3 検証用: 送出サンプル数の集計と、字幕サンプルの先頭ダンプ。
    const int ki = static_cast<int>(kind);
    ++m_sentCount[ki];
    if (kind == PinKind::Caption && m_captionLogged < 3 && !pes.payload.empty())
    {
        ++m_captionLogged;
        const BYTE* p = pes.payload.data();
        const size_t n = pes.payload.size();
        AribLog("Caption sample #%d: size=%u, start=%lld ms, head=%02X %02X %02X %02X",
                m_captionLogged, static_cast<unsigned int>(n),
                static_cast<long long>(start / 10000),
                n > 0 ? p[0] : 0, n > 1 ? p[1] : 0, n > 2 ? p[2] : 0, n > 3 ? p[3] : 0);
    }
}

void CAribTsSource::RecordKeyframeOffset(REFERENCE_TIME mediaPos, int64_t fileOffset)
{
    if (m_packetSize > 0)
    {
        fileOffset -= fileOffset % m_packetSize;
    }
    std::lock_guard<std::mutex> lock(m_kfHistoryMutex);
    if (!m_kfHistory.empty() && m_kfHistory.back().fileOffset == fileOffset)
    {
        return;
    }
    constexpr size_t kMaxHistory = 1024;
    if (m_kfHistory.size() >= kMaxHistory)
    {
        m_kfHistory.erase(m_kfHistory.begin(), m_kfHistory.begin() + 256);
    }
    m_kfHistory.push_back({ mediaPos, fileOffset });
}

bool CAribTsSource::FindNearestKeyframeOffset(REFERENCE_TIME target, int64_t& outOffset,
                                              REFERENCE_TIME& outMatchedPos) const
{
    std::lock_guard<std::mutex> lock(m_kfHistoryMutex);
    if (m_kfHistory.empty())
    {
        return false;
    }
    constexpr REFERENCE_TIME kMaxMatchDiff = 5 * UNITS; // ±5 秒以内なら履歴を採用
    REFERENCE_TIME bestDiff = kMaxMatchDiff + 1;
    int64_t bestOffset = -1;
    REFERENCE_TIME bestPos = 0;

    for (auto it = m_kfHistory.rbegin(); it != m_kfHistory.rend(); ++it)
    {
        const REFERENCE_TIME diff = (it->mediaPos >= target) ? (it->mediaPos - target) : (target - it->mediaPos);
        if (diff < bestDiff)
        {
            bestDiff = diff;
            bestOffset = it->fileOffset;
            bestPos = it->mediaPos;
        }
    }
    if (bestOffset >= 0 && bestDiff <= kMaxMatchDiff)
    {
        outOffset = bestOffset;
        outMatchedPos = bestPos;
        return true;
    }
    return false;
}

bool CAribTsSource::PtsToMediaPos(int64_t pts90k, REFERENCE_TIME& outPos) const
{
    if (!m_ptsDurationValid || pts90k < 0)
    {
        return false;
    }
    const int64_t basePts = m_basePts90k.load();
    if (basePts < 0)
    {
        return false;
    }
    int64_t delta = pts90k - basePts;
    if (delta < 0 && m_fileSizeBytes >= (20LL * 1024 * 1024 * 1024))
    {
        delta += (1LL << 33);
    }
    // 先頭 PTS より 5 秒以上過去、または尺 + 5 秒以上未来は不連続とみなす
    if (delta < -5LL * 90000)
    {
        return false;
    }
    REFERENCE_TIME pos = (delta > 0) ? static_cast<REFERENCE_TIME>(delta * 1000 / 9) : 0;
    if (m_duration > 0)
    {
        if (pos > m_duration + 5 * UNITS)
        {
            return false;
        }
        if (pos > m_duration)
        {
            pos = m_duration;
        }
    }
    outPos = pos;
    return true;
}

bool CAribTsSource::BinarySearchOffsetByPts(REFERENCE_TIME target, int64_t& outOffset,
                                            REFERENCE_TIME& outFoundPos) const
{
    if (!m_ptsDurationValid || !m_selection.hasVideo || m_fileSizeBytes <= 0 || m_duration <= 0)
    {
        return false;
    }

    CTsFileReader reader;
    if (!reader.Open(m_fileName.c_str()))
    {
        return false;
    }

    // キーフレーム探索が前方スキップしても目標時刻を大きく通り過ぎず、
    // かつファイル終端付近でも最後のキーフレームを拾えるよう 1.0 秒手前を探索目標にする。
    const REFERENCE_TIME searchTarget = (target > 1 * UNITS) ? (target - 1 * UNITS) : 0;
    if (searchTarget == 0)
    {
        outOffset = 0;
        outFoundPos = 0;
        return true;
    }

    auto probePtsAt = [&](int64_t byteOffset, REFERENCE_TIME& outPos) -> bool {
        if (m_packetSize > 0)
        {
            byteOffset -= byteOffset % m_packetSize;
        }
        if (!reader.SeekToPacketOffset(byteOffset))
        {
            return false;
        }
        CPesAssembler asmVideo;
        int64_t foundPts = -1;
        auto onPes = [&foundPts](const PesPacket& pes) {
            if (foundPts < 0 && pes.hasPts)
            {
                foundPts = pes.pts90k;
            }
        };
        const BYTE* packet = nullptr;
        constexpr int kMaxProbePackets = 4096; // 約 770KB
        for (int i = 0; i < kMaxProbePackets && foundPts < 0 && reader.NextPacket(&packet); ++i)
        {
            TsPacketView view;
            if (!ParseTsPacket(packet, view) || !view.hasPayload)
            {
                continue;
            }
            if (view.pid == m_selection.videoPid)
            {
                asmVideo.Feed(view.payload, view.payloadLength, view.payloadUnitStart, onPes);
            }
        }
        if (foundPts < 0)
        {
            asmVideo.Flush(onPes);
        }
        return (foundPts >= 0) && PtsToMediaPos(foundPts, outPos);
    };

    int64_t lo = 0;
    int64_t hi = m_fileSizeBytes;
    int64_t bestOffset = 0;
    REFERENCE_TIME bestPos = 0;
    bool foundAny = false;

    constexpr int kMaxIter = 12;
    constexpr int64_t kMinWindowBytes = 128 * 1024; // 128KB 以内で十分収束

    for (int iter = 0; iter < kMaxIter && (hi - lo) > kMinWindowBytes; ++iter)
    {
        int64_t mid = lo + (hi - lo) / 2;
        if (m_packetSize > 0)
        {
            mid -= mid % m_packetSize;
        }
        REFERENCE_TIME midPos = 0;
        if (!probePtsAt(mid, midPos))
        {
            // 終端付近で映像が見つからない場合は手前に絞る
            hi = mid;
            continue;
        }
        foundAny = true;
        if (midPos <= searchTarget)
        {
            bestOffset = mid;
            bestPos = midPos;
            lo = mid;
            if (searchTarget - midPos <= (UNITS / 4)) // 250ms 以内なら十分
            {
                break;
            }
        }
        else
        {
            hi = mid;
        }
    }

    if (!foundAny)
    {
        return false;
    }
    if (m_packetSize > 0)
    {
        bestOffset -= bestOffset % m_packetSize;
    }
    outOffset = bestOffset;
    outFoundPos = bestPos;
    return true;
}

void CAribTsSource::NotifyComplete()
{
    if (m_pGraph != nullptr)
    {
        IMediaEventSink* pSink = nullptr;
        if (SUCCEEDED(m_pGraph->QueryInterface(IID_IMediaEventSink,
                                               reinterpret_cast<void**>(&pSink))) &&
            pSink != nullptr)
        {
            pSink->Notify(EC_COMPLETE, 0, 0);
            pSink->Release();
        }
    }
}

// ---------------------------------------------------------------------------
// IMediaSeeking（SetPositions の比例シークは M4 で実装）
// ---------------------------------------------------------------------------

STDMETHODIMP CAribTsSource::GetCapabilities(DWORD* pCapabilities)
{
    CheckPointer(pCapabilities, E_POINTER);
    *pCapabilities = AM_SEEKING_CanSeekAbsolute | AM_SEEKING_CanSeekForwards |
                     AM_SEEKING_CanSeekBackwards | AM_SEEKING_CanGetDuration |
                     AM_SEEKING_CanGetCurrentPos | AM_SEEKING_CanGetStopPos;
    return S_OK;
}

STDMETHODIMP CAribTsSource::CheckCapabilities(DWORD* pCapabilities)
{
    CheckPointer(pCapabilities, E_POINTER);
    DWORD requested = *pCapabilities;
    DWORD supported = AM_SEEKING_CanSeekAbsolute | AM_SEEKING_CanSeekForwards |
                      AM_SEEKING_CanSeekBackwards | AM_SEEKING_CanGetDuration |
                      AM_SEEKING_CanGetCurrentPos | AM_SEEKING_CanGetStopPos;
    *pCapabilities = requested & supported;
    if (*pCapabilities == requested)
    {
        return S_OK;
    }
    return (*pCapabilities != 0) ? S_FALSE : E_FAIL;
}

STDMETHODIMP CAribTsSource::IsFormatSupported(const GUID* pFormat)
{
    CheckPointer(pFormat, E_POINTER);
    return (*pFormat == TIME_FORMAT_MEDIA_TIME) ? S_OK : S_FALSE;
}

STDMETHODIMP CAribTsSource::QueryPreferredFormat(GUID* pFormat)
{
    CheckPointer(pFormat, E_POINTER);
    *pFormat = TIME_FORMAT_MEDIA_TIME;
    return S_OK;
}

STDMETHODIMP CAribTsSource::GetTimeFormat(GUID* pFormat)
{
    CheckPointer(pFormat, E_POINTER);
    *pFormat = TIME_FORMAT_MEDIA_TIME;
    return S_OK;
}

STDMETHODIMP CAribTsSource::IsUsingTimeFormat(const GUID* pFormat)
{
    return IsFormatSupported(pFormat);
}

STDMETHODIMP CAribTsSource::SetTimeFormat(const GUID* pFormat)
{
    CheckPointer(pFormat, E_POINTER);
    return (*pFormat == TIME_FORMAT_MEDIA_TIME) ? S_OK : E_INVALIDARG;
}

STDMETHODIMP CAribTsSource::GetDuration(LONGLONG* pDuration)
{
    CheckPointer(pDuration, E_POINTER);
    if (!m_loaded)
    {
        return E_FAIL;
    }
    *pDuration = m_duration;
    return S_OK;
}

STDMETHODIMP CAribTsSource::GetStopPosition(LONGLONG* pStop)
{
    return GetDuration(pStop);
}

STDMETHODIMP CAribTsSource::GetCurrentPosition(LONGLONG* pCurrent)
{
    CheckPointer(pCurrent, E_POINTER);
    *pCurrent = m_currentPosition.load();
    return S_OK;
}

STDMETHODIMP CAribTsSource::ConvertTimeFormat(LONGLONG* pTarget, const GUID* pTargetFormat,
                                              LONGLONG source, const GUID* pSourceFormat)
{
    CheckPointer(pTarget, E_POINTER);
    const GUID targetFormat = (pTargetFormat != nullptr) ? *pTargetFormat : TIME_FORMAT_MEDIA_TIME;
    const GUID sourceFormat = (pSourceFormat != nullptr) ? *pSourceFormat : TIME_FORMAT_MEDIA_TIME;
    if (targetFormat == TIME_FORMAT_MEDIA_TIME && sourceFormat == TIME_FORMAT_MEDIA_TIME)
    {
        *pTarget = source;
        return S_OK;
    }
    return E_INVALIDARG;
}

STDMETHODIMP CAribTsSource::SetPositions(LONGLONG* pCurrent, DWORD dwCurrentFlags,
                                          LONGLONG* pStop, DWORD dwStopFlags)
{
    UNREFERENCED_PARAMETER(pStop);
    UNREFERENCED_PARAMETER(dwStopFlags);
    // 停止位置は見ない（常に EOF まで読む）。MPC-BE 等は停止位置に
    // 尺いっぱいを渡してくるので、無視しても実害はない。

    if (!m_loaded)
    {
        return E_FAIL;
    }

    const DWORD positionBits = dwCurrentFlags & AM_SEEKING_PositioningBitsMask;
    if (pCurrent == nullptr || positionBits == AM_SEEKING_NoPositioning)
    {
        return S_OK; // 開始位置の指定なし（停止位置のみの変更など）
    }

    // 目標時刻を絶対時刻へ読み替える（相対指定は現在位置からの加算）。
    LONGLONG target = *pCurrent;
    if (positionBits == AM_SEEKING_RelativePositioning ||
        positionBits == AM_SEEKING_IncrementalPositioning)
    {
        target += m_currentPosition.load();
    }
    if (target < 0)
    {
        target = 0;
    }
    if (m_duration > 0 && target > m_duration)
    {
        target = m_duration;
    }

    // 目標時刻 → バイト位置の算出。
    // 1. 速度変更や直近位置への微調整シークでは、記録済みの最寄りキーフレーム位置をそのまま使う。
    // 2. 履歴外の遠い位置への通常シークでは、PTS が有効なファイルなら二分探索で極端な VBR にも対応する。
    // 3. PTS 不連続等で二分探索が使えない場合のみ、従来の比例換算 + 1.2 秒手前マージンへフォールバックする。
    int64_t offset = 0;
    REFERENCE_TIME matchedPos = 0;
    const bool usedHistory = (target > 0) && FindNearestKeyframeOffset(target, offset, matchedPos);
    if (usedHistory)
    {
        AribLog("SetPositions: matched keyframe history (target=%lld ms -> kfPos=%lld ms, offset=%lld bytes)",
                static_cast<long long>(target / 10000),
                static_cast<long long>(matchedPos / 10000),
                static_cast<long long>(offset));
    }
    else if (target > 0)
    {
        REFERENCE_TIME bsearchPos = 0;
        if (BinarySearchOffsetByPts(target, offset, bsearchPos))
        {
            AribLog("SetPositions: PTS binary search (target=%lld ms -> pos=%lld ms, offset=%lld bytes)",
                    static_cast<long long>(target / 10000),
                    static_cast<long long>(bsearchPos / 10000),
                    static_cast<long long>(offset));
        }
        else
        {
            if (m_duration <= 0 || m_fileSizeBytes <= 0)
            {
                return E_FAIL; // 換算の材料が無い（通常は Load 済みなら揃う）
            }
            const double ratio = static_cast<double>(target) / static_cast<double>(m_duration);
            offset = static_cast<int64_t>(static_cast<double>(m_fileSizeBytes) * ratio);
            const int64_t searchMargin = static_cast<int64_t>(
                static_cast<double>(m_fileSizeBytes) * (1.2 * UNITS) / static_cast<double>(m_duration));
            if (offset > searchMargin)
            {
                offset -= searchMargin;
            }
            else
            {
                offset = 0;
            }
            if (m_packetSize > 0)
            {
                offset -= offset % m_packetSize; // パケット境界へ整列
            }
        }
    }
    *pCurrent = target; // 実際に使う絶対位置を呼び出し側へ返す

    AribLog("SetPositions: pCurrent=%p, flags=0x%08lX, target=%lld ms, offset=%lld bytes",
            pCurrent, dwCurrentFlags,
            static_cast<long long>(target / 10000),
            static_cast<long long>(offset));

    {
        CAutoLock lock(&m_Lock);
        if (m_State != State_Stopped)
        {
            // DirectShow 標準のシーク直列化シーケンス:
            // 1. 下流へ BeginFlush を送信（下流レンダラでブロック中の Deliver を即座に解放）
            for (auto* pin : m_pins)
            {
                if (pin != nullptr)
                {
                    pin->SendBeginFlush();
                }
            }
            // 2. Demux スレッドを完全停止（古いスレッドが新しい m_pendingSegmentStart を
            //    横取り消費するレースコンディションを防ぐため、必ず書き込み前に join する）
            StopDemuxThread();
            // 3. 自ピンのキューをクリア
            for (auto* pin : m_pins)
            {
                if (pin != nullptr)
                {
                    pin->FlushQueue();
                }
            }
            // 4. 下流へ EndFlush を送信（フラッシュ状態を閉じる）
            for (auto* pin : m_pins)
            {
                if (pin != nullptr)
                {
                    pin->SendEndFlush();
                }
            }
        }

        // 古い Demux スレッドが完全に停止した状態で次の開始位置・NewSegment を設定する
        m_nextStartOffset.store(offset);
        m_seekTarget.store(target);
        m_currentPosition.store(target);
        m_pendingSegmentStart.store(target);
        for (auto& last : m_lastStart)
        {
            last = 0; // サンプル時刻はセグメント先頭 = 0 始まり
        }

        if (m_State != State_Stopped)
        {
            StartDemuxThread();
        }
        // 停止中は開始位置・NewSegment 予定時刻だけ記録し、次の Pause/Run で反映する。
    }

    AribLog("Seek: target=%lld ms, offset=%lld bytes",
            static_cast<long long>(target / 10000),
            static_cast<long long>(offset));
    return S_OK;
}

STDMETHODIMP CAribTsSource::GetPositions(LONGLONG* pCurrent, LONGLONG* pStop)
{
    if (pCurrent != nullptr)
    {
        *pCurrent = m_currentPosition.load();
    }
    if (pStop != nullptr)
    {
        *pStop = m_duration;
    }
    return S_OK;
}

STDMETHODIMP CAribTsSource::GetAvailable(LONGLONG* pEarliest, LONGLONG* pLatest)
{
    if (pEarliest != nullptr)
    {
        *pEarliest = 0;
    }
    if (pLatest != nullptr)
    {
        *pLatest = m_duration;
    }
    return S_OK;
}

STDMETHODIMP CAribTsSource::SetRate(double dRate)
{
    if (!(dRate >= 0.125 && dRate <= 8.0))
    {
        return E_INVALIDARG;
    }

    const double oldRate = m_rate.load();
    if (std::abs(dRate - oldRate) < 1e-6)
    {
        return S_OK;
    }

    m_rate.store(dRate);
    AribLog("SetRate: %.3f -> %.3f (state=%d)", oldRate, dRate, static_cast<int>(m_State));

    // 再生・一時停止中にレートが変更された場合、現在位置でセグメントを切り替えて
    // 下流デコーダ・レンダラへ新しいレート（NewSegment）とタイムスタンプスケールを即座に反映する。
    if (m_loaded && m_State != State_Stopped)
    {
        LONGLONG cur = m_currentPosition.load();
        return SetPositions(&cur, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning);
    }
    return S_OK;
}

STDMETHODIMP CAribTsSource::GetRate(double* pdRate)
{
    CheckPointer(pdRate, E_POINTER);
    *pdRate = m_rate.load();
    return S_OK;
}

STDMETHODIMP CAribTsSource::GetPreroll(LONGLONG* pllPreroll)
{
    CheckPointer(pllPreroll, E_POINTER);
    *pllPreroll = 0;
    return S_OK;
}

// ---------------------------------------------------------------------------
// IAMStreamSelect（MPC-BE のトラック一覧・W キー・字幕「表示する」連携）
// ---------------------------------------------------------------------------

namespace
{
    struct StreamSelectEntry
    {
        DWORD group = 0;
        bool isNoSubtitles = false;
        LCID lcid = 0;
        const wchar_t* name = L"";
        const CMediaType* mt = nullptr;
        CSourceOutPin* pin = nullptr;
    };

    LPWSTR AllocCoTaskWideString(const wchar_t* src)
    {
        if (src == nullptr)
        {
            return nullptr;
        }
        const size_t count = wcslen(src) + 1;
        LPWSTR dst = static_cast<LPWSTR>(CoTaskMemAlloc(count * sizeof(WCHAR)));
        if (dst != nullptr)
        {
            wcscpy_s(dst, count, src);
        }
        return dst;
    }
}

STDMETHODIMP CAribTsSource::Count(DWORD* pcStreams)
{
    CheckPointer(pcStreams, E_POINTER);
    if (!m_loaded)
    {
        *pcStreams = 0;
        return S_OK;
    }
    DWORD count = 0;
    if (m_selection.hasVideo) ++count;
    if (m_selection.hasAudio) ++count;
    if (m_selection.hasCaption) count += 2; // Japanese (ARIB Caption) + No subtitles
    *pcStreams = count;
    return S_OK;
}

STDMETHODIMP CAribTsSource::Info(long lIndex, AM_MEDIA_TYPE** ppmt, DWORD* pdwFlags,
                                 LCID* plcid, DWORD* pdwGroup, LPWSTR* ppszName,
                                 IUnknown** ppObject, IUnknown** ppUnk)
{
    if (!m_loaded || lIndex < 0)
    {
        return E_INVALIDARG;
    }

    std::vector<StreamSelectEntry> entries;
    if (m_selection.hasVideo)
    {
        StreamSelectEntry e;
        e.group = 0;
        e.name = (m_selection.videoStreamType == 0x24) ? L"Video (HEVC)" : L"Video (MPEG-2)";
        e.mt = !m_videoTypes.empty() ? &m_videoTypes[0] : nullptr;
        e.pin = m_pins[0];
        entries.push_back(e);
    }
    if (m_selection.hasAudio)
    {
        StreamSelectEntry e;
        e.group = 1;
        e.lcid = 0x0411; // Japanese
        e.name = L"Japanese (AAC)";
        e.mt = !m_audioTypes.empty() ? &m_audioTypes[0] : nullptr;
        e.pin = m_pins[1];
        entries.push_back(e);
    }
    if (m_selection.hasCaption)
    {
        StreamSelectEntry cap;
        cap.group = 2;
        cap.lcid = 0x0411; // Japanese
        cap.name = L"Japanese (ARIB Caption)";
        cap.mt = !m_captionTypes.empty() ? &m_captionTypes[0] : nullptr;
        cap.pin = m_pins[2];
        entries.push_back(cap);

        StreamSelectEntry noSub;
        noSub.group = 2;
        noSub.isNoSubtitles = true;
        noSub.lcid = 0;
        noSub.name = L"No subtitles";
        noSub.mt = nullptr;
        noSub.pin = nullptr;
        entries.push_back(noSub);
    }

    if (static_cast<size_t>(lIndex) >= entries.size())
    {
        return S_FALSE;
    }

    const StreamSelectEntry& item = entries[static_cast<size_t>(lIndex)];

    if (ppmt != nullptr)
    {
        *ppmt = (item.mt != nullptr) ? CreateMediaType(item.mt) : nullptr;
    }
    if (pdwFlags != nullptr)
    {
        if (item.group == 2)
        {
            const bool enabled = m_captionEnabled.load();
            *pdwFlags = (item.isNoSubtitles ? !enabled : enabled) ? AMSTREAMSELECTINFO_ENABLED : 0;
        }
        else
        {
            *pdwFlags = AMSTREAMSELECTINFO_ENABLED;
        }
    }
    if (plcid != nullptr)
    {
        *plcid = item.lcid;
    }
    if (pdwGroup != nullptr)
    {
        *pdwGroup = item.group;
    }
    if (ppszName != nullptr)
    {
        *ppszName = AllocCoTaskWideString(item.name);
        if (*ppszName == nullptr)
        {
            return E_OUTOFMEMORY;
        }
    }
    if (ppObject != nullptr)
    {
        if (item.pin != nullptr)
        {
            item.pin->AddRef();
            *ppObject = static_cast<IPin*>(item.pin);
        }
        else
        {
            *ppObject = nullptr;
        }
    }
    if (ppUnk != nullptr)
    {
        *ppUnk = nullptr;
    }
    return S_OK;
}

STDMETHODIMP CAribTsSource::Enable(long lIndex, DWORD dwFlags)
{
    if (!m_loaded || lIndex < 0)
    {
        return E_INVALIDARG;
    }

    long cur = 0;
    long videoIdx = -1;
    long audioIdx = -1;
    long captionIdx = -1;
    long noSubIdx = -1;
    if (m_selection.hasVideo) videoIdx = cur++;
    if (m_selection.hasAudio) audioIdx = cur++;
    if (m_selection.hasCaption)
    {
        captionIdx = cur++;
        noSubIdx = cur++;
    }

    if (lIndex >= cur)
    {
        return E_INVALIDARG;
    }

    if (lIndex == videoIdx || lIndex == audioIdx)
    {
        AribLog("IAMStreamSelect::Enable(index=%ld, flags=0x%lX) [video/audio]", lIndex, dwFlags);
        return S_OK;
    }

    bool newEnabled = m_captionEnabled.load();
    if (lIndex == captionIdx)
    {
        newEnabled = ((dwFlags & AMSTREAMSELECTENABLE_ENABLE) != 0);
    }
    else if (lIndex == noSubIdx)
    {
        newEnabled = ((dwFlags & AMSTREAMSELECTENABLE_ENABLE) == 0);
    }

    const bool oldEnabled = m_captionEnabled.exchange(newEnabled);
    AribLog("IAMStreamSelect::Enable(index=%ld, flags=0x%lX): caption %d -> %d",
            lIndex, dwFlags, oldEnabled ? 1 : 0, newEnabled ? 1 : 0);

    if (oldEnabled && !newEnabled && m_pins[2] != nullptr && m_pins[2]->IsConnected() && m_State != State_Stopped)
    {
        // 表示中の字幕を即座に消去する（映像・音声ピンには触れない）
        m_pins[2]->SendBeginFlush();
        m_pins[2]->FlushQueue();
        m_pins[2]->SendEndFlush();
    }
    return S_OK;
}
