#pragma once
// AribCaptionType.h
// ARIB 字幕ピンのメディアタイプ定義。
// AribTsSource（スプリッタ側）と Phase 1b の字幕フィルタ側で共有する前提の
// ヘッダなので、このファイルは単体で完結させ、DirectShow BaseClasses への
// 依存を持たせないこと。
//
// 字幕ピンの仕様（DESIGN_PHASE1A_SPLITTER.md §4）:
//   majortype  : MEDIATYPE_Subtitle（下記 kMediaTypeSubtitle で同値を自前定義）
//   subtype    : MEDIASUBTYPE_ARIB_CAPTION_PES（下記、新規採番）
//   formattype : FORMAT_None（フォーマットブロック自体は下記構造体を載せる）
//   サンプル   : PES 単位で 1 サンプル。ペイロードは PES ヘッダを除いた
//                字幕データ部分（data_identifier 0x80 から始まる）

#include <guiddef.h>

// {56081E96-AC75-48B7-9D92-0FBDB5E8A921}
extern const GUID MEDIASUBTYPE_ARIB_CAPTION_PES;

// {E487EB08-6B26-4BE9-9DD3-993434D313FD}
// MEDIATYPE_Subtitle と同値の GUID。SDK の uuids.h にはこの名前が無いため、
// 値だけ合わせて自前で持つ（実体は MediaTypes.cpp）。
extern const GUID kMediaTypeSubtitle;

// 字幕ピンのフォーマットブロック。
// スプリッタが Load 時に PMT から拾えた情報を詰めて渡す。
// 受け手（字幕フィルタ）は未知のフィールドを無視すること。
struct ARIB_CAPTION_FORMAT
{
    DWORD dwStructSize;     // sizeof(ARIB_CAPTION_FORMAT)
    DWORD dwProfile;        // 0 = Profile A, 1 = Profile C
                            // TODO(M1): 現状は地上波想定で常に 0 (Profile A)。
                            // 管理データからの厳密な判定は Phase 1b で行う。
    DWORD dwProgramNumber;  // PMT の program_number（例: 1024）
    DWORD dwCaptionPid;     // 字幕 ES の PID（例: 0x130）
    DWORD dwComponentTag;   // コンポーネント記述子の component_tag（0x30-0x37）
    char  szLanguage[4];    // ISO 639 言語コード 3 文字 + NUL（例: "jpn"）
};
