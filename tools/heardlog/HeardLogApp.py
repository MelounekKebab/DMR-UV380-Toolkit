"""
DMR heard log - stahne log slysenych stanic z radia (OpenGD77 TA8BMO build, MD-UV380) pres USB
a ulozi ho jako CSV nebo TXT.

Spusteni:  python HeardLogApp.py   (nebo dvojklik na HeardLog.bat)
Potrebuje jen Python 3 pro Windows (tkinter je jeho soucasti), zadne dalsi knihovny.

Protokol (CPS cteni, viz application/include/user_interface/heardLog.h):
  dotaz   'R', oblast (1 B), adresa (4 B, big endian), delka (2 B, big endian)
  odpoved 'R', delka (2 B, big endian), data        nebo '-' (chyba / konec)
  oblast 0x50: adresa 0xFFFFFFFF = hlavicka, adresa n = n-ty nejnovejsi zaznam
  oblast 0x51: smazat log v radiu
"""
import csv
import ctypes
import datetime
import os
import struct
import sys
import time
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

AREA_LOG = 0x50
AREA_CLEAR = 0x51
HEADER_FMT = '<HHIHH'            # version, count, nowSecs, entrySize, spare
ENTRY_FMT = '<IIIIIHBBBbBB'      # freq, dst, src, first, last, count, cc, ts, kind, rssi, used, spare
ENTRY_SIZE = struct.calcsize(ENTRY_FMT)
KINDS = {0: 'Voice', 1: 'Data', 2: 'DMR (scan)'}
USB_IDS = ('VID_1FC9&PID_0094',)  # OpenGD77


# ---------------------------------------------------------------- serial port (Win32, no pyserial)
class Win32Serial:
    GENERIC_RW = 0xC0000000
    OPEN_EXISTING = 3
    INVALID = ctypes.c_void_p(-1).value

    class DCB(ctypes.Structure):
        _fields_ = [('DCBlength', ctypes.c_ulong), ('BaudRate', ctypes.c_ulong), ('flags', ctypes.c_ulong),
                    ('wReserved', ctypes.c_ushort), ('XonLim', ctypes.c_ushort), ('XoffLim', ctypes.c_ushort),
                    ('ByteSize', ctypes.c_ubyte), ('Parity', ctypes.c_ubyte), ('StopBits', ctypes.c_ubyte),
                    ('XonChar', ctypes.c_char), ('XoffChar', ctypes.c_char), ('ErrorChar', ctypes.c_char),
                    ('EofChar', ctypes.c_char), ('EvtChar', ctypes.c_char), ('wReserved1', ctypes.c_ushort)]

    class TIMEOUTS(ctypes.Structure):
        _fields_ = [('ReadIntervalTimeout', ctypes.c_ulong), ('ReadTotalTimeoutMultiplier', ctypes.c_ulong),
                    ('ReadTotalTimeoutConstant', ctypes.c_ulong), ('WriteTotalTimeoutMultiplier', ctypes.c_ulong),
                    ('WriteTotalTimeoutConstant', ctypes.c_ulong)]

    def __init__(self, port):
        k = ctypes.windll.kernel32
        k.CreateFileW.restype = ctypes.c_void_p
        self.k = k
        self.h = k.CreateFileW('\\\\.\\' + port, self.GENERIC_RW, 0, None, self.OPEN_EXISTING, 0, None)
        if self.h in (None, self.INVALID):
            raise OSError('Port %s nejde otevrit (je radio pripojene a neni port obsazeny jinym programem?)' % port)
        dcb = self.DCB()
        dcb.DCBlength = ctypes.sizeof(dcb)
        k.GetCommState(ctypes.c_void_p(self.h), ctypes.byref(dcb))
        dcb.BaudRate, dcb.ByteSize, dcb.Parity, dcb.StopBits = 115200, 8, 0, 0
        dcb.flags = 0x0001 | 0x0010  # fBinary, fDtrControl = enable
        k.SetCommState(ctypes.c_void_p(self.h), ctypes.byref(dcb))
        t = self.TIMEOUTS(0, 0, 1500, 0, 1500)
        k.SetCommTimeouts(ctypes.c_void_p(self.h), ctypes.byref(t))
        k.PurgeComm(ctypes.c_void_p(self.h), 0x000F)

    def write(self, data):
        n = ctypes.c_ulong(0)
        self.k.WriteFile(ctypes.c_void_p(self.h), data, len(data), ctypes.byref(n), None)
        return n.value

    def read(self, size):
        out = b''
        deadline = time.time() + 2.0
        while (len(out) < size) and (time.time() < deadline):
            buf = ctypes.create_string_buffer(size - len(out))
            n = ctypes.c_ulong(0)
            self.k.ReadFile(ctypes.c_void_p(self.h), buf, size - len(out), ctypes.byref(n), None)
            out += buf.raw[:n.value]
        return out

    def close(self):
        if self.h not in (None, self.INVALID):
            self.k.CloseHandle(ctypes.c_void_p(self.h))
            self.h = None


def list_ports():
    """[(port, popis)], radio (OpenGD77 USB) napred."""
    import winreg
    ports = []
    try:
        key = winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'HARDWARE\DEVICEMAP\SERIALCOMM')
        i = 0
        while True:
            try:
                _, value, _ = winreg.EnumValue(key, i)
                ports.append(value)
                i += 1
            except OSError:
                break
    except OSError:
        pass
    radio = set()
    for ids in USB_IDS:
        try:
            base = winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'SYSTEM\CurrentControlSet\Enum\USB\\' + ids)
            j = 0
            while True:
                try:
                    inst = winreg.EnumKey(base, j)
                    j += 1
                    try:
                        dp = winreg.OpenKey(base, inst + r'\Device Parameters')
                        radio.add(winreg.QueryValueEx(dp, 'PortName')[0])
                    except OSError:
                        pass
                except OSError:
                    break
        except OSError:
            pass
    out = [(p, p + ('  (radio OpenGD77)' if p in radio else '')) for p in sorted(set(ports), key=lambda p: (p not in radio, len(p), p))]
    return out


# ---------------------------------------------------------------- protocol
class Radio:
    def __init__(self, transport):
        self.t = transport

    def _read(self, area, address, length=64):
        self.t.write(b'R' + bytes([area]) + struct.pack('>IH', address, length))
        first = self.t.read(1)
        if first == b'-':
            return None
        if first != b'R':
            raise IOError('Radio neodpovida spravne (%r). Je to firmware s heard logem a je v rezimu CPS (ne hotspot)?' % first)
        n = struct.unpack('>H', self.t.read(2))[0]
        data = self.t.read(n)
        if len(data) != n:
            raise IOError('Neuplna odpoved z radia')
        return data

    def read_log(self):
        h = self._read(AREA_LOG, 0xFFFFFFFF)
        if (h is None) or (len(h) < struct.calcsize(HEADER_FMT)):
            raise IOError('Radio nezna heard log - nahraj do nej firmware s touto funkci.')
        version, count, now_secs, entry_size, _ = struct.unpack(HEADER_FMT, h[:struct.calcsize(HEADER_FMT)])
        read_at = datetime.datetime.now()
        rows = []
        for i in range(count):
            d = self._read(AREA_LOG, i)
            if d is None:
                break
            rows.append(parse_entry(d[:ENTRY_SIZE], now_secs, read_at))
        return rows

    def clear_log(self):
        return self._read(AREA_CLEAR, 0) is not None


def parse_entry(d, now_secs, read_at):
    freq, dst, src, first, last, count, cc, ts, kind, rssi, used, _ = struct.unpack(ENTRY_FMT, d)
    is_pc = (dst >> 24) == 3
    ident = dst & 0xFFFFFF
    when_last = read_at - datetime.timedelta(seconds=max(0, now_secs - last))
    when_first = read_at - datetime.timedelta(seconds=max(0, now_secs - first))
    return {
        'last_seen': when_last.strftime('%Y-%m-%d %H:%M:%S'),
        'first_seen': when_first.strftime('%Y-%m-%d %H:%M:%S'),
        'freq_mhz': '%.5f' % (freq / 100000.0),
        'kind': KINDS.get(kind, str(kind)),
        'type': '' if kind == 2 else ('PC' if is_pc else 'TG'),
        'dst': '' if kind == 2 else str(ident),
        'src': str(src) if src else '',
        'cc': str(cc),
        'ts': ('TS%d' % (ts + 1)) if ts < 2 else '-',
        'count': str(count),
        'rssi_dbm': str(rssi),
    }


COLUMNS = [('last_seen', 'Naposledy', 140), ('freq_mhz', 'Frekvence MHz', 100), ('kind', 'Druh', 80), ('type', 'TG/PC', 50),
           ('dst', 'Cil', 80), ('src', 'Od (ID)', 80), ('cc', 'CC', 35), ('ts', 'TS', 45), ('count', 'Pocet', 50),
           ('rssi_dbm', 'RSSI', 50), ('first_seen', 'Poprve', 140)]


def save_csv(path, rows):
    with open(path, 'w', newline='', encoding='utf-8-sig') as f:
        w = csv.writer(f, delimiter=';')
        w.writerow([c[1] for c in COLUMNS])
        for r in rows:
            w.writerow([r[c[0]] for c in COLUMNS])


def save_txt(path, rows):
    widths = [max(len(c[1]), *(len(r[c[0]]) for r in rows)) if rows else len(c[1]) for c in COLUMNS]
    with open(path, 'w', encoding='utf-8') as f:
        f.write('DMR heard log, stazeno %s, %d zaznamu\n\n' % (datetime.datetime.now().strftime('%Y-%m-%d %H:%M:%S'), len(rows)))
        f.write('  '.join(c[1].ljust(w) for c, w in zip(COLUMNS, widths)).rstrip() + '\n')
        f.write('  '.join('-' * w for w in widths) + '\n')
        for r in rows:
            f.write('  '.join(r[c[0]].ljust(w) for c, w in zip(COLUMNS, widths)).rstrip() + '\n')


# ---------------------------------------------------------------- window
class App(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title('DMR heard log')
        self.geometry('1000x520')
        self.rows = []

        top = ttk.Frame(self, padding=6)
        top.pack(fill='x')
        ttk.Label(top, text='Port:').pack(side='left')
        self.port = ttk.Combobox(top, width=30, state='readonly')
        self.port.pack(side='left', padx=4)
        ttk.Button(top, text='Obnovit porty', command=self.refresh_ports).pack(side='left')
        ttk.Button(top, text='Nacist z radia', command=self.load).pack(side='left', padx=(12, 4))
        ttk.Button(top, text='Ulozit CSV', command=lambda: self.save('csv')).pack(side='left', padx=4)
        ttk.Button(top, text='Ulozit TXT', command=lambda: self.save('txt')).pack(side='left', padx=4)
        ttk.Button(top, text='Smazat log v radiu', command=self.clear).pack(side='right')

        frame = ttk.Frame(self)
        frame.pack(fill='both', expand=True, padx=6)
        self.tree = ttk.Treeview(frame, columns=[c[0] for c in COLUMNS], show='headings')
        for key, title, width in COLUMNS:
            self.tree.heading(key, text=title, command=lambda k=key: self.sort(k))
            self.tree.column(key, width=width, anchor='w')
        sb = ttk.Scrollbar(frame, orient='vertical', command=self.tree.yview)
        self.tree.configure(yscrollcommand=sb.set)
        self.tree.pack(side='left', fill='both', expand=True)
        sb.pack(side='right', fill='y')

        self.status = tk.StringVar(value='Pripoj radio USB kabelem, vyber port a dej "Nacist z radia".')
        ttk.Label(self, textvariable=self.status, padding=6).pack(fill='x')
        self.sort_key, self.sort_rev = None, False
        self.refresh_ports()

    def refresh_ports(self):
        self.ports = list_ports()
        self.port['values'] = [p[1] for p in self.ports]
        if self.ports:
            self.port.current(0)
        else:
            self.port.set('')
            self.status.set('Zadny COM port. Pripoj radio a zapni ho, pak "Obnovit porty".')

    def _port(self):
        i = self.port.current()
        if i < 0:
            messagebox.showwarning('Port', 'Vyber COM port radia.')
            return None
        return self.ports[i][0]

    def _with_radio(self, fn):
        port = self._port()
        if port is None:
            return None
        s = None
        try:
            s = Win32Serial(port)
            return fn(Radio(s))
        except Exception as e:
            messagebox.showerror('Chyba', str(e))
            return None
        finally:
            if s is not None:
                s.close()

    def load(self):
        self.status.set('Ctu z radia...')
        self.update_idletasks()
        rows = self._with_radio(lambda r: r.read_log())
        if rows is None:
            self.status.set('Cteni se nepovedlo.')
            return
        self.rows = rows
        self.fill()
        self.status.set('Nacteno %d zaznamu (%s).' % (len(rows), datetime.datetime.now().strftime('%H:%M:%S')))

    def fill(self):
        self.tree.delete(*self.tree.get_children())
        for r in self.rows:
            self.tree.insert('', 'end', values=[r[c[0]] for c in COLUMNS])

    def sort(self, key):
        self.sort_rev = (not self.sort_rev) if self.sort_key == key else False
        self.sort_key = key
        num = key in ('freq_mhz', 'dst', 'src', 'cc', 'count', 'rssi_dbm')
        self.rows.sort(key=lambda r: (float(r[key]) if (num and r[key] not in ('', '-')) else (-1e18 if num else r[key])), reverse=self.sort_rev)
        self.fill()

    def save(self, kind):
        if not self.rows:
            messagebox.showinfo('Ulozit', 'Nejdriv nacti log z radia.')
            return
        name = 'dmr_heard_%s.%s' % (datetime.datetime.now().strftime('%Y%m%d_%H%M%S'), kind)
        path = filedialog.asksaveasfilename(defaultextension='.' + kind, initialfile=name,
                                            filetypes=[('CSV', '*.csv')] if kind == 'csv' else [('Text', '*.txt')])
        if path:
            (save_csv if kind == 'csv' else save_txt)(path, self.rows)
            self.status.set('Ulozeno: %s' % path)

    def clear(self):
        if not messagebox.askyesno('Smazat', 'Opravdu smazat cely heard log v radiu? Nejde to vratit.'):
            return
        if self._with_radio(lambda r: r.clear_log()):
            self.rows = []
            self.fill()
            self.status.set('Log v radiu smazan.')


if __name__ == '__main__':
    if sys.platform != 'win32':
        print('Tato aplikace je pro Windows.')
        sys.exit(1)
    App().mainloop()
