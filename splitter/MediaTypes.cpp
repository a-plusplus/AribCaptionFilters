// MediaTypes.cpp
#include "MediaTypes.h"
#include "Log.h"
#include <mmreg.h>    // MPEG1WAVEFORMAT（mpegtype.h が参照するので dvdmedia.h より先に）
#include <dvdmedia.h> // MPEG2VIDEOINFO
#include <algorithm>
#include <cstddef>
#include <cstring>

// {53544441-0000-0010-8000-00AA00389B71}  "ADTS"
const GUID kAribSubtypeAdts =
    { 0x53544441, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
// {00001600-0000-0010-8000-00AA00389B71}  WAVE_FORMAT_MPEG_ADTS_AAC 相当
const GUID kAribSubtypeMpegAdtsAac =
    { 0x00001600, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
// {43564548-0000-0010-8000-00AA00389B71}  "HEVC"
const GUID kAribSubtypeHevc =
    { 0x43564548, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
// {56081E96-AC75-48B7-9D92-0FBDB5E8A921}  AribCaptionType.h で宣言
const GUID MEDIASUBTYPE_ARIB_CAPTION_PES =
    { 0x56081e96, 0xac75, 0x48b7, { 0x9D, 0x92, 0x0F, 0xBD, 0xB5, 0xE8, 0xA9, 0x21 } };
// {E487EB08-6B26-4BE9-9DD3-993434D313FD}  MEDIATYPE_Subtitle と同値。AribCaptionType.h で宣言
const GUID kMediaTypeSubtitle =
    { 0xe487eb08, 0x6b26, 0x4be9, { 0x9d, 0xd3, 0x99, 0x34, 0x34, 0xd3, 0x13, 0xfd } };

namespace
{
    // 00 00 01 xx の開始コードを探す。見つからなければ -1。
    int FindStartCode(const BYTE* data, size_t length, size_t from, BYTE code)
    {
        if (length < 4)
        {
            return -1;
        }
        for (size_t i = from; i + 4 <= length; ++i)
        {
            if (data[i] == 0x00 && data[i + 1] == 0x00 && data[i + 2] == 0x01 && data[i + 3] == code)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    }
    // ビット単位リーダ（HEVC SPS の Exp-Golomb 復号用）
    class BitReader
    {
    public:
        BitReader(const BYTE* data, size_t size) : m_data(data), m_sizeBits(size * 8) {}

        bool ReadBits(int n, uint32_t& out)
        {
            out = 0;
            if (n < 0 || n > 32 || m_bitPos + static_cast<size_t>(n) > m_sizeBits)
            {
                return false;
            }
            for (int i = 0; i < n; ++i)
            {
                const size_t byteIdx = m_bitPos >> 3;
                const int bitShift = 7 - static_cast<int>(m_bitPos & 7);
                out = (out << 1) | ((m_data[byteIdx] >> bitShift) & 1U);
                ++m_bitPos;
            }
            return true;
        }

        bool SkipBits(int n)
        {
            if (n < 0 || m_bitPos + static_cast<size_t>(n) > m_sizeBits)
            {
                return false;
            }
            m_bitPos += static_cast<size_t>(n);
            return true;
        }

        bool ReadUE(uint32_t& out)
        {
            int leadingZeros = 0;
            uint32_t bit = 0;
            while (ReadBits(1, bit) && bit == 0)
            {
                ++leadingZeros;
                if (leadingZeros > 31)
                {
                    return false;
                }
            }
            if (bit == 0)
            {
                return false;
            }
            if (leadingZeros == 0)
            {
                out = 0;
                return true;
            }
            uint32_t suffix = 0;
            if (!ReadBits(leadingZeros, suffix))
            {
                return false;
            }
            out = ((1U << leadingZeros) - 1U) + suffix;
            return true;
        }

    private:
        const BYTE* m_data = nullptr;
        size_t m_sizeBits = 0;
        size_t m_bitPos = 0;
    };

    bool ParseHevcSps(const BYTE* nalPayload, size_t payloadLen, VideoFormatInfo& out)
    {
        // Emulation Prevention Bytes (00 00 03 -> 00 00) を除去して RBSP を作る
        std::vector<BYTE> rbsp;
        rbsp.reserve(payloadLen);
        for (size_t i = 0; i < payloadLen; ++i)
        {
            if (i + 2 < payloadLen && nalPayload[i] == 0x00 && nalPayload[i + 1] == 0x00 && nalPayload[i + 2] == 0x03)
            {
                rbsp.push_back(0x00);
                rbsp.push_back(0x00);
                i += 2;
            }
            else
            {
                rbsp.push_back(nalPayload[i]);
            }
        }

        BitReader br(rbsp.data(), rbsp.size());
        uint32_t vpsId = 0, maxSubLayersMinus1 = 0, temporalNesting = 0;
        if (!br.ReadBits(4, vpsId) || !br.ReadBits(3, maxSubLayersMinus1) || !br.ReadBits(1, temporalNesting))
        {
            return false;
        }

        // profile_tier_level(1, maxSubLayersMinus1)
        uint32_t profileSpace = 0, tierFlag = 0, profileIdc = 0, levelIdc = 0;
        if (!br.ReadBits(2, profileSpace) || !br.ReadBits(1, tierFlag) || !br.ReadBits(5, profileIdc))
        {
            return false;
        }
        if (!br.SkipBits(32) || !br.SkipBits(48) || !br.ReadBits(8, levelIdc))
        {
            return false;
        }

        std::vector<uint32_t> subProfilePresent(maxSubLayersMinus1, 0);
        std::vector<uint32_t> subLevelPresent(maxSubLayersMinus1, 0);
        for (uint32_t i = 0; i < maxSubLayersMinus1; ++i)
        {
            if (!br.ReadBits(1, subProfilePresent[i]) || !br.ReadBits(1, subLevelPresent[i]))
            {
                return false;
            }
        }
        if (maxSubLayersMinus1 > 0)
        {
            for (uint32_t i = maxSubLayersMinus1; i < 8; ++i)
            {
                if (!br.SkipBits(2))
                {
                    return false;
                }
            }
        }
        for (uint32_t i = 0; i < maxSubLayersMinus1; ++i)
        {
            if (subProfilePresent[i] && !br.SkipBits(88))
            {
                return false;
            }
            if (subLevelPresent[i] && !br.SkipBits(8))
            {
                return false;
            }
        }

        uint32_t spsId = 0, chromaFormatIdc = 0, picW = 0, picH = 0, confWinFlag = 0;
        if (!br.ReadUE(spsId) || !br.ReadUE(chromaFormatIdc))
        {
            return false;
        }
        if (chromaFormatIdc == 3)
        {
            if (!br.SkipBits(1))
            {
                return false;
            }
        }
        if (!br.ReadUE(picW) || !br.ReadUE(picH) || !br.ReadBits(1, confWinFlag))
        {
            return false;
        }

        uint32_t cropL = 0, cropR = 0, cropT = 0, cropB = 0;
        if (confWinFlag)
        {
            if (!br.ReadUE(cropL) || !br.ReadUE(cropR) || !br.ReadUE(cropT) || !br.ReadUE(cropB))
            {
                return false;
            }
        }
        const uint32_t subWidthC = (chromaFormatIdc == 1 || chromaFormatIdc == 2) ? 2U : 1U;
        const uint32_t subHeightC = (chromaFormatIdc == 1) ? 2U : 1U;
        const int width = static_cast<int>(picW) - static_cast<int>((cropL + cropR) * subWidthC);
        const int height = static_cast<int>(picH) - static_cast<int>((cropT + cropB) * subHeightC);
        if (width <= 0 || height <= 0)
        {
            return false;
        }

        out.width = width;
        out.height = height;
        out.darNum = 16;
        out.darDen = 9;
        out.avgTimePerFrame = 333667; // 29.97fps 既定（デコーダは PTS 基準で表示）
        out.profile = profileIdc;
        out.level = levelIdc;
        out.valid = true;
        return true;
    }

    bool ExtractHevcVideoFormat(const BYTE* es, size_t length, VideoFormatInfo& out)
    {
        out = VideoFormatInfo();
        out.streamType = 0x24;

        // Annex-B 開始コード (00 00 01 または 00 00 00 01) で NAL ユニットを列挙する
        struct NalSpan { size_t startCodePos; size_t nalPos; size_t endPos; BYTE nalType; };
        std::vector<NalSpan> nals;
        size_t pos = 0;
        while (pos + 4 <= length)
        {
            int sc = FindStartCode(es, length, pos, 0);
            (void)sc;
            // 汎用 00 00 01 探索
            size_t found = length;
            for (size_t i = pos; i + 3 <= length; ++i)
            {
                if (es[i] == 0x00 && es[i + 1] == 0x00 && es[i + 2] == 0x01)
                {
                    found = i;
                    break;
                }
            }
            if (found >= length || found + 5 > length)
            {
                break;
            }
            const size_t scPos = (found > 0 && es[found - 1] == 0x00) ? (found - 1) : found;
            const size_t nalStart = found + 3;
            const BYTE nalType = static_cast<BYTE>((es[nalStart] >> 1) & 0x3F);
            if (!nals.empty())
            {
                nals.back().endPos = scPos;
            }
            nals.push_back({ scPos, nalStart, length, nalType });
            pos = nalStart + 2;
        }

        bool gotSps = false;
        std::vector<BYTE> vps, sps, pps;
        for (const auto& n : nals)
        {
            if (n.endPos <= n.nalPos + 2)
            {
                continue;
            }
            if (n.nalType == 32 && vps.empty())
            {
                vps.assign(es + n.startCodePos, es + n.endPos);
            }
            else if (n.nalType == 33 && !gotSps)
            {
                sps.assign(es + n.startCodePos, es + n.endPos);
                gotSps = ParseHevcSps(es + n.nalPos + 2, n.endPos - (n.nalPos + 2), out);
            }
            else if (n.nalType == 34 && pps.empty())
            {
                pps.assign(es + n.startCodePos, es + n.endPos);
            }
            if (!vps.empty() && gotSps && !pps.empty())
            {
                break;
            }
        }

        if (gotSps)
        {
            out.sequenceHeader.clear();
            out.sequenceHeader.insert(out.sequenceHeader.end(), vps.begin(), vps.end());
            out.sequenceHeader.insert(out.sequenceHeader.end(), sps.begin(), sps.end());
            out.sequenceHeader.insert(out.sequenceHeader.end(), pps.begin(), pps.end());
        }
        return out.valid;
    }
}

bool ExtractVideoFormat(const BYTE* es, size_t length, VideoFormatInfo& out, BYTE streamType)
{
    if (streamType == 0x24)
    {
        return ExtractHevcVideoFormat(es, length, out);
    }

    out = VideoFormatInfo();
    out.streamType = streamType;

    const int seqPos = FindStartCode(es, length, 0, 0xB3);
    if (seqPos < 0 || static_cast<size_t>(seqPos) + 8 > length)
    {
        return false;
    }
    const BYTE* seq = es + seqPos;

    out.width = (static_cast<int>(seq[4]) << 4) | (seq[5] >> 4);
    out.height = ((static_cast<int>(seq[5]) & 0x0F) << 8) | seq[6];
    const int aspectCode = seq[7] >> 4;
    const int frameRateCode = seq[7] & 0x0F;

    switch (aspectCode)
    {
    case 1: out.darNum = 1; out.darDen = 1; break;      // 画素アスペクト 1:1
    case 2: out.darNum = 4; out.darDen = 3; break;      // DAR 4:3
    case 3: out.darNum = 16; out.darDen = 9; break;     // DAR 16:9
    case 4: out.darNum = 221; out.darDen = 100; break;  // DAR 2.21:1
    default: out.darNum = 16; out.darDen = 9; break;
    }

    // frame_rate_code → (分子, 分母) fps
    static const int kFpsNum[] = { 0, 24000, 24, 25, 30000, 30, 50, 60000, 60 };
    static const int kFpsDen[] = { 1, 1001, 1, 1, 1001, 1, 1, 1001, 1 };
    if (frameRateCode >= 1 && frameRateCode <= 8)
    {
        out.avgTimePerFrame = (static_cast<REFERENCE_TIME>(UNITS) * kFpsDen[frameRateCode]
                               + kFpsNum[frameRateCode] / 2) / kFpsNum[frameRateCode];
    }

    // シーケンス拡張 (B5, ext id = 1) から profile/level を拾う。
    // blob の終端はピクチャ開始コード (00) の直前。無ければ ES 末尾（上限 2048）。
    size_t blobEnd = (std::min)(length, static_cast<size_t>(seqPos) + 2048);
    // 開始コードを 1 個ずつ走査する。
    for (size_t scan = static_cast<size_t>(seqPos) + 4; scan + 4 <= length;)
    {
        int found = -1;
        BYTE foundCode = 0;
        for (size_t i = scan; i + 4 <= length; ++i)
        {
            if (es[i] == 0x00 && es[i + 1] == 0x00 && es[i + 2] == 0x01)
            {
                found = static_cast<int>(i);
                foundCode = es[i + 3];
                break;
            }
        }
        if (found < 0)
        {
            break;
        }
        if (foundCode == 0x00)
        {
            blobEnd = static_cast<size_t>(found); // ピクチャ開始の直前で切る
            break;
        }
        if (foundCode == 0xB5 && static_cast<size_t>(found) + 6 <= length &&
            (es[found + 4] >> 4) == 1)
        {
            // シーケンス拡張: 次バイトが profile_and_level_indication。
            // エスケープビット (bit7) が立っている場合は拡張形式なので対象外。
            const BYTE pli = es[found + 5];
            if ((pli & 0x80) == 0)
            {
                out.profile = (pli >> 4) & 0x07;
                out.level = pli & 0x0F;
            }
        }
        scan = static_cast<size_t>(found) + 4;
        if (scan - static_cast<size_t>(seqPos) > 2048)
        {
            blobEnd = (std::min)(length, static_cast<size_t>(seqPos) + 2048);
            break;
        }
    }

    out.sequenceHeader.assign(es + seqPos, es + blobEnd);
    out.valid = (out.width > 0 && out.height > 0);
    return out.valid;
}

bool ParseAdtsHeader(const BYTE* data, size_t length, AudioFormatInfo& out)
{
    if (data == nullptr || length < 7)
    {
        return false;
    }
    // 同期ワード 0xFFF (12bit) + layer == 00 (bits 2-1) を検証して偽同期を弾く
    if (data[0] != 0xFF || (data[1] & 0xF6) != 0xF0)
    {
        return false;
    }
    static const int kSampleRates[] = {
        96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050,
        16000, 12000, 11025, 8000, 7350, 0, 0, 0
    };
    const int sfIndex = (data[2] >> 2) & 0x0F;
    if (kSampleRates[sfIndex] <= 0)
    {
        return false; // 無効なサンプリング周波数
    }
    const int frameLength = ((data[3] & 0x03) << 11) | (data[4] << 3) | (data[5] >> 5);
    if (frameLength < 7 || frameLength > 8192)
    {
        return false; // 異常なフレーム長
    }
    out.sampleRate = kSampleRates[sfIndex];
    const int channels = ((data[2] & 0x01) << 2) | (data[3] >> 6);
    if (channels > 0 && channels <= 7)
    {
        out.channels = (channels == 7) ? 8 : channels;
    }
    out.firstFrameLength = frameLength;
    return true;
}

void BuildVideoMediaTypes(const VideoFormatInfo& vf, std::vector<CMediaType>& out)
{
    out.clear();

    VideoFormatInfo v = vf;
    if (!v.valid)
    {
        AribLog("BuildVideoMediaType: sequence header missing (type=0x%02X), using fallback values", v.streamType);
        v.width = (v.streamType == 0x24) ? 1920 : 1440;
        v.height = 1080;
        v.darNum = 16;
        v.darDen = 9;
        v.avgTimePerFrame = 333667;
        v.profile = (v.streamType == 0x24) ? 1 : 4;
        v.level = (v.streamType == 0x24) ? 120 : 4;
        v.sequenceHeader.clear();
    }

    if (v.streamType == 0x24)
    {
        // HEVC (H.265) Annex-B ストリーム:
        // 第 1 候補: MEDIASUBTYPE_HEVC + FORMAT_VideoInfo2 (MPC Video Decoder / LAV Video Decoder 標準)
        {
            CMediaType mt;
            mt.SetType(&MEDIATYPE_Video);
            mt.SetSubtype(&kAribSubtypeHevc);
            mt.SetFormatType(&FORMAT_VideoInfo2);
            mt.SetTemporalCompression(TRUE);
            mt.SetSampleSize(1);
            mt.bFixedSizeSamples = FALSE;

            BYTE* pbFormat = mt.AllocFormatBuffer(sizeof(VIDEOINFOHEADER2));
            if (pbFormat != nullptr)
            {
                ZeroMemory(pbFormat, sizeof(VIDEOINFOHEADER2));
                VIDEOINFOHEADER2* vih2 = reinterpret_cast<VIDEOINFOHEADER2*>(pbFormat);
                vih2->rcSource = { 0, 0, v.width, v.height };
                vih2->rcTarget = vih2->rcSource;
                vih2->AvgTimePerFrame = v.avgTimePerFrame;
                vih2->dwPictAspectRatioX = static_cast<DWORD>(v.darNum);
                vih2->dwPictAspectRatioY = static_cast<DWORD>(v.darDen);

                BITMAPINFOHEADER& bih = vih2->bmiHeader;
                bih.biSize = sizeof(BITMAPINFOHEADER);
                bih.biWidth = v.width;
                bih.biHeight = v.height;
                bih.biPlanes = 1;
                bih.biBitCount = 24;
                bih.biCompression = MAKEFOURCC('H', 'E', 'V', 'C');
                bih.biSizeImage = static_cast<DWORD>(v.width * v.height * 3 / 2);

                out.push_back(mt);
            }
        }

        // 第 2 候補: MEDIASUBTYPE_HEVC + FORMAT_MPEG2_VIDEO (Annex-B VPS+SPS+PPS 格納)
        {
            CMediaType mt;
            mt.SetType(&MEDIATYPE_Video);
            mt.SetSubtype(&kAribSubtypeHevc);
            mt.SetFormatType(&FORMAT_MPEG2_VIDEO);
            mt.SetTemporalCompression(TRUE);
            mt.SetSampleSize(1);
            mt.bFixedSizeSamples = FALSE;

            const ULONG cbSeq = static_cast<ULONG>(v.sequenceHeader.size());
            const ULONG cbFormat = static_cast<ULONG>(offsetof(MPEG2VIDEOINFO, dwSequenceHeader)) + cbSeq;
            BYTE* pbFormat = mt.AllocFormatBuffer(cbFormat);
            if (pbFormat != nullptr)
            {
                ZeroMemory(pbFormat, cbFormat);
                MPEG2VIDEOINFO* pvi = reinterpret_cast<MPEG2VIDEOINFO*>(pbFormat);
                pvi->hdr.rcSource = { 0, 0, v.width, v.height };
                pvi->hdr.rcTarget = pvi->hdr.rcSource;
                pvi->hdr.AvgTimePerFrame = v.avgTimePerFrame;
                pvi->hdr.dwPictAspectRatioX = static_cast<DWORD>(v.darNum);
                pvi->hdr.dwPictAspectRatioY = static_cast<DWORD>(v.darDen);

                BITMAPINFOHEADER& bih = pvi->hdr.bmiHeader;
                bih.biSize = sizeof(BITMAPINFOHEADER);
                bih.biWidth = v.width;
                bih.biHeight = v.height;
                bih.biPlanes = 1;
                bih.biBitCount = 24;
                bih.biCompression = MAKEFOURCC('H', 'E', 'V', 'C');
                bih.biSizeImage = static_cast<DWORD>(v.width * v.height * 3 / 2);

                pvi->cbSequenceHeader = cbSeq;
                pvi->dwProfile = v.profile;
                pvi->dwLevel = v.level;
                if (cbSeq > 0)
                {
                    memcpy(reinterpret_cast<BYTE*>(pvi->dwSequenceHeader),
                           v.sequenceHeader.data(), cbSeq);
                }
                out.push_back(mt);
            }
        }
        return;
    }

    CMediaType mt;
    mt.SetType(&MEDIATYPE_Video);
    mt.SetSubtype(&MEDIASUBTYPE_MPEG2_VIDEO);
    mt.SetFormatType(&FORMAT_MPEG2_VIDEO);
    mt.SetTemporalCompression(TRUE);
    mt.SetSampleSize(1);
    mt.bFixedSizeSamples = FALSE; // SetFixedSizeSamples(FALSE) 相当（現行 BaseClasses の CMediaType には無い）

    const ULONG cbSeq = static_cast<ULONG>(v.sequenceHeader.size());
    const ULONG cbFormat = static_cast<ULONG>(offsetof(MPEG2VIDEOINFO, dwSequenceHeader)) + cbSeq;
    BYTE* pbFormat = mt.AllocFormatBuffer(cbFormat);
    if (pbFormat == nullptr)
    {
        return;
    }
    ZeroMemory(pbFormat, cbFormat);

    MPEG2VIDEOINFO* pvi = reinterpret_cast<MPEG2VIDEOINFO*>(pbFormat);
    pvi->hdr.rcSource.left = 0;
    pvi->hdr.rcSource.top = 0;
    pvi->hdr.rcSource.right = v.width;
    pvi->hdr.rcSource.bottom = v.height;
    pvi->hdr.rcTarget = pvi->hdr.rcSource;
    pvi->hdr.dwBitRate = 0;
    pvi->hdr.dwBitErrorRate = 0;
    pvi->hdr.AvgTimePerFrame = v.avgTimePerFrame;
    pvi->hdr.dwPictAspectRatioX = static_cast<DWORD>(v.darNum);
    pvi->hdr.dwPictAspectRatioY = static_cast<DWORD>(v.darDen);

    BITMAPINFOHEADER& bih = pvi->hdr.bmiHeader;
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = v.width;
    bih.biHeight = v.height;
    bih.biPlanes = 1;
    bih.biBitCount = 12; // MPEG-2 4:2:0（LAV 採取値に合わせる）
    bih.biCompression = 0;
    bih.biSizeImage = static_cast<DWORD>(v.width * v.height * 3 / 2);

    pvi->dwStartTimeCode = 0;
    pvi->cbSequenceHeader = cbSeq;
    pvi->dwProfile = v.profile;
    pvi->dwLevel = v.level;
    pvi->dwFlags = 0;
    if (cbSeq > 0)
    {
        memcpy(reinterpret_cast<BYTE*>(pvi->dwSequenceHeader),
               v.sequenceHeader.data(), cbSeq);
    }

    out.push_back(mt);
}

void BuildAudioMediaTypes(const AudioFormatInfo& af, std::vector<CMediaType>& out)
{
    out.clear();

    // LAV が列挙した優先順そのまま: 第 1 候補 ADTS (0x4441)、第 2 候補 MPEG_ADTS_AAC (0x1600)。
    const GUID subtypes[2] = { kAribSubtypeAdts, kAribSubtypeMpegAdtsAac };
    const WORD formatTags[2] = { 0x4441, 0x1600 };

    for (int i = 0; i < 2; ++i)
    {
        CMediaType mt;
        mt.SetType(&MEDIATYPE_Audio);
        mt.SetSubtype(&subtypes[i]);
        mt.SetFormatType(&FORMAT_WaveFormatEx);
        mt.bFixedSizeSamples = TRUE; // SetFixedSizeSamples(TRUE) 相当（同上）
        mt.SetTemporalCompression(FALSE);
        mt.SetSampleSize(256000); // LAV 採取値

        BYTE* pbFormat = mt.AllocFormatBuffer(sizeof(WAVEFORMATEX));
        if (pbFormat == nullptr)
        {
            continue;
        }
        ZeroMemory(pbFormat, sizeof(WAVEFORMATEX));
        WAVEFORMATEX* wfx = reinterpret_cast<WAVEFORMATEX*>(pbFormat);
        wfx->wFormatTag = formatTags[i];
        wfx->nChannels = static_cast<WORD>(af.channels);
        wfx->nSamplesPerSec = static_cast<DWORD>(af.sampleRate);
        wfx->nAvgBytesPerSec = static_cast<DWORD>(af.avgBytesPerSec);
        wfx->nBlockAlign = 1;
        wfx->wBitsPerSample = 0;
        wfx->cbSize = 0; // AudioSpecificConfig は付けない（LAV 採取値どおり）

        out.push_back(mt);
    }
}

void BuildCaptionMediaType(const TsSelection& sel, std::vector<CMediaType>& out)
{
    out.clear();
    if (!sel.hasCaption)
    {
        return;
    }

    CMediaType mt;
    mt.SetType(&kMediaTypeSubtitle);
    mt.SetSubtype(&MEDIASUBTYPE_ARIB_CAPTION_PES);
    mt.SetFormatType(&FORMAT_None);
    mt.bFixedSizeSamples = FALSE; // SetFixedSizeSamples(FALSE) 相当（同上）
    mt.SetTemporalCompression(FALSE);
    mt.SetSampleSize(0);

    BYTE* pbFormat = mt.AllocFormatBuffer(sizeof(ARIB_CAPTION_FORMAT));
    if (pbFormat == nullptr)
    {
        return;
    }
    ZeroMemory(pbFormat, sizeof(ARIB_CAPTION_FORMAT));
    ARIB_CAPTION_FORMAT* fmt = reinterpret_cast<ARIB_CAPTION_FORMAT*>(pbFormat);
    fmt->dwStructSize = sizeof(ARIB_CAPTION_FORMAT);
    fmt->dwProfile = 0; // Profile A 前提（TODO は AribCaptionType.h 参照）
    fmt->dwProgramNumber = static_cast<DWORD>(sel.programNumber);
    fmt->dwCaptionPid = sel.captionPid;
    fmt->dwComponentTag = sel.captionComponentTag;
    if (sel.captionLanguage[0] != '\0')
    {
        memcpy(fmt->szLanguage, sel.captionLanguage, sizeof(fmt->szLanguage));
    }
    else
    {
        memcpy(fmt->szLanguage, "jpn", 4);
    }

    out.push_back(mt);
}
