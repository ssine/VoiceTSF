# Third-party notices

## Metasequoia IME (水杉输入法)

The audio capture and speech recognition implementation in `src/asr/` was
adapted from the `voice-input` module of MetasequoiaImeServer, originally
published at <https://github.com/Metasequoia-Ime/MetasequoiaImeServer>.
Credit goes to the Metasequoia IME contributors. The upstream voice project
is now available as [MetasequoiaVoiceInput](https://github.com/metasequoiaime/MetasequoiaVoiceInput).

VoiceTSF integrates capture with Windows TSF, changes audio buffering and
cancellation, and implements streaming recognition, local editing and context
management. This is an independent, modified distribution maintained by ssine.
The first public release is dated 2026-12-18. Distributed under
[GNU GPL version 3](LICENSE). The upstream project does not endorse this build.

## Build dependencies

The release includes code built from these dependencies. Original notices
and license texts accompany the Windows distribution.

| Component | License | Source revision |
| --- | --- | --- |
| miniaudio 0.11.24 | [MIT No Attribution, alternative 2](licenses/miniaudio.txt) | [13d161b](https://github.com/mackron/miniaudio/tree/13d161bc8d856ad61ae46b798bbeffc0f49808e8) |
| nlohmann/json 3.11.3 | [MIT](licenses/nlohmann-json.txt) | [9cca280](https://github.com/nlohmann/json/tree/9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03) |
| zlib 1.3.1 | [zlib](licenses/zlib.txt) | [51b7f2a](https://github.com/madler/zlib/tree/51b7f2abdade71cd9bb0e7a373ef2610ec6f9daf) |

## Corresponding source

Each [public release](https://github.com/ssine/VoiceTSF/releases) provides a
matching source bundle with the VoiceTSF code, build scripts and dependency
sources. Build instructions are in `docs/build.md`. Windows, the Windows
SDK and the Microsoft compiler are separate prerequisites.
