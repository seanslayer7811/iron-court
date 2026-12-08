// Iron Court - spoken output (C++ port of Announcer.cs).
// Screen reader mode talks to NVDA directly (speech + braille) through NV Access's
// nvdaControllerClient.dll. If NVDA isn't running it falls back to the built-in Windows
// voice (SAPI), so the game is never silent.
#pragma once
#include <string>

namespace ic {

enum class SpeechMode { ScreenReader, BuiltInVoice, Off };

class Speech {
public:
    static bool Init(const std::wstring& nvdaDllPath);   // returns true if the NVDA client loaded
    static void Shutdown();

    static void Say(const std::string& utf8, bool interrupt = true);
    static void Silence();

    static bool NvdaLoaded();
    static bool NvdaRunning();      // cached for one second
    static bool UsingNvda();

    static SpeechMode mode;
    static bool enabled;            // false in silent tests
    static std::string logPath;     // test mode: record everything that would be spoken
};

} // namespace ic
