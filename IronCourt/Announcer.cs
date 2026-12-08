using System.Runtime.InteropServices;
using System.Speech.Synthesis;

namespace IronCourt;

public enum SpeechMode { ScreenReader, BuiltInVoice, Off }

// All spoken output goes through here.
// Screen reader mode talks to NVDA directly (speech + braille) using NV Access's
// official controller client. If NVDA isn't running it falls back to the
// built-in Windows voice so the game is never silent.
public static class Announcer
{
    static SpeechSynthesizer synth;
    public static bool Enabled = true;
    public static SpeechMode Mode = SpeechMode.ScreenReader;
    static bool lastWasNvda;

    public static void Init()
    {
        Nvda.Load();
        try
        {
            synth = new SpeechSynthesizer();
            synth.SetOutputToDefaultAudioDevice();
            synth.Volume = 100;
            synth.Rate = 1;
        }
        catch { synth = null; }
        Mode = Nvda.IsRunning() ? SpeechMode.ScreenReader : SpeechMode.BuiltInVoice;
    }

    public static string ModeName => Mode switch
    {
        SpeechMode.ScreenReader => Nvda.IsRunning() ? "Screen reader, NVDA" : "Screen reader, NVDA not running, using built-in voice",
        SpeechMode.BuiltInVoice => "Built-in voice",
        _ => "Off",
    };

    public static string ShortModeName => Mode switch
    {
        SpeechMode.ScreenReader => "Screen reader (NVDA)",
        SpeechMode.BuiltInVoice => "Built-in voice",
        _ => "Off",
    };

    public static bool UsingNvda => Mode == SpeechMode.ScreenReader && Nvda.IsRunning();

    public static string LogPath;   // test mode: record everything that would be spoken

    public static void Say(string text, bool interrupt = true)
    {
        if (LogPath != null && Mode != SpeechMode.Off)
            try { File.AppendAllText(LogPath, $"{(interrupt ? "SAY " : "ADD ")}[{(UsingNvda ? "NVDA" : "voice")}] {text}\n"); } catch { }
        if (!Enabled || Mode == SpeechMode.Off || string.IsNullOrWhiteSpace(text)) return;
        if (UsingNvda)
        {
            if (!lastWasNvda) StopVoice();
            lastWasNvda = true;
            Nvda.Speak(text, interrupt);
            return;
        }
        if (lastWasNvda) Nvda.Cancel();
        lastWasNvda = false;
        if (synth == null) return;
        try
        {
            if (interrupt) synth.SpeakAsyncCancelAll();
            synth.SpeakAsync(text);
        }
        catch { }
    }

    public static void Silence()
    {
        StopVoice();
        Nvda.Cancel();
    }

    static void StopVoice()
    {
        try { synth?.SpeakAsyncCancelAll(); } catch { }
    }

    public static void Shutdown()
    {
        StopVoice();
        try { synth?.Dispose(); } catch { }
        synth = null;
    }
}

public static unsafe class Nvda
{
    static IntPtr lib;
    static delegate* unmanaged[Stdcall]<int> testIfRunning;
    static delegate* unmanaged[Stdcall]<char*, int> speakText;
    static delegate* unmanaged[Stdcall]<int> cancelSpeech;
    static delegate* unmanaged[Stdcall]<char*, int> brailleMessage;
    public static bool Loaded { get; private set; }
    public static string LoadError = "";

    static bool cachedRunning;
    static bool everChecked;
    static long lastCheck;

    public static void Load()
    {
        try
        {
            string path = Path.Combine(AppContext.BaseDirectory, "nvdaControllerClient.dll");
            if (!File.Exists(path))
            {
                string dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "IronCourt");
                Directory.CreateDirectory(dir);
                path = Path.Combine(dir, "nvdaControllerClient.dll");
                using var res = typeof(Nvda).Assembly.GetManifestResourceStream("nvdaControllerClient.dll");
                if (res == null) { LoadError = "resource missing"; return; }
                if (!File.Exists(path) || new FileInfo(path).Length != res.Length)
                {
                    using var fs = File.Create(path);
                    res.CopyTo(fs);
                }
            }
            lib = NativeLibrary.Load(path);
            testIfRunning = (delegate* unmanaged[Stdcall]<int>)NativeLibrary.GetExport(lib, "nvdaController_testIfRunning");
            speakText = (delegate* unmanaged[Stdcall]<char*, int>)NativeLibrary.GetExport(lib, "nvdaController_speakText");
            cancelSpeech = (delegate* unmanaged[Stdcall]<int>)NativeLibrary.GetExport(lib, "nvdaController_cancelSpeech");
            brailleMessage = (delegate* unmanaged[Stdcall]<char*, int>)NativeLibrary.GetExport(lib, "nvdaController_brailleMessage");
            Loaded = true;
        }
        catch (Exception ex) { Loaded = false; LoadError = ex.Message; }
    }

    /// Cached for one second so we don't hit NVDA on every call.
    public static bool IsRunning()
    {
        if (!Loaded) return false;
        long now = Environment.TickCount64;
        if (!everChecked || now - lastCheck > 1000)
        {
            everChecked = true;
            lastCheck = now;
            try { cachedRunning = testIfRunning() == 0; } catch { cachedRunning = false; }
        }
        return cachedRunning;
    }

    public static void Speak(string text, bool interrupt)
    {
        if (!Loaded) return;
        try
        {
            if (interrupt) cancelSpeech();
            fixed (char* p = text)
            {
                speakText(p);
                brailleMessage(p);
            }
        }
        catch { }
    }

    /// Returns NVDA's result code (0 = spoken).
    public static int TestSpeak(string text)
    {
        if (!Loaded) return -1;
        try { fixed (char* p = text) return speakText(p); } catch { return -2; }
    }

    public static void Cancel()
    {
        if (!Loaded) return;
        try { cancelSpeech(); } catch { }
    }
}
