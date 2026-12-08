#pragma once
// SubRenderIntf.h
// Standard SubRenderIntf COM interfaces (v1.0.8 compatible) for decoupled
// subtitle rendering between a Subtitle Provider (e.g. XySubFilter,
// AribCaptionRenderer) and a Video Renderer Consumer (e.g. EVR-CP,
// MPC Video Renderer, madVR).
//
// Interface IIDs and vtable layouts match the public SubRenderIntf.h specification.

#include <unknwn.h>
#include <windef.h>
#include <strmif.h>

#ifndef __ISubRenderOptions_INTERFACE_DEFINED__
#define __ISubRenderOptions_INTERFACE_DEFINED__

// {7CFD3728-235E-4430-9A2D-9F25F426BD70}
DEFINE_GUID(IID_ISubRenderOptions,
    0x7cfd3728, 0x235e, 0x4430, 0x9a, 0x2d, 0x9f, 0x25, 0xf4, 0x26, 0xbd, 0x70);

DECLARE_INTERFACE_IID_(ISubRenderOptions, IUnknown, "7CFD3728-235E-4430-9A2D-9F25F426BD70")
{
    STDMETHOD(GetBool)(LPCSTR field, bool* value) PURE;
    STDMETHOD(GetInt)(LPCSTR field, int* value) PURE;
    STDMETHOD(GetSize)(LPCSTR field, SIZE* value) PURE;
    STDMETHOD(GetRect)(LPCSTR field, RECT* value) PURE;
    STDMETHOD(GetUlonglong)(LPCSTR field, ULONGLONG* value) PURE;
    STDMETHOD(GetDouble)(LPCSTR field, double* value) PURE;
    STDMETHOD(GetString)(LPCSTR field, LPWSTR* value, int* chars) PURE;
    STDMETHOD(GetBin)(LPCSTR field, LPVOID* value, int* size) PURE;

    STDMETHOD(SetBool)(LPCSTR field, bool value) PURE;
    STDMETHOD(SetInt)(LPCSTR field, int value) PURE;
    STDMETHOD(SetSize)(LPCSTR field, SIZE value) PURE;
    STDMETHOD(SetRect)(LPCSTR field, RECT value) PURE;
    STDMETHOD(SetUlonglong)(LPCSTR field, ULONGLONG value) PURE;
    STDMETHOD(SetDouble)(LPCSTR field, double value) PURE;
    STDMETHOD(SetString)(LPCSTR field, LPWSTR value, int chars) PURE;
    STDMETHOD(SetBin)(LPCSTR field, LPVOID value, int size) PURE;
};

#endif // __ISubRenderOptions_INTERFACE_DEFINED__

#ifndef __ISubRenderFrame_INTERFACE_DEFINED__
#define __ISubRenderFrame_INTERFACE_DEFINED__

// {81746AB5-9407-4B43-A014-1FAAC340F973}
DEFINE_GUID(IID_ISubRenderFrame,
    0x81746ab5, 0x9407, 0x4b43, 0xa0, 0x14, 0x1f, 0xaa, 0xc3, 0x40, 0xf9, 0x73);

DECLARE_INTERFACE_IID_(ISubRenderFrame, IUnknown, "81746AB5-9407-4B43-A014-1FAAC340F973")
{
    STDMETHOD(GetOutputRect)(RECT* outputRect) PURE;
    STDMETHOD(GetClipRect)(RECT* clipRect) PURE;
    STDMETHOD(GetBitmapCount)(int* count) PURE;
    STDMETHOD(GetBitmap)(int index, ULONGLONG* id, POINT* position, SIZE* size, LPCVOID* pixels, int* pitch) PURE;
};

#endif // __ISubRenderFrame_INTERFACE_DEFINED__

#ifndef __ISubRenderProvider_INTERFACE_DEFINED__
#define __ISubRenderProvider_INTERFACE_DEFINED__

// {20752113-C883-455A-BA7B-ABA4E9115CA8}
DEFINE_GUID(IID_ISubRenderProvider,
    0x20752113, 0xc883, 0x455a, 0xba, 0x7b, 0xab, 0xa4, 0xe9, 0x11, 0x5c, 0xa8);

DECLARE_INTERFACE_IID_(ISubRenderProvider, ISubRenderOptions, "20752113-C883-455A-BA7B-ABA4E9115CA8")
{
    STDMETHOD(RequestFrame)(REFERENCE_TIME start, REFERENCE_TIME stop, LPVOID context) PURE;
    STDMETHOD(Disconnect)(void) PURE;
};

#endif // __ISubRenderProvider_INTERFACE_DEFINED__

#ifndef __ISubRenderConsumer_INTERFACE_DEFINED__
#define __ISubRenderConsumer_INTERFACE_DEFINED__

// {9DF90966-FE9F-4F0E-881E-DAF8A572D900}
DEFINE_GUID(IID_ISubRenderConsumer,
    0x9df90966, 0xfe9f, 0x4f0e, 0x88, 0x1e, 0xda, 0xf8, 0xa5, 0x72, 0xd9, 0x00);

DECLARE_INTERFACE_IID_(ISubRenderConsumer, ISubRenderOptions, "9DF90966-FE9F-4F0E-881E-DAF8A572D900")
{
    STDMETHOD(GetMerit)(ULONG* merit) PURE;
    STDMETHOD(Connect)(ISubRenderProvider* subtitleRenderer) PURE;
    STDMETHOD(Disconnect)(void) PURE;
    STDMETHOD(DeliverFrame)(REFERENCE_TIME start, REFERENCE_TIME stop, LPVOID context, ISubRenderFrame* subtitleFrame) PURE;
};

#endif // __ISubRenderConsumer_INTERFACE_DEFINED__

#ifndef __ISubRenderConsumer2_INTERFACE_DEFINED__
#define __ISubRenderConsumer2_INTERFACE_DEFINED__

// {1A1737C8-2BF8-4BEA-97EA-3AB4FA8F7AC9}
DEFINE_GUID(IID_ISubRenderConsumer2,
    0x1a1737c8, 0x2bf8, 0x4bea, 0x97, 0xea, 0x3a, 0xb4, 0xfa, 0x8f, 0x7a, 0xc9);

DECLARE_INTERFACE_IID_(ISubRenderConsumer2, ISubRenderConsumer, "1A1737C8-2BF8-4BEA-97EA-3AB4FA8F7AC9")
{
    STDMETHOD(Clear)(REFERENCE_TIME clearNewerThan = 0) PURE;
};

#endif // __ISubRenderConsumer2_INTERFACE_DEFINED__
