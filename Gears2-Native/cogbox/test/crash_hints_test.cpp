// g++ -std=c++17 -Isrc test/crash_hints_test.cpp -o crash_hints_test.exe && crash_hints_test.exe
#include "crash_hints.h"
#include <cstdio>
#include <fstream>
#include <sstream>

static int fails = 0;
static void check(bool ok, const char *what) { if (!ok) { std::printf("FAIL: %s\n", what); fails++; } }

int main(int argc, char **argv)
{
    using crash_hints::log_out_of_memory;
    // GitHub #456's log (the lines that matter, paths left out)
    const std::string g456 =
        "[warning] [core] gow2_renderer: CreateHeap(textures) failed (0x8007000E) - placed textures off from here on\n"
        "[info] [core] achievements: 79 written to <path>/catalog.txt\n"
        "[error] [core] Win32 Error 0x000005AF in rex::thread::Thread::Create(...)\n"
        "[error] [sys] CreateThread failed\n"
        "[error] [sys] Could not create launch thread: C0000017\n";
    check(log_out_of_memory(g456) == 2, "#456 log is a hard out-of-memory");
    check(log_out_of_memory("[warning] gow2_renderer: CreateHeap(textures) failed (0x8007000E) - placed textures off\n") == 1,
          "a failed allocation alone is the weak kind");
    check(log_out_of_memory("[info] texture 8007000E0 cached ok\n") == 0, "the number without a failure isn't counted");
    check(log_out_of_memory("[warning] XEX patch signature hash doesn't match\n[info] fine\n") == 0, "a normal log isn't");
    check(log_out_of_memory("") == 0, "empty log");
    check(log_out_of_memory("8007000E failed") == 0, "'failed' after the number on the same line isn't the pattern");
    check(log_out_of_memory("x\nD3D12 Failed: 0x8007000E") == 1, "Failed before the number");
    // GitHub #598: the disc read error and the file it names
    using crash_hints::log_missing_game_file;
    std::string mp;
    const std::string g598 =
        "[warning] [krnl] [NtCreateFile] FAILED: path='game:\\Saves\\opt.ini' -> 0xc0000022\n"
        "[warning] [krnl] [NtCreateFile] FAILED: path='game:\\GearGame\\CookedXenon\\SP_Airfield_05_S.xxx' -> 0xc0000034\n"
        "[error] [krnl] XamShowDirtyDiscErrorUI called! user_index=0\n";
    check(log_missing_game_file(g598, mp) == 2 && mp == "game:\\GearGame\\CookedXenon\\SP_Airfield_05_S.xxx",
          "#598 older runtime: the not-found open before the error");
    check(crash_hints::file_name_of(mp) == "SP_Airfield_05_S.xxx", "file name of a game path");
    check(log_missing_game_file(g598 + "[error] [krnl] missing game file: game:\\A\\B.xxx\r\n", mp) == 2 && mp == "game:\\A\\B.xxx",
          "patch 169's line wins");
    check(log_missing_game_file("[error] XamShowDirtyDiscErrorUI called! user_index=0\n"
                                "[error] missing game file: (unknown - no open failed with 'not found')\n", mp) == 1 && mp.empty(),
          "disc read error without a file");
    check(log_missing_game_file("[warning] [NtCreateFile] FAILED: path='x.xxx' -> 0xC0000034\n[info] fine\n", mp) == 0,
          "a failed open alone is no disc read error");
    check(log_missing_game_file("[warning] [NtCreateFile] FAILED: path='a' -> 0xc0000022\nXamShowDirtyDiscErrorUI called!\n", mp) == 1,
          "access denied isn't 'missing'");
    check(log_missing_game_file("XamShowDirtyDiscErrorUI called!\n[warning] [NtCreateFile] FAILED: path='late' -> 0xc0000034\n", mp) == 1,
          "a failed open after the error isn't its cause");
    check(log_missing_game_file("", mp) == 0, "empty log (missing file)");
    check(log_missing_game_file("[warning] [NtCreateFile] FAILED: path='UPDATE:\\TU__x.ini_us' -> 0xc0000034\n"
                                "[error] XamShowDirtyDiscErrorUI called! user_index=0\n", mp) == 1 && mp.empty(),
          "a title-update probe isn't the missing file");
    check(log_missing_game_file("[warning] [NtCreateFile] FAILED: path='update:\\default.xexp_us' -> 0xc0000034\n"
                                "XamShowDirtyDiscErrorUI called!\n", mp) == 1, "UPDATE: skipped in any case");
    check(log_missing_game_file("[warning] [NtCreateFile] FAILED: path='D:\\GearGame\\CookedXbox360\\Textures.xxx' -> 0xc0000034\n" +
                                std::string(70000, 'x') + "\nXamShowDirtyDiscErrorUI called!\n", mp) == 1 && mp.empty(),
          "a not-found open more than 64 KB before the error isn't its cause");
    check(log_missing_game_file("[warning] [NtCreateFile] FAILED: path='D:\\A\\Near.xxx' -> 0xc0000034\n" +
                                std::string(1000, 'x') + "\nXamShowDirtyDiscErrorUI called!\n", mp) == 2 && mp == "D:\\A\\Near.xxx",
          "a not-found open shortly before the error still counts");
    // GitHub #615 / #613: closed while it was making its saved pipelines at start
    using crash_hints::log_preparing_pipelines;
    const std::string g615 = "[warning] XEX patch signature hash doesn't match base XEX signature hash, patch will likely fail!\n"
                             "[info] gow2_renderer: recorded pipelines: creating 10521 before the game goes on (as Canary)\n"
                             "[info] cogbox_online: signaling connected\n";
    check(log_preparing_pipelines(g615), "#615's log stops while preparing");
    check(!log_preparing_pipelines(g615 + "[info] gow2_renderer: recorded pipelines: 10521 created in 5.71 s (0 built)\n"),
          "preparing had finished");
    check(!log_preparing_pipelines("[info] fine\n") && !log_preparing_pipelines(""), "no preparing in the log");
    check(crash_hints::closed_from_outside(1) && crash_hints::closed_from_outside(0xCFFFFFFFul) &&
          !crash_hints::closed_from_outside(0) && !crash_hints::closed_from_outside(0xC0000005ul), "closed from outside");
    if (argc > 1) {   // a real log file: print its reading
        std::ifstream f(argv[1], std::ios::binary); std::stringstream ss; ss << f.rdbuf();
        std::printf("%s: %d\n", argv[1], log_out_of_memory(ss.str()));
        std::printf("preparing pipelines: %d\n", log_preparing_pipelines(ss.str()));
    }
    std::printf(fails ? "%d failed\n" : "crash_hints: all ok\n", fails);
    return fails ? 1 : 0;
}
