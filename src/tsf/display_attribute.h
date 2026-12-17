#pragma once

#include "tsf/msctf_compat.h"
#include <windows.h>

namespace voice_tsf_poc {

class DisplayAttributeInfo final : public ITfDisplayAttributeInfo {
  public:
    DisplayAttributeInfo();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **object) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE GetGUID(GUID *guid) override;
    HRESULT STDMETHODCALLTYPE GetDescription(BSTR *description) override;
    HRESULT STDMETHODCALLTYPE GetAttributeInfo(TF_DISPLAYATTRIBUTE *attribute) override;
    HRESULT STDMETHODCALLTYPE SetAttributeInfo(const TF_DISPLAYATTRIBUTE *attribute) override;
    HRESULT STDMETHODCALLTYPE Reset() override;

  private:
    ~DisplayAttributeInfo();

    volatile LONG ref_count_ = 1;
};

class DisplayAttributeEnumerator final : public IEnumTfDisplayAttributeInfo {
  public:
    DisplayAttributeEnumerator();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **object) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE Clone(IEnumTfDisplayAttributeInfo **enumerator) override;
    HRESULT STDMETHODCALLTYPE Next(ULONG count, ITfDisplayAttributeInfo **items, ULONG *fetched) override;
    HRESULT STDMETHODCALLTYPE Reset() override;
    HRESULT STDMETHODCALLTYPE Skip(ULONG count) override;

  private:
    ~DisplayAttributeEnumerator();

    volatile LONG ref_count_ = 1;
    bool consumed_ = false;
};

} // namespace voice_tsf_poc
