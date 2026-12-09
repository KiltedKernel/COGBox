// Pure helpers for the launcher's reading of a game that closed (play.cpp), kept here so test/crash_hints_test.cpp
// can check them without the launcher.
#pragma once
#include <string>

namespace crash_hints {

// GitHub #456: the game's log says Windows had no memory left to give it - a thread or a memory block it asked for
// couldn't be made. Win32 0x5AF is ERROR_COMMITMENT_LIMIT (the page file is too small, or full), C0000017 is
// STATUS_NO_MEMORY, 0x8007000E is E_OUTOFMEMORY. This is what made the game stop, so the launcher says it instead of
// a guess drawn from a harmless earlier warning (the title update's signature line).
// Returns 2 when the log names a hard out-of-memory failure (a thread that couldn't be made, a commit limit), 1 when
// it only names a failed allocation that the game may have carried on from ("CreateHeap(textures) failed
// (0x8007000E) - placed textures off"), 0 otherwise. The caller counts 1 only when the game stopped itself (0xC0000409)
// or ran out of memory by its exit code, so a later unrelated crash isn't blamed on it.
inline int log_out_of_memory(const std::string &log)
{
    for (const char *s : { "Win32 Error 0x000005AF", "Could not create launch thread: C0000017", "STATUS_NO_MEMORY",
                           "ERROR_COMMITMENT_LIMIT", "std::bad_alloc" })
        if (log.find(s) != std::string::npos) return 2;
    // "CreateHeap(textures) failed (0x8007000E)", "... failed: 0x8007000E" and the like
    for (size_t p = log.find("8007000E"); p != std::string::npos; p = log.find("8007000E", p + 8)) {
        const size_t line = log.rfind('\n', p);
        const std::string head = log.substr(line == std::string::npos ? 0 : line + 1, p - (line == std::string::npos ? 0 : line + 1));
        if (head.find("failed") != std::string::npos || head.find("Failed") != std::string::npos) return 1;
    }
    return 0;
}

// What to do about it (also said on its own when the exit code already named out of memory, so it isn't said twice)
inline const char *out_of_memory_advice()
{
    return "close other programs while you play, and let Windows manage the page file size (Settings > System > About > "
           "Advanced system settings > Performance Settings > Advanced > Virtual memory: \"Automatically manage paging file "
           "size\"), or make the page file bigger";
}

inline std::string out_of_memory_text()
{
    return std::string("Windows ran out of memory for it (its log says memory or a thread it asked for couldn't be made) - ") +
           out_of_memory_advice();
}

// GitHub #598: the game showed its "Disc Read Error" (XamShowDirtyDiscErrorUI) because a file it asked for isn't in the
// game folder. Returns 0 when the log has no disc read error, 1 when it has one but names no file, 2 when it names the
// file (put in `path`, the game's own path as logged). SDK patch 169 logs "missing game file: <path>" (or "(unknown"
// when nothing failed with "not found"); an older runtime only logs the failed open before the error:
// "[NtCreateFile] FAILED: path='<path>' -> 0xc0000034" (0xc0000034 / 0xc000003a = name / path not found). That fallback
// skips title-update probes ("UPDATE:\...", missing on normal runs) and only counts an open within 64 KB before the
// error, so an early routine probe isn't named as the cause.
inline int log_missing_game_file(const std::string &log, std::string &path)
{
    path.clear();
    const size_t dd = log.rfind("XamShowDirtyDiscErrorUI called!");
    const size_t named = log.rfind("missing game file: ");
    if (dd == std::string::npos && named == std::string::npos) return 0;
    if (named != std::string::npos) {
        const size_t b = named + 19, e = log.find_first_of("\r\n", b);
        std::string p = log.substr(b, e == std::string::npos ? std::string::npos : e - b);
        if (!p.empty() && p[0] != '(') { path = p; return 2; }
    }
    const size_t end = dd == std::string::npos ? log.size() : dd;
    const std::string mark = "[NtCreateFile] FAILED: path='";
    for (size_t p = log.rfind(mark, end); p != std::string::npos; p = p ? log.rfind(mark, p - 1) : std::string::npos) {
        const size_t b = p + mark.size(), q = log.find('\'', b), e = log.find_first_of("\r\n", b);
        if (end - p > 65536) break;   // too long before the error to be its cause
        if (q == std::string::npos || (e != std::string::npos && q > e)) { if (!p) break; continue; }
        if (q - b >= 7) {
            std::string head = log.substr(b, 7);
            for (char &c : head) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
            if (head == "UPDATE:") { if (!p) break; continue; }
        }
        std::string tail = log.substr(q, e == std::string::npos ? std::string::npos : e - q);
        for (char &c : tail) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        if (tail.find("0xc0000034") != std::string::npos || tail.find("0xc000003a") != std::string::npos) {
            path = log.substr(b, q - b);
            return 2;
        }
        if (!p) break;
    }
    return 1;
}

// The file's own name from a game path ("game:\GearGame\CookedXenon\X.xxx" -> "X.xxx")
inline std::string file_name_of(const std::string &path)
{
    const size_t s = path.find_last_of("\\/:");
    return s == std::string::npos ? path : path.substr(s + 1);
}

inline std::string missing_game_file_text(int found, const std::string &path)
{
    if (found == 2)
        return "The game file " + file_name_of(path) + " is missing from your game folder (the game asked for " + path +
               " and showed \"Disc Read Error\"). Extract the game again from your disc or ISO, or check that the "
               "extracted game files are complete";
    return "The game couldn't read one of its files and showed \"Disc Read Error\" - extract the game again from your "
           "disc or ISO, or check that the extracted game files are complete";
}

// GitHub #615 / #613: at start the game makes its saved graphics pipelines before its first frame - up to 180 s after an
// update or a driver change - and its window doesn't answer meanwhile, so players closed it as frozen. True when the
// log stops inside that wait (the "created in" line comes after it).
inline bool log_preparing_pipelines(const std::string &log)
{
    const size_t start = log.rfind("before the game goes on (as Canary)");
    return start != std::string::npos && log.find(" created in ", start) == std::string::npos;
}

// The exit codes of a game closed from outside: Task Manager (1) or Windows' "not responding" box (0xCFFFFFFF). A crash
// in that wait (a driver fault) has its own code and isn't this.
inline bool closed_from_outside(unsigned long code) { return code == 1 || code == 0xCFFFFFFFul; }

inline const char *preparing_pipelines_text()
{
    return "It was still preparing its shaders when it was closed. After a COGBox or graphics driver update this can take "
           "up to three minutes, and the game shows nothing and doesn't respond meanwhile - start it again and let it finish";
}

}   // namespace crash_hints
