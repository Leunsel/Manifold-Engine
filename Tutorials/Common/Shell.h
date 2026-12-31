#pragma once

#include <string>
#include <string_view>

#include <windows.h>

namespace Tutorial
{
    class Program
    {
    public:
        virtual void Update(double seconds) = 0;
        // Draws into an ImGui window that fills the client area.
        virtual void Draw() = 0;
        // --headless: what a click or a key does, by name, and the answer as one line.
        virtual std::string Command(std::string_view line) = 0;

    protected:
        Program() = default;
        Program(const Program&) = default;
        Program& operator=(const Program&) = default;
        ~Program() = default;
    };

    // The program in a window or, with --headless, without one: a line on stdin is a command, "tick <milliseconds>"
    // lets time pass, every line gets one line as its answer, and the end of the input ends the program.
    int Run(HINSTANCE instance, const wchar_t* title, int width, int height, Program& program);
}
