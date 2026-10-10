"""rec_loopback.py <seconds> <out.wav> - record what the PC's default speakers are playing
(WASAPI loopback, PyAudioWPatch). Used to listen to the emulator: it records everything the
PC plays, so other sound on the machine ends up in the file too.

    C:\\Users\\Brian G\\tools\\whisper\\venv\\Scripts\\python.exe -I rec_loopback.py 60 out.wav
"""
import sys
import time
import wave

import pyaudiowpatch as pyaudio

seconds = float(sys.argv[1])
out = sys.argv[2]
p = pyaudio.PyAudio()
dev = p.get_default_wasapi_loopback()
rate = int(dev['defaultSampleRate'])
channels = dev['maxInputChannels']
frames = []
def on_audio(data, frame_count, time_info, status):
    frames.append(data)
    return (None, pyaudio.paContinue)


stream = p.open(format=pyaudio.paInt16, channels=channels, rate=rate, input=True,
                input_device_index=dev['index'], frames_per_buffer=2048,
                stream_callback=on_audio)
time.sleep(seconds)
stream.stop_stream()
stream.close()
p.terminate()
with wave.open(out, 'wb') as w:
    w.setnchannels(channels)
    w.setsampwidth(2)
    w.setframerate(rate)
    w.writeframes(b''.join(frames))
print('recorded %.1f s from "%s" (%d Hz, %d ch) to %s'
      % (sum(len(f) for f in frames) / (2.0 * channels * rate), dev['name'], rate, channels, out))
