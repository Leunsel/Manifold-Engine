#include "TutorialKit.h"

#include <cstdio>

namespace Manifold::Tests
{
    namespace
    {
        // Changed code or constants outside the learner's section stop the progress, and nothing is lost once they are back.
        void CheckLedger(const std::filesystem::path& program)
        {
            TutorialProcess tutorial(program);
            CHECK_EQ(tutorial.Say("place"), std::string("0"));
            const unsigned char padding[] = { 0xCC, 0xCC, 0xCC, 0xCC };
            const unsigned char breakpoint = 0x90;
            const std::uint64_t code = tutorial.Find(".text", padding, sizeof(padding));
            const wchar_t message[] = L"Direct3D 11 could not be started.";
            const std::uint64_t constant = tutorial.Find(".rdata", message, sizeof(message));
            for (const std::uint64_t address : { code, constant })
            {
                CHECK(address != 0);
                unsigned char before = 0;
                CHECK(tutorial.Read(address, &before, 1));
                CHECK(tutorial.Write(address, &breakpoint, 1));
                CHECK_EQ(tutorial.Say("place"), std::string("changed"));
                CHECK_EQ(tutorial.Say("start"), std::string("refused"));
                CHECK(tutorial.Write(address, &before, 1));
                CHECK_EQ(tutorial.Say("place"), std::string("0"));
            }
            CHECK_EQ(tutorial.Say("start"), std::string("ok"));
            CHECK_EQ(tutorial.Say("place"), std::string("1"));
            CHECK_EQ(tutorial.Say("start"), std::string("refused"));
        }

        int RunTutorialTests(const std::filesystem::path& target)
        {
            const int before = Totals().Failures;
            for (const wchar_t* program : { L"Manifold-Tutorial.exe", L"Manifold-Tutorial-Game.exe" })
                CheckLedger(target.parent_path() / program);
            return Totals().Failures - before;
        }
    }

    MANIFOLD_SUITE("tutorial-basics", "Tutorial", 136, [](const SuiteContext& context) { return RunTutorialTests(context.Target); });
}
