#pragma once
// PesAssembler.h
// 1 つの PID について、TS パケットのペイロード列から PES を再組立する。
//
// - PUSI=1 のペイロードが PES の開始（先頭は 00 00 01 + stream_id）。
// - PES ヘッダを解析して PTS/DTS を取り出し、ペイロードはヘッダを除いた
//   部分だけを返す（映像/音声は ES、字幕は data_identifier 0x80 から）。
// - PES_packet_length が 0 でない PES は、その長さで切り取る
//   （末尾のスタッフィングを payload に混ぜない）。
// - 完成した PES は次の PUSI 到着時、長さ到達時、または Flush() で渡す。

#include <windows.h>
#include <cstdint>
#include <functional>
#include <vector>

struct PesPacket
{
    BYTE streamId = 0;
    bool hasPts = false;
    int64_t pts90k = 0; // 90kHz 単位、33bit 値（折り返し処理は呼び出し側）
    bool hasDts = false;
    int64_t dts90k = 0;
    std::vector<BYTE> payload; // PES ヘッダ除去後のペイロード
};

using PesCallback = std::function<void(const PesPacket&)>;

class CPesAssembler
{
public:
    CPesAssembler() = default;

    void Reset();

    // TS パケット 1 個分のペイロード（アダプテーションフィールド除去済み）を渡す。
    // payloadLen が 0 のパケット（アダプテーションのみ）は無視される。
    void Feed(const BYTE* payload, int payloadLen, bool payloadUnitStart, const PesCallback& cb);

    // ストリーム終端で未完成の PES があれば吐き出す。
    void Flush(const PesCallback& cb);

    bool InPes() const { return m_inPes; }

private:
    void Emit(const PesCallback& cb);
    bool ParseHeaderIfReady(); // m_stage が十分溜まったらヘッダを解析する

    bool m_inPes = false;       // PES の開始コードを確認済み
    bool m_headerParsed = false;
    int m_headerTotal = 0;      // PES ヘッダ全体のバイト数（解析後に確定）
    int64_t m_pesTotalSize = -1; // PES 全体のバイト数。-1 = 長さ不定（映像など）
    int64_t m_consumed = 0;     // 現 PES で消費したバイト数（ヘッダ含む）

    std::vector<BYTE> m_stage;  // ヘッダ解析前に一時溜める領域
    PesPacket m_current;        // 組み立て中の PES
};
