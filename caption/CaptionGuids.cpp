// CaptionGuids.cpp
// AribCaptionRenderer が参照する GUID 実体を 1 箇所に集約する。

#include <initguid.h>
#include <windows.h>
#include "AribCaptionType.h"
#include "SubRenderIntf.h"

// {56081E96-AC75-48B7-9D92-0FBDB5E8A921}
const GUID MEDIASUBTYPE_ARIB_CAPTION_PES =
    { 0x56081e96, 0xac75, 0x48b7, { 0x9D, 0x92, 0x0F, 0xBD, 0xB5, 0xE8, 0xA9, 0x21 } };

// {E487EB08-6B26-4BE9-9DD3-993434D313FD}  MEDIATYPE_Subtitle と同値
const GUID kMediaTypeSubtitle =
    { 0xe487eb08, 0x6b26, 0x4be9, { 0x9d, 0xd3, 0x99, 0x34, 0x34, 0xd3, 0x13, 0xfd } };

// {8C6A2E41-9F3B-4D72-B815-3E4C9A17D502}
extern const GUID CLSID_AribCaptionRenderer =
    { 0x8c6a2e41, 0x9f3b, 0x4d72, { 0xb8, 0x15, 0x3e, 0x4c, 0x9a, 0x17, 0xd5, 0x02 } };
