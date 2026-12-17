#pragma once

#include <msctf.h>

// MinGW's msctf.h intentionally exposes an older subset of TSF. These
// declarations match the Windows SDK ABI and exist only so the PoC can be
// cross-compiled in WSL. Visual Studio uses the canonical SDK declarations.

#ifndef TF_CLIENTID_NULL
#define TF_CLIENTID_NULL ((TfClientId)0)
#endif

#ifndef TF_INVALID_GUIDATOM
#define TF_INVALID_GUIDATOM ((TfGuidAtom)0)
#endif

#ifndef TF_IPPMF_FORSESSION
#define TF_IPPMF_FORPROCESS 0x10000000
#define TF_IPPMF_FORSESSION 0x20000000
#define TF_IPPMF_ENABLEPROFILE 0x00000001
#define TF_IPPMF_DISABLEPROFILE 0x00000002
#define TF_IPPMF_DONTCARECURRENTINPUTLANGUAGE 0x00000004
#endif

#if defined(__MINGW32__) && !defined(__ITfTextInputProcessorEx_INTERFACE_DEFINED__)
#define __ITfTextInputProcessorEx_INTERFACE_DEFINED__

inline constexpr IID IID_ITfTextInputProcessorEx = {
    0x6e4e2102,
    0xf9cd,
    0x433d,
    {0xb4, 0x96, 0x30, 0x3c, 0xe0, 0x3a, 0x65, 0x07},
};

struct ITfTextInputProcessorEx : public ITfTextInputProcessor {
    virtual HRESULT STDMETHODCALLTYPE ActivateEx(ITfThreadMgr *thread_manager,
                                                 TfClientId client_id,
                                                 DWORD flags) = 0;
};

#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(ITfTextInputProcessorEx,
                0x6e4e2102,
                0xf9cd,
                0x433d,
                0xb4,
                0x96,
                0x30,
                0x3c,
                0xe0,
                0x3a,
                0x65,
                0x07)
#endif
#endif

#if defined(__MINGW32__) && !defined(__ITfDisplayAttributeProvider_INTERFACE_DEFINED__)
#define __ITfDisplayAttributeProvider_INTERFACE_DEFINED__

inline constexpr IID IID_ITfDisplayAttributeProvider = {
    0xfee47777,
    0x163c,
    0x4769,
    {0x99, 0x6a, 0x6e, 0x9c, 0x50, 0xad, 0x8f, 0x54},
};

struct ITfDisplayAttributeProvider : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE EnumDisplayAttributeInfo(
        IEnumTfDisplayAttributeInfo **enumerator) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDisplayAttributeInfo(
        REFGUID guid,
        ITfDisplayAttributeInfo **info) = 0;
};

#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(ITfDisplayAttributeProvider,
                0xfee47777,
                0x163c,
                0x4769,
                0x99,
                0x6a,
                0x6e,
                0x9c,
                0x50,
                0xad,
                0x8f,
                0x54)
#endif
#endif
