#pragma once

namespace Tutorial
{
    struct Lesson
    {
        const char* Title;
        const char* Text;
        const char* Goal;
        const char* Hint;
    };

    enum Page
    {
        Welcome,
        ExactValue,
        UnknownStart,
        Fractions,
        FindCode,
        OnePointer,
        Injection,
        FourPointers,
        SharedCode,
        Finished,
        PageCount
    };

    inline constexpr Lesson kLessons[PageCount] = {
        { "Welcome",
            "Here you learn Manifold Engine in eight small steps. You look into the memory of this program while it runs, and you change it. Nothing else on your computer is touched.\n\n"
            "Start Manifold Engine beside this window. Choose Process > Open Process (Ctrl+P) and open this program:",
            "Every step has a goal. When you reach it, Next opens the next step. Each step has a hint that you can open when you are stuck.\n\n"
            "Next checks the work itself. Changing the button or the tutorial's own records does not help.",
            nullptr },

        { "Exact value",
            "Your health is a whole number in the memory of this program. You can see it, so you can search for it. Many places hold the same number at first. When the health changes, search again. Only the places that changed with it stay.",
            "Set the health to exactly 1000.",
            "1. In Manifold Engine, type your health into Value. The scan type is Exact value, the value type 4 Bytes. Press First Scan.\n"
            "2. Press Take a hit here. Type the new health into Value and press Next Scan.\n"
            "3. Do this again until one address is left. Double-click it to put it into the address list.\n"
            "4. In the address list, double-click the number in the Value column, type 1000 and press Enter." },

        { "Unknown start",
            "Now the health is only a bar, and you do not know the number. But you see how much a hit takes. So search for how the number changes, not for the number.",
            "Set the health to exactly 5000.",
            "1. Press New Scan. Choose the scan type Unknown initial value and the value type 4 Bytes. Press First Scan.\n"
            "2. Press Take a hit here. Choose Decreased value by..., type how much the hit took and press Next Scan.\n"
            "3. Repeat step 2. Between two hits you can also scan for Unchanged value.\n"
            "4. When only a few addresses are left, look for a number between 1 and 500. Change it to 5000.\n\n"
            "When the bar is empty, it fills up again. The number went up then: scan for Increased value." },

        { "Fractions",
            "Not every number is whole. A number with a fraction is stored in another way, so a scan for 4 Bytes does not find it. Most programs use Float (4 bytes). Some use Double (8 bytes), which is more exact.\n\n"
            "Here the health is a Float and the ammunition is a Double.",
            "Set the health and the ammunition to 5000 or more.",
            "1. Press New Scan and choose the value type Float. Search for the health as in step 1. Keep Rounded on: then the number you see is enough, also when the stored one has more digits.\n"
            "2. Press New Scan and choose the value type Double. Search for the ammunition with the button Shoot.\n"
            "3. Change both numbers to 5000." },

        { "Find the code",
            "This time the number itself does not matter. The code that writes it does. A debugger can watch an address and show every instruction that writes to it.\n\n"
            "The check calls the code several times with new numbers and looks right after each call. Freezing the number is too slow for that.",
            "Make the button \"Change value\" leave the number as it is.",
            "1. Find the address of the number (4 Bytes) and put it into the address list.\n"
            "2. Right-click it there and choose Find Out What Writes to This Address (F6).\n"
            "3. Press Change value here. The new window shows an instruction like mov [rcx+10],edx.\n"
            "4. Right-click it and choose Show in the Disassembler.\n"
            "5. Right-click the marked line and choose Replace with Code That Does Nothing.\n"
            "6. Press Change value again. It still counts the clicks, but the number stays." },

        { "Pointer",
            "Your coins lie in a block of memory. The button \"Move\" puts them into a new block, and then the address you found is worth nothing. The program must find its coins too: a pointer holds the address of the block. This pointer always stays at the same place in the program.\n\n"
            "The button \"Start the test\" moves the coins five times, one second apart, and each time with a wrong number. Before the next move comes, there must be 5000 coins again. During the test, coins of other people lie in the memory too. Leave them alone: only the pointer shows which coins are yours.",
            "Keep the coins at 5000 through all five moves.",
            "1. Find the address of the coins and put it into the address list. Right-click it and choose Find Static Pointers to This Address.\n"
            "2. Double-click the result that begins with Manifold-Tutorial.exe. It comes into the address list as a pointer.\n"
            "3. Press Move here. The pointer record still shows your coins, the old record does not.\n"
            "4. Change the value of the pointer record to 5000. Freeze it: select it and press Space.\n"
            "5. Press Start the test.\n\n"
            "By hand: Find Out What Writes to This Address and Change value show mov [rcx+18],edx. So the coins lie 18 behind the start of their block. Take 18 from their address (all in hex) and scan for the result with Hex on and the value type 8 Bytes. An address that begins with Manifold-Tutorial.exe is the pointer. Add it to the list, double-click it in the Address column, press Pointer Offset and type 18." },

        { "Code injection",
            "A hit takes 1 health and counts the hit. To make a hit heal, the code must do something new, and new code rarely fits into the old place. So put a jump there. It leads to memory of your own, where your code runs, and then back. Manifold Engine writes such a script for you.",
            "Every hit must add 2 health, and it must still be counted.",
            "1. Find the health (4 Bytes) and the instruction that writes it, as in step 4. It is dec dword ptr [rcx+10].\n"
            "2. In the disassembler, right-click this line and choose Create Script > Code injection. Keep the address it asks for.\n"
            "3. The script shows the old code below originalcode:. Replace dec dword ptr [rcx+10] with add dword ptr [rcx+10],2. Leave the next line, inc dword ptr [rcx+18], as it is: it counts the hits.\n"
            "4. Press Execute, then press Take a hit here." },

        { "Pointers to pointers",
            "In big programs one pointer is not enough. Here a pointer leads to a block, in it a pointer leads to the next block, and so on. The charge is behind four pointers, and every move puts all four blocks somewhere else. Only the first pointer stays at its place.\n\n"
            "The test is the same as in step 5.",
            "Keep the charge at 5000 through all five moves.",
            "1. Find the address of the charge. Right-click it and choose Pointer Scan for This Address. Set Levels to 4 and press Scan.\n"
            "2. A path begins with Manifold-Tutorial.exe and has four offsets. Double-click it to put it into the address list.\n"
            "3. If there are more paths: press Move here, find the charge again, type its new address beside Keep paths that lead to the address and press Rescan.\n"
            "4. Change the value of the record to 5000, freeze it and press Start the test.\n\n"
            "By hand: find the pointer to the block of the charge, as in step 5. It lies in the block before. Find Out What Accesses This Address shows how far behind the start of that block. Go on like this until an address begins with Manifold-Tutorial.exe. Then add that address to the list and give it four offsets. The offset in the first block comes first." },

        { "Shared code",
            "Two are on your side, two on the other. One piece of code takes the health from all four. Switch it off, and nobody falls. Your code must look at who is hit.\n\n"
            "The button \"Fight\" runs five fights with new fighters at new addresses. The other side strikes nine times out of ten. Without help you always lose.",
            "Win all five fights: your two must live, the other two must fall.",
            "1. Find the health of one fighter (Float) and the instruction that writes it. It is movss [rcx+14],xmm0, so the health is 14 (hex) behind the start of the fighter.\n"
            "2. In that window, right-click the instruction and choose Find Out What Addresses This Instruction Accesses. Hit all four fighters here: you get four addresses. Then press Stop in the new window, or its breakpoint gets into your script.\n"
            "3. Open Structure Dissect (Ctrl+Alt+D). Type one of these addresses minus 14, press Ctrl+N and then Create. Add the other three, also minus 14, with the plus button (Add an Address to Compare). Look for a number that is the same for your two, but not for the others.\n"
            "4. Make a Code injection script for the instruction, as in step 6. Below the line \"your code here\", compare this number and skip the damage for your side:\n"
            "    cmp dword ptr [rcx+18],1\n"
            "    je exit" },

        { "Finished",
            "You did all eight steps. You can now:\n"
            "  -  find a number that you know, and one that you do not know\n"
            "  -  work with whole numbers and with fractions\n"
            "  -  find the code that writes a number, and switch it off\n"
            "  -  follow one pointer or many, so that your record works again after a restart\n"
            "  -  put your own code into a program\n"
            "  -  tell apart what one piece of code works on",
            "Where to go on:\n"
            "  -  The second tutorial, Manifold-Tutorial-Game.exe, is a small game. It needs the same techniques, but does not tell you which.\n"
            "  -  Docs/FEATURES.md, beside the source code of Manifold Engine, describes every window. Good next topics: Signatures, Script templates, Speedhack, Lua.",
            nullptr },
    };
}
