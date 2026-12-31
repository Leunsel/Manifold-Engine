#include "Common/Look.h"

#include "Generated/IconsFontAwesome5.h"
#include "Layout/Layout.h"
#include "UI/Fonts.h"
#include "UI/Theme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>

namespace Tutorial
{
    namespace
    {
        namespace Layout = Manifold::Layout;
        using Layout::Pt;
        using ManifoldTheme::WithAlpha;

        // ∑ Two points more than the engine's own windows: there is more to read here than to look up.
        constexpr float kFontSize = 15.0f;

        bool TitleButton(const char* id, const char* icon, bool closes)
        {
            const ImVec2 size(Pt(kTitleButton), Pt(kTitleHeight));
            const bool pressed = ImGui::InvisibleButton(id, size);
            const bool hovered = ImGui::IsItemHovered();
            const ImVec2 at = ImGui::GetItemRectMin();
            const ImVec2 glyph = ImGui::CalcTextSize(icon);
            ImDrawList* const list = ImGui::GetWindowDrawList();
            if (hovered)
                list->AddRectFilled(at, ImGui::GetItemRectMax(), ImGui::GetColorU32(closes ? ManifoldTheme::Breakpoint : WithAlpha(ManifoldTheme::Text, 0.07f)));
            list->AddText(ImVec2(std::round(at.x + (size.x - glyph.x) / 2.0f), std::round(at.y + (size.y - glyph.y) / 2.0f)), ImGui::GetColorU32(hovered ? ManifoldTheme::Text : ManifoldTheme::Muted), icon);
            ImGui::SameLine(0.0f, 0.0f);
            return pressed;
        }

        void TitleBar(const wchar_t* title, HWND window)
        {
            const ImVec2 at = ImGui::GetWindowPos();
            const float width = ImGui::GetWindowWidth();
            const float height = Pt(kTitleHeight);
            ImDrawList* const list = ImGui::GetWindowDrawList();
            list->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(ManifoldTheme::Sidebar));
            list->AddLine(ImVec2(at.x, at.y + height), ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(ManifoldTheme::RowSeparator));
            ImGui::PushFont(nullptr, Manifold::Fonts::kSize);
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            ImGui::SetCursorPos(ImVec2(Pt(14.0f), std::round((height - ImGui::GetTextLineHeight()) / 2.0f)));
            ImGui::TextColored(ManifoldTheme::Accent, "%s", ICON_FA_MICROCHIP);
            ImGui::SameLine(0.0f, Pt(8.0f));
            Layout::Heading("Manifold", Layout::Overflow::Visible);
            ImGui::SameLine(0.0f, Pt(4.0f));
            ImGui::TextColored(ManifoldTheme::Muted, "%ls", title);
            ImGui::SetCursorPos(ImVec2(width - Pt(kTitleButton) * 3.0f, 0.0f));
            if (TitleButton("##minimise", ICON_FA_WINDOW_MINIMIZE, false))
                ::ShowWindow(window, SW_MINIMIZE);
            const bool zoomed = ::IsZoomed(window);
            if (TitleButton("##maximise", zoomed ? ICON_FA_WINDOW_RESTORE : ICON_FA_WINDOW_MAXIMIZE, false))
                ::ShowWindow(window, zoomed ? SW_RESTORE : SW_MAXIMIZE);
            if (TitleButton("##close", ICON_FA_TIMES, true))
                ::PostMessageW(window, WM_CLOSE, 0, 0);
            ImGui::PopItemFlag();
            ImGui::PopFont();
        }

        float ButtonWidth(const Footer& footer)
        {
            return footer.Button ? std::max(ImGui::CalcTextSize(footer.Button).x + ImGui::GetStyle().FramePadding.x * 2.0f, ImGui::GetFontSize() * 8.0f) : 0.0f;
        }

        float IconWidth()
        {
            return ImGui::GetFontSize() * 1.6f;
        }

        // The room for a status line beside the button.
        float StatusWidth(const Footer& footer)
        {
            return std::max(ImGui::GetContentRegionAvail().x - ButtonWidth(footer) - Pt(16.0f) - IconWidth(), ImGui::GetFontSize());
        }

        float FooterHeight(const Footer& footer)
        {
            return std::max(ImGui::GetFrameHeight(), ImGui::CalcTextSize(footer.Status, nullptr, false, StatusWidth(footer)).y);
        }
    }

    bool LoadFonts()
    {
        if (!Manifold::Fonts::Build(nullptr))
            return false;
        Layout::Defaults().Bold = Manifold::Fonts::Bold();
        Layout::Defaults().Mono = Manifold::Fonts::Mono();
        return true;
    }

    void SetStyle(float scale)
    {
        ImGuiStyle style;
        ManifoldTheme::Apply(style);
        style.ScaleAllSizes(scale);
        style.FontSizeBase = kFontSize;
        style.FontScaleDpi = scale;
        ImGui::GetStyle() = style;
    }

    void DrawWindow(Program& program, const wchar_t* title, HWND window)
    {
        const ImGuiViewport* const viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->Pos);
        ImGui::SetNextWindowSize(viewport->Size);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2());
        ImGui::Begin("##tutorial", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        ImGui::PopStyleVar(3);
        TitleBar(title, window);
        ImGui::SetCursorPos(ImVec2(0.0f, Pt(kTitleHeight + 1.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Pt(ImVec2(16.0f, 12.0f)));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4());
        ImGui::BeginChild("##content", ImVec2(), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        program.Draw();
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::End();
    }

    void BeginPage(float most)
    {
        const float room = ImGui::GetContentRegionAvail().x;
        const float width = std::min(room, ImGui::GetFontSize() * most);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::floor((room - width) / 2.0f));
        ImGui::BeginChild("##page", ImVec2(width, 0.0f), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    }

    void Header(const char* icon, const char* title, const char* what, int at, int count)
    {
        // One mark for every step: done, the one that is open, and those to come.
        const float mark = Pt(7.0f);
        const float apart = Pt(20.0f);
        const float marks = apart * static_cast<float>(count - 1) + mark * 2.0f;
        char where[32] = "";
        if (what)
            std::snprintf(where, sizeof(where), "%s %d of %d", what, at, count);
        const ImVec2 said = ImGui::CalcTextSize(where);
        const ImVec2 corner = ImGui::GetCursorScreenPos();
        const float room = ImGui::GetContentRegionAvail().x;
        ImGui::PushFont(Manifold::Fonts::Bold(), ImGui::GetStyle().FontSizeBase * 1.5f);
        const float line = ImGui::GetTextLineHeight();
        ImGui::TextColored(ManifoldTheme::Accent, "%s", icon);
        ImGui::SameLine(0.0f, Pt(10.0f));
        const float free = room - marks - line * 2.0f - Pt(16.0f);
        const bool tells = ImGui::CalcTextSize(title).x + said.x + Pt(16.0f) <= free;
        Layout::Text(title, { .MaxWidth = std::max(free, 1.0f) });
        ImGui::PopFont();

        ImDrawList* const list = ImGui::GetWindowDrawList();
        const float y = corner.y + line / 2.0f;
        const float first = corner.x + room - marks + mark;
        const float glyph = Pt(9.0f);
        if (tells)
            list->AddText(ImVec2(first - mark - said.x - Pt(12.0f), std::round(y - said.y / 2.0f)), ImGui::GetColorU32(ManifoldTheme::Muted), where);
        list->AddLine(ImVec2(first, y), ImVec2(first + marks - mark * 2.0f, y), ImGui::GetColorU32(ManifoldTheme::Border), Pt(2.0f));
        for (int i = 1; i <= count; ++i)
        {
            const ImVec2 middle(first + apart * static_cast<float>(i - 1), y);
            list->AddCircleFilled(middle, mark, ImGui::GetColorU32(i < at ? ManifoldTheme::Accent : ManifoldTheme::Frame));
            if (i < at)
            {
                const ImVec2 size = ImGui::GetFont()->CalcTextSizeA(glyph, 1.0e6f, 0.0f, ICON_FA_CHECK);
                list->AddText(ImGui::GetFont(), glyph, ImVec2(middle.x - size.x / 2.0f, middle.y - size.y / 2.0f), ImGui::GetColorU32(ManifoldTheme::Page), ICON_FA_CHECK);
            }
            else if (i == at)
            {
                list->AddCircle(middle, mark, ImGui::GetColorU32(ManifoldTheme::Accent), 0, Pt(2.0f));
                list->AddCircleFilled(middle, Pt(2.5f), ImGui::GetColorU32(ManifoldTheme::Accent));
            }
        }
        Layout::Spacing(Layout::Space::S);
    }

    void BeginBody(const Footer& footer)
    {
        const float below = FooterHeight(footer) + ImGui::GetStyle().ItemSpacing.y * 2.0f + 1.0f;
        ImGui::BeginChild("##body", ImVec2(0.0f, std::max(ImGui::GetFontSize() * 4.0f, ImGui::GetContentRegionAvail().y - below)), ImGuiChildFlags_NavFlattened);
    }

    void EndBody()
    {
        ImGui::EndChild();
    }

    bool EndPage(const Footer& footer)
    {
        ImGui::Separator();
        const float wrap = StatusWidth(footer);
        const float height = FooterHeight(footer);
        const float left = ImGui::GetCursorPosX();
        const float top = ImGui::GetCursorPosY();
        bool pressed = false;
        if (footer.Button)
        {
            ImGui::SetCursorPosY(top + std::floor((height - ImGui::GetFrameHeight()) / 2.0f));
            ImGui::BeginDisabled(!footer.Ready);
            pressed = Layout::Button(footer.Button, { .Kind = footer.Ready ? footer.Kind : Layout::ButtonKind::Normal, .Width = Layout::Size::Fixed(ButtonWidth(footer) / Pt(1.0f)) });
            ImGui::EndDisabled();
        }
        if (*footer.Status)
        {
            const float x = left + (footer.Button ? ButtonWidth(footer) + Pt(16.0f) : 0.0f);
            ImGui::SetCursorPos(ImVec2(x, top + std::floor((height - ImGui::CalcTextSize(footer.Status, nullptr, false, wrap).y) / 2.0f)));
            ImGui::TextColored(footer.Color, "%s", footer.Icon);
            ImGui::SameLine(x + IconWidth());
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
            ImGui::TextUnformatted(footer.Status);
            ImGui::PopTextWrapPos();
        }
        ImGui::EndChild();
        return pressed;
    }

    void Paragraphs(const char* text, const ImVec4& color)
    {
        const float left = ImGui::GetCursorPosX();
        for (std::string_view rest(text); !rest.empty();)
        {
            std::string_view line = rest.substr(0, rest.find('\n'));
            rest.remove_prefix(std::min(rest.size(), line.size() + 1));
            std::string_view mark;
            if (line.starts_with("    "))
            {
                ImGui::SetCursorPosX(left + IconWidth());
                Layout::Text(line.substr(4), { .Color = ManifoldTheme::AddressText, .Font = Manifold::Fonts::Mono() });
                continue;
            }
            if (line.starts_with("  -  "))
            {
                mark = ICON_FA_ANGLE_RIGHT;
                line.remove_prefix(5);
            }
            else if (line.size() > 3 && line.substr(1, 2) == ". ")
            {
                mark = line.substr(0, 2);
                line.remove_prefix(3);
            }
            if (!mark.empty())
            {
                Layout::Colored(mark, ManifoldTheme::Accent, Layout::Overflow::Visible);
                ImGui::SameLine(left + IconWidth());
            }
            if (line.empty())
                Layout::Spacing(Layout::Space::Xs);
            else
                Layout::Text(line, { .Color = color, .Mode = Layout::Overflow::Wrap, .MaxWidth = std::max(Layout::Avail() - Pt(6.0f), 1.0f) });
        }
    }

    void Goal(const char* text)
    {
        Layout::Card card("##goal", { .Border = false, .Background = ManifoldTheme::Opaque(ManifoldTheme::Mix(ManifoldTheme::Card, ManifoldTheme::Accent, 0.09f)) });
        const ImVec2 at = ImGui::GetWindowPos();
        ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + Pt(3.0f), at.y + ImGui::GetWindowHeight()), ImGui::GetColorU32(ManifoldTheme::Accent), Pt(3.0f), ImDrawFlags_RoundCornersLeft);
        const float left = ImGui::GetCursorPosX() + Pt(4.0f);
        ImGui::SetCursorPosX(left);
        ImGui::TextColored(ManifoldTheme::Accent, "%s", ICON_FA_BULLSEYE "  Goal");
        ImGui::SameLine(left + ImGui::GetFontSize() * 4.6f);
        Layout::Wrapped(text, ManifoldTheme::Text);
    }

    bool HintHeader()
    {
        return ImGui::CollapsingHeader(ICON_FA_LIGHTBULB "  Hint");
    }
}
