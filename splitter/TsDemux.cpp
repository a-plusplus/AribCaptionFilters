// TsDemux.cpp
#include "TsDemux.h"
#include "Log.h"
#include <algorithm>
#include <cstring>

// ---------------------------------------------------------------------------
// TS パケットヘッダ解析
// ---------------------------------------------------------------------------

bool ParseTsPacket(const BYTE* packet, TsPacketView& view)
{
    view = TsPacketView();
    if (packet == nullptr || packet[0] != 0x47)
    {
        return false;
    }

    view.payloadUnitStart = (packet[1] & 0x40) != 0;
    view.pid = static_cast<WORD>(((packet[1] & 0x1F) << 8) | packet[2]);
    view.scrambled = (packet[3] & 0xC0) != 0;

    const int adaptationControl = (packet[3] >> 4) & 0x03;
    if (adaptationControl == 0)
    {
        return false; // 予約値
    }

    int offset = 4;
    if (adaptationControl & 0x02)
    {
        offset += 1 + packet[4]; // adaptation_field_length
    }
    if (offset > 188)
    {
        return false;
    }
    if (adaptationControl & 0x01)
    {
        view.hasPayload = true;
        view.payload = packet + offset;
        view.payloadLength = 188 - offset;
    }
    return true;
}

// ---------------------------------------------------------------------------
// CTsFileReader
// ---------------------------------------------------------------------------

CTsFileReader::~CTsFileReader()
{
    Close();
}

bool CTsFileReader::Open(const wchar_t* path)
{
    Close();

    m_hFile = CreateFileW(path, GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_WRITE,
                          nullptr, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                          nullptr);
    if (m_hFile == INVALID_HANDLE_VALUE)
    {
        AribLog("Reader: CreateFile failed (err=%lu)", GetLastError());
        return false;
    }

    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(m_hFile, &size) || size.QuadPart < 188)
    {
        AribLog("Reader: file too small or GetFileSizeEx failed");
        Close();
        return false;
    }
    m_fileSize = size.QuadPart;

    // 先頭を読んでパケットサイズと同期位置を検出する。
    BYTE head[188 * 4 + 16];
    DWORD read = 0;
    if (!ReadFile(m_hFile, head, sizeof(head), &read, nullptr) || read < 188 * 2)
    {
        AribLog("Reader: cannot read file head");
        Close();
        return false;
    }

    if (head[0] == 0x47 && head[188] == 0x47 && head[376] == 0x47)
    {
        m_packetSize = 188;
        m_skip = 0;
    }
    else if (read >= 192 * 2 + 4 && head[4] == 0x47 && head[196] == 0x47 && head[388] == 0x47)
    {
        m_packetSize = 192;
        m_skip = 4;
    }
    else
    {
        AribLog("Reader: TS sync byte pattern not found (not a TS file?)");
        Close();
        return false;
    }

    // 読み位置を先頭へ戻し、バッファを空にする。
    LARGE_INTEGER zero = {};
    SetFilePointerEx(m_hFile, zero, nullptr, FILE_BEGIN);
    m_buffer.clear();
    m_cursor = 0;
    m_eof = false;

    AribLog("Reader: opened, size=%lld, packetSize=%d, skip=%d",
            static_cast<long long>(m_fileSize), m_packetSize, m_skip);
    return true;
}

void CTsFileReader::Close()
{
    if (m_hFile != INVALID_HANDLE_VALUE)
    {
        CloseHandle(m_hFile);
        m_hFile = INVALID_HANDLE_VALUE;
    }
    m_buffer.clear();
    m_cursor = 0;
    m_eof = false;
}

bool CTsFileReader::FillBuffer()
{
    // 未消費分を先頭へ詰めてから続きを読む。
    if (m_cursor > 0)
    {
        m_buffer.erase(m_buffer.begin(), m_buffer.begin() + static_cast<std::ptrdiff_t>(m_cursor));
        m_cursor = 0;
    }
    const size_t oldSize = m_buffer.size();
    const size_t chunk = static_cast<size_t>(m_packetSize) * 1024;
    m_buffer.resize(oldSize + chunk);
    DWORD read = 0;
    if (!ReadFile(m_hFile, m_buffer.data() + oldSize, static_cast<DWORD>(chunk), &read, nullptr))
    {
        m_buffer.resize(oldSize);
        return false;
    }
    m_buffer.resize(oldSize + read);
    if (read == 0)
    {
        m_eof = true;
        return false;
    }
    return true;
}

bool CTsFileReader::NextPacket(const BYTE** ppPacket)
{
    if (ppPacket == nullptr || m_hFile == INVALID_HANDLE_VALUE)
    {
        return false;
    }

    for (;;)
    {
        const size_t available = m_buffer.size() - m_cursor;
        if (available >= static_cast<size_t>(m_packetSize))
        {
            const BYTE* frame = m_buffer.data() + m_cursor;
            if (frame[m_skip] == 0x47)
            {
                *ppPacket = frame + m_skip;
                m_cursor += static_cast<size_t>(m_packetSize);
                return true;
            }
            // 同期が外れている。1 バイトずつずらして次の同期を探す。
            m_cursor += 1;
            continue;
        }
        if (m_eof)
        {
            return false;
        }
        if (!FillBuffer() && m_buffer.size() - m_cursor < static_cast<size_t>(m_packetSize))
        {
            return false;
        }
    }
}

bool CTsFileReader::SeekToPacketOffset(int64_t byteOffset)
{
    if (m_hFile == INVALID_HANDLE_VALUE || byteOffset < 0)
    {
        return false;
    }
    // フレーム整列を保つため packetSize の倍数へ切り下げる。
    byteOffset = (byteOffset / m_packetSize) * m_packetSize;

    LARGE_INTEGER pos = {};
    pos.QuadPart = byteOffset;
    if (!SetFilePointerEx(m_hFile, pos, nullptr, FILE_BEGIN))
    {
        return false;
    }
    m_buffer.clear();
    m_cursor = 0;
    m_eof = false;
    return true;
}

// ---------------------------------------------------------------------------
// CTsDemux（PAT/PMT）
// ---------------------------------------------------------------------------

void CTsDemux::Reset()
{
    m_programs.clear();
    m_sectionByPid.clear();
    m_selection = TsSelection();
}

bool CTsDemux::FeedSection(WORD pid, const BYTE* payload, int payloadLength, bool pusi,
                           std::vector<BYTE>& sectionOut)
{
    SectionAssembler& sa = m_sectionByPid[pid];

    if (pusi)
    {
        const int pointerField = payload[0];
        int pos = 1;

        // pointer_field 分は直前セクションの残り。組み立て中なら完成を試みる。
        if (sa.inProgress && pointerField > 0 && pos + pointerField <= payloadLength)
        {
            sa.data.insert(sa.data.end(), payload + pos, payload + pos + pointerField);
            if (sa.data.size() >= 3)
            {
                const size_t total = 3 + (((sa.data[1] & 0x0F) << 8) | sa.data[2]);
                if (sa.data.size() >= total)
                {
                    sectionOut.assign(sa.data.begin(), sa.data.begin() + static_cast<std::ptrdiff_t>(total));
                    sa.data.clear();
                    sa.inProgress = false;
                    // 残りのバイト（新セクションの開始）は次回に回す。
                    // PAT/PMT は 1 パケットに収まるのが普通で、この経路は稀。
                    // TODO(M2): 複数セクションが 1 パケットに詰まったケースの完全対応。
                    return true;
                }
            }
        }

        pos += pointerField;
        if (pos >= payloadLength || payload[pos] == 0xFF)
        {
            return false; // スタッフィングのみ
        }
        sa.data.assign(payload + pos, payload + payloadLength);
        sa.inProgress = true;
    }
    else
    {
        if (!sa.inProgress)
        {
            return false;
        }
        sa.data.insert(sa.data.end(), payload, payload + payloadLength);
    }

    if (sa.data.size() >= 3)
    {
        const size_t total = 3 + (((sa.data[1] & 0x0F) << 8) | sa.data[2]);
        if (total >= 3 && sa.data.size() >= total)
        {
            sectionOut.assign(sa.data.begin(), sa.data.begin() + static_cast<std::ptrdiff_t>(total));
            sa.data.clear();
            sa.inProgress = false;
            return true;
        }
    }
    return false;
}

void CTsDemux::OnPat(const BYTE* section, int length)
{
    if (length < 12 || section[0] != 0x00)
    {
        return;
    }
    const int sectionLength = ((section[1] & 0x0F) << 8) | section[2];
    const int end = (std::min)(length, 3 + sectionLength - 4); // 末尾 CRC 4 バイトを除く

    for (int pos = 8; pos + 4 <= end; pos += 4)
    {
        const int programNumber = (section[pos] << 8) | section[pos + 1];
        const WORD pid = static_cast<WORD>(((section[pos + 2] & 0x1F) << 8) | section[pos + 3]);
        if (programNumber == 0)
        {
            continue; // NIT PID は対象外
        }
        bool exists = false;
        for (const auto& prog : m_programs)
        {
            if (prog.programNumber == programNumber && prog.pmtPid == pid)
            {
                exists = true;
                break;
            }
        }
        if (!exists)
        {
            TsProgramInfo info;
            info.programNumber = programNumber;
            info.pmtPid = pid;
            m_programs.push_back(info);
            AribLog("PAT: program %d, PMT PID 0x%04X", programNumber, pid);
        }
    }
}

void CTsDemux::OnPmt(WORD pmtPid, const BYTE* section, int length)
{
    if (length < 12 || section[0] != 0x02)
    {
        return;
    }
    TsProgramInfo* target = nullptr;
    for (auto& prog : m_programs)
    {
        if (prog.pmtPid == pmtPid)
        {
            target = &prog;
            break;
        }
    }
    if (target == nullptr)
    {
        return;
    }

    const int sectionLength = ((section[1] & 0x0F) << 8) | section[2];
    const int end = (std::min)(length, 3 + sectionLength - 4); // CRC を除く

    target->programNumber = (section[3] << 8) | section[4];
    target->pcrPid = static_cast<WORD>(((section[8] & 0x1F) << 8) | section[9]);
    const int programInfoLength = ((section[10] & 0x0F) << 8) | section[11];

    target->streams.clear();
    int pos = 12 + programInfoLength;
    while (pos + 5 <= end)
    {
        TsEsInfo es;
        es.streamType = section[pos];
        es.pid = static_cast<WORD>(((section[pos + 1] & 0x1F) << 8) | section[pos + 2]);
        const int esInfoLength = ((section[pos + 3] & 0x0F) << 8) | section[pos + 4];

        int dpos = pos + 5;
        const int dend = (std::min)(end, dpos + esInfoLength);
        while (dpos + 2 <= dend)
        {
            const BYTE tag = section[dpos];
            const int dlen = section[dpos + 1];
            if (dpos + 2 + dlen > dend)
            {
                break;
            }
            const BYTE* desc = section + dpos + 2;
            if (tag == 0x52 && dlen >= 1)
            {
                // ストリーム識別記述子 (ARIB STD-B10): 本体 1 バイトが component_tag。
                // 地デジの PMT では component_tag はこちらに載る。
                // S1 実測 (2026-11-15): 映像=0x00, 音声=0x10,
                // 字幕 (PID 0x130)=0x30, 文字スーパー (PID 0x138)=0x38。
                es.hasComponentTag = true;
                es.componentTag = desc[0];
            }
            else if (tag == 0x50 && dlen >= 3)
            {
                // コンポーネント記述子 (ARIB STD-B10):
                //   [0]=reserved/stream_content, [1]=component_type,
                //   [2]=component_tag, [3..5]=ISO 639 言語コード
                // （旧コードは [1] の component_type を component_tag と誤読していた）
                es.hasComponentTag = true;
                es.componentTag = desc[2];
                if (dlen >= 6 && es.language[0] == '\0')
                {
                    es.language[0] = static_cast<char>(desc[3]);
                    es.language[1] = static_cast<char>(desc[4]);
                    es.language[2] = static_cast<char>(desc[5]);
                    es.language[3] = '\0';
                }
            }
            else if (tag == 0xFD && dlen >= 2)
            {
                // データコンポーネント記述子 (ARIB, tag 0xFD):
                // data_component_id (2 バイト)。S1 では字幕・文字スーパーとも
                // 0x0008 で区別できないため、識別は component_tag で行う。
                es.hasDataComponentId = true;
                es.dataComponentId = (desc[0] << 8) | desc[1];
            }
            else if (tag == 0x0A && dlen >= 3)
            {
                // ISO 639 言語記述子: 先頭 3 バイトが言語コード
                es.language[0] = static_cast<char>(desc[0]);
                es.language[1] = static_cast<char>(desc[1]);
                es.language[2] = static_cast<char>(desc[2]);
                es.language[3] = '\0';
            }
            dpos += 2 + dlen;
        }

        target->streams.push_back(es);
        pos += 5 + esInfoLength;
    }

    target->pmtReceived = true;
    AribLog("PMT: program %d, PCR PID 0x%04X, ES count %u",
            target->programNumber, target->pcrPid,
            static_cast<unsigned int>(target->streams.size()));
    for (const auto& es : target->streams)
    {
        AribLog("  ES: type 0x%02X, PID 0x%04X, componentTag %s0x%02X, dataComp %s0x%04X, lang '%s'",
                es.streamType, es.pid,
                es.hasComponentTag ? "" : "(none) ",
                es.hasComponentTag ? es.componentTag : 0,
                es.hasDataComponentId ? "" : "(none) ",
                es.hasDataComponentId ? es.dataComponentId : 0,
                es.language);
    }
}

bool CTsDemux::TrySelect()
{
    if (m_selection.valid || m_programs.empty())
    {
        return m_selection.valid;
    }

    bool allPmtReceived = true;
    const TsProgramInfo* firstReceived = nullptr;
    const TsProgramInfo* firstWithCaption = nullptr;

    for (const auto& prog : m_programs)
    {
        if (!prog.pmtReceived)
        {
            allPmtReceived = false;
            continue;
        }
        if (firstReceived == nullptr)
        {
            firstReceived = &prog;
        }
        for (const auto& es : prog.streams)
        {
            if (es.streamType == 0x06 && es.hasComponentTag &&
                es.componentTag >= 0x30 && es.componentTag <= 0x37)
            {
                firstWithCaption = &prog;
                break;
            }
        }
        if (firstWithCaption != nullptr)
        {
            break;
        }
    }

    const TsProgramInfo* chosen = nullptr;
    if (firstWithCaption != nullptr)
    {
        chosen = firstWithCaption; // 字幕 ES を持つ最初の番組を即決する
    }
    else if (allPmtReceived && firstReceived != nullptr)
    {
        chosen = firstReceived; // 字幕が無い TS では最初の番組
    }
    if (chosen == nullptr)
    {
        return false;
    }

    TsSelection sel;
    sel.valid = true;
    sel.programNumber = chosen->programNumber;
    sel.pmtPid = chosen->pmtPid;
    sel.pcrPid = chosen->pcrPid;

    for (const auto& es : chosen->streams)
    {
        if (!sel.hasVideo && (es.streamType == 0x02 || es.streamType == 0x24))
        {
            sel.hasVideo = true;
            sel.videoPid = es.pid;
            sel.videoStreamType = es.streamType;
        }
        else if (!sel.hasAudio && es.streamType == 0x0F)
        {
            sel.hasAudio = true;
            sel.audioPid = es.pid;
            sel.audioStreamType = es.streamType;
        }
        else if (!sel.hasCaption && es.streamType == 0x06 && es.hasComponentTag &&
                 es.componentTag >= 0x30 && es.componentTag <= 0x37)
        {
            sel.hasCaption = true;
            sel.captionPid = es.pid;
            sel.captionComponentTag = es.componentTag;
            memcpy(sel.captionLanguage, es.language, sizeof(sel.captionLanguage));
        }
        // component_tag 0x38-0x3F（文字スーパー）は MVP 対象外。ピンを作らない。
    }

    m_selection = sel;
    AribLog("Selected program %d (PMT PID 0x%04X): video=%s PID 0x%04X (type=0x%02X), "
            "audio=%s PID 0x%04X, caption=%s PID 0x%04X",
            sel.programNumber, sel.pmtPid,
            sel.hasVideo ? "yes" : "no", sel.videoPid, sel.videoStreamType,
            sel.hasAudio ? "yes" : "no", sel.audioPid,
            sel.hasCaption ? "yes" : "no", sel.captionPid);
    return true;
}

bool CTsDemux::FeedSiPacket(const BYTE* packet)
{
    TsPacketView view;
    if (!ParseTsPacket(packet, view) || !view.hasPayload || view.payloadLength <= 0)
    {
        return m_selection.valid;
    }

    const bool isPat = (view.pid == 0x0000);
    bool isPmt = false;
    if (!isPat)
    {
        for (const auto& prog : m_programs)
        {
            if (prog.pmtPid == view.pid)
            {
                isPmt = true;
                break;
            }
        }
    }
    if (!isPat && !isPmt)
    {
        return m_selection.valid;
    }

    std::vector<BYTE> section;
    if (FeedSection(view.pid, view.payload, view.payloadLength, view.payloadUnitStart, section))
    {
        if (isPat)
        {
            OnPat(section.data(), static_cast<int>(section.size()));
        }
        else
        {
            OnPmt(view.pid, section.data(), static_cast<int>(section.size()));
        }
        TrySelect();
    }
    return m_selection.valid;
}

bool CTsDemux::FinalizeSelection()
{
    if (m_selection.valid)
    {
        return true;
    }
    if (TrySelect())
    {
        return true; // 全 PMT 受信済みだった場合
    }
    // 字幕持ち番組が受信済みなら TrySelect が即決しているはずなので、
    // ここに来た時点で「受信済み番組に字幕は無い」。受信済みの最初の番組を選ぶ。
    // TrySelect を単一番組のリストで呼ぶことで選択の組み立てを共通化する。
    for (const auto& prog : m_programs)
    {
        if (!prog.pmtReceived)
        {
            continue;
        }
        std::vector<TsProgramInfo> saved = m_programs;
        m_programs.clear();
        m_programs.push_back(prog);
        if (TrySelect())
        {
            return true;
        }
        m_programs = saved;
        return false;
    }
    return false;
}
