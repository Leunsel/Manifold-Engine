#pragma once

#include "Common/Shell.h"
#include "Layout/Components.h"

#include "imgui.h"

namespace Tutorial
{
    // The window's own title bar in points: as high as the engine's, with three buttons at its right end.
    constexpr float kTitleHeight = 36.0f;
    constexpr float kTitleButton = 46.0f;

    // The engine's fonts and icons.
    bool LoadFonts();
    // The engine's colours and measures at the scale of the monitor.
    void SetStyle(float scale);
    // The whole window: title bar and page.
    void DrawWindow(Program& program, const wchar_t* title, HWND window);

    // What stands under a page: one button, and what happened last beside it.
    struct Footer
    {
        const char* Button;
        Manifold::Layout::ButtonKind Kind;
        bool Ready;
        const char* Icon;
        const char* Status;
        ImVec4 Color;
    };

    // A page in the middle of the window, at most that many letters high wide: Header, then what BeginBody and EndBody
    // enclose, which scrolls when it is too long, then the footer. EndPage is true when the button was pressed.
    void BeginPage(float most);
    // With a word for what is counted, the header also says which one it is.
    void Header(const char* icon, const char* title, const char* what, int at, int count);
    void BeginBody(const Footer& footer);
    void EndBody();
    bool EndPage(const Footer& footer);

    // Text with numbered lines ("1. "), points ("  -  ") and lines of code (four spaces).
    void Paragraphs(const char* text, const ImVec4& color);
    void Goal(const char* text);
    // True while the hint is open.
    bool HintHeader();
}
