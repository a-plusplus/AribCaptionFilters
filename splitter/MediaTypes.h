#pragma once
// MediaTypes.h
// 各ピンのメディアタイプ構築と、映像シーケンスヘッダ / ADTS ヘッダの解析。
// 手本は 2026-11-13 に LAV Splitter の出力ピンから採取した値
// （DESIGN_PHASE1A_SPLITTER.md §4）。

#include <streams.h>
#include <vector>
#include "TsDemux.h"
#include "AribCaptionType.h"

// LAV が列挙した音声・映像サブタイプ（uuids.h には無いので自前で持つ）。
// MEDIASUBTYPE_ADTS 相当 {53544441-0000-0010-8000-00AA00389B71}
extern const GUID kAribSubtypeAdts;
// MEDIASUBTYPE_MPEG_ADTS_AAC 相当 {00001600-0000-0010-8000-00AA00389B71}
extern const GUID kAribSubtypeMpegAdtsAac;
// MEDIASUBTYPE_HEVC 相当 {43564548-0000-0010-8000-00AA00389B71} ("HEVC")
extern const GUID kAribSubtypeHevc;

// 映像シーケンスヘッダから拾った情報。
struct VideoFormatInfo
{
    bool valid = false;
    BYTE streamType = 0x02; // 0x02 = MPEG-2 Video, 0x24 = HEVC (H.265)
    int width = 0;
    int height = 0;
    int darNum = 16; // 表示アスペクト比（DAR）の分子/分母
    int darDen = 9;
    REFERENCE_TIME avgTimePerFrame = 333667; // 29.97fps 相当が既定
    DWORD profile = 4; // profile_and_level_indication の生値（LAV の採取値と同方式）
    DWORD level = 4;
    std::vector<BYTE> sequenceHeader; // MPEG-2: 00 00 01 B3.. / HEVC: Annex-B VPS+SPS+PPS
};

// ES バイト列からシーケンスヘッダ（MPEG-2）または VPS/SPS/PPS（HEVC）を探して解析する。
bool ExtractVideoFormat(const BYTE* es, size_t length, VideoFormatInfo& out, BYTE streamType = 0x02);

// 音声（AAC）の形式情報。既定値は S1 の採取値。
struct AudioFormatInfo
{
    int channels = 2;
    int sampleRate = 48000;
    int avgBytesPerSec = 18022; // 144 kbit/s 相当（LAV 採取値）
    int firstFrameLength = 0;   // 最初の ADTS フレーム長（参考値）
};

// ADTS ヘッダを解析する。同期ワード (0xFFF) が無ければ false。
bool ParseAdtsHeader(const BYTE* data, size_t length, AudioFormatInfo& out);

// 各ピンが列挙するメディアタイプを構築する（優先順）。
void BuildVideoMediaTypes(const VideoFormatInfo& vf, std::vector<CMediaType>& out);
void BuildAudioMediaTypes(const AudioFormatInfo& af, std::vector<CMediaType>& out);
void BuildCaptionMediaType(const TsSelection& sel, std::vector<CMediaType>& out);
