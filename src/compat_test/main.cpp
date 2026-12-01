// Host-side check: maps Gunmetal.exe from disk by its PE section table and
// runs the same signature validation the ASI performs in-process. Also parses
// the shipped INI. Exit code 0 only when every feature validates.
#include "common/compatibility.h"
#include "common/config.h"
#include "common/sha256.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

namespace {

struct Section {
    std::uint32_t va, vsize, rawOffset, rawSize;
};

struct Image {
    std::vector<std::uint8_t> file;
    std::uint32_t base = 0;
    std::vector<Section> sections;
};

template <typename T> T Read(const std::vector<std::uint8_t>& f, std::size_t off) {
    T v{};
    if (off + sizeof(T) <= f.size()) std::memcpy(&v, f.data() + off, sizeof(T));
    return v;
}

bool LoadImage(const char* path, Image& img) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    img.file.assign(std::istreambuf_iterator<char>(in), {});
    if (Read<std::uint16_t>(img.file, 0) != 0x5a4d) return false;
    const auto pe = Read<std::uint32_t>(img.file, 0x3c);
    if (Read<std::uint32_t>(img.file, pe) != 0x4550) return false;
    if (Read<std::uint16_t>(img.file, pe + 4) != 0x14c) return false; // i386
    const auto sections = Read<std::uint16_t>(img.file, pe + 6);
    const auto optSize = Read<std::uint16_t>(img.file, pe + 20);
    const auto opt = pe + 24;
    if (Read<std::uint16_t>(img.file, opt) != 0x10b) return false; // PE32
    img.base = Read<std::uint32_t>(img.file, opt + 28);
    for (std::uint16_t i = 0; i < sections; ++i) {
        const auto s = opt + optSize + i * 40u;
        img.sections.push_back({Read<std::uint32_t>(img.file, s + 12), Read<std::uint32_t>(img.file, s + 8),
                                Read<std::uint32_t>(img.file, s + 20), Read<std::uint32_t>(img.file, s + 16)});
    }
    return true;
}

bool Reader(void* ctx, std::uint32_t va, std::uint8_t* out, std::size_t len) {
    const auto& img = *static_cast<const Image*>(ctx);
    const std::uint32_t rva = va - img.base;
    // Headers are mapped at the image base, file offset == RVA.
    if (!img.sections.empty() && rva + len <= img.sections.front().rawOffset && rva + len <= img.file.size()) {
        std::memcpy(out, img.file.data() + rva, len);
        return true;
    }
    for (const auto& s : img.sections) {
        if (rva >= s.va && rva + len <= s.va + std::max(s.vsize, s.rawSize)) {
            const std::size_t off = s.rawOffset + (rva - s.va);
            if (rva + len > s.va + s.rawSize || off + len > img.file.size()) return false;
            std::memcpy(out, img.file.data() + off, len);
            return true;
        }
    }
    return false;
}

// Every declared patch site must lie inside one signature (or, for IAT slots,
// match the import directory); trampoline prologues must be relocatable; no
// two sites may overlap.
bool CheckPatchSites(const Image& img) {
    bool ok = true;
    std::size_t count = 0;
    const gmhfr::PatchSite* sites = gmhfr::PatchSites(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& s = sites[i];
        for (std::size_t j = i + 1; j < count; ++j) {
            const auto& t = sites[j];
            if (s.va < t.va + t.len && t.va < s.va + s.len) {
                std::fprintf(stderr, "sites overlap: %s @%08x and %s @%08x\n", s.name, s.va, t.name, t.va);
                ok = false;
            }
        }
        if (s.kind == gmhfr::SiteKind::kImport) {
            // Each import site must be the slot of the function it replaces.
            const bool sound = s.va == gmhfr::addr::kDirectSoundCreate8Iat;
            std::uint32_t slot = 0;
            if (!gmhfr::FindImportSlot(Reader, const_cast<Image*>(&img), sound ? "dsound.dll" : "winmm.dll",
                                       sound ? "#11" : "timeGetTime", slot) ||
                slot != s.va) {
                std::fprintf(stderr, "import site %s @%08x does not match the import table\n", s.name, s.va);
                ok = false;
            }
            continue;
        }
        std::vector<std::uint8_t> expected(s.len), actual(s.len);
        if (!gmhfr::ExpectedBytes(s.va, s.len, expected.data())) {
            std::fprintf(stderr, "site %s @%08x+%u is not covered by a signature\n", s.name, s.va, s.len);
            ok = false;
            continue;
        }
        if (!Reader(const_cast<Image*>(&img), s.va, actual.data(), s.len) || actual != expected) {
            std::fprintf(stderr, "site %s @%08x: image bytes differ from its signature\n", s.name, s.va);
            ok = false;
        }
        if (s.kind == gmhfr::SiteKind::kTrampoline) {
            std::string why;
            if (!gmhfr::RelocatablePrologue(expected.data(), s.len, why)) {
                std::fprintf(stderr, "trampoline %s @%08x: %s\n", s.name, s.va, why.c_str());
                ok = false;
            }
        }
        if (s.kind == gmhfr::SiteKind::kRedirect && expected[0] != 0xe8) {
            std::fprintf(stderr, "redirect %s @%08x is not an E8 call\n", s.name, s.va);
            ok = false;
        }
    }
    // The decoder must reject what a plain copy would break.
    const std::uint8_t call[] = {0xe8, 0, 0, 0, 0}, jcc[] = {0x55, 0x74, 0x02, 0x90, 0x90}, split[] = {0x83, 0xec};
    std::string why;
    if (gmhfr::RelocatablePrologue(call, 5, why) || gmhfr::RelocatablePrologue(jcc, 5, why) ||
        gmhfr::RelocatablePrologue(split, 2, why)) {
        std::fprintf(stderr, "prologue decoder accepted a non-relocatable prologue\n");
        ok = false;
    }
    std::printf("patch sites: %zu declared, %s\n", count, ok ? "all covered" : "PROBLEMS");
    return ok;
}

// A changed byte at a patch site or a different import must disable the core.
bool NegativeImageTests(const Image& img) {
    bool ok = true;
    auto corruptAt = [&](std::uint32_t va, const char* what) {
        Image copy = img;
        const std::uint32_t rva = va - copy.base;
        for (const auto& s : copy.sections) {
            if (rva >= s.va && rva < s.va + s.rawSize) {
                copy.file[s.rawOffset + (rva - s.va)] ^= 0xff;
                break;
            }
        }
        std::string report;
        if (gmhfr::ValidateImage(Reader, &copy, report) & gmhfr::kFeatureCore) {
            std::fprintf(stderr, "negative test failed: %s still validates\n", what);
            ok = false;
        }
    };
    corruptAt(gmhfr::addr::kTickGate, "corrupted tick gate");
    // Rename the import: find "timeGetTime" in the image and change one letter.
    const char needle[] = "timeGetTime";
    for (std::size_t i = 0; i + sizeof(needle) <= img.file.size(); ++i) {
        if (std::memcmp(img.file.data() + i, needle, sizeof(needle)) == 0) {
            Image copy = img;
            copy.file[i] = 'T';
            std::string report;
            if (gmhfr::ValidateImage(Reader, &copy, report) & gmhfr::kFeatureCore) {
                std::fprintf(stderr, "negative test failed: renamed import still validates\n");
                ok = false;
            }
            break;
        }
    }
    std::printf("negative image tests: %s\n", ok ? "ok" : "FAILED");
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s Gunmetal.exe [GunMetalHFR.ini]\n", argv[0]);
        return 2;
    }
    Image img;
    if (!LoadImage(argv[1], img)) {
        std::fprintf(stderr, "not a PE32 i386 image: %s\n", argv[1]);
        return 1;
    }
    std::printf("image base %08x, %zu sections\n", img.base, img.sections.size());
    if (img.base != 0x400000) {
        std::fprintf(stderr, "unexpected image base\n");
        return 1;
    }
    std::string report;
    const auto features = gmhfr::ValidateImage(Reader, &img, report);
    std::fputs(report.c_str(), stdout);
    std::printf("features: core=%d camera=%d world=%d hud=%d\n", !!(features & gmhfr::kFeatureCore),
                !!(features & gmhfr::kFeatureCamera), !!(features & gmhfr::kFeatureWorld),
                !!(features & gmhfr::kFeatureHud));
    int rc = features == (gmhfr::kFeatureCore | gmhfr::kFeatureCamera | gmhfr::kFeatureWorld |
                                gmhfr::kFeatureHud | gmhfr::kFeatureMovies | gmhfr::kFeatureAim |
                                gmhfr::kFeatureGameVars | gmhfr::kFeatureTest |
                                gmhfr::kFeatureWidescreen | gmhfr::kFeatureAudio) ? 0 : 1;
    if (!CheckPatchSites(img)) rc = 1;
    if (!NegativeImageTests(img)) rc = 1;
    if (gmhfr::Sha256Hex(reinterpret_cast<const std::uint8_t*>("abc"), 3) !=
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") {
        std::fprintf(stderr, "sha256 self-test failed\n");
        rc = 1;
    }
    const std::string exeHash = gmhfr::Sha256Hex(img.file.data(), img.file.size());
    std::printf("exe sha256 %s (%s)\n", exeHash.c_str(),
                exeHash == gmhfr::kTestedExeSha256 ? "tested baseline" : "not the tested baseline");

    if (argc >= 3) {
        gmhfr::Config cfg;
        std::string error;
        if (!gmhfr::LoadConfig(argv[2], cfg, error)) {
            std::fprintf(stderr, "config error: %s\n", error.c_str());
            rc = 1;
        } else {
            std::printf("config: %s\n", gmhfr::DescribeConfig(cfg).c_str());
        }
        // Negative parser checks.
        gmhfr::Config tmp;
        const char* bad[] = {"[patch]\nbogus = 1\n", "[nope]\n", "[patch]\npresentation_fps = 5\n",
                             "enabled = true\n", "[diagnostics]\ntimeline_reset_key = F99\n",
                             "[diagnostics]\nwatchdog = maybe\n", "[audio]\nceiling_db = 3\n",
                             "[audio]\nrelease_ms = 0\n"};
        for (const char* text : bad) {
            if (gmhfr::ParseConfig(text, tmp, error)) {
                std::fprintf(stderr, "parser accepted invalid input: %s\n", text);
                rc = 1;
            }
        }
    }
    std::printf(rc == 0 ? "PASS\n" : "FAIL\n");
    return rc;
}
