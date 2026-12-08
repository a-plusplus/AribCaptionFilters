// dllmain.cpp
// AribCaptionRenderer.ax の COM 登録定型 (AMovieSetup)。
// DirectShow Filters カテゴリに MERIT_NORMAL で登録し、
// MEDIATYPE_Subtitle / MEDIASUBTYPE_ARIB_CAPTION_PES を受理する。

#include <streams.h>
#include "AribCaptionRenderer.h"
#include "AribCaptionType.h"

#ifndef MERIT_NORMAL
#define MERIT_NORMAL 0x600000
#endif

namespace
{
    wchar_t kPinNameCaption[] = L"Caption";

    const AMOVIESETUP_MEDIATYPE kCaptionPinTypes[] = {
        { &kMediaTypeSubtitle, &MEDIASUBTYPE_ARIB_CAPTION_PES },
    };

    const AMOVIESETUP_PIN kPins[] = {
        // pwszName, bRendered, bOutput, bZero, bMany, clsConnectsToFilter, pwszConnectsToPin, nMediaTypes, lpMediaType
        { kPinNameCaption, TRUE, FALSE, FALSE, FALSE, &CLSID_NULL, nullptr, 1, kCaptionPinTypes },
    };

    const AMOVIESETUP_FILTER kFilterInfo = {
        &CLSID_AribCaptionRenderer,
        L"Arib Caption Renderer",
        MERIT_NORMAL,
        1,
        kPins,
    };
}

CFactoryTemplate g_Templates[] = {
    {
        L"Arib Caption Renderer",
        &CLSID_AribCaptionRenderer,
        CAribCaptionRenderer::CreateInstance,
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

extern "C" BOOL WINAPI DllEntryPoint(HINSTANCE hInstance, ULONG ulReason, LPVOID pv);

extern "C" BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD dwReason, LPVOID lpReserved)
{
    return DllEntryPoint(hInstance, dwReason, lpReserved);
}
