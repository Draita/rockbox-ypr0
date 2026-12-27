#!/usr/bin/env python3
"""The PC's side of the YP-R0's debug console (boxusb-ypr0n.c), for Windows.

    py console.py [folder]         logs to folder/ypr0-DATE-TIME.txt, and commands
                                   can be typed: help, screen, key down, ...
    py console.py --file capture   the same from a file with what the port gave

Start it first, then the player, and then put the cable in: with the cable in at
the start the player goes to LightROM. No driver and no Python package needed.
Every line gets the PC's time and is written at once, so after a hang the last
lines are there. When the player goes away it waits for it to come back.
GPL v2 or later."""

import base64
import datetime
import pathlib
import queue
import struct
import sys
import threading
import time
import zlib

DEVICE = 'VID_04E8&PID_5126'


def find_port():
    """COM port of the player, or None. Only reads the registry."""
    import winreg
    present = set()
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,
                            r'HARDWARE\DEVICEMAP\SERIALCOMM') as key:
            for i in range(winreg.QueryInfoKey(key)[1]):
                present.add(winreg.EnumValue(key, i)[1])
    except OSError:
        return None
    root = r'SYSTEM\CurrentControlSet\Enum\USB'
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, root) as usb:
        for i in range(winreg.QueryInfoKey(usb)[0]):
            device = winreg.EnumKey(usb, i)
            if not device.upper().startswith(DEVICE):
                continue
            with winreg.OpenKey(usb, device) as places:
                for n in range(winreg.QueryInfoKey(places)[0]):
                    try:
                        with winreg.OpenKey(places, winreg.EnumKey(places, n) +
                                            r'\Device Parameters') as key:
                            port = winreg.QueryValueEx(key, 'PortName')[0]
                    except OSError:
                        continue
                    if port in present:
                        return port
    return None


class Port:
    """A serial port with what Windows has itself."""

    def __init__(self, name):
        import ctypes
        from ctypes import wintypes
        self.c = ctypes
        self.k = ctypes.WinDLL('kernel32', use_last_error=True)
        self.k.CreateFileW.restype = wintypes.HANDLE
        self.k.CreateFileW.argtypes = [
            wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
            wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        for call in (self.k.ReadFile, self.k.WriteFile):
            call.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                             ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
        for call in (self.k.GetCommState, self.k.SetCommState,
                     self.k.SetCommTimeouts):
            call.argtypes = [wintypes.HANDLE, wintypes.LPVOID]
        self.k.CloseHandle.argtypes = [wintypes.HANDLE]
        self.count = wintypes.DWORD()
        self.h = self.k.CreateFileW('\\\\.\\' + name, 0xC0000000, 0, None, 3, 0,
                                    None)
        if self.h == wintypes.HANDLE(-1).value:
            raise OSError(f'{name} does not open, error {ctypes.get_last_error()}')
        state = ctypes.create_string_buffer(28)     # DCB
        struct.pack_into('<I', state, 0, 28)
        good = self.k.GetCommState(self.h, state)
        self.k.BuildCommDCBW('baud=115200 parity=N data=8 stop=1 dtr=on rts=on',
                             state)
        good = good and self.k.SetCommState(self.h, state)
        # what is there at once, else at most 50 ms; writing at most 1 s
        good = good and self.k.SetCommTimeouts(
            self.h, struct.pack('<5I', 0xffffffff, 0xffffffff, 50, 0, 1000))
        if not good:
            self.close()
            raise OSError(f'{name} is no serial port that works')

    def read(self):
        buf = self.c.create_string_buffer(4096)
        if not self.k.ReadFile(self.h, buf, 4096, self.c.byref(self.count), None):
            raise OSError('gone')
        return buf.raw[:self.count.value]

    def write(self, data):
        if not self.k.WriteFile(self.h, data, len(data), self.c.byref(self.count),
                                None) or self.count.value != len(data):
            raise OSError('does not take commands')

    def close(self):
        self.k.CloseHandle(self.h)


class Log:
    def __init__(self, folder):
        self.folder = pathlib.Path(folder)
        self.folder.mkdir(parents=True, exist_ok=True)
        self.name = f'ypr0-{datetime.datetime.now():%Y%m%d-%H%M%S}'
        self.file = open(self.folder / (self.name + '.txt'), 'w',
                         encoding='utf-8', buffering=1)
        self.rest = b''
        self.rows = None
        self.pictures = 0

    def line(self, text):
        self.file.write(f'{datetime.datetime.now():%H:%M:%S.%f}'[:-3] +
                        f' {text}\n')

    def note(self, text):
        self.line('PC: ' + text)
        print('PC:', text)

    def data(self, data):
        *lines, self.rest = (self.rest + data).split(b'\n')
        for raw in lines:
            text = raw.decode('utf-8', 'replace').rstrip('\r')
            if text.startswith('P '):
                self.picture(text.split())
                continue
            self.line(text)
            if text[:1] in '#T':
                print(text)

    def picture(self, words):
        """P size W H, P y base64 or =, P end"""
        try:
            if words[1] == 'size':
                self.rows, self.size = [], (int(words[2]), int(words[3]))
            elif self.rows is None:
                return
            elif words[1] != 'end':
                if int(words[1]) != len(self.rows):
                    raise ValueError('a line is missing')
                self.rows.append(self.rows[-1] if words[2] == '=' else
                                 self.colours(base64.b64decode(words[2])))
            elif len(self.rows) != self.size[1]:
                raise ValueError('lines are missing')
            else:
                self.pictures += 1
                name = self.folder / f'{self.name}-{self.pictures:03}.png'
                name.write_bytes(self.png())
                self.note(f'screen in {name}')
                self.rows = None
        except (ValueError, IndexError) as error:
            self.note(f'screen not good: {error}')
            self.rows = None

    def colours(self, data):
        if len(data) != self.size[0] * 3:
            raise ValueError('a line has another length')
        out = bytearray(data)
        out[0::3], out[2::3] = data[2::3], data[0::3]
        return bytes(out)

    def png(self):
        def part(kind, data):
            return (struct.pack('>I', len(data)) + kind + data +
                    struct.pack('>I', zlib.crc32(kind + data)))
        return (b'\x89PNG\r\n\x1a\n' +
                part(b'IHDR', struct.pack('>2I5B', *self.size, 8, 2, 0, 0, 0)) +
                part(b'IDAT', zlib.compress(b''.join(b'\0' + r
                                                     for r in self.rows))) +
                part(b'IEND', b''))


def typed(commands):
    for line in sys.stdin:
        commands.put(line.strip())
    commands.put(None)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == '--file':
        log = Log('.')
        log.data(pathlib.Path(sys.argv[2]).read_bytes())
        return
    log = Log(sys.argv[1] if len(sys.argv) > 1 else '.')
    print(f'Log: {(log.folder / log.name).resolve()}.txt. Ctrl+C stops.')
    commands = queue.Queue()
    threading.Thread(target=typed, args=(commands,), daemon=True).start()
    waits = False
    while True:
        name = find_port()
        if not name:
            if not waits:
                log.note('waiting for the player')
            waits = True
            time.sleep(0.5)
            continue
        try:
            port = Port(name)
        except OSError as error:
            log.note(str(error))
            time.sleep(1)
            continue
        waits = False
        log.note(f'the player is on {name}')
        heard = time.monotonic()
        silent = False
        try:
            while True:
                data = port.read()
                if data:
                    log.data(data)
                    heard, silent = time.monotonic(), False
                elif not silent and time.monotonic() - heard > 5:
                    log.note('nothing for 5 s: it hangs, or "live off"')
                    silent = True
                while not commands.empty():
                    line = commands.get()
                    if line:
                        log.line('> ' + line)
                        port.write(line.encode('ascii', 'replace')[:78] + b'\n')
        except OSError as error:
            log.note(f'the player went away ({error})')
        port.close()


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        pass
