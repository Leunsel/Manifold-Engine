#pragma once

#include <cstdint>
#include <optional>

// Code the learner is meant to change. It lies in a section of its own, which the ledger does not measure.
#define TASK_CODE __declspec(noinline) __declspec(code_seg(".task"))

namespace Tutorial
{
    // Task<Code>::Call(...) calls the learner's code and gives every register that a function has to keep its old value back.
    // ∑ The learner may leave anything in a register, and the rules may have kept the place of the ledger, a pointer to who
    //   was hit or a counter there: changed, it would be the next step without the work. The compiler has no word for that.
    template <auto Code>
    struct Task;

    template <class... Given, void (*Code)(Given...)>
    struct Task<Code>
    {
        static_assert(sizeof...(Given) <= 4, "a fifth argument lies on the stack, where Call does not look");

        __attribute__((naked)) static void Call(Given...)
        {
            __asm__("push %%rbx; push %%rbp; push %%rsi; push %%rdi; push %%r12; push %%r13; push %%r14; push %%r15; sub $200, %%rsp\n"
                    "movups %%xmm6, 32(%%rsp); movups %%xmm7, 48(%%rsp); movups %%xmm8, 64(%%rsp); movups %%xmm9, 80(%%rsp); movups %%xmm10, 96(%%rsp)\n"
                    "movups %%xmm11, 112(%%rsp); movups %%xmm12, 128(%%rsp); movups %%xmm13, 144(%%rsp); movups %%xmm14, 160(%%rsp); movups %%xmm15, 176(%%rsp)\n"
                    "call %c0\n"
                    "movups 32(%%rsp), %%xmm6; movups 48(%%rsp), %%xmm7; movups 64(%%rsp), %%xmm8; movups 80(%%rsp), %%xmm9; movups 96(%%rsp), %%xmm10\n"
                    "movups 112(%%rsp), %%xmm11; movups 128(%%rsp), %%xmm12; movups 144(%%rsp), %%xmm13; movups 160(%%rsp), %%xmm14; movups 176(%%rsp), %%xmm15\n"
                    "add $200, %%rsp; pop %%r15; pop %%r14; pop %%r13; pop %%r12; pop %%rdi; pop %%rsi; pop %%rbp; pop %%rbx; ret" : : "i"(Code));
        }
    };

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
