// hud_fonts.cpp on Linux: the fonts are built into the library with .incbin instead of a Windows resource.
// HUD_FONTS_DIR is set by the Makefile.

#include <cstdio>
#include <string>

#include "hud_fonts.h"
#include "log.h"

#define HUD_STRINGIFY2(x) #x
#define HUD_STRINGIFY(x) HUD_STRINGIFY2(x)

#define HUD_EMBED_FONT(symbol, file)                                                 \
    __asm__(                                                                         \
        ".section .rodata\n"                                                         \
        ".balign 16\n"                                                               \
        ".local " #symbol "\n" #symbol                                               \
        ":\n"                                                                        \
        ".incbin \"" HUD_STRINGIFY(HUD_FONTS_DIR) "/" file                           \
                                                  "\"\n"                             \
                                                  ".local " #symbol "_end\n" #symbol \
                                                  "_end:\n"                          \
                                                  ".previous\n");                    \
    extern "C" const unsigned char symbol[];                                         \
    extern "C" const unsigned char symbol##_end[];

HUD_EMBED_FONT(hudFontBold, "SairaSemiCondensed-Bold.ttf")
HUD_EMBED_FONT(hudFontSemiBold, "SairaSemiCondensed-SemiBold.ttf")

static ImFont* boldFont = nullptr;
static ImFont* semiBoldFont = nullptr;

static void MergeGameFallback(const std::string& gameDirectory) {
    std::string path = gameDirectory + "/csgo/panorama/fonts/notosans-bold.ttf";
    // ImGui asserts on a font file it can't read.
    FILE* file = fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return;
    }
    fclose(file);
    ImFontConfig config;
    config.MergeMode = true;
    ImGui::GetIO().Fonts->AddFontFromFileTTF(path.c_str(), 0.f, &config);
}

static ImFont* LoadFace(const unsigned char* data, const unsigned char* end, const char* gameDirectory) {
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    ImFont* font = ImGui::GetIO().Fonts->AddFontFromMemoryTTF((void*)data, (int)(end - data), 0.f, &config);
    if (font == nullptr) {
        Log("HUD: the embedded font can't be loaded");
    } else if (gameDirectory != nullptr && gameDirectory[0] != '\0') {
        MergeGameFallback(gameDirectory);
    }
    return font;
}

void HudLoadFonts(const char* gameDirectory) {
    boldFont = LoadFace(hudFontBold, hudFontBold_end, gameDirectory);
    semiBoldFont = LoadFace(hudFontSemiBold, hudFontSemiBold_end, gameDirectory);
}

ImFont* HudBoldFont() { return boldFont != nullptr ? boldFont : ImGui::GetFont(); }
ImFont* HudSemiBoldFont() { return semiBoldFont != nullptr ? semiBoldFont : HudBoldFont(); }
