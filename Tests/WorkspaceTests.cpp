#include "TestKit.h"

#include "App/Engine.h"
#include "App/Settings.h"
#include "App/Updates.h"
#include "Core/Paths.h"
#include "Core/Profiler.h"
#include "Core/RuntimeLog.h"
#include "Core/Text.h"
#include "Layout/Layout.h"
#include "Lua/InputBox.h"
#include "Lua/LuaEngine.h"
#include "Table/CheatTable.h"
#include "Target/Mono.h"
#include "Target/UnityExplorer.h"
#include "Generated/IconsFontAwesome5.h"
#include "Target/ManagedAgent.h"
#include "Target/FakeUnreal.h"
#include "Target/Process.h"
#include "Target/RemoteCall.h"
#include "UI/MonoWindow.h"
#include "UI/ScriptWindow.h"
#include "UI/TemplateManager.h"
#include "UI/Templates.h"
#include "UI/Theme.h"
#include "UI/UnrealWindow.h"
#include "UI/UiHost.h"
#include "UI/UpdateDialog.h"

#include <windows.h>
#include <psapi.h>
#include "UI/Workspace.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Manifold::Tests
{
    namespace
    {
        using UI::Shell;
        using UI::Workspace;

        // ∑ The program's window, without a window: it records what the workspace asks of it. Device() is null, which every
        //   texture path of the UI takes as "no textures".
        class FakeShell final : public Shell
        {
        public:
            void Minimise() override {}
            void ToggleMaximised() override {}
            bool Maximised() const override { return false; }
            void Close() override { ++Closes; }
            void AddDragArea(float, float, float, float) override {}
            float CornerRadius() const override { return 0.0f; }
            void* NativeWindow() const override { return nullptr; }
            void* Device() const override { return nullptr; }
            bool RestartElevated() override
            {
                ++ElevatedRestarts;
                return ElevatedResult;
            }
            void RestartAfterUpdate(const std::string&) override { ++UpdateRestarts; }
            void Restyle() override {}

            int Closes = 0;
            int ElevatedRestarts = 0;
            bool ElevatedResult = true;
            int UpdateRestarts = 0;
        };

        // ∑ An ImGui context without a GPU, set up the way the program's quiet window is (docking, no platform windows). The
        //   font atlas's textures are marked as made the way a renderer backend would.
        class UiFrames
        {
        public:
            // With ownWindows, tool windows and what does not fit into its window get a platform window each, as in the program; nothing is shown.
            explicit UiFrames(bool ownWindows = false)
            {
                m_context = ImGui::CreateContext();
                ImGuiIO& io = ImGui::GetIO();
                io.IniFilename = nullptr;
                io.LogFilename = nullptr;
                io.DisplaySize = ImVec2(1600.0f, 1000.0f);
                io.DeltaTime = 1.0f / 60.0f;
                io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_DockingEnable;
                io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
                io.FontDefault = io.Fonts->AddFontDefault();   // Fonts::Mono falls back to it
                if (!ownWindows)
                    return;
                io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
                io.BackendFlags |= ImGuiBackendFlags_PlatformHasViewports | ImGuiBackendFlags_RendererHasViewports;
                ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
                platform.Platform_CreateWindow = platform.Platform_DestroyWindow = platform.Platform_ShowWindow = [](ImGuiViewport*) {};
                platform.Platform_SetWindowPos = platform.Platform_SetWindowSize = [](ImGuiViewport*, ImVec2) {};
                platform.Platform_GetWindowPos = [](ImGuiViewport* viewport) { return viewport->Pos; };
                platform.Platform_GetWindowSize = [](ImGuiViewport* viewport) { return viewport->Size; };
                platform.Platform_SetWindowTitle = [](ImGuiViewport*, const char*) {};
                ImGuiPlatformMonitor monitor;
                monitor.MainSize = monitor.WorkSize = ImVec2(1920.0f, 1200.0f);
                platform.Monitors.push_back(monitor);
                ImGui::GetMainViewport()->PlatformHandle = this;  // ImGui asks for one; the backend of the program sets it and takes it back
            }

            ~UiFrames()
            {
                ImGui::GetMainViewport()->PlatformHandle = nullptr;
                for (ImTextureData* texture : ImGui::GetPlatformIO().Textures)
                {
                    if (texture->RefCount == 1)
                    {
                        texture->SetTexID(ImTextureID_Invalid);
                        texture->SetStatus(ImTextureStatus_Destroyed);
                    }
                }
                ImGui::DestroyContext(m_context);
            }

            UiFrames(const UiFrames&) = delete;
            UiFrames& operator=(const UiFrames&) = delete;

            void Frame(const std::function<void()>& draw)
            {
                ImGui::NewFrame();
                Layout::NewFrame();
                draw();
                Layout::Audit::EndFrame();
                ImGui::Render();
                if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
                    ImGui::UpdatePlatformWindows();
                for (ImTextureData* texture : ImGui::GetPlatformIO().Textures)
                {
                    if (texture->Status == ImTextureStatus_WantCreate)
                    {
                        texture->SetTexID(static_cast<ImTextureID>(1));
                        texture->SetStatus(ImTextureStatus_OK);
                    }
                    else if (texture->Status == ImTextureStatus_WantUpdates)
                        texture->SetStatus(ImTextureStatus_OK);
                    else if (texture->Status == ImTextureStatus_WantDestroy && texture->UnusedFrames > 0)
                    {
                        texture->SetTexID(ImTextureID_Invalid);
                        texture->SetStatus(ImTextureStatus_Destroyed);
                    }
                }
            }

            void Frames(Workspace& workspace, int count)
            {
                for (int i = 0; i < count; ++i)
                    Frame([&] { workspace.Draw(); });
            }

            // ∑ A click on a button or menu item drawn directly in a window (not in a child of it): its ID is the label hashed
            //   with the window's, and ImGui presses it on the next frame as keyboard navigation would.
            bool Activate(Workspace& workspace, const std::string& window, const char* label)
            {
                bool found = false;
                Frame([&] {
                    for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
                    {
                        if (!found && candidate->WasActive && std::string(candidate->Name).find(window) != std::string::npos)
                        {
                            ImGui::FocusWindow(candidate);
                            ImGui::ActivateItemByID(ImHashStr(label, 0, candidate->ID));
                            found = true;
                        }
                    }
                    workspace.Draw();
                });
                Frame([&] { workspace.Draw(); });
                Frame([&] { workspace.Draw(); });
                return found;
            }

            // A key pressed and let go; with a name, first the window whose name contains it gets the focus.
            void Key(Workspace& workspace, ImGuiKey key, const std::string& window = {})
            {
                if (!window.empty())
                {
                    Frame([&] {
                        for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
                        {
                            if (std::string(candidate->Name).find(window) != std::string::npos)
                                ImGui::FocusWindow(candidate);
                        }
                        workspace.Draw();
                    });
                }
                ImGui::GetIO().AddKeyEvent(key, true);
                Frame([&] { workspace.Draw(); });
                ImGui::GetIO().AddKeyEvent(key, false);
                Frame([&] { workspace.Draw(); });
            }

            // A key chord pressed and let go while the window whose name ends in windowId has the focus.
            void Press(Workspace& workspace, const std::string& windowId, ImGuiKey key, ImGuiKeyChord mods)
            {
                ImGuiIO& io = ImGui::GetIO();
                const auto set = [&](bool down)
                    {
                        if (mods & ImGuiMod_Ctrl)
                        {
                            io.AddKeyEvent(ImGuiMod_Ctrl, down);
                            io.AddKeyEvent(ImGuiKey_LeftCtrl, down);
                        }
                        if (mods & ImGuiMod_Shift)
                            io.AddKeyEvent(ImGuiMod_Shift, down);
                        io.AddKeyEvent(key, down);
                    };
                Frame([&] {
                    ImGui::SetWindowFocus(windowId.c_str());
                    workspace.Draw();
                });
                set(true);
                Frame([&] { workspace.Draw(); });
                set(false);
                Frame([&] { workspace.Draw(); });
            }

        private:
            ImGuiContext* m_context = nullptr;
        };

        void Smoke()
        {
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            {
                Workspace workspace(engine, shell);
                frames.Frames(workspace, 5);
                workspace.OpenAbout();
                frames.Frames(workspace, 3);
                const ImGuiWindow* about = ImGui::FindWindowByName("About##workspace");
                CHECK_MSG(about && about->Active, "the About dialog did not open");

                const auto shown = [](const char* part)
                    {
                        for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                        {
                            if (window->Active && std::strstr(window->Name, part))
                                return true;
                        }
                        return false;
                    };
                CHECK_MSG(!shown("##license "), "About does not start on the program");
                workspace.OpenAbout(Workspace::LicensesTab);
                frames.Frames(workspace, 3);
                CHECK_MSG(shown("##license Manifold Engine"), "About > Licenses does not show a license");
                if (about)
                {
                    const int cell = 0;
                    ImGui::ActivateItemByID(ImHashStr("Lua", 0, ImHashData(&cell, sizeof(cell), about->ID)));
                    for (int i = 0; i < 3; ++i)
                    {
                        frames.Frames(workspace, 1);
                        CHECK_MSG(about->Active && !about->Appearing, "picking a license closed About and opened it again");
                    }
                    CHECK_MSG(shown("##license Lua"), "picking a license did not show it");
                }
            }
            CHECK_EQ(shell.Closes, 0);
        }

        // The space between the found list and the scan card, side by side or stacked, is as wide as the one above the address list.
        void ScanSplitterWidth()
        {
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            const auto card = [](const char* part)
                {
                    for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                    {
                        if (window->Active && std::strstr(window->Name, part))
                            return window->Rect();
                    }
                    return ImRect();
                };
            for (const float width : { 1600.0f, 500.0f })
            {
                ImGui::GetIO().DisplaySize.x = width;
                frames.Frames(workspace, 5);
                const ImRect results = card("/##results_");
                const ImRect scan = card("/##scan_");
                const ImRect list = card("/##addresslist_");
                const bool stacked = scan.Min.y > results.Min.y;
                CHECK_EQ(stacked, width < 1000.0f);
                const float between = stacked ? scan.Min.y - results.Max.y : scan.Min.x - results.Max.x;
                const float above = list.Min.y - scan.Max.y;
                CHECK_MSG(above > 0.0f && std::abs(between - above) < 0.5f, Format("%.1f px between found list and scan, %.1f px above the address list", between, above));
            }
        }

        // The dialog about a template that made no script is wide enough for its title.
        void TemplateFailureWidth()
        {
            Settings settings;
            settings.TemplateAskAddress = false;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            UI::TemplateRunner runner(workspace);
            CHECK(runner.Choose("manifold.builtin.aob-injection", 0));
            float title = 0.0f;
            for (int i = 0; i < 5; ++i)
            {
                frames.Frame([&] {
                    runner.Draw();
                    if (const ImGuiWindow* dialog = ImGui::FindWindowByName("###templatefailure"))
                        title = ImGui::CalcTextSize(dialog->Name, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
                });
            }
            const ImGuiWindow* dialog = ImGui::FindWindowByName("###templatefailure");
            CHECK_MSG(dialog && dialog->Active, "the dialog did not open");
            if (dialog)
                CHECK_MSG(dialog->Size.x >= title, Format("the dialog is %.0f px wide, its title takes %.0f px", dialog->Size.x, title));
        }

        std::filesystem::path TestFolder()
        {
            const std::filesystem::path folder = Paths::DataFolder() / L"workspace";
            std::error_code ignored;
            std::filesystem::create_directories(folder, ignored);
            return folder;
        }

        std::filesystem::path WriteGroups(const char* name, const char* tag)
        {
            const std::filesystem::path path = TestFolder() / name;
            std::ofstream file(path, std::ios::binary);
            file << "<CheatTable><CheatEntries>";
            for (const int id : { 1, 2, 5 })
                file << "<CheatEntry><ID>" << id << "</ID><Description>\"" << tag << " " << id << "\"</Description><GroupHeader>1</GroupHeader></CheatEntry>";
            file << "</CheatEntries></CheatTable>";
            return path;
        }

        // U3: Delete Records asks first; a table dropped while the question is open replaces the table, and answering Delete
        // must not delete the records of the same IDs in the new table.
        void DeleteConfirmAfterDrop()
        {
            const std::filesystem::path a = WriteGroups("delete-a.CT", "a");
            const std::filesystem::path b = WriteGroups("delete-b.CT", "b");
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            CHECK(engine.LoadTable(a, false).Ok());
            frames.Frames(workspace, 3);
            engine.Table().Select(1, false);
            engine.Table().Select(2, true);
            engine.Table().Select(5, true);
            frames.Key(workspace, ImGuiKey_Delete, "##addresslist");
            frames.Frames(workspace, 2);
            bool asked = false;
            for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                asked = asked || (window->Active && std::string(window->Name).find("Delete Records") != std::string::npos);
            CHECK_MSG(asked, "Delete Records did not ask");
            workspace.DropFiles({ b }, false);
            frames.Frames(workspace, 3);
            const Table::MemoryRecord* before = engine.Table().FindById(5);
            CHECK_MSG(before && before->Description.find("b 5") != std::string::npos, "the dropped table did not load");
            frames.Key(workspace, ImGuiKey_Enter);
            frames.Frames(workspace, 2);
            bool stillAsking = false;
            for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                stillAsking = stillAsking || (window->Active && std::string(window->Name).find("Delete Records") != std::string::npos);
            CHECK_MSG(!stillAsking, "Enter did not answer Delete Records");
            std::string left;
            for (const int id : { 1, 2, 5 })
                left += engine.Table().FindById(id) ? std::to_string(id) + " " : "";
            CHECK_MSG(left == "1 2 5 ", "records of the dropped table left after answering Delete: " + (left.empty() ? std::string("none") : left));
        }

        const ImGuiWindow* ShownPane(const char* part)
        {
            for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
            {
                if (window->Active && std::strstr(window->Name, part))
                    return window;
            }
            return nullptr;
        }

        // The bar of a splitter, seen with the mouse on it, fills the space between its two panes: it is behind neither of them,
        // it is as wide as in every other window, and the first pane follows it when it is dragged.
        void BarBetween(UiFrames& frames, Workspace& workspace, const std::string& where, const char* firstPart, const char* secondPart)
        {
            const ImGuiWindow* first = ShownPane(firstPart);
            const ImGuiWindow* second = ShownPane(secondPart);
            CHECK_MSG(first && second, where + "not shown");
            if (!first || !second)
                return;
            const ImRect a = first->Rect();
            const ImRect b = second->Rect();
            const int axis = b.Min.x >= a.Max.x ? 0 : 1;
            ImVec2 mouse((a.Min.x + a.Max.x) * 0.5f, (a.Min.y + a.Max.y) * 0.5f);
            mouse[axis] = (a.Max[axis] + b.Min[axis]) * 0.5f;
            ImGui::GetIO().AddMousePosEvent(mouse.x, mouse.y);
            frames.Frames(workspace, 10);
            float from = FLT_MAX;
            float to = -FLT_MAX;
            for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
            {
                for (const ImDrawVert& vertex : window->DrawList->VtxBuffer)
                {
                    if (window->Active && vertex.col == ImGui::GetColorU32(ImGuiCol_SeparatorHovered))
                    {
                        from = std::min(from, vertex.pos[axis]);
                        to = std::max(to, vertex.pos[axis]);
                    }
                }
            }
            CHECK_MSG(std::abs(from - a.Max[axis]) < 1.0f && std::abs(to - b.Min[axis]) < 1.0f,  // ImGui puts windows on whole pixels
                where + Format("the bar goes from %.1f to %.1f, the space between the panes from %.1f to %.1f", from, to, a.Max[axis], b.Min[axis]));
            CHECK_MSG(std::abs(to - from - 4.0f) < 0.5f, where + Format("the bar is %.1f px wide", to - from));
            const float drag = a.GetSize()[axis] > b.GetSize()[axis] ? -20.0f : 20.0f;
            mouse[axis] += drag;
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            frames.Frames(workspace, 2);
            ImGui::GetIO().AddMousePosEvent(mouse.x, mouse.y);
            frames.Frames(workspace, 3);
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            frames.Frames(workspace, 3);
            const float grown = first->Size[axis] - a.GetSize()[axis];
            CHECK_MSG(std::abs(grown - drag) < 2.0f, where + Format("the bar dragged by %.0f px, the first pane grew by %.1f px", drag, grown));
        }

        void SplitterBars()
        {
            struct Panes
            {
                const char* Window;
                const char* First;
                const char* Second;
            };
            for (const Panes& panes : { Panes{ "", "/##results_", "/##scan_" }, Panes{ "", "/##results_", "/##addresslist_" },
                     Panes{ "templates", "/##library_", "/##editor_" }, Panes{ "templates", "/##editor_", "/##preview_" }, Panes{ "templates", "/##view_", "/##values_" },
                     Panes{ "forms", "/##left_", "/##center_" }, Panes{ "forms", "/##center_", "/##right_" }, Panes{ "forms", "/##previewpane_", "/##code_" },
                     Panes{ "lua", "/##luamain_", "/##docs_" }, Panes{ "lua", "/##doctree_", "/##docdetail_" }, Panes{ "memory", "/##codearea_", "/##hexarea_" },
                     Panes{ "log", "/##entries_", "/##logdetails_" }, Panes{ "recorddebug", "/##recordlist_", "/##inspector_" }, Panes{ "tablefiles", "/##filelist_", "/##filedetail_" },
                     Panes{ "breakdown", "/##zones_", "/##counters_" } })
            {
                const std::string where = std::string(panes.Window) + " " + panes.First + " " + panes.Second + ": ";
                Settings settings;
                settings.LuaDocsPanel = true;
                Engine engine(settings);
                CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
                CHECK(engine.LoadTable(WriteGroups("splitters.CT", "s"), false).Ok());
                engine.Table().Files.push_back({ .Name = "a.txt" });
                UiFrames frames;
                FakeShell shell;
                Workspace workspace(engine, shell);
                frames.Frames(workspace, 3);
                if (std::string_view(panes.Window) == "breakdown")
                {
                    Profiler::SetEnabled(true);
                    Profiler::BeginFrame();
                    Profiler::Count("Test counter", 1.0);
                }
                if (std::string_view(panes.Window) == "templates")
                    workspace.OpenTemplateManager("manifold.builtin.aob-injection");
                else if (*panes.Window)
                    CHECK(workspace.OpenNamed(panes.Window));
                frames.Frames(workspace, 10);
                BarBetween(frames, workspace, where, panes.First, panes.Second);
            }
            Profiler::SetEnabled(false);
        }

        // Neither part of the main window gets smaller than what its placeholder needs, and the wheel moves none, in a main window of any size.
        void MainPartsKeepTheirSize()
        {
            // 500 px wide: a tool window docked at the side, and the found list lies above the scan settings. 400 px high: tool windows docked above and below.
            for (const ImVec2 size : { ImVec2(900.0f, 1000.0f), ImVec2(900.0f, 600.0f), ImVec2(900.0f, 400.0f), ImVec2(500.0f, 1000.0f), ImVec2(500.0f, 600.0f), ImVec2(500.0f, 400.0f) })
            {
                const std::string where = Format("main window of %.0f x %.0f px: ", size.x, size.y);
                Settings settings;
                settings.RecentTables = { WideToUtf8(WriteGroups("recent.CT", "s").wstring()) };
                settings.LastProcess = "Manifold-Engine.Tests.exe";
                Engine engine(settings);
                UiFrames frames;
                FakeShell shell;
                Workspace workspace(engine, shell);
                ImGuiIO& io = ImGui::GetIO();
                io.DisplaySize = size;
                ImGui::GetStyle().FontSizeBase = 16.0f;
                for (int i = 0; i < 200 && !workspace.CanOpenLastProcess(); ++i)
                {
                    engine.Tick();
                    frames.Frames(workspace, 1);
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                CHECK_MSG(workspace.CanOpenLastProcess(), where + "the button of the last process is missing");
                frames.Frames(workspace, 5);
                const ImGuiWindow* found = ShownPane("/##results_");
                const ImGuiWindow* scan = ShownPane("/##scan_");
                const ImGuiWindow* list = ShownPane("/##addresslist_");
                CHECK_MSG(found && scan && list, where + "not shown");
                if (!found || !scan || !list)
                    return;
                const auto drag = [&](float from, float to) {
                    io.AddMousePosEvent(200.0f, from);
                    frames.Frames(workspace, 10);
                    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                    frames.Frames(workspace, 2);
                    io.AddMousePosEvent(200.0f, to);
                    frames.Frames(workspace, 3);
                    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                    frames.Frames(workspace, 3);
                };
                for (const bool down : { true, false })
                {
                    drag(list->Rect().Min.y - 2.0f, down ? size.y - 2.0f : 2.0f);
                    if (size.x < 900.0f)
                        drag(scan->Rect().Min.y - 2.0f, 2.0f);
                    const std::string bar = where + (down ? "the bar dragged down: " : "the bar dragged up: ");
                    if (size.y >= 600.0f)
                        CHECK_MSG(list->Rect().Min.y - found->Rect().Min.y >= 258.0f && list->Size.y >= 187.0f, bar + Format("%.0f px for the scan and %.0f px for the list", list->Rect().Min.y - found->Rect().Min.y, list->Size.y));
                    for (const ImGuiWindow* part : { found, list })
                    {
                        const std::string name = bar + (part == found ? "the found list" : "the address list");
                        const ImVec2 middle = part->Rect().GetCenter();
                        io.AddMousePosEvent(middle.x, middle.y);
                        frames.Frames(workspace, 2);
                        io.AddMouseWheelEvent(0.0f, -5.0f);
                        frames.Frames(workspace, 5);
                        if (size.y >= 600.0f)
                            CHECK_MSG(part->ScrollMax.y == 0.0f, name + Format(" is %.0f px high, its placeholder needs %.0f px more", part->Size.y, part->ScrollMax.y));
                        CHECK_MSG(part->Scroll.y == 0.0f, name + Format(" was moved by %.0f px with the wheel", part->Scroll.y));
                    }
                }
            }
        }

        // The middle pane of the Templates window has the frame and the padding of the panes beside it, so nothing in it touches its edge.
        void TemplatesEditorFrame()
        {
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenTemplateManager("manifold.builtin.aob-injection");
            frames.Frames(workspace, 10);
            const ImGuiWindow* library = ShownPane("/##library_");
            const ImGuiWindow* editor = ShownPane("/##editor_");
            const ImGuiWindow* values = ShownPane("/##values_");
            CHECK(library && editor && values);
            if (!library || !editor || !values)
                return;
            CHECK_MSG(editor->WindowPadding.x == library->WindowPadding.x && editor->WindowBorderSize == library->WindowBorderSize && library->WindowPadding.x > 0.0f,
                Format("padding %.0f and border %.0f, the library has %.0f and %.0f", editor->WindowPadding.x, editor->WindowBorderSize, library->WindowPadding.x, library->WindowBorderSize));
            CHECK_MSG(editor->Rect().Max.x - values->Rect().Max.x >= library->WindowPadding.x, Format("the values end %.0f px before the edge", editor->Rect().Max.x - values->Rect().Max.x));
            CHECK_MSG(editor->ScrollMax.y == 0.0f, "the pane scrolls");
        }

        std::filesystem::path WriteTable(const std::filesystem::path& folder, const char* name, const std::string& script)
        {
            const std::filesystem::path path = folder / name;
            std::ofstream(path, std::ios::binary) << "<CheatTable><CheatEntries><CheatEntry><ID>3</ID><Description>\"Script\"</Description>"
                "<VariableType>Auto Assembler Script</VariableType><AssemblerScript>" << script << "</AssemblerScript></CheatEntry></CheatEntries></CheatTable>";
            return path;
        }

        std::string ScriptWindowId()
        {
            for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
            {
                const std::string name = window->Name;
                if (const std::size_t at = name.find("###script"); at != std::string::npos && name.find('/') == std::string::npos)
                    return name.substr(at);
            }
            return {};
        }

        // U1: a script editor opened on a record of one table, then another table loaded: Save must not write the first table's
        // script into the record of the same ID in the second.
        void EditorAfterTableReplaced()
        {
            const std::filesystem::path folder = TestFolder();
            const std::filesystem::path a = WriteTable(folder, "a.CT", "[ENABLE]\n// table a\n[DISABLE]\n");
            const std::filesystem::path b = WriteTable(folder, "b.CT", "[ENABLE]\n// table b\n[DISABLE]\n");
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            CHECK(engine.LoadTable(a, false).Ok());
            const Table::MemoryRecord* record = engine.Table().FindById(3);
            CHECK(record != nullptr);
            if (!record)
                return;
            workspace.OpenScript(record->Script, 3);
            frames.Frames(workspace, 5);
            const std::string window = ScriptWindowId();
            CHECK_MSG(!window.empty(), "no script window");
            CHECK(engine.LoadTable(b, false).Ok());
            frames.Frames(workspace, 2);
            frames.Press(workspace, window, ImGuiKey_S, ImGuiMod_Ctrl);
            bool refused = false;
            for (const ImGuiWindow* shown : ImGui::GetCurrentContext()->Windows)
                refused = refused || (shown->Active && std::string(shown->Name).find("###scripterror") != std::string::npos);
            CHECK_MSG(refused, "Ctrl+S in the editor of table a did not say that it did not save");
            const Table::MemoryRecord* other = engine.Table().FindById(3);
            CHECK_MSG(other && other->Script.find("table b") != std::string::npos,
                "table b's record 3 after Save in the editor opened for table a: " + (other ? ReplaceAll(other->Script, "\n", " | ") : std::string("missing")));
            if (other)
                workspace.OpenScript(other->Script, 3);
            frames.Frames(workspace, 3);
            int editors = 0;
            for (const ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
            {
                const std::string name = candidate->Name;
                const std::size_t at = name.find("###script");
                editors += candidate->Active && at != std::string::npos && name.size() > at + 9 &&
                    name.find_first_not_of("0123456789", at + 9) == std::string::npos;
            }
            CHECK_MSG(editors == 2, "opening record 3 of table b gave " + std::to_string(editors) + " script editors: the one of table a came back instead of a new one");
        }

        // What a script without a record allocated belongs to the process it ran in: the same one opened again still has it, for
        // another one these addresses mean nothing.
        void ScratchMemoryOfAnotherProcess(const std::filesystem::path& targetPath)
        {
            const auto used = [](std::uint64_t address)
                {
                    MEMORY_BASIC_INFORMATION region{};
                    return ::VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region)) && region.State == MEM_COMMIT;
                };
            Settings settings;
            Engine engine(settings);
            const std::vector<Asm::AaAllocation>& blocks = engine.ScratchMemory().Allocations;
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            CHECK(engine.AutoAssemble("alloc(newmem,$100)\nnewmem:\nret\n", false).Ok() && blocks.size() == 1);
            const std::uint64_t first = blocks.empty() ? 0 : blocks.back().Address;
            engine.CloseProcess();
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            CHECK(used(first) && engine.AutoAssemble("dealloc(newmem)\n", false).Ok());
            CHECK_MSG(!used(first), "the block of a script stayed after its process was opened again");
            CHECK(engine.AutoAssemble("alloc(newmem,$100)\nnewmem:\nret\n", false).Ok() && blocks.size() == 1);
            const std::uint64_t left = blocks.empty() ? 0 : blocks.back().Block;
            std::wstring command = L"\"" + targetPath.wstring() + L"\"";
            STARTUPINFOW startup{ sizeof(startup) };
            PROCESS_INFORMATION target{};
            CHECK(::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &target));
            ::Sleep(300);
            CHECK(engine.OpenProcess(MakeProcessId(target.dwProcessId)).Ok());
            // what another script of this process has at that address
            const bool placed = ::VirtualAllocEx(target.hProcess, reinterpret_cast<void*>(left), 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE) != nullptr;
            const bool ran = engine.AutoAssemble("newmem:\nret\n", false).Ok();
            CHECK_MSG(!ran && blocks.empty(), std::string(ran ? "a script wrote into" : "a script still knows") + " the newmem of the last process at " + Hex(left) + (placed ? "" : ", nothing is there"));
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok() && engine.Process()->Free(left).Ok());
            ::TerminateProcess(target.hProcess, 0);
            ::CloseHandle(target.hProcess);
            ::CloseHandle(target.hThread);
        }

        // Two Auto Assemble windows whose scripts use one name for their memory: the second one switched on warns, each switches
        // off its own, in either order, and one that frees the memory of the other says so.
        void ScriptWindowsWithOneName(const std::filesystem::path& targetPath)
        {
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            std::vector<std::string> windows;
            for (const char* script : { "[ENABLE]\nalloc(newmem,$100)\nnewmem:\nret\n[DISABLE]\ndealloc(newmem)\n", "[ENABLE]\nglobalalloc(everyones,$100)\n[DISABLE]\ndealloc(everyones)\n" })
            {
                for (int copy = 0; copy < 2; ++copy)
                {
                    workspace.OpenScript(script, UI::kNoRecord);
                    frames.Frames(workspace, 3);
                    for (const ImGuiWindow* shown : ImGui::GetCurrentContext()->Windows)
                    {
                        const std::string name = shown->Name;
                        const std::size_t at = name.find("###script");
                        if (at != std::string::npos && name.find('/') == std::string::npos && std::find(windows.begin(), windows.end(), name.substr(at)) == windows.end())
                            windows.push_back(name.substr(at));
                    }
                }
            }
            CHECK_MSG(windows.size() == 4, "no four script windows");
            if (windows.size() != 4)
                return;
            // runs one part in a window; true when that warned
            const auto run = [&](int window, bool on)
                {
                    const auto last = RuntimeLog::Last();
                    CHECK(frames.Activate(workspace, windows[window], on ? ICON_FA_PLAY "  Execute [ENABLE]" : ICON_FA_STOP "  Execute [DISABLE]"));
                    bool warned = false;
                    for (const LogEntry& entry : RuntimeLog::Entries())
                        warned = warned || (entry.Serial > (last ? last->Serial : 0) && entry.Level == LogLevel::Warning && entry.Message.find("another ") != std::string::npos);
                    return warned;
                };
            const std::vector<Asm::AaAllocation>& blocks = engine.ScratchMemory().Allocations;
            for (const int firstOff : { 0, 1 })
            {
                CHECK(!run(0, true) && blocks.size() == 1);
                const std::uint64_t first = blocks.empty() ? 0 : blocks.back().Address;
                CHECK_MSG(run(1, true) && blocks.size() == 2, "no warning about a name that another window's script uses");
                const std::uint64_t second = blocks.empty() ? 0 : blocks.back().Address;
                CHECK(!run(firstOff, false));
                CHECK_MSG(blocks.size() == 1 && blocks.front().Address == (firstOff == 0 ? second : first), Format("window %d switched off the script of the other one", firstOff + 1));
                CHECK(!run(1 - firstOff, false) && blocks.empty());
            }
            // the same window again without switching off is no other script; the blocks stay in the order of their age
            CHECK(!run(0, true) && run(1, true) && blocks.size() == 2);
            const std::vector<Asm::AaAllocation> aged = blocks;
            CHECK(run(0, true) && blocks.size() == 3);
            CHECK_MSG(blocks.size() == 3 && aged.size() == 2 && blocks[0].Address == aged[0].Address && blocks[1].Address == aged[1].Address, "a run moved the blocks of earlier ones");
            CHECK(!run(1, false) && blocks.size() == 2);
            CHECK_MSG(run(1, false) && blocks.size() == 1, "no warning although a window freed the memory of the other one");
            CHECK(!run(0, false) && blocks.empty());
            // what globalalloc takes is meant for all scripts, and dealloc leaves it in the game
            CHECK(!run(2, true) && !run(3, true) && blocks.size() == 1);
            CHECK_MSG(!run(3, false) && blocks.empty(), "a warning about memory that all scripts share");
            // another process: nothing is held there, and an address means nothing any more
            CHECK(!run(0, true) && blocks.size() == 1);
            const std::uint64_t left = blocks.empty() ? 0 : blocks.back().Block;
            std::wstring command = L"\"" + targetPath.wstring() + L"\"";
            STARTUPINFOW startup{ sizeof(startup) };
            PROCESS_INFORMATION target{};
            CHECK(::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &target));
            ::Sleep(300);
            CHECK(engine.OpenProcess(MakeProcessId(target.dwProcessId)).Ok());
            CHECK_MSG(!run(1, true) && blocks.size() == 1, "a warning about memory in another process");
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            ::TerminateProcess(target.hProcess, 0);
            ::CloseHandle(target.hProcess);
            ::CloseHandle(target.hThread);
            CHECK(blocks.empty() && engine.Process()->Free(left).Ok()); // so the next block can get this address
            CHECK(!run(1, true));
            CHECK_MSG(run(0, true), "no warning about the block of the other window at an address this one had before");
            CHECK(!run(1, false) && !run(0, false) && blocks.empty());
        }

        bool ShowsSaveError()
        {
            for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
            {
                if (window->Active && std::string(window->Name).find("###scripterror") != std::string::npos)
                    return true;
            }
            return false;
        }

        // An Auto Assemble window opened before a table, then Add to Table: the record is in the current table, so Save saves.
        void AddToTableAfterNewTable()
        {
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenScript("[ENABLE]\n// free\n[DISABLE]\n", UI::kNoRecord);
            frames.Frames(workspace, 5);
            engine.NewTable();
            frames.Frames(workspace, 2);
            const std::string window = ScriptWindowId();
            CHECK_MSG(frames.Activate(workspace, window, ICON_FA_TABLE "  Add to Table"), "no script window");
            std::size_t records = 0;
            engine.Table().ForEach([&](Table::MemoryRecord&) { ++records; });
            CHECK_MSG(records == 1, "Add to Table made " + std::to_string(records) + " records");
            frames.Press(workspace, window, ImGuiKey_S, ImGuiMod_Ctrl);
            CHECK_MSG(!ShowsSaveError(), "Save of a script added to the current table was refused");
        }

        bool ShowsWindow(const std::string& part)
        {
            for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
            {
                if (window->Active && std::string(window->Name).find(part) != std::string::npos)
                    return true;
            }
            return false;
        }

        // O6: Restart as Administrator with a table that has changes that are not saved asks first, as closing does.
        void RestartElevatedAsksFirst()
        {
            if (Target::IsElevated())
            {
                std::printf("  skipped: the tests run as administrator, so About shows no Restart as Administrator\n");
                return;
            }
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            CHECK(engine.LoadTable(WriteGroups("restart.CT", "r"), false).Ok());
            engine.Table().Touch();
            frames.Frames(workspace, 3);
            workspace.OpenAbout();
            frames.Frames(workspace, 3);
            CHECK_MSG(frames.Activate(workspace, "About##workspace", "Restart as Administrator"), "no About dialog");
            frames.Frames(workspace, 2);
            CHECK_MSG(shell.ElevatedRestarts == 0, "Restart as Administrator restarted at once with a table that has changes that are not saved");
            CHECK_MSG(frames.Activate(workspace, "Confirm##workspace", "Quit"), "Restart as Administrator did not ask about the changes that are not saved");
            frames.Frames(workspace, 2);
            CHECK_MSG(shell.ElevatedRestarts == 1 && shell.Closes == 0, "after the answer the program did not restart as administrator: " +
                std::to_string(shell.ElevatedRestarts) + " restarts, " + std::to_string(shell.Closes) + " closes");

            // No to the elevation prompt: the program keeps running, and closing it later still asks about the changes.
            FakeShell refused;
            refused.ElevatedResult = false;
            Workspace declined(engine, refused);
            engine.Table().Touch();
            frames.Frames(declined, 3);
            declined.OpenAbout();
            frames.Frames(declined, 3);
            CHECK(frames.Activate(declined, "About##workspace", "Restart as Administrator"));
            frames.Frames(declined, 2);
            CHECK(frames.Activate(declined, "Confirm##workspace", "Quit"));
            frames.Frames(declined, 2);
            CHECK_MSG(refused.ElevatedRestarts == 1 && !declined.QuitConfirmed(), "after a refused restart the quit counts as confirmed, so closing would not ask again");
        }

        // A tutorial that is not beside the program says so in a notice (no box of the system, which would stop this run).
        void MissingTutorialIsReported()
        {
            Settings settings;
            Engine engine(settings);
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.StartTutorial(L"No-Such-Tutorial.exe");
            std::string said;
            for (const Notice& notice : engine.Notifications().Visible(engine.Now(), 3600.0))
                said += notice.Text;
            CHECK_MSG(said.find("No-Such-Tutorial.exe could not be started") != std::string::npos, "the notice says: " + said);
        }

        // U4: a manual check that finds a newer version while the update dialog is already open must leave it open and taking
        // input (a second Show on an open dialog).
        void UpdateDialogShownTwice()
        {
            const std::filesystem::path feed = TestFolder() / "feed.json";
            std::ofstream(feed, std::ios::binary) << R"({"tag_name": "v99.0.0", "name": "Manifold Engine 99.0.0", "assets": []})";
            ::SetEnvironmentVariableW(L"MANIFOLD_UPDATE_FEED", feed.c_str());
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            int hidden = 0;
            const auto settle = [&]
                {
                    for (int i = 0; i < 300 && workspace.Updates().Checking(); ++i)
                    {
                        ::Sleep(10);
                        engine.Tick();
                        frames.Frames(workspace, 1);
                        hidden += !ShowsWindow("Update##workspace");
                    }
                    for (int i = 0; i < 5; ++i)
                    {
                        frames.Frames(workspace, 1);
                        hidden += !ShowsWindow("Update##workspace");
                    }
                    CHECK_MSG(!workspace.Updates().Checking() && workspace.Updates().Available(), "the check against the local feed did not finish with a newer version");
                };
            workspace.Updates().CheckNow();
            settle();
            CHECK_MSG(ShowsWindow("Update##workspace"), "the update dialog did not open");
            hidden = 0;
            workspace.Updates().CheckNow();
            settle();
            CHECK_MSG(hidden == 0, "after a second check the update dialog was not drawn in " + std::to_string(hidden) + " frames");
            const ImGuiContext& g = *ImGui::GetCurrentContext();
            CHECK_MSG(g.OpenPopupStack.Size == 1, "popups open after a second check: " + std::to_string(g.OpenPopupStack.Size));
            ::SetEnvironmentVariableW(L"MANIFOLD_UPDATE_FEED", nullptr);
        }

        volatile std::int32_t g_undoFirst = 10;
        volatile std::int32_t g_undoSecond = 55;

        // U2: Undo Last Value Change remembers record IDs and old values; after another table is loaded, Ctrl+Z must not write
        // them into the records of the same IDs in the new table.
        void ValueUndoAfterTableReplaced()
        {
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            const auto address = [](volatile std::int32_t* value) { return Format("%llX", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(value))); };
            // the dialog starts with the value it shows; the memory changes behind it, so Enter writes the old one and undo keeps the new
            const auto changeBack = [&](volatile std::int32_t& value, std::int32_t meanwhile) {
                frames.Frames(workspace, 3);
                frames.Key(workspace, ImGuiKey_Enter, "##addresslist");
                frames.Frames(workspace, 2);
                value = meanwhile;
                engine.RefreshValues(true);
                frames.Frames(workspace, 2);
                frames.Key(workspace, ImGuiKey_Enter);
                frames.Frames(workspace, 3);
            };
            g_undoFirst = 10;
            Table::MemoryRecord& first = engine.Table().AddValue("first", address(&g_undoFirst), Scan::ValueType::FourBytes);
            const int id = first.Id;
            engine.Table().Select(id, false);
            changeBack(g_undoFirst, 30);
            CHECK_MSG(g_undoFirst == 10, "the Change Value dialog did not write: " + std::to_string(g_undoFirst));
            frames.Press(workspace, "##addresslist", ImGuiKey_Z, ImGuiMod_Ctrl);
            frames.Frames(workspace, 3);
            CHECK_MSG(g_undoFirst == 30, "Ctrl+Z did not undo the value change in the same table: " + std::to_string(g_undoFirst));

            changeBack(g_undoFirst, 40);
            const std::int32_t firstBefore = g_undoFirst;
            engine.NewTable();
            g_undoSecond = 55;
            Table::MemoryRecord& second = engine.Table().AddValue("second", address(&g_undoSecond), Scan::ValueType::FourBytes);
            CHECK_EQ(second.Id, id);
            engine.Table().Select(second.Id, false);
            frames.Frames(workspace, 3);
            frames.Press(workspace, "##addresslist", ImGuiKey_Z, ImGuiMod_Ctrl);
            frames.Frames(workspace, 3);
            CHECK_MSG(g_undoSecond == 55, "Ctrl+Z after another table wrote the old table's value into the new one: " + std::to_string(g_undoSecond));
            CHECK_MSG(g_undoFirst == firstBefore, "Ctrl+Z after another table wrote into the old table's address");
            engine.NewTable();
        }

        // The records of an address list on the test program itself, changed all at once in the Change Value dialog, and undone.
        struct ValueUndoStage
        {
            Settings Config;
            Engine App{ Config };
            UiFrames Frames;
            FakeShell Shell;
            Workspace Space{ App, Shell };

            ValueUndoStage() { CHECK(App.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok()); }
            ~ValueUndoStage() { App.NewTable(); }

            Table::MemoryRecord& Add(const char* name, const volatile void* at, Scan::ValueType type, Table::MemoryRecord* parent = nullptr)
            {
                return App.Table().AddValue(name, Hex(reinterpret_cast<std::uintptr_t>(at)), type, parent);
            }

            // The first record decides how the dialog looks, so it has no drop-down list.
            void Change(const std::string& text, bool children = false)
            {
                App.RefreshValues(true);
                Frames.Frames(Space, 3);
                Frames.Key(Space, ImGuiKey_Home, "##addresslist");
                for (const auto& record : App.Table().Roots())
                    App.Table().Select(record->Id, true);
                if (children)
                    App.Table().ForEach([&](Table::MemoryRecord& record) { App.Table().Select(record.Id, true); });
                Frames.Key(Space, ImGuiKey_Enter, "##addresslist");
                Frames.Frames(Space, 2);
                ImGui::GetIO().AddInputCharactersUTF8(text.c_str());
                Frames.Frames(Space, 2);
                Frames.Key(Space, ImGuiKey_Enter);
                Frames.Frames(Space, 3);
            }

            // What the notices since the last one say.
            std::string Undo()
            {
                App.Notifications().Visible(App.Now() + 3600.0, 0.0);
                Frames.Press(Space, "##addresslist", ImGuiKey_Z, ImGuiMod_Ctrl);
                Frames.Frames(Space, 3);
                std::string said;
                for (const Notice& notice : App.Notifications().Visible(App.Now(), 3600.0))
                    said += " | " + notice.Text;
                return said;
            }

            void Freeze()
            {
                ::Sleep(150);
                App.Tick();
            }
        };

        std::string BytesAt(const void* at, std::size_t size)
        {
            return Scan::FormatValue(Scan::ValueType::ByteArray, { static_cast<const std::uint8_t*>(at), size }, {});
        }

        struct UndoBlock
        {
            float Rounded = 123456.75f;
            std::int32_t Choice = 1;
            void* Pointer = ::GetModuleHandleW(L"kernel32.dll");
            std::int32_t Parent = 5;
            std::int32_t Child = 6;
            char Lines[16] = "a\nb\0behind it";
            char Name[12] = "Bob\0count:1";
            char Listed[16] = "Eve\0count:1";
            std::uint8_t Bits = 0b10101010;
        };
        UndoBlock g_undoBlock;

        // Undo Last Value Change brings back the memory of every record that was written, not the text the list showed.
        void ValueUndoRestoresTheMemory()
        {
            ValueUndoStage stage;
            Engine& engine = stage.App;
            g_undoBlock = {};
            const UndoBlock before;
            Table::MemoryRecord& frozen = stage.Add("float", &g_undoBlock.Rounded, Scan::ValueType::Float);
            frozen.Active = true;
            stage.Add("choice", &g_undoBlock.Choice, Scan::ValueType::FourBytes).DropDown = { { "0", "Off" }, { "1", "Slow" } };
            stage.Add("pointer", &g_undoBlock.Pointer, Scan::ValueType::Pointer);
            Table::MemoryRecord& parent = stage.Add("parent", &g_undoBlock.Parent, Scan::ValueType::FourBytes);
            parent.Options.RecursiveSetValue = true;
            stage.Add("child", &g_undoBlock.Child, Scan::ValueType::FourBytes, &parent);
            stage.Add("lines", g_undoBlock.Lines, Scan::ValueType::String).SetLength(3);
            Table::MemoryRecord& name = stage.Add("name", g_undoBlock.Name, Scan::ValueType::String);
            name.SetLength(12);
            name.Active = true;
            Table::MemoryRecord& listed = stage.Add("listed", g_undoBlock.Listed, Scan::ValueType::String);
            listed.SetLength(4);
            listed.DropDown = { { "Al", "Alfred" } };
            stage.Change("1234567");
            CHECK_MSG(g_undoBlock.Rounded == 1234567.0f && g_undoBlock.Choice == 1234567 && g_undoBlock.Pointer == reinterpret_cast<void*>(0x1234567) && g_undoBlock.Parent == 1234567 && g_undoBlock.Child == 1234567 &&
                          std::string(g_undoBlock.Lines) == "1234567" && std::string(g_undoBlock.Name) == "1234567" && std::string(g_undoBlock.Listed) == "1234567",
                "Change Value did not write every record");
            g_undoBlock.Name[10] = '2';
            stage.Undo();
            CHECK_MSG(g_undoBlock.Rounded == before.Rounded, Format("undo of a float gives %.17g", g_undoBlock.Rounded));
            CHECK_MSG(frozen.FrozenBytes == engine.ReadRecord(frozen) && name.FrozenBytes == engine.ReadRecord(name), "after the undo a freeze holds another value than the memory");
            CHECK_MSG(g_undoBlock.Choice == before.Choice, Format("undo of a value with a drop-down entry gives %d", g_undoBlock.Choice));
            CHECK_MSG(g_undoBlock.Pointer == before.Pointer, Format("undo of a pointer with a symbol gives %p", g_undoBlock.Pointer));
            CHECK_MSG(g_undoBlock.Parent == before.Parent && g_undoBlock.Child == before.Child, Format("undo of a parent and its child gives %d and %d", g_undoBlock.Parent, g_undoBlock.Child));
            CHECK_MSG(std::memcmp(g_undoBlock.Lines, before.Lines, sizeof(before.Lines)) == 0, "undo of a longer text than the record gives " + BytesAt(g_undoBlock.Lines, sizeof(before.Lines)));
            CHECK_MSG(std::string(g_undoBlock.Name) == "Bob" && g_undoBlock.Name[10] == '2', "undo of a text in a longer record, behind which the game counted from 1 to 2, gives " + std::string(g_undoBlock.Name) + " and " + g_undoBlock.Name[10]);
            CHECK_MSG(std::memcmp(g_undoBlock.Listed, before.Listed, sizeof(before.Listed)) == 0, "undo of a longer text than the record, which has a drop-down list, gives " + BytesAt(g_undoBlock.Listed, sizeof(before.Listed)));

            // only the bits of the record go back
            engine.NewTable();
            stage.Add("bits", &g_undoBlock.Bits, Scan::ValueType::Binary).SetBits(1, 3);
            stage.Change("010");
            CHECK_MSG(g_undoBlock.Bits == 0b10100100, Format("Change Value of three bits gives %02X", g_undoBlock.Bits));
            g_undoBlock.Bits ^= 0x80;
            stage.Undo();
            CHECK_MSG(g_undoBlock.Bits == 0b00101010, Format("undo of three bits gives %02X", g_undoBlock.Bits));

            // a parent that was written before its child failed comes back too; a change that wrote nothing leaves the undo alone
            engine.NewTable();
            Table::MemoryRecord& written = stage.Add("parent", &g_undoBlock.Parent, Scan::ValueType::FourBytes);
            written.Options.RecursiveSetValue = true;
            stage.Add("child", nullptr, Scan::ValueType::FourBytes, &written);
            stage.Change("77");
            CHECK_EQ(g_undoBlock.Parent, 77);
            stage.Change("no number");
            stage.Undo();
            CHECK_MSG(g_undoBlock.Parent == before.Parent, Format("undo of a parent whose child could not be written gives %d", g_undoBlock.Parent));
        }

        // The undo of values behind a pointer that leads somewhere else by then.
        void ValueUndoBehindAPointer()
        {
            static volatile std::int32_t numbers[2] = { 5, 6 };
            static volatile std::int32_t others[2] = { 5, 6 };
            static char texts[2][8] = { "Hello", "World" };
            static const volatile void* volatile number = &numbers[0];
            static const volatile void* volatile other = &others[0];
            static const volatile void* volatile text = texts[0];
            ValueUndoStage stage;
            Table::MemoryRecord& frozen = stage.Add("frozen", &number, Scan::ValueType::FourBytes);
            Table::MemoryRecord& name = stage.Add("frozen text", &text, Scan::ValueType::String);
            Table::MemoryRecord& loose = stage.Add("not frozen", &other, Scan::ValueType::FourBytes);
            frozen.Offsets = name.Offsets = loose.Offsets = { "0" };
            name.SetLength(6);
            frozen.Active = name.Active = true;
            stage.Change("77");
            CHECK(numbers[0] == 77 && others[0] == 77 && std::string(texts[0]) == "77");
            number = &numbers[1];
            other = &others[1];
            text = texts[1];
            stage.Freeze();
            CHECK(numbers[1] == 77 && std::string(texts[1]) == "77");
            const std::string said = stage.Undo();
            stage.Freeze();
            CHECK_MSG(numbers[1] == 5 && std::string(texts[1]) == "Hello", Format("undo of 5 and \"Hello\", frozen behind a pointer that moved: the freeze writes %d and \"%s\"", static_cast<int>(numbers[1]), texts[1]));
            CHECK_MSG(others[1] == 6 && said.find(Hex(reinterpret_cast<std::uintptr_t>(&others[0]))) != std::string::npos && said.find("no longer leads there") != std::string::npos,
                Format("undo of a value behind a pointer that moved leaves %d there and says", static_cast<int>(others[1])) + said);

            // a pointer and the value it leads to, changed with Set Value of Children Too
            static void* held = nullptr;
            static void* reached = &held;
            static void* holder = &held;
            stage.App.NewTable();
            Table::MemoryRecord& parent = stage.Add("pointer", &holder, Scan::ValueType::Pointer);
            parent.Options.RecursiveSetValue = true;
            Table::MemoryRecord& child = stage.App.Table().AddValue("reached", "+0", Scan::ValueType::Pointer, &parent);
            child.Offsets = { "0" };
            stage.Change(Hex(reinterpret_cast<std::uintptr_t>(&reached)));
            CHECK(holder == &reached && reached == &reached && held == nullptr);
            stage.Undo();
            CHECK_MSG(holder == &held && reached == &held && held == nullptr, Format("undo of a pointer and the value it leads to: the pointer is %s, the value %s", holder == &held ? "back" : "not back", reached == &held ? "back" : "not back"));

            // a custom type gets the address its value is written to, also when its function moves the pointer
            number = &numbers[0];
            numbers[0] = 5;
            numbers[1] = 6;
            stage.App.NewTable();
            CHECK(stage.App.Lua().Run(Format("registerCustomTypeLua('Moves', 4, function(a) return a end, function(v) writeQword(0x%s, 0x%s) return v, 0, 0, 0 end)", Hex(reinterpret_cast<std::uintptr_t>(&number)).c_str(),
                                          Hex(reinterpret_cast<std::uintptr_t>(&numbers[1])).c_str()), "own type").Ok());
            Table::MemoryRecord& moves = stage.Add("moves", &number, Scan::ValueType::FourBytes);
            moves.CustomTypeName = "Moves";
            moves.Offsets = { "0" };
            stage.Change("77");
            CHECK_MSG(number == &numbers[1] && numbers[0] == 77 && numbers[1] == 6, Format("a type whose function moves the pointer: 77 for the first of 5 and 6 gives %d and %d", static_cast<int>(numbers[0]), static_cast<int>(numbers[1])));
        }

        // One change that writes the same memory more than once: the undo and the freezes get what was there before the first write.
        void ValueUndoOfSharedMemory()
        {
            static std::int32_t number;
            {
                ValueUndoStage stage;
                number = 5;
                Table::MemoryRecord& parent = stage.Add("parent", &number, Scan::ValueType::FourBytes);
                parent.Options.RecursiveSetValue = true;
                for (const Scan::ValueType type : { Scan::ValueType::FourBytes, Scan::ValueType::Byte, Scan::ValueType::FourBytes })
                    stage.App.Table().AddValue("child", "+0", type, &parent);
                parent.Children.back()->Active = true;
                stage.Change("77");
                CHECK_EQ(number, 77);
                stage.Undo();
                stage.Freeze();
                CHECK_MSG(number == 5, Format("undo of 5, changed in a parent and three children at its address, one of them frozen, gives %d", number));
            }
            {
                ValueUndoStage stage;
                number = 5;
                const int first = stage.Add("first", &number, Scan::ValueType::FourBytes).Id;
                stage.Add("second", &number, Scan::ValueType::FourBytes);
                stage.Change("77");
                stage.App.Table().Remove(*stage.App.Table().FindById(first));
                stage.Undo();
                CHECK_MSG(number == 5, Format("undo of 5, changed in two records at one address of which the first is deleted, gives %d", number));
            }
            // three arrays that cover each other in part, written from the last one to the first
            for (const bool deleted : { false, true })
            {
                static std::uint8_t bytes[8];
                for (int i = 0; i < 8; ++i)
                    bytes[i] = static_cast<std::uint8_t>(0x50 + i);
                ValueUndoStage stage;
                Table::MemoryRecord& last = stage.Add("4 to 7", &bytes[4], Scan::ValueType::ByteArray);
                Table::MemoryRecord& middle = stage.Add("2 to 5", &bytes[2], Scan::ValueType::ByteArray);
                Table::MemoryRecord& whole = stage.Add("0 to 7", &bytes[0], Scan::ValueType::ByteArray);
                last.SetLength(4);
                middle.SetLength(4);
                whole.SetLength(8);
                whole.Active = true;
                stage.Change("90 91 92");
                CHECK_EQ(BytesAt(bytes, 8), std::string("90 91 92 91 92 91 92 57"));
                if (deleted)
                    stage.App.Table().Remove(last);
                stage.Undo();
                stage.Freeze();
                CHECK_MSG(BytesAt(bytes, 8) == (deleted ? "50 51 52 53 54 91 92 57" : "50 51 52 53 54 55 56 57"),
                    std::string("undo of 50 .. 57, changed in three arrays that overlap, the longest one frozen") + (deleted ? ", the last one deleted" : "") + ", gives " + BytesAt(bytes, 8));
            }
            // frozen both, a pointer and the value it leads to
            {
                static void* held;
                static void* reached;
                static void* holder;
                held = nullptr;
                reached = holder = &held;
                ValueUndoStage stage;
                Table::MemoryRecord& parent = stage.Add("pointer", &holder, Scan::ValueType::Pointer);
                parent.Options.RecursiveSetValue = true;
                Table::MemoryRecord& child = stage.App.Table().AddValue("reached", "+0", Scan::ValueType::Pointer, &parent);
                child.Offsets = { "0" };
                parent.Active = child.Active = true;
                stage.Change(Hex(reinterpret_cast<std::uintptr_t>(&reached)));
                CHECK(holder == &reached && reached == &reached && held == nullptr);
                stage.Undo();
                stage.Freeze();
                CHECK_MSG(holder == &held && reached == &held && held == nullptr, Format("undo of a pointer and the value it leads to, both frozen: the pointer is %s, the value %s, and the freeze writes %p over 0",
                    holder == &held ? "back" : "not back", reached == &held ? "back" : "not back", held));
            }
            // the same with only the value frozen, and the game moves the pointer before the undo
            {
                static void* places[3];
                static void* holder;
                for (void*& place : places)
                    place = &place + 8;
                holder = &places[0];
                ValueUndoStage stage;
                Table::MemoryRecord& parent = stage.Add("pointer", &holder, Scan::ValueType::Pointer);
                parent.Options.RecursiveSetValue = true;
                Table::MemoryRecord& child = stage.App.Table().AddValue("reached", "+0", Scan::ValueType::Pointer, &parent);
                child.Offsets = { "0" };
                CHECK(stage.App.SetActive(child, true).Ok());
                stage.Change(Hex(reinterpret_cast<std::uintptr_t>(&places[1])));
                CHECK(holder == &places[1] && places[1] == &places[1]);
                holder = &places[2];
                stage.Freeze();
                CHECK(places[2] == &places[1]);
                stage.Undo();
                stage.Freeze();
                CHECK_MSG(holder == &places[0] && places[0] == &places[0] + 8, Format("undo of a pointer and the frozen value it leads to, after the game moved the pointer: the freeze writes %p over %p", places[0], static_cast<void*>(&places[0] + 8)));
            }
        }

        // The undo keeps to what the change wrote, whatever the record is by then.
        void ValueUndoOfAChangedRecord()
        {
            static volatile std::int32_t numbers[2];
            static const volatile void* volatile number;
            for (const auto& [before, there] : { std::pair(false, 6), std::pair(true, 6), std::pair(false, 5) })
            {
                numbers[0] = 5;
                numbers[1] = there;
                number = &numbers[0];
                ValueUndoStage stage;
                Table::MemoryRecord& record = stage.Add("moving", &number, Scan::ValueType::FourBytes);
                record.Offsets = { "0" };
                record.Active = before;
                stage.Change("77");
                CHECK(numbers[0] == 77 && stage.App.SetActive(record, false).Ok());
                number = &numbers[1];
                CHECK(stage.App.SetActive(record, true).Ok());
                const std::string said = stage.Undo();
                stage.Freeze();
                CHECK_MSG(numbers[1] == there && said.find("no longer leads there") != std::string::npos,
                    Format("undo of a value whose record was %sfrozen at another place afterwards: the %d there is now %d and the undo says", before ? "frozen, and then " : "", there, static_cast<int>(numbers[1])) + said);
            }
            // selected together with its parent, a child is written twice
            {
                static std::int32_t other;
                numbers[0] = other = 5;
                numbers[1] = 6;
                number = &numbers[0];
                ValueUndoStage stage;
                Table::MemoryRecord& parent = stage.Add("parent", &other, Scan::ValueType::FourBytes);
                parent.Options.RecursiveSetValue = true;
                Table::MemoryRecord& child = stage.App.Table().AddValue("moving", Hex(reinterpret_cast<std::uintptr_t>(&number)), Scan::ValueType::FourBytes, &parent);
                child.Offsets = { "0" };
                child.Active = true;
                stage.Change("77", true);
                CHECK(numbers[0] == 77 && other == 77);
                number = &numbers[1];
                stage.Freeze();
                const std::string said = stage.Undo();
                stage.Freeze();
                CHECK_MSG(numbers[1] == 5 && other == 5 && said.empty(), Format("undo of 5 in a frozen child behind a pointer that moved, selected with its parent: the freeze writes %d and the undo says", static_cast<int>(numbers[1])) + said);
            }
            {
                static std::uint8_t bytes[8];
                for (int i = 0; i < 8; ++i)
                    bytes[i] = static_cast<std::uint8_t>(0x50 + i);
                ValueUndoStage stage;
                Table::MemoryRecord& record = stage.Add("byte", &bytes[0], Scan::ValueType::Byte);
                stage.Change("77");
                CHECK_EQ(static_cast<int>(bytes[0]), 77);
                record.Type = Scan::ValueType::Binary;
                record.SetBits(32, 8);
                stage.Undo();
                CHECK_MSG(BytesAt(bytes, 8) == "50 51 52 53 54 55 56 57", "undo of the byte 50, whose record shows bits 32 to 39 by then, gives " + BytesAt(bytes, 8));
            }
        }

        // A symbol lookup callback that deletes a record while its change is undone: the undo lets go of it and goes on with the next one.
        void ValueUndoOfADeletedRecord(bool bits, int lookup)
        {
            static std::int32_t numbers[2];
            numbers[0] = 5;
            numbers[1] = 6;
            ValueUndoStage stage;
            stage.Add("stays", &numbers[0], Scan::ValueType::FourBytes);
            Table::MemoryRecord& gone = stage.App.Table().AddValue("gone", "gonenumber", bits ? Scan::ValueType::Binary : Scan::ValueType::FourBytes);
            const int id = gone.Id;
            if (bits)
                gone.SetBits(0, 8);
            gone.Active = true;
            // the memory of the record is filled again, as it would be a little later, and nothing may write there after that
            const Status ready = stage.App.Lua().Run(Format("function filled(i) return string.rep('\\1', %zu + i %% 80) end\n"
                "registerSymbolLookupCallback(function(name) if name ~= 'gonenumber' then return end if armed then armed = armed - 1 end if armed == 0 then armed = nil "
                "getAddressList().getMemoryRecordByID(%d).destroy() kept = {} for i = 1, 4000 do kept[i] = filled(i) end end return 0x%s end, slFailure)",
                sizeof(Table::MemoryRecord) - 64, id, Hex(reinterpret_cast<std::uintptr_t>(&numbers[1])).c_str()), "deletes");
            CHECK_MSG(ready.Ok(), ready.Text);
            stage.Change("1");
            CHECK(numbers[0] == 1 && numbers[1] == 1);
            stage.App.Lua().Run(Format("armed = %d", lookup), "arm");
            const std::string said = stage.Undo();
            const Status intact = stage.App.Lua().Run("assert(kept, 'not deleted') for i = 1, 4000 do assert(kept[i] == filled(i), 'written after it was freed') end", "intact");
            const std::string what = Format("undo of %s, deleted in lookup %d: ", bits ? "bits" : "a number", lookup);
            CHECK_MSG(intact.Ok(), what + intact.Text);
            CHECK_MSG(!stage.App.Table().FindById(id) && numbers[0] == 5 && said.empty(), what + Format("the next one gives %d and the undo says", numbers[0]) + said);
        }

        // The same while the places of a record are looked at for protected values, and while the answer to that question is
        // noted: what lies in the memory of the record by then is neither read nor written.
        void ProtectedPlaceOfADeletedRecord(bool answered)
        {
            static std::int32_t number;
            ValueUndoStage stage;
            const int id = stage.App.Table().AddValue("gone", "gonenumber", Scan::ValueType::FourBytes).Id;
            // ∑ ResolvedAddress and ObscuredAt lie side by side: the memory is filled again with two numbers in turn, so they differ
            const Status ready = stage.App.Lua().Run(Format("function filled(i) return string.rep(string.rep('\\1', 8) .. string.rep('\\2', 8), 100):sub(1, %zu + i %% 80) end\n"
                "registerSymbolLookupCallback(function(name) if name ~= 'gonenumber' or kept then return end "
                "getAddressList().getMemoryRecordByID(%d).destroy() kept = {} for i = 1, 4000 do kept[i] = filled(i) end return 0x%s end, slFailure)",
                sizeof(Table::MemoryRecord) - 64, id, Hex(reinterpret_cast<std::uintptr_t>(&number)).c_str()), "deletes");
            CHECK_MSG(ready.Ok(), ready.Text);
            std::size_t places = 0;
            if (answered)
                stage.Space.RememberObscured({ id }, { 0x0101010101010101, 0x0202020202020202 });
            else
                places = stage.Space.UnansweredPlaces({ id }).size();
            const Status intact = stage.App.Lua().Run("assert(kept, 'not deleted') for i = 1, 4000 do assert(kept[i] == filled(i), 'written after it was freed') end", "intact");
            CHECK_MSG(intact.Ok(), std::string(answered ? "the answer is noted for a deleted record: " : "a deleted record is looked at: ") + intact.Text);
            CHECK_MSG(places == 0, "a deleted record has " + std::to_string(places) + " places to ask about");
        }

        // The undo of a change in one process writes nothing into the process opened afterwards.
        void ValueUndoAfterAnotherProcess(const std::filesystem::path& targetPath)
        {
            void* const shared = ::VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            std::wstring command = L"\"" + targetPath.wstring() + L"\"";
            STARTUPINFOW startup{ sizeof(startup) };
            PROCESS_INFORMATION target{};
            CHECK(::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &target));
            ::Sleep(300);
            std::int32_t there = 55;
            CHECK(::VirtualAllocEx(target.hProcess, shared, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) == shared && ::WriteProcessMemory(target.hProcess, shared, &there, sizeof(there), nullptr));
            {
                ValueUndoStage stage;
                stage.Add("shared", shared, Scan::ValueType::FourBytes);
                stage.Change("77");
                CHECK_EQ(*static_cast<std::int32_t*>(shared), 77);
                CHECK(stage.App.OpenProcess(MakeProcessId(target.dwProcessId)).Ok());
                stage.Undo();
                CHECK(::ReadProcessMemory(target.hProcess, shared, &there, sizeof(there), nullptr));
                CHECK_MSG(there == 55, Format("the undo of a change in the process before wrote %d over 55", there));
            }
            ::TerminateProcess(target.hProcess, 0);
            ::CloseHandle(target.hProcess);
            ::CloseHandle(target.hThread);
            ::VirtualFree(shared, 0, MEM_RELEASE);
        }

        volatile std::int32_t g_choice = 0;
        volatile std::int32_t g_weapon = 0;

        // Change Value on Enter starts at the record's own value, not at the row the last dialog was left on.
        void ValueDialogStartsAtTheValue()
        {
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            Table::MemoryRecord& record = engine.Table().AddValue("choice", Format("%llX", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(&g_choice))), Scan::ValueType::FourBytes);
            record.DropDown = { { "0", "Off" }, { "1", "Slow" }, { "2", "Fast" } };
            engine.Table().Select(record.Id, false);
            for (const std::int32_t value : { 0, 1 })
            {
                g_choice = value;
                engine.RefreshValues(true);
                frames.Frames(workspace, 3);
                frames.Key(workspace, ImGuiKey_Enter, "##addresslist");
                frames.Frames(workspace, 2);
                CHECK_MSG(ShowsWindow("Change value##main"), "Enter opened no Change Value dialog");
                frames.Key(workspace, ImGuiKey_DownArrow);
                frames.Key(workspace, ImGuiKey_Enter);
                frames.Frames(workspace, 3);
                CHECK_MSG(g_choice == value + 1, Format("one row down from the value %d is %d", value, g_choice));
            }
            const auto oneRowDown = [&]
                {
                    g_choice = 0;
                    engine.RefreshValues(true);
                    frames.Frames(workspace, 3);
                    frames.Key(workspace, ImGuiKey_Enter, "##addresslist");
                    frames.Frames(workspace, 2);
                    frames.Key(workspace, ImGuiKey_DownArrow);
                    frames.Key(workspace, ImGuiKey_Enter);
                    frames.Frames(workspace, 3);
                    return g_choice;
                };
            record.DropDown = { { "0", "Slot : Axe" }, { "1", "Slot : Bow" } };
            record.DropDownDescriptionOnly = true;
            const std::int32_t described = oneRowDown();
            CHECK_MSG(described == 1, Format("one row down from the description \"Slot : Axe\" is %d", described));
            // with several records selected, the list and the row are those of the record Enter is pressed on
            record.DropDown = { { "0", "Off" }, { "1", "On" } };
            record.DropDownDescriptionOnly = false;
            Table::MemoryRecord& weapon = engine.Table().AddValue("weapon", Format("%llX", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(&g_weapon))), Scan::ValueType::FourBytes);
            weapon.DropDown = { { "10", "Sword" }, { "20", "Axe" }, { "30", "Bow" } };
            frames.Frames(workspace, 3);
            frames.Key(workspace, ImGuiKey_Home, "##addresslist");
            engine.Table().Select(weapon.Id, false);
            engine.Table().Select(record.Id, true);
            const std::int32_t several = oneRowDown();
            CHECK_MSG(several == 1, Format("one row down from the value 0 with another record selected before it is %d", several));
            engine.NewTable();
        }

        // A list that shows descriptions only, and a description that is the value of another entry: what is picked is written, what is typed is a description.
        void ValueDialogWritesThePickedEntry()
        {
            static volatile std::int32_t level = 0;
            static volatile std::int32_t below = 0;
            static volatile std::uint8_t bits = 0;
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            Table::MemoryRecord& record = engine.Table().AddValue("level", Hex(reinterpret_cast<std::uintptr_t>(&level)), Scan::ValueType::FourBytes);
            record.Options.RecursiveSetValue = true;
            Table::MemoryRecord& child = engine.Table().AddValue("below", Hex(reinterpret_cast<std::uintptr_t>(&below)), Scan::ValueType::FourBytes, &record);
            record.DropDown = child.DropDown = { { "1", "0" }, { "2", "1" }, { "3", "2" } };
            record.DropDownDescriptionOnly = child.DropDownDescriptionOnly = true;
            engine.Table().Select(record.Id, false);
            const auto change = [&](const std::function<void()>& what)
                {
                    engine.RefreshValues(true);
                    frames.Frames(workspace, 3);
                    frames.Key(workspace, ImGuiKey_Enter, "##addresslist");
                    frames.Frames(workspace, 2);
                    CHECK_MSG(ShowsWindow("Change value##main"), "Enter opened no Change Value dialog");
                    what();
                    frames.Key(workspace, ImGuiKey_Enter);
                    frames.Frames(workspace, 3);
                };
            const auto writes = [&](const char* what, std::int32_t from, std::int32_t wanted, const std::function<void()>& keys)
                {
                    level = from;
                    below = 7;
                    change(keys);
                    CHECK_MSG(level == wanted && below == wanted, Format("%s with the value %d writes %d and %d below it, wanted %d", what, from, static_cast<int>(level), static_cast<int>(below), wanted));
                };
            for (const std::int32_t value : { 1, 2, 3 })
                writes("Enter", value, value, [] {});
            writes("one row down", 1, 2, [&] { frames.Key(workspace, ImGuiKey_DownArrow); });
            writes("one row down", 2, 3, [&] { frames.Key(workspace, ImGuiKey_DownArrow); });
            const auto type = [&](const char* text)
                {
                    frames.Activate(workspace, "Change value##main", "##newvalue");
                    ImGui::GetIO().AddInputCharactersUTF8(text);
                    frames.Frames(workspace, 2);
                };
            writes("the description 1 typed", 3, 2, [&] { type("1"); });
            writes("the description 1 typed after a row was picked", 1, 2, [&] {
                frames.Key(workspace, ImGuiKey_DownArrow);
                frames.Key(workspace, ImGuiKey_DownArrow);
                type("1");
            });
            writes("the value 3 typed, which is no description", 1, 3, [&] { type("3"); });

            // the undo of bits writes their value too
            engine.NewTable();
            bits = 1;
            Table::MemoryRecord& flags = engine.Table().AddValue("flags", Hex(reinterpret_cast<std::uintptr_t>(&bits)), Scan::ValueType::Binary);
            flags.SetBits(0, 1);
            flags.DropDown = { { "1", "0" }, { "0", "1" } };
            flags.DropDownDescriptionOnly = true;
            engine.Table().Select(flags.Id, false);
            change([&] { frames.Key(workspace, ImGuiKey_DownArrow); });
            CHECK_EQ(static_cast<int>(bits), 0);
            frames.Press(workspace, "##addresslist", ImGuiKey_Z, ImGuiMod_Ctrl);
            frames.Frames(workspace, 3);
            CHECK_MSG(bits == 1, Format("undo of the bit 1, which is the description of another entry, gives %d", static_cast<int>(bits)));
            engine.NewTable();
        }

        // The record editor opened on record 5 of one table, then another table loaded: Apply must not write into record 5 of
        // the new table.
        void RecordEditorAfterTableReplaced()
        {
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            CHECK(engine.LoadTable(WriteGroups("editor-a.CT", "a"), false).Ok());
            workspace.OpenRecordEditor(5);
            frames.Frames(workspace, 5);
            CHECK_MSG(ShowsWindow("###record5"), "no record editor");
            CHECK(engine.LoadTable(WriteGroups("editor-b.CT", "b"), false).Ok());
            frames.Frames(workspace, 2);
            frames.Activate(workspace, "###record5", "Apply");
            const Table::MemoryRecord* record = engine.Table().FindById(5);
            CHECK_MSG(record && record->Description.find("b 5") != std::string::npos,
                "record 5 of table b after Apply in the editor opened for table a: " + (record ? record->Description : std::string("missing")));
            workspace.OpenRecordEditor(5);
            frames.Frames(workspace, 3);
            CHECK_MSG(ShowsWindow("###record5"), "opening record 5 of table b showed no record editor");
        }

        // The record editor shows where a pointer leads as the address list does: in a 32-bit process the offset FFFFFFF0 is -10.
        void PointerPathOfA32BitProcess(const std::filesystem::path& targetPath)
        {
            const std::filesystem::path target32 = targetPath.parent_path() / L"TestTarget32.exe";
            std::wstring command = L"\"" + target32.wstring() + L"\"";
            STARTUPINFOW startup{ sizeof(startup) };
            PROCESS_INFORMATION target{};
            CHECK(::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &target));
            ::Sleep(300);
            {
                Settings settings;
                Engine engine(settings);
                UiFrames frames;
                FakeShell shell;
                Workspace workspace(engine, shell);
                CHECK(engine.OpenProcess(MakeProcessId(target.dwProcessId)).Ok());
                const std::uint64_t world = engine.Evaluate("TestTarget32.g_world").value_or(0);
                const std::uint64_t pointer = engine.Process()->ReadPointer(world).value_or(0);
                CHECK(pointer != 0);
                Table::MemoryRecord& record = engine.Table().AddValue("below the world", Hex(world), Scan::ValueType::FourBytes);
                record.Offsets = { "FFFFFFF0" };
                workspace.OpenRecordEditor(record.Id);
                frames.Frames(workspace, 5);
                std::string shown;
                frames.Frame([&] {
                    ImGui::LogToBuffer();
                    workspace.Draw();
                    shown = ImGui::GetCurrentContext()->LogBuffer.c_str();
                    ImGui::LogFinish();
                });
                const std::size_t step = shown.find("[" + Hex(pointer) + "] + FFFFFFF0");
                CHECK_MSG(step != std::string::npos && shown.substr(step, 60).find(" " + Hex(pointer - 0x10) + " ") != std::string::npos,
                    "[" + Hex(world) + "] + FFFFFFF0 is " + Hex(pointer - 0x10) + ", the record editor shows " + (step == std::string::npos ? "no step" : shown.substr(step, 60)));
            }
            ::TerminateProcess(target.hProcess, 0);
            ::CloseHandle(target.hProcess);
            ::CloseHandle(target.hThread);
        }

        // The record editor shows where an address counted from the record above leads: cut to 32 bits in a 32-bit process, and only there.
        void RelativeAddressInTheEditor(const std::filesystem::path& targetPath)
        {
            for (const wchar_t* name : { L"TestTarget32.exe", L"TestTarget.exe" })
            {
                std::wstring command = L"\"" + (targetPath.parent_path() / name).wstring() + L"\"";
                STARTUPINFOW startup{ sizeof(startup) };
                PROCESS_INFORMATION target{};
                CHECK(::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &target));
                ::Sleep(300);
                {
                    Settings settings;
                    Engine engine(settings);
                    UiFrames frames;
                    FakeShell shell;
                    Workspace workspace(engine, shell);
                    CHECK(engine.OpenProcess(MakeProcessId(target.dwProcessId)).Ok());
                    const bool narrow = engine.Process()->PointerSize() == 4;
                    Table::MemoryRecord& above = engine.Table().AddValue("above", "20000", Scan::ValueType::FourBytes);
                    for (const auto& [written, wanted] : { std::pair<std::string, std::uint64_t>{ "+FFFFFFF0", narrow ? 0x1FFF0 : 0x10001FFF0 }, { "-20010", narrow ? 0xFFFFFFF0 : 0 - std::uint64_t{ 0x10 } } })
                    {
                        Table::MemoryRecord& record = engine.Table().AddValue("below", written, Scan::ValueType::FourBytes, &above);
                        workspace.OpenRecordEditor(record.Id);
                        frames.Frames(workspace, 5);
                        std::string shown;
                        frames.Frame([&] {
                            ImGui::LogToBuffer();
                            workspace.Draw();
                            shown = ImGui::GetCurrentContext()->LogBuffer.c_str();
                            ImGui::LogFinish();
                        });
                        const std::string sum = "20000 " + written.substr(0, 1) + " " + written.substr(1);
                        const std::size_t at = shown.find(sum);
                        CHECK_MSG(at != std::string::npos && shown.substr(at, 60).find(" " + Hex(wanted) + " ") != std::string::npos,
                            Format("%d bit: ", narrow ? 32 : 64) + sum + " is " + Hex(wanted) + ", the record editor shows " + (at == std::string::npos ? "no sum" : shown.substr(at, 60)));
                    }
                }
                ::TerminateProcess(target.hProcess, 0);
                ::CloseHandle(target.hProcess);
                ::CloseHandle(target.hThread);
            }
        }

        // The address list with the record "stays" and below it the double "goes".
        struct TwoRecords
        {
            Settings Config;
            Engine App{ Config };
            UiFrames Frames;
            FakeShell Shell;
            Workspace Space{ App, Shell };
            int Stays = 0;
            int Goes = 0;
            std::string During; // what the frame drew in which a record went away

            TwoRecords()
            {
                static std::string clipboard; // stands in for the user's
                ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { clipboard = text; };
                ImGui::GetPlatformIO().Platform_GetClipboardTextFn = [](ImGuiContext*) { return clipboard.c_str(); };
                Stays = App.Table().AddValue("stays", "0", Scan::ValueType::FourBytes).Id;
                Goes = App.Table().AddValue("goes", "0", Scan::ValueType::Double).Id;
                App.Table().Select(Goes, false);
                Draw(3);
            }

            void Draw(int count, const std::function<void()>& first = {})
            {
                for (int i = 0; i < count; ++i)
                {
                    const std::size_t before = App.Table().Count();
                    std::string text;
                    Frames.Frame([&] {
                        if (i == 0 && first)
                            first();
                        ImGui::LogToBuffer();
                        Space.Draw();
                        text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                        ImGui::LogFinish();
                    });
                    if (App.Table().Count() < before)
                        During = text;
                }
            }

            const ImGuiTable* List() const
            {
                const ImGuiTable* list = nullptr;
                ImGuiContext& context = *ImGui::GetCurrentContext();
                for (int i = 0; i < context.Tables.GetMapSize(); ++i)
                {
                    const ImGuiTable* table = context.Tables.TryGetMapData(i);
                    if (table && table->LastFrameActive >= context.FrameCount - 1 && std::string(table->InnerWindow->Name).find("##records") != std::string::npos)
                        list = table;
                }
                CHECK_MSG(list, "no address list");
                return list;
            }

            // The list ends in an empty row; the record above it is the last one.
            void ClickLast(ImGuiMouseButton button, int column, int clicks = 1)
            {
                const ImGuiTable* list = List();
                if (!list)
                    return;
                ImGui::GetIO().AddMousePosEvent(list->Columns[column].WorkMinX + 4.0f, list->RowPosY1 - 8.0f);
                Draw(2);
                for (int i = 0; i < clicks * 2; ++i)
                {
                    ImGui::GetIO().AddMouseButtonEvent(button, i % 2 == 0);
                    Draw(1);
                }
                Draw(1);
            }

            // Chooses an item of the open context menu, or with "##Menu_" of its open submenu. The items of a type list have the kind in their ID.
            void Choose(const char* item, const char* menu = "##Popup_", const int* kind = nullptr)
            {
                bool found = false;
                Draw(1, [&] {
                    for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                    {
                        if (!found && window->WasActive && std::string(window->Name).find(menu) != std::string::npos)
                        {
                            ImGui::FocusWindow(window);
                            ImGui::ActivateItemByID(ImHashStr(item, 0, kind ? ImHashData(kind, sizeof(*kind), window->ID) : window->ID));
                            found = true;
                        }
                    }
                });
                Draw(3);
                CHECK_MSG(found, std::string("no menu for ") + item);
            }

            void ChooseOption(const char* item)
            {
                Choose(ICON_FA_COG "  Record Options");
                Choose(item, "##Menu_00");
            }

            void Press(ImGuiKey key, bool ctrl = false)
            {
                Draw(1, [] {
                    for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                    {
                        if (window->WasActive && std::string(window->Name).find("##addresslist") != std::string::npos)
                            ImGui::FocusWindow(window);
                    }
                });
                ImGuiIO& io = ImGui::GetIO();
                for (const bool down : { true, false })
                {
                    if (ctrl)
                    {
                        io.AddKeyEvent(ImGuiMod_Ctrl, down);
                        io.AddKeyEvent(ImGuiKey_LeftCtrl, down);
                    }
                    io.AddKeyEvent(key, down);
                    Draw(1);
                }
                Draw(2);
            }

            void Handle(const char* event, const char* answer)
            {
                const Status set = App.Lua().Run(std::string("getAddressList().") + event + " = function(list, record) record.destroy() return " + answer + " end", "test");
                CHECK_MSG(set.Ok(), set.Text);
            }
        };

        // Cut deletes the records only when the clipboard holds them.
        void CutKeepsWhatIsNotCopied()
        {
            static std::string clipboard;
            static int held;     // so many calls more another program holds the clipboard
            static bool changes; // the clipboard changes the line ends
            const auto cut = [](const char* what, int calls, bool ends, bool deleted, const char* name = "goes")
                {
                    TwoRecords list;
                    list.App.Table().FindById(list.Goes)->Description = name;
                    clipboard = "before";
                    held = calls;
                    changes = ends;
                    ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text)
                        {
                            if (held > 0 && held--)
                                return;
                            // through UTF-16, as Dear ImGui does it on Windows
                            std::vector<wchar_t> wide(static_cast<std::size_t>(::MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0)));
                            ::MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), static_cast<int>(wide.size()));
                            std::vector<char> narrow(static_cast<std::size_t>(::WideCharToMultiByte(CP_UTF8, 0, wide.data(), -1, nullptr, 0, nullptr, nullptr)));
                            ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), -1, narrow.data(), static_cast<int>(narrow.size()), nullptr, nullptr);
                            clipboard.clear();
                            for (text = narrow.data(); *text; ++text)
                                clipboard += changes && *text == '\n' ? "\r\n" : std::string(1, *text);
                        };
                    ImGui::GetPlatformIO().Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char* { return held > 0 && held-- ? nullptr : clipboard.c_str(); };
                    list.Press(ImGuiKey_X, true);
                    std::string said;
                    for (const Notice& notice : list.App.Notifications().Visible(list.App.Now(), 3600.0))
                        said += " | " + notice.Text;
                    const bool gone = !list.App.Table().FindById(list.Goes);
                    CHECK_MSG(gone == deleted && gone == (clipboard.find("goes") != std::string::npos) && list.App.Table().FindById(list.Stays), std::string(what) + ": Cut " +
                        (gone ? "deleted" : "kept") + " the record, the clipboard holds " + clipboard);
                    CHECK_MSG((said.find("The clipboard could not be written.") != std::string::npos) == !deleted && (said.find("Copied 1 record") != std::string::npos) == deleted, std::string(what) + ": Cut says" + said);
                };
            cut("a clipboard that takes nothing", 1000000, false, false);
            cut("a clipboard held for a moment", 3, false, true);
            cut("a clipboard that changes the line ends", 0, true, true);
            cut("a clipboard", 0, false, true);
            cut("a name with umlauts and an emoji", 0, false, true, "goes \xC3\xBC \xF0\x9F\x98\x80");
            cut("a name in Latin-1", 0, false, true, "goes \xFC");
            cut("a UTF-8 name cut in the middle", 0, false, true, "goes \xE4\xB8");
            cut("a surrogate in UTF-8", 0, false, true, "goes \xED\xA0\xBD");
        }

        // Cut, or a handler of the table, deletes the record whose row is being drawn: the row ends there and reads nothing more of it.
        void RowOfADeletedRecord()
        {
            const auto check = [](const std::string& what, const TwoRecords& list)
                {
                    CHECK_MSG(list.During.find("goes") != std::string::npos, what + " did not delete the record while its row was drawn");
                    CHECK_MSG(list.During.find("Double") == std::string::npos, what + " deleted the record, and its row still drew the type from the freed memory");
                };
            {
                TwoRecords list;
                list.ClickLast(ImGuiMouseButton_Right, 1);
                list.Choose(ICON_FA_CUT "  Cut");
                check("Cut", list);
            }
            const std::pair<const char*, int> events[] = { { "OnDescriptionChange", 1 }, { "OnAddressChange", 2 }, { "OnTypeChange", 3 } };
            for (const auto& [event, column] : events)
            {
                TwoRecords list;
                list.Handle(event, "true");
                list.ClickLast(ImGuiMouseButton_Left, column, 2);
                check(event, list);
            }
        }

        // A handler that deletes its record and returns false: there is nothing left to edit.
        void HandlerDeletesItsRecord()
        {
            const auto check = [](const std::string& what, TwoRecords& list, const char* window)
                {
                    CHECK_MSG(list.App.Table().Count() == 1, what + ": the handler did not delete the record");
                    CHECK_MSG(!ShowsWindow(window), what + " opened an editor for a record that its handler had deleted");
                    CHECK_MSG(list.App.Table().Selection().empty(), what + " selected a record that its handler had deleted");
                };
            for (const ImGuiKey key : { ImGuiKey_Enter, ImGuiKey_F2 })
            {
                TwoRecords list;
                list.Handle("OnValueChange", "false");
                list.Press(key);
                check(std::string("Change Value with ") + ImGui::GetKeyName(key), list, "Change value##main");
            }
            {
                TwoRecords list;
                list.Handle("OnDescriptionChange", "false");
                list.Press(ImGuiKey_Enter, true);
                check("Change Description", list, "Description##main");
            }
            {
                TwoRecords list;
                list.App.Table().FindById(list.Goes)->Kind = Table::RecordKind::Script;
                list.Handle("OnAutoAssemblerEdit", "false");
                list.Press(ImGuiKey_E, true);
                check("Edit Script", list, "###script");
            }
            {
                TwoRecords list;
                list.App.Table().FindById(list.Goes)->Kind = Table::RecordKind::Script;
                list.App.Table().FindById(list.Goes)->Description = "a script with a long name";
                list.Handle("OnAutoAssemblerEdit", "true");
                list.Press(ImGuiKey_E, true);
                const auto last = RuntimeLog::Last();
                CHECK_MSG(last && last->Message.find("\"a script with a long name\"") != std::string::npos, "the log names a script that its handler had deleted as: " + (last ? last->Message : std::string()));
            }
            const std::pair<const char*, const char*> items[] = { { "OnValueChange", ICON_FA_EDIT "  Change Value" }, { "OnDescriptionChange", ICON_FA_I_CURSOR "  Change Description" },
                { "OnTypeChange", ICON_FA_EXCHANGE_ALT "  Change Type" } };
            for (const auto& [event, item] : items)
            {
                TwoRecords list;
                list.App.Options().TypeSubmenus = false;
                list.Handle(event, "false");
                list.ClickLast(ImGuiMouseButton_Right, 1);
                if (std::string(event) == "OnValueChange")
                    list.Choose(item);
                else
                    list.ChooseOption(item);
                if (const int kind = static_cast<int>(Scan::ScanKind::Single); std::string(event) == "OnTypeChange")
                    list.Choose("Float", "##Menu_01", &kind);
                check(std::string("the menu item of ") + event, list, std::string(event) == "OnValueChange" ? "Change value##main" : "Description##main");
                for (const char* later : { "Assign a Hotkey", "Browse This Memory Region" })
                    CHECK_MSG(list.During.find(later) == std::string::npos, std::string("the menu went on with a record that ") + event + " had deleted: it offers " + later);
            }
        }

        // OnTypeChange deletes another selected record: Change Type in the menu goes on with those that are left.
        void HandlerDeletesASelectedRecord()
        {
            TwoRecords list;
            list.App.Options().TypeSubmenus = false;
            list.App.Table().Select(list.Stays, true);
            // of 300 new records one gets the place of the deleted one
            const Status set = list.App.Lua().Run("getAddressList().OnTypeChange = function(list, record) list.getMemoryRecordByDescription('stays').destroy() "
                "for i = 1, 300 do list.createMemoryRecord().Description = 'new' end return false end", "test");
            CHECK_MSG(set.Ok(), set.Text);
            const int kind = static_cast<int>(Scan::ScanKind::Single);
            list.ClickLast(ImGuiMouseButton_Right, 1);
            list.ChooseOption(ICON_FA_EXCHANGE_ALT "  Change Type");
            list.Choose("Float", "##Menu_01", &kind);
            int added = 0;
            int changed = 0;
            list.App.Table().ForEach([&](const Table::MemoryRecord& record)
                {
                    added += record.Description == "new";
                    changed += record.Description == "new" && record.Type != Scan::ValueType::FourBytes;
                });
            CHECK_EQ(added, 300);
            CHECK_MSG(list.App.Table().FindById(list.Goes)->Type == Scan::ValueType::Float, "Change Type did not reach the record that is left");
            CHECK_MSG(changed == 0, "Change Type wrote into the place of a selected record that OnTypeChange had deleted, new records changed: " + std::to_string(changed));
        }

        // An edit begun in one table, another table dropped, then Enter: the new table's record of the same ID stays as it is.
        void EditsAfterTableDropped()
        {
            static volatile std::int32_t values[2];
            const auto table = [](const char* name, int index)
                {
                    const std::filesystem::path path = TestFolder() / name;
                    std::ofstream(path, std::ios::binary) << "<CheatTable><CheatEntries><CheatEntry><ID>1</ID><Description>\"" << name << "\"</Description><VariableType>4 Bytes</VariableType><Address>"
                        << Hex(reinterpret_cast<std::uintptr_t>(&values[index])) << "</Address></CheatEntry></CheatEntries></CheatTable>";
                    return path;
                };
            const std::filesystem::path a = table("edit-a.CT", 0);
            const std::filesystem::path b = table("edit-b.CT", 1);
            struct Edit { const char* Name; ImGuiKey Key; bool Ctrl; };
            for (const Edit& edit : { Edit{ "Change Value", ImGuiKey_Enter, false }, Edit{ "the value in place", ImGuiKey_F2, false }, Edit{ "Change Description", ImGuiKey_Enter, true } })
            {
                TwoRecords list;
                values[0] = 11;
                values[1] = 22;
                CHECK(list.App.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
                CHECK(list.App.LoadTable(a, false).Ok());
                list.App.RefreshValues(true);
                list.App.Table().Select(1, false);
                list.Draw(3);
                list.Press(edit.Key, edit.Ctrl);
                list.Draw(3);
                ImGui::GetIO().AddInputCharactersUTF8("99");
                list.Draw(2);
                CHECK_MSG(ImGui::GetIO().WantTextInput, std::string(edit.Name) + " did not open");
                list.Space.DropFiles({ b }, false);
                list.Draw(3);
                list.Frames.Key(list.Space, ImGuiKey_Enter);
                list.Draw(3);
                const Table::MemoryRecord* record = list.App.Table().FindById(1);
                CHECK_MSG(record && record->Description == "edit-b.CT", std::string(edit.Name) + ", begun in the last table, named the new table's record " + (record ? record->Description : std::string("(none)")));
                CHECK_MSG(values[1] == 22, std::string(edit.Name) + ", begun in the last table, wrote " + std::to_string(values[1]) + " to the new table's record");
                CHECK_MSG(!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup), std::string(edit.Name) + " stayed open for the new table");
            }
            // the types that a double-click opens, and the menu of a record
            for (const bool types : { true, false })
            {
                TwoRecords list;
                CHECK(list.App.LoadTable(a, false).Ok());
                list.Draw(3);
                list.ClickLast(types ? ImGuiMouseButton_Left : ImGuiMouseButton_Right, types ? 3 : 1, types ? 2 : 1);
                CHECK_MSG(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup), types ? "the types did not open" : "the menu did not open");
                list.Space.DropFiles({ b }, false);
                list.Draw(3);
                if (types)
                {
                    ImGui::GetIO().AddInputCharactersUTF8("Float");
                    list.Draw(3);
                    list.Frames.Key(list.Space, ImGuiKey_Enter);
                    list.Draw(2);
                    const Table::MemoryRecord* record = list.App.Table().FindById(1);
                    CHECK_MSG(record && record->Type == Scan::ValueType::FourBytes, "the types opened in the last table changed the type of the new table's record");
                }
                else if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup))
                {
                    list.Choose(ICON_FA_CUT "  Cut");
                }
                CHECK_MSG(list.App.Table().Count() == 1, "Cut in the menu opened in the last table took the new table's record");
            }
        }

        // Enter answers a question only after it was seen, and presses the button the keyboard is on.
        void EnterInAQuestion()
        {
            {
                TwoRecords list;
                list.App.Table().Touch();
                list.Press(ImGuiKey_K, true);
                ImGui::GetIO().AddInputCharactersUTF8("New Table");
                list.Draw(3);
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
                list.Draw(3);
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
                list.Draw(3);
                CHECK_MSG(list.App.Table().Count() == 2, "New Table chosen with Enter in the command palette threw the changed table away without asking, records left: " + std::to_string(list.App.Table().Count()));
                CHECK_MSG(ShowsWindow("Confirm##workspace"), "New Table chosen with Enter in the command palette shows no question");
                list.Frames.Key(list.Space, ImGuiKey_Enter);
                list.Draw(2);
                CHECK_MSG(list.App.Table().Count() == 0 && !ShowsWindow("Confirm##workspace"), "the next Enter did not answer the question");
            }
            {
                TwoRecords list;
                int answered = 0;
                list.Space.Confirm("Question", "Really?", [&] { ++answered; });
                list.Draw(4);
                list.Frames.Key(list.Space, ImGuiKey_Enter);
                CHECK_MSG(answered == 1, "Enter did not answer the question");
                answered = 0;
                list.Space.Confirm("Question", "Really?", [&] { ++answered; });
                list.Draw(4);
                const ImGuiWindow* window = nullptr;
                for (const ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
                {
                    if (candidate->Active && std::string(candidate->Name).find("Confirm##workspace") != std::string::npos)
                        window = candidate;
                }
                CHECK_MSG(window, "no question");
                const ImGuiID cancel = window ? ImHashStr("Cancel", 0, window->ID) : 0;
                for (int i = 0; i < 6 && ImGui::GetCurrentContext()->NavId != cancel; ++i)
                    list.Frames.Key(list.Space, ImGuiKey_Tab);
                CHECK_MSG(ImGui::GetCurrentContext()->NavId == cancel, "Tab does not reach Cancel");
                list.Frames.Key(list.Space, ImGuiKey_Enter);
                list.Draw(2);
                CHECK_MSG(answered == 0, "Enter on Cancel answered yes");
                CHECK_MSG(!ShowsWindow("Confirm##workspace"), "Enter on Cancel did not close the question");
            }
        }

        std::string TreeText(const std::vector<std::unique_ptr<Table::MemoryRecord>>& records)
        {
            std::string text;
            for (const auto& record : records)
                text += (text.empty() ? "" : " ") + record->Description + (record->Children.empty() ? std::string() : "(" + TreeText(record->Children) + ")");
            return text;
        }

        // Put Selected into a New Group: a group that is selected with its records goes as a whole, whichever of them is the current one.
        void GroupingKeepsGroups()
        {
            for (const bool child : { false, true })
            {
                TwoRecords list;
                Table::AddressList& table = list.App.Table();
                Table::MemoryRecord& group = table.AddGroup("P");
                table.AddValue("a", "0", Scan::ValueType::FourBytes, &group);
                table.AddValue("b", "0", Scan::ValueType::FourBytes, &group);
                list.Draw(3);
                list.Press(ImGuiKey_DownArrow);
                list.Press(child ? ImGuiKey_End : ImGuiKey_Home);
                list.Press(ImGuiKey_A, true);
                list.Press(ImGuiKey_G, true);
                const std::string tree = TreeText(table.Roots());
                CHECK_MSG(tree == "Group(stays goes P(a b))", std::string("all records put into a new group, from ") + (child ? "a record inside a group" : "the first record") + ": " + tree);
            }
        }

        // What a record shows as, its type and its freeze mode are in Record Options, not in the menu itself.
        void RecordMenuIsShort()
        {
            TwoRecords list;
            const auto drawn = [&]
                {
                    std::string text;
                    list.Frames.Frame([&] {
                        ImGui::LogToBuffer();
                        list.Space.Draw();
                        text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                        ImGui::LogFinish();
                    });
                    return text;
                };
            list.ClickLast(ImGuiMouseButton_Right, 1);
            std::string text = drawn();
            for (const char* item : { "Change Value", "Record Options", "Structure Dissect at This Address", "Paste into This Record" })
                CHECK_MSG(text.find(item) != std::string::npos, std::string("the menu of a record lacks ") + item);
            const std::initializer_list<const char*> options = { "Change Description", "Change Type", "Show as Hexadecimal", "Show as Signed", "Freeze Mode", "Assign a Hotkey", "Group Options",
                "Debug This Record" };
            for (const char* item : options)
                CHECK_MSG(text.find(item) == std::string::npos, std::string("the menu of a record itself has ") + item);
            list.Choose(ICON_FA_COG "  Record Options");
            text = drawn();
            for (const char* item : options)
                CHECK_MSG(text.find(item) != std::string::npos, std::string("Record Options lacks ") + item);
        }

        // "Active" is as far from the edge of the list as the other headers are from their lines.
        void AddressListHasPadding()
        {
            TwoRecords list;
            if (const ImGuiTable* table = list.List())
            {
                const float inset = table->Columns[0].WorkMinX - table->OuterRect.Min.x;
                CHECK_MSG(inset >= ImGui::GetStyle().CellPadding.x, "the first column begins " + std::to_string(inset) + " px from the edge, the others " +
                    std::to_string(table->Columns[1].WorkMinX - table->Columns[1].MinX) + " px from their lines");
            }
        }

        // Records nested one in the other, the fourth with the arrow of a freeze mode, in a list too narrow for the deepest.
        struct NestedRecords : TwoRecords
        {
            std::vector<int> Ids;
            const ImGuiTable* Rows = nullptr;
            float Height = ImGui::GetFontSize() + 2.0f + ImGui::GetStyle().CellPadding.y * 2.0f;

            explicit NestedRecords(float windowHeight)
            {
                ImGui::GetIO().DisplaySize = ImVec2(700.0f, windowHeight);
                Table::MemoryRecord* parent = nullptr;
                for (int depth = 0; depth < 20; ++depth)
                {
                    parent = depth == 3 ? &App.Table().AddValue("value", "0", Scan::ValueType::FourBytes, parent) : &App.Table().AddGroup("group", parent);
                    parent->Active = depth == 3;
                    parent->Freeze = depth == 3 ? Table::FreezeMode::AllowIncrease : Table::FreezeMode::Normal;
                    Ids.push_back(parent->Id);
                }
                Draw(3);
                Rows = List();
            }

            float Middle(int depth) const { return Rows->RowPosY1 - Height * (static_cast<float>(Ids.size() - depth) - 0.5f); }

            ImGuiID Checkbox(int depth) const { return ImHashStr("##active", 0, ImHashData(&Ids[static_cast<std::size_t>(depth)], sizeof(int), Rows->ID)); }

            // Where the checkbox of a record takes the mouse: the first pixel and how many.
            std::pair<float, float> Box(int depth, float end)
            {
                std::pair<float, float> box(-1.0f, 0.0f);
                for (float x = Rows->OuterRect.Min.x; x < end; x += 1.0f)
                {
                    ImGui::GetIO().AddMousePosEvent(x, Middle(depth));
                    Draw(2);
                    if (ImGui::GetCurrentContext()->HoveredId == Checkbox(depth))
                        box = { box.second > 0.0f ? box.first : x, box.second + 1.0f };
                }
                return box;
            }

            // Whether something is drawn on the end of "Description", "Address" or "Type" between two heights.
            bool Line(float top, float bottom) const
            {
                for (const ImDrawVert& vertex : Rows->InnerWindow->DrawList->VtxBuffer)
                {
                    for (int column = 1; column < 4; ++column)
                    {
                        if (std::abs(vertex.pos.x - Rows->Columns[column].MaxX) < 1.5f && vertex.pos.y >= top && vertex.pos.y <= bottom)
                            return true;
                    }
                }
                return false;
            }

            // Where the description of a record begins, seen from behind its checkbox and its arrow.
            float Description(int depth, float behind) const
            {
                float first = FLT_MAX;
                for (const ImDrawVert& vertex : Rows->InnerWindow->DrawList->VtxBuffer)
                {
                    if (vertex.pos.x > behind && std::abs(vertex.pos.y - Middle(depth)) < Height * 0.5f - 1.0f)
                        first = std::min(first, vertex.pos.x);
                }
                return first;
            }
        };

        // As in Cheat Engine, the checkbox of a record moves in with its depth, at every width of "Active". The description stays in line
        // while the column has room for the checkbox, and is pushed on by it, and by the arrow of a freeze mode, where it has none.
        void CheckboxFollowsTheDepth()
        {
            NestedRecords list(2000.0f);
            if (!list.Rows)
                return;
            CHECK_MSG(list.Line(list.Rows->OuterRect.Min.y, list.Rows->OuterRect.Min.y + 1.0f), "no lines between the columns in the header");
            CHECK_MSG(!list.Line(list.Rows->InnerRect.Max.y - 1.0f, list.Rows->InnerRect.Max.y + 1.0f), "the lines between the columns go down to the end of the list");
            ImGuiIO& io = ImGui::GetIO();
            const float edge = list.Rows->OuterRect.Min.x;
            const float arrow = 2.0f + ImGui::CalcTextSize(ICON_FA_ARROW_UP).x;
            for (const float wanted : { 0.0f, 140.0f, 10.0f })
            {
                if (wanted > 0.0f)
                {
                    const float header = list.Rows->OuterRect.Min.y + list.Height * 0.5f;
                    io.AddMousePosEvent(list.Rows->Columns[0].MaxX, header);
                    list.Draw(2);
                    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                    list.Draw(2);
                    io.AddMousePosEvent(edge + wanted, header);
                    list.Draw(2);
                    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                    list.Draw(3);
                }
                const float column = list.Rows->Columns[0].MaxX - edge;
                const std::string where = " with \"Active\" " + std::to_string(column) + " px wide";
                CHECK_MSG(wanted == 0.0f || std::abs(column - wanted) < 8.0f, "dragged to " + std::to_string(wanted) + " px," + where);
                const auto [left, width] = list.Box(0, edge + 130.0f);
                const float text = list.Description(0, left + width + 2.0f);
                CHECK_MSG(width > 10.0f, "depth 0: " + std::to_string(width) + " px of the checkbox take the mouse" + where);
                for (int depth = 1; depth < 5; ++depth)
                {
                    const float in = 16.0f * static_cast<float>(depth);
                    const auto [x, w] = list.Box(depth, edge + 130.0f);
                    CHECK_MSG(x - left == in && w == width, "depth " + std::to_string(depth) + ": the checkbox is " + std::to_string(x - left) + " px further in than at depth 0, " + std::to_string(w) + " of " +
                        std::to_string(width) + " px take the mouse" + where);
                    const float more = depth == 3 ? arrow : 0.0f;
                    const float moved = list.Description(depth, x + w + 2.0f + more) - text;
                    CHECK_MSG((wanted == 0.0f && depth > 2) || moved == (wanted == 10.0f ? in + more : 0.0f), "depth " + std::to_string(depth) + ": the description is " + std::to_string(moved) + " px further in than at depth 0" + where);
                }
                const auto [x, w] = list.Box(19, list.Rows->Columns[1].MaxX + 20.0f);
                CHECK_MSG(w == width && x + w <= list.Rows->Columns[1].MaxX, "depth 19: " + std::to_string(w) + " px of the checkbox take the mouse, from " + std::to_string(x) + ", the description ends at " +
                    std::to_string(list.Rows->Columns[1].MaxX) + where);
            }
        }

        // A record without children keeps no room for the arrow it does not have: its text begins where that of a record at depth 0 does.
        void RecordWithoutChildrenIsTight()
        {
            TwoRecords list;
            list.App.Table().AddValue("goes", "0", Scan::ValueType::Double, &list.App.Table().AddGroup("group"));
            list.Draw(3);
            const ImGuiTable* table = list.List();
            if (!table)
                return;
            const float height = ImGui::GetFontSize() + 2.0f + ImGui::GetStyle().CellPadding.y * 2.0f;
            const auto text = [&](float rows)
                {
                    float first = FLT_MAX;
                    for (const ImDrawVert& vertex : table->InnerWindow->DrawList->VtxBuffer)
                    {
                        if (vertex.pos.x > table->Columns[1].MinX + 1.0f && std::abs(vertex.pos.y - (table->RowPosY1 - height * rows)) < height * 0.5f - 1.0f)
                            first = std::min(first, vertex.pos.x);
                    }
                    return first;
                };
            CHECK_MSG(text(0.5f) == text(2.5f), "the text in the group begins " + std::to_string(text(0.5f) - text(2.5f)) + " px behind the same text outside of it");
        }

        // The group pinned to the top of the list covers a record, whose checkbox and arrow cannot be clicked through it.
        void PinnedGroupCoversTheRecord()
        {
            NestedRecords list(700.0f);
            if (!list.Rows)
                return;
            ImGui::SetScrollY(list.Rows->InnerWindow, list.Height * 6.0f); // the two records above, then depth 0 to 3
            list.Draw(3);
            const float end = list.Rows->OuterRect.Min.x + 130.0f;
            CHECK_MSG(list.Box(5, end).second > 10.0f, "the record below the pinned group has no checkbox");
            ImGui::GetIO().AddMousePosEvent(end, list.Middle(4));
            list.Draw(2);
            CHECK_MSG(ImGui::GetCurrentContext()->HoveredId == ImHashStr("##stickygroup", 0, list.Rows->ID), "no group is pinned over the record at depth 4");
            const float bottom = list.Middle(4) + list.Height * 0.5f;
            CHECK_MSG(!list.Line(bottom - 2.0f, bottom + 2.0f), "the pinned group has lines between the columns");
            const auto [x, w] = list.Box(4, end);
            CHECK_MSG(w == 0.0f, std::to_string(w) + " px of the checkbox under the pinned group take the mouse, from " + std::to_string(x));
            for (float at = list.Rows->Columns[1].WorkMinX; at < end + 30.0f && list.App.Table().FindById(list.Ids[4])->Expanded; at += 4.0f)
            {
                ImGui::GetIO().AddMousePosEvent(at, list.Middle(4));
                list.Draw(2);
                ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                list.Draw(1);
                ImGui::GetIO().AddMousePosEvent(at, 1.0f); // let go elsewhere, so that the list does not scroll to the pinned group
                ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                list.Draw(2);
            }
            CHECK_MSG(list.App.Table().FindById(list.Ids[4])->Expanded, "a click on the pinned group folds the group under it");
        }

        // The arrow of a record does what its group options allow. Hide Children When Deactivated alone ties the children to the checkbox, and the arrow is
        // muted; with Allow Manual Collapse and Expand it opens and closes them at any time, also while the record is off.
        void ArrowFollowsTheGroupOptions()
        {
            struct Case { bool Hide, Manual, Always, Active, Shown, Moves; };
            for (const Case& one : { Case{ false, false, false, false, true, true }, { true, false, false, true, true, false }, { true, false, false, false, false, false },
                     { true, true, false, true, true, true }, { true, true, false, false, false, true }, { true, true, true, true, false, false } })
            {
                for (const bool group : { false, true })
                {
                    TwoRecords list;
                    Table::AddressList& table = list.App.Table();
                    Table::MemoryRecord& record = group ? table.AddGroup("parent") : table.AddScript("parent", "[ENABLE]\n[DISABLE]\n");
                    table.AddGroup("child", &record);
                    record.Options.HideChildren = one.Hide;
                    record.Options.AllowManualExpand = one.Manual;
                    record.Options.AlwaysHideChildren = one.Always;
                    record.Active = one.Active;
                    list.Draw(3);
                    const ImGuiTable* rows = list.List();
                    if (!rows)
                        return;
                    const std::string where = std::string(group ? "group" : "script") + (one.Hide ? ", hide" : "") + (one.Manual ? ", manual" : "") + (one.Always ? ", always hide" : "") + (one.Active ? ", on" : ", off");
                    CHECK_MSG(record.ChildrenVisible() == one.Shown, where + ": the children are " + (record.ChildrenVisible() ? "shown" : "hidden"));
                    const float height = ImGui::GetFontSize() + 2.0f + ImGui::GetStyle().CellPadding.y * 2.0f;
                    const ImVec2 arrow(rows->Columns[1].WorkMinX + 3.0f, rows->RowPosY1 - height * (record.ChildrenVisible() ? 1.5f : 0.5f));
                    ImU32 color = 0;
                    for (const ImDrawVert& vertex : rows->InnerWindow->DrawList->VtxBuffer)
                    {
                        if (color == 0 && std::abs(vertex.pos.x - arrow.x) < 6.0f && std::abs(vertex.pos.y - arrow.y) < height * 0.5f - 1.0f)
                            color = vertex.col;
                    }
                    CHECK_MSG(color == ImGui::GetColorU32(one.Moves ? ManifoldTheme::Label : ManifoldTheme::Muted), where + ": the arrow looks as if it " + (one.Moves ? "did nothing" : "could be clicked"));
                    for (const bool shown : { one.Moves ? !one.Shown : one.Shown, one.Shown })
                    {
                        ImGui::GetIO().AddMousePosEvent(arrow.x, rows->RowPosY1 - height * (record.ChildrenVisible() ? 1.5f : 0.5f));
                        list.Draw(2);
                        for (const bool down : { true, false })
                        {
                            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down);
                            list.Draw(2);
                        }
                        CHECK_MSG(record.ChildrenVisible() == shown, where + ": after a click on the arrow the children are " + (record.ChildrenVisible() ? "shown" : "hidden"));
                    }
                }
            }
        }

        // Hide Children When Deactivated hides the children each time the record is switched off, also when they were opened by hand while it was off before.
        void SwitchingOffHidesTheChildren()
        {
            for (const bool group : { true, false })
            {
                for (const bool queued : { false, true })
                {
                    TwoRecords list;
                    Table::AddressList& table = list.App.Table();
                    const int id = (group ? table.AddGroup("parent") : table.AddScript("parent", "{$lua}\n[ENABLE]\nlocal on = 1\n[DISABLE]\nlocal on = 0\n")).Id;
                    table.AddGroup("child", table.FindById(id));
                    table.FindById(id)->Options.HideChildren = table.FindById(id)->Options.AllowManualExpand = true;
                    table.FindById(id)->ShowChildren(true);
                    const std::string where = std::string(group ? "group" : "script") + (queued ? ", queued" : ", at once");
                    for (const bool active : { true, false })
                    {
                        if (queued)
                            list.App.RequestActive(*table.FindById(id), active);
                        else
                            CHECK(list.App.SetActive(*table.FindById(id), active).Ok());
                        for (int i = 0; i < 400 && (table.FindById(id)->Active != active || list.App.ActivationPending(id)); ++i)
                        {
                            list.App.Tick();
                            list.Draw(1);
                            ::Sleep(5);
                        }
                        CHECK_MSG(table.FindById(id)->Active == active, where + ": not switched " + (active ? "on: " : "off: ") + table.FindById(id)->LastError);
                        CHECK_MSG(table.FindById(id)->ChildrenVisible() == active, where + ": switched " + (active ? "on, the children are hidden" : "off, the children are shown"));
                    }
                }
            }
        }

        // As in Cheat Engine, a script has no type; its value says whether it is on.
        void ScriptHasNoType()
        {
            TwoRecords list;
            list.App.Table().AddScript("script", "[ENABLE]\n[DISABLE]\n");
            std::string text;
            list.Frames.Frame([&] {
                ImGui::LogToBuffer();
                list.Space.Draw();
                text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                ImGui::LogFinish();
            });
            CHECK_MSG(text.find("<Disabled>") != std::string::npos, "the value of a script does not say that it is off");
            CHECK_MSG(text.find("<script>") == std::string::npos, "a script has the type <script>");
        }

        // The placeholder of the empty address list has lines between its columns only in the header, like the list.
        void EmptyListHasNoLines()
        {
            TwoRecords list;
            list.App.Table().Clear();
            list.Draw(3);
            const ImU32 color = ImGui::GetColorU32(ManifoldTheme::WithAlpha(ManifoldTheme::Text, 0.04f));
            float top = FLT_MAX;
            float bottom = -FLT_MAX;
            for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
            {
                if (!window->WasActive || std::string(window->Name).find("##addresslist") == std::string::npos)
                    continue;
                for (const ImDrawVert& vertex : window->DrawList->VtxBuffer)
                {
                    if (vertex.col == color)
                    {
                        top = std::min(top, vertex.pos.y);
                        bottom = std::max(bottom, vertex.pos.y);
                    }
                }
            }
            CHECK_MSG(bottom > top, "the placeholder has no lines in its header");
            CHECK_MSG(bottom - top < ImGui::GetFrameHeight() + 2.0f, "the lines of the placeholder are " + std::to_string(bottom - top) + " px long, its header is " + std::to_string(ImGui::GetFrameHeight()) + " px high");
        }

        // Escape takes back what is selected in the console of the Lua window, and ImGui does not leave the rows with it: it drew its focus frame around them.
        // In the menu of a row it closes the menu only. An arrow key scrolls the rows, without the frame as well.
        void EscapeInTheConsole()
        {
            TwoRecords list;
            CHECK(list.App.Lua().Run("for i = 1, 200 do print(i) end", "test").Ok());
            list.Space.OpenLua();
            list.Draw(5);
            ImGuiWindow* rows = nullptr;
            for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
            {
                if (window->WasActive && std::string(window->Name).find("##consolerows") != std::string::npos)
                    rows = window;
            }
            CHECK_MSG(rows, "no console");
            if (!rows)
                return;
            const auto selected = [&]
                {
                    const ImU32 color = ImGui::GetColorU32(ManifoldTheme::WithAlpha(ManifoldTheme::Accent, 0.14f));
                    return std::any_of(rows->DrawList->VtxBuffer.begin(), rows->DrawList->VtxBuffer.end(), [&](const ImDrawVert& vertex) { return vertex.col == color; });
                };
            ImGui::GetIO().AddMousePosEvent(rows->InnerRect.Min.x + 60.0f, rows->InnerRect.Min.y + 12.0f);
            list.Draw(2);
            for (const ImGuiMouseButton button : { ImGuiMouseButton_Left, ImGuiMouseButton_Right })
            {
                for (const bool down : { true, false })
                {
                    ImGui::GetIO().AddMouseButtonEvent(button, down);
                    list.Draw(2);
                }
            }
            CHECK_MSG(selected() && ImGui::GetCurrentContext()->OpenPopupStack.Size == 1, "a click and a right click select no row of the console or open no menu");
            list.Frames.Key(list.Space, ImGuiKey_Escape);
            list.Draw(2);
            CHECK_MSG(selected() && ImGui::GetCurrentContext()->OpenPopupStack.Size == 0 && ImGui::GetCurrentContext()->NavWindow == rows, "Escape in the menu of a row does more than close it");
            const float scroll = rows->Scroll.y;
            list.Frames.Key(list.Space, ImGuiKey_UpArrow);
            CHECK_MSG(rows->Scroll.y < scroll, "an arrow key does not scroll the rows");
            CHECK_MSG(!ImGui::GetCurrentContext()->NavCursorVisible, "an arrow key puts ImGui's focus frame around the rows");
            list.Frames.Key(list.Space, ImGuiKey_Escape);
            CHECK_MSG(!selected(), "Escape leaves the row selected");
            CHECK_MSG(ImGui::GetCurrentContext()->NavWindow == rows && !ImGui::GetCurrentContext()->NavCursorVisible, "Escape puts ImGui's focus frame around the rows");
        }

        // The keys of the address list move its selection and nothing else: ImGui does not go to the header with them, neither at the top of a short list nor in a scrolled one.
        void ListKeysLeaveTheHeader()
        {
            for (const int groups : { 3, 60 })
            {
                TwoRecords list;
                std::vector<int> ids = { list.Stays, list.Goes };
                for (int i = 0; i < groups; ++i)
                    ids.push_back(list.App.Table().AddGroup("group").Id);
                list.Draw(3);
                const ImGuiTable* table = list.List();
                if (!table)
                    return;
                ImGui::SetScrollY(table->InnerWindow, table->InnerWindow->ScrollMax.y);
                list.Draw(2);
                list.ClickLast(ImGuiMouseButton_Left, 1);
                const ImGuiContext& context = *ImGui::GetCurrentContext();
                const ImGuiID clicked = context.NavId;
                const int last = groups + 1;
                const int page = std::max(last - 11, 0);
                for (const auto& [key, wanted] : { std::pair(ImGuiKey_UpArrow, last - 1), { ImGuiKey_RightArrow, last - 1 }, { ImGuiKey_LeftArrow, last - 1 }, { ImGuiKey_DownArrow, last }, { ImGuiKey_UpArrow, last - 1 },
                         { ImGuiKey_PageUp, page }, { ImGuiKey_PageDown, std::min(page + 10, last) }, { ImGuiKey_Home, 0 }, { ImGuiKey_UpArrow, 0 }, { ImGuiKey_End, last } })
                {
                    list.Frames.Key(list.Space, key);
                    list.Draw(2);
                    const std::vector<int>& selection = list.App.Table().Selection();
                    const std::string where = std::string(ImGui::GetKeyName(key)) + " in a list of " + std::to_string(ids.size());
                    CHECK_MSG(selection.size() == 1 && selection.front() == ids[static_cast<std::size_t>(wanted)], where + " does not select record " + std::to_string(wanted));
                    CHECK_MSG(context.NavId == clicked, where + " moves ImGui's focus away from the record");
                    CHECK_MSG(!context.NavCursorVisible, where + " shows ImGui's focus frame");
                }
            }
        }

        // What the menu of a record changes and the table file keeps counts as a change, so quitting asks.
        void MenuChangesCount()
        {
            const auto check = [](const char* what, const std::function<void(TwoRecords&)>& change)
                {
                    TwoRecords list;
                    list.App.Options().TypeSubmenus = false;
                    const auto saved = [&] { return Table::RecordsToXml({ list.App.Table().FindById(list.Goes) }); };
                    list.App.Table().SetClean();
                    const std::string before = saved();
                    list.ClickLast(ImGuiMouseButton_Right, 1);
                    change(list);
                    CHECK_MSG(saved() != before, std::string(what) + " did not change the record");
                    CHECK_MSG(list.App.Table().Dirty(), std::string(what) + " changed the record, and the table does not count as changed");
                };
            check("Show as Hexadecimal", [](TwoRecords& list) { list.ChooseOption(ICON_FA_HASHTAG "  Show as Hexadecimal"); });
            check("Show as Signed", [](TwoRecords& list) { list.ChooseOption(ICON_FA_MINUS_CIRCLE "  Show as Signed"); });
            check("Change Type", [](TwoRecords& list) {
                const int kind = static_cast<int>(Scan::ScanKind::Single);
                list.ChooseOption(ICON_FA_EXCHANGE_ALT "  Change Type");
                list.Choose("Float", "##Menu_01", &kind);
            });
            for (const char* option : { "Hide Children When Deactivated", "Activate Children as Well", "Deactivate Children as Well", "Set Value of Children Too", "Always Hide Children",
                "Allow Manual Collapse and Expand" })
            {
                check(option, [option](TwoRecords& list) {
                    list.ChooseOption(ICON_FA_SITEMAP "  Group Options");
                    list.Choose(option, "##Menu_01");
                });
            }
        }

        // Show as Signed gives every selected record the same setting, also those selected after the clicked one.
        void SignedForEverySelected()
        {
            TwoRecords list;
            list.App.Table().Select(list.Stays, true);
            for (const int id : { list.Goes, list.Stays })
                list.App.Table().FindById(id)->ShowSigned = true;
            list.ClickLast(ImGuiMouseButton_Right, 1);
            list.ChooseOption(ICON_FA_MINUS_CIRCLE "  Show as Signed");
            CHECK_MSG(!list.App.Table().FindById(list.Goes)->ShowSigned, "Show as Signed did not change the clicked record");
            CHECK_MSG(!list.App.Table().FindById(list.Stays)->ShowSigned, "Show as Signed changed the clicked record and left the other selected one as it was");
        }

        // "Scripts are still active" is not answered by the Enter that answered the question before it, nor by one on its checkbox.
        void EnterInTheQuitPrompt()
        {
            const char* const prompt = "Active scripts##quit";
            for (const char* before : { "nothing", "the question about the changes", "the question about the changes and Tab in it" })
            {
                const bool unsaved = before[0] != 'n';
                const bool cursor = std::string(before).ends_with("Tab in it");
                TwoRecords list;
                list.App.Options().ActiveScriptsOnQuit = QuitPolicy::Ask;
                CHECK(list.App.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
                list.App.Table().AddScript("hook", "[ENABLE]\n[DISABLE]\n").Active = true;
                if (!unsaved)
                    list.App.Table().SetClean();
                list.Space.RequestQuit();
                list.Draw(4);
                if (unsaved)
                {
                    CHECK_MSG(ShowsWindow("Confirm##workspace"), "no question about the changes");
                    if (cursor)
                        list.Frames.Key(list.Space, ImGuiKey_Tab);
                    ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
                    list.Draw(3);
                    ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
                    list.Draw(3);
                }
                CHECK_MSG(ShowsWindow(prompt) && list.Shell.Closes == 0, "the Enter that answered \"Quit anyway?\" also turned the scripts off and quit, and that question was never seen");
                CHECK_EQ(ImGui::IsAnyItemFocused(), cursor);
                list.Frames.Key(list.Space, ImGuiKey_Enter);
                list.Draw(2);
                CHECK_MSG(list.Shell.Closes == 1, std::string("Enter does not answer \"Scripts are still active\" after ") + before);
            }
            {
                TwoRecords list;
                list.App.Options().ActiveScriptsOnQuit = QuitPolicy::Ask;
                CHECK(list.App.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
                list.App.Table().AddScript("hook", "[ENABLE]\n[DISABLE]\n").Active = true;
                list.App.Table().SetClean();
                list.Space.RequestQuit();
                list.Draw(4);
                ImGuiID remember = 0;
                for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                {
                    if (window->Active && std::string(window->Name).find(prompt) != std::string::npos)
                        remember = ImHashStr("Remember this choice", 0, window->ID);
                }
                for (int i = 0; i < 6 && ImGui::GetCurrentContext()->NavId != remember; ++i)
                    list.Frames.Key(list.Space, ImGuiKey_Tab);
                list.Frames.Key(list.Space, ImGuiKey_Tab); // a first Tab only shows where the keyboard is
                for (int i = 0; i < 6 && ImGui::GetCurrentContext()->NavId != remember; ++i)
                    list.Frames.Key(list.Space, ImGuiKey_Tab);
                CHECK_MSG(remember && ImGui::GetCurrentContext()->NavId == remember && ImGui::IsAnyItemFocused(), "Tab does not reach the checkbox");
                list.Frames.Key(list.Space, ImGuiKey_Enter);
                list.Draw(2);
                CHECK_MSG(ShowsWindow(prompt) && list.Shell.Closes == 0 && list.App.Options().ActiveScriptsOnQuit == QuitPolicy::Ask, "Enter on \"Remember this choice\" turned the scripts off and quit");
            }
        }

        // Two keys of the list in one frame: the handler of the first deletes the record, and the second is not asked about it.
        void TwoKeysInOneFrame()
        {
            TwoRecords list;
            const Status set = list.App.Lua().Run("calls = 0 getAddressList().OnValueChange = function(list, record) calls = calls + 1 if calls == 1 then record.destroy() end return false end", "test");
            CHECK_MSG(set.Ok(), set.Text);
            list.Press(ImGuiKey_None);
            for (const bool down : { true, false })
            {
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, down);
                ImGui::GetIO().AddKeyEvent(ImGuiKey_F2, down);
                list.Draw(1);
            }
            list.Draw(2);
            const Status once = list.App.Lua().Run("assert(calls == 1, 'OnValueChange was called ' .. calls .. ' times')", "test");
            CHECK_MSG(once.Ok(), "Enter and F2 in one frame: the second went on with the record that the handler of the first had deleted: " + once.Text);
        }

        // Showing a value anew can call the record's OnValueChanged, which may delete it: the menu and the type popup read nothing more of it.
        void ValueChangedDeletesTheRecord()
        {
            static volatile std::int32_t cells[2];
            // of the 300 new records one gets the place of the deleted one
            const auto prepare = [](TwoRecords& list, const std::string& type)
                {
                    CHECK(list.App.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
                    cells[0] = 5;
                    list.App.Table().FindById(list.Goes)->Address = Hex(reinterpret_cast<std::uintptr_t>(&cells[0]));
                    list.App.Table().FindById(list.Goes)->Type = Scan::ValueType::FourBytes;
                    list.App.RefreshValues(true);
                    list.Draw(2);
                    list.Press(ImGuiKey_F2);
                    ImGui::GetIO().AddInputCharactersUTF8("7");
                    list.Draw(1);
                    list.Frames.Key(list.Space, ImGuiKey_Enter);
                    list.Draw(2);
                    CHECK_MSG(cells[0] == 7, "the value was not written");
                    const Status set = list.App.Lua().Run("getAddressList().getMemoryRecordByDescription('goes').OnValueChanged = function(record) record.destroy() "
                        "for i = 1, 300 do getAddressList().createMemoryRecord().Type = " + type + " end end", "test");
                    CHECK_MSG(set.Ok(), set.Text);
                };
            // draws until OnValueChanged has run; the text of that frame
            const auto shown = [](TwoRecords& list, const std::function<void()>& act)
                {
                    std::string text;
                    for (int i = 0; i < 4 && list.App.Table().Count() == 2; ++i)
                    {
                        list.Frames.Frame([&] {
                            if (i == 0)
                                act();
                            ImGui::LogToBuffer();
                            list.Space.Draw();
                            text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                            ImGui::LogFinish();
                        });
                    }
                    CHECK_MSG(list.App.Table().Count() == 301, "OnValueChanged did not run, records: " + std::to_string(list.App.Table().Count()));
                    return text;
                };
            for (const char* item : { ICON_FA_UNDO_ALT "  Undo Last Value Change", ICON_FA_HASHTAG "  Show as Hexadecimal", ICON_FA_MINUS_CIRCLE "  Show as Signed" })
            {
                TwoRecords list;
                prepare(list, "vtAutoAssembler");
                list.ClickLast(ImGuiMouseButton_Right, 1);
                const bool option = std::string(item).find("Show as") != std::string::npos;
                if (option)
                    list.Choose(ICON_FA_COG "  Record Options");
                cells[0] = 9; // the game changes it meanwhile
                const std::string text = shown(list, [item, option] {
                    for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                    {
                        if (window->WasActive && std::string(window->Name).find(option ? "##Menu_00" : "##Popup_") != std::string::npos)
                        {
                            ImGui::FocusWindow(window);
                            ImGui::ActivateItemByID(ImHashStr(item, 0, window->ID));
                            return;
                        }
                    }
                });
                for (const char* later : { "Edit Script", "Assign a Hotkey", "Paste into This Record" })
                    CHECK_MSG(text.find(later) == std::string::npos, std::string(item) + ": the menu went on with a record that OnValueChanged had deleted: it offers " + later);
            }
            {
                TwoRecords list;
                prepare(list, "vtString");
                list.ClickLast(ImGuiMouseButton_Left, 3, 2);
                list.Draw(3);
                ImGui::GetIO().AddInputCharactersUTF8("Double");
                list.Draw(3);
                const std::string text = shown(list, [] { ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true); });
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
                CHECK_MSG(text.find("Zero terminated") == std::string::npos, "the type popup went on with a record that OnValueChanged had deleted: it shows the options of a text for a number");
            }
        }

        // O7: a structure renamed in Structure Dissect is still the structure a field's ChildStructStart points into, so the
        // field keeps that offset when the table is saved.
        void RenamedStructureKeepsChildStart()
        {
            const std::filesystem::path folder = TestFolder();
            const std::filesystem::path path = folder / "rename-child.CT";
            const std::filesystem::path saved = folder / "rename-child-saved.CT";
            {
                std::ofstream file(path, std::ios::binary | std::ios::trunc);
                file << "<CheatTable><Structures StructVersion=\"2\">"
                        "<Structure Name=\"A\"><Elements><Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"a\"/></Elements></Structure>"
                        "<Structure Name=\"Player\"><Elements>"
                        "<Element Offset=\"0\" Vartype=\"Pointer\" Bytesize=\"8\" Description=\"weapon\" ChildStruct=\"A\" ChildStructStart=\"10\"/>"
                        "</Elements></Structure></Structures></CheatTable>";
            }
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            CHECK(engine.LoadTable(path, false).Ok());
            workspace.OpenStructure(0, "A");
            frames.Frames(workspace, 5);
            bool found = false;
            frames.Frame([&] {
                for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
                {
                    if (!found && candidate->WasActive && std::string(candidate->Name).find("Structure Dissect") != std::string::npos)
                    {
                        ImGui::FocusWindow(candidate);
                        ImGui::ActivateItemByID(ImHashStr(ICON_FA_I_CURSOR, 0, ImHashStr("Rename the Structure", 0, candidate->ID)));
                        found = true;
                    }
                }
                workspace.Draw();
            });
            frames.Frames(workspace, 3);
            CHECK_MSG(found, "no Structure Dissect window");
            ImGui::GetIO().AddInputCharactersUTF8("A2");
            frames.Frames(workspace, 2);
            frames.Key(workspace, ImGuiKey_Enter);
            CHECK_MSG(engine.Structures().Find("A2") != nullptr, "the structure was not renamed");
            CHECK(engine.SaveTable(saved).Ok());
            std::ifstream in(saved, std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const std::size_t weapon = text.find("Description=\"weapon\"");
            const std::size_t open = weapon == std::string::npos ? std::string::npos : text.rfind("<Element ", weapon);
            const std::size_t close = weapon == std::string::npos ? std::string::npos : text.find('>', weapon);
            const std::string element = open == std::string::npos || close == std::string::npos ? std::string() : text.substr(open, close - open);
            CHECK_MSG(element.find("ChildStruct=\"A2\"") != std::string::npos && element.find("ChildStructStart=\"10\"") != std::string::npos,
                "a field pointing into a renamed structure lost its offset: " + element);
        }

        alignas(16) volatile std::uint8_t g_childBlock[0x40] = {};
        volatile std::uintptr_t g_childPointer = 0;

        // Cheat Engine's ChildStructStart: the pointer lands that many bytes into its child structure, so a child field sits at
        // the pointer value + (its offset - the start), and the child list starts at the first field at or after the start.
        void DissectFollowsChildStart()
        {
            const std::filesystem::path path = TestFolder() / "child-start-dissect.CT";
            {
                std::ofstream file(path, std::ios::binary | std::ios::trunc);
                file << "<CheatTable><Structures StructVersion=\"2\">"
                        "<Structure Name=\"A\"><Elements>"
                        "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"before\"/>"
                        "<Element Offset=\"24\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"hp\"/>"
                        "<Element Offset=\"48\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"mp\"/>"
                        "</Elements></Structure>"
                        "<Structure Name=\"Player\"><Elements>"
                        "<Element Offset=\"0\" Vartype=\"Pointer\" Bytesize=\"8\" Description=\"weapon\" ChildStruct=\"A\" ChildStructStart=\"16\"/>"
                        "</Elements></Structure></Structures></CheatTable>";
            }
            const std::uint64_t block = reinterpret_cast<std::uintptr_t>(&g_childBlock[0]);
            g_childPointer = static_cast<std::uintptr_t>(block + 0x10);
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            CHECK(engine.LoadTable(path, false).Ok());
            UiFrames frames;
            static std::string clipboard;
            clipboard.clear();
            ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { clipboard = text ? text : ""; };
            FakeShell shell;
            Workspace workspace(engine, shell);
            const std::uint64_t base = reinterpret_cast<std::uintptr_t>(&g_childPointer);
            workspace.OpenStructure(base, "Player");
            frames.Frames(workspace, 5);
            frames.Key(workspace, ImGuiKey_DownArrow, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_RightArrow, "Structure Dissect");
            frames.Frames(workspace, 2);
            frames.Key(workspace, ImGuiKey_RightArrow, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_A, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_DownArrow, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_A, "Structure Dissect");
            frames.Frames(workspace, 2);
            std::vector<std::pair<std::string, std::uint64_t>> added;
            engine.Table().ForEach([&](Table::MemoryRecord& record) { added.emplace_back(record.Description, engine.Evaluate(record.Address).value_or(0)); });
            const auto shown = [&]() {
                std::string text;
                for (const auto& [name, at] : added)
                    text += name + " at " + Hex(at) + "; ";
                return text;
            };
            CHECK_MSG(added.size() == 2 && added[0].first == "hp" && added[1].first == "mp",
                "the child list does not start at the field the start offset points to: " + shown());
            CHECK_MSG(added.size() == 2 && added[0].second == block + 0x18 && added[1].second == block + 0x30,
                "child fields at the pointer value + their offset instead of + (offset - start), the block is at " + Hex(block) + ": " + shown());

            const std::string expected = "[" + engine.Symbols().ModuleOffset(base) + "+0]+20";
            frames.Frame([&] {
                for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
                {
                    if (candidate->WasActive && !candidate->ParentWindow && std::string(candidate->Name).find("Structure Dissect") != std::string::npos)
                        ImGui::ActivateItemByID(ImHashStr(expected.c_str(), 0, candidate->ID));
                }
                workspace.Draw();
            });
            frames.Frames(workspace, 2);
            CHECK_MSG(clipboard == expected, "the pointer path of mp is not " + expected + ": the footer copied '" + clipboard + "'");
            ImGui::GetPlatformIO().Platform_SetClipboardTextFn = nullptr;

            // The pointer says where it lands, as Cheat Engine's "Pointer to A+10"; the field filter searches that text.
            frames.Frame([&] {
                for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
                {
                    if (candidate->WasActive && !candidate->ParentWindow && std::string(candidate->Name).find("Structure Dissect") != std::string::npos)
                    {
                        ImGui::FocusWindow(candidate);
                        ImGui::ActivateItemByID(ImHashStr("##fieldfilter", 0, candidate->ID));
                    }
                }
                workspace.Draw();
            });
            frames.Frames(workspace, 2);
            ImGui::GetIO().AddInputCharactersUTF8("to A+10");
            frames.Frames(workspace, 2);
            // ∑ a click beside the field ends the typing; Escape would undo it
            frames.Frame([&] {
                ImGui::ClearActiveID();
                workspace.Draw();
            });
            frames.Key(workspace, ImGuiKey_End, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_A, "Structure Dissect");
            frames.Frames(workspace, 2);
            std::vector<std::string> names;
            engine.Table().ForEach([&](Table::MemoryRecord& record) { names.push_back(record.Description); });
            CHECK_MSG(names.size() == 3 && names[2] == "weapon", "filtering the fields for 'to A+10' did not find the pointer; records: " + (names.empty() ? std::string() : names.back()) + ", " + std::to_string(names.size()) + " in all");
            engine.NewTable();
        }

        struct AddedField
        {
            std::string Name;
            std::uint64_t Address = 0;
            Scan::ValueType Type = Scan::ValueType::FourBytes;
        };

        // A table loaded, Structure Dissect opened on structure Player at base, the keys pressed in it (A adds the selected
        // field to the address list); the records it added.
        // With rtti false, Structure Dissect does not ask RTTI what a pointer points to; start gets the ChildStructStart of
        // Player's first field afterwards.
        std::vector<AddedField> DissectAndAdd(const char* name, const std::string& structures, std::uint64_t base, std::initializer_list<ImGuiKey> keys,
            bool rtti = true, int* start = nullptr, std::string* child = nullptr)
        {
            const std::filesystem::path path = TestFolder() / name;
            {
                std::ofstream file(path, std::ios::binary | std::ios::trunc);
                file << "<CheatTable><Structures StructVersion=\"2\">" << structures << "</Structures></CheatTable>";
            }
            Settings settings;
            settings.StructureRtti = rtti;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            CHECK(engine.LoadTable(path, false).Ok());
            UiFrames frames;
            FakeShell shell;
            std::vector<AddedField> added;
            {
                Workspace workspace(engine, shell);
                workspace.OpenStructure(base, "Player");
                frames.Frames(workspace, 5);
                for (const ImGuiKey key : keys)
                {
                    frames.Key(workspace, key, "Structure Dissect");
                    // a pointer opened without its structure asks RTTI first, in the background
                    for (int i = 0; i < 300 && (i < 2 || engine.Work().Busy()); ++i)
                    {
                        ::Sleep(i < 2 ? 0 : 10);
                        engine.Tick();
                        frames.Frames(workspace, 1);
                    }
                    frames.Frames(workspace, 2);
                }
                engine.Table().ForEach([&](Table::MemoryRecord& record) { added.push_back({ record.Description, engine.Evaluate(record.Address).value_or(0), record.Type }); });
                CHECK_MSG(!engine.Work().Busy(), "background work did not finish");
                if (const Table::StructDefinition* player = engine.Structures().Find("Player"); start && player && !player->Fields.empty())
                {
                    *start = player->Fields.front().ChildStructStart;
                    if (child)
                        *child = player->Fields.front().ChildStructure;
                }
            }
            engine.NewTable();
            return added;
        }

        std::string AddedText(const std::vector<AddedField>& added)
        {
            std::string text;
            for (const AddedField& field : added)
                text += field.Name + " at " + Hex(field.Address) + " (" + Scan::TypeName(field.Type) + "); ";
            return text.empty() ? "nothing" : text;
        }

        alignas(16) volatile std::uint8_t g_edgeBlock[0x200] = {};
        struct ChildStartShape
        {
            virtual ~ChildStartShape() = default;
            virtual int Sides() const { return sides; }
            std::int32_t sides = 4;
        };
        ChildStartShape g_childStartShape;
        volatile std::uintptr_t g_edgePointer = 0;

        // Edges of ChildStructStart in Structure Dissect: it moves only the fields under a pointer, and only when it is set.
        void DissectChildStartEdges()
        {
            const std::uint64_t block = reinterpret_cast<std::uintptr_t>(&g_edgeBlock[0]);
            const std::uint64_t pointer = reinterpret_cast<std::uintptr_t>(&g_edgePointer);

            // A field before the structure's base (a negative offset) is still listed.
            g_edgePointer = static_cast<std::uintptr_t>(block + 0x10);
            const auto negative = DissectAndAdd("child-start-negative.CT",
                "<Structure Name=\"A\"><Elements><Element Offset=\"16\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"hp\"/></Elements></Structure>"
                "<Structure Name=\"Player\"><Elements>"
                "<Element Offset=\"-8\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"header\"/>"
                "<Element Offset=\"0\" Vartype=\"Pointer\" Bytesize=\"8\" Description=\"weapon\" ChildStruct=\"A\" ChildStructStart=\"16\"/>"
                "</Elements></Structure>", pointer, { ImGuiKey_Home, ImGuiKey_A });
            CHECK_MSG(negative.size() == 1 && negative[0].Name == "header" && negative[0].Address == pointer - 8,
                "a field at offset -8 is not listed: " + AddedText(negative));

            // An embedded structure is not a pointer: its fields stay at the field's address + their offset, as Add to Address
            // List puts them.
            const auto embedded = DissectAndAdd("child-start-embedded.CT",
                "<Structure Name=\"Vec\"><Elements>"
                "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"x\"/>"
                "<Element Offset=\"4\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"y\"/>"
                "</Elements></Structure>"
                "<Structure Name=\"Player\"><Elements>"
                "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"8\" Description=\"pos\" ChildStruct=\"Vec\" ChildStructStart=\"4\"/>"
                "</Elements></Structure>", block, { ImGuiKey_DownArrow, ImGuiKey_RightArrow, ImGuiKey_RightArrow, ImGuiKey_A, ImGuiKey_DownArrow, ImGuiKey_A });
            CHECK_MSG(embedded.size() == 2 && embedded[0].Name == "x" && embedded[0].Address == block && embedded[1].Name == "y" && embedded[1].Address == block + 4,
                "an embedded structure's fields moved by ChildStructStart, the block is at " + Hex(block) + ": " + AddedText(embedded));

            // A child structure guessed when the pointer is opened starts where the field's offsets count from: the pointer
            // value - ChildStructStart. The float the pointer lands on is the field at the start offset.
            for (std::size_t at = 0x20; at + 4 <= sizeof(g_edgeBlock); at += 4)
            {
                const std::int32_t filler = 7;
                std::memcpy(const_cast<std::uint8_t*>(&g_edgeBlock[at]), &filler, sizeof(filler));
            }
            const float landed = 1.5f;
            std::memcpy(const_cast<std::uint8_t*>(&g_edgeBlock[0x40]), &landed, sizeof(landed));
            g_edgePointer = static_cast<std::uintptr_t>(block + 0x40);
            const auto guessed = DissectAndAdd("child-start-guess.CT",
                "<Structure Name=\"Player\"><Elements>"
                "<Element Offset=\"0\" Vartype=\"Pointer\" Bytesize=\"8\" Description=\"weapon\" ChildStruct=\"Missing\" ChildStructStart=\"16\"/>"
                "</Elements></Structure>", pointer, { ImGuiKey_DownArrow, ImGuiKey_RightArrow, ImGuiKey_RightArrow, ImGuiKey_A });
            CHECK_MSG(guessed.size() == 1 && guessed[0].Address == block + 0x40 && guessed[0].Type == Scan::ValueType::Float,
                "the guessed field the pointer lands on is not the float there, the pointer is " + Hex(block + 0x40) + ": " + AddedText(guessed));
            // The same without RTTI: the guess is made right away.
            const auto plain = DissectAndAdd("child-start-guess-plain.CT",
                "<Structure Name=\"Player\"><Elements>"
                "<Element Offset=\"0\" Vartype=\"Pointer\" Bytesize=\"8\" Description=\"weapon\" ChildStruct=\"Missing\" ChildStructStart=\"16\"/>"
                "</Elements></Structure>", pointer, { ImGuiKey_DownArrow, ImGuiKey_RightArrow, ImGuiKey_RightArrow, ImGuiKey_A }, false);
            CHECK_MSG(plain.size() == 1 && plain[0].Address == block + 0x40 && plain[0].Type == Scan::ValueType::Float,
                "without RTTI, the guessed field the pointer lands on is not the float there, the pointer is " + Hex(block + 0x40) + ": " + AddedText(plain));

            // A class that RTTI finds at the pointer value starts there: as Cheat Engine does for a class it finds, the start
            // becomes the pointer value - the class's start, 0, and the child list starts at the class's first field.
            g_edgePointer = static_cast<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(&g_childStartShape));
            int classStart = -1;
            std::string className;
            const auto named = DissectAndAdd("child-start-class.CT",
                "<Structure Name=\"Player\"><Elements>"
                "<Element Offset=\"0\" Vartype=\"Pointer\" Bytesize=\"8\" Description=\"weapon\" ChildStruct=\"Missing\" ChildStructStart=\"16\"/>"
                "</Elements></Structure>", pointer, { ImGuiKey_DownArrow, ImGuiKey_RightArrow, ImGuiKey_RightArrow, ImGuiKey_A }, true, &classStart, &className);
            CHECK_MSG(className.find("ChildStartShape") != std::string::npos, "RTTI did not name the class at the pointer: '" + className + "'");
            const std::uint64_t shape = reinterpret_cast<std::uintptr_t>(&g_childStartShape);
            CHECK_MSG(classStart == 0 && named.size() == 1 && named[0].Address == shape,
                "a class found at the pointer value " + Hex(shape) + " kept ChildStructStart " + std::to_string(classStart) + ": " + AddedText(named));
        }

        // Cheat Engine's element dialog shows ChildStructStart as "Offset into" and lets it be changed; Structure Dissect has it
        // in the field menu under Points to Structure, in hex.
        void DissectEditsOffsetInto()
        {
            const std::filesystem::path path = TestFolder() / "child-start-edit.CT";
            {
                std::ofstream file(path, std::ios::binary | std::ios::trunc);
                file << "<CheatTable><Structures StructVersion=\"2\">"
                        "<Structure Name=\"A\"><Elements><Element Offset=\"16\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"hp\"/></Elements></Structure>"
                        "<Structure Name=\"Player\"><Elements>"
                        "<Element Offset=\"0\" Vartype=\"Pointer\" Bytesize=\"8\" Description=\"weapon\" ChildStruct=\"A\" ChildStructStart=\"16\"/>"
                        "</Elements></Structure></Structures></CheatTable>";
            }
            Settings settings;
            Engine engine(settings);
            CHECK(engine.LoadTable(path, false).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenStructure(0, "Player");
            frames.Frames(workspace, 5);
            ImGuiWindow* dissect = nullptr;
            for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
            {
                if (!dissect && candidate->WasActive && !candidate->ParentWindow && std::string(candidate->Name).find("Structure Dissect") != std::string::npos)
                    dissect = candidate;
            }
            CHECK_MSG(dissect != nullptr, "no Structure Dissect window");
            if (!dissect)
                return;
            // ∑ the menu of the row of field 0: "##fieldmenu" under the row's ID (its field path, "/0") in the table "##fields"
            const ImGuiID table = ImHashStr("##fields", 0, dissect->ID);
            const ImGuiID menu = ImHashStr("##fieldmenu", 0, ImHashStr("/0", 0, table));
            frames.Frame([&] {
                ImGui::OpenPopupEx(menu);
                workspace.Draw();
            });
            frames.Frames(workspace, 1);
            const auto shown = [](const char* part, ImGuiWindowFlags flag) -> ImGuiWindow* {
                for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
                {
                    if (candidate->WasActive && (candidate->Flags & flag) && std::string(candidate->Name).find(part) != std::string::npos)
                        return candidate;
                }
                return nullptr;
            };
            ImGuiWindow* popup = shown("##Popup_", ImGuiWindowFlags_Popup);
            CHECK_MSG(popup != nullptr, "the field menu did not open");
            if (!popup)
                return;
            frames.Frame([&] {
                ImGui::ActivateItemByID(ImHashStr(ICON_FA_LINK "  Points to Structure", 0, popup->ID));
                workspace.Draw();
            });
            frames.Frames(workspace, 2);
            ImGuiWindow* submenu = shown("###Menu_", ImGuiWindowFlags_ChildMenu);
            CHECK_MSG(submenu != nullptr, "Points to Structure did not open");
            if (!submenu)
                return;
            frames.Frame([&] {
                ImGui::ActivateItemByID(ImHashStr("Offset Into", 0, submenu->ID));
                workspace.Draw();
            });
            frames.Frames(workspace, 1);
            ImGuiIO& io = ImGui::GetIO();
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_A, true);
            frames.Frames(workspace, 1);
            io.AddKeyEvent(ImGuiKey_A, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            frames.Frames(workspace, 1);
            io.AddInputCharactersUTF8("28");
            frames.Frames(workspace, 1);
            frames.Key(workspace, ImGuiKey_Enter);
            const Table::StructDefinition* player = engine.Structures().Find("Player");
            const int start = player && !player->Fields.empty() ? player->Fields.front().ChildStructStart : -1;
            CHECK_MSG(start == 0x28, "Offset Into typed as 28 gave ChildStructStart " + std::to_string(start));
            engine.NewTable();
        }

        // #6: an ACTk ObscuredInt with the value 1234 and an active plain copy at + 12.
        std::uint8_t* g_obscured = nullptr;

        void ResetObscured()
        {
            const std::uint32_t key = 0x1A2B3C4D;
            const std::uint32_t hidden = 1234u ^ key;
            const std::uint32_t copy = 1234;
            std::memset(g_obscured, 0, 64);
            std::memcpy(g_obscured, &key, 4);
            std::memcpy(g_obscured + 4, &hidden, 4);
            g_obscured[8] = 1;
            std::memcpy(g_obscured + 12, &copy, 4);
            g_obscured[16] = 1;
        }

        std::pair<std::uint32_t, std::uint32_t> ObscuredCopyAndValue()
        {
            std::uint32_t key = 0;
            std::uint32_t hidden = 0;
            std::uint32_t copy = 0;
            std::memcpy(&key, g_obscured, 4);
            std::memcpy(&hidden, g_obscured + 4, 4);
            std::memcpy(&copy, g_obscured + 12, 4);
            return { copy, hidden ^ key };
        }

        void TypeOver(UiFrames& frames, Workspace& workspace, const char* text)
        {
            ImGuiIO& io = ImGui::GetIO();
            io.AddKeyEvent(ImGuiMod_Ctrl, true);
            io.AddKeyEvent(ImGuiKey_A, true);
            frames.Frames(workspace, 1);
            io.AddKeyEvent(ImGuiKey_A, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            frames.Frames(workspace, 1);
            io.AddInputCharactersUTF8(text);
            frames.Frames(workspace, 1);
            frames.Key(workspace, ImGuiKey_Enter);
            frames.Frames(workspace, 2);
        }

        // The innermost of the windows shown whose name contains part, for UiFrames::Press.
        std::string InnerWindow(const std::string& part)
        {
            std::string name;
            for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
            {
                if (window->WasActive && std::string(window->Name).find(part) != std::string::npos)
                    name = window->Name;
            }
            return name;
        }

        // A table that holds one structure Player with these elements.
        std::filesystem::path WritePlayer(const char* name, const std::string& elements)
        {
            const std::filesystem::path path = TestFolder() / name;
            std::ofstream(path, std::ios::binary | std::ios::trunc) << "<CheatTable><Structures StructVersion=\"2\"><Structure Name=\"Player\"><Elements>" << elements
                << "</Elements></Structure></Structures></CheatTable>";
            return path;
        }

        std::string PlayerFields(Engine& engine)
        {
            const Table::StructDefinition* player = engine.Structures().Find("Player");
            if (!player)
                return "no structure Player";
            std::string text;
            for (const Table::StructField& field : player->Fields)
                text += (text.empty() ? "" : " ") + field.Name;
            return text;
        }

        // Delete pressed twice with one field selected takes that one field, also when others share its offset.
        void DissectDeleteTwice()
        {
            std::string elements;
            for (const char bit : std::string("012"))
                elements += std::string("<Element Offset=\"0\" Vartype=\"Binary\" Bytesize=\"1\" BitStart=\"") + bit + "\" BitLength=\"1\" Description=\"bit" + bit + "\"/>";
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            CHECK(engine.LoadTable(WritePlayer("delete-twice.CT", elements), false).Ok());
            workspace.OpenStructure(0, "Player");
            frames.Frames(workspace, 5);
            frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_Delete, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_Delete, "Structure Dissect");
            frames.Frames(workspace, 2);
            CHECK_MSG(PlayerFields(engine) == "bit1 bit2", "one bit field selected and Delete pressed twice, left: \"" + PlayerFields(engine) + "\"");
        }

        // Eight bit fields share the offset of their byte: Delete takes the selected ones, not every field at that offset.
        void DissectDeletesTheSelectedFields()
        {
            std::string elements;
            for (const char bit : std::string("01234567"))
                elements += std::string("<Element Offset=\"0\" Vartype=\"Binary\" Bytesize=\"1\" BitStart=\"") + bit + "\" BitLength=\"1\" Description=\"bit" + bit + "\"/>";
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            CHECK(engine.LoadTable(WritePlayer("delete-bits.CT", elements), false).Ok());
            workspace.OpenStructure(0, "Player");
            frames.Frames(workspace, 5);
            const std::string all = PlayerFields(engine);
            frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_Delete, "Structure Dissect");
            frames.Frames(workspace, 2);
            CHECK_MSG(PlayerFields(engine) == "bit1 bit2 bit3 bit4 bit5 bit6 bit7", "one of eight bit fields of a byte deleted, left: \"" + PlayerFields(engine) + "\"");
            frames.Press(workspace, InnerWindow("Structure Dissect"), ImGuiKey_Z, ImGuiMod_Ctrl);
            frames.Frames(workspace, 2);
            CHECK_MSG(PlayerFields(engine) == all, "the delete undone gave \"" + PlayerFields(engine) + "\"");
            frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
            ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
            frames.Key(workspace, ImGuiKey_DownArrow);
            ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
            frames.Key(workspace, ImGuiKey_Delete, "Structure Dissect");
            frames.Frames(workspace, 2);
            CHECK_MSG(PlayerFields(engine) == "bit2 bit3 bit4 bit5 bit6 bit7", "two of eight bit fields of a byte deleted, left: \"" + PlayerFields(engine) + "\"");
        }

        // An edit made in Structure Dissect belongs to the table it was made in: after another table is opened, Ctrl+Z leaves
        // that one's structure of the same name alone.
        void DissectUndoAfterTableReplaced()
        {
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            const char* const element = "\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"";
            CHECK(engine.LoadTable(WritePlayer("undo-a.CT", std::string("<Element Offset=\"0") + element + "a0\"/><Element Offset=\"4" + element + "a4\"/>"), false).Ok());
            workspace.OpenStructure(0, "Player");
            frames.Frames(workspace, 5);
            const auto undo = [&] {
                frames.Press(workspace, InnerWindow("Structure Dissect"), ImGuiKey_Z, ImGuiMod_Ctrl);
                frames.Frames(workspace, 2);
            };
            frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_Delete, "Structure Dissect");
            frames.Frames(workspace, 2);
            CHECK_EQ(PlayerFields(engine), "a4");
            undo();
            CHECK_EQ(PlayerFields(engine), "a0 a4");
            frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_Delete, "Structure Dissect");
            frames.Frames(workspace, 2);
            CHECK_EQ(PlayerFields(engine), "a4");
            CHECK(engine.LoadTable(WritePlayer("undo-b.CT", std::string("<Element Offset=\"16") + element + "b10\"/>"), false).Ok());
            frames.Frames(workspace, 2);
            undo();
            CHECK_MSG(PlayerFields(engine) == "b10", "Ctrl+Z after another table was opened gave its structure Player the fields \"" + PlayerFields(engine) + "\" instead of \"b10\"");
        }

        // Delete the Structure (or all of them) picked in Structure Dissect, in the toolbar or in the menu; the question is open then.
        void AskToDeleteStructures(UiFrames& frames, Workspace& workspace, bool all, bool menu)
        {
            frames.Frame([&] {
                for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
                {
                    if (candidate->WasActive && !candidate->ParentWindow && std::string(candidate->Name).find("Structure Dissect") != std::string::npos)
                    {
                        ImGui::FocusWindow(candidate);
                        ImGui::ActivateItemByID(menu ? ImHashStr("Structures", 0, ImHashStr("##MenuBar", 0, candidate->ID))
                            : ImHashStr(all ? ICON_FA_BROOM : ICON_FA_TRASH, 0, ImHashStr(all ? "Delete All Structures" : "Delete the Structure", 0, candidate->ID)));
                    }
                }
                workspace.Draw();
            });
            frames.Frames(workspace, 2);
            if (menu)
                CHECK(frames.Activate(workspace, "##Menu_", all ? ICON_FA_BROOM "  Delete All Structures" : ICON_FA_TRASH "  Delete the Structure"));
            frames.Frames(workspace, 2);
            CHECK_MSG(ShowsWindow("Confirm##workspace"), std::string(all ? "Delete All Structures" : "Delete the Structure") + (menu ? " in the menu" : " in the toolbar") + " did not ask");
        }

        // The question names the structures of the table it was asked for: another table opened before the answer keeps its own.
        void DeleteStructuresAfterDrop()
        {
            for (const bool all : { false, true })
            {
                for (const bool menu : { false, true })
                {
                    Settings settings;
                    Engine engine(settings);
                    UiFrames frames;
                    FakeShell shell;
                    Workspace workspace(engine, shell);
                    CHECK(engine.LoadTable(WritePlayer("delete-structure-a.CT", "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"a0\"/>"), false).Ok());
                    workspace.OpenStructure(0, "Player");
                    frames.Frames(workspace, 5);
                    AskToDeleteStructures(frames, workspace, all, menu);
                    workspace.DropFiles({ WritePlayer("delete-structure-b.CT", "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"b0\"/>") }, false);
                    frames.Frames(workspace, 3);
                    CHECK_EQ(PlayerFields(engine), "b0");
                    frames.Key(workspace, ImGuiKey_Enter);
                    frames.Frames(workspace, 2);
                    CHECK_MSG(!ShowsWindow("Confirm##workspace"), "Enter did not answer the question");
                    CHECK_MSG(PlayerFields(engine) == "b0", std::string(all ? "Delete All Structures" : "Delete the Structure") + (menu ? " in the menu" : " in the toolbar") +
                        ", asked for one table, deleted the structure of the table opened meanwhile: " + PlayerFields(engine));
                }
            }
        }

        // The menu lists every structure: with many of them it does not fit into the window and gets one of its own, which is gone when the question comes.
        void DeleteStructuresAsksInItsWindow()
        {
            for (const bool menu : { false, true })
            {
                Settings settings;
                Engine engine(settings);
                for (int i = 0; i < 80; ++i)
                    engine.Structures().Add("Structure" + std::to_string(i));
                UiFrames frames(true);
                FakeShell shell;
                Workspace workspace(engine, shell);
                workspace.OpenStructure(0, "Structure0");
                frames.Frames(workspace, 5);
                AskToDeleteStructures(frames, workspace, true, menu);
                frames.Frames(workspace, 5);
                const ImGuiWindow* question = nullptr;
                const ImGuiWindow* dissect = nullptr;
                for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                {
                    if (window->Active && std::string(window->Name).find("Confirm##workspace") != std::string::npos)
                        question = window;
                    if (window->Active && !window->ParentWindow && std::string(window->Name).find("Structure Dissect") != std::string::npos)
                        dissect = window;
                }
                CHECK(question && dissect && dissect->Viewport != ImGui::GetMainViewport());
                if (!question || !dissect)
                    continue;
                const std::string from = menu ? "Delete All Structures in a long menu: " : "Delete All Structures in the toolbar: ";
                const ImRect shown = [&] { ImRect part = question->Rect(); part.ClipWith(question->Viewport->GetMainRect()); return part; }();
                CHECK_MSG(shown.GetWidth() >= question->Size.x && shown.GetHeight() >= question->Size.y, from + "of the question, " + std::to_string(static_cast<int>(question->Size.x)) + " x " +
                    std::to_string(static_cast<int>(question->Size.y)) + ", " + std::to_string(static_cast<int>(shown.GetWidth())) + " x " + std::to_string(static_cast<int>(shown.GetHeight())) + " can be seen");
                CHECK_MSG(question->Viewport == dissect->Viewport, from + "the question is not in the window that asks it");
            }
        }

        struct DissectNode
        {
            virtual ~DissectNode() = default;
            DissectNode* Next = nullptr;
            std::int32_t Value = 7;
        };

        // The fields of a new structure come in after its name. Saved in between, the table on disk has none of them, so it must count as changed.
        void DissectFillsAfterASave()
        {
            static DissectNode node;
            Settings settings;
            settings.StructureRtti = true;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            const auto finish = [&] {
                for (int i = 0; i < 300 && (i < 2 || engine.Work().Busy()); ++i)
                {
                    ::Sleep(i < 2 ? 0 : 10);
                    engine.Tick();
                    frames.Frames(workspace, 1);
                }
                frames.Frames(workspace, 2);
            };
            workspace.OpenStructure(reinterpret_cast<std::uintptr_t>(&node), {});
            finish();
            CHECK(frames.Activate(workspace, "##Popup_", "Create"));
            CHECK(engine.Structures().Items.size() == 1);
            if (engine.Structures().Items.size() != 1)
                return;
            const std::size_t saved = engine.Structures().Items[0]->Fields.size();
            CHECK(engine.SaveTable(TestFolder() / "fill-after-save.CT", true).Ok());
            finish();
            const std::size_t now = engine.Structures().Items[0]->Fields.size();
            CHECK_MSG(now == saved || engine.Table().Dirty(), "the file has " + std::to_string(saved) + " fields of the structure, the table " + std::to_string(now) + ", and it counts as saved");
            engine.NewTable();
        }

        // A pointer opened in one table asks for the class of its target in the background: the answer leaves the next table alone.
        void DissectLookupAfterTableReplaced()
        {
            alignas(16) static std::uint8_t block[0x200] = {};
            static std::uintptr_t pointer = 0;
            pointer = reinterpret_cast<std::uintptr_t>(&block[0]);
            Settings settings;
            settings.StructureRtti = true;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            const auto finish = [&] {
                for (int i = 0; i < 300 && (i < 2 || engine.Work().Busy()); ++i)
                {
                    ::Sleep(i < 2 ? 0 : 10);
                    engine.Tick();
                    frames.Frames(workspace, 1);
                }
                frames.Frames(workspace, 2);
            };
            const std::filesystem::path path = WritePlayer("lookup-after-open.CT", "<Element Offset=\"0\" Vartype=\"Pointer\" Bytesize=\"8\" Description=\"weapon\"/>");
            CHECK(engine.LoadTable(path, false).Ok());
            workspace.OpenStructure(reinterpret_cast<std::uintptr_t>(&pointer), "Player");
            frames.Frames(workspace, 5);
            frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_RightArrow, "Structure Dissect");
            CHECK(engine.LoadTable(path, false).Ok());
            finish();
            CHECK_MSG(engine.Structures().Items.size() == 1 && !engine.Table().Dirty(), "a pointer opened in the table before left the one just opened with " +
                std::to_string(engine.Structures().Items.size()) + " structures instead of 1, " + (engine.Table().Dirty() ? "changed" : "not changed"));
            engine.NewTable();
        }

        // What Structure Dissect does to the structures is a change of the table, so quitting asks to save it.
        void DissectChangesTheTable()
        {
            for (const bool all : { false, true })
            {
                for (const bool menu : { false, true })
                {
                    Settings settings;
                    Engine engine(settings);
                    UiFrames frames;
                    FakeShell shell;
                    Workspace workspace(engine, shell);
                    CHECK(engine.LoadTable(WritePlayer("delete-structure.CT", "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"a0\"/>"), false).Ok());
                    workspace.OpenStructure(0, "Player");
                    frames.Frames(workspace, 5);
                    AskToDeleteStructures(frames, workspace, all, menu);
                    CHECK(!engine.Table().Dirty());
                    frames.Key(workspace, ImGuiKey_Enter);
                    frames.Frames(workspace, 2);
                    CHECK(engine.Structures().Items.empty());
                    CHECK_MSG(engine.Table().Dirty(), std::string("the table counts as saved after ") + (all ? "Delete All Structures" : "Delete the Structure") + (menu ? " in the menu" : " in the toolbar"));
                }
            }
            // a pointer without a child structure is opened: one is guessed, at once or after the lookup of the class
            alignas(16) static std::uint8_t block[0x200] = {};
            static std::uintptr_t pointer = 0;
            pointer = reinterpret_cast<std::uintptr_t>(&block[0]);
            for (const bool rtti : { false, true })
            {
                Settings settings;
                settings.StructureRtti = rtti;
                Engine engine(settings);
                CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
                UiFrames frames;
                FakeShell shell;
                Workspace workspace(engine, shell);
                CHECK(engine.LoadTable(WritePlayer("guess-child.CT", "<Element Offset=\"0\" Vartype=\"Pointer\" Bytesize=\"8\" Description=\"weapon\"/>"), false).Ok());
                workspace.OpenStructure(reinterpret_cast<std::uintptr_t>(&pointer), "Player");
                frames.Frames(workspace, 5);
                frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
                CHECK(!engine.Table().Dirty());
                const auto finish = [&] {
                    for (int i = 0; i < 300 && (i < 2 || engine.Work().Busy()); ++i)
                    {
                        ::Sleep(i < 2 ? 0 : 10);
                        engine.Tick();
                        frames.Frames(workspace, 1);
                    }
                };
                frames.Key(workspace, ImGuiKey_RightArrow, "Structure Dissect");
                finish();
                CHECK_EQ(engine.Structures().Items.size(), std::size_t{ 2 });
                CHECK_MSG(engine.Table().Dirty(), std::string("the table counts as saved after a child structure was guessed for an opened pointer, ") + (rtti ? "with" : "without") + " RTTI");
                engine.Table().SetClean();
                frames.Press(workspace, InnerWindow("Structure Dissect"), ImGuiKey_N, ImGuiMod_Ctrl);
                frames.Frames(workspace, 2);
                CHECK(frames.Activate(workspace, "##Popup_", "Create"));
                finish();
                CHECK_EQ(engine.Structures().Items.size(), std::size_t{ 3 });
                CHECK_MSG(engine.Table().Dirty(), std::string("the table counts as saved after a new structure was defined, ") + (rtti ? "with" : "without") + " RTTI");
                engine.NewTable();
            }
        }

        struct DissectListNode
        {
            virtual ~DissectListNode() = default;
            DissectListNode* Next = nullptr;
        };

        // The next of a list of class objects leads to the structure of the class that is there, not to a second one of it.
        void DissectNextOfAClass()
        {
            static DissectListNode node;
            node.Next = &node;
            Settings settings;
            settings.StructureRtti = true;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            const auto finish = [&] {
                for (int i = 0; i < 300 && (i < 2 || engine.Work().Busy()); ++i)
                {
                    ::Sleep(i < 2 ? 0 : 10);
                    engine.Tick();
                    frames.Frames(workspace, 1);
                }
                frames.Frames(workspace, 2);
            };
            workspace.OpenStructure(reinterpret_cast<std::uintptr_t>(&node), {});
            finish();
            CHECK(frames.Activate(workspace, "##Popup_", "Create"));
            finish();
            CHECK(!engine.Structures().Items.empty());
            if (engine.Structures().Items.empty())
                return;
            // only the next stays, so the keys are sure of their row
            const std::string name = engine.Structures().Items[0]->Name;
            std::erase_if(engine.Structures().Items[0]->Fields, [](const Table::StructField& field) { return field.Offset != 8; });
            ++engine.Structures().Generation;
            frames.Frames(workspace, 2);
            for (const ImGuiKey key : { ImGuiKey_Home, ImGuiKey_Home, ImGuiKey_RightArrow })
                frames.Key(workspace, key, "Structure Dissect");
            finish();
            const Table::StructDefinition* node0 = engine.Structures().Find(name);
            const std::string child = node0 && !node0->Fields.empty() ? node0->Fields.front().ChildStructure : "no field";
            CHECK_MSG(child == name, "the next of " + name + " opened leads to \"" + child + "\"");
            engine.NewTable();
        }

        // The next of a linked list points to its own structure: it opens like any other pointer.
        void DissectOpensAPointerToItsOwnStructure()
        {
            struct Node
            {
                std::uint64_t Next = 0;
                std::int32_t Value = 0;
            };
            static Node nodes[2];
            nodes[0].Next = reinterpret_cast<std::uintptr_t>(&nodes[1]);
            const auto added = DissectAndAdd("own-structure.CT",
                "<Structure Name=\"Player\"><Elements>"
                "<Element Offset=\"0\" Vartype=\"Pointer\" Bytesize=\"8\" Description=\"next\" ChildStruct=\"Player\"/>"
                "<Element Offset=\"8\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"value\"/>"
                "</Elements></Structure>", reinterpret_cast<std::uintptr_t>(&nodes[0]), { ImGuiKey_Home, ImGuiKey_RightArrow, ImGuiKey_RightArrow, ImGuiKey_DownArrow, ImGuiKey_A });
            CHECK_MSG(added.size() == 1 && added[0].Name == "value" && added[0].Address == reinterpret_cast<std::uintptr_t>(&nodes[1].Value),
                "the value below the opened next is not the one of the second node at " + Hex(reinterpret_cast<std::uintptr_t>(&nodes[1].Value)) + ": " + AddedText(added));
        }

        // The name typed into Rename is for the structure of the table it was opened for.
        void DissectRenameAfterDrop()
        {
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            CHECK(engine.LoadTable(WritePlayer("rename-a.CT", "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"a0\"/>"), false).Ok());
            workspace.OpenStructure(0, "Player");
            frames.Frames(workspace, 5);
            frames.Frame([&] {
                for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
                {
                    if (candidate->WasActive && !candidate->ParentWindow && std::string(candidate->Name).find("Structure Dissect") != std::string::npos)
                    {
                        ImGui::FocusWindow(candidate);
                        ImGui::ActivateItemByID(ImHashStr(ICON_FA_I_CURSOR, 0, ImHashStr("Rename the Structure", 0, candidate->ID)));
                    }
                }
                workspace.Draw();
            });
            frames.Frames(workspace, 3);
            CHECK_MSG(ShowsWindow("##Popup_"), "Rename the Structure opened nothing");
            workspace.DropFiles({ WritePlayer("rename-b.CT", "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"b0\"/>") }, false);
            frames.Frames(workspace, 2);
            CHECK_EQ(PlayerFields(engine), "b0");
            TypeOver(frames, workspace, "Renamed");
            CHECK_MSG(PlayerFields(engine) == "b0" && !engine.Table().Dirty(), "Rename, opened for one table, renamed the structure of the table opened meanwhile: " + PlayerFields(engine));
        }

        // With several addresses in Structure Dissect, a value that reads differently from Value 1 has the colour of a changed value.
        void DissectMarksDifferences()
        {
            alignas(16) static std::uint8_t blocks[3][16] = {};
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            CHECK(engine.LoadTable(WritePlayer("differences.CT", "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"team\"/>"), false).Ok());
            CHECK(engine.Lua().Run("registerCustomTypeLua('Not 9', 1, function(a) reads = (reads or 0) + 1 if a == 9 then error('no value') end return a end, function(v) return v end)", "a custom type").Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenStructure(reinterpret_cast<std::uintptr_t>(blocks[0]), "Player");
            frames.Frames(workspace, 5);
            ImGuiWindow* dissect = nullptr;
            for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
            {
                if (candidate->WasActive && !candidate->ParentWindow && std::string(candidate->Name).find("Structure Dissect") != std::string::npos)
                    dissect = candidate;
            }
            Table::StructDefinition* player = engine.Structures().Find("Player");
            CHECK(dissect && player && player->Fields.size() == 1);
            if (!dissect || !player || player->Fields.size() != 1)
                return;
            Table::StructField& field = player->Fields.front();

            // One letter per value column of the only row: T as any value, A as an address, M muted, D as a difference, - no text in one of these colours, ? several.
            const auto colours = [&] {
                frames.Frames(workspace, 2);
                const std::pair<ImU32, char> known[] = { { ImGui::GetColorU32(ManifoldTheme::Text), 'T' }, { ImGui::GetColorU32(ManifoldTheme::AddressText), 'A' },
                    { ImGui::GetColorU32(ManifoldTheme::Muted), 'M' }, { ImGui::GetColorU32(ManifoldTheme::Changed), 'D' } };
                std::string text;
                ImGuiTable* table = ImGui::TableFindByID(ImHashStr("##fields", 0, dissect->ID));
                for (int column = 4; table && column < table->ColumnsCount; ++column)
                {
                    const float top = table->OuterRect.Min.y + ImGui::TableGetInstanceData(table, 0)->LastFrozenHeight;
                    char cell = '-';
                    for (const ImDrawVert& vertex : table->InnerWindow->DrawList->VtxBuffer)
                    {
                        if (vertex.pos.y < top || vertex.pos.x < table->Columns[column].WorkMinX || vertex.pos.x > table->Columns[column].WorkMaxX)
                            continue;
                        const auto found = std::find_if(std::begin(known), std::end(known), [&](const auto& item) { return item.first == vertex.col; });
                        if (found != std::end(known))   // not the mark of the selected row
                            cell = cell == '-' || cell == found->second ? found->second : '?';
                    }
                    text += cell;
                }
                return text;
            };
            const auto check = [&](const char* what, const std::string& expected, std::size_t from = 0) {
                const std::string shown = colours();
                CHECK_MSG(shown.size() > from && shown.substr(from) == expected, std::string(what) + ": drawn as " + shown + ", not " + expected);
            };
            const auto put = [&](const auto& a, const auto& b, const auto& c) {
                std::memcpy(blocks[0], &a, sizeof(a));
                std::memcpy(blocks[1], &b, sizeof(b));
                std::memcpy(blocks[2], &c, sizeof(c));
            };
            const auto address = [&](int column, std::uint64_t value) {
                frames.Frame([&] {
                    ImGui::FocusWindow(dissect);
                    ImGui::ActivateItemByID(ImHashStr("##address", 0, ImHashData(&column, sizeof(column), dissect->ID)));
                    workspace.Draw();
                });
                frames.Frames(workspace, 2);
                TypeOver(frames, workspace, Hex(value).c_str());
            };

            put(1, 2, 2);
            check("one address", "T");
            field.CustomType = "Not 9";
            frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_Enter, "Structure Dissect");
            frames.Frames(workspace, 2);
            CHECK(ImGui::GetIO().WantTextInput && engine.Lua().Run("assert(reads > 0) reads = 0", "reads before").Ok());
            frames.Frames(workspace, 3);
            CHECK_MSG(engine.Lua().Run("assert(reads == 0)", "reads").Ok(), "the only value is read for a comparison while it is edited");
            frames.Key(workspace, ImGuiKey_Escape);
            field.CustomType.clear();
            for (const int column : { 1, 2 })
            {
                frames.Press(workspace, InnerWindow("Structure Dissect"), ImGuiKey_A, ImGuiMod_Ctrl);
                address(column, reinterpret_cast<std::uintptr_t>(blocks[column]));
            }
            check("1, 2, 2", "TDD");
            put(2, 2, 1);
            check("2, 2, 1", "TTD");
            frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_Enter, "Structure Dissect");
            frames.Frames(workspace, 2);
            CHECK_MSG(ImGui::GetIO().WantTextInput, "Enter did not open the editor of Value 1");
            check("2, 2, 1 while Value 1 is edited", "TD", 1);
            frames.Key(workspace, ImGuiKey_Escape);
            check("2, 2, 1 after the edit", "TTD");

            field.Type = Scan::ValueType::Float;
            put(1.0f, std::nextafter(1.0f, 2.0f), 1.5f);
            check("the floats 1, 1.0000001 (shown as 1) and 1.5", "TTD");
            field.Type = Scan::ValueType::Binary;
            put(1, 3, 2);
            check("bit 0 of 1, 3 and 2", "TTD");
            field.Type = Scan::ValueType::String;
            put(0, 0, 'a');
            check("two empty texts and an a", "--D");
            field.Type = Scan::ValueType::Pointer;
            put(std::uint64_t(16), std::uint64_t(16), std::uint64_t(32));
            check("the pointers 10, 10 and 20", "AAD");
            field.Type = Scan::ValueType::Byte;
            field.CustomType = "Not 9";
            put(5, 9, 6);
            check("5, a value its custom type cannot read and 6", "TTD");
            put(9, 5, 5);
            check("a Value 1 its custom type cannot read, 5 and 5", "TTT");

            field.CustomType.clear();
            address(2, 0x10);
            check("9, 5 and no memory", "TDM");
            address(0, 0x10);
            check("no memory, 5 and no memory", "MTM");
            engine.NewTable();
        }

        // The addresses to compare share one line and get narrower with each other: five take no more height than one, and however
        // many there are, none of them, nor the button that adds one, leaves the window.
        void DissectAddressesStayInTheWindow()
        {
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            CHECK(engine.LoadTable(WritePlayer("addresses.CT", "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"team\"/>"), false).Ok());
            workspace.OpenStructure(0x10000, "Player");
            frames.Frames(workspace, 5);
            ImGuiWindow* dissect = nullptr;
            for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
            {
                if (candidate->WasActive && !candidate->ParentWindow && std::string(candidate->Name).find("Structure Dissect") != std::string::npos)
                    dissect = candidate;
            }
            CHECK(dissect != nullptr);
            if (!dissect)
                return;
            // Where the fields begin below the addresses.
            const auto top = [&] {
                const ImGuiTable* table = ImGui::TableFindByID(ImHashStr("##fields", 0, dissect->ID));
                return table ? table->OuterRect.Min.y - dissect->Pos.y : 0.0f;
            };
            const float one = top();
            CHECK(one > 0.0f);
            int count = 1;
            for (const int wanted : { 5, 9 })
            {
                for (; count < wanted; ++count)
                    frames.Press(workspace, InnerWindow("Structure Dissect"), ImGuiKey_A, ImGuiMod_Ctrl);
                CHECK_EQ(ImGui::TableFindByID(ImHashStr("##fields", 0, dissect->ID))->ColumnsCount, 4 + count);
                for (const char* text : { "10000", "no address" })   // what is no address has a warning sign beside it
                {
                    for (int column = 0; column < count; ++column)
                    {
                        frames.Frame([&] {
                            ImGui::FocusWindow(dissect);
                            ImGui::ActivateItemByID(ImHashStr("##address", 0, ImHashData(&column, sizeof(column), dissect->ID)));
                            workspace.Draw();
                        });
                        frames.Frames(workspace, 2);
                        TypeOver(frames, workspace, text);
                    }
                    float over = 0.0f;
                    float lower = 0.0f;
                    for (float width = 680.0f; width <= 1000.0f; width += 4.0f)
                    {
                        ImGui::SetWindowSize(dissect, ImVec2(width, 640.0f));
                        frames.Frames(workspace, 3);
                        CHECK_EQ(dissect->Size.x, width);
                        over = std::max(over, dissect->ContentSize.x - dissect->ContentRegionRect.GetWidth());
                        lower = std::max(lower, top() - one);
                    }
                    const std::string what = std::to_string(count) + " addresses \"" + text + "\"";
                    CHECK_MSG(over <= 1.0f, what + " reach " + std::to_string(over) + " px out of the window");
                    CHECK_MSG(count > 5 || lower == 0.0f, what + " take " + std::to_string(lower) + " px more height than one");
                }
            }
        }

        // With several addresses, a double click on a value edits that one, and its menu is about it, not about the value at the first address.
        void DissectEditsTheClickedValue()
        {
            static std::int32_t values[4] = {};
            Settings settings;
            settings.TypeSubmenus = false;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            CHECK(engine.LoadTable(WritePlayer("clicked-value.CT", "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"team\"/>"
                "<Element Offset=\"4\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"next\"/>"), false).Ok());
            UiFrames frames;
            static std::string clipboard;
            ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { clipboard = text ? text : ""; };
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenStructure(reinterpret_cast<std::uintptr_t>(&values[0]), "Player");
            frames.Frames(workspace, 5);
            ImGuiWindow* dissect = nullptr;
            for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
            {
                if (candidate->WasActive && !candidate->ParentWindow && std::string(candidate->Name).find("Structure Dissect") != std::string::npos)
                    dissect = candidate;
            }
            CHECK(dissect != nullptr);
            if (!dissect)
                return;
            const auto address = [&](int column, const std::string& text) {
                frames.Frame([&] {
                    ImGui::FocusWindow(dissect);
                    ImGui::ActivateItemByID(ImHashStr("##address", 0, ImHashData(&column, sizeof(column), dissect->ID)));
                    workspace.Draw();
                });
                frames.Frames(workspace, 2);
                TypeOver(frames, workspace, text.c_str());
            };
            const auto pointAt = [&](int column) {
                const ImGuiTable* table = ImGui::TableFindByID(ImHashStr("##fields", 0, dissect->ID));
                CHECK(table && table->ColumnsCount > 4 + column);
                if (!table || table->ColumnsCount <= 4 + column)
                    return;
                ImGuiIO& io = ImGui::GetIO();
                const float top = table->OuterRect.Min.y + ImGui::TableGetInstanceData(const_cast<ImGuiTable*>(table), 0)->LastFrozenHeight;
                io.AddMousePosEvent((table->Columns[4 + column].WorkMinX + table->Columns[4 + column].WorkMaxX) / 2.0f, top + ImGui::GetFontSize() / 2.0f);
                frames.Frames(workspace, 60);   // not one click with the ones before
            };
            const auto doubleClick = [&](int column) {
                pointAt(column);
                ImGuiIO& io = ImGui::GetIO();
                for (const bool down : { true, false, true, false })
                {
                    io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
                    frames.Frames(workspace, 1);
                }
                frames.Frames(workspace, 2);
            };
            const auto rightClick = [&](int column) {
                pointAt(column);
                for (const bool down : { true, false })
                {
                    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, down);
                    frames.Frames(workspace, 2);
                }
            };
            const auto check = [&](const std::string& what, const std::string& expected) {
                const std::string now = std::to_string(values[0]) + ", " + std::to_string(values[1]) + ", " + std::to_string(values[2]);
                CHECK_MSG(now == expected, what + ": the values are " + now + ", not " + expected);
            };
            const auto reset = [&] {
                for (int i = 0; i < 3; ++i)
                    values[i] = i + 1;
                frames.Frames(workspace, 2);
            };
            for (const int column : { 1, 2 })
            {
                frames.Press(workspace, InnerWindow("Structure Dissect"), ImGuiKey_A, ImGuiMod_Ctrl);
                address(column, Hex(reinterpret_cast<std::uintptr_t>(&values[column])));
            }

            // Where the records are that a command of the menu of this value added to the address list.
            const auto added = [&](int column, const char* command) {
                std::size_t before = 0;
                engine.Table().ForEach([&](Table::MemoryRecord&) { ++before; });
                rightClick(column);
                CHECK(frames.Activate(workspace, "##Popup_", command));
                std::string text;
                engine.Table().ForEach([&](Table::MemoryRecord& record) {
                    if (before > 0)
                        --before;
                    else
                        text += Hex(engine.Evaluate(record.Address).value_or(0)) + " ";
                });
                return text;
            };
            const char* const written[] = { "77, 2, 3", "1, 77, 3", "1, 2, 77" };
            for (int column = 0; column < 3; ++column)
            {
                const std::string what = "Value " + std::to_string(column + 1) + " double-clicked";
                reset();
                doubleClick(column);
                CHECK_MSG(ImGui::GetIO().WantTextInput, what + ": no editor opened");
                frames.Key(workspace, ImGuiKey_Enter);
                check(what + " and left as it is", "1, 2, 3");
                doubleClick(column);
                TypeOver(frames, workspace, "77");
                check(what + " and 77 typed", written[column]);

                reset();
                rightClick(column);
                CHECK(frames.Activate(workspace, "##Popup_", ICON_FA_EDIT "  Change the Value"));
                frames.Frames(workspace, 2);
                TypeOver(frames, workspace, "77");
                check("Change the Value in the menu of Value " + std::to_string(column + 1), written[column]);

                reset();
                const std::string in = " in the menu of Value " + std::to_string(column + 1);
                const std::uint64_t own = reinterpret_cast<std::uintptr_t>(&values[column]);
                rightClick(column);
                CHECK(frames.Activate(workspace, "##Popup_", ICON_FA_COPY "  Copy the Address"));
                CHECK_MSG(clipboard == Hex(own), "Copy the Address" + in + ", which is at " + Hex(own) + ", copied " + clipboard);
                const std::string one = added(column, ICON_FA_PLUS "  Add to the Address List");
                CHECK_MSG(one == Hex(own) + " ", "Add to the Address List" + in + ", which is at " + Hex(own) + ", added " + one);
                frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
                ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
                frames.Key(workspace, ImGuiKey_DownArrow, "Structure Dissect");
                ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
                const std::string two = added(column, ICON_FA_PLUS "  Add 2 fields to the address list");
                CHECK_MSG(two == Hex(own) + " " + Hex(own + 4) + " ", "Add 2 fields" + in + ", which is at " + Hex(own) + ", added " + two);

                rightClick(column);
                CHECK(frames.Activate(workspace, "##Popup_", ICON_FA_EXCHANGE_ALT "  Type"));
                std::string types;
                frames.Frame([&] {
                    ImGui::LogToBuffer();
                    workspace.Draw();
                    types = ImGui::GetCurrentContext()->LogBuffer.c_str();
                    ImGui::LogFinish();
                });
                types = types.substr(std::min(types.find("2 Bytes"), types.size()), 40);
                CHECK_MSG(types.starts_with("2 Bytes ( " + std::to_string(column + 1) + " )"), "the types" + in + ", which is " + std::to_string(column + 1) + ", are shown for another value: " + types);

                engine.SelectedHexAddress = 0;
                rightClick(column);
                CHECK(frames.Activate(workspace, "##Popup_", ICON_FA_MEMORY "  Browse This Memory"));
                frames.Frames(workspace, 2);
                CHECK_MSG(engine.SelectedHexAddress == own, "Browse This Memory" + in + ", which is at " + Hex(own) + ", went to " + Hex(engine.SelectedHexAddress));
                frames.Frame([&] {
                    ImGui::FocusWindow(dissect);
                    workspace.Draw();
                });
            }

            reset();
            rightClick(1);
            rightClick(0);   // left of the menu, which is still open
            CHECK(frames.Activate(workspace, "##Popup_", ICON_FA_EDIT "  Change the Value"));
            frames.Frames(workspace, 2);
            TypeOver(frames, workspace, "77");
            check("Change the Value in the menu of Value 1, opened beside the open one of Value 2", "77, 2, 3");

            reset();
            pointAt(2);
            for (const bool down : { true, false })
            {
                ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down);
                frames.Frames(workspace, 1);
            }
            frames.Key(workspace, ImGuiKey_Menu);
            CHECK(frames.Activate(workspace, "##Popup_", ICON_FA_EDIT "  Change the Value"));
            frames.Frames(workspace, 2);
            TypeOver(frames, workspace, "77");
            check("Change the Value in the menu opened with the keyboard, the mouse over Value 3", "77, 2, 3");

            // An edit ends when its address is no longer there: it must not go on at the one that takes its place.
            static std::uint64_t pointer = 0;
            const auto loseTheEdited = [&](std::int32_t& value) {
                reset();
                pointer = reinterpret_cast<std::uintptr_t>(&value);
                address(1, "[" + Hex(reinterpret_cast<std::uintptr_t>(&pointer)) + "]");
                doubleClick(1);
                CHECK_MSG(ImGui::GetIO().WantTextInput, "no editor opened at the address a pointer holds");
                pointer = 0;
                for (int i = 0; i < 300 && ImGui::GetIO().WantTextInput; ++i)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    frames.Frames(workspace, 1);
                }
                CHECK_MSG(!ImGui::GetIO().WantTextInput, "the editor stayed without its address");
            };
            loseTheEdited(values[1]);
            address(1, Hex(reinterpret_cast<std::uintptr_t>(&values[2])));
            CHECK_MSG(!ImGui::GetIO().WantTextInput, "after another address was typed for the edited one, its editor came back there");

            loseTheEdited(values[1]);
            frames.Frame([&] {
                const int second = 1;
                ImGui::FocusWindow(dissect);
                ImGui::ActivateItemByID(ImHashStr(ICON_FA_TIMES, 0, ImHashStr("Remove This Column", 0, ImHashData(&second, sizeof(second), dissect->ID))));
                workspace.Draw();
            });
            frames.Frames(workspace, 3);
            CHECK_EQ(ImGui::TableFindByID(ImHashStr("##fields", 0, dissect->ID))->ColumnsCount, 6);
            CHECK_MSG(!ImGui::GetIO().WantTextInput, "after the edited address was removed, its editor came back at the next one");

            loseTheEdited(values[2]);
            frames.Frame([&] {
                ImGui::FocusWindow(dissect);
                ImGui::ActivateItemByID(ImHashStr("File", 0, ImHashStr("##MenuBar", 0, dissect->ID)));
                workspace.Draw();
            });
            frames.Frames(workspace, 2);
            CHECK(frames.Activate(workspace, "##Menu_", ICON_FA_TIMES "  Remove the Last Address"));
            CHECK_EQ(ImGui::TableFindByID(ImHashStr("##fields", 0, dissect->ID))->ColumnsCount, 5);
            frames.Key(workspace, ImGuiKey_Enter, "Structure Dissect");
            frames.Frames(workspace, 2);
            CHECK_MSG(ImGui::GetIO().WantTextInput, "after the last address was removed while it was edited, Enter no longer edits Value 1");
            frames.Key(workspace, ImGuiKey_Enter);

            frames.Press(workspace, InnerWindow("Structure Dissect"), ImGuiKey_A, ImGuiMod_Ctrl);
            address(1, "no address");
            doubleClick(1);
            CHECK_MSG(!ImGui::GetIO().WantTextInput, "a double click on the value at no address opened an editor");
            frames.Key(workspace, ImGuiKey_Enter, "Structure Dissect");
            frames.Frames(workspace, 2);
            CHECK_MSG(ImGui::GetIO().WantTextInput, "after a double click on the value at no address, Enter no longer edits Value 1");
        }

        // The address list as text: each record's name and where it is, what lies in a group in brackets.
        std::string RecordTree(Engine& engine, const std::vector<std::unique_ptr<Table::MemoryRecord>>& records)
        {
            std::string text;
            for (const auto& record : records)
            {
                text += (text.empty() ? "" : ", ") + record->Description;
                if (record->Kind != Table::RecordKind::Group)
                    text += record->AddressOk ? " " + Hex(record->ResolvedAddress) : " ??";
                else
                    text += " (" + RecordTree(engine, record->Children) + ")";
            }
            return text;
        }

        // With several addresses, A adds the value at each of them under a header; the menu of a value still adds just that one.
        void DissectAddsEveryValue()
        {
            static std::int32_t values[3][2] = { { 1, 10 }, { 2, 20 }, { 3, 30 } };
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            CHECK(engine.LoadTable(WritePlayer("every-value.CT", "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"team\"/>"
                "<Element Offset=\"4\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"health\"/>"), false).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenStructure(reinterpret_cast<std::uintptr_t>(&values[0]), "Player");
            frames.Frames(workspace, 5);
            const auto at = [](int object, int field) { return Hex(reinterpret_cast<std::uintptr_t>(&values[object][field])); };
            const auto adds = [&](const std::string& what, const std::string& expected) {
                frames.Frames(workspace, 2);
                const std::string now = RecordTree(engine, engine.Table().Roots());
                CHECK_MSG(now == expected, what + " added " + now + "\n    not " + expected);
                engine.Table().Clear();
                frames.Frames(workspace, 1);
            };
            const auto address = [&](int column, const std::string& text) {
                frames.Frame([&] {
                    ImGuiWindow* window = ImGui::FindWindowByName(InnerWindow("Structure Dissect").c_str())->RootWindow;
                    ImGui::FocusWindow(window);
                    ImGui::ActivateItemByID(ImHashStr("##address", 0, ImHashData(&column, sizeof(column), window->ID)));
                    workspace.Draw();
                });
                frames.Frames(workspace, 2);
                TypeOver(frames, workspace, text.c_str());
            };
            const auto compare = [&](int column, const std::string& text) {
                frames.Press(workspace, InnerWindow("Structure Dissect"), ImGuiKey_A, ImGuiMod_Ctrl);
                address(column, text);
            };
            // The right-click menu of the first field, over its value at the second address.
            const auto openMenu = [&] {
                const ImGuiTable* table = ImGui::TableFindByID(ImHashStr("##fields", 0, ImGui::FindWindowByName(InnerWindow("Structure Dissect").c_str())->RootWindow->ID));
                CHECK(table && table->ColumnsCount > 5);
                if (!table || table->ColumnsCount <= 5)
                    return;
                ImGuiIO& io = ImGui::GetIO();
                io.AddMousePosEvent((table->Columns[5].WorkMinX + table->Columns[5].WorkMaxX) / 2.0f,
                    table->OuterRect.Min.y + ImGui::TableGetInstanceData(const_cast<ImGuiTable*>(table), 0)->LastFrozenHeight + ImGui::GetFontSize() / 2.0f);
                for (const bool down : { true, false })
                {
                    io.AddMouseButtonEvent(ImGuiMouseButton_Right, down);
                    frames.Frames(workspace, 2);
                }
            };
            const char* const every = ICON_FA_PLUS "  Add All Values to the Address List";

            frames.Key(workspace, ImGuiKey_End, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_A, "Structure Dissect");
            adds("A with one address", "health " + at(0, 1));

            compare(1, Hex(reinterpret_cast<std::uintptr_t>(&values[1])));
            compare(2, Hex(reinterpret_cast<std::uintptr_t>(&values[2])));
            const std::string team = "team (Value 1 " + at(0, 0) + ", Value 2 " + at(1, 0) + ", Value 3 " + at(2, 0) + ")";
            const std::string health = "health (Value 1 " + at(0, 1) + ", Value 2 " + at(1, 1) + ", Value 3 " + at(2, 1) + ")";
            frames.Key(workspace, ImGuiKey_End, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_A, "Structure Dissect");
            adds("A with three addresses", health);
            openMenu();
            CHECK_MSG(frames.Activate(workspace, "##Popup_", every), "the menu does not offer to add all values");
            adds("Add All Values", team);
            openMenu();
            CHECK(frames.Activate(workspace, "##Popup_", ICON_FA_PLUS "  Add to the Address List"));
            adds("Add to the Address List in the menu of Value 2", "team " + at(1, 0));

            frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
            ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
            frames.Key(workspace, ImGuiKey_DownArrow, "Structure Dissect");
            ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
            frames.Key(workspace, ImGuiKey_A, "Structure Dissect");
            adds("A with two fields selected", team + ", " + health);

            compare(3, "");   // an address that is not filled in yet adds nothing
            frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_End, "Structure Dissect");
            frames.Key(workspace, ImGuiKey_A, "Structure Dissect");
            adds("A with a fourth, empty address", health);
            address(1, "nowhere");
            frames.Key(workspace, ImGuiKey_A, "Structure Dissect");
            adds("A without the second address", "health (Value 1 " + at(0, 1) + ", Value 3 " + at(2, 1) + ")");
        }

        // Add the whole structure can leave out the fields nobody named, and the choice is kept with the settings.
        void DissectLeavesOutUnnamedFields()
        {
            static std::int32_t object[6] = {};
            const std::filesystem::path file = TestFolder() / "unnamed-fields.ini";
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            const auto element = [](int offset, const char* name) {
                return "<Element Offset=\"" + std::to_string(offset) + "\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"" + name + "\"/>";
            };
            CHECK(engine.LoadTable(WritePlayer("unnamed-fields.CT", element(0, "Value 0000") + element(4, "health") + element(8, "Float 0008") + element(12, "Value 0010") + element(16, "") +
                element(20, "Field 0014")), false).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenStructure(reinterpret_cast<std::uintptr_t>(&object[0]), "Player");
            frames.Frames(workspace, 5);
            const auto at = [](int field) { return " " + Hex(reinterpret_cast<std::uintptr_t>(&object[field])); };
            const auto menu = [&](const char* entry) {
                frames.Frame([&] {
                    ImGuiWindow* window = ImGui::FindWindowByName(InnerWindow("Structure Dissect").c_str())->RootWindow;
                    ImGui::FocusWindow(window);
                    ImGui::ActivateItemByID(ImHashStr("Structures", 0, ImHashStr("##MenuBar", 0, window->ID)));
                    workspace.Draw();
                });
                frames.Frames(workspace, 2);
                CHECK_MSG(frames.Activate(workspace, "##Menu_", entry), std::string("the Structures menu has no ") + entry);
                frames.Frames(workspace, 2);
            };
            const auto adds = [&](const std::string& what, const std::string& expected) {
                menu(ICON_FA_LIST "  Add to the Address List");
                const std::string now = RecordTree(engine, engine.Table().Roots());
                CHECK_MSG(now == expected, what + ": " + now + "\n    not " + expected);
                engine.Table().Clear();
                frames.Frames(workspace, 1);
            };
            adds("the whole structure", "Player (Value 0000" + at(0) + ", health" + at(1) + ", Float 0008" + at(2) + ", Value 0010" + at(3) + ", " + at(4) + ", Field 0014" + at(5) + ")");
            menu("Leave Out Unnamed Fields");
            // Value 0010 is at 000C, so it may be a name somebody gave it
            adds("without unnamed fields", "Player (health" + at(1) + ", Value 0010" + at(3) + ")");
            // an embedded structure stays as a header, and of the fields in it only the named ones, also one level further down
            Table::StructDefinition& inner = engine.Structures().Add("Inner");
            inner.Fields.push_back({ 0, "Value 0000", Scan::ValueType::FourBytes, 4 });
            inner.Fields.push_back({ 4, "mana", Scan::ValueType::FourBytes, 4 });
            Table::StructDefinition& part = engine.Structures().Add("Part");
            part.Fields.push_back({ 0, "Value 0000", Scan::ValueType::FourBytes, 4 });
            part.Fields.push_back({ 0, "stats", Scan::ValueType::ByteArray, 8 });
            part.Fields.back().ChildStructure = "Inner";
            Table::StructField& embedded = engine.Structures().Find("Player")->Fields[4];
            embedded = { 16, "Field 0010", Scan::ValueType::ByteArray, 8 };
            embedded.ChildStructure = "Part";
            adds("without unnamed fields, one of them an embedded structure", "Player (health" + at(1) + ", Value 0010" + at(3) + ", Field 0010 (stats (mana" + at(5) + ")))");
            CHECK(settings.Save(file).Ok());
            Settings later;
            later.Load(file);
            CHECK_MSG(later.StructureNamedOnly, "the choice is not kept with the settings");

            CHECK(engine.LoadTable(WritePlayer("unnamed-only.CT", element(0, "Value 0000") + element(4, "")), false).Ok());
            workspace.OpenStructure(reinterpret_cast<std::uintptr_t>(&object[0]), "Player");
            frames.Frames(workspace, 5);
            adds("a structure where nothing is named", "");
            menu("Leave Out Unnamed Fields");
            adds("a structure where nothing is named, with every field", "Player (Value 0000" + at(0) + ", " + at(1) + ")");

            // the right-click menu of the button, with the mouse on it until its tooltip shows
            const ImGuiWindow* window = ImGui::FindWindowByName(InnerWindow("Structure Dissect").c_str())->RootWindow;
            const ImGuiID button = ImHashStr(ICON_FA_LIST, 0, ImHashStr("Add the whole structure to the address list: a group header at the base, one entry per field at its offset. "
                "Right-click to leave out unnamed fields", 0, window->ID));
            for (float y = 0.0f; y < 200.0f && ImGui::GetCurrentContext()->HoveredId != button; y += 8.0f)
            {
                for (float x = 0.0f; x < window->Size.x && ImGui::GetCurrentContext()->HoveredId != button; x += 12.0f)
                {
                    ImGui::GetIO().AddMousePosEvent(window->Pos.x + x, window->Pos.y + y);
                    frames.Frames(workspace, 1);
                }
            }
            CHECK_MSG(ImGui::GetCurrentContext()->HoveredId == button, "the button for the whole structure was not found");
            frames.Frames(workspace, 90);
            for (const bool down : { true, false })
            {
                ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, down);
                frames.Frames(workspace, 2);
            }
            CHECK_MSG(frames.Activate(workspace, "##Popup_", "Leave Out Unnamed Fields") && settings.StructureNamedOnly, "a right-click on the button does not offer to leave out unnamed fields");
        }

        // A pointer is not overwritten by accident: Enter without a change leaves it alone, and one that points to no memory asks first.
        void DissectGuardsPointers()
        {
            static struct { const void* Pointer; std::int32_t Number; } object = {};
            static const std::int32_t first = 1, second = 2;
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            CHECK(engine.LoadTable(WritePlayer("pointer-guard.CT", "<Element Offset=\"0\" Vartype=\"Pointer\" Bytesize=\"8\" Description=\"target\"/>"
                "<Element Offset=\"8\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"number\"/>"), false).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenStructure(reinterpret_cast<std::uintptr_t>(&object), "Player");
            frames.Frames(workspace, 5);
            const auto edit = [&](ImGuiKey row) {
                frames.Key(workspace, row, "Structure Dissect");
                frames.Key(workspace, ImGuiKey_Enter, "Structure Dissect");
                frames.Frames(workspace, 2);
                CHECK_MSG(ImGui::GetIO().WantTextInput, "Enter opened no editor");
            };
            const auto holds = [&](const std::string& what, std::uint64_t expected) {
                const std::uint64_t now = reinterpret_cast<std::uintptr_t>(object.Pointer);
                CHECK_MSG(now == expected, what + ": the pointer is " + Hex(now) + ", not " + Hex(expected));
            };
            const std::uint64_t a = reinterpret_cast<std::uintptr_t>(&first);
            const std::uint64_t b = reinterpret_cast<std::uintptr_t>(&second);

            object.Pointer = &first;
            edit(ImGuiKey_Home);
            object.Pointer = &second;   // the game takes another object meanwhile
            frames.Key(workspace, ImGuiKey_Enter);
            frames.Frames(workspace, 2);
            holds("Enter without a change", b);
            object.Number = 5;
            edit(ImGuiKey_End);
            object.Number = 6;
            frames.Key(workspace, ImGuiKey_Enter);
            frames.Frames(workspace, 2);
            CHECK_MSG(object.Number == 5, "Enter on a number no longer writes what the editor shows: " + std::to_string(object.Number));

            edit(ImGuiKey_Home);
            TypeOver(frames, workspace, Hex(a).c_str());
            CHECK_MSG(!ShowsWindow("Confirm##workspace"), "a pointer to memory that can be read asked");
            holds("a pointer to memory that can be read", a);

            for (const char* text : { "64", "0" })
            {
                const std::string what = std::string("the pointer ") + text;
                for (const char* answer : { "Cancel", "Write" })
                {
                    object.Pointer = &first;
                    edit(ImGuiKey_Home);
                    TypeOver(frames, workspace, text);
                    holds(what + " before the answer", a);
                    CHECK_MSG(ShowsWindow("Confirm##workspace"), what + " did not ask");
                    frames.Activate(workspace, "Confirm##workspace", answer);
                    frames.Frames(workspace, 2);
                    holds(what + " after " + answer, answer[0] == 'C' ? a : std::stoull(text, nullptr, 16));
                }
            }

            for (const bool reopened : { true, false })
            {
                object.Pointer = &first;
                edit(ImGuiKey_Home);
                TypeOver(frames, workspace, "64");
                engine.CloseProcess();
                if (reopened)
                    CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
                CHECK(frames.Activate(workspace, "Confirm##workspace", "Write"));
                frames.Frames(workspace, 2);
                holds(reopened ? "Write, answered after a process was opened meanwhile" : "Write, answered after the process was closed", a);
            }
        }

        // The editor of a value, a name or an offset is no higher than the row it is in: the rows below stay where they are.
        void DissectEditorKeepsTheRow()
        {
            static std::int32_t value = 5;
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            CHECK(engine.LoadTable(WritePlayer("editor-row.CT", "<Element Offset=\"0\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"team\"/>"), false).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenStructure(reinterpret_cast<std::uintptr_t>(&value), "Player");
            frames.Frames(workspace, 5);
            const ImGuiWindow* rows = ImGui::FindWindowByName(InnerWindow("Structure Dissect").c_str());
            CHECK(rows != nullptr);
            if (!rows)
                return;
            const float before = rows->ContentSize.y;
            for (const auto& [what, key, shift] : { std::tuple{ "value", ImGuiKey_Enter, false }, std::tuple{ "name", ImGuiKey_F2, false }, std::tuple{ "offset", ImGuiKey_Enter, true } })
            {
                frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
                ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, shift);
                frames.Key(workspace, key, "Structure Dissect");
                ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
                frames.Frames(workspace, 3);
                CHECK_MSG(ImGui::GetIO().WantTextInput, std::string("no editor opened for the ") + what);
                CHECK_MSG(rows->ContentSize.y == before, std::string("the editor of the ") + what + " makes its row " + std::to_string(rows->ContentSize.y - before) + " px higher");
                frames.Key(workspace, ImGuiKey_Enter);
                frames.Frames(workspace, 2);
                CHECK_MSG(!ImGui::GetIO().WantTextInput, std::string("Enter left the editor of the ") + what + " open");
            }
        }

        // What the Assemble box starts with after a double click on a line in the middle of the listing.
        std::string DoubleClickedLine(UiFrames& frames, Workspace& workspace, const ImGuiWindow& area)
        {
            ImGuiIO& io = ImGui::GetIO();
            io.AddMousePosEvent(area.Rect().Max.x - 60.0f, area.Rect().GetCenter().y);   // the comment column: on a call itself a double click follows it
            frames.Frames(workspace, 2);
            for (const bool down : { true, false, true, false })
            {
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
                frames.Frames(workspace, 1);
            }
            frames.Frames(workspace, 2);
            std::string text;
            frames.Frame([&] {
                ImGui::LogToBuffer();
                workspace.Draw();
                text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                ImGui::LogFinish();
            });
            io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            for (const char* start : { "{ call ", "{ mov ", "{ int3" })
            {
                if (const std::size_t at = text.find(start); at != std::string::npos)
                    return text.substr(at + 2, text.find(" }", at) - at - 2);
            }
            return "";
        }

        // The Assemble box, opened with a double click, starts with a text that means what is there: the name in the listing can be that of
        // two functions.
        void AssembleBoxMeansTheSame()
        {
            static std::uint8_t code[0x400] = {};
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            const auto module = engine.Process()->ModuleAt(reinterpret_cast<std::uint64_t>(code));
            CHECK(module.has_value());
            if (!module)
                return;
            const std::uint64_t called = module->Base + 0x1100;
            for (std::size_t i = 0; i + 5 <= sizeof(code); i += 5)
            {
                const std::int32_t distance = static_cast<std::int32_t>(called - (reinterpret_cast<std::uint64_t>(code) + i + 5));
                code[i] = 0xE8;
                std::memcpy(code + i + 1, &distance, sizeof(distance));
            }
            engine.Symbols().SetSymbolProvider([&](std::string_view name) { return name == "Twice" ? std::optional(called + 0x500) : std::nullopt; },
                [&](std::uint64_t address) { return address == called ? std::optional<std::string>("Twice") : std::nullopt; });
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenMemoryViewer(reinterpret_cast<std::uint64_t>(code), false);
            frames.Frames(workspace, 5);
            const ImGuiWindow* area = ImGui::FindWindowByName(InnerWindow("##codearea").c_str());
            CHECK(area != nullptr);
            if (!area)
                return;
            const std::string box = DoubleClickedLine(frames, workspace, *area);
            const std::string wanted = "call \"" + module->Name + "\"+" + Hex(called - module->Base);
            CHECK_MSG(box == wanted, "the Assemble box starts with \"" + box + "\" for " + wanted);
        }

        // While a thread runs into a watched instruction again and again, its int3 comes and goes, and its page is writable for that each time.
        // The viewer shows the code as it is, so no frame differs. How often the two meet is chance: of 1000 frames it was 42 and more in the views, and 4 to 7 in the toolbar.
        void ViewerIsSteadyOnWatchedCode(Engine& engine, UiFrames& frames, Workspace& workspace, HANDLE target, std::uint64_t place)
        {
            const std::uint8_t loop[] = { 0x8B, 0x05, 0xFA, 0x00, 0x00, 0x00, 0xEB, 0xF8 };   // mov eax,[place+100]; jmp place
            int watch = 0;
            DWORD old = 0;
            CHECK(::WriteProcessMemory(target, reinterpret_cast<void*>(place), loop, sizeof(loop), nullptr));
            CHECK(::VirtualProtectEx(target, reinterpret_cast<void*>(place), sizeof(loop), PAGE_EXECUTE_READ, &old));
            CHECK(engine.Debugger().StartWatch(Debug::WatchKind::InstructionAccesses, place, 1, watch).Ok());
            const HANDLE thread = ::CreateRemoteThread(target, nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(place), nullptr, 0, nullptr);
            CHECK(thread != nullptr);
            workspace.OpenMemoryViewer(place, true);
            workspace.OpenMemoryViewer(place, false);
            frames.Frames(workspace, 20);
            struct Part
            {
                const char* What;
                const ImGuiWindow* Window;
                std::string First;
                int Different = 0;
            };
            const ImGuiWindow* listing = ImGui::FindWindowByName(InnerWindow("##codearea").c_str());
            CHECK(listing != nullptr);
            Part parts[] = { { "listing", listing }, { "hex view", ImGui::FindWindowByName(InnerWindow("##hexarea").c_str()) }, { "toolbar", listing ? listing->RootWindow : nullptr } };
            for (int i = 0; i <= 1000; ++i)
            {
                frames.Frames(workspace, 1);
                for (Part& part : parts)
                {
                    if (!part.Window)
                        continue;
                    const ImVector<ImDrawVert>& drawn = part.Window->DrawList->VtxBuffer;
                    const std::string picture(reinterpret_cast<const char*>(drawn.Data), static_cast<std::size_t>(drawn.size_in_bytes()));
                    if (i == 0)
                        part.First = picture;
                    part.Different += picture != part.First;
                }
            }
            for (const Part& part : parts)
                CHECK_MSG(!part.First.empty() && part.Different == 0, std::to_string(part.Different) + " of 1000 frames of the " + part.What + " differ while the code is watched");
            Debug::Watch copy;
            CHECK_MSG(engine.Debugger().CopyWatch(watch, copy) && copy.Hits > 100, "the watched instruction ran " + std::to_string(copy.Hits) + " times");
            if (thread)
                ::CloseHandle(thread);
        }

        // The commands for an instruction take its code where a breakpoint stands on it too, not the int3.
        void CommandsOnABreakpoint(Engine& engine, UiFrames& frames, Workspace& workspace, std::uint64_t place)
        {
            const auto code = [&] {
                std::uint8_t now[6]{};
                CHECK(engine.Debugger().ReadAround(*engine.Process(), place, now, sizeof(now)));
                return HexBytes(now);
            };
            const std::string before = code();
            workspace.OpenMemoryViewer(place, false);
            frames.Frames(workspace, 3);
            frames.Press(workspace, InnerWindow("##codearea"), ImGuiKey_N, ImGuiMod_Ctrl | ImGuiMod_Shift);
            CHECK_MSG(code() == "90 90 90 90 90 B8", "NOP at a breakpoint leaves " + code() + " of " + before);
            frames.Press(workspace, InnerWindow("##codearea"), ImGuiKey_N, ImGuiMod_Ctrl | ImGuiMod_Shift);
            CHECK_MSG(code() == before, "Restore at a breakpoint gives " + code() + " instead of " + before);
            frames.Key(workspace, ImGuiKey_Enter, "##codearea");
            frames.Frames(workspace, 2);
            TypeOver(frames, workspace, "nop");
            CHECK_MSG(code() == "90 90 90 90 90 B8", "nop assembled at a breakpoint leaves " + code() + " of " + before);
        }

        // The hex view copies and edits the byte it shows where a breakpoint stands, not the int3.
        void HexViewOnABreakpoint(Engine& engine, UiFrames& frames, Workspace& workspace, std::uint64_t place)
        {
            static std::string copied;
            ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { copied = text; };
            // What is left in the program once the breakpoint is gone; then it is put back.
            const auto left = [&] {
                std::uint8_t now[5]{};
                CHECK(engine.Debugger().RemoveBreakpoint(place).Ok() && engine.Process()->ReadRaw(place, now, sizeof(now)));
                const std::uint8_t code[] = { 0xB8, 0x78, 0x56, 0x34, 0x12 };
                CHECK(engine.Process()->Write(place, code, sizeof(code)).Ok() && engine.Debugger().SetBreakpoint(place, Debug::BreakpointType::Execute, 1, false).Ok());
                return HexBytes(now);
            };
            workspace.OpenMemoryViewer(place, true);
            frames.Frames(workspace, 3);
            const std::string hex = InnerWindow("##hexarea");
            const ImGuiWindow* area = ImGui::FindWindowByName(hex.c_str());
            CHECK(area != nullptr);
            if (!area)
                return;
            ImGui::GetIO().AddMousePosEvent(area->Rect().Min.x + 20.0f, area->Rect().GetCenter().y);   // the addresses: a click there selects nothing
            for (const bool down : { true, false })
            {
                ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down);
                frames.Frames(workspace, 2);
            }
            ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            frames.Press(workspace, hex, ImGuiKey_C, ImGuiMod_Ctrl);
            CHECK_MSG(copied.starts_with("B8 78"), "the bytes copied at a breakpoint are " + copied);
            for (const char* digit : { "9", "0" })
            {
                ImGui::GetIO().AddInputCharactersUTF8(digit);
                frames.Frames(workspace, 2);
            }
            std::string now = left();
            CHECK_MSG(now == "90 78 56 34 12", "90 typed over B8 at a breakpoint leaves " + now);
            workspace.OpenMemoryViewer(place, true);
            frames.Press(workspace, hex, ImGuiKey_5, ImGuiMod_Ctrl);
            frames.Key(workspace, ImGuiKey_Enter, "##hexarea");
            frames.Frames(workspace, 2);
            CHECK_MSG(ImGui::GetIO().WantTextInput, "Enter did not open the value at a breakpoint");
            frames.Key(workspace, ImGuiKey_Enter);
            frames.Frames(workspace, 2);
            now = left();
            CHECK_MSG(now == "B8 78 56 34 12", "a value confirmed without a change at a breakpoint leaves " + now);
            frames.Press(workspace, hex, ImGuiKey_1, ImGuiMod_Ctrl);
            ImGui::GetPlatformIO().Platform_SetClipboardTextFn = nullptr;
        }

        // F5 puts a breakpoint into a debug register, and where all four are in use it asks before the fifth becomes an int3. So does a watch on code,
        // and the dialogs that set one say so.
        void FifthBreakpointAsks(Engine& engine, UiFrames& frames, Workspace& workspace, std::uint64_t place)
        {
            const auto at = [&](int i) { return place + static_cast<std::uint64_t>(i) * 5; };
            const auto kind = [&](int i) {
                for (const Debug::Breakpoint& breakpoint : engine.Debugger().Breakpoints())
                {
                    if (breakpoint.Address == at(i))
                        return std::string(breakpoint.Hardware ? "register" : "int3");
                }
                return std::string("none");
            };
            const auto asks = [&] { return ShowsWindow("Confirm##workspace"); };
            const auto press = [&](int i) {
                workspace.OpenMemoryViewer(at(i), false);
                frames.Frames(workspace, 3);
                frames.Press(workspace, InnerWindow("##codearea"), ImGuiKey_F5, 0);
                frames.Frames(workspace, 2);
            };
            const auto says = [&](const char* dialog) {
                std::string drawn;
                frames.Frames(workspace, 2);
                frames.Frame([&] {
                    ImGui::LogToBuffer();
                    workspace.Draw();
                    drawn = ImGui::GetCurrentContext()->LogBuffer.c_str();
                    ImGui::LogFinish();
                });
                CHECK_MSG(ShowsWindow(dialog), std::string(dialog) + " did not open");
                frames.Press(workspace, InnerWindow(dialog), ImGuiKey_Escape, 0);
                frames.Frames(workspace, 2);
                return drawn.find("debug registers are in use") != std::string::npos;
            };
            for (int i = 0; i < 4; ++i)
            {
                workspace.OpenBreakpointEditor(at(4), Debug::BreakpointType::Execute, 1);
                CHECK_MSG(!says("Breakpoint##edit"), "the editor speaks of an int3 with " + std::to_string(i) + " breakpoints");
                press(i);
                CHECK_MSG(!asks() && kind(i) == "register", "breakpoint " + std::to_string(i + 1) + " of F5: " + kind(i) + (asks() ? ", asks" : ""));
            }
            press(4);
            CHECK_MSG(asks() && kind(4) == "none", "the fifth breakpoint: " + kind(4) + (asks() ? "" : ", does not ask"));
            frames.Activate(workspace, "Confirm##workspace", "Cancel");
            CHECK_MSG(!asks() && kind(4) == "none", "the fifth breakpoint after Cancel: " + kind(4));
            press(4);
            frames.Activate(workspace, "Confirm##workspace", "Use int3");
            CHECK_MSG(!asks() && kind(4) == "int3", "the fifth breakpoint after Use int3: " + kind(4));
            press(4);
            CHECK_MSG(!asks() && kind(4) == "none", "F5 on the int3 leaves " + kind(4) + (asks() ? " and asks" : ""));

            workspace.OpenBreakpointEditor(at(4), Debug::BreakpointType::Execute, 1);
            CHECK_MSG(says("Breakpoint##edit"), "the editor does not say that the fifth breakpoint is an int3");
            workspace.OpenBreakpointEditor(at(0), Debug::BreakpointType::Execute, 1);
            CHECK_MSG(!says("Breakpoint##edit"), "the editor speaks of an int3 for the breakpoint that has a register");
            workspace.OpenTrace(at(4));
            CHECK_MSG(says("Break and trace##start"), "the trace does not say that its breakpoint is an int3");

            workspace.StartWatch(Debug::WatchKind::InstructionAccesses, at(4), 1);
            frames.Frames(workspace, 2);
            std::uint8_t raw = 0;
            CHECK_MSG(asks() && engine.Process()->ReadRaw(at(4), &raw, 1) && raw == 0xB8, std::string("a watch on code with no register left ") + (asks() ? "has its int3 before the answer" : "does not ask"));
            frames.Activate(workspace, "Confirm##workspace", "Use int3");
            CHECK_MSG(engine.Process()->ReadRaw(at(4), &raw, 1) && raw == 0xCC && ShowsWindow("###watch"), "the watch after Use int3 has no int3");
            press(3);
            CHECK_MSG(!asks() && kind(3) == "none", "F5 on a breakpoint in a register leaves " + kind(3) + (asks() ? " and asks" : ""));
            press(3);
            CHECK_MSG(!asks() && kind(3) == "register", "a register that is free again is not taken: " + kind(3) + (asks() ? ", asks" : ""));

            // Who has switched the debug registers off is not asked.
            engine.Options().UseHardwareExecuteBreakpoints = false;
            engine.Debugger().SetPreferHardware(false);
            press(5);
            CHECK_MSG(!asks() && kind(5) == "int3", "with the setting off F5 gives " + kind(5) + (asks() ? " and asks" : ""));
            for (const Debug::Breakpoint& breakpoint : engine.Debugger().Breakpoints())
            {
                if (!breakpoint.WatchId)
                    CHECK(engine.Debugger().RemoveBreakpoint(breakpoint.Address).Ok());
            }
        }

        // It starts with the instruction of the listing also where a breakpoint has put its int3.
        void AssembleBoxOnABreakpoint(const std::filesystem::path& targetPath)
        {
            std::wstring command = L"\"" + targetPath.wstring() + L"\"";
            STARTUPINFOW startup{ sizeof(startup) };
            PROCESS_INFORMATION target{};
            if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &target))
            {
                Skip("the test target could not be started");
                return;
            }
            {
                Settings settings;
                Engine engine(settings);
                const bool registers = settings.UseHardwareExecuteBreakpoints;
                settings.UseHardwareExecuteBreakpoints = false;   // most of these checks are about the int3
                bool opened = false;
                for (int attempt = 0; attempt < 40 && !opened; ++attempt)
                {
                    ::Sleep(100);
                    opened = engine.OpenProcess(MakeProcessId(target.dwProcessId)).Ok();
                }
                std::vector<std::uint8_t> code;
                for (int i = 0; i < 200; ++i)
                    code.insert(code.end(), { 0xB8, 0x78, 0x56, 0x34, 0x12 });
                void* const at = ::VirtualAllocEx(target.hProcess, nullptr, code.size(), MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
                CHECK_MSG(opened && at && ::WriteProcessMemory(target.hProcess, at, code.data(), code.size(), nullptr) && engine.EnsureDebugger().Ok(), "the debugger did not attach to the test target");
                UiFrames frames;
                FakeShell shell;
                Workspace workspace(engine, shell);
                workspace.OpenMemoryViewer(reinterpret_cast<std::uint64_t>(at), false);
                frames.Frames(workspace, 5);
                settings.UseHardwareExecuteBreakpoints = registers;
                engine.Debugger().SetPreferHardware(registers);
                FifthBreakpointAsks(engine, frames, workspace, reinterpret_cast<std::uint64_t>(at) + 600);
                workspace.OpenMemoryViewer(reinterpret_cast<std::uint64_t>(at), false);
                frames.Frames(workspace, 5);
                const ImGuiWindow* area = ImGui::FindWindowByName(InnerWindow("##codearea").c_str());
                CHECK(area != nullptr);
                if (opened && area)
                {
                    for (int i = 0; i < 100; ++i)
                        CHECK(engine.Debugger().SetBreakpoint(reinterpret_cast<std::uint64_t>(at) + i * 5, Debug::BreakpointType::Execute, 1, false).Ok());
                    const std::string box = DoubleClickedLine(frames, workspace, *area);
                    CHECK_MSG(box == "mov eax,12345678", "the Assemble box starts with \"" + box + "\" on a line with a breakpoint");
                    CommandsOnABreakpoint(engine, frames, workspace, reinterpret_cast<std::uint64_t>(at) + 50);
                    HexViewOnABreakpoint(engine, frames, workspace, reinterpret_cast<std::uint64_t>(at) + 100);
                    ViewerIsSteadyOnWatchedCode(engine, frames, workspace, target.hProcess, reinterpret_cast<std::uint64_t>(at) + 0x800);
                }
                engine.Debugger().Detach();
            }
            ::TerminateProcess(target.hProcess, 0);
            ::WaitForSingleObject(target.hProcess, 3000);
            ::CloseHandle(target.hThread);
            ::CloseHandle(target.hProcess);
        }

        // The hex view with cells of several bytes marks the cell that holds the selected byte, and Enter edits that cell.
        void HexViewEditsTheMarkedCell()
        {
            alignas(16) static std::int32_t values[8] = {};
            values[0] = 100;
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenMemoryViewer(reinterpret_cast<std::uintptr_t>(&values[0]) + 1, true);
            frames.Frames(workspace, 5);
            frames.Press(workspace, InnerWindow("##hexarea"), ImGuiKey_6, ImGuiMod_Ctrl);
            frames.Key(workspace, ImGuiKey_Enter, "##hexarea");
            frames.Frames(workspace, 2);
            TypeOver(frames, workspace, "7");
            CHECK_MSG(values[0] == 7 && values[1] == 0, "7 typed into the marked cell of 4 bytes, which held 100: it holds " + std::to_string(values[0]) + " and the next one " + std::to_string(values[1]));
        }

        // What takes a whole value starts at the marked cell too, not at the selected byte in the middle of it.
        void HexViewCommandsOfTheMarkedCell()
        {
            alignas(16) static std::uint64_t values[4] = {};
            values[0] = reinterpret_cast<std::uintptr_t>(&values[2]);
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenMemoryViewer(reinterpret_cast<std::uintptr_t>(&values[0]) + 3, true);
            frames.Frames(workspace, 5);
            frames.Press(workspace, InnerWindow("##hexarea"), ImGuiKey_7, ImGuiMod_Ctrl);
            frames.Press(workspace, InnerWindow("##hexarea"), ImGuiKey_KeypadAdd, ImGuiMod_Ctrl);
            CHECK_EQ(engine.Table().Roots().size(), 1u);
            for (const auto& record : engine.Table().Roots())
            {
                engine.ResolveRecord(*record);
                CHECK_MSG(record->ResolvedAddress == reinterpret_cast<std::uintptr_t>(&values[0]), "the marked cell at " + Hex(reinterpret_cast<std::uintptr_t>(&values[0])) + " was added to the list as " + Hex(record->ResolvedAddress));
            }
            frames.Press(workspace, InnerWindow("##hexarea"), ImGuiKey_D, ImGuiMod_Ctrl);
            frames.Frames(workspace, 3);
            std::string shown;
            frames.Frame([&] {
                ImGui::LogToBuffer();
                workspace.Draw();
                shown = ImGui::GetCurrentContext()->LogBuffer.c_str();
                ImGui::LogFinish();
            });
            const std::string inside = Hex(reinterpret_cast<std::uintptr_t>(&values[0]) + 3);
            CHECK_MSG(shown.find("Structure Dissect") != std::string::npos && shown.find(inside) == std::string::npos, "Structure Dissect on the marked cell at " + Hex(reinterpret_cast<std::uintptr_t>(&values[0])) + " starts at " + inside);
            frames.Key(workspace, ImGuiKey_Space, "##hexarea");
            frames.Frames(workspace, 1);
            CHECK_MSG(engine.SelectedHexAddress == values[0], "Follow Pointer on the marked cell, which holds " + Hex(values[0]) + ", went to " + Hex(engine.SelectedHexAddress));
        }

        // Enter with no byte selected edits the first cell shown.
        void HexViewEditWithoutASelection()
        {
            alignas(16) static std::int32_t values[8] = {};
            values[0] = 100;
            Settings settings;
            settings.MemoryHexView = true;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenMemoryViewer(reinterpret_cast<std::uintptr_t>(&values[0]), false);
            frames.Frames(workspace, 5);
            CHECK(frames.Activate(workspace, "##hexarea", "##hex"));
            frames.Press(workspace, InnerWindow("##hexarea"), ImGuiKey_6, ImGuiMod_Ctrl);
            CHECK_EQ(engine.SelectedHexAddress, 0ull);
            frames.Key(workspace, ImGuiKey_Enter, "##hexarea");
            frames.Frames(workspace, 2);
            TypeOver(frames, workspace, "7");
            CHECK_MSG(values[0] == 7, "7 typed after Enter in a hex view with no byte selected: the first cell holds " + std::to_string(values[0]));
        }

        // Without a selected byte, the keys of the hex view count from the first byte shown.
        void HexViewKeysWithoutASelection()
        {
            alignas(0x1000) static std::uint8_t page[0x1000] = {};
            const std::uint64_t base = reinterpret_cast<std::uintptr_t>(&page[0]) + 0x800;
            const std::pair<ImGuiKey, std::int64_t> steps[] = { { ImGuiKey_DownArrow, 0x10 }, { ImGuiKey_UpArrow, -0x10 }, { ImGuiKey_RightArrow, 1 }, { ImGuiKey_LeftArrow, -1 },
                { ImGuiKey_PageDown, 0x80 }, { ImGuiKey_PageUp, -0x80 } };
            for (const auto& [key, step] : steps)
            {
                Settings settings;
                settings.MemoryHexView = true;
                Engine engine(settings);
                CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
                UiFrames frames;
                FakeShell shell;
                Workspace workspace(engine, shell);
                workspace.OpenMemoryViewer(base, false);
                frames.Frames(workspace, 5);
                CHECK(frames.Activate(workspace, "##hexarea", "##hex"));
                CHECK_EQ(engine.SelectedHexAddress, 0ull);
                frames.Key(workspace, key, "##hexarea");
                frames.Frames(workspace, 1);
                CHECK_MSG(engine.SelectedHexAddress == base + static_cast<std::uint64_t>(step),
                    std::string(ImGui::GetKeyName(key)) + " in a hex view that starts at " + Hex(base) + " with no byte selected went to " + Hex(engine.SelectedHexAddress));
            }
        }

        // Ctrl+C in the hex view shortly before unreadable memory copies the bytes that are there.
        void HexViewCopiesUpToUnreadableMemory()
        {
            auto* memory = static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, 0x2000, MEM_RESERVE, PAGE_NOACCESS));
            CHECK(memory && ::VirtualAlloc(memory, 0x1000, MEM_COMMIT, PAGE_READWRITE));
            if (!memory)
                return;
            for (int i = 0; i < 0x20; ++i)
                memory[0xFE0 + i] = static_cast<std::uint8_t>(i);
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UiFrames frames;
            static std::string clipboard;
            ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { clipboard = text ? text : ""; };
            FakeShell shell;
            {
                Workspace workspace(engine, shell);
                const auto copied = [&](std::uint64_t address) {
                    clipboard = "nothing";
                    workspace.OpenMemoryViewer(address, true);
                    frames.Frames(workspace, 5);
                    frames.Press(workspace, InnerWindow("##hexarea"), ImGuiKey_C, ImGuiMod_Ctrl);
                    return clipboard;
                };
                const std::uint64_t end = reinterpret_cast<std::uintptr_t>(memory) + 0x1000;
                CHECK_EQ(copied(end - 16), "10 11 12 13 14 15 16 17 18 19 1A 1B 1C 1D 1E 1F");
                const std::string last = copied(end - 3);
                CHECK_MSG(last == "1D 1E 1F", "Ctrl+C on the third byte before unreadable memory copied " + last);
                CHECK_EQ(copied(end), "nothing");
                const auto array = [&](std::uint64_t address) {
                    clipboard = "nothing";
                    workspace.OpenMemoryViewer(address, true);
                    frames.Frames(workspace, 5);
                    frames.Frame([&] {
                        ImGuiWindow* hex = ImGui::FindWindowByName(InnerWindow("##hexarea").c_str());
                        ImGui::FocusWindow(hex);
                        ImGui::OpenPopupEx(ImHashStr("##hexmenu", 0, hex->ID));
                        workspace.Draw();
                    });
                    frames.Frames(workspace, 2);
                    CHECK(frames.Activate(workspace, "##Popup_", ICON_FA_COPY "  Copy"));
                    CHECK(frames.Activate(workspace, "##Menu_", "16 Bytes as a C Array"));
                    return clipboard;
                };
                CHECK_EQ(array(end - 16), "{ 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F }");
                const std::string lastArray = array(end - 3);
                CHECK_MSG(lastArray == "{ 0x1D, 0x1E, 0x1F }", "16 Bytes as a C Array on the third byte before unreadable memory copied " + lastArray);
                CHECK_EQ(array(end), "nothing");
            }
            ImGui::GetPlatformIO().Platform_SetClipboardTextFn = nullptr;
            ::VirtualFree(memory, 0, MEM_RELEASE);
        }

        // #6: the plain copy edited in the scan results and in Structure Dissect moves the hidden value along.
        void HoneypotEdits()
        {
            const std::filesystem::path path = TestFolder() / "honeypot.CT";
            {
                std::ofstream file(path, std::ios::binary | std::ios::trunc);
                file << "<CheatTable><Structures StructVersion=\"2\"><Structure Name=\"Player\"><Elements>"
                        "<Element Offset=\"12\" Vartype=\"4 Bytes\" Bytesize=\"4\" Description=\"fakeValue\" DisplayMethod=\"unsigned integer\"/>"
                        "</Elements></Structure></Structures></CheatTable>";
            }
            Settings settings;
            settings.StructureRtti = false;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            CHECK(engine.LoadTable(path, false).Ok());
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            g_obscured = static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
            CHECK(g_obscured != nullptr);
            if (!g_obscured)
                return;
            const std::uint64_t base = reinterpret_cast<std::uintptr_t>(g_obscured);

            ResetObscured();
            Scan::ScanOptions options;
            options.Value = "1234";
            options.Start = base;
            options.Stop = base + 0x1000;
            options.Type = Scan::ValueType::FourBytes;
            options.Alignment = 4;
            options.Writable = Scan::Tristate::Any;
            CHECK(engine.Scanner().Start(engine.Process(), options, true).Ok());
            for (int i = 0; i < 300 && !engine.Scanner().Poll(); ++i)
                ::Sleep(5);
            CHECK_EQ(engine.Scanner().Count(), 1ull);
            frames.Frames(workspace, 5);
            // ∑ the row's ID: "##row" under its number in the table "##found" of the card "##results"; the table scrolls in a child
            //   window of its own
            ImGuiWindow* found = nullptr;
            ImGuiID table = 0;
            for (ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
            {
                if (candidate->WasActive && candidate->ParentWindow && std::string(candidate->Name).find("/##found_") != std::string::npos)
                {
                    found = candidate;
                    table = ImHashStr("##found", 0, candidate->ParentWindow->ID);
                }
            }
            CHECK_MSG(found != nullptr, "no results table");
            if (!found)
                return;
            const int row = 0;
            frames.Frame([&] {
                ImGui::FocusWindow(found);
                ImGui::ActivateItemByID(ImHashStr("##row", 0, ImHashData(&row, sizeof(row), table)));
                workspace.Draw();
            });
            frames.Frames(workspace, 2);
            // each answer, for each place that edits: nothing is written before it
            const auto answered = [&](const char* where, const char* answer, const std::function<void()>& edit, std::uint32_t copy, std::uint32_t value)
                {
                    ResetObscured();
                    edit();
                    frames.Frames(workspace, 2);
                    const auto asked = ObscuredCopyAndValue();
                    const std::string label = std::string("#6 ") + where + ", " + answer + ": ";
                    CHECK_MSG(asked.first == 1234 && asked.second == 1234, label + "written before the answer, the copy is " + std::to_string(asked.first) + ", the value is " + std::to_string(asked.second));
                    CHECK_MSG(frames.Activate(workspace, "Confirm##workspace", answer), label + "no question");
                    frames.Frames(workspace, 3);
                    const auto after = ObscuredCopyAndValue();
                    CHECK_MSG(after.first == copy && after.second == value, label + "the copy is " + std::to_string(after.first) + ", the value is " + std::to_string(after.second));
                };
            const auto inResults = [&] {
                frames.Press(workspace, found->Name, ImGuiKey_E, ImGuiMod_Ctrl);
                frames.Frames(workspace, 3);
                TypeOver(frames, workspace, "5000");
            };
            answered("scan results", "Cancel", inResults, 1234, 1234);
            answered("scan results", "Only This Value", inResults, 5000, 1234);
            answered("scan results", "Write Both", inResults, 5000, 5000);

            // the address list: a new value, and freezing the one it has
            engine.Scanner().Reset();
            Table::MemoryRecord& record = engine.Table().AddValue("Gold", Hex(base + 12), Scan::ValueType::FourBytes);
            engine.RefreshValues(true);
            frames.Frames(workspace, 3);
            engine.Table().Select(record.Id, false);
            const auto inTable = [&] {
                frames.Key(workspace, ImGuiKey_Enter, "##addresslist");
                frames.Frames(workspace, 3);
                TypeOver(frames, workspace, "7000");
            };
            answered("address list", "Cancel", inTable, 1234, 1234);
            answered("address list", "Only This Value", inTable, 7000, 1234);
            CHECK_EQ(record.ObscuredAt, 0ull);
            const auto freeze = [&] {
                frames.Key(workspace, ImGuiKey_Space, "##addresslist");
                frames.Frames(workspace, 3);
            };
            answered("freezing", "Cancel", freeze, 1234, 1234);
            CHECK(!record.Active);
            answered("freezing", "Write Both", freeze, 1234, 1234);
            for (int i = 0; i < 50 && !record.Active; ++i)
            {
                engine.Tick();
                ::Sleep(2);
            }
            CHECK_MSG(record.Active && record.ObscuredAt == base + 12, "freezing after Write Both did not remember the answer");
            engine.RequestActive(record, false);
            // answered once for this record: the next value is written without another question
            ResetObscured();
            inTable();
            const auto again = ObscuredCopyAndValue();
            CHECK_MSG(again.first == 7000 && again.second == 7000, "#6 address list, answered before: the copy is " + std::to_string(again.first) + ", the value is " + std::to_string(again.second));

            // Enter presses the button the keyboard is on
            record.ObscuredAt = 0;
            ResetObscured();
            inTable();
            frames.Frame([&] {
                if (ImGuiWindow* window = ImGui::FindWindowByName("Confirm##workspace"))
                {
                    ImGui::FocusWindow(window);
                    ImGui::SetNavID(ImHashStr("Only This Value", 0, window->ID), ImGuiNavLayer_Main, 0, ImRect());
                }
                workspace.Draw();
            });
            frames.Frames(workspace, 2);
            frames.Key(workspace, ImGuiKey_Enter);
            frames.Frames(workspace, 3);
            const auto entered = ObscuredCopyAndValue();
            CHECK_MSG(entered.first == 7000 && entered.second == 1234, "Enter on Only This Value: the copy is " + std::to_string(entered.first) + ", the value is " + std::to_string(entered.second));
            for (int i = 0; i < 3 && ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup); ++i)
                frames.Key(workspace, ImGuiKey_Escape);

            // undoing a value change asks as well
            const auto undo = [&] {
                std::string list;
                for (const ImGuiWindow* candidate : ImGui::GetCurrentContext()->Windows)
                {
                    if (list.empty() && candidate->WasActive && std::string(candidate->Name).find("##addresslist") != std::string::npos)
                        list = candidate->Name;
                }
                frames.Press(workspace, list, ImGuiKey_Z, ImGuiMod_Ctrl);
                frames.Frames(workspace, 3);
            };
            ResetObscured();
            engine.RefreshValues(true);
            inTable();
            CHECK(frames.Activate(workspace, "Confirm##workspace", "Only This Value"));
            frames.Frames(workspace, 3);
            answered("undo", "Cancel", undo, 1234, 1234);

            // the place changes while the question is open: Write Both writes nothing rather than the copy alone
            ResetObscured();
            inTable();
            g_obscured[4] ^= 1;
            CHECK(frames.Activate(workspace, "Confirm##workspace", "Write Both"));
            frames.Frames(workspace, 3);
            CHECK_MSG(ObscuredCopyAndValue().first == 1234, "Write Both wrote the copy alone in the address list");
            record.ObscuredAt = 0;

            // records below the edited or switched one
            const std::filesystem::path nested = TestFolder() / "honeypot-nested.CT";
            {
                std::ofstream file(nested, std::ios::binary | std::ios::trunc);
                const std::string child = "<CheatEntries><CheatEntry><ID>2</ID><Description>\"Gold\"</Description><VariableType>4 Bytes</VariableType><Address>" + Hex(base + 12) + "</Address></CheatEntry></CheatEntries>";
                file << "<CheatTable><CheatEntries><CheatEntry><ID>1</ID><Description>\"Parent\"</Description><Options moRecursiveSetValue=\"1\" moActivateChildrenAsWell=\"1\"/>"
                        "<VariableType>4 Bytes</VariableType><Address>" << Hex(base + 0x100) << "</Address>" << child << "</CheatEntry></CheatEntries></CheatTable>";
            }
            CHECK(engine.LoadTable(nested, false).Ok());
            engine.RefreshValues(true);
            frames.Frames(workspace, 3);
            engine.Table().Select(1, false);
            answered("a value set for the records below too", "Cancel", inTable, 1234, 1234);
            answered("a value set for the records below too", "Write Both", inTable, 7000, 7000);
            if (Table::MemoryRecord* below = engine.Table().FindById(2))
                below->ObscuredAt = 0;
            answered("freezing the records below too", "Cancel", freeze, 1234, 1234);
            CHECK(engine.LoadTable(path, false).Ok());
            Table::MemoryRecord& again2 = engine.Table().AddValue("Gold", Hex(base + 12), Scan::ValueType::FourBytes);
            engine.RefreshValues(true);
            frames.Frames(workspace, 3);
            engine.Table().Select(again2.Id, false);

            // the table changes while the question is open: nothing is written
            ResetObscured();
            inTable();
            const std::filesystem::path same = TestFolder() / "honeypot-same-id.CT";
            {
                std::ofstream file(same, std::ios::binary | std::ios::trunc);
                file << "<CheatTable><CheatEntries><CheatEntry><ID>" << again2.Id << "</ID><Description>\"Other\"</Description><VariableType>4 Bytes</VariableType><Address>" << Hex(base + 12)
                     << "</Address></CheatEntry></CheatEntries></CheatTable>";
            }
            const int id = again2.Id;
            CHECK(engine.LoadTable(same, false).Ok());
            CHECK(engine.Table().FindById(id) != nullptr);
            CHECK(frames.Activate(workspace, "Confirm##workspace", "Write Both"));
            frames.Frames(workspace, 2);
            CHECK_MSG(ObscuredCopyAndValue().first == 1234 && ObscuredCopyAndValue().second == 1234, "the answer wrote although another table was loaded");
            CHECK(engine.LoadTable(path, false).Ok());

            workspace.OpenStructure(base, "Player");
            frames.Frames(workspace, 5);
            const auto inDissect = [&] {
                frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
                frames.Frames(workspace, 2);
                frames.Key(workspace, ImGuiKey_Enter, "Structure Dissect");
                frames.Frames(workspace, 3);
                TypeOver(frames, workspace, "6000");
            };
            answered("Structure Dissect", "Cancel", inDissect, 1234, 1234);
            answered("Structure Dissect", "Only This Value", inDissect, 6000, 1234);
            answered("Structure Dissect", "Write Both", inDissect, 6000, 6000);
            ResetObscured();
            inDissect();
            g_obscured[4] ^= 1;
            CHECK(frames.Activate(workspace, "Confirm##workspace", "Write Both"));
            frames.Frames(workspace, 3);
            CHECK_MSG(ObscuredCopyAndValue().first == 1234, "Write Both wrote the copy alone in Structure Dissect");

            // the same field shown as single bits
            Table::StructDefinition* player = engine.Structures().Find("Player");
            CHECK(player && !player->Fields.empty());
            if (!player || player->Fields.empty())
                return;
            player->Fields.front().Display = Table::FieldDisplay::Binary;
            const auto inBits = [&] {
                frames.Key(workspace, ImGuiKey_Home, "Structure Dissect");
                frames.Frames(workspace, 2);
                frames.Key(workspace, ImGuiKey_Enter, "Structure Dissect");
                frames.Frames(workspace, 3);
                TypeOver(frames, workspace, "1011");
            };
            answered("bits in Structure Dissect", "Write Both", inBits, 11, 11);
            player->Fields.front().Display = Table::FieldDisplay::Unsigned;

            // a value that is no such copy is written at once
            ResetObscured();
            g_obscured[16] = 0;
            inDissect();
            CHECK_MSG(ObscuredCopyAndValue().first == 6000 && !ImGui::IsPopupOpen("Confirm##workspace", ImGuiPopupFlags_AnyPopupId), "an ordinary value was not written at once");
            engine.NewTable();
            ::VirtualFree(g_obscured, 0, MEM_RELEASE);
        }

        // Quitting resumes a paused process before the debugger leaves it: the in-process debugger's detach waits for its
        // thread in the game, and scripts turn off with threads in it, neither of which runs while the game is paused.
        void QuitResumesPausedProcess(const std::filesystem::path& targetPath)
        {
            std::wstring command = L"\"" + targetPath.wstring() + L"\"";
            STARTUPINFOW startup{ sizeof(startup) };
            PROCESS_INFORMATION target{};
            if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &target))
            {
                Skip("the test target could not be started");
                return;
            }
            for (const bool withScript : { false, true })
            {
                Settings settings;
                settings.UseInProcessDebugger = true;
                settings.ActiveScriptsOnQuit = QuitPolicy::Disable;
                Engine engine(settings);
                UiFrames frames;
                FakeShell shell;
                Workspace workspace(engine, shell);
                bool opened = false;
                for (int attempt = 0; attempt < 40 && !opened; ++attempt)
                {
                    ::Sleep(100);
                    opened = engine.OpenProcess(MakeProcessId(target.dwProcessId)).Ok();
                }
                CHECK_MSG(opened && engine.EnsureDebugger().Ok(), "the in-process debugger did not attach to the test target");
                if (withScript)
                {
                    engine.Table().AddScript("Quit", "[ENABLE]\n[DISABLE]\n").Active = true;
                    engine.Table().SetClean();
                }
                CHECK(engine.SetPaused(true).Ok());
                frames.Frames(workspace, 2);
                const auto start = std::chrono::steady_clock::now();
                workspace.RequestQuit();
                const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                CHECK_MSG(shell.Closes == 1 && !engine.Paused() && seconds < 3.0,
                    Format("quitting%s left the process paused while the debugger detached (%.1f s, %d closes)", withScript ? " with an active script" : "", seconds, shell.Closes));
            }
            ::TerminateProcess(target.hProcess, 0);
            ::WaitForSingleObject(target.hProcess, 3000);
            ::CloseHandle(target.hProcess);
            ::CloseHandle(target.hThread);
        }

        // The registers of a row are below the list of a watch and of a trace, with a splitter in between.
        // Both lists name the code that is there, not the int3 a watch or the trace itself has put on it.
        void RegisterSplitters(const std::filesystem::path& targetPath)
        {
            std::wstring command = L"\"" + targetPath.wstring() + L"\"";
            STARTUPINFOW startup{ sizeof(startup) };
            PROCESS_INFORMATION target{};
            if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &target))
            {
                Skip("the test target could not be started");
                return;
            }
            {
                Settings settings;
                settings.UseHardwareExecuteBreakpoints = false;   // the lists must not show the int3
                Engine engine(settings);
                UiFrames frames;
                FakeShell shell;
                Workspace workspace(engine, shell);
                bool opened = false;
                for (int attempt = 0; attempt < 40 && !opened; ++attempt)
                {
                    ::Sleep(100);
                    opened = engine.OpenProcess(MakeProcessId(target.dwProcessId)).Ok();
                }
                const std::uint8_t read[] = { 0x8B, 0x01, 0xC3 }; // mov eax,[rcx] / ret
                const std::uint64_t watched = opened ? engine.Process()->Allocate(0x1000, PAGE_EXECUTE_READWRITE).ValueOr(0) : 0;
                const std::uint8_t call[] = { 0x90, 0xE8, 0, 0, 0, 0, 0x59, 0xC3 }; // nop / call next / next: pop rcx / ret
                const std::uint64_t traced = watched + 0x100;
                const std::uint64_t data = watched + 0x200;
                CHECK(watched && engine.Process()->Write(watched, read, sizeof(read)).Ok() && engine.Process()->Write(traced, call, sizeof(call)).Ok());
                // Runs the code and clicks the first row it leaves in the list.
                const auto select = [&](const char* window, const char* table, std::uint64_t code, const char* registers)
                    {
                        for (int i = 0; i < 50 && watched && !ShownPane(registers); ++i)
                        {
                            CHECK(engine.Process()->CreateThread(code, data, false).Ok());
                            ::Sleep(100);
                            const ImGuiWindow* shown = ImGui::FindWindowByName(window);
                            const ImGuiTable* rows = shown ? ImGui::TableFindByID(ImHashStr(table, 0, shown->ID)) : nullptr;
                            if (rows)
                                ImGui::GetIO().AddMousePosEvent(rows->Columns[1].WorkMinX + 20.0f, rows->OuterRect.Min.y + 1.5f * (rows->RowPosY2 - rows->RowPosY1));
                            frames.Frames(workspace, 2);
                            for (const bool down : { true, false })
                            {
                                ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down);
                                frames.Frames(workspace, 1);
                            }
                            frames.Frames(workspace, 30); // not a double click with the next one
                        }
                    };
                workspace.StartWatch(Debug::WatchKind::InstructionAccesses, watched, 1);
                frames.Frames(workspace, 3);
                select("###watch1", "##entries", watched, "/##details_");
                BarBetween(frames, workspace, "###watch1: ", "/##entries_", "/##details_");

                workspace.StartWatch(Debug::WatchKind::Accesses, data, 4);
                frames.Frames(workspace, 3);
                select("###watch2", "##entries", watched, "###watch2/##details_");
                frames.Key(workspace, ImGuiKey_Enter);
                std::string added;
                engine.Table().ForEach([&](Table::MemoryRecord& record) { added += record.Description; });
                CHECK_MSG(added == "mov eax,[rcx]", "the watch adds \"" + added + "\" for mov eax,[rcx], which another watch has a breakpoint on");

                Debug::BreakAction count;
                count.Break = false;
                CHECK(engine.Debugger().SetBreakpoint(traced + 1, Debug::BreakpointType::Execute, 1, false, count).Ok());
                workspace.OpenTrace(traced);
                frames.Frames(workspace, 3);
                // Tab reaches the dialog's fields, then its Trace button, which Space presses
                for (int tab = 0; tab < 12 && !ShownPane("###trace1"); ++tab)
                {
                    frames.Key(workspace, ImGuiKey_Tab);
                    frames.Key(workspace, ImGuiKey_Space);
                }
                select("###trace1", "##trace", traced, "/##tracedetail_");
                BarBetween(frames, workspace, "###trace1: ", "/##trace_", "/##tracedetail_");
                for (int i = 0; i < 250 && engine.Tracer().Steps().size() < 3; ++i)
                    ::Sleep(20);
                std::string text;
                frames.Frame([&] {
                    ImGui::LogToBuffer();
                    workspace.Draw();
                    text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                    ImGui::LogFinish();
                });
                text = text.substr(std::min(text.size(), text.find("| Address | Instruction |")));
                CHECK_MSG(text.find("pop rcx") != std::string::npos && text.find("int3") == std::string::npos, "the trace of nop, call, pop rcx and ret shows:\n" + text);
                const std::vector<Debug::TraceStep> steps = engine.Tracer().Steps();
                CHECK_MSG(steps.size() > 1 && steps[1].Kind == Disasm::Flow::Call, "the trace does not know the call with a breakpoint on it as one");
            }
            ::TerminateProcess(target.hProcess, 0);
            ::WaitForSingleObject(target.hProcess, 3000);
            ::CloseHandle(target.hProcess);
            ::CloseHandle(target.hThread);
        }

        // Several rows of a watch can be selected, and the button, the menu and Enter add all of them to the address list.
        void WatchWindowSelectsSeveral(const std::filesystem::path& targetPath)
        {
            std::wstring command = L"\"" + targetPath.wstring() + L"\"";
            STARTUPINFOW startup{ sizeof(startup) };
            PROCESS_INFORMATION target{};
            if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &target))
            {
                Skip("the test target could not be started");
                return;
            }
            {
                Settings settings;
                Engine engine(settings);
                UiFrames frames;
                FakeShell shell;
                Workspace workspace(engine, shell);
                bool opened = false;
                for (int attempt = 0; attempt < 40 && !opened; ++attempt)
                {
                    ::Sleep(100);
                    opened = engine.OpenProcess(MakeProcessId(target.dwProcessId)).Ok();
                }
                // mov edx,5 / next: mov eax,[rcx] / or eax,[rcx] / add rcx,10 / dec edx / jnz next / ret
                const std::uint8_t loop[] = { 0xBA, 5, 0, 0, 0, 0x8B, 0x01, 0x0B, 0x01, 0x48, 0x83, 0xC1, 0x10, 0xFF, 0xCA, 0x75, 0xF4, 0xC3 };
                const std::uint64_t code = opened ? engine.Process()->Allocate(0x1000, PAGE_EXECUTE_READWRITE).ValueOr(0) : 0;
                const std::uint64_t data = code + 0x100;
                CHECK(code && engine.Process()->Write(code, loop, sizeof(loop)).Ok());
                Debug::Watch watch;
                const auto record = [&](Debug::WatchKind kind, std::uint64_t address, int id, std::size_t expected)
                    {
                        workspace.StartWatch(kind, address, kind == Debug::WatchKind::InstructionAccesses ? 1 : 4);
                        CHECK(code && engine.Process()->CreateThread(code, data, false).Ok());
                        for (int i = 0; i < 250 && (watch.Id != id || watch.Entries.size() < expected); ++i)
                        {
                            ::Sleep(20);
                            frames.Frames(workspace, 1);
                            engine.Debugger().CopyWatch(id, watch);
                        }
                        CHECK_MSG(watch.Id == id && watch.Entries.size() == expected, Format("watch %d recorded %zu entries", id, watch.Entries.size()));
                    };
                // Runs the loop over that many addresses again while the first watch is on.
                const auto hitAgain = [&](std::uint8_t passes)
                    {
                        const std::uint64_t before = engine.Debugger().CopyWatch(1, watch) ? watch.Hits : 0;
                        CHECK(engine.Process()->Write(code + 1, &passes, 1).Ok() && engine.Process()->CreateThread(code, data, false).Ok());
                        for (int i = 0; i < 250 && watch.Hits < before + passes; ++i)
                        {
                            ::Sleep(20);
                            engine.Debugger().CopyWatch(1, watch);
                        }
                        CHECK_MSG(watch.Hits == before + passes, Format("%llu hits after %llu", watch.Hits, before));
                    };

                const auto click = [&](int row, ImGuiKey held = ImGuiKey_None, ImGuiMouseButton button = ImGuiMouseButton_Left, const char* id = "###watch1", int last = 4, const std::function<void()>& whileDown = {})
                    {
                        ImGuiWindow* window = ImGui::FindWindowByName(id);
                        const ImGuiTable* table = window ? ImGui::TableFindByID(window->GetID("##entries")) : nullptr;
                        CHECK_MSG(table, "no table in the watch window");
                        if (!table)
                            return;
                        ImGuiIO& io = ImGui::GetIO();
                        // RowPosY1 and RowPosY2 are those of the last row
                        io.AddMousePosEvent(table->Columns[1].WorkMinX + 20.0f, (table->RowPosY1 + table->RowPosY2) * 0.5f - static_cast<float>(last - row) * (table->RowPosY2 - table->RowPosY1));
                        if (held != ImGuiKey_None)
                            io.AddKeyEvent(held, true);
                        frames.Frames(workspace, 2);
                        for (const bool down : { true, false })
                        {
                            io.AddMouseButtonEvent(button, down);
                            frames.Frames(workspace, 1);
                            if (down && whileDown)
                                whileDown();
                        }
                        if (held != ImGuiKey_None)
                            io.AddKeyEvent(held, false);
                        frames.Frames(workspace, 2);
                    };
                const auto added = [&]
                    {
                        std::string text;
                        engine.Table().ForEach([&](Table::MemoryRecord& record) { text += record.Address + " " + Scan::TypeName(record.Type) + " " + record.Description + "\n"; });
                        engine.Table().Clear();
                        return text;
                    };
                const auto rows = [&](std::initializer_list<int> shown, const char* after)
                    {
                        std::string text;
                        for (int row : shown)
                            text += Hex(data + static_cast<std::uint64_t>(row) * 0x10) + after;
                        return text;
                    };
                const auto same = [](const std::string& actual, const std::string& expected) { CHECK_MSG(actual == expected, "got:\n" + actual + "expected:\n" + expected); };
                const auto selectAll = [&]
                    {
                        ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
                        frames.Key(workspace, ImGuiKey_A);
                        ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
                        frames.Frames(workspace, 2);
                    };
                const char* const addSelected = ICON_FA_PLUS "  Add Selected to the Address List";
                record(Debug::WatchKind::InstructionAccesses, code + 5, 1, 5);
                ImGui::SetWindowFocus("###watch1");
                frames.Frames(workspace, 2);
                click(0);
                click(2, ImGuiMod_Ctrl);
                click(0, ImGuiKey_None, ImGuiMouseButton_Left, "###watch1", 4, [&] { hitAgain(5); }); // the count of the row changes under the mouse
                frames.Key(workspace, ImGuiKey_Enter);
                same(added(), rows({ 0 }, " 4 Bytes No description\n"));

                // Shift+Click after Clear the List: the row clicked before is gone, and rows that come later are not selected
                click(4);
                frames.Activate(workspace, "###watch1", ICON_FA_PLUS "  Add Selected"); // the button takes the focus from the list, so ImGui keeps the row as the start of the range
                engine.Table().Clear();
                frames.Frame([&] {
                    ImGui::ActivateItemByID(ImHashStr("Watch", 0, ImHashStr("##MenuBar", 0, ImGui::FindWindowByName("###watch1")->ID)));
                    workspace.Draw();
                });
                frames.Frames(workspace, 2);
                CHECK_MSG(frames.Activate(workspace, "##Menu_", ICON_FA_ERASER "  Clear the List"), "the Watch menu did not open");
                hitAgain(2);
                frames.Frames(workspace, 2);
                click(1, ImGuiMod_Shift, ImGuiMouseButton_Left, "###watch1", 1);
                hitAgain(5);
                frames.Frames(workspace, 2);
                frames.Key(workspace, ImGuiKey_Enter);
                same(added(), rows({ 1 }, " 4 Bytes No description\n"));

                // Rows taken off the list stay away while the instruction goes on, until the list is cleared
                const auto listed = [&]
                    {
                        engine.Table().Clear();
                        selectAll();
                        frames.Key(workspace, ImGuiKey_Enter);
                        return added();
                    };
                const auto pick = [&](int row, int last, ImGuiKey held = ImGuiKey_None, ImGuiMouseButton button = ImGuiMouseButton_Left)
                    {
                        frames.Frames(workspace, 30); // not a double click with the one before
                        click(row, held, button, "###watch1", last);
                    };
                pick(1, 4);
                pick(3, 4, ImGuiMod_Ctrl);
                frames.Key(workspace, ImGuiKey_Delete);
                hitAgain(5);
                frames.Frames(workspace, 2);
                pick(0, 2);
                same(listed(), rows({ 0, 2, 4 }, " 4 Bytes No description\n"));
                pick(1, 2); // listed left every row selected
                pick(1, 2, ImGuiKey_None, ImGuiMouseButton_Right);
                CHECK_MSG(frames.Activate(workspace, "##Popup_", ICON_FA_TRASH "  Remove Selected from the List"), "the menu of a row removes nothing");
                hitAgain(5);
                frames.Frames(workspace, 2);
                pick(0, 1);
                same(listed(), rows({ 0, 4 }, " 4 Bytes No description\n"));
                pick(0, 1);
                selectAll();
                frames.Key(workspace, ImGuiKey_Delete);
                frames.Frames(workspace, 2);
                frames.Frame([&] {
                    ImGui::ActivateItemByID(ImHashStr("Watch", 0, ImHashStr("##MenuBar", 0, ImGui::FindWindowByName("###watch1")->ID)));
                    workspace.Draw();
                });
                frames.Frames(workspace, 2);
                CHECK_MSG(frames.Activate(workspace, "##Menu_", ICON_FA_ERASER "  Clear the List"), "a list with every row removed cannot be cleared");
                hitAgain(5);
                frames.Frames(workspace, 2);
                pick(0, 4);
                same(listed(), rows({ 0, 1, 2, 3, 4 }, " 4 Bytes No description\n"));

                frames.Frames(workspace, 30);

                // Enter on a button that the keyboard is on presses it
                frames.Frame([&] {
                    ImGuiWindow* window = ImGui::FindWindowByName("###watch1");
                    ImGui::FocusWindow(window);
                    ImGui::SetNavID(window->GetID(ICON_FA_STOP "  Stop"), ImGuiNavLayer_Main, window->NavRootFocusScopeId, ImRect());
                    ImGui::SetNavCursorVisible(true);
                    workspace.Draw();
                });
                frames.Key(workspace, ImGuiKey_Enter);
                CHECK_MSG(engine.Debugger().CopyWatch(1, watch) && !watch.Running, "Enter on the Stop button did not stop the watch");
                engine.Debugger().StopWatch(1); // its breakpoint would lie on one of the two instructions of the second watch
                engine.Table().Clear();

                click(0);
                click(2, ImGuiMod_Ctrl);
                click(4, ImGuiMod_Ctrl);
                click(2, ImGuiMod_Ctrl);
                frames.Key(workspace, ImGuiKey_Enter);
                same(added(), rows({ 0, 4 }, " 4 Bytes No description\n"));
                click(1);
                click(3, ImGuiMod_Shift);
                click(2, ImGuiKey_None, ImGuiMouseButton_Right);
                frames.Activate(workspace, "##Popup_", addSelected);
                same(added(), rows({ 1, 2, 3 }, " 4 Bytes No description\n"));
                click(0, ImGuiKey_None, ImGuiMouseButton_Right);
                frames.Activate(workspace, "##Popup_", addSelected);
                same(added(), rows({ 0 }, " 4 Bytes No description\n"));
                click(3);
                selectAll();
                frames.Activate(workspace, "###watch1", ICON_FA_PLUS "  Add Selected");
                same(added(), rows({ 0, 1, 2, 3, 4 }, " 4 Bytes No description\n"));
                record(Debug::WatchKind::Accesses, data, 2, 2);
                ImGui::SetWindowFocus("###watch2");
                frames.Frames(workspace, 2);
                click(0, ImGuiKey_None, ImGuiMouseButton_Left, "###watch2", 1);
                selectAll();
                frames.Key(workspace, ImGuiKey_Enter);
                same(added(), Hex(code + 5) + " Array of byte mov eax,[rcx]\n" + Hex(code + 7) + " Array of byte or eax,[rcx]\n");
                ImGui::SetWindowFocus("###watch1");
                frames.Frames(workspace, 2);
                click(0);
                click(0);
                CHECK_MSG(ShowsWindow("Memory Viewer"), "a double click on a row does not open the memory viewer");
            }
            ::TerminateProcess(target.hProcess, 0);
            ::WaitForSingleObject(target.hProcess, 3000);
            ::CloseHandle(target.hProcess);
            ::CloseHandle(target.hThread);
        }

        // Quitting stops a scan that holds the process paused before the debugger leaves it: the in-process debugger waits for the process to
        // run. During such a scan neither a watch nor the settings switch to the in-process debugger; a watch says nothing, it asks again in every frame.
        void DebuggerLeavesAfterScan(const std::filesystem::path& targetPath)
        {
            enum class Way { Quit, QuitWithScript, Switch };
            for (const Way way : { Way::Quit, Way::QuitWithScript, Way::Switch })
            {
                std::wstring command = L"\"" + targetPath.wstring() + L"\"";
                STARTUPINFOW startup{ sizeof(startup) };
                PROCESS_INFORMATION target{};
                if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &target))
                {
                    Skip("the test target could not be started");
                    return;
                }
                {
                    Settings settings;
                    settings.UseHardwareExecuteBreakpoints = false;   // it is an int3 that is left in the process
                    settings.UseInProcessDebugger = way != Way::Switch;
                    settings.ActiveScriptsOnQuit = QuitPolicy::Disable;
                    Engine engine(settings);
                    UiFrames frames;
                    FakeShell shell;
                    Workspace workspace(engine, shell);
                    bool opened = false;
                    for (int attempt = 0; attempt < 40 && !opened; ++attempt)
                    {
                        ::Sleep(100);
                        opened = engine.OpenProcess(MakeProcessId(target.dwProcessId)).Ok();
                    }
                    if (way == Way::QuitWithScript)
                    {
                        engine.Table().AddScript("Quit", "[ENABLE]\n[DISABLE]\n").Active = true;
                        engine.Table().SetClean();
                    }
                    const std::uint8_t loop[] = { 0x90, 0x90, 0xF3, 0x90, 0xEB, 0xFA }; // nop, nop, pause, jmp to the first
                    const std::uint64_t code = opened ? engine.Process()->Allocate(0x1000, PAGE_EXECUTE_READWRITE).ValueOr(0) : 0;
                    CHECK(code && engine.Process()->Write(code, loop, sizeof(loop)).Ok() && engine.Process()->Allocate(0x2000000, PAGE_READWRITE).Ok());
                    for (int i = 0; code && i < 6 && way == Way::Switch; ++i)
                        CHECK(engine.Process()->CreateThread(code, 0, false).Ok());
                    Debug::BreakAction counts;
                    counts.Break = false;
                    CHECK(engine.EnsureDebugger().Ok());
                    CHECK(way != Way::Switch || engine.Debugger().SetBreakpoint(code, Debug::BreakpointType::Execute, 1, false, counts).Ok());
                    ::Sleep(60);
                    Scan::ScanOptions options;
                    options.Kind = Scan::ScanKind::Grouped;
                    options.Value = "4:0 4:305419896 within:512"; // slow, several seconds for the memory above
                    options.Threads = 1;
                    options.PauseProcess = true;
                    CHECK(engine.Scanner().Start(engine.Process(), options, true).Ok());
                    ::Sleep(200);
                    if (way == Way::Switch)
                    {
                        for (int i = 0; i < 3; ++i)
                            workspace.UseVehForWatches();
                        CHECK_MSG(!engine.Options().UseInProcessDebugger && engine.Debugger().Attached() && !engine.Debugger().UsingVeh(), "a watch moved to the in-process debugger during a scan that pauses the process");
                        CHECK_MSG(engine.Notifications().Empty(), "a watch that cannot move to the in-process debugger yet reports an error by itself");
                        workspace.OpenSettings(4);
                        frames.Frames(workspace, 3);
                        for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                        {
                            if (std::strstr(window->Name, "##settingspage"))
                                ImGui::ActivateItemByID(ImHashStr("##veh", 0, ImHashStr("In-Process Debugger (VEH)", 0, ImHashStr("Breakpoints", 0, window->ID))));
                        }
                        frames.Frames(workspace, 2);
                        CHECK_MSG(!engine.Notifications().Empty(), "the settings do not say why the debugger could not be switched");
                        CHECK_MSG(!engine.Options().UseInProcessDebugger && engine.Debugger().Attached(), "the settings say in-process although the Windows debugger could not detach");
                    }
                    const auto start = std::chrono::steady_clock::now();
                    workspace.RequestQuit();
                    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                    CHECK_MSG(shell.Closes == 1 && !engine.Debugger().Attached() && seconds < 3.0,
                        Format("quitting%s during a scan that pauses the process took %.1f s, %d closes", way == Way::QuitWithScript ? " with an active script" : "", seconds, shell.Closes));
                }
                ::Sleep(500);
                DWORD exit = 0;
                CHECK(::GetExitCodeProcess(target.hProcess, &exit));
                CHECK_MSG(exit == STILL_ACTIVE, Format("quitting%s during a scan that pauses the process ended it with %08X", way == Way::QuitWithScript ? " with an active script" : "", static_cast<unsigned>(exit)));
                ::TerminateProcess(target.hProcess, 0);
                ::WaitForSingleObject(target.hProcess, 3000);
                ::CloseHandle(target.hProcess);
                ::CloseHandle(target.hThread);
            }
        }

        // The windows on screen whose name contains part, docked ones too, without their child windows.
        std::vector<ImGuiWindow*> ShownWindows(const std::string& part)
        {
            std::vector<ImGuiWindow*> shown;
            for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
            {
                if (window->WasActive && (!window->ParentWindow || window->DockIsActive) && std::string(window->Name).find(part) != std::string::npos)
                    shown.push_back(window);
            }
            return shown;
        }

        // The list of a tab bar's windows scrolls when it is long and stays on the screen, and a window picked in it comes to the front.
        void LongWindowList()
        {
            for (const ImVec4& place : { ImVec4(100.0f, 50.0f, 900.0f, 600.0f), ImVec4(100.0f, 950.0f, 900.0f, 240.0f), ImVec4(100.0f, 1130.0f, 900.0f, 240.0f) })
            {
                Settings settings;
                Engine engine(settings);
                UiFrames frames(true);
                FakeShell shell;
                Workspace workspace(engine, shell);
                for (int i = 0; i < 80; ++i)
                    workspace.Run(Command::OpenAutoAssembler);
                frames.Frames(workspace, 3);
                const std::vector<ImGuiWindow*> windows = ShownWindows("###script");
                CHECK_EQ(windows.size(), std::size_t(80));
                if (windows.empty())
                    return;
                frames.Frame([&] {
                    const ImGuiID node = ImGui::DockBuilderAddNode(0, ImGuiDockNodeFlags_None);
                    ImGui::DockBuilderSetNodePos(node, ImVec2(place.x, place.y));
                    ImGui::DockBuilderSetNodeSize(node, ImVec2(place.z, place.w));
                    for (const ImGuiWindow* window : windows)
                        ImGui::DockBuilderDockWindow(window->Name, node);
                    ImGui::DockBuilderFinish(node);
                    workspace.Draw();
                });
                frames.Frames(workspace, 4);
                const ImGuiDockNode* node = windows.front()->DockNode;
                CHECK(node && node->Windows.Size == 80);
                if (!node)
                    return;
                frames.Frame([&] {
                    ImGui::ActivateItemByID(ImGui::DockNodeGetWindowMenuButtonId(node));
                    workspace.Draw();
                });
                frames.Frames(workspace, 5);
                const ImGuiContext& context = *ImGui::GetCurrentContext();
                CHECK_MSG(context.OpenPopupStack.Size == 1, "the list did not open");
                if (context.OpenPopupStack.Size != 1)
                    return;
                const ImGuiWindow* list = context.OpenPopupStack[0].Window;
                const float screen = ImGui::GetPlatformIO().Monitors[0].WorkPos.y + ImGui::GetPlatformIO().Monitors[0].WorkSize.y;
                CHECK_MSG(list->Rect().Max.y <= screen, Format("the list ends at %.0f, the screen at %.0f", list->Rect().Max.y, screen));
                CHECK_MSG(list->Size.y <= 400.0f, Format("the list of 80 windows is %.0f px high", list->Size.y));
                const ImGuiWindow* rows = ShownPane("/##windows_");
                CHECK_MSG(rows && rows->ScrollMax.y > 0.0f, "the list does not scroll");
                CHECK_MSG(rows && rows->InnerClipRect.Min.x <= rows->DC.CursorStartPos.x - ImGui::GetStyle().ItemSpacing.x * 0.5f, "the highlight of a row is cut off at its text");
                ImGuiWindow* const last = node->Windows.back() == node->VisibleWindow ? node->Windows.front() : node->Windows.back();
                frames.Frame([&] {
                    ImGui::ActivateItemByID(ImHashStr(last->Name, 0, rows ? rows->ID : list->ID));
                    workspace.Draw();
                });
                frames.Frames(workspace, 4);
                CHECK_MSG(context.OpenPopupStack.Size == 0, "the list stays open after a window was picked");
                CHECK_MSG(node->VisibleWindow == last, "the picked window did not come to the front");
            }
        }

        // N51: Dear ImGui frees no window it has seen. A Structure Dissect or script editor that gets a new window ID each
        // time it opens costs 3 to 4 KB per opening until the program ends, and a line each in the layout file.
        void ReopenedWindowsKeepTheirIds()
        {
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            frames.Frames(workspace, 5);
            const std::string lines = [] {
                std::string text;
                for (int i = 0; i < 400; ++i)
                    text += "// line " + std::to_string(i) + "\n";
                return text + "// " + std::string(2000, 'x');
            }();
            const auto close = [&](ImGuiWindow* window)
                {
                    frames.Frame([&] {
                        ImGui::FocusWindow(window);
                        if (window->DockIsActive)
                            window->DockNode->WantCloseTabId = window->TabId;
                        else
                            ImGui::ActivateItemByID(window->GetID("#CLOSE"));
                        workspace.Draw();
                    });
                    frames.Frames(workspace, 3);
                };
            ImGuiID below = 0;
            // With lowPane the window sits in a dock lower than its minimum, where the window itself scrolls too.
            const auto check = [&](const std::string& part, bool lowPane, const std::function<void()>& open)
                {
                    int first = 0;
                    for (int round = 0; round < 6; ++round)
                    {
                        open();
                        frames.Frames(workspace, 4);
                        const std::vector<ImGuiWindow*> shown = ShownWindows(part);
                        CHECK_MSG(shown.size() == 1, part + " did not open in round " + std::to_string(round));
                        if (shown.size() != 1)
                            return;
                        ImGuiWindow* window = shown.front();
                        for (ImGuiWindow* child : ImGui::GetCurrentContext()->Windows)
                        {
                            if (child->WasActive && child->RootWindow == window)
                                CHECK_MSG(child->Scroll.x == 0.0f && child->Scroll.y == 0.0f, part + " opened scrolled to " + std::to_string(child->Scroll.x) + ", " + std::to_string(child->Scroll.y) + " in round " + std::to_string(round) + ": " + child->Name);
                        }
                        if (lowPane && round == 0)
                        {
                            frames.Frame([&] {
                                if (below == 0)
                                {
                                    const ImGuiID node = ImGui::DockBuilderAddNode(0, ImGuiDockNodeFlags_None);
                                    ImGui::DockBuilderSetNodePos(node, ImVec2(100.0f, 50.0f));
                                    ImGui::DockBuilderSetNodeSize(node, ImVec2(900.0f, 800.0f));
                                    ImGuiID above = 0;
                                    below = ImGui::DockBuilderSplitNode(node, ImGuiDir_Down, 0.25f, nullptr, &above);
                                    for (ImGuiWindow* neighbour : ShownWindows("###shortcuts"))
                                        ImGui::DockBuilderDockWindow(neighbour->Name, above);
                                    ImGui::DockBuilderFinish(node);
                                }
                                ImGui::DockBuilderDockWindow(window->Name, below);
                                workspace.Draw();
                            });
                            frames.Frames(workspace, 4);
                        }
                        CHECK_MSG(!lowPane || (window->DockIsActive && window->ScrollMax.y > 0.0f), part + " does not scroll in the low pane in round " + std::to_string(round) + ", height " + std::to_string(window->Size.y));
                        float scrolled = 0.0f;
                        frames.Frame([&] {
                            for (ImGuiWindow* child : ImGui::GetCurrentContext()->Windows)
                            {
                                if (child->WasActive && child->RootWindow == window)
                                {
                                    ImGui::SetScrollY(child, child->ScrollMax.y);
                                    scrolled = std::max(scrolled, child->ScrollMax.y);
                                }
                            }
                            workspace.Draw();
                        });
                        CHECK_MSG(scrolled > 0.0f, part + " has nothing to scroll");
                        frames.Frames(workspace, 2);
                        close(window);
                        // ∑ a mouse wheel that still turns when its window closes scrolls it on, for up to 0.7 s
                        for (ImGuiWindow* child : ImGui::GetCurrentContext()->Windows)
                        {
                            if (child->RootWindow == window)
                            {
                                ImGui::SetScrollX(child, child->ScrollMax.x);
                                ImGui::SetScrollY(child, child->ScrollMax.y);
                            }
                        }
                        CHECK_MSG(ShownWindows(part).empty(), part + " did not close in round " + std::to_string(round));
                        const int known = ImGui::GetCurrentContext()->Windows.Size;
                        if (round == 0)
                            first = known;
                        else if (round == 5)
                            CHECK_MSG(known == first, "Dear ImGui knows " + std::to_string(known) + " windows after " + part + " was opened 6 times, " + std::to_string(first) + " after the first");
                    }
                };
            Table::StructDefinition& rows = engine.Structures().Add("Rows");
            for (int i = 0; i < 400; ++i)
            {
                Table::StructField field;
                field.Offset = i * 4;
                field.Name = "f" + std::to_string(i);
                rows.Fields.push_back(field);
            }
            workspace.OpenShortcuts();
            frames.Frames(workspace, 4);
            CHECK_EQ(ShownWindows("###shortcuts").size(), 1u);
            for (const bool lowPane : { false, true })
            {
                check("Structure Dissect", lowPane, [&] { workspace.OpenStructure(0x10000, "Rows"); });
                check("###script", lowPane, [&] { workspace.OpenScript(lines); });
            }

            workspace.OpenStructure(0);
            workspace.OpenStructure(0, {}, true);
            workspace.OpenScript(lines);
            workspace.OpenScript(lines);
            frames.Frames(workspace, 4);
            for (const char* part : { "Structure Dissect", "###script" })
            {
                const std::vector<ImGuiWindow*> two = ShownWindows(part);
                CHECK_MSG(two.size() == 2, std::string("two of ") + part + " open at once show " + std::to_string(two.size()) + " windows");
                if (two.size() != 2)
                    continue;
                close(std::string(two[0]->Name).ends_with("1") ? two[0] : two[1]);
                CHECK_EQ(ShownWindows(part).size(), 1u);
                if (part[0] == '#')
                    workspace.OpenScript(lines);
                else
                    workspace.OpenStructure(0, {}, true);
                frames.Frames(workspace, 4);
                CHECK_MSG(ShownWindows(part).size() == 2, std::string("a new ") + part + " after the first of two was closed took the other one's ID");
            }
        }

        // N90: a window Dear ImGui has seen is never freed, so whatever opens again and again must come back under an ID it knows.
        void ClosedWindowsLeaveNoneBehind(const std::filesystem::path& targetPath)
        {
            Settings settings;
            settings.UseInProcessDebugger = true;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            frames.Frames(workspace, 5);
            const auto lua = [&](const char* text)
                {
                    const Status status = engine.Lua().Run(text, "n90");
                    CHECK_MSG(status.Ok(), "the script failed: " + status.Text);
                };
            // After `settled` rounds nothing new may come.
            const auto check = [&](const char* what, const std::function<void()>& open, const std::function<void()>& close, int settled = 1)
                {
                    int first = 0;
                    std::string known;
                    for (int round = 0; round < settled + 5; ++round)
                    {
                        std::vector<ImGuiWindow*> shown;
                        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                        {
                            if (window->Active)
                                shown.push_back(window);
                        }
                        const std::size_t before = shown.size();
                        open();
                        frames.Frames(workspace, 4);
                        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                        {
                            if (!window->Active || std::find(shown.begin(), shown.begin() + before, window) != shown.begin() + before)
                                continue;
                            shown.push_back(window);
                            CHECK_MSG(window->Scroll.y == 0.0f, std::string(what) + " opened scrolled in round " + std::to_string(round) + ": " + window->Name);
                            ImGui::SetScrollY(window, window->ScrollMax.y);
                        }
                        CHECK_MSG(shown.size() > before, std::string(what) + " did not open in round " + std::to_string(round));
                        frames.Frames(workspace, 2);
                        close();
                        frames.Frames(workspace, 4);
                        const int count = ImGui::GetCurrentContext()->Windows.Size;
                        known += " " + std::to_string(count);
                        if (round == settled)
                            first = count;
                        else if (round == settled + 4)
                            CHECK_MSG(count == first, std::string("Dear ImGui knows more windows each time ") + what + " opens:" + known);
                    }
                };
            const auto closeShown = [&](const char* part)
                {
                    frames.Key(workspace, ImGuiKey_Escape);
                    for (ImGuiWindow* window : ShownWindows(part))
                    {
                        frames.Frame([&] {
                            ImGui::FocusWindow(window);
                            ImGui::ActivateItemByID(window->GetID("#CLOSE"));
                            workspace.Draw();
                        });
                    }
                    frames.Frames(workspace, 3);
                    CHECK_MSG(ShownWindows(part).empty(), std::string(part) + " did not close");
                };

            int notice = 0;
            check("a notice", [&] { notice = engine.Notifications().Show(LogLevel::Info, "notice", engine.Now(), -1.0, true); },
                [&] { engine.Notifications().Expire(notice, engine.Now() - 3600.0); });
            for (const char* text : { "a notice that says a lot more than the next one does", "short" })
            {
                notice = engine.Notifications().Show(LogLevel::Info, text, engine.Now(), -1.0, true);
                float first = 0.0f;
                for (int frame = 0; frame < 5; ++frame)
                {
                    frames.Frames(workspace, 1);
                    for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                    {
                        if (!window->Active || std::string(window->Name).find("##notice") == std::string::npos)
                            continue;
                        if (first == 0.0f && !window->Hidden)
                            first = window->Size.x;
                        CHECK_MSG(window->Hidden || window->Size.x == first, Format("the notice \"%s\" is drawn %.0f wide first and %.0f in frame %d", text, first, window->Size.x, frame));
                    }
                }
                engine.Notifications().Expire(notice, engine.Now() - 3600.0);
                frames.Frames(workspace, 4);
            }
            for (int i = 0; i < 3; ++i)
                engine.Notifications().Show(LogLevel::Info, "at once " + std::to_string(i), engine.Now(), -1.0, false);
            frames.Frames(workspace, 3);
            CHECK_EQ(ShownWindows("##notice").size(), 3u);

            std::atomic<bool> done = false;
            int work = 0;
            check("a work toast", [&] {
                    done = false;
                    WorkOptions options;
                    options.Title = "Busy";
                    work = engine.Work().Start(options, [&](WorkProgress&) -> BackgroundWork::Finish {
                        while (!done)
                            ::Sleep(5);
                        return {};
                    });
                    ::Sleep(400);
                }, [&] {
                    done = true;
                    engine.Work().Complete(work);
                });

            // Text still being typed when its form goes. These are the first forms, and more than are kept unused, so the next
            // one gets the number of the first.
            lua("many = {} for i = 1, 9 do local form = createForm(false) many[i] = { form = form, edit = createEdit(form) } form.show() end");
            frames.Frames(workspace, 4);
            frames.Frame([&] {
                ImGui::FocusWindow(ImGui::FindWindowByName("###scriptform1"));
                workspace.Draw();
            });
            frames.Key(workspace, ImGuiKey_Tab);
            ImGui::GetIO().AddInputCharactersUTF8("typed");
            frames.Frames(workspace, 3);
            lua("local text = many[1].edit.Text for _, one in ipairs(many) do one.form.destroy() end assert(text == 'typed', 'nothing was typed: ' .. text)");
            frames.Frames(workspace, 1);
            lua("n90 = createForm(false) edit = createEdit(n90) edit.Text = '' n90.show()");
            frames.Frames(workspace, 2);
            lua("local text = edit.Text n90.destroy() assert(text == '', 'a new form took over: ' .. text)");
            frames.Frames(workspace, 4);

            check("a Lua form", [&] {
                    lua("n90 = createForm(false) rows = (rows or 0) + 3 local first = createListView(n90) for i = 1, rows do first.Items.add().Caption = 'x' end local list = createListBox(n90) for i = 1, 90 do list.Items.add('row ' .. i) end local memo = createMemo(n90) memo.Lines.Text = ('line\\n'):rep(90) "
                        "local tree = createTreeView(n90) tree.Items.add('node') local view = createListView(n90) view.Columns.add().Caption = 'c' view.Items.add().Caption = 'x' n90.show()");
                }, [&] { lua("n90.close() n90 = nil"); }, 12);

            // A form that takes the number of a closed one keeps nothing of it, and a hidden form keeps what it had.
            const auto form = [&](const char* name, const char* widths)
                {
                    lua(Format("%s = createForm(false) %s.Caption = '%s' local view = createListView(%s) view.Width = 300 view.Height = 60 view.ViewStyle = vsReport "
                               "for _, width in ipairs({ %s }) do view.Columns.add().Width = width end for i = 1, 90 do view.Items.add().Caption = 'x' end %s.show()", name, name, name, name, widths, name).c_str());
                    frames.Frames(workspace, 4);
                };
            // Opens forms with open until one gets the window of the form shown last: the one unused for longest is reused first.
            const auto reopen = [&](const std::string& name, const std::function<void()>& open)
                {
                    const std::string last = ShownWindows("###scriptform").front()->Name;
                    const std::string id = last.substr(last.find("###"));
                    lua((name + ".destroy()").c_str());
                    frames.Frames(workspace, 4);
                    for (int i = 0; i < 30; ++i)
                    {
                        open();
                        ImGuiWindow* window = ImGui::FindWindowByName(id.c_str());
                        if (window->Active)
                            return;
                        lua((name + ".destroy()").c_str());
                        frames.Frames(workspace, 4);
                    }
                    CHECK_MSG(false, "no form got the window of " + last);
                    open();
                };
            const auto columns = [&]
                {
                    ImGuiContext& g = *ImGui::GetCurrentContext();
                    for (int i = 0; i < g.Tables.GetMapSize(); ++i)
                    {
                        const ImGuiTable* table = g.Tables.TryGetMapData(i);
                        if (table && table->LastFrameActive >= g.FrameCount - 1 && std::string(table->OuterWindow->Name).find("###scriptform") != std::string::npos)
                            return std::pair(table->Columns[0].WidthGiven, table->InnerWindow);
                    }
                    return std::pair(0.0f, static_cast<ImGuiWindow*>(nullptr));
                };
            const auto dock = [&](ImGuiWindow* window)
                {
                    frames.Frame([&] {
                        const ImGuiID node = ImGui::DockBuilderAddNode(0, ImGuiDockNodeFlags_None);
                        ImGui::DockBuilderSetNodePos(node, ImVec2(500.0f, 300.0f));
                        ImGui::DockBuilderSetNodeSize(node, ImVec2(600.0f, 400.0f));
                        ImGui::DockBuilderDockWindow(window->Name, node);
                        ImGui::DockBuilderFinish(node);
                        workspace.Draw();
                    });
                    frames.Frames(workspace, 3);
                };
            form("formA", "50, 250");
            const float narrow = columns().first;
            CHECK_EQ(ShownWindows("###scriptform").size(), 1u);
            if (ShownWindows("###scriptform").size() != 1 || !columns().second)
                return;
            dock(ShownWindows("###scriptform").front());
            const ImGuiID docked = ShownWindows("###scriptform").front()->DockId;
            ImGui::SetScrollY(columns().second, 40.0f);
            frames.Frames(workspace, 2);
            lua("formA.hide()");
            frames.Frames(workspace, 4);
            form("formD", "250, 50");
            lua("formD.destroy()");
            frames.Frames(workspace, 4);
            lua("formA.show()");
            frames.Frames(workspace, 4);
            CHECK_MSG(docked != 0, "the form was not docked");
            CHECK_MSG(columns().second->Scroll.y == 40.0f, Format("a hidden form's list went from 40 to %.0f", columns().second->Scroll.y));
            dock(ShownWindows("###scriptform").front());
            reopen("formA", [&] { form("formA", "250, 50, 50"); });
            CHECK_MSG(ShownWindows("###scriptform").front()->DockId == 0, "a new form opened in the dock of a closed one");
            CHECK_MSG(narrow > 0.0f && columns().first > narrow * 2.0f, Format("a new form's column is %.0f wide, as wide as a closed form's (%.0f)", columns().first, narrow));
            CHECK_MSG(columns().second->Scroll.y == 0.0f, "a new form's list opened scrolled");
            form("formC", "100, 100");
            CHECK_MSG(ShownWindows("###scriptform").size() == 2, "two forms at once share an ID");
            lua("formA.destroy() formC.destroy()");
            frames.Frames(workspace, 4);

            const auto tabIn = [&]
                {
                    frames.Frame([&] {
                        ImGui::FocusWindow(ShownWindows("###scriptform").front());
                        workspace.Draw();
                    });
                    frames.Key(workspace, ImGuiKey_Tab);
                };
            // An edit's undo after another one's scroll bar was dragged.
            lua("formE = createForm(false) editE = createEdit(formE) editE.Text = '' memoE = createMemo(formE) memoE.Top = 40 memoE.Height = 80 memoE.Lines.Text = ('line\\n'):rep(90) formE.show()");
            frames.Frames(workspace, 4);
            tabIn();
            ImGui::GetIO().AddInputCharactersUTF8("typed");
            frames.Frames(workspace, 3);
            for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
            {
                if (!window->Active || std::string(window->Name).find("##memo") == std::string::npos)
                    continue;
                ImGuiIO& io = ImGui::GetIO();
                const ImVec2 bar = ImGui::GetWindowScrollbarRect(window, ImGuiAxis_Y).GetCenter();
                io.AddMousePosEvent(bar.x, bar.y);
                frames.Frames(workspace, 2);
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                frames.Frames(workspace, 3);
                CHECK_MSG(window->Scroll.y > 0.0f, "the memo's scroll bar was not dragged");
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                frames.Frames(workspace, 2);
                io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
                break;
            }
            frames.Frame([&] {
                ImGuiWindow* window = ShownWindows("###scriptform").front();
                ImGui::FocusWindow(window);
                ImGui::ActivateItemByID(ImGui::GetCurrentContext()->InputTextState.ID);
                workspace.Draw();
            });
            frames.Frames(workspace, 2);
            frames.Press(workspace, ShownWindows("###scriptform").front()->Name, ImGuiKey_Z, ImGuiMod_Ctrl);
            lua("assert(editE.Text ~= 'typed', 'the edit lost its undo') formE.destroy()");
            frames.Frames(workspace, 4);

            // What a closed form was given last: its place, and what was typed and deleted in its edit.
            lua("formE = createForm(false) editE = createEdit(formE) editE.Text = '' formE.show()");
            frames.Frames(workspace, 4);
            tabIn();
            ImGui::GetIO().AddInputCharactersUTF8("typed");
            frames.Frames(workspace, 3);
            lua("assert(editE.Text == 'typed', 'nothing was typed: ' .. editE.Text)");
            for (int i = 0; i < 5; ++i)
                frames.Key(workspace, ImGuiKey_Backspace);
            lua("assert(editE.Text == '', 'not deleted: ' .. editE.Text)");
            frames.Press(workspace, ShownWindows("###scriptform").front()->Name, ImGuiKey_Z, ImGuiMod_Ctrl);
            lua("assert(editE.Text ~= '', 'undo does nothing in this test')");
            for (int i = 0; i < 5; ++i)
                frames.Key(workspace, ImGuiKey_Backspace);
            frames.Frame([&] {
                ImGui::SetWindowPos(ShownWindows("###scriptform").front(), ImVec2(20.0f, 30.0f));
                workspace.Draw();
            });
            frames.Frames(workspace, 2);
            reopen("formE", [&] {
                lua("formE = createForm(false) editE = createEdit(formE) editE.Text = '' formE.show()");
                frames.Frames(workspace, 1);
                lua("firstLeft = formE.Left");
                frames.Frames(workspace, 3);
            });
            lua("assert(firstLeft == formE.Left, 'a new form was at ' .. firstLeft .. ' first, then at ' .. formE.Left)");
            tabIn();
            for (int i = 0; i < 3; ++i)
                frames.Press(workspace, ShownWindows("###scriptform").front()->Name, ImGuiKey_Z, ImGuiMod_Ctrl);
            lua("assert(editE.Text == '', 'undo in a new form brought back: ' .. editE.Text)");
            lua("formE.destroy()");
            frames.Frames(workspace, 4);

            for (const bool second : { false, true })
            {
                lua("answer = nil manifold.ui.dialog.input('q', { onClose = function(text) answer = text or 'cancelled' end })");
                frames.Frames(workspace, 5);
                if (!second)
                {
                    ImGui::GetIO().AddInputCharactersUTF8("typed");
                    frames.Frames(workspace, 3);
                    for (int i = 0; i < 5; ++i)
                        frames.Key(workspace, ImGuiKey_Backspace);
                }
                else
                {
                    ImGuiIO& io = ImGui::GetIO();
                    io.AddKeyEvent(ImGuiMod_Ctrl, true);
                    for (int i = 0; i < 3; ++i)
                        frames.Key(workspace, ImGuiKey_Z);
                    io.AddKeyEvent(ImGuiMod_Ctrl, false);
                    frames.Frames(workspace, 2);
                }
                frames.Key(workspace, ImGuiKey_Enter);
                engine.Lua().Tick(engine.Now());
                frames.Frames(workspace, 4);
                lua("assert(answer == '', 'the dialog answered ' .. tostring(answer))");
            }

            // 2 comes first: it needs the longest wait, and once there is a second number, the next dialog gets that one.
            for (const int gap : { 2, 1, 3, 4, 0 })
            {
                lua("first = manifold.ui.dialog.input('q', { onClose = function() end })");
                frames.Frames(workspace, 5);
                ImGui::GetIO().AddInputCharactersUTF8("typed");
                frames.Frames(workspace, 3);
                lua("first.close()");
                frames.Frames(workspace, gap);
                lua("answer = nil manifold.ui.dialog.input('q', { onClose = function(text) answer = text or 'cancelled' end })");
                frames.Frames(workspace, 5);
                frames.Key(workspace, ImGuiKey_Enter);
                engine.Lua().Tick(engine.Now());
                frames.Frames(workspace, 4);
                lua(Format("assert(answer == '', 'opened %d frames later, a dialog answered ' .. tostring(answer))", gap).c_str());
            }

            check("a manifold.ui dialog", [&] { lua("n90 = manifold.ui.dialog.confirm('x')"); }, [&] { frames.Key(workspace, ImGuiKey_Escape); });

            check("a modal manifold.ui window", [&] { lua("n90 = manifold.ui.window.create('n90', { modal = true, width = 300, height = 200 }) for i = 1, 40 do n90.add('text', { text = 'x' }) end"); },
                [&] { lua("n90.remove() n90 = nil"); });

            std::wstring command = L"\"" + targetPath.wstring() + L"\"";
            STARTUPINFOW startup{ sizeof(startup) };
            PROCESS_INFORMATION target{};
            if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &target))
            {
                Skip("the test target could not be started");
                return;
            }
            bool opened = false;
            for (int attempt = 0; attempt < 40 && !opened; ++attempt)
            {
                ::Sleep(100);
                opened = engine.OpenProcess(MakeProcessId(target.dwProcessId)).Ok();
            }
            CHECK_MSG(opened && engine.EnsureDebugger().Ok(), "the in-process debugger did not attach to the test target");
            if (opened)
            {
                // Both open without a line to scroll, so this looks at where a closed one was still to be scrolled to.
                const auto atTop = [&](const char* id, const std::function<void()>& open)
                    {
                        ImGuiWindow* window = ImGui::FindWindowByName(id);
                        if (window)
                            ImGui::SetScrollY(window, 40.0f);
                        open();
                        CHECK_MSG(!window || window->ScrollTarget.y == 0.0f, std::string(id) + " opens where the last one was scrolled to");
                    };
                const std::uint64_t code = engine.Process()->MainModule().value_or(Target::ModuleInfo{}).Base + 0x1000;
                check("a trace window", [&] {
                        atTop("###trace1", [&] { workspace.OpenTrace(code); });
                        frames.Frames(workspace, 3);
                        // Tab reaches the dialog's fields, then its Trace button, which Space presses
                        for (int tab = 0; tab < 12 && ShownWindows("###trace").empty(); ++tab)
                        {
                            frames.Key(workspace, ImGuiKey_Tab);
                            frames.Key(workspace, ImGuiKey_Space);
                        }
                        frames.Frames(workspace, 3);
                        CHECK_MSG(ShownWindows("###trace").size() == 1, "the trace did not start");
                    }, [&] { closeShown("###trace"); });
                check("a watch window", [&] { atTop("###watch1", [&] { workspace.StartWatch(Debug::WatchKind::Writes, 0x10000, 4); }); }, [&] { closeShown("###watch"); });
            }
            engine.Debugger().Detach();
            ::TerminateProcess(target.hProcess, 0);
            ::WaitForSingleObject(target.hProcess, 3000);
            ::CloseHandle(target.hProcess);
            ::CloseHandle(target.hThread);
        }

        // ∑ The window opens an object only from its own lists. An explicit instantiation may name private members, so a test
        //   reaches the inspector without clicking through them.
        template <typename Tag, auto Member> struct Reach
        {
            friend constexpr auto Private(Tag) { return Member; }
        };
        struct ScriptsTag {};
        constexpr auto Private(ScriptsTag);
        template struct Reach<ScriptsTag, &Workspace::m_scripts>;
        struct TemplateManagerTag {};
        struct DraftTag {};
        struct PreviewTag {};
        constexpr auto Private(TemplateManagerTag);
        constexpr auto Private(DraftTag);
        constexpr auto Private(PreviewTag);
        template struct Reach<TemplateManagerTag, &Workspace::m_templateManager>;
        template struct Reach<DraftTag, &UI::TemplateManager::m_draft>;
        template struct Reach<PreviewTag, &UI::TemplateManager::m_previewText>;
        struct OpenObjectTag {};
        struct FilterTag {};
        struct FieldsTag {};
        struct PropertiesTag {};
        struct TreeTag {};
        struct OpenStaticsTag {};
        struct EditMemberTag {};
        struct ExpandNodeTag {};
        struct ExpandSceneTag {};
        constexpr auto Private(OpenObjectTag);
        constexpr auto Private(FilterTag);
        constexpr auto Private(FieldsTag);
        constexpr auto Private(PropertiesTag);
        constexpr auto Private(TreeTag);
        constexpr auto Private(OpenStaticsTag);
        constexpr auto Private(EditMemberTag);
        constexpr auto Private(ExpandNodeTag);
        constexpr auto Private(ExpandSceneTag);
        template struct Reach<OpenObjectTag, &UI::MonoWindow::OpenObject>;
        template struct Reach<FilterTag, &UI::MonoWindow::m_memberFilter>;
        template struct Reach<FieldsTag, &UI::MonoWindow::m_showFields>;
        template struct Reach<PropertiesTag, &UI::MonoWindow::m_showProperties>;
        template struct Reach<TreeTag, &Target::UnityExplorer::m_tree>;
        template struct Reach<OpenStaticsTag, &UI::MonoWindow::OpenStatics>;
        template struct Reach<EditMemberTag, &UI::MonoWindow::m_editMember>;
        template struct Reach<ExpandNodeTag, &Target::UnityExplorer::DoExpandNode>;
        template struct Reach<ExpandSceneTag, &Target::UnityExplorer::DoExpandScene>;

        // A new Auto Assembler window is empty, or starts with the two sections when the setting says so, whichever way it is opened.
        // A .CEA file opens in one too, not in a Lua window.
        void NewScriptWindows()
        {
            for (const bool empty : { true, false })
            {
                Settings settings;
                CHECK(settings.ScriptsStartEmpty);
                settings.ScriptsStartEmpty = empty;
                Engine engine(settings);
                CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
                UiFrames frames;
                FakeShell shell;
                Workspace workspace(engine, shell);
                const auto& scripts = workspace.*Private(ScriptsTag{});
                const auto opened = [&](const char* way, const std::function<void()>& open)
                    {
                        const std::size_t count = scripts.size();
                        open();
                        frames.Frames(workspace, 3);
                        CHECK_MSG(scripts.size() == count + 1, std::string(way) + " opened no script window");
                        if (scripts.size() == count + 1)
                            CHECK_MSG(scripts.back()->Text() == (empty ? std::string() : Asm::CheatTableTemplate()), std::string(way) + " opened a window with \"" + scripts.back()->Text() + "\"");
                    };
                opened("the main window's command", [&] { workspace.Run(Command::OpenAutoAssembler); });
                opened("a link", [&] { CHECK(workspace.OpenNamed("script")); });
                opened("a script window", [&] { frames.Press(workspace, scripts.back()->WindowId(), ImGuiKey_N, ImGuiMod_Ctrl); });
                workspace.OpenMemoryViewer(engine.Process()->MainModule().value().Base + 0x1000, false);
                frames.Frames(workspace, 5);
                opened("the memory viewer", [&] { frames.Press(workspace, InnerWindow("##codearea"), ImGuiKey_A, ImGuiMod_Ctrl); });

                const std::filesystem::path file = TestFolder() / L"info.CEA";
                std::ofstream(file, std::ios::binary) << "{ info }";
                const UI::ScriptWindow* const window = workspace.OpenScriptFile(file);
                frames.Frames(workspace, 3);
                CHECK(window && window->Text() == "{ info }");
                bool assembler = false;
                for (const ImGuiWindow* shown : ImGui::GetCurrentContext()->Windows)
                    assembler = assembler || (window && std::string(shown->Name).ends_with(window->WindowId()) && std::string(shown->Name).starts_with(ICON_FA_CODE));
                CHECK_MSG(assembler, "a .CEA file does not open in an Auto Assembler window");
            }
        }

        // What the settings mean for the templates; without a number of lines each comment keeps the one it always had.
        void TemplateSettings()
        {
            Settings settings;
            Templates::GenerationOptions options = UI::TemplateOptions(settings);
            CHECK(!options.UseSelection && options.ScriptInfo && options.InjectionInfo && options.InjectionInfoRemoveSpaces);
            CHECK(options.InjectionInfoLines == 3 && options.CodeContextLines == 8);
            settings.TemplateAskAddress = settings.TemplateScriptInfo = settings.TemplateInjectionInfo = false;
            settings.TemplateInjectionSpaces = true;
            settings.TemplateInjectionLines = 2;
            options = UI::TemplateOptions(settings);
            CHECK(options.UseSelection && !options.ScriptInfo && !options.InjectionInfo && !options.InjectionInfoRemoveSpaces);
            CHECK(options.InjectionInfoLines == 5 && options.CodeContextLines == 2);

            // the program generates with them, and the Templates window shows the same and follows a change
            settings = {};
            settings.TemplateAskAddress = settings.TemplateScriptInfo = false;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            int asked = 0;
            Lua::DialogProvider user;
            user.AskText = [&](const std::string& title, const std::string&, const std::string& value) -> std::optional<std::string>
                {
                    asked += title == "Injection Address";
                    return value;
                };
            Lua::SetDialogProvider(user);
            workspace.OpenTemplateManager("manifold.builtin.aob-injection");
            frames.Frames(workspace, 40);
            UI::TemplateManager& manager = *(workspace.*Private(TemplateManagerTag{}));
            const std::string& preview = manager.*Private(PreviewTag{});
            CHECK_MSG(preview.starts_with("[ENABLE]"), preview);
            CHECK((manager.*Private(DraftTag{})).has_value());
            if (auto& draft = manager.*Private(DraftTag{}))
                draft->Script = "<< InjectionInfo >>";
            frames.Frames(workspace, 40);
            CHECK_EQ(std::count(preview.begin(), preview.end(), '\n'), std::ptrdiff_t(2));
            engine.Options().TemplateInjectionLines = 8;
            frames.Frames(workspace, 40);
            CHECK_MSG(std::count(preview.begin(), preview.end(), '\n') > 2, "the preview does not follow the number of lines:\n" + preview);
            engine.Options().TemplateInjectionSpaces = true;
            frames.Frames(workspace, 40);
            CHECK_MSG(preview.find("48 8B 81") != std::string::npos, "the preview does not follow the spaces:\n" + preview);

            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            UI::TemplateRunner runner(workspace);
            CHECK(runner.Choose("manifold.builtin.aob-injection", reinterpret_cast<std::uint64_t>(&Asm::CheatTableTemplate)));
            frames.Frame([&] { runner.Draw(); });
            const std::string made = runner.TakeText().value_or("");
            CHECK_MSG(made.starts_with("[ENABLE]") && asked == 0, "the settings do not reach a generated script, asked for " + std::to_string(asked) + " addresses:\n" + made);
            Lua::ClearDialogProvider();
        }

        // The test target as a Unity game, opened with its classes read, and the Mono window over it.
        struct UnityGame
        {
            Settings Config;
            Engine App{ Config };
            FakeShell Shell;
            UiFrames Frames;
            PROCESS_INFORMATION Info{};
            std::unique_ptr<Workspace> Space;
            std::unique_ptr<UI::MonoWindow> Window;

            UnityGame(const std::filesystem::path& path, const wchar_t* arguments)
            {
                std::wstring command = L"\"" + path.wstring() + L"\" " + arguments;
                STARTUPINFOW startup{ sizeof(startup) };
                ::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &Info);
                for (int i = 0; i < 50 && !Window; ++i)
                {
                    ::Sleep(100);
                    if (App.OpenProcess(MakeProcessId(Info.dwProcessId)) && App.Managed().Ensure())
                    {
                        Space = std::make_unique<Workspace>(App, Shell);
                        Window = std::make_unique<UI::MonoWindow>(*Space);
                    }
                }
                CHECK_MSG(Window, "could not open " + path.filename().string());
                Unity().SetEnabled(true);
            }

            ~UnityGame()
            {
                Window.reset();
                Space.reset();
                App.CloseProcess();
                ::TerminateProcess(Info.hProcess, 0);
                ::WaitForSingleObject(Info.hProcess, 3000);
                ::CloseHandle(Info.hProcess);
                ::CloseHandle(Info.hThread);
            }

            Target::UnityExplorer& Unity() { return App.Mono().Unity(); }

            // Until everything asked of the explorer so far is done, however late its thread starts.
            void Settle()
            {
                CHECK(Unity().RunForScript("Waiting", [] { return Status::Success(); })->Wait(std::chrono::seconds(20)).Ok());
            }

            // One frame as text. While ImGui logs, the scenes and their first objects are drawn open.
            std::string Shot(const std::function<void()>& first = {})
            {
                std::string text;
                Frames.Frame([&] {
                    ImGui::SetNextWindowSize(ImVec2(1500.0f, 950.0f));
                    if (first)
                        first();
                    ImGui::LogToBuffer();
                    Window->Draw();
                    text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                    ImGui::LogFinish();
                });
                ::Sleep(20);
                return text;
            }

            // Draws until the explorer has nothing left to do; what the last frame shows as text.
            std::string Draw(const std::function<void()>& first = {})
            {
                std::string text;
                for (int i = 0, idle = 0; i < 400 && idle < 3; ++i)
                {
                    text = Shot(i == 0 ? first : std::function<void()>());
                    idle = Unity().State().Busy ? 0 : idle + 1;
                }
                return text;
            }

            // Moves the mouse over the value of the only member that the filter leaves, the last row drawn.
            bool PointAtValue(int column = 2)
            {
                const ImGuiTable* table = nullptr;
                ImGuiContext& context = *ImGui::GetCurrentContext();
                for (int i = 0; i < context.Tables.GetMapSize(); ++i)
                {
                    const ImGuiTable* candidate = context.Tables.TryGetMapData(i);
                    if (candidate && candidate->ColumnsCount == 3 && candidate->LastFrameActive >= context.FrameCount - 1)
                        table = candidate;
                }
                CHECK_MSG(table, "no member table");
                if (table)
                    ImGui::GetIO().AddMousePosEvent(table->Columns[column].WorkMinX + 20.0f, (table->RowPosY1 + table->RowPosY2) * 0.5f);
                return table != nullptr;
            }

            void Open(std::uint64_t object, bool fromScan)
            {
                Draw();
                Draw([&] { (*Window.*Private(OpenObjectTag{}))(object, true, fromScan); });
            }
        };

        void InspectorCountsArrayElements(const std::filesystem::path& target)
        {
            for (const wchar_t* name : { L"TestTarget.exe", L"TestTarget32.exe" })
            {
                UnityGame game(target.parent_path() / name, L"--mono-api");
                if (!game.Window)
                    continue;
                std::string array;
                CHECK(game.App.Lua().RunWithResult("return tostring(readPointer(manifold.mono.address('Game.Hero:s_main', 'weapons')))", "array", array).Ok());
                game.Open(ParseDecimal(array).value_or(0), true);
                const std::string text = game.Draw();
                const std::size_t at = text.find("Elements (");
                CHECK_MSG(text.find("Elements (2)") != std::string::npos && text.find("Hero", at) != std::string::npos,
                    WideToUtf8(name) + ": an array of two shows " + (at == std::string::npos ? "no elements" : ReplaceAll(text.substr(at, 160), "\n", " | ")));
            }
        }

        // The cell of a text shows its start only; what an edit writes back is all of it.
        void InspectorEditsTheWholeText(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--il2cpp --il2cpp-scene");
            if (!game.Window)
                return;
            Target::UnityExplorer& unity = game.Unity();
            const auto settle = [&](const std::function<void()>& act) { act(); game.Settle(); game.Draw(); };
            settle([&] { unity.ReadScenes(); });
            settle([&] { unity.ExpandScene(0); });
            std::uint64_t player = 0;
            for (const Target::UnityNode& node : unity.Tree().Nodes)
                player = node.Name == "Player" ? node.Object : player;
            int id = 0;
            settle([&] { id = unity.Inspect(player); });
            auto shown = unity.Inspection(id);
            CHECK(shown && shown->GameObject && shown->GameObject->Components.size() == 2);
            if (!shown || !shown->GameObject || shown->GameObject->Components.size() != 2)
                return;
            const std::uint64_t health = shown->GameObject->Components[1].Object;
            settle([&] { id = unity.Inspect(health); });
            shown = unity.Inspection(id);
            int label = -1;
            for (std::size_t i = 0; shown && shown->Layout && i < shown->Layout->Members.size(); ++i)
                label = shown->Layout->Members[i].Name == "label" ? static_cast<int>(i) : label;
            CHECK(label >= 0);
            if (label < 0)
                return;
            const std::uint64_t field = health + static_cast<std::uint64_t>(shown->Layout->Members[static_cast<std::size_t>(label)].Offset);
            const auto inGame = [&]
                {
                    const Target::Process& process = *game.App.Process();
                    const std::uint64_t text = process.ReadPointer(field).value_or(0);
                    std::wstring wide(static_cast<std::size_t>(process.ReadValue<std::int32_t>(text + 0x10).value_or(0)), L'\0');
                    process.ReadExact(text + 0x14, wide.data(), wide.size() * 2);
                    // ∑ The target's il2cpp_string_new makes one character of each byte.
                    std::string bytes;
                    for (const wchar_t unit : wide)
                        bytes.push_back(static_cast<char>(unit));
                    return std::any_of(wide.begin(), wide.end(), [](wchar_t unit) { return unit > 0xFF; }) ? WideToUtf8(wide) : bytes;
                };
            game.Open(health, false);
            (*game.Window).*Private(FilterTag{}) = "label";
            ImGuiIO& io = ImGui::GetIO();
            const auto key = [&](ImGuiKey pressed)
                {
                    for (const bool down : { true, false })
                    {
                        io.AddKeyEvent(pressed, down);
                        game.Frames.Frame([&] { game.Window->Draw(); });
                    }
                };
            // Opens the edit box with a double-click or the menu, does what is asked and presses Enter.
            const auto enter = [&](const std::function<void()>& act, bool opens = true, bool menu = false)
                {
                    settle([] {}); // far enough from the last click to be no part of it
                    game.Draw([&] { unity.Refresh(id + 1, true); }); // the window's own inspection of it
                    if (!game.PointAtValue())
                        return;
                    const auto click = [&](ImGuiMouseButton button, std::initializer_list<bool> states)
                        {
                            for (const bool down : states)
                            {
                                io.AddMouseButtonEvent(button, down);
                                game.Frames.Frame([&] { ImGui::SetNextWindowSize(ImVec2(1500.0f, 950.0f)); game.Window->Draw(); });
                            }
                        };
                    if (menu)
                    {
                        click(ImGuiMouseButton_Right, { false, true, false, false });
                        const ImVector<ImGuiPopupData>& popups = ImGui::GetCurrentContext()->OpenPopupStack;
                        CHECK_MSG(popups.Size == 1 && popups[0].Window, "no menu on the value");
                        if (popups.Size != 1 || !popups[0].Window)
                            return;
                        // "Change..." is the second item
                        io.AddMousePosEvent(popups[0].Window->Pos.x + 40.0f, popups[0].Window->DC.CursorStartPos.y + ImGui::GetTextLineHeightWithSpacing() * 1.5f);
                        click(ImGuiMouseButton_Left, { false, true, false });
                    }
                    else
                        click(ImGuiMouseButton_Left, { false, true, false, true, false });
                    game.Draw();
                    CHECK_MSG(((*game.Window).*Private(EditMemberTag{}) >= 0) == opens, opens ? "the edit box did not open" : "a text that is not whole can be edited");
                    act();
                    game.Draw();
                    key(ImGuiKey_Enter);
                    game.Settle();
                    game.Draw();
                };
            // Types '!' behind the text, or only opens the edit box and presses Enter.
            const auto edit = [&](const std::string& before, const char* what, bool refused = false, bool type = true)
                {
                    settle([&] { unity.SetMember(id, label, "\"" + before + "\""); });
                    const std::wstring wide = Utf8ToWide(before);
                    const std::int32_t length = static_cast<std::int32_t>(wide.size());
                    const std::uint64_t text = game.App.Process()->ReadPointer(field).value_or(0);
                    CHECK(game.App.Process()->Write(text + 0x10, &length, sizeof(length)).Ok() && game.App.Process()->Write(text + 0x14, wide.data(), wide.size() * 2).Ok());
                    CHECK_MSG(inGame() == before, std::string(what) + ": the text did not get into the game: " + unity.State().Error);
                    enter([&]
                        {
                            if (type)
                            {
                                key(ImGuiKey_End);
                                io.AddInputCharacter('!');
                            }
                        }, !refused);
                    const std::string after = inGame();
                    CHECK_MSG(type || after == before, std::string(what) + ": Enter without a change turned |" + before + "| into |" + after + "|");
                    CHECK_MSG(!type || after == before + (refused ? "" : "!"), std::string(what) + ": '!' behind a text of " + std::to_string(before.size()) + " characters left " +
                        std::to_string(after.size()) + " in the game, ending in " + after.substr(after.size() - std::min<std::size_t>(after.size(), 8)));
                };
            (*game.Window).*Private(PropertiesTag{}) = false;
            edit("A short text", "a field");
            edit("A" + std::string(300, 'x') + "END", "a field");
            edit("A line\nand " + std::string(5000, 'x') + "END", "a field");
            for (const char* text : { "\"said\"", "null", " null ", "\"\"", "\"", "plain" })
            {
                edit(text, "a field", false, false);
                edit(text, "a field");
            }
            settle([&] { unity.SetMember(id, label, "\"\"said\"\""); });
            enter([&] { key(ImGuiKey_End); key(ImGuiKey_LeftArrow); io.AddInputCharacter('!'); });
            CHECK_MSG(inGame() == "\"said!\"", "'!' in front of the closing quote left |" + inGame() + "|");
            const auto reference = [&] { return game.App.Process()->ReadPointer(field).value_or(1); };
            enter([&] { io.AddInputCharactersUTF8("null"); });
            CHECK_MSG(reference() == 0, "null typed over a text is not a null reference: |" + inGame() + "|");
            for (const bool menu : { false, true })
                enter([] {}, true, menu);
            CHECK_MSG(reference() == 0, "Enter without a change made a text of a null reference: |" + inGame() + "|");
            // behind another edit, so that nothing kept from that one fits this text
            settle([&] { unity.SetMember(id, label, "\"\"said\"\""); });
            enter([] {}, true, true);
            CHECK_MSG(inGame() == "\"said\"", "\"Change...\" and Enter left |" + inGame() + "|");
            (*game.Window).*Private(FieldsTag{}) = false;
            (*game.Window).*Private(PropertiesTag{}) = true;
            edit("A short text", "a property");
            edit("A" + std::string(300, 'x') + "END", "a property");
            std::string dots;
            for (int i = 0; i < 400; ++i)
                dots += "\xE6\xBC\xA2";
            edit(dots + "...", "a property");
            // the target hands out 1,024 characters of a getter's text, so there is no whole text to start from
            edit("A" + std::string(1500, 'x') + "END", "a property", true);
            for (const char* text : { "\"said\"", "null", " null ", "\"\"", "\"", "plain" })
            {
                edit(text, "a property", false, false);
                edit(text, "a property");
            }
        }

        // What a paused game does not answer fails once and then waits for the user, instead of failing again on every frame.
        void SceneListWaitsAfterAFailure(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--il2cpp --il2cpp-scene");
            if (!game.Window)
                return;
            Target::UnityExplorer& unity = game.Unity();
            const std::uint64_t paused = game.App.Evaluate(target.stem().string() + ".g_il2cppPaused").value_or(0);
            const auto pause = [&](std::int32_t on)
                {
                    CHECK(game.App.Process()->Write(paused, &on, sizeof(on)).Ok());
                    ::Sleep(100);
                };
            const auto shots = [&](int count)
                {
                    std::string text;
                    for (int i = 0; i < count; ++i)
                        text = game.Shot();
                    return text;
                };
            const auto failures = []
                {
                    int count = 0;
                    for (const LogEntry& entry : RuntimeLog::Entries())
                        count += entry.Level == LogLevel::Warning && entry.Message.find("Could not read the") != std::string::npos;
                    return count;
                };
            // the scenes, and the objects of the first one, that are drawn open and not read
            const auto unread = [&]
                {
                    std::string names;
                    const Target::UnityTree tree = unity.Tree();
                    for (const Target::UnityScene& scene : tree.Scenes)
                        names += scene.RootsLoaded ? "" : " " + scene.Name;
                    for (const Target::UnityNode& node : tree.Nodes)
                        names += node.Parent >= 0 || node.ChildCount == 0 || node.ChildrenLoaded ? "" : " " + node.Name;
                    return names;
                };
            // Read without the window, then the game stops answering and the window asks for what is open.
            const auto stall = [&]
                {
                    unity.ReadScenes();
                    game.Settle();
                    unity.ExpandScene(0);
                    game.Settle();
                    pause(1);
                    shots(20);
                    CHECK(unity.State().Busy && !unread().empty());
                };

            stall();
            unity.Cancel();
            shots(50);
            const int before = failures();
            std::string text = shots(50);
            CHECK_MSG(failures() == before, "50 frames of a paused game asked and failed " + std::to_string(failures() - before) + " times");
            CHECK_MSG(text.find("Read Again") != std::string::npos, "nothing offers to read it again");
            pause(0);
            // the links are the only items here that show a hand; from below, as what a click reads moves the rest down
            ImGuiIO& io = ImGui::GetIO();
            const ImGuiWindow* window = ImGui::FindWindowByName(ICON_FA_DICE_D6 "  Mono / .NET###mono");
            CHECK(window);
            for (float y = 940.0f; window && y > 60.0f && !unread().empty(); y -= 6.0f)
            {
                io.AddMousePosEvent(window->Pos.x + 90.0f, window->Pos.y + y);
                shots(2);
                if (ImGui::GetMouseCursor() != ImGuiMouseCursor_Hand)
                    continue;
                for (const bool down : { true, false })
                {
                    io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
                    game.Shot();
                }
                game.Draw();
            }
            io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            CHECK_MSG(unread().empty(), "not read after a click on every Read Again:" + unread());

            // A new search drops what waits as Stop does, but the user did not stop it: it is read without a click.
            stall();
            unity.Search({ "Game.Health", "", false });
            pause(0);
            game.Draw();
            text = game.Draw();
            CHECK_MSG(unread().empty() && text.find("Read Again") == std::string::npos, "not read after a search:" + unread());
        }

        struct CallTag {};
        struct DrainBlockTag {};
        constexpr auto Private(CallTag);
        constexpr auto Private(DrainBlockTag);
        template struct Reach<CallTag, &Target::MonoBridge::m_call>;
        template struct Reach<DrainBlockTag, &Target::RemoteCall::m_drainBlock>;

        // Without the block for its lists (the game had no memory for a new one) no class can be read. Asking again on every frame may not take a page each time.
        void UnreadableListsTakeNoMemory(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--il2cpp --il2cpp-scene");
            if (!game.Window)
                return;
            Target::MonoBridge& bridge = game.App.Mono();
            const std::uint64_t klass = bridge.ClassDetails("Game.Health")->Handle;
            game.Settle();
            (bridge.*Private(CallTag{})).*Private(DrainBlockTag{}) = 0;
            const auto taken = [&](const std::function<void()>& ask)
                {
                    const auto used = [&]
                        {
                            PROCESS_MEMORY_COUNTERS_EX memory{ sizeof(memory) };
                            ::GetProcessMemoryInfo(game.Info.hProcess, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
                            return static_cast<long long>(memory.PrivateUsage / 1024);
                        };
                    const long long before = used();
                    for (int i = 0; i < 100; ++i)
                    {
                        ask();
                        game.Settle();
                    }
                    return used() - before;
                };
            const long long shown = taken([&] { game.Unity().CachedLayout(klass); });
            const long long asked = taken([&] { bridge.LayoutOf(klass); });
            CHECK_MSG(shown < 1024 && asked < 1024, "a class whose lists cannot be read, shown 100 times, took " + std::to_string(shown) + " KB of the game's memory, asked for by a script " + std::to_string(asked) + " KB");
        }

        struct LayoutsTag {};
        struct StateLockTag {};
        constexpr auto Private(LayoutsTag);
        constexpr auto Private(StateLockTag);
        template struct Reach<LayoutsTag, &Target::UnityExplorer::m_layouts>;
        template struct Reach<StateLockTag, &Target::UnityExplorer::m_stateLock>;

        // Each single step lets the game run for a moment. A shown class that is not read yet may not hold the window for the time limit of a call after each.
        void SteppingDoesNotHoldTheWindow(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            Target::MonoBridge& bridge = game.App.Mono();
            std::string text;
            CHECK(game.App.Lua().RunWithResult("return tostring(manifold.mono.value('Game.Hero:s_main'))", "hero", text).Ok());
            const std::uint64_t hero = ParseDecimal(text).value_or(0);
            game.Open(hero, true);
            {
                std::lock_guard state(game.Unity().*Private(StateLockTag{}));
                (game.Unity().*Private(LayoutsTag{})).clear();
            }
            (bridge.*Private(CallTag{})).SetTimeout(std::chrono::milliseconds(1000));
            const Target::Process& process = *game.App.Process();
            bridge.SetPauseCheck([] { return true; });
            CHECK(process.Suspend());
            std::string held;
            for (int stop = 0; stop <= 4; ++stop)
            {
                double longest = 0;
                for (int i = 0; i < 10; ++i)
                {
                    const auto from = std::chrono::steady_clock::now();
                    game.Shot();
                    longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
                }
                if (stop && longest > 500)
                    held += Format(" step %d: %.0f ms", stop, longest);
                CHECK(process.Resume());
                ::Sleep(1);
                CHECK(process.Suspend());
            }
            CHECK_MSG(held.empty(), "with a limit of 1000 ms for a call, a single step holds the window:" + held);
            const int id = game.Unity().Inspect(hero, true);
            game.Settle();
            const auto opened = game.Unity().Inspection(id);
            CHECK_MSG(opened && opened->Title == "Game.Hero", "an object opened while the debugger holds the game is named \"" + (opened ? opened->Title : "") + "\"");
            CHECK(process.Resume());
        }

        // The Mono window asks for the code of a method when it draws its row. A game the debugger holds is asked again once it runs.
        void MethodsOfAHeldGameAreAskedAgain(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            Target::MonoBridge& bridge = game.App.Mono();
            (bridge.*Private(CallTag{})).SetTimeout(std::chrono::milliseconds(1000));
            CHECK(bridge.ClassDetails("Game.Hero").has_value());
            const Target::Process& process = *game.App.Process();
            bridge.SetPauseCheck([] { return true; });
            CHECK(process.Suspend());
            game.Window->ShowClass("Game.Hero");
            std::string text;
            for (int i = 0; i < 5; ++i)
                text = game.Shot();
            CHECK_MSG(text.find("TakeDamage") != std::string::npos, "the Mono window does not show the methods of the class");
            CHECK(process.Resume());
            bridge.SetPauseCheck({});
            for (int i = 0; i < 5; ++i)
                text = game.Shot();
            const std::uint64_t address = bridge.AddressOf("Game.Hero:TakeDamage").value_or(0);
            CHECK_MSG(address && text.find(Hex(address)) != std::string::npos, "a method drawn while the debugger held the game has no address after the game runs again");
        }

        // The same for a game that the user has paused, without a debugger.
        void MethodsOfAPausedGameAreAskedAgain(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            Target::MonoBridge& bridge = game.App.Mono();
            (bridge.*Private(CallTag{})).SetTimeout(std::chrono::milliseconds(1000));
            CHECK(bridge.ClassDetails("Game.Hero").has_value());
            CHECK(game.App.SetPaused(true).Ok());
            game.Window->ShowClass("Game.Hero");
            for (int i = 0; i < 5; ++i)
                game.Shot();
            CHECK(game.App.SetPaused(false).Ok());
            ::Sleep(100);
            std::string text;
            for (int i = 0; i < 5; ++i)
                text = game.Shot();
            const std::uint64_t address = bridge.AddressOf("Game.Hero:TakeDamage").value_or(0);
            CHECK_MSG(address && text.find(Hex(address)) != std::string::npos, "a method drawn while the user had paused the game has no address after the game runs again");
        }

        // A class picked in the Mono window while the debugger holds the game, whose members are not read yet: they are read once it runs.
        void ClassPickedInAHeldGameIsReadLater(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            Target::MonoBridge& bridge = game.App.Mono();
            (bridge.*Private(CallTag{})).SetTimeout(std::chrono::milliseconds(1000));
            const Target::Process& process = *game.App.Process();
            bridge.SetPauseCheck([] { return true; });
            CHECK(process.Suspend());
            game.Window->ShowClass("Game.Hero");
            const auto start = std::chrono::steady_clock::now();
            game.Shot();
            const long long took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            CHECK_MSG(took < 900, "a class picked in the Mono window waits " + std::to_string(took) + " ms for the held game, which is its time limit");
            CHECK(process.Resume());
            bridge.SetPauseCheck({});
            ::Sleep(100);
            std::string text;
            for (int i = 0; i < 5; ++i)
                text = game.Shot();
            CHECK_MSG(text.find("TakeDamage") != std::string::npos, "a class picked while the debugger held the game shows no methods after the game runs again");
        }

        // Between a step and its stop the game seems to run. The class shown is not asked for its members then, nor for the code of its methods: the call would meet the stop.
        void StepsDoNotAskForTheClassShown(const std::filesystem::path& target, bool read)
        {
            for (const bool inProcess : { false, true })
            {
                const std::string label = std::string(inProcess ? "in-process debugger, " : "Windows debugger, ") + (read ? "a class read before the break: " : "a class picked at the break: ");
                UnityGame game(target, L"--mono-api");
                if (!game.Window)
                    return;
                (game.App.Mono().*Private(CallTag{})).SetTimeout(std::chrono::milliseconds(1000));
                game.Config.UseInProcessDebugger = inProcess;
                Debug::Debugger& debugger = game.App.Debugger();
                const auto broken = [&]
                    {
                        for (int i = 0; i < 300 && !debugger.Broken(); ++i)
                            ::Sleep(10);
                        return debugger.Broken();
                    };
                if (read)
                    CHECK(game.App.Mono().ClassDetails("Game.Hero").has_value());
                CHECK_MSG(game.App.EnsureDebugger().Ok() && debugger.BreakNow().Ok() && broken(), label + "no break");
                game.Window->ShowClass("Game.Hero");
                game.Shot();
                double longest = 0;
                int steps = 0;
                for (; steps < 200 && longest < 500 && broken(); ++steps)
                {
                    debugger.Resume(Debug::ResumeMode::StepInto);
                    const auto from = std::chrono::steady_clock::now();
                    game.Shot();
                    longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
                }
                CHECK_MSG(longest < 500, label + Format("with a limit of 1000 ms for a call, step %d holds the window for %.0f ms", steps, longest));
                CHECK_MSG(steps > 10, label + Format("only %d steps", steps));
                debugger.Detach();
            }
        }

        struct ClassShapeTag {};
        constexpr auto Private(ClassShapeTag);
        template struct Reach<ClassShapeTag, &Target::UnityExplorer::m_classShape>;

        // An object opened while the game is held is read once it runs, without another click. It is the first the explorer is asked for:
        // what it learns once about the runtime waits for the game too.
        void ObjectOpenedInAHeldGameIsReadLater(const std::filesystem::path& target, bool byUser)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            std::string hero;
            CHECK(game.App.Lua().RunWithResult("return tostring(manifold.mono.value('Game.Hero:s_main'))", "hero", hero).Ok());
            game.Draw();
            if (!byUser)
                game.App.Mono().SetPauseCheck([] { return true; });
            CHECK(byUser ? game.App.SetPaused(true).Ok() : game.App.Process()->Suspend());
            const std::string holder = byUser ? "the user had paused the game" : "the debugger held the game";
            const auto start = std::chrono::steady_clock::now();
            game.Shot([&] { (*game.Window.*Private(OpenObjectTag{}))(ParseDecimal(hero).value_or(0), true, true); });
            for (int i = 0; i < 10; ++i)
                game.Shot();
            const long long took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            CHECK_MSG(took < 3000, "eleven frames took " + std::to_string(took) + " ms after an object was opened while " + holder);
            CHECK(byUser ? game.App.SetPaused(false).Ok() : game.App.Process()->Resume());
            if (!byUser)
                game.App.Mono().SetPauseCheck({});
            game.Draw();
            CHECK_MSG(game.Draw().find("health") != std::string::npos,
                "an object opened while " + holder + " shows no fields after the game runs again");
            game.Settle();
            CHECK_MSG((game.Unity().*Private(ClassShapeTag{})).Ready, "the explorer, first used while " + holder + ", never learns how the runtime keeps its classes");
        }

        // An object opened at a break is not read between a step and its stop.
        void StepsDoNotReadTheObjectShown(const std::filesystem::path& target)
        {
            for (const bool inProcess : { false, true })
            {
                const std::string label = std::string(inProcess ? "in-process debugger, " : "Windows debugger, ") + "an object opened at the break: ";
                UnityGame game(target, L"--mono-api");
                if (!game.Window)
                    return;
                std::string hero;
                CHECK(game.App.Lua().RunWithResult("return tostring(manifold.mono.value('Game.Hero:s_main'))", "hero", hero).Ok());
                game.Unity().ReadScenes();
                game.Settle();
                (game.App.Mono().*Private(CallTag{})).SetTimeout(std::chrono::milliseconds(1000));
                game.Config.UseInProcessDebugger = inProcess;
                Debug::Debugger& debugger = game.App.Debugger();
                const auto broken = [&]
                    {
                        for (int i = 0; i < 300 && !debugger.Broken(); ++i)
                            ::Sleep(10);
                        return debugger.Broken();
                    };
                CHECK_MSG(game.App.EnsureDebugger().Ok() && debugger.BreakNow().Ok() && broken(), label + "no break");
                game.Shot([&] { (*game.Window.*Private(OpenObjectTag{}))(ParseDecimal(hero).value_or(0), true, true); });
                game.Settle();
                game.Shot();
                double longest = 0;
                double job = 0;
                int steps = 0;
                for (; steps < 200 && longest < 500 && job < 500 && broken(); ++steps)
                {
                    debugger.Resume(Debug::ResumeMode::StepInto);
                    const auto from = std::chrono::steady_clock::now();
                    game.Shot();
                    longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
                    game.Settle();
                    job = std::max(job, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
                }
                CHECK_MSG(longest < 500 && job < 500, label + Format("with a limit of 1000 ms for a call, step %d holds the window for %.0f ms and the explorer for %.0f ms", steps, longest, job));
                CHECK_MSG(steps > 10, label + Format("only %d steps", steps));
                debugger.Detach();
            }
        }

        // An edit takes away the message that stands there when the user makes it, not one that comes while it waits.
        void EditKeepsTheMessageBeforeIt(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            Target::UnityExplorer& unity = game.Unity();
            std::string hero;
            CHECK(game.App.Lua().RunWithResult("return tostring(manifold.mono.value('Game.Hero:s_main'))", "hero", hero).Ok());
            const int id = unity.Inspect(ParseDecimal(hero).value_or(0), true);
            game.Settle();
            const auto shown = unity.Inspection(id);
            int health = -1;
            for (std::size_t i = 0; shown && shown->Layout && i < shown->Layout->Members.size(); ++i)
                health = shown->Layout->Members[i].Name == "health" ? static_cast<int>(i) : health;
            CHECK(health >= 0);
            const auto behind = [&](const char* what, const std::function<void()>& fails)
                {
                    std::atomic<bool> go = false;
                    unity.RunForScript("Busy", [&] { while (!go) ::Sleep(1); return Status::Success(); });
                    fails();
                    unity.SetMember(id, health, "99");
                    go = true;
                    game.Settle();
                    CHECK_MSG(!unity.State().Error.empty(), std::string("no frame shows the message of ") + what + ", an edit that waited behind it took it away");
                };
            behind("an edit that failed", [&] { unity.SetMember(id, health, "no number"); });
            behind("a reading that failed", [&] { unity.ReadScenes(); });
        }

        struct DoSearchTag {};
        constexpr auto Private(DoSearchTag);
        template struct Reach<DoSearchTag, &Target::UnityExplorer::DoSearch>;

        // A search that a new one ended does not show its rest as the result of the new one, which still waits.
        void EndedSearchLeavesTheNewOneWaiting(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            Target::UnityExplorer& unity = game.Unity();
            Target::UnitySearchResult during;
            CHECK(unity.RunForScript("A search that a new one ended", [&]
                {
                    unity.Search({ "Game.Hero", "", false });
                    (unity.*Private(DoSearchTag{}))({ "Game.Stats", "", false });
                    during = unity.SearchResult();
                    return Status::Success();
                })->Wait(std::chrono::seconds(20)).Ok());
            CHECK_MSG(during.Running && during.Request.ClassName == "Game.Hero", "while the search for Game.Hero waits, the ended one for " + during.Request.ClassName + " is shown" + (during.Done ? " as done" : ""));
            game.Settle();
            CHECK(unity.SearchResult().Done && unity.SearchResult().Request.ClassName == "Game.Hero");
        }

        // A type whose description ran over the time limit is read again with its class, not kept without a name.
        void LateTypeIsReadAgain(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            Target::MonoBridge& bridge = game.App.Mono();
            const std::uint64_t hold = game.App.Evaluate(target.stem().string() + ".g_monoTypeHold").value_or(0);
            const auto set = [&](std::int32_t on) { CHECK(hold && game.App.Process()->Write(hold, &on, sizeof(on)).Ok()); };
            const std::uint64_t klass = bridge.ClassDetails("Game.Hero")->Handle;
            const auto read = [&](int milliseconds)
                {
                    (bridge.*Private(CallTag{})).SetTimeout(std::chrono::milliseconds(milliseconds));
                    game.Unity().CachedLayout(klass);
                    game.Settle();
                };
            set(1);
            read(300);
            set(0);
            ::Sleep(200);
            read(5000);
            const auto layout = game.Unity().CachedLayout(klass);
            CHECK(layout && layout->Members.size() == 12);
            std::string unnamed;
            for (std::size_t i = 0; layout && i < layout->Members.size(); ++i)
                unnamed += layout->Members[i].Kind == Target::MonoMemberKind::Field && layout->Members[i].Type.Name.empty() ? " " + layout->Members[i].Name : "";
            CHECK_MSG(unnamed.empty(), "a class read again after one late answer keeps fields without a type for good:" + unnamed);
        }

        struct Il2MethodTag {};
        constexpr auto Private(Il2MethodTag);
        template struct Reach<Il2MethodTag, static_cast<std::uint64_t (Target::UnityExplorer::*)(std::string_view, std::string_view, std::initializer_list<const char*>)>(&Target::UnityExplorer::Il2Method)>;

        // A method is called with the arguments it was looked up for. While the game does not answer, none is found, and it is looked up again.
        void MethodOfAStillGameIsNotGuessed(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--il2cpp --il2cpp-scene");
            if (!game.Window)
                return;
            Target::UnityExplorer& unity = game.Unity();
            unity.ReadScenes();
            game.Settle();
            CHECK(game.App.Mono().ClassDetails("UnityEngine.GameObject"));
            const auto find = [&](const char* parameter)
                {
                    std::uint64_t method = 0;
                    CHECK(unity.RunForScript("A method", [&] { method = (unity.*Private(Il2MethodTag{}))("UnityEngine.GameObject", "SetActive", { parameter }); return Status::Success(); })->Wait(std::chrono::seconds(20)).Ok());
                    return method;
                };
            Target::RemoteCall& call = game.App.Mono().*Private(CallTag{});
            call.SetTimeout(std::chrono::milliseconds(300));
            CHECK(game.App.Process()->Suspend());
            const std::uint64_t still = find("System.String");
            find("System.Boolean");
            CHECK(game.App.Process()->Resume());
            call.SetTimeout(std::chrono::milliseconds(5000));
            ::Sleep(200);
            CHECK_MSG(!still && !find("System.String"), "SetActive with a text, which no game has, looked up while the game stands still is SetActive(bool)" + std::string(find("System.String") ? ", and stays so" : ""));
            CHECK_MSG(find("System.Boolean"), "SetActive(bool), looked up while the game stands still, is missing for good");
        }

        struct FieldMenuTag {};
        constexpr auto Private(FieldMenuTag);
        template struct Reach<FieldMenuTag, &UI::UnrealWindow::FieldMenu>;

        // The menu of a property hands out its offset symbol only when that leads back to it.
        void OffsetSymbolOfAnotherProperty()
        {
            Settings settings;
            Engine engine(settings);
            engine.Unreal().Config().AutoStart = false;
            FakeUnreal::Builder builder;
            Target::UnrealRuntime runtime;
            CHECK(builder.Build() && engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok() && runtime.Resolve(engine.Process(), Target::UnrealConfig{}, true, nullptr).Ok());
            const auto health = runtime.FindField(builder.Fake.Actor, "Health");
            CHECK(health);
            if (!health)
                return;
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            UI::UnrealWindow window(workspace);
            static std::string clipboard; // stands in for the user's
            ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { clipboard += std::string(text) + "\n"; };
            ImGuiIO& io = ImGui::GetIO();
            io.DeltaTime = 0.2f;
            // Points at and clicks every line of the menu; what it showed, and what it copied.
            const auto use = [&](const Target::UnrealField& field)
                {
                    std::string text;
                    clipboard.clear();
                    const auto frame = [&]
                        {
                            frames.Frame([&] {
                                ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
                                ImGui::SetNextWindowSize(ImVec2(600.0f, 300.0f));
                                ImGui::Begin("menu");
                                ImGui::LogToBuffer();
                                (window.*Private(FieldMenuTag{}))(runtime, field);
                                text += ImGui::GetCurrentContext()->LogBuffer.c_str();
                                ImGui::LogFinish();
                                ImGui::End();
                            });
                        };
                    for (float y = 20.0f; y < 160.0f; y += 8.0f)
                    {
                        io.AddMousePosEvent(60.0f, y);
                        for (int i = 0; i < 4; ++i)
                            frame();
                        for (const bool down : { true, false })
                        {
                            io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
                            frame();
                        }
                    }
                    return text;
                };
            const std::string own = use(*health);
            CHECK_MSG(clipboard.find("Actor_Health\n") != std::string::npos && clipboard.find("200\n") != std::string::npos && own.find("in every session") != std::string::npos, "the menu of Health copied: " + clipboard);
            Target::UnrealField other = *health; // as if another property were written alike
            other.Offset += 8;
            const std::string alike = use(other);
            CHECK_MSG(clipboard.find("Actor_Health\n") == std::string::npos && clipboard.find("208\n") != std::string::npos, "the menu of a property at 208 copied the symbol of the one at 200: " + clipboard);
            CHECK_MSG(alike.find("stands for another property or for none") != std::string::npos, "the menu does not say why it hands out no symbol");
        }

        struct AgentTag {};
        struct MailboxTag {};
        struct RequestTag {};
        struct CapacityTag {};
        struct AgentProcessTag {};
        constexpr auto Private(AgentTag);
        constexpr auto Private(MailboxTag);
        constexpr auto Private(RequestTag);
        constexpr auto Private(CapacityTag);
        constexpr auto Private(AgentProcessTag);
        template struct Reach<AgentTag, &Target::UnityExplorer::m_agent>;
        template struct Reach<MailboxTag, &Target::AgentLink::m_mailbox>;
        template struct Reach<RequestTag, &Target::AgentLink::m_request>;
        template struct Reach<CapacityTag, &Target::AgentLink::m_capacity>;
        template struct Reach<AgentProcessTag, &Target::AgentLink::m_process>;

        // Stands in for the managed agent, which the Mono test game cannot run: its mailbox in the game, and a thread that answers
        // the native calls of a request while the game runs frames, as Agent.Tick does. They run on a thread of their own in the game.
        struct FakeAgent
        {
            std::shared_ptr<Target::Process> Process;
            Target::RemoteCall Main;
            std::uint64_t Box = 0;
            std::uint64_t Request = 0;
            std::uint64_t Response = 0;
            std::atomic<bool> Frames = true;
            std::atomic<std::uint64_t> StopBefore = 0; // the game stops running frames when a request comes that calls this
            std::atomic<int> Ran = 0;
            std::atomic<int> Every = 2; // milliseconds from one frame to the next
            std::atomic<bool> Ended = false;
            std::thread Thread;

            explicit FakeAgent(UnityGame& game) : Process(game.App.Process())
            {
                using namespace Target::AgentProtocol;
                Box = Process->Allocate(0x1000, PAGE_READWRITE).ValueOr(0);
                Request = Process->Allocate(0x10000, PAGE_READWRITE).ValueOr(0);
                Response = Process->Allocate(0x1000, PAGE_READWRITE).ValueOr(0);
                CHECK(Box && Request && Response && Main.Start(Process).Ok());
                Set(kOffState, kStateHooked);
                Process->Write(Box + kOffResponse, &Response, static_cast<std::size_t>(Process->PointerSize()));
                CHECK(game.Unity().RunForScript("The agent", [&]
                    {
                        auto& agent = game.Unity().*Private(AgentTag{});
                        agent = std::make_unique<Target::AgentLink>(game.App.Mono());
                        (*agent).*Private(MailboxTag{}) = Box;
                        (*agent).*Private(RequestTag{}) = Request;
                        (*agent).*Private(CapacityTag{}) = 0x10000;
                        (*agent).*Private(AgentProcessTag{}) = Process;
                        return Status::Success();
                    })->Wait(std::chrono::seconds(20)).Ok());
                Thread = std::thread([this] { Run(); });
            }

            ~FakeAgent()
            {
                Ended = true;
                Thread.join();
                Set(Target::AgentProtocol::kOffState, Target::AgentProtocol::kStateIdle);
                Main.Stop();
            }

            std::uint32_t Get(std::uint32_t offset) const
            {
                std::uint32_t value = 0;
                Process->ReadExact(Box + offset, &value, sizeof(value));
                return value;
            }

            void Set(std::uint32_t offset, std::uint32_t value) const { Process->Write(Box + offset, &value, sizeof(value)); }

            void Run()
            {
                using namespace Target::AgentProtocol;
                std::uint32_t last = 0;
                for (std::uint64_t next = 0; !Ended; ::Sleep(2))
                {
                    if (!Frames || ::GetTickCount64() < next)
                        continue;
                    next = ::GetTickCount64() + static_cast<std::uint64_t>(Every);
                    Set(kOffFrames, Get(kOffFrames) + 1);
                    const std::uint32_t seq = Get(kOffRequestSeq);
                    if (seq == last)
                        continue;
                    std::uint32_t head[3] = {};
                    std::uint64_t call[5] = {};
                    Process->ReadExact(Request, head, sizeof(head));
                    Process->ReadExact(Request + sizeof(head), call, sizeof(call));
                    if (StopBefore && call[0] == StopBefore)
                    {
                        StopBefore = 0;
                        Frames = false;
                        continue;
                    }
                    const bool native = head[0] == 1 && head[1] == Native;
                    std::uint64_t value = 0;
                    const bool ran = native && Main.Call(call[0], call[1], call[2], call[3], call[4], value).Ok();
                    Ran += ran;
                    const std::uint32_t answer[6] = { 1, head[1], ran ? 0u : 1u, 8, static_cast<std::uint32_t>(value), static_cast<std::uint32_t>(value >> 32) };
                    Process->Write(Response, answer, sizeof(answer));
                    Set(kOffResponseSize, sizeof(answer));
                    Set(kOffDoneSeq, last = seq);
                }
            }
        };

        // The game does not answer for Fight, the second constant of an IL2CPP enum: it has no value, not 0, until it does.
        void UnansweredIl2CppConstantHasNoValue(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--il2cpp --il2cpp-scene");
            if (!game.Window)
                return;
            const auto hold = [&](std::int32_t on)
                {
                    CHECK(game.App.Process()->Write(game.App.Evaluate(target.stem().string() + ".g_il2cppConstantHold").value_or(0), &on, sizeof(on)).Ok());
                };
            const auto names = [&]
                {
                    std::string text;
                    CHECK(game.App.Lua().RunWithResult("local t = {} for i, e in ipairs(manifold.mono.enum('Game.Mode') or {}) do t[i] = e.name .. '=' .. e.value end return table.concat(t, ' ')", "enum", text).Ok());
                    return text;
                };
            hold(1);
            const std::string unanswered = names();
            hold(0);
            CHECK_MSG(unanswered == "Idle=0", "an IL2CPP enum has a constant the game did not answer for (right is Fight=1): " + unanswered);
            std::string later;
            for (int i = 0; i < 100 && (later = names()) != "Idle=0 Fight=1 Flee=2"; ++i)
                ::Sleep(20);
            CHECK_MSG(later == "Idle=0 Fight=1 Flee=2", "once the game answers, the enum is " + later);
        }

        // A constant that the game did not answer for has no value: not 0, and not what the late answer for one before it left.
        void UnansweredConstantHasNoValue(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            Target::UnityExplorer& unity = game.Unity();
            FakeAgent agent(game);
            const auto symbol = [&](const std::string& export_) { return game.App.Evaluate(target.stem().string() + export_).value_or(0); };
            const std::uint64_t keys = game.App.Process()->ReadPointer(symbol(".g_apiKeysClass")).value_or(0);
            agent.StopBefore = symbol(".mono_field_static_get_value");
            unity.CachedLayout(keys);
            for (int i = 0; i < 500 && agent.Frames; ++i)
                ::Sleep(10);
            CHECK_MSG(!agent.Frames, "the explorer asked for no constant of the enum");
            ::Sleep(4000); // the explorer waits 3 s for the first one, and shorter for those behind it
            agent.Frames = true;
            game.Settle();
            std::shared_ptr<const Target::MonoClassLayout> layout;
            for (int i = 0; i < 500 && !(layout = unity.CachedLayout(keys)); ++i)
                ::Sleep(10);
            CHECK(layout);
            std::string wrong;
            for (std::size_t i = 0; layout && i < layout->EnumValues.size(); ++i)
            {
                const Target::MonoEnumValue& entry = layout->EnumValues[i];
                if (entry.Name != "Key" + std::to_string(entry.Value - 1000))
                    wrong += " " + entry.Name + " = " + std::to_string(entry.Value);
            }
            CHECK_MSG(wrong.empty(), "constants the game did not answer for are shown with a value (right is Key0 = 1000 and so on):" + wrong);
        }

        // On Mono the statics and constants of a class are read by the agent, on the game's main thread. A game that runs no frames
        // (paused in the background) does not answer it, before a request or in the middle of one.
        void ClassReadWithoutFrames(const std::filesystem::path& target)
        {
            for (const char* stopped : { "", ".mono_class_vtable", ".mono_field_static_get_value" })
            {
                UnityGame game(target, L"--mono-api");
                if (!game.Window)
                    return;
                Target::UnityExplorer& unity = game.Unity();
                Target::MonoBridge& bridge = game.App.Mono();
                const std::string name = *stopped ? std::string("stopped before ") + (stopped + 1) : "stopped before the first request";
                std::string text;
                CHECK(game.App.Lua().RunWithResult("return tostring(manifold.mono.value('Game.Hero:s_main'))", "hero", text).Ok());
                game.Open(ParseDecimal(text).value_or(0), true);
                {
                    std::lock_guard state(unity.*Private(StateLockTag{}));
                    (unity.*Private(LayoutsTag{})).clear();
                }
                FakeAgent agent(game);
                const auto symbol = [&](const std::string& export_) { return game.App.Evaluate(target.stem().string() + export_).value_or(0); };
                const auto steps = [&]
                    {
                        std::int32_t value = 0;
                        CHECK(game.App.Process()->ReadExact(symbol(".g_monoFieldSteps"), &value, sizeof(value)));
                        return value;
                    };
                if (*stopped)
                    agent.StopBefore = symbol(stopped);
                else
                    agent.Frames = false;
                const std::uint64_t hero = bridge.ClassDetails("Game.Hero")->Handle;
                const std::uint64_t side = bridge.ClassDetails("Game.Side")->Handle;
                Target::MonoTypeInfo type; // Hero as a struct: one with static fields, as those of Unity are
                type.Code = type.ValueCode = Target::MonoTypeCode::ValueType;
                type.Class = hero;
                type.ValueType = true;
                type.Size = 32;
                const std::uint8_t bytes[32] = {};
                double longest = 0;
                Target::MonoShown shown;
                // The window with the inspector of a Hero, and what else shows its class.
                const auto draw = [&](int milliseconds, const std::function<bool()>& until = {})
                    {
                        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
                        while (std::chrono::steady_clock::now() < end && !(until && until()))
                        {
                            const auto from = std::chrono::steady_clock::now();
                            game.Frames.Frame([&] {
                                ImGui::SetNextWindowSize(ImVec2(1500.0f, 950.0f));
                                game.Window->Draw();
                                shown = unity.Format(type, bytes, sizeof(bytes));
                            });
                            longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
                            ::Sleep(10);
                        }
                    };
                draw(6000);
                CHECK(!agent.Frames);
                const std::uint32_t asked = agent.Get(Target::AgentProtocol::kOffRequestSeq);
                const int before = steps();
                draw(1000);
                std::printf("  %s: %d steps of a field walk in 1 s without frames, shown as %s\n", name.c_str(), steps() - before, shown.Text.c_str());
                CHECK_MSG(!shown.Pending, name + ": a struct with static fields shows no values while the game runs no frames, but " + shown.Text);
                CHECK_MSG(steps() == before, name + ": a class is read again and again while the game runs no frames: " + std::to_string(steps() - before) + " steps of a field walk in 1 s");
                CHECK_MSG(agent.Get(Target::AgentProtocol::kOffRequestSeq) == asked, name + ": " + std::to_string(agent.Get(Target::AgentProtocol::kOffRequestSeq) - asked) + " more requests while one waits");
                double waited = 0;
                for (int i = 0; i < 5; ++i)
                {
                    draw(50);
                    const auto from = std::chrono::steady_clock::now();
                    const auto other = unity.RunForScript("Another request", [] { return Status::Success(); });
                    CHECK(other->Wait(std::chrono::seconds(20)).Ok());
                    waited = std::max(waited, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
                }
                std::printf("  %s: another request waited up to %.0f ms, a frame of the window took up to %.0f ms\n", name.c_str(), waited, longest);
                CHECK_MSG(waited < 200, name + ": another request waits " + Format("%.0f ms", waited) + " for the class while the game runs no frames");
                CHECK_MSG(longest < 250, name + ": a frame of the window waits for the game: " + Format("%.0f ms", longest));

                agent.Frames = true;
                const auto missing = [&]
                    {
                        std::string none;
                        const auto layout = unity.CachedLayout(hero);
                        const auto names = unity.CachedLayout(side);
                        if (!names || names->EnumValues.size() != 2 || names->EnumValues[0].Value != 0 || names->EnumValues[1].Value != 1)
                            none += " Side";
                        int statics = 0;
                        for (std::size_t i = 0; layout && i < layout->Members.size(); ++i)
                        {
                            const Target::MonoMember& member = layout->Members[i];
                            if (member.Kind != Target::MonoMemberKind::Field || !member.Static)
                                continue;
                            ++statics;
                            if (!(member.Literal ? member.LiteralBytes == std::vector<std::uint8_t>{ 99, 0, 0, 0 } : member.StaticData != 0))
                                none += " Hero." + member.Name;
                        }
                        if (statics != 3)
                            none += " Hero";
                        return none;
                    };
                draw(8000, [&] { return missing().empty(); });
                CHECK_MSG(missing().empty(), name + ": read incomplete while the game ran no frames, and not again once it does:" + missing());
                draw(500);
                const std::uint32_t requests = agent.Get(Target::AgentProtocol::kOffRequestSeq);
                CHECK_MSG(agent.Get(Target::AgentProtocol::kOffDoneSeq) == requests && agent.Ran == static_cast<int>(requests),
                    name + ": of " + std::to_string(requests) + " requests " + std::to_string(agent.Ran) + " calls ran, the last answered one is " + std::to_string(agent.Get(Target::AgentProtocol::kOffDoneSeq)));
                DWORD exit = 0;
                ::GetExitCodeProcess(game.Info.hProcess, &exit);
                CHECK_MSG(exit == STILL_ACTIVE, name + ": the game ended with " + Hex(exit, 8));
            }
        }

        // A game that stands, or runs a frame every few seconds as while it loads: the explorer waits for it once, not for every
        // constant and class behind the first one, and what is known of a class stays shown.
        void FewFramesHoldNothing(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            Target::UnityExplorer& unity = game.Unity();
            FakeAgent agent(game);
            const auto symbol = [&](const std::string& export_) { return game.App.Evaluate(target.stem().string() + export_).value_or(0); };
            const std::uint64_t keys = game.App.Process()->ReadPointer(symbol(".g_apiKeysClass")).value_or(0);
            const std::uint64_t side = game.App.Mono().ClassDetails("Game.Side")->Handle;
            const auto clock = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
            const auto names = [&](std::uint64_t klass) { const auto layout = unity.CachedLayout(klass); return layout ? static_cast<int>(layout->EnumValues.size()) : -1; };
            agent.StopBefore = symbol(".mono_field_static_get_value");
            double from = clock();
            names(keys);
            names(side);
            CHECK(unity.RunForScript("Another request", [] { return Status::Success(); })->Wait(std::chrono::seconds(60)).Ok());
            const double held = clock() - from;
            CHECK_MSG(held < 5.0, Format("two enums, one with 40 names, hold every other request for %.1f s when the game stops running frames meanwhile", held));

            agent.Every = 4000;
            agent.Frames = true;
            double hidden = 0;
            for (from = clock(); clock() - from < 10.0;)
            {
                const double before = clock();
                const bool known = names(keys) >= 0;
                ::Sleep(10);
                hidden += known ? 0.0 : clock() - before;
            }
            CHECK_MSG(hidden < 1.0, Format("with a frame every 4 s what is known of a class is hidden for %.1f of 10 s", hidden));

            agent.Every = 2;
            for (from = clock(); (names(keys) != 40 || names(side) != 2) && clock() - from < 10.0;)
                ::Sleep(10);
            CHECK_MSG(names(keys) == 40 && names(side) == 2, "once the game runs, the enums have " + std::to_string(names(keys)) + " of 40 and " + std::to_string(names(side)) + " of 2 names");
        }

        // The Mono test game has no agent, so its scene list is made here and reading the children of an object fails.
        void UnreadableChildrenKeepTheirCount(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            Target::UnityExplorer& unity = game.Unity();
            const auto made = unity.RunForScript("A scene", [&]
                {
                    Target::UnityTree& tree = unity.*Private(TreeTag{});
                    tree.Scenes.resize(1);
                    tree.Scenes[0].Name = "Main";
                    tree.Scenes[0].RootsLoaded = true;
                    tree.Scenes[0].Roots = { 0 };
                    tree.Nodes.resize(1);
                    tree.Nodes[0].Name = "Player";
                    tree.Nodes[0].ChildCount = 3;
                    tree.Read = true;
                    ++tree.Generation;
                    return Status::Success();
                });
            CHECK(made->Wait(std::chrono::seconds(20)).Ok());
            game.Draw();
            game.Settle();
            const std::string text = game.Draw();
            CHECK_MSG(!unity.State().Error.empty() && !unity.Tree().Nodes[0].ChildrenLoaded, "the children were read, so this shows nothing");
            const std::size_t at = text.find("Player");
            CHECK_MSG(text.find("Player  (3)") != std::string::npos && text.find("Read Again") != std::string::npos,
                "a GameObject whose three children could not be read shows " + (at == std::string::npos ? "nothing" : ReplaceAll(text.substr(at, 60), "\n", " | ")));
        }

        // CheckIl2CppScene does this on IL2CPP. The Mono test game has no agent, so here every request ends with an error.
        void EndedRequestLeavesTheNewOneWaiting(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            Target::UnityExplorer& unity = game.Unity();
            bool scene = false;
            bool object = false;
            const auto ended = unity.RunForScript("A request that Stop ended", [&]
                {
                    Target::UnityTree& tree = unity.*Private(TreeTag{});
                    tree.Scenes.resize(1);
                    tree.Nodes.resize(1);
                    unity.Cancel();
                    unity.ExpandScene(0);
                    (unity.*Private(ExpandSceneTag{}))(0);
                    scene = unity.Tree().Scenes[0].Loading;
                    unity.ExpandNode(0);
                    (unity.*Private(ExpandNodeTag{}))(0);
                    object = unity.Tree().Nodes[0].Loading;
                    return Status::Success();
                });
            CHECK(ended->Wait(std::chrono::seconds(20)).Ok());
            CHECK_MSG(scene && object, std::string("a request that Stop ended says that nothing reads the ") + (scene ? "" : "scene ") + (object ? "" : "GameObject ") + "that was asked for again");
            game.Settle();
        }

        // A thread static has no address in the storage that all threads share, so its menu may not offer one.
        void ThreadStaticHasNoAddress(const std::filesystem::path& target)
        {
            UnityGame game(target, L"--mono-api");
            if (!game.Window)
                return;
            const auto session = game.App.Mono().ClassDetails("Game.Session");
            CHECK(session);
            if (!session)
                return;
            game.Draw();
            game.Draw([&] { (*game.Window.*Private(OpenStaticsTag{}))(session->Handle); });
            game.Settle();
            const auto menu = [&](const char* field)
                {
                    (*game.Window).*Private(FilterTag{}) = field;
                    game.Draw();
                    game.PointAtValue();
                    for (const bool down : { false, true, false })
                    {
                        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, down);
                        game.Shot();
                    }
                    const std::string text = game.Shot();
                    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
                    game.Shot();
                    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
                    game.Draw();
                    return text;
                };
            const std::string shared = menu("s_shared");
            const std::string perThread = menu("s_perThread");
            CHECK_MSG(shared.find("222") != std::string::npos && shared.find("Copy the Value") != std::string::npos && shared.find("Add to the Address List") != std::string::npos,
                "no menu with an address for a static field: " + shared.substr(0, 400));
            CHECK_MSG(perThread.find("(thread static)") != std::string::npos, "a thread static does not say so");
            CHECK_MSG(perThread.find("Copy the Value") != std::string::npos && perThread.find("Add to the Address List") == std::string::npos,
                "the menu of a thread static offers an address in the shared storage");
            const auto tip = [&](const char* field)
                {
                    (*game.Window).*Private(FilterTag{}) = field;
                    game.Draw();
                    game.PointAtValue(0);
                    game.Shot();
                    const std::string text = game.Shot();
                    if (const std::size_t at = text.find(" in the static data"); at != std::string::npos)
                        return text.substr(text.rfind("offset 0x", at), at + 19 - text.rfind("offset 0x", at));
                    // Drawn before the value beside it, which has it in brackets.
                    const std::size_t at = text.find("thread static");
                    return at != std::string::npos && text[at - 1] != '(' ? text.substr(at, 13) : std::string();
                };
            CHECK_MSG(tip("s_shared").find("offset 0x4") != std::string::npos, "no offset for a static field: " + tip("s_shared"));
            CHECK_MSG(tip("s_perThread") == "thread static", "the tooltip of a thread static shows an offset or nothing: " + tip("s_perThread"));
        }

        // A workspace that draws what its scripts make.
        struct ScriptStage
        {
            Settings Options;
            Engine App{ Options };
            UiFrames Drawn;
            FakeShell Host;
            Workspace Window{ App, Host };

            void Frames(int count)
            {
                for (int i = 0; i < count; ++i)
                {
                    App.Tick();
                    Drawn.Frames(Window, 1);
                }
            }

            void Run(const std::string& script)
            {
                const Status ran = App.Lua().Run(script, "script stage");
                CHECK_MSG(ran.Ok(), ran.Text);
                Frames(3);
            }

            std::string Read(const std::string& expression)
            {
                std::string result;
                CHECK(App.Lua().RunWithResult("return tostring(" + expression + ")", "script stage", result).Ok());
                return result;
            }

            // The mouse on a point of a script form, from the corner of its client area.
            void Point(const std::string& form, float x, float y)
            {
                for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                {
                    if (window->Active && !window->ParentWindow && std::string(window->Name).rfind(form + "###scriptform", 0) == 0)
                        ImGui::GetIO().AddMousePosEvent(window->DC.CursorStartPos.x + x, window->DC.CursorStartPos.y + y);
                }
                Frames(2);
            }

            void Click(const std::string& form, float x, float y, ImGuiMouseButton button = ImGuiMouseButton_Left)
            {
                Point(form, x, y);
                for (const bool down : { true, false })
                {
                    ImGui::GetIO().AddMouseButtonEvent(button, down);
                    Frames(2);
                }
            }

            void Type(const char* text)
            {
                ImGui::GetIO().AddInputCharactersUTF8(text);
                Frames(2);
            }
        };

        // The `format` of a number or slider comes from a script or a form file and reaches printf.
        void ScriptFormats()
        {
            Settings settings;
            Engine engine(settings);
            UiFrames frames;
            FakeShell shell;
            UI::UiHost host(engine, shell);
            std::string id;
            CHECK(engine.Lua().RunWithResult("formats = manifold.ui.window.create('Formats') return tostring(formats.id)", "formats", id).Ok());
            const auto shows = [&](const std::string& widget, const std::string& format, const std::string& shown)
                {
                    CHECK(engine.Lua().Run("formats.clear() formats.add(" + widget + ", format = '" + format + "' })", "a widget").Ok());
                    std::string text;
                    frames.Frame([&] {
                        ImGui::SetNextWindowSize(ImVec2(600.0f, 300.0f));
                        ImGui::Begin("formats");
                        ImGui::LogToBuffer();
                        host.DrawContents(std::atoi(id.c_str()), nullptr);
                        text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                        ImGui::LogFinish();
                        ImGui::End();
                    });
                    CHECK_MSG(text.find("{ " + shown + " }") != std::string::npos, widget + " with the format " + format + " shows " + text + ", not " + shown);
                };
            const std::string number = "'number', { value = 7.5";
            const std::string slider = "'slider', { max = 10, value = 7.5";
            const std::string whole = "'slider', { max = 10, value = 7, integer = true";
            shows(number, "", "7.5");
            shows(number, "%.2f", "7.50");
            shows(number, "100%% %+08.3lf m", "100% +007.500 m");
            shows(slider, "", "7.50");
            shows(slider, "%.1f x", "7.5 x");
            shows(slider, "Level", "Level");
            shows(whole, "", "7");
            shows(whole, "%d%%", "7%");
            shows(whole, "%.1f x", "7 x");
            shows(whole, "Level", "Level 7");
            for (const char* wrong : { "%d", "%lld", "%.1f %.1f", "%%%", "100%", "%", "%5", "%y", "%s", "%n", "%*f", "%.*f", "%..1f", "%-5-f", "%99999999999f", "%0000000000000000000000000000000000000000.1f", "%d %s", "%5s" })
            {
                shows(number, wrong, "7.5");
                shows(slider, wrong, "7.50");
            }
            for (const char* wrong : { "100%", "%% %", "%d %", "%s", "%% %s", "%d %s", "%d %n", "%d %d" })
                shows(whole, wrong, "7");
        }

        void ScriptFormClicks()
        {
            ScriptStage stage;
            stage.Run(R"LUA(
                got = ''
                local form = createForm(false)
                form.Caption, form.Width, form.Height = 'Clicks', 500, 400
                local function place(control, name, top)
                    control.Left, control.Top, control.Width, control.Height = 10, top, 100, 40
                    control.OnClick = function() got = got .. name .. ' ' end
                    return control
                end
                local label = createLabel(form)
                label.AutoSize, label.Caption = false, 'a label'
                place(label, 'label', 10)
                local panel = place(createPanel(form), 'panel', 60)
                place(createImage(form), 'image', 110)
                place(createPaintBox(form), 'paintbox', 160)
                place(createButton(form), 'button', 210)
                place(createEdit(form), 'edit', 260)
                local menu = createPopupMenu(form)
                local item = createMenuItem(menu)
                item.Caption = 'an entry'
                menu.Items.add(item)
                menu.OnPopup = function() got = got .. 'menu ' end
                panel.PopupMenu = menu
                form.show())LUA");
            const auto after = [&](const char* what, const std::string& expected)
                {
                    const std::string got = stage.Read("got");
                    CHECK_MSG(got == expected, std::string(what) + ": the handlers got \"" + got + "\", not \"" + expected + "\"");
                    stage.Run("got = ''");
                };
            stage.Click("Clicks", 20.0f, 25.0f);
            after("a click on a label", "label ");
            stage.Click("Clicks", 20.0f, 75.0f);
            after("a click on a panel", "panel ");
            stage.Click("Clicks", 20.0f, 125.0f);
            after("a click on an image", "image ");
            stage.Click("Clicks", 20.0f, 175.0f);
            after("a click on a paint box", "paintbox ");
            stage.Click("Clicks", 20.0f, 225.0f);
            after("a click on a button", "button ");
            stage.Click("Clicks", 20.0f, 275.0f);
            stage.Click("Clicks", 20.0f, 25.0f);
            after("a click on a label while an edit has the keyboard", "label ");
            stage.Point("Clicks", 20.0f, 75.0f);
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            stage.Frames(2);
            stage.Point("Clicks", 20.0f, 25.0f);
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            stage.Frames(2);
            after("pressed on a panel, let go on a label", "");
            stage.Click("Clicks", 20.0f, 75.0f, ImGuiMouseButton_Right);
            after("a right click on a panel with a PopupMenu", "menu ");
        }

        // Disabled controls, and one that is enabled on a disabled panel.
        void ScriptFormDisabled()
        {
            ScriptStage stage;
            stage.Run(R"LUA(
                got = ''
                local form = createForm(false)
                form.Caption, form.Width, form.Height = 'Disabled', 500, 400
                local menu = createPopupMenu(form)
                local item = createMenuItem(menu)
                item.Caption = 'an entry'
                menu.Items.add(item)
                menu.OnPopup = function() got = got .. 'menu ' end
                local panel, inner = createPanel(form), nil
                inner = createLabel(panel)
                for i, control in ipairs({ createLabel(form), panel, inner }) do
                    control.AutoSize, control.Caption = false, 'text'
                    control.Left, control.Top, control.Width, control.Height = 10, i * 50 - 40, 100, 40
                    control.OnClick = function() got = got .. 'click ' end
                    control.OnDblClick = control.OnClick
                    control.PopupMenu = menu
                    control.Enabled = control == inner
                end
                inner.Left, inner.Top = 50, 0
                form.show())LUA");
            const auto after = [&](const char* what)
                {
                    CHECK_MSG(stage.Read("got").empty(), std::string(what) + " ran \"" + stage.Read("got") + "\"");
                    stage.Run("got = ''");
                };
            for (const auto& [what, x, y] : { std::tuple("a disabled label", 20.0f, 25.0f), { "a disabled panel", 20.0f, 75.0f }, { "a label on a disabled panel", 80.0f, 75.0f } })
            {
                stage.Click("Disabled", x, y);
                after(what);
                stage.Click("Disabled", x, y, ImGuiMouseButton_Right);
                after(what);
            }
        }

        void ScriptTextWhileTyping()
        {
            ScriptStage stage;
            stage.Run(R"LUA(
                local form = createForm(false)
                form.Caption, form.Width, form.Height = 'Typing', 500, 400
                edit, memo, log = createEdit(form), createMemo(form), createMemo(form)
                for i, control in ipairs({ edit, memo, log }) do
                    control.Left, control.Top, control.Width, control.Height = 10, i * 100 - 90, 200, 80
                end
                log.ReadOnly = true
                form.show())LUA");
            const auto holds = [&](const char* what, const char* box, const std::string& expected)
                {
                    const std::string text = stage.Read(std::string("(") + box + ".Text:gsub('\\r\\n', '|'))");
                    CHECK_MSG(text == expected, std::string(what) + " leaves \"" + text + "\", not \"" + expected + "\"");
                };
            stage.Click("Typing", 30.0f, 20.0f);
            stage.Type("first");
            holds("typing", "edit", "first");
            stage.Run("edit.Text = ''");
            stage.Type("9");
            holds("typing after the script cleared the edit", "edit", "9");
            stage.Run("edit.OnChange = function() local upper = edit.Text:upper() if upper ~= edit.Text then edit.Text = upper end end");
            stage.Type("a");
            stage.Type("b");
            holds("typing with an OnChange that writes capitals", "edit", "9AB");

            const auto enter = [&]
                {
                    for (const bool down : { true, false })
                    {
                        ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, down);
                        stage.Frames(1);
                    }
                };
            stage.Click("Typing", 30.0f, 150.0f);
            stage.Type("a");
            enter();
            enter();
            stage.Type("b");
            enter();
            stage.Type("c");
            holds("typing lines", "memo", "a||b|c");
            stage.Run("memo.Lines.add('more')");
            stage.Type("X");
            holds("typing after the script added a line", "memo", "a||b|cX|more");
            stage.Run("memo.Lines.Text = 'other'");
            stage.Type("Z");
            holds("typing after the script put another text", "memo", "otherZ");
            stage.Run("memo.Lines.Text = 'one\\r\\ntwo\\r\\nthree'");
            stage.Click("Typing", 30.0f, 20.0f);
            stage.Click("Typing", 205.0f, 180.0f);
            stage.Type("X");
            holds("typing into lines of the script", "memo", "one|two|threeX");
            stage.Run("memo.Lines.add('four')");
            stage.Type("Y");
            holds("typing into them after the script added one", "memo", "one|two|threeXY|four");

            stage.Click("Typing", 30.0f, 250.0f);
            stage.Run("log.Lines.add('a line for the reader')");
            stage.Run("log.ReadOnly = false log.Lines.add('two')");
            stage.Type("Y");
            holds("typing after the script allowed it", "log", "Ya line for the reader|two");
        }

        // A script that answers a key by putting back what was there, and a caret that has to stay where it was.
        void ScriptTextPutBack()
        {
            ScriptStage stage;
            stage.Run(R"LUA(
                local form = createForm(false)
                form.Caption, form.Width, form.Height = 'PutBack', 500, 400
                edit, memo = createEdit(form), createMemo(form)
                for i, control in ipairs({ edit, memo }) do
                    control.Left, control.Top, control.Width, control.Height = 10, i * 100 - 90, 200, 80
                end
                form.show()
                last, sent = '', ''
                edit.OnChange = function() if edit.Text:match('^%d*$') then last = edit.Text else edit.Text = last end end)LUA");
            stage.Click("PutBack", 30.0f, 20.0f);
            for (const char* key : { "1", "2", "a", "3" })
                stage.Type(key);
            CHECK_MSG(stage.Read("edit.Text") == "123", "1, 2, a, 3 typed into a box for digits only leaves \"" + stage.Read("edit.Text") + "\", not \"123\"");
            stage.Run("edit.OnChange = nil edit.Text = ''");
            stage.Run("edit.OnChange = function() if edit.Text ~= '' then sent = sent .. edit.Text .. '|' edit.Text = '' end end");
            stage.Type("x");
            stage.Type("y");
            CHECK_MSG(stage.Read("sent") == "x|y|", "a box whose OnChange clears it got \"" + stage.Read("sent") + "\", not \"x|y|\"");
            stage.Run("edit.OnChange = nil edit.Text = 'z'");
            stage.Run("edit.Text = ''");
            stage.Type("\xC3\xA9");
            stage.Run("edit.Text = 'x' .. edit.Text");
            stage.Type("b");
            CHECK_MSG(stage.Read("utf8.len(edit.Text)") == "3", "a letter typed after the script put one before a letter of two bytes breaks that letter");
            stage.Run("memo.Lines.Text = 'one\\r\\ntwo'");
            stage.Click("PutBack", 205.0f, 180.0f);
            for (const bool down : { true, false })
            {
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, down);
                stage.Frames(1);
            }
            stage.Type("x");
            stage.Run("memo.Lines.add('more')");
            stage.Type("y");
            const std::string lines = stage.Read("(memo.Text:gsub('\\r\\n', '|'))");
            CHECK_MSG(lines == "one|two|xy|more", "typing in a new line below the script's, which then adds one, leaves \"" + lines + "\", not \"one|two|xy|more\"");
            stage.Run("memo.Text = 'keep' sent = '' memo.OnChange = function() if memo.Text ~= 'keep' then sent = sent .. memo.Text .. '|' memo.Text = 'keep' end end");
            stage.Type("X");
            stage.Type("Y");
            stage.Run("memo.OnChange = nil memo.Text = 'a'");
            stage.Run("memo.OnChange = function() if memo.Text ~= memo.Text:upper() then memo.Text = memo.Text:upper() end end");
            stage.Type("b");
            for (const bool down : { true, false })
            {
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, down);
                stage.Frames(1);
            }
            stage.Type("c");
            const std::string capitals = stage.Read("(memo.Text:gsub('\\r\\n', '|'))");
            CHECK_MSG(capitals == "AB|C", "b, Enter, c typed into a memo that writes capitals leaves \"" + capitals + "\", not \"AB|C\"");
            CHECK_MSG(stage.Read("sent") == "keepX|keepY|", "a memo whose OnChange puts its text back got \"" + stage.Read("sent") + "\", not \"keepX|keepY|\"");
        }

        // The dialogs of manifold.ui with the keyboard: Enter presses the button it is on, and only once the dialog was seen.
        void ScriptQuestions()
        {
            const auto answers = [](const char* what, const std::string& question, const std::vector<ImGuiKey>& keys, const std::string& expected)
                {
                    ScriptStage stage;
                    stage.Run("answer = 'none' local function onClose(value) answer = tostring(value) end " + question);
                    stage.Frames(3);
                    for (const ImGuiKey key : keys)
                    {
                        for (const bool down : { true, false })
                        {
                            ImGui::GetIO().AddKeyEvent(key, down);
                            stage.Frames(1);
                        }
                    }
                    stage.Frames(3);
                    CHECK_MSG(stage.Read("answer") == expected, std::string(what) + " answered " + stage.Read("answer") + ", not " + expected);
                };
            const std::string confirm = "manifold.ui.dialog.confirm('Really?', { onClose = onClose })";
            answers("Enter", confirm, { ImGuiKey_Enter }, "true");
            answers("Enter on Yes", confirm, { ImGuiKey_Tab, ImGuiKey_Enter }, "true");
            answers("Enter on No", confirm, { ImGuiKey_Tab, ImGuiKey_Tab, ImGuiKey_Enter }, "false");
            const std::string input = "manifold.ui.dialog.input('Name', { value = 'typed', onClose = onClose })";
            answers("Enter in the box of an input", input, { ImGuiKey_Enter }, "typed");
            answers("Enter on Cancel of an input", input, { ImGuiKey_Tab, ImGuiKey_Tab, ImGuiKey_Enter }, "nil");
            const std::string raised = "local form = createForm(false) form.Caption = 'Raises' form.OnKeyDown = function(_, key) if key == 13 then " + confirm + " end end form.show()";
            answers("the Enter that raised the question", raised, { ImGuiKey_Enter }, "none");
        }

        // The module list read again in the middle of a frame that draws it, as another thread can.
        void ModulesReadAgainWhileDrawn()
        {
            Settings settings;
            Engine engine(settings);
            CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
            const std::vector<Target::ModuleInfo> modules = *engine.Process()->Modules();
            CHECK(modules.size() > 5);
            if (modules.size() <= 5)
                return;
            UiFrames frames;
            FakeShell shell;
            Workspace workspace(engine, shell);
            workspace.OpenSymbols();
            frames.Frames(workspace, 5);
            const auto press = [&](const char* name, const std::function<ImGuiID(ImGuiWindow*)>& item)
                {
                    ImGuiWindow* found = nullptr;
                    for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                    {
                        if (!found && window->WasActive && std::strstr(window->Name, name))
                            found = window;
                    }
                    CHECK_MSG(found != nullptr, std::string("no window ") + name);
                    if (!found)
                        return;
                    frames.Frame([&] {
                        ImGui::FocusWindow(found);
                        ImGui::ActivateItemByID(item(found));
                        workspace.Draw();
                    });
                    frames.Frames(workspace, 3);
                };
            // ∑ The text a frame draws is collected in a buffer that grows with it. Once the third module is in it, the next time
            //   it grows is between two modules of the list.
            struct Reader
            {
                Target::Process* Process = nullptr;
                std::string Third;
                ImGuiMemAllocFunc Allocate = nullptr;
                ImGuiMemFreeFunc Free = nullptr;
                void* User = nullptr;
                int Reads = 0;
            } reader{ engine.Process().get(), modules[2].Name };
            ImGui::GetAllocatorFunctions(&reader.Allocate, &reader.Free, &reader.User);
            const auto shown = [&](bool readAgain)
                {
                    std::string text;
                    reader.Reads = 0;
                    frames.Frame([&] {
                        ImGui::LogToBuffer();
                        if (readAgain)
                            ImGui::SetAllocatorFunctions(
                                [](std::size_t size, void* user)
                                {
                                    Reader& own = *static_cast<Reader*>(user);
                                    if (own.Reads == 0 && std::strstr(ImGui::GetCurrentContext()->LogBuffer.c_str(), own.Third.c_str()))
                                    {
                                        ++own.Reads;
                                        own.Process->RefreshModules();
                                    }
                                    return own.Allocate(size, own.User);
                                },
                                [](void* block, void* user) { static_cast<Reader*>(user)->Free(block, static_cast<Reader*>(user)->User); }, &reader);
                        workspace.Draw();
                        ImGui::SetAllocatorFunctions(reader.Allocate, reader.Free, reader.User);
                        text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                        ImGui::LogFinish();
                    });
                    CHECK_EQ(reader.Reads, readAgain ? 1 : 0);
                    std::vector<std::string> names;
                    for (const Target::ModuleInfo& module : modules)
                    {
                        if (text.find(module.Name) != std::string::npos)
                            names.push_back(module.Name);
                    }
                    return names;
                };
            const auto check = [&](const std::string& where)
                {
                    const std::vector<std::string> before = shown(false);   // without a name that is cut to its column, which is not in the text
                    CHECK_MSG(before.size() > 5, where + " shows " + std::to_string(before.size()) + " modules");
                    const std::vector<std::string> after = shown(true);
                    CHECK_MSG(after == before, where + " shows " + std::to_string(after.size()) + " of " + std::to_string(before.size()) + " modules when the list is read again while it is drawn");
                };
            const auto tab = [](const char* label) { return [label](ImGuiWindow* window) { return ImHashStr(label, 0, window->GetID("##symboltabs")); }; };
            press("###symbols", tab("Modules"));
            check("Symbols and Modules > Modules");
            press("###symbols", tab("Exports"));
            press("###symbols", [&](ImGuiWindow* window) { return ImHashStr("##module", 0, tab("Exports")(window)); });
            check("Symbols and Modules > Exports");
            frames.Key(workspace, ImGuiKey_Escape);
            press("/##scansettings_", [](ImGuiWindow* window) { return window->GetID("Memory scan options"); });
            press("/##scansettings_", [](ImGuiWindow* window) { return window->GetID("##module"); });
            check("Memory scan options > Limit to a module");
        }

        // Never called: its bytes are patched below. The numbers keep it from being folded with another function.
        __declspec(noinline) int CodeToPatch(int value)
        {
            return value * 7919 + 104729;
        }

        // Scan for Patches lists the module picked in its combo box alone, until a scan no longer finds that module.
        void PatchesOfOneModule(const std::filesystem::path& targetPath)
        {
            const HMODULE mapped = ::LoadLibraryExW(targetPath.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
            CHECK(mapped != nullptr);
            if (!mapped)
                return;
            const std::uint8_t* image = reinterpret_cast<const std::uint8_t*>(mapped);
            const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew);
            const auto flip = [](const void* code) {
                const std::uint8_t byte = static_cast<std::uint8_t>(*static_cast<const std::uint8_t*>(code) ^ 0xFF);
                CHECK(::WriteProcessMemory(::GetCurrentProcess(), const_cast<void*>(code), &byte, 1, nullptr));
            };
            const void* own = reinterpret_cast<const void*>(&CodeToPatch);
            flip(own);
            flip(image + headers->OptionalHeader.AddressOfEntryPoint);
            {
                Settings settings;
                Engine engine(settings);
                CHECK(engine.OpenProcess(MakeProcessId(::GetCurrentProcessId())).Ok());
                UiFrames frames;
                FakeShell shell;
                Workspace workspace(engine, shell);
                const std::string ownRow = engine.Process()->MainModule()->Name + "+";
                const std::string mappedRow = WideToUtf8(targetPath.filename().wstring()) + "+";
                const auto scan = [&](bool cancel = false) {
                    CHECK(frames.Activate(workspace, "###patchscan", ICON_FA_SEARCH "  Scan"));
                    if (cancel)
                        frames.Activate(workspace, "###patchscan", "Cancel");
                    for (int i = 0; i < 1000 && (i < 2 || engine.Work().Busy()); ++i)
                    {
                        ::Sleep(i < 2 ? 0 : 10);
                        engine.Tick();
                        frames.Frames(workspace, 1);
                    }
                    frames.Frames(workspace, 2);
                };
                const auto rows = [&] {
                    std::string text;
                    frames.Frame([&] {
                        ImGui::LogToBuffer();
                        workspace.Draw();
                        text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                        ImGui::LogFinish();
                    });
                    return std::string(text.find(ownRow) != std::string::npos ? "own " : "") + (text.find(mappedRow) != std::string::npos ? "mapped" : "") +
                        (text.find("Original bytes") == std::string::npos ? "no table" : "");
                };
                workspace.OpenPatchScan();
                frames.Frames(workspace, 3);
                scan();
                CHECK_EQ(rows(), std::string("own mapped"));
                frames.Activate(workspace, "###patchscan", "##module");
                frames.Activate(workspace, "##Combo_", ("###" + WideToUtf8(targetPath.filename().wstring())).c_str());
                CHECK_EQ(rows(), std::string("mapped"));
                scan();
                CHECK_EQ(rows(), std::string("mapped"));
                for (int i = 0; i < 20 && rows() == "mapped"; ++i)
                    scan(true);
                CHECK_EQ(rows(), std::string("no table"));   // one was cancelled before it came to the picked module
                scan();
                CHECK_EQ(rows(), std::string("mapped"));
                flip(image + headers->OptionalHeader.AddressOfEntryPoint);
                scan();
                CHECK_EQ(rows(), std::string("no table"));
                ::FreeLibrary(mapped);
                scan();
                CHECK_EQ(rows(), std::string("own "));
                engine.CloseProcess();
                Layout::Audit::SetEnabled(true);
                frames.Frames(workspace, 5);
                for (const Layout::Audit::Problem& problem : Layout::Audit::Problems())
                    CHECK_MSG(problem.What != Layout::Audit::Kind::WindowClipped || problem.WindowName.find("patchscan") == std::string::npos, "Scan for Patches is cut off after its process was closed, by " + std::to_string(problem.Amount) + ": " + problem.Detail);
                Layout::Audit::SetEnabled(false);
            }
            flip(own);
        }

        // A handler that hides its window and opens a modal: the modal comes in a window that is still there.
        void ScriptModalOfAHiddenWindow()
        {
            Settings settings;
            Engine engine(settings);
            UiFrames frames(true);
            FakeShell shell;
            Workspace workspace(engine, shell);
            const auto run = [&](const char* script)
                {
                    const Status ran = engine.Lua().Run(script, script); // by its text: a script run again under its name closes its windows
                    CHECK_MSG(ran.Ok(), ran.Text);
                    for (int i = 0; i < 6; ++i)
                    {
                        engine.Tick();
                        frames.Frames(workspace, 1);
                    }
                };
            run("tool = manifold.ui.window.create('Tool', { width = 400, height = 200 }) ask = manifold.ui.window.create('Ask', { modal = true, open = false })");
            for (const bool hides : { false, true })
            {
                run(hides ? "ask.hide() tool.hide() ask.show()" : "ask.show()");
                const ImGuiWindow* modal = nullptr;
                for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
                {
                    if (window->Active && std::string(window->Name).find("manifold.ui.modal") != std::string::npos)
                        modal = window;
                }
                const std::string from = hides ? "a modal of a script that hides its window: " : "a modal of a script: ";
                CHECK_MSG(modal && modal->Viewport, from + "it did not open");
                if (!modal || !modal->Viewport)
                    continue;
                CHECK_MSG(modal->Viewport == ImGui::GetMainViewport() || modal->Viewport->PlatformWindowCreated, from + "it is in a window that is gone, nothing of it can be seen");
                CHECK_MSG(modal->Viewport->GetMainRect().Contains(modal->Rect()), from + "a part of it is cut off");
                CHECK_MSG(hides || modal->Viewport != ImGui::GetMainViewport(), from + "it is not over the script's window");
                if (!hides)
                    run("ask.hide()");
            }
        }

        int RunWorkspaceTests(const std::filesystem::path& target)
        {
            const int before = Totals().Failures;
            ClosedWindowsLeaveNoneBehind(target); // first: the notice windows of an earlier test would count here
            Smoke();
            ScanSplitterWidth();
            MainPartsKeepTheirSize();
            TemplateFailureWidth();
            SplitterBars();
            TemplatesEditorFrame();
            LongWindowList();
            DeleteConfirmAfterDrop();
            EditorAfterTableReplaced();
            AddToTableAfterNewTable();
            ScratchMemoryOfAnotherProcess(target);
            RestartElevatedAsksFirst();
            MissingTutorialIsReported();
            UpdateDialogShownTwice();
            ValueUndoAfterTableReplaced();
            ValueUndoRestoresTheMemory();
            ValueUndoBehindAPointer();
            ValueUndoOfSharedMemory();
            ValueUndoOfAChangedRecord();
            ValueUndoAfterAnotherProcess(target);
            for (const bool bits : { false, true })
            {
                for (int lookup = 1; lookup <= (bits ? 5 : 4); ++lookup)
                    ValueUndoOfADeletedRecord(bits, lookup);
            }
            for (const bool answered : { false, true })
                ProtectedPlaceOfADeletedRecord(answered);
            ValueDialogStartsAtTheValue();
            ValueDialogWritesThePickedEntry();
            CutKeepsWhatIsNotCopied();
            RecordEditorAfterTableReplaced();
            PointerPathOfA32BitProcess(target);
            RelativeAddressInTheEditor(target);
            RowOfADeletedRecord();
            HandlerDeletesItsRecord();
            HandlerDeletesASelectedRecord();
            EditsAfterTableDropped();
            EnterInAQuestion();
            GroupingKeepsGroups();
            RecordMenuIsShort();
            AddressListHasPadding();
            CheckboxFollowsTheDepth();
            RecordWithoutChildrenIsTight();
            PinnedGroupCoversTheRecord();
            ArrowFollowsTheGroupOptions();
            SwitchingOffHidesTheChildren();
            ScriptHasNoType();
            EmptyListHasNoLines();
            EscapeInTheConsole();
            ListKeysLeaveTheHeader();
            MenuChangesCount();
            SignedForEverySelected();
            EnterInTheQuitPrompt();
            TwoKeysInOneFrame();
            ValueChangedDeletesTheRecord();
            RenamedStructureKeepsChildStart();
            DissectFollowsChildStart();
            DissectChildStartEdges();
            DissectEditsOffsetInto();
            DissectDeleteTwice();
            DissectDeletesTheSelectedFields();
            DissectUndoAfterTableReplaced();
            DeleteStructuresAfterDrop();
            DeleteStructuresAsksInItsWindow();
            DissectFillsAfterASave();
            DissectLookupAfterTableReplaced();
            DissectChangesTheTable();
            DissectNextOfAClass();
            DissectOpensAPointerToItsOwnStructure();
            DissectRenameAfterDrop();
            DissectMarksDifferences();
            DissectAddressesStayInTheWindow();
            DissectEditsTheClickedValue();
            DissectGuardsPointers();
            DissectAddsEveryValue();
            DissectLeavesOutUnnamedFields();
            DissectEditorKeepsTheRow();
            AssembleBoxMeansTheSame();
            AssembleBoxOnABreakpoint(target);
            HexViewEditsTheMarkedCell();
            HexViewCommandsOfTheMarkedCell();
            HexViewEditWithoutASelection();
            HexViewKeysWithoutASelection();
            HexViewCopiesUpToUnreadableMemory();
            HoneypotEdits();
            QuitResumesPausedProcess(target);
            DebuggerLeavesAfterScan(target);
            RegisterSplitters(target);
            WatchWindowSelectsSeveral(target);
            ReopenedWindowsKeepTheirIds();
            InspectorCountsArrayElements(target);
            InspectorEditsTheWholeText(target);
            SceneListWaitsAfterAFailure(target);
            UnreadableListsTakeNoMemory(target);
            SteppingDoesNotHoldTheWindow(target);
            ClassPickedInAHeldGameIsReadLater(target);
            MethodsOfAHeldGameAreAskedAgain(target);
            MethodsOfAPausedGameAreAskedAgain(target);
            StepsDoNotAskForTheClassShown(target, false);
            StepsDoNotAskForTheClassShown(target, true);
            StepsDoNotReadTheObjectShown(target);
            ObjectOpenedInAHeldGameIsReadLater(target, false);
            ObjectOpenedInAHeldGameIsReadLater(target, true);
            EditKeepsTheMessageBeforeIt(target);
            EndedSearchLeavesTheNewOneWaiting(target);
            LateTypeIsReadAgain(target);
            MethodOfAStillGameIsNotGuessed(target);
            OffsetSymbolOfAnotherProperty();
            UnansweredIl2CppConstantHasNoValue(target);
            UnansweredConstantHasNoValue(target);
            ClassReadWithoutFrames(target);
            FewFramesHoldNothing(target);
            UnreadableChildrenKeepTheirCount(target);
            EndedRequestLeavesTheNewOneWaiting(target);
            ThreadStaticHasNoAddress(target);
            ScriptFormClicks();
            ScriptFormDisabled();
            ScriptTextWhileTyping();
            ScriptTextPutBack();
            ScriptFormats();
            ScriptQuestions();
            ScriptModalOfAHiddenWindow();
            ScriptWindowsWithOneName(target); // behind the count of windows: its notices take numbers that start again in every engine
            ModulesReadAgainWhileDrawn();
            NewScriptWindows();
            TemplateSettings();
            PatchesOfOneModule(target);
            return Totals().Failures - before;
        }
    }

    MANIFOLD_SUITE("workspace", "Workspace (the program's windows without a GPU)", 48, [](const SuiteContext& context) { return RunWorkspaceTests(context.Target); });
}
