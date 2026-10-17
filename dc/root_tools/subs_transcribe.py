r"""subs_transcribe.py - first draft of the subtitles: every voice clip transcribed by Whisper.

  C:\Users\Brian G\tools\whisper\venv\Scripts\python.exe tools\subs_transcribe.py <dir> <out.jsonl> [model]

<dir> is the voice folder (*.wav) or the PC movie folder (*.avi: their sound track).

One JSON line per clip: name, duration, and segments (start, end, text, no_speech_prob,
avg_logprob). Clips already in out.jsonl are skipped, so it can be stopped and resumed.
The draft is then read through by hand into subs\subtitles.txt (subs_build.py); the
text comes from the player's own game files, so none of it goes in the source tree.
"""
import glob
import json
import os
import sys


def main():
    if len(sys.argv) < 3:
        print(__doc__); return
    vdir, out = sys.argv[1], sys.argv[2]
    model_name = sys.argv[3] if len(sys.argv) > 3 else 'medium.en'
    done = set()
    if os.path.exists(out):
        for line in open(out, encoding='utf-8'):
            done.add(json.loads(line)['name'])
    from faster_whisper import WhisperModel
    model = WhisperModel(model_name, device='cpu', compute_type='int8')
    files = sorted(glob.glob(os.path.join(vdir, '*.wav')) + glob.glob(os.path.join(vdir, '*.avi')))
    with open(out, 'a', encoding='utf-8') as f:
        for i, path in enumerate(files):
            name = os.path.splitext(os.path.basename(path))[0].lower()
            if name in done:
                continue
            segs, info = model.transcribe(path, language='en', beam_size=5, vad_filter=False,
                                          condition_on_previous_text=False)
            segs = list(segs)
            dur = info.duration
            rec = {'name': name, 'dur': round(dur, 2), 'segs': [
                {'s': round(s.start, 2), 'e': round(s.end, 2), 't': s.text.strip(),
                 'ns': round(s.no_speech_prob, 3), 'lp': round(s.avg_logprob, 3)} for s in segs]}
            f.write(json.dumps(rec, ensure_ascii=False) + '\n')
            f.flush()
            print((f'{i + 1}/{len(files)} {name} {dur:.1f}s: ' + ' | '.join(s['t'] for s in rec['segs'])).encode('ascii', 'replace').decode(), flush=True)


if __name__ == '__main__':
    main()
