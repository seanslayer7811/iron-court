// Iron Court - spoken output (C++ port of Announcer.cs). See Speech.h.
#include "Speech.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <sapi.h>
#include <chrono>
#include <cstdio>

#pragma comment(lib, "ole32.lib")

namespace ic {

SpeechMode Speech::mode = SpeechMode::ScreenReader;
bool Speech::enabled = true;
std::string Speech::logPath;

namespace {
    HMODULE nvda = nullptr;
    using FnVoid = unsigned long(__stdcall*)();
    using FnText = unsigned long(__stdcall*)(const wchar_t*);
    FnVoid nvdaTestIfRunning = nullptr, nvdaCancel = nullptr;
    FnText nvdaSpeak = nullptr, nvdaBraille = nullptr;

    ISpVoice* sapi = nullptr;
    bool comInit = false;
    bool lastWasNvda = false;

    bool cachedRunning = false;
    bool everChecked = false;
    std::chrono::steady_clock::time_point lastCheck;

    std::wstring Widen(const std::string& s) {
        if (s.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
        return w;
    }

    void StopVoice() { if (sapi) sapi->Speak(nullptr, SPF_PURGEBEFORESPEAK, nullptr); }
}

bool Speech::Init(const std::wstring& nvdaDllPath) {
    nvda = LoadLibraryW(nvdaDllPath.c_str());
    if (nvda) {
        nvdaTestIfRunning = (FnVoid)GetProcAddress(nvda, "nvdaController_testIfRunning");
        nvdaCancel = (FnVoid)GetProcAddress(nvda, "nvdaController_cancelSpeech");
        nvdaSpeak = (FnText)GetProcAddress(nvda, "nvdaController_speakText");
        nvdaBraille = (FnText)GetProcAddress(nvda, "nvdaController_brailleMessage");
        if (!nvdaTestIfRunning || !nvdaSpeak) { FreeLibrary(nvda); nvda = nullptr; }
    }
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) comInit = true;
    if (FAILED(CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice, (void**)&sapi))) sapi = nullptr;
    mode = NvdaRunning() ? SpeechMode::ScreenReader : SpeechMode::BuiltInVoice;
    return nvda != nullptr;
}

void Speech::Shutdown() {
    StopVoice();
    if (sapi) { sapi->Release(); sapi = nullptr; }
    if (nvda) { FreeLibrary(nvda); nvda = nullptr; }
    if (comInit) { CoUninitialize(); comInit = false; }
}

bool Speech::NvdaLoaded() { return nvda != nullptr; }

bool Speech::NvdaRunning() {
    if (!nvda) return false;
    auto now = std::chrono::steady_clock::now();
    if (!everChecked || now - lastCheck > std::chrono::seconds(1)) {
        everChecked = true;
        lastCheck = now;
        cachedRunning = nvdaTestIfRunning() == 0;
    }
    return cachedRunning;
}

bool Speech::UsingNvda() { return mode == SpeechMode::ScreenReader && NvdaRunning(); }

void Speech::Say(const std::string& utf8, bool interrupt) {
    if (!logPath.empty() && mode != SpeechMode::Off) {
        if (FILE* f = std::fopen(logPath.c_str(), "ab")) {
            std::fprintf(f, "%s [%s] %s\n", interrupt ? "SAY" : "ADD", UsingNvda() ? "NVDA" : "voice", utf8.c_str());
            std::fclose(f);
        }
    }
    if (!enabled || mode == SpeechMode::Off || utf8.empty()) return;
    std::wstring w = Widen(utf8);
    if (UsingNvda()) {
        if (!lastWasNvda) StopVoice();
        lastWasNvda = true;
        if (interrupt && nvdaCancel) nvdaCancel();
        nvdaSpeak(w.c_str());
        if (nvdaBraille) nvdaBraille(w.c_str());
        return;
    }
    if (lastWasNvda && nvdaCancel) nvdaCancel();
    lastWasNvda = false;
    if (sapi) sapi->Speak(w.c_str(), SPF_ASYNC | SPF_IS_NOT_XML | (interrupt ? SPF_PURGEBEFORESPEAK : 0), nullptr);
}

void Speech::Silence() {
    StopVoice();
    if (nvda && nvdaCancel) nvdaCancel();
}

} // namespace ic
