#pragma once
// TsDemux.h
// MPEG-TS の低レイヤ処理:
//   - CTsFileReader: ファイルから TS パケットを 1 個ずつ取り出す
//     （パケットサイズ 188 / 192 の検出、同期外れ時のリシンク）
//   - CTsDemux: PAT/PMT を解析して番組と ES を確定し、
//     設計 §3 の規則で再生対象の番組を選ぶ
//   - ParseTsPacket: TS パケットヘッダの解析（SI / ストリーミング共用）

#include <windows.h>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// TS パケットヘッダを解析した結果。payload はアダプテーションフィールドを
// 除いた部分を指す（元パケット内へのポインタ）。
struct TsPacketView
{
    WORD pid = 0x1FFF;
    bool payloadUnitStart = false;
    bool hasPayload = false;
    bool scrambled = false;
    const BYTE* payload = nullptr;
    int payloadLength = 0;
};

// パケット先頭（同期バイト位置）へのポインタを受け取りヘッダを解析する。
// パケット長は 188 固定で見る（192 バイト形式は呼び出し側で同期位置に合わせる）。
bool ParseTsPacket(const BYTE* packet, TsPacketView& view);

class CTsFileReader
{
public:
    CTsFileReader() = default;
    ~CTsFileReader();
    CTsFileReader(const CTsFileReader&) = delete;
    CTsFileReader& operator=(const CTsFileReader&) = delete;

    // ファイルを開き、パケットサイズ（188/192）と先頭オフセットを検出する。
    bool Open(const wchar_t* path);
    void Close();
    bool IsOpen() const { return m_hFile != INVALID_HANDLE_VALUE; }

    // 次の TS パケット（同期バイト位置）を返す。返したポインタは次の呼び出しまで有効。
    // EOF なら false。
    bool NextPacket(const BYTE** ppPacket);

    // ファイル先頭から packetSize 単位で整列したオフセットへ移動する（末尾プローブ用）。
    bool SeekToPacketOffset(int64_t byteOffset);
    int64_t FileSize() const { return m_fileSize; }
    int PacketSize() const { return m_packetSize; }

private:
    bool FillBuffer();

    HANDLE m_hFile = INVALID_HANDLE_VALUE;
    int m_packetSize = 188;
    int m_skip = 0; // パケット先頭から同期バイトまでのオフセット（192 形式では 4）
    int64_t m_fileSize = 0;

    std::vector<BYTE> m_buffer;
    size_t m_cursor = 0; // 次フレーム先頭のバッファ内位置
    bool m_eof = false;
};

// PMT 内の 1 本の ES。
struct TsEsInfo
{
    WORD pid = 0x1FFF;
    BYTE streamType = 0;
    bool hasComponentTag = false;
    BYTE componentTag = 0;     // component_tag: 主にストリーム識別記述子 (tag 0x52)、予備にコンポーネント記述子 (tag 0x50)
    bool hasDataComponentId = false;
    int dataComponentId = 0;   // データコンポーネント記述子 (tag 0xFD) の data_component_id
    char language[4] = {};     // ISO 639 言語記述子 (tag 0x0A) の先頭 3 文字 + NUL
};

struct TsProgramInfo
{
    int programNumber = 0;
    WORD pmtPid = 0x1FFF;
    bool pmtReceived = false;
    WORD pcrPid = 0x1FFF;
    std::vector<TsEsInfo> streams;
};

// 番組選択の結果（設計 §3）。
struct TsSelection
{
    bool valid = false;
    int programNumber = 0;
    WORD pmtPid = 0x1FFF;
    WORD pcrPid = 0x1FFF;

    bool hasVideo = false;
    WORD videoPid = 0x1FFF;
    BYTE videoStreamType = 0;

    bool hasAudio = false;
    WORD audioPid = 0x1FFF;
    BYTE audioStreamType = 0;

    bool hasCaption = false;
    WORD captionPid = 0x1FFF;
    BYTE captionComponentTag = 0;
    char captionLanguage[4] = {};
};

class CTsDemux
{
public:
    void Reset();

    // SI 用に TS パケットを 1 個与える。PAT/PMT 以外は無視する。
    // 番組選択が確定したら true を返す。
    bool FeedSiPacket(const BYTE* packet);

    // スキャン上限に達した場合の強制確定:
    // PMT を 1 つでも受けていれば番組を選んで true。
    bool FinalizeSelection();

    bool HasSelection() const { return m_selection.valid; }
    const TsSelection& Selection() const { return m_selection; }
    const std::vector<TsProgramInfo>& Programs() const { return m_programs; }

private:
    struct SectionAssembler
    {
        std::vector<BYTE> data;
        bool inProgress = false;
    };

    // セクションを 1 個組み立てられたら true を返し sectionOut に入れる。
    bool FeedSection(WORD pid, const BYTE* payload, int payloadLength, bool pusi,
                     std::vector<BYTE>& sectionOut);
    void OnPat(const BYTE* section, int length);
    void OnPmt(WORD pmtPid, const BYTE* section, int length);
    bool TrySelect();

    std::vector<TsProgramInfo> m_programs; // PAT の出現順
    std::map<WORD, SectionAssembler> m_sectionByPid;
    TsSelection m_selection;
};
