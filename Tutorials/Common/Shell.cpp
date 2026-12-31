#include "Common/Look.h"
#include "Common/Shell.h"

#include "Resource.h"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cwchar>
#include <functional>
#include <iostream>
#include <iterator>

#include <d3d11.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <wrl/client.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND window, UINT message, WPARAM wide, LPARAM lng);

namespace Tutorial
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        constexpr DWORD kUseImmersiveDarkMode = 20;
        constexpr DWORD kWindowCornerPreference = 33;
        constexpr DWORD kBorderColor = 34;
        constexpr float kSmallestWidth = 480.0f;
        constexpr float kSmallestHeight = 360.0f;

        UINT g_width = 0;
        UINT g_height = 0;
        // ∑ Windows keeps the thread in a loop of its own while the window is moved or an edge is pulled. Without this the game stands still there and the old picture is stretched.
        std::function<void()> g_picture;

        float ScaleOf(HWND window)
        {
            return static_cast<float>(::GetDpiForWindow(window)) / USER_DEFAULT_SCREEN_DPI;
        }

        // The window has no frame of the system: its page begins at the upper edge with a title bar of its own. This says where to pull and to move it.
        LRESULT PartOf(HWND window, POINT at)
        {
            RECT client{};
            ::ScreenToClient(window, &at);
            ::GetClientRect(window, &client);
            const float scale = ScaleOf(window);
            if (!::IsZoomed(window))
            {
                const LONG edge = std::lround(5.0f * scale);
                const int side = at.x < edge ? 0 : at.x >= client.right - edge ? 2 : 1;
                constexpr LRESULT kParts[3][3] = { { HTTOPLEFT, HTTOP, HTTOPRIGHT }, { HTLEFT, HTNOWHERE, HTRIGHT }, { HTBOTTOMLEFT, HTBOTTOM, HTBOTTOMRIGHT } };
                const LRESULT part = kParts[at.y < edge ? 0 : at.y >= client.bottom - edge ? 2 : 1][side];
                if (part != HTNOWHERE)
                    return part;
            }
            return at.y < std::lround(kTitleHeight * scale) && at.x < client.right - std::lround(kTitleButton * 3.0f * scale) ? HTCAPTION : HTCLIENT;
        }

        LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wide, LPARAM lng)
        {
            if (ImGui_ImplWin32_WndProcHandler(window, message, wide, lng))
                return 1;
            switch (message)
            {
            case WM_SIZE:
                g_width = LOWORD(lng);
                g_height = HIWORD(lng);
                return 0;
            case WM_NCCALCSIZE:
                if (!wide)
                    break;
                if (::IsZoomed(window))
                {
                    // A maximised window is larger than its monitor by the frame that is not there.
                    const UINT dpi = ::GetDpiForWindow(window);
                    const int padding = ::GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    ::InflateRect(&reinterpret_cast<NCCALCSIZE_PARAMS*>(lng)->rgrc[0], -(::GetSystemMetricsForDpi(SM_CXFRAME, dpi) + padding), -(::GetSystemMetricsForDpi(SM_CYFRAME, dpi) + padding));
                }
                return 0;
            case WM_NCHITTEST:
                return PartOf(window, { GET_X_LPARAM(lng), GET_Y_LPARAM(lng) });
            case WM_GETMINMAXINFO:
                reinterpret_cast<MINMAXINFO*>(lng)->ptMinTrackSize = { std::lround(kSmallestWidth * ScaleOf(window)), std::lround(kSmallestHeight * ScaleOf(window)) };
                return 0;
            case WM_DPICHANGED:
            {
                const RECT& place = *reinterpret_cast<const RECT*>(lng);
                ::SetWindowPos(window, nullptr, place.left, place.top, place.right - place.left, place.bottom - place.top, SWP_NOZORDER | SWP_NOACTIVATE);
                SetStyle(static_cast<float>(LOWORD(wide)) / USER_DEFAULT_SCREEN_DPI);
                return 0;
            }
            case WM_ENTERSIZEMOVE:
                ::SetTimer(window, 1, 15, nullptr);
                return 0;
            case WM_EXITSIZEMOVE:
                ::KillTimer(window, 1);
                ImGui::GetIO().ClearInputKeys();  // Windows kept the messages of the keys that came up meanwhile
                return 0;
            case WM_TIMER:
                g_picture();
                return 0;
            case WM_SYSCOMMAND:
                // ∑ Alt alone would wait for a key of a menu that is not there.
                if ((wide & 0xFFF0) == SC_KEYMENU && lng == 0)
                    return 0;
                break;
            case WM_DESTROY:
                ::PostQuitMessage(0);
                return 0;
            default:
                break;
            }
            return ::DefWindowProcW(window, message, wide, lng);
        }

        struct Graphics
        {
            ComPtr<ID3D11Device> Device;
            ComPtr<ID3D11DeviceContext> Context;
            ComPtr<IDXGISwapChain> Chain;
            ComPtr<ID3D11RenderTargetView> Target;

            bool Open(HWND window)
            {
                DXGI_SWAP_CHAIN_DESC desc{};
                desc.BufferCount = 2;
                desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                desc.OutputWindow = window;
                desc.SampleDesc.Count = 1;
                desc.Windowed = TRUE;
                desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                for (const D3D_DRIVER_TYPE driver : { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP })
                {
                    if (SUCCEEDED(::D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &desc, &Chain, &Device, nullptr, &Context)))
                        return Fit();
                }
                return false;
            }

            bool Fit()
            {
                ComPtr<ID3D11Texture2D> buffer;
                Target.Reset();
                return SUCCEEDED(Chain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0)) && SUCCEEDED(Chain->GetBuffer(0, IID_PPV_ARGS(&buffer))) &&
                    SUCCEEDED(Device->CreateRenderTargetView(buffer.Get(), nullptr, &Target));
            }
        };

        bool Frame(Graphics& graphics, Program& program, const wchar_t* title, HWND window, double seconds)
        {
            program.Update(seconds);
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();
            DrawWindow(program, title, window);
            ImGui::Render();
            const float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            graphics.Context->OMSetRenderTargets(1, graphics.Target.GetAddressOf(), nullptr);
            graphics.Context->ClearRenderTargetView(graphics.Target.Get(), clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            const HRESULT shown = graphics.Chain->Present(1, 0);
            if (shown == DXGI_STATUS_OCCLUDED)
                ::Sleep(15);
            return SUCCEEDED(shown);
        }

        int RunWindow(HINSTANCE instance, const wchar_t* title, int width, int height, Program& program)
        {
            const auto fail = [&](const wchar_t* why) {
                ::MessageBoxW(nullptr, why, title, MB_ICONERROR | MB_OK);
                return 1;
            };
            WNDCLASSEXW type{ sizeof(type) };
            type.lpfnWndProc = &WindowProc;
            type.hInstance = instance;
            type.hIcon = ::LoadIconW(instance, MAKEINTRESOURCEW(IDI_APPICON));
            type.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
            type.lpszClassName = L"ManifoldTutorial";
            ::RegisterClassExW(&type);

            ImGui::CreateContext();
            ImGui::GetIO().IniFilename = nullptr;
            const HWND window = ::CreateWindowExW(0, type.lpszClassName, title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, width, height, nullptr, nullptr, instance, nullptr);
            if (!window)
                return fail(L"The window could not be created.");
            const float scale = ImGui_ImplWin32_GetDpiScaleForHwnd(window);
            RECT place{};
            MONITORINFO monitor{ sizeof(monitor) };
            if (::GetWindowRect(window, &place) && ::GetMonitorInfoW(::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor))
            {
                place = FitWindow({ place.left, place.top }, static_cast<LONG>(static_cast<float>(width) * scale), static_cast<LONG>(static_cast<float>(height) * scale), monitor.rcWork);
                ::SetWindowPos(window, nullptr, place.left, place.top, place.right - place.left, place.bottom - place.top, SWP_NOZORDER | SWP_FRAMECHANGED);
            }
            const BOOL dark = TRUE;
            const DWORD round = 2;
            const COLORREF none = 0xFFFFFFFE;
            ::DwmSetWindowAttribute(window, kUseImmersiveDarkMode, &dark, sizeof(dark));
            ::DwmSetWindowAttribute(window, kWindowCornerPreference, &round, sizeof(round));
            ::DwmSetWindowAttribute(window, kBorderColor, &none, sizeof(none));
            Graphics graphics;
            if (!graphics.Open(window))
                return fail(L"Direct3D 11 could not be started.");
            if (!LoadFonts())
                return fail(L"The fonts could not be loaded.");
            SetStyle(scale);
            ImGui_ImplWin32_Init(window);
            ImGui_ImplDX11_Init(graphics.Device.Get(), graphics.Context.Get());
            ::ShowWindow(window, SW_SHOWDEFAULT);

            UINT fitWidth = g_width;
            UINT fitHeight = g_height;
            auto last = std::chrono::steady_clock::now();
            const auto picture = [&]() -> const wchar_t* {
                const auto now = std::chrono::steady_clock::now();
                // ∑ A speedhack makes every picture last longer. Less than this would end its effect at a speed a learner tries.
                const double seconds = std::min(std::chrono::duration<double>(now - last).count(), 0.5);
                last = now;
                if (::IsIconic(window))
                {
                    // ∑ The learner may have the tutorial minimized while they work in the other program.
                    program.Update(seconds);
                    ::Sleep(15);
                    return nullptr;
                }
                if (g_width != fitWidth || g_height != fitHeight)
                {
                    fitWidth = g_width;
                    fitHeight = g_height;
                    if (!graphics.Fit())
                        return L"The picture could not be fitted to the window.";
                }
                // shortcut: a lost graphics device ends the tutorial, recreate it when someone meets that
                if (!Frame(graphics, program, title + std::size(L"Manifold"), window, seconds))
                    return L"The graphics device was lost. Please start the tutorial again.";
                return nullptr;
            };
            g_picture = [&] { picture(); };
            bool running = true;
            int quiet = 0;  // pictures since the last message
            while (running)
            {
                MSG message{};
                while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                {
                    quiet = 0;
                    running = running && message.message != WM_QUIT;
                    ::TranslateMessage(&message);
                    ::DispatchMessageW(&message);
                }
                if (!running)
                    break;
                if (const wchar_t* const why = picture())
                    return fail(why);
                if (!program.Plays() && ++quiet > 30)
                    ::Sleep(15);
            }
            ImGui_ImplDX11_Shutdown();
            ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext();
            return 0;
        }

        int RunHeadless(Program& program)
        {
            for (std::string line; std::getline(std::cin, line);)
            {
                std::string answer = "ok";
                if (line.rfind("tick ", 0) == 0)
                    program.Update(std::atof(line.c_str() + 5) / 1000.0);
                else
                    answer = program.Command(line);
                std::cout << answer << std::endl;
            }
            return 0;
        }
    }

    int Run(HINSTANCE instance, const wchar_t* title, int width, int height, Program& program)
    {
        if (std::wcsstr(::GetCommandLineW(), L"--headless"))
            return RunHeadless(program);
        return RunWindow(instance, title, width, height, program);
    }
}
