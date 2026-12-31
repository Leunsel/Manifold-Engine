#include "Common/Ledger.h"
#include "Common/Shell.h"

#include "imgui.h"

#include <string>
#include <string_view>

#include <windows.h>

namespace Tutorial
{
    namespace
    {
        class Game final : public Program
        {
        public:
            void Update(double) override {}

            void Draw() override
            {
                if (ImGui::Button("Start"))
                    m_ledger.Move(0, 1);
            }

            std::string Command(std::string_view line) override
            {
                if (line == "start")
                    return m_ledger.Move(0, 1) ? "ok" : "refused";
                if (line == "place")
                {
                    const auto place = m_ledger.Place();
                    return place ? std::to_string(*place) : "changed";
                }
                return "unknown";
            }

        private:
            Ledger m_ledger{ 2 };
        };

        Game g_program;
    }
}

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int)
{
    return Tutorial::Run(instance, L"Manifold Engine Game Tutorial", 1000, 720, Tutorial::g_program);
}
