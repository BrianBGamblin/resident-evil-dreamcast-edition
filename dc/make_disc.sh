#!/bin/sh
# make_disc.sh - package the built ELF + game data into a bootable disc image.
#   powershell -File dc\dsdk.ps1 "A:\DC Projects\RE1-GODA\port\dc\make_disc.sh"
# Game data is never committed: it comes from ../assets (the GOG tree plus the
# Director's Cut overlay built from the PS1 disc). Movies are left off for now
# (no decoder on the Dreamcast yet).
#   DC=1   also put the Director's Cut overlay (assets/DC) on the disc
set -e
cd "$(dirname "$0")/.."
BD=/opt/dreamsdk/tools/bdreams/tools
K=/opt/toolchains/dc/kos
A=../assets
R=../cd_root
D=../disc_out
mkdir -p $R $D
# DISCNAME=<name> writes disc_out/<name>.cdi (default re1), so a second emulator can run its own disc
N=${DISCNAME:-re1}
sh-elf-objcopy -R .stack -O binary build/dc/re1.elf $D/$N.bin
"$BD/scramble.exe" $D/$N.bin $R/1ST_READ.BIN
# only copy a data tree when its source changed
# (its size and its newest file: a sound re-cut to the same length changes no size - the disc 13 wind)
stamp() { echo "$1 $(du -s "$1" | cut -f1) $(find "$1" -type f -printf '%T@\n' | sort -n | tail -1)"; }
if [ "$(cat $R/.usa.stamp 2>/dev/null)" != "$(stamp "$A/USA")" ]; then
    rm -rf $R/USA && mkdir -p $R/USA
    for d in "$A"/USA/*; do
        [ "$(basename "$d")" = "Movie" ] || cp -r "$d" $R/USA/
    done
    stamp "$A/USA" > $R/.usa.stamp
fi
if [ -n "$DC" ]; then
    if [ "$(cat $R/.dc.stamp 2>/dev/null)" != "$(stamp "$A/DC")" ]; then
        rm -rf $R/DC && cp -r "$A/DC" $R/DC
        stamp "$A/DC" > $R/.dc.stamp
    fi
else
    rm -rf $R/DC $R/.dc.stamp
fi
# The subtitles (SUBTITLES in Dreamcast Options): ../subs/subtitles.txt, made by tools/subs_build.py.
# Every time: a fresh copy of the USA tree above has none, and for weeks no disc carried them.
S=../subs/subtitles.txt
V=$(ls -d $R/USA/[Vv]oice 2>/dev/null | head -1)
if [ -f $S ] && [ -n "$V" ]; then cp $S "$V/subs.txt"; fi
# The Lost Brothers' files (../cameo/tools/install.py: models, voices, the note and its icon), on a
# Director's Cut disc. Every time, for the same reason; it is safe to run again.
if [ -n "$DC" ] && [ -f ../cameo/tools/install.py ]; then /mingw64/bin/python ../cameo/tools/install.py > /dev/null; fi
# The Battle Game's 15 arena rooms, built from the campaign's own rooms (tools/make_battle_arenas.py):
# the SATURN overlay a Saturn disc would otherwise supply
rm -rf $R/SATURN
if [ -n "$DC" ]; then
    mkdir -p $R/SATURN/Stage8
    /mingw64/bin/python tools/make_battle_arenas.py $A $R/SATURN/Stage8 > /dev/null
    # arena 12's Zombie Wesker: the naked zombie's skeleton under Wesker's mesh (tools/make_zombie_wesker.py)
    /mingw64/bin/python tools/make_zombie_wesker.py $A $R/SATURN/Enemy > /dev/null
fi
# SHARP PICTURES (Dreamcast Options): every room picture and cut-out page at twice the size,
# made once by tools/hdart/make_hd_art.py from the Seamless HD Project (../hdwork/out/HD)
H=${HDART:-../hdwork/out/HD}
if [ -z "$NOHD" ] && [ -d $H ]; then
    if [ "$(cat $R/.hd.stamp 2>/dev/null)" != "$(stamp "$H")" ]; then
        rm -rf $R/HD && cp -r $H $R/HD
        stamp "$H" > $R/.hd.stamp
    fi
else
    rm -rf $R/HD $R/.hd.stamp
fi
# The Dreamcast Edition title picture (dc/make_title.py; ../title_out), over the game's own
T=../title_out/title.pix
if [ -f $T ]; then
    if [ -n "$DC" ]; then cp $T $R/DC/Data/title.pix; else cp $T $R/USA/Data/TITLE.PIX; fi
fi
# The Gamblin Games card shown after the Capcom logo (tools/make_gg_logo.py; our own art)
cp dc/gglogo.bin $R/gglogo.bin
# The movies, converted by dc/make_movies.py (run it once; ../movies_out). They keep their .avi
# names. NOMOVIES=1 leaves them off (a smaller, faster test disc). MOVIES=<folder> picks another
# converted set (go.ps1 -Movies ../movies_smooth).
M=${MOVIES:-../movies_out}
if [ -z "$NOMOVIES" ] && [ -d $M ]; then
    if [ "$(cat $R/.movies.stamp 2>/dev/null)" != "$(stamp "$M")" ]; then
        rm -rf $R/USA/Movie && mkdir -p $R/USA/Movie && cp $M/*.avi $R/USA/Movie/
        stamp "$M" > $R/.movies.stamp
    fi
else
    rm -rf $R/USA/Movie $R/.movies.stamp
fi
# the Director's Cut disc also runs in Director's Cut mode
if [ -n "$DC" ]; then sed 's/^Mode=OG/Mode=DC/' dc/config.ini > $R/config.ini
else cp dc/config.ini $R/config.ini; fi
# test input script staged by go.ps1 (disc_out/input.txt); absent = no script on the disc
if [ -f $D/input.txt ]; then cp $D/input.txt $R/input.txt; else rm -f $R/input.txt; fi
PATH=/mingw64/bin:$PATH "$K/utils/makeip/makeip.exe" -f -g "RESIDENT EVIL" -c "CAPCOM" $D/IP.BIN > /dev/null
# The disc's own file index (dc/disc_index.py): a placeholder first on the disc, filled in once
# mkisofs has decided where everything goes. The game reads it once and never reads a directory.
dd if=/dev/zero of=$R/dcindex.bin bs=16 count=$(( $(find $R | wc -l) + 80 )) 2>/dev/null
echo "$R/dcindex.bin 128000000" > $D/sort.tmp   # above every weight, hd_sort.py's 64x ones too
# files in the order the game uses them (dc/disc_order.py), so a load is one stretch of the disc
# with SHARP PICTURES on the disc, dc/hd_sort.py writes the order with each group's .pvq files in it
if [ -f dc/layout_sort.txt ] && [ -d $R/HD ]; then /mingw64/bin/python dc/hd_sort.py dc/layout_sort.txt >> $D/sort.tmp
elif [ -f dc/layout_sort.txt ]; then cat dc/layout_sort.txt >> $D/sort.tmp; fi
"$BD/mkisofs.exe" -C 0,11702 -V RE1 -G $D/IP.BIN -r -J -l -quiet -m '.*.stamp' -sort $D/sort.tmp -o $D/$N.iso $R
/mingw64/bin/python dc/disc_index.py $D/$N.iso
"$BD/cdi4dc.exe" $D/$N.iso $D/$N.cdi > /dev/null
echo "DISC SECTORS $(( $(stat -c %s $D/$N.iso) / 2048 )) of about 348300 usable"
rm -f $D/$N.iso
du -sh $R; ls -la $D
