#!/usr/bin/env python3
"""install_extras.py <assets> - put this port's own additions into a copy of the game.

<assets> holds USA/ (a copy of the game's own USA folder) and, for a Director's Cut build, DC/.
Run after those are in place and before the disc is packaged; safe to run again.

What it adds, all from builder/data and the game's own files:
  - the ATMOSPHERE sounds: ten public-domain recordings we cut (data/atmos), and two groans
    through the wall made here from the game's own zombie sounds;
  - the Lost Brothers: their voices (ours), and their models, the note and its page, rebuilt from
    the game's files and our deltas (delta.py); the note's icon as a 77th row of the Director's
    Cut item sheet;
  - subtitles, only if you have made builder/data/subs/subtitles.txt yourself: the text is the
    game's script, so none comes with this repository.
"""
import os
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data')
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..', 'tools'))
import delta                                                    # noqa: E402

ROW, NOTE_ROW = 1200, 0x4C                                      # the item sheet: bytes a row, the note's row
BROTHERS = [                                                    # (delta or file in data/cameo, where it goes)
    ('BRIAN_SC.EMD.delta', 'USA/Enemy/BRIAN_SC.EMD'),
    ('KYLE_SIT.EMD.delta', 'USA/Enemy/KYLE_SIT.EMD'),
    ('KYLE_SC.EMD.delta', 'USA/Enemy/KYLE_SC.EMD'),
    ('IC0V.IVM.delta', 'USA/Item_m2/IC0V.IVM'),
    ('filem_c0.pix.delta', 'USA/Item_m2/filem_c0.pix'),
    ('brian01.wav', 'USA/Voice/brian01.wav'),
    ('kyle01.wav', 'USA/Voice/kyle01.wav'),
    ('kyle02.wav', 'USA/Voice/kyle02.wav'),
]


def folder(assets, name):
    """assets/USA/Enemy as it is spelled on this copy of the game, plus the file's name"""
    parts = name.split('/')
    return os.path.join(delta.find_file(assets, '/'.join(parts[:-1])), parts[-1])


def atmosphere(assets):
    dest = os.path.join(delta.find_file(assets, 'USA/Sound'), 'atmos')
    os.makedirs(dest, exist_ok=True)
    src = os.path.join(DATA, 'atmos')
    for f in sorted(os.listdir(src)):
        if f.lower().endswith('.wav'):
            shutil.copyfile(os.path.join(src, f), os.path.join(dest, f))
    import atmos_sfx as a                                       # tools/atmos_sfx.py: numpy, scipy
    sound = delta.find_file(assets, 'USA/Sound')
    for n, (_, fn, how) in enumerate(a.GAME_PICKS, 1):
        x, fs = a.load_any(delta.find_file(sound, fn))
        x = a.np.concatenate([a.np.zeros(int(0.05 * fs)), x, a.np.zeros(int(0.6 * fs))])
        x = a.level(a.treat(x, fs, how), fs, rms_db=a.LEVELS[how])
        a.save(os.path.join(dest, 'mon%d.wav' % n), a.resample(x, fs, a.FS_OUT), a.FS_OUT)
    print('atmosphere: %d sounds in %s' % (len(os.listdir(dest)), dest))


def brothers(assets):
    for src, dst in BROTHERS:
        out = folder(assets, dst)
        if src.endswith('.delta'):
            delta.apply(assets, os.path.join(DATA, 'cameo', src), out)
        else:
            shutil.copyfile(os.path.join(DATA, 'cameo', src), out)
    print('the Lost Brothers: %d files' % len(BROTHERS))
    if not os.path.isdir(os.path.join(assets, 'DC')):
        print('  (no Director\'s Cut tree: the note has no icon in this build)')
        return
    sheet = delta.find_file(assets, 'DC/Data/item_all.pix')
    d = open(sheet, 'rb').read()
    icon = open(os.path.join(DATA, 'cameo', 'note_icon.raw'), 'rb').read()
    if len(d) == (NOTE_ROW + 1) * ROW and d[NOTE_ROW * ROW:] == icon:
        print('  item sheet: the note is already at row %d' % NOTE_ROW)
        return
    if len(d) != NOTE_ROW * ROW:
        raise SystemExit('%s has %d rows, not %d: another release of the Director\'s Cut?' % (sheet, len(d) // ROW, NOTE_ROW))
    open(sheet, 'wb').write(d + icon)
    print('  item sheet: %d rows, the note at row %d' % (NOTE_ROW + 1, NOTE_ROW))


def subtitles(assets):
    src = os.path.join(DATA, 'subs', 'subtitles.txt')
    if not os.path.exists(src):
        print('subtitles: none (they are not part of this repository; the SUBTITLES option shows nothing)')
        return
    shutil.copyfile(src, os.path.join(delta.find_file(assets, 'USA/Voice'), 'subs.txt'))
    print('subtitles: installed')


if __name__ == '__main__':
    if len(sys.argv) != 2 or not os.path.isdir(os.path.join(sys.argv[1], 'USA')):
        raise SystemExit(__doc__)
    atmosphere(sys.argv[1])
    brothers(sys.argv[1])
    subtitles(sys.argv[1])
