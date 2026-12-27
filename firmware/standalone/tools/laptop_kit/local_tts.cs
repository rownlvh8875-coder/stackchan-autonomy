// SPDX-License-Identifier: MIT
// Offline Windows .NET Framework helper. One Base64 UTF-8 line in, one
// Base64 PCM line out. Never selects an audio device, microphone or file.
using System;
using System.IO;
using System.Speech.AudioFormat;
using System.Speech.Synthesis;
using System.Text;

internal static class LocalKoreanSpeech
{
    static int Main()
    {
        try
        {
            string input = Console.ReadLine();
            if (String.IsNullOrEmpty(input) || input.Length > 640) return 2;
            string text = new UTF8Encoding(false, true).GetString(Convert.FromBase64String(input));
            using (var voice = new SpeechSynthesizer())
            using (var stream = new MemoryStream())
            {
                foreach (var item in voice.GetInstalledVoices())
                {
                    if (!item.Enabled || item.VoiceInfo.Culture.Name != "ko-KR") continue;
                    voice.SelectVoice(item.VoiceInfo.Name);
                    voice.Rate = -1;
                    var format = new SpeechAudioFormatInfo(
                        24000, AudioBitsPerSample.Sixteen, AudioChannel.Mono);
                    voice.SetOutputToAudioStream(stream, format);
                    voice.Speak(text);
                    Console.Write(Convert.ToBase64String(stream.ToArray()));
                    return 0;
                }
                return 3;
            }
        }
        catch (Exception) { return 1; }
    }
}
