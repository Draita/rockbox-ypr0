#!/usr/bin/env python3
"""Take the settings of the normal Rockbox on a YP-R0 (under Linux) over to the
Rockbox that runs without Linux (docs/YPR0-NATIVE.md).

    hosted2native.py <old .rockbox folder> <new folder> [--check <.rocknative>]...

Run it on a PC. It only reads the old folder and never replaces a file in the
new one. Copy what it makes into /.rocknative on the card:

config.cfg      the same settings. Paths are changed, settings which don't exist
                there are left out. The volume is the last one used.
shortcuts.txt   the same with other paths
database_*.tcd  the music database, so that it doesn't have to be built again

--check looks whether the theme, font and so on that the settings name are in
that folder; it can be given more than once.
"""
import argparse
import os
import re
import struct
import sys

# The settings of the samsungypr0n build, and the values of those that have a
# list of them
SETTINGS = """
afr enabled=off,weak,moderate,strong
album art=off,prefer embedded,prefer image file
Announce Battery Level=off,on
autocreate bookmarks=off,on,ask,recent only - on,recent only - ask
autoload bookmarks
autoresume enable=off,on
autoresume next track paths
autoresume next track=never,all,custom
autoupdate bookmarks=off,on
backdrop
background color
backlight fade in=off,on
backlight fade out=off,on
backlight filters first keypress=off,on
backlight on button hold=normal,off,on
backlight timeout
backlight timeout plugged
balance
bass
battery display
beep=off,weak,moderate,strong
bidir limit
brightness
BRS
caption backlight=off,on
car adapter mode=off,on
channels=stereo,mono,custom,mono left,mono right,karaoke,swap
compressor attack time
compressor knee=hard knee,soft knee
compressor makeup gain=off,auto
compressor ratio=2:1,4:1,6:1,10:1,limit
compressor release time
compressor threshold
constrain next folder=off,on
context_wps
CRC
crossfade fade in delay
crossfade fade in duration
crossfade fade out delay
crossfade fade out duration
crossfade fade out mode=crossfade,mix
crossfade=off,auto track change,man track skip,shuffle,shuffle or man track skip,always
crossfeed cross gain
crossfeed direct gain
crossfeed hf attenuation
crossfeed hf cutoff
crossfeed=off,meier,custom
CRT
database path
database scan paths
default codepage=iso8859-1,iso8859-7,iso8859-8,cp1251,iso8859-11,cp1256,iso8859-9,iso8859-2,cp1250,cp1252,sjis,gb2312,ksx1001,big5,utf-8
delay before resume
dircache=off,on
disable autoresume if phones not present=off,on
Disable main menu scrolling=off,on
dithering enabled=off,on
DSZ
ELA
eq enabled=off,on
eq filter 0
eq filter 1
eq filter 2
eq filter 3
eq filter 4
eq filter 5
eq filter 6
eq filter 7
eq filter 8
eq filter 9
eq high shelf filter
eq low shelf filter
eq peak filter 1
eq peak filter 2
eq peak filter 3
eq peak filter 4
eq peak filter 5
eq peak filter 6
eq peak filter 7
eq peak filter 8
eq precut
filetype colours
fm_region=eu,us,jp,kr,it,wo
fmr
fms
folder navigation=off,on,random
follow playlist=off,on
font
force fm mono=off,on
foreground color
gather runtime data=off,on
glyphs
hold_lr_for_scroll_in_list=off,on
hotkey tree
iconset
idle poweroff
IDX
kbd
keep current track when replacing playlist=off,on
keep directory=off,on
keyclick repeats=off,on
keyclick=off,weak,moderate,strong
keypress restarts sleeptimer=off,on
lang
last folder
line selector end color
line selector start color
line selector text color
list order=descending,ascending
list separator color
list separator height
list wraparound=off,on
list_accel_start_delay
list_accel_wait
max files in dir
max files in playlist
No Backlight On Selected Actions=off,on
No Screen Lock For Selected Actions=off,on
OFF
party mode=off,on
pause on headphone unplug=off,pause,pause and resume
pbe
pbe precut
peak meter clip hold
peak meter dbfs=off,on
peak meter hold
peak meter max
peak meter min
peak meter release
perceptual volume step count
PFQ
pitch
play log=off,on
play selected=off,on
playlist catalog directory
playlist viewer icons=off,on
playlist viewer indices=off,on
playlist viewer track display=track name,full path,title and album from tags,title from tags
PLM
prevent track skip=off,on
PVS
qs bottom
qs left
qs right
qs top
recursive directory insert
repeat=off,all,one,shuffle,ab
replaygain noclip=off,on
replaygain preamp
replaygain type=track,album,track shuffle,off
resume rewind
rewind across tracks=off,on
rewind duration on pause
root menu order
sbs
scan min step
screen scroll step
Screen Scrolls Out Of View=off,on
scroll delay
scroll paginated=off,on
scroll speed
scroll step
scrollbar width
scrollbar=off,left,right
seek acceleration=very fast,fast,normal,slow,very slow
Selective Backlight Actions
Selective Screen Lock Actions
selector type=pointer,bar (inverse),bar (color),bar (gradient)
Semitone pitch change=off,on
shortcuts instead of quickscreen=off,on
show filename exts=off,on,unknown,view_all
show files=all,supported,music,playlists
show icons=off,on
show path in browser=off,current directory,full path
show queue options=off,on,in submenu
show shuffled adding options=off,on
show shutdown message=off,on
shuffle=off,on
side only=off,on
single mode=off,track,album,album artist,artist,composer,work,genre,playlist
skip length
sleep instead of power off=off,on
sleep mode=doze,wait,stop
sleeptimer duration
sleeptimer on startup=off,on
sort case=off,on
sort dirs=alpha,oldest,newest
sort files=alpha,oldest,newest,type
sort interpret number=digits,numbers
sort playlists=alpha,oldest,newest
speed
start directory
start in screen=previous,root,files,db,wps,menu,radio,bookmarks,plugin
statusbar=off,top,bottom
stereo_width
surround balance
surround enabled
surround mix
surround_fx1
surround_fx2
sync_rds_time=off,on
tagcache_autoupdate=off,on
tagcache_ram=off,on,quick
talk dir
talk dir clip=off,on
talk file
talk file clip=off,on
talk filetype=off,on
talk menu=off,on
talk mixer level
time format=24hour,12hour
timestretch enabled=off,on
Timestretch mode=off,on
treble
TRT
ui viewport
use most-recent-bookmarks=off,on,unique only,one per track
viewers iconset
volume
volume adjustment mode=direct,perceptual
volume display
volume fade=off,on
volume limit
warn when erasing dynamic playlist=off,on
wps
"""

HOSTED, NATIVE = "/.rockbox", "/.rocknative"
CARD = "/mnt/mmc"

DB_MAGIC = 0x54434810           # TAGCACHE_MAGIC
DB_FILENAMES = "database_4.tcd" # tag_filename
FLAG_DELETED = 1
LINE_MAX = 127                  # settings_load_config() reads up to this


def inside(path, folder):
    return path == folder or path.startswith(folder + "/")


def convert_path(path):
    """The new path, and whether the old one was in the internal memory"""
    if inside(path, HOSTED):
        return NATIVE + path[len(HOSTED):], False
    if inside(path, "/mnt/media0" + HOSTED):
        return NATIVE + path[len("/mnt/media0" + HOSTED):], False
    if inside(path, CARD):
        return path[len(CARD):] or "/", False
    return path, path.startswith("/") and path.strip("/") not in ("", "Playlists")


def convert_value(name, value, note):
    """Some settings hold several paths, with : between them"""
    parts = value.split(":") if name == "database scan paths" else [value]
    new = []
    for part in parts:
        path, internal = convert_path(part)
        if internal:
            note(f"{name}: {part} is in the internal memory, which can't be "
                 "read without Linux")
        if path not in new:
            new.append(path)
    return ":".join(new)


def settings_table():
    table = {}
    for line in SETTINGS.strip().split("\n"):
        name, _, values = line.partition("=")
        table[name] = values.split(",") if values else None
    return table


def read_settings(path):
    if not os.path.exists(path):
        return []
    with open(path, encoding="utf-8-sig", errors="surrogateescape") as f:
        lines = [x.strip() for x in f]
    return [tuple(p.strip() for p in x.split(":", 1))
            for x in lines if x and not x.startswith("#") and ":" in x]


def convert_config(old, note):
    table = settings_table()
    settings = read_settings(os.path.join(old, "config.cfg"))
    last = dict(read_settings(os.path.join(old, ".resume.cfg")))
    if "volume" in last:
        settings = [x for x in settings if x[0] != "volume"]
        settings.insert(0, ("volume", last["volume"]))

    result = []
    for name, value in settings:
        if name not in table:
            note(f"left out, does not exist without Linux: {name}: {value}")
            continue
        if table[name] and value not in table[name] and \
           not value.lstrip("-").isdigit():
            note(f"left out, this value does not exist without Linux: "
                 f"{name}: {value}")
            continue
        value = convert_value(name, value, note)
        if len(f"{name}: {value}".encode("utf-8", "surrogateescape")) > LINE_MAX:
            note(f"left out, too long: {name}: {value}")
            continue
        result.append((name, value))
    return result


def convert_shortcuts(data, note):
    lines = []
    for line in data.decode("utf-8", "surrogateescape").splitlines():
        name, sep, value = line.partition(":")
        if sep and name.strip() == "data":
            value, internal = convert_path(value.strip())
            if internal:
                note(f"shortcut to the internal memory: {value}")
            line = f"{name}: {value}"
        lines.append(line)
    return "\n".join(lines + [""]).encode("utf-8", "surrogateescape")


def convert_database(files, note):
    """The names get shorter, but every entry keeps its place and length: the
    index and the entries point to each other by position."""
    names = bytearray(files[DB_FILENAMES])
    index = bytearray(files["database_idx.tcd"])
    for file, data in files.items():
        if struct.unpack_from("<i", data)[0] != DB_MAGIC:
            raise ValueError(f"{file} is of another version")
    size, count = struct.unpack_from("<2i", names, 4)
    dirty = struct.unpack_from("<i", index, 20)[0]
    entries = struct.unpack_from("<i", index, 8)[0]
    if dirty:
        raise ValueError("Rockbox was still working on it")
    if len(names) != 12 + size or (len(index) - 24) % entries:
        raise ValueError("a file has the wrong length")
    entry_size = (len(index) - 24) // entries

    pos, kept = 12, 0
    for _ in range(count):
        length, idx = struct.unpack_from("<2i", names, pos)
        pos += 8
        if length < 0 or pos + length > len(names) or not -1 <= idx < entries:
            raise ValueError("an entry is damaged")
        name = bytes(names[pos:pos + length]).split(b"\0")[0]
        if name.startswith(CARD.encode() + b"/"):
            name = name[len(CARD):]
            names[pos:pos + length] = name.ljust(length, b"\0")
            kept += 1
        elif name and idx >= 0:
            flag = 24 + idx * entry_size + entry_size - 4
            index[flag] |= FLAG_DELETED
        pos += length
    if pos != len(names):
        raise ValueError("a file has the wrong length")
    note(f"database: {kept} songs on the card" +
         (f", {count - kept} in the internal memory left out"
          if kept < count else ""))
    return {**files, DB_FILENAMES: bytes(names), "database_idx.tcd": bytes(index)}


def check_files(settings, folders, note):
    def find(path):
        for folder in folders:
            if os.path.exists(folder + path):
                return folder + path
        note(f"not in the folders given: {NATIVE}{path}")
        return None

    for name, value in settings:
        if not inside(value, NATIVE):
            continue
        file = find(value[len(NATIVE):])
        if file and name in ("wps", "sbs", "fms"):
            # Without one of its fonts a theme isn't loaded
            with open(file, encoding="utf-8", errors="replace") as f:
                fonts = re.findall(r"%Fl\(\s*\d+\s*,\s*([^,)]+)", f.read())
            for font in dict.fromkeys(fonts):
                find("/fonts/" + font.strip())


def main():
    sys.stdout.reconfigure(errors="backslashreplace")
    p = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("old", help="the .rockbox folder of the normal Rockbox")
    p.add_argument("new", help="folder for the result")
    p.add_argument("--check", action="append", default=[], metavar="FOLDER")
    a = p.parse_args()

    notes = []
    settings = convert_config(a.old, notes.append)
    if not settings:
        sys.exit(f"no settings in {a.old}/config.cfg")
    if a.check:
        check_files(settings, a.check, notes.append)
    text = "# .cfg file created by hosted2native.py\n" + \
           "".join(f"{n}: {v}\n" for n, v in settings)
    result = {"config.cfg": text.encode("utf-8", "surrogateescape")}

    def read(name):
        with open(os.path.join(a.old, name), "rb") as f:
            return f.read()

    if os.path.exists(os.path.join(a.old, "shortcuts.txt")):
        result["shortcuts.txt"] = convert_shortcuts(read("shortcuts.txt"),
                                                    notes.append)
    database = [x for x in sorted(os.listdir(a.old))
                if x.startswith("database_") and x.endswith(".tcd")]
    if "database_idx.tcd" in database and DB_FILENAMES in database:
        try:
            result.update(convert_database({x: read(x) for x in database},
                                           notes.append))
        except (ValueError, struct.error, IndexError) as e:
            notes.append(f"database left out: {e}")

    there = [x for x in result if os.path.exists(os.path.join(a.new, x))]
    if there:
        sys.exit(f"already in {a.new}: {', '.join(there)}. Nothing was written.")
    os.makedirs(a.new, exist_ok=True)
    for name, data in result.items():
        with open(os.path.join(a.new, name), "xb") as f:
            f.write(data)
    print(f"{len(settings)} settings, {len(result)} files in {a.new}")
    for x in dict.fromkeys(notes):
        print("-", x)


if __name__ == "__main__":
    main()
