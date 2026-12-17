#include "tsf/display_attribute.h"

#include "tsf/guids.h"
#include "tsf/module.h"

#include <new>
#include <oleauto.h>

namespace voice_tsf_poc {
namespace {

constexpr TF_DISPLAYATTRIBUTE kInputAttribute = {
    {TF_CT_NONE, 0},
    {TF_CT_NONE, 0},
    TF_LS_DOT,
    FALSE,
    {TF_CT_NONE, 0},
    TF_ATTR_INPUT,
};

} // namespace

DisplayAttributeInfo::DisplayAttributeInfo() {
    ModuleAddRef();
}

DisplayAttributeInfo::~DisplayAttributeInfo() {
    ModuleRelease();
}

HRESULT DisplayAttributeInfo::QueryInterface(REFIID iid, void **object) {
    if (object == nullptr) {
        return E_POINTER;
    }
    *object = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_ITfDisplayAttributeInfo)) {
        *object = static_cast<ITfDisplayAttributeInfo *>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG DisplayAttributeInfo::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&ref_count_));
}

ULONG DisplayAttributeInfo::Release() {
    const LONG count = InterlockedDecrement(&ref_count_);
    if (count == 0) {
        delete this;
    }
    return static_cast<ULONG>(count);
}

HRESULT DisplayAttributeInfo::GetGUID(GUID *guid) {
    if (guid == nullptr) {
        return E_POINTER;
    }
    *guid = kDisplayAttributeGuid;
    return S_OK;
}

HRESULT DisplayAttributeInfo::GetDescription(BSTR *description) {
    if (description == nullptr) {
        return E_POINTER;
    }
    *description = SysAllocString(L"Voice TSF PoC live speech text");
    return *description == nullptr ? E_OUTOFMEMORY : S_OK;
}

HRESULT DisplayAttributeInfo::GetAttributeInfo(TF_DISPLAYATTRIBUTE *attribute) {
    if (attribute == nullptr) {
        return E_POINTER;
    }
    *attribute = kInputAttribute;
    return S_OK;
}

HRESULT DisplayAttributeInfo::SetAttributeInfo(const TF_DISPLAYATTRIBUTE *) {
    return E_NOTIMPL;
}

HRESULT DisplayAttributeInfo::Reset() {
    return S_OK;
}

DisplayAttributeEnumerator::DisplayAttributeEnumerator() {
    ModuleAddRef();
}

DisplayAttributeEnumerator::~DisplayAttributeEnumerator() {
    ModuleRelease();
}

HRESULT DisplayAttributeEnumerator::QueryInterface(REFIID iid, void **object) {
    if (object == nullptr) {
        return E_POINTER;
    }
    *object = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_IEnumTfDisplayAttributeInfo)) {
        *object = static_cast<IEnumTfDisplayAttributeInfo *>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG DisplayAttributeEnumerator::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&ref_count_));
}

ULONG DisplayAttributeEnumerator::Release() {
    const LONG count = InterlockedDecrement(&ref_count_);
    if (count == 0) {
        delete this;
    }
    return static_cast<ULONG>(count);
}

HRESULT DisplayAttributeEnumerator::Clone(IEnumTfDisplayAttributeInfo **enumerator) {
    if (enumerator == nullptr) {
        return E_POINTER;
    }
    *enumerator = nullptr;
    auto *clone = new (std::nothrow) DisplayAttributeEnumerator();
    if (clone == nullptr) {
        return E_OUTOFMEMORY;
    }
    clone->consumed_ = consumed_;
    *enumerator = clone;
    return S_OK;
}

HRESULT DisplayAttributeEnumerator::Next(ULONG count, ITfDisplayAttributeInfo **items, ULONG *fetched) {
    if (fetched != nullptr) {
        *fetched = 0;
    }
    if (count == 0) {
        return S_OK;
    }
    if (items == nullptr || (count != 1 && fetched == nullptr)) {
        return E_INVALIDARG;
    }
    for (ULONG index = 0; index < count; ++index) {
        items[index] = nullptr;
    }
    if (consumed_) {
        return S_FALSE;
    }
    auto *info = new (std::nothrow) DisplayAttributeInfo();
    if (info == nullptr) {
        return E_OUTOFMEMORY;
    }
    items[0] = info;
    consumed_ = true;
    if (fetched != nullptr) {
        *fetched = 1;
    }
    return count == 1 ? S_OK : S_FALSE;
}

HRESULT DisplayAttributeEnumerator::Reset() {
    consumed_ = false;
    return S_OK;
}

HRESULT DisplayAttributeEnumerator::Skip(ULONG count) {
    if (count == 0) {
        return S_OK;
    }
    if (consumed_) {
        return S_FALSE;
    }
    consumed_ = true;
    return count == 1 ? S_OK : S_FALSE;
}

} // namespace voice_tsf_poc
