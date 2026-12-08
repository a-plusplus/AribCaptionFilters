// PesAssembler.cpp
#include "PesAssembler.h"
#include <algorithm>

namespace
{
    // 5 バイトの PTS/DTS エンコーディングを 33bit 値に復号する。
    int64_t DecodePts(const BYTE* b)
    {
        return ((static_cast<int64_t>((b[0] >> 1) & 0x07)) << 30) |
               ((static_cast<int64_t>(b[1])) << 22) |
               ((static_cast<int64_t>((b[2] >> 1) & 0x7F)) << 15) |
               ((static_cast<int64_t>(b[3])) << 7) |
               (static_cast<int64_t>((b[4] >> 1) & 0x7F));
    }

    // オプショナルヘッダを持たない stream_id（ITU-T H.222.0 の表による）。
    bool HasNoOptionalHeader(BYTE streamId)
    {
        switch (streamId)
        {
        case 0xBC: // program_stream_map
        case 0xBE: // padding_stream
        case 0xBF: // private_stream_2
        case 0xF0: // ECM
        case 0xF1: // EMM
        case 0xF2: // DSM-CC
        case 0xF8: // H.222.1 type E
        case 0xFF: // program_stream_directory
            return true;
        default:
            return false;
        }
    }
}

void CPesAssembler::Reset()
{
    m_inPes = false;
    m_headerParsed = false;
    m_headerTotal = 0;
    m_pesTotalSize = -1;
    m_consumed = 0;
    m_stage.clear();
    m_current = PesPacket();
}

void CPesAssembler::Emit(const PesCallback& cb)
{
    // ヘッダが最後まで解析できなかった PES は壊れているので捨てる。
    if (m_headerParsed && cb)
    {
        cb(m_current);
    }
    Reset();
}

void CPesAssembler::Flush(const PesCallback& cb)
{
    if (m_inPes)
    {
        Emit(cb);
    }
}

bool CPesAssembler::ParseHeaderIfReady()
{
    if (m_headerParsed)
    {
        return true;
    }
    if (m_stage.size() < 6)
    {
        return false;
    }
    if (m_stage[0] != 0x00 || m_stage[1] != 0x00 || m_stage[2] != 0x01)
    {
        // PES の開始コードで始まっていない。以後のバイトは捨てる。
        Reset();
        return false;
    }

    const BYTE streamId = m_stage[3];
    m_current.streamId = streamId;

    const unsigned int lengthField = (static_cast<unsigned int>(m_stage[4]) << 8) | m_stage[5];
    m_pesTotalSize = (lengthField == 0) ? -1 : static_cast<int64_t>(6) + lengthField;

    if (HasNoOptionalHeader(streamId))
    {
        m_headerTotal = 6;
        m_headerParsed = true;
        return true;
    }

    if (m_stage.size() < 9)
    {
        return false;
    }
    const BYTE ptsDtsFlags = static_cast<BYTE>((m_stage[7] >> 6) & 0x03);
    const int headerDataLength = m_stage[8];
    m_headerTotal = 9 + headerDataLength;
    if (static_cast<int>(m_stage.size()) < m_headerTotal)
    {
        return false;
    }

    if (ptsDtsFlags == 0x02 || ptsDtsFlags == 0x03) // '10' = PTS only, '11' = PTS+DTS
    {
        m_current.hasPts = true;
        m_current.pts90k = DecodePts(&m_stage[9]);
    }
    if (ptsDtsFlags == 0x03 && m_headerTotal >= 19)
    {
        m_current.hasDts = true;
        m_current.dts90k = DecodePts(&m_stage[14]);
    }
    // ptsDtsFlags == 0x01 は禁止値。PTS 無しとして扱う。

    m_headerParsed = true;
    return true;
}

void CPesAssembler::Feed(const BYTE* payload, int payloadLen, bool payloadUnitStart, const PesCallback& cb)
{
    if (payload == nullptr || payloadLen <= 0)
    {
        return;
    }

    if (payloadUnitStart)
    {
        if (m_inPes)
        {
            Emit(cb); // 直前の PES を確定させる
        }
        m_inPes = true;
    }
    if (!m_inPes)
    {
        return; // PES の開始をまだ見ていない。バイトは捨てる
    }

    // PES_packet_length が判明している場合は、その範囲だけを取り込む
    // （同一 TS ペイロード内の末尾スタッフィングを混ぜない）。
    int take = payloadLen;
    if (m_pesTotalSize >= 0)
    {
        const int64_t remain = m_pesTotalSize - m_consumed;
        if (remain <= 0)
        {
            take = 0;
        }
        else if (remain < take)
        {
            take = static_cast<int>(remain);
        }
    }
    if (take <= 0)
    {
        return;
    }

    if (!m_headerParsed)
    {
        m_stage.insert(m_stage.end(), payload, payload + take);
        m_consumed += take;

        if (ParseHeaderIfReady())
        {
            // ヘッダ分を超えた分を payload へ移す。
            if (static_cast<int>(m_stage.size()) > m_headerTotal)
            {
                m_current.payload.insert(m_current.payload.end(),
                                         m_stage.begin() + m_headerTotal,
                                         m_stage.end());
            }
            m_stage.clear();

            // 長さが判明した PES で、既に取り込み過ぎていたら切り詰める。
            if (m_pesTotalSize >= 0)
            {
                const int64_t allowedPayload = m_pesTotalSize - m_headerTotal;
                if (allowedPayload >= 0 &&
                    static_cast<int64_t>(m_current.payload.size()) > allowedPayload)
                {
                    m_current.payload.resize(static_cast<size_t>(allowedPayload));
                }
            }
        }
        else if (m_stage.size() > 512)
        {
            // ヘッダは最大でも 9+255 バイト。ここまで解析できないのは壊れている。
            Reset();
            return;
        }
    }
    else
    {
        m_current.payload.insert(m_current.payload.end(), payload, payload + take);
        m_consumed += take;
    }

    if (m_pesTotalSize >= 0 && m_consumed >= m_pesTotalSize)
    {
        Emit(cb);
    }
}
