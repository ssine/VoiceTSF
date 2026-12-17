#pragma once

#include <windows.h>

namespace voice_tsf_poc {

// {2B78F506-3DC8-49E3-92D3-DF6EAA2D7C48}
inline constexpr CLSID kTextServiceClsid = {
    0x2b78f506,
    0x3dc8,
    0x49e3,
    {0x92, 0xd3, 0xdf, 0x6e, 0xaa, 0x2d, 0x7c, 0x48},
};

// {65F8B832-C0F7-414E-A915-84B4E88C4EB7}
inline constexpr GUID kProfileGuid = {
    0x65f8b832,
    0xc0f7,
    0x414e,
    {0xa9, 0x15, 0x84, 0xb4, 0xe8, 0x8c, 0x4e, 0xb7},
};

// {E2217EFF-EC88-4012-8548-9A6B20E88E75}
inline constexpr GUID kEnglishProfileGuid = {
    0xe2217eff,
    0xec88,
    0x4012,
    {0x85, 0x48, 0x9a, 0x6b, 0x20, 0xe8, 0x8e, 0x75},
};

// {7EB97632-2076-4E8D-965D-22F8178456F0}
inline constexpr GUID kDisplayAttributeGuid = {
    0x7eb97632,
    0x2076,
    0x4e8d,
    {0x96, 0x5d, 0x22, 0xf8, 0x17, 0x84, 0x56, 0xf0},
};

// {13A016DF-560B-46CD-947A-4C3AF1E0E35D}
inline constexpr GUID kTipCapImmersiveSupportGuid = {
    0x13a016df,
    0x560b,
    0x46cd,
    {0x94, 0x7a, 0x4c, 0x3a, 0xf1, 0xe0, 0xe3, 0x5d},
};

// {25504FB4-7BAB-4BC1-9C69-CF81890F0EF5}
inline constexpr GUID kTipCapSystraySupportGuid = {
    0x25504fb4,
    0x7bab,
    0x4bc1,
    {0x9c, 0x69, 0xcf, 0x81, 0x89, 0x0f, 0x0e, 0xf5},
};

inline constexpr LANGID kLanguageId = MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED);
inline constexpr LANGID kEnglishLanguageId = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);

struct LanguageProfileConfig {
    LANGID language_id;
    GUID profile_guid;
};

inline constexpr LanguageProfileConfig kLanguageProfiles[] = {
    {kLanguageId, kProfileGuid},
    {kEnglishLanguageId, kEnglishProfileGuid},
};

inline bool IsSupportedLanguageProfile(LANGID language_id, REFGUID profile_guid) {
    for (const auto &profile : kLanguageProfiles) {
        if (language_id == profile.language_id &&
            IsEqualGUID(profile_guid, profile.profile_guid)) {
            return true;
        }
    }
    return false;
}

inline bool IsSupportedLanguage(LANGID language_id) {
    for (const auto &profile : kLanguageProfiles) {
        if (language_id == profile.language_id) {
            return true;
        }
    }
    return false;
}

inline constexpr wchar_t kServiceDescription[] = L"Voice TSF";

} // namespace voice_tsf_poc
