// dllmain.cpp
// COM 登録の定型（AMovieSetup）。設計 §6 の安全策に従い:
//   - フィルタは DirectShow カテゴリに MERIT_NORMAL (0x600000) で登録する
//   - .ts 拡張子の関連付け（Media Type\Extensions）は登録しない。
//     テストは GSN の Insert Filter と MPC-BE の外部フィルタ Prefer で行う

#include <streams.h>
#include "AribTsSource.h"
#include "MediaTypes.h"
#include "AribCaptionType.h"

#ifndef MERIT_NORMAL
#define MERIT_NORMAL 0x600000
#endif

namespace
{
    // AMOVIESETUP_PIN::pwszName は LPWSTR（非 const）なので書き込み可能な配列で渡す。
    wchar_t kPinNameVideo[] = L"Video";
    wchar_t kPinNameAudio[] = L"Audio";
    wchar_t kPinNameCaption[] = L"Caption";

    const AMOVIESETUP_MEDIATYPE kVideoPinTypes[] = {
        { &MEDIATYPE_Video, &MEDIASUBTYPE_MPEG2_VIDEO },
        { &MEDIATYPE_Video, &kAribSubtypeHevc },
    };
    const AMOVIESETUP_MEDIATYPE kAudioPinTypes[] = {
        { &MEDIATYPE_Audio, &kAribSubtypeAdts },
        { &MEDIATYPE_Audio, &kAribSubtypeMpegAdtsAac },
    };
    const AMOVIESETUP_MEDIATYPE kCaptionPinTypes[] = {
        { &kMediaTypeSubtitle, &MEDIASUBTYPE_ARIB_CAPTION_PES },
    };

    const AMOVIESETUP_PIN kPins[] = {
        // pwszName, bRendered, bOutput, bZero, bMany, clsConnectsToFilter, pwszConnectsToPin, nMediaTypes, lpMediaType
        { kPinNameVideo, FALSE, TRUE, FALSE, FALSE, &CLSID_NULL, nullptr, 2, kVideoPinTypes },
        { kPinNameAudio, FALSE, TRUE, FALSE, FALSE, &CLSID_NULL, nullptr, 2, kAudioPinTypes },
        { kPinNameCaption, FALSE, TRUE, FALSE, FALSE, &CLSID_NULL, nullptr, 1, kCaptionPinTypes },
    };

    const AMOVIESETUP_FILTER kFilterInfo = {
        &CLSID_AribTsSource,
        L"Arib TS Splitter",
        MERIT_NORMAL,
        3,
        kPins,
    };
}

// BaseClasses の dllentry が参照するファクトリ表。
CFactoryTemplate g_Templates[] = {
    {
        L"Arib TS Splitter",
        &CLSID_AribTsSource,
        CAribTsSource::CreateInstance,
        nullptr,
        &kFilterInfo,
    },
};
int g_cTemplates = static_cast<int>(sizeof(g_Templates) / sizeof(g_Templates[0]));

STDAPI DllRegisterServer()
{
    return AMovieDllRegisterServer2(TRUE);
}

STDAPI DllUnregisterServer()
{
    return AMovieDllRegisterServer2(FALSE);
}

// 現行 Windows-classic-samples の BaseClasses には AMovieDllMain が無く、
// 代わりに dllentry.cpp が DllEntryPoint を提供する（DllInitClasses や
// g_hInst の設定はそちらが行う）。CRT の初期化（静的オブジェクトや
// std::thread のため）を通したいので、既定のエントリポイントのまま、
// 自前の DllMain から DllEntryPoint へ転送する。
extern "C" BOOL WINAPI DllEntryPoint(HINSTANCE hInstance, ULONG ulReason, LPVOID pv);

extern "C" BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD dwReason, LPVOID lpReserved)
{
    return DllEntryPoint(hInstance, dwReason, lpReserved);
}
