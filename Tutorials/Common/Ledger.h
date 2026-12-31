#pragma once

#include <cstdint>
#include <optional>

// Code the learner is meant to change. It lies in a section of its own, which the ledger does not measure.
#define TASK_CODE __declspec(noinline) __declspec(code_seg(".task"))

namespace Tutorial
{
    // Where the learner stands, as one number: the step and what is done of it.
    // ∑ The number is never in memory, only a seal over it, the program's code and constants and a salt of this run.
    //   There is no step counter and no "solved" flag to find and flip, and a jump that was patched to skip a check
    //   changes the measurement, so no place fits the seal until the code is whole again.
    class Ledger
    {
    public:
        // The places are 0 to places - 1, the first is 0.
        explicit Ledger(std::uint32_t places);

        // Nothing while the code, the constants or the seal are not what they were.
        std::optional<std::uint32_t> Place() const;
        // Goes on only from the place the learner really stands at.
        bool Move(std::uint32_t from, std::uint32_t to);

    private:
        std::uint32_t m_places;
        std::uint64_t m_salt;
        std::uint64_t m_seal;
    };
}
