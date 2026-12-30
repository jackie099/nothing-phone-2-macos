#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Writes the camera tables that are made from a phone's own files: the register settings of the three sensors for the kernel
(image/package/Gpu/PongCamera{Sensor,Front,Main}.h) and the colour matrices for the camera extension (phone/camera/tables.h).

  make_tables.py FOLDER [--check]     FOLDER has the files of /vendor/lib64/camera on a Nothing Phone (2):
                                      com.qti.sensormodule.agenda_qtech_{s5kjn1_uw,imx615_front,imx890_wide}.bin and
                                      com.qti.tuned.agenda_qtech_{the same three}.bin
                                      --check: writes nothing, says whether the tables there have the same numbers

The files are Qualcomm's "Parameter Parser V3.5.1", as far as worked out on this phone's: a list of 60-byte records (name, offset, size, ...) from
0xd0 on, then the data, whose offset is at 0xb8. References to records count from 1. A regSetting is a run of ten 32-bit words: slave address given,
its record, register, data given, its record, two types, operation, delay given, its record.
"""
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GPU = ROOT / 'image/package/Gpu'
# settings: the common start, then the mode. Bits per value, numbers per line, expected lengths.
SENSORS = [
    ('s5kjn1_uw', 'PongCameraSensor.h', 'sensor', (6189, 3529), 16, 8, (30, 277), '2032x1536 RAW10, 30 pictures a second, 4 lanes, 806.4 Mbit/s each'),
    ('imx615_front', 'PongCameraFront.h', 'front', (1071, 291), 8, 10, (238, 72), '3280x2464 RAW10, 30 pictures a second, 4 lanes, 2107.2 Mbit/s each'),
    ('imx890_wide', 'PongCameraMain.h', 'main', (9831, 580), 8, 10, (724, 166), '4096x3072 RAW10, 30 pictures a second, three trios, 1392 Msym/s each'),
]
STRUCT = {'sensor': 'struct cam_sensor_write {uint16_t reg,value;};\n', 'front': 'struct cam_sensor_byte {uint16_t reg; uint8_t value;};\n', 'main': ''}
MATRICES = [('s5kjn1_uw', 'back', 'S5KJN1', 4120), ('imx615_front', 'front', 'IMX615', 3950), ('imx890_wide', 'main', 'IMX890', 4120)]


class Parameters:
    def __init__(self, path):
        self.bytes, self.records, at = path.read_bytes(), [], 0xd0
        self.base = struct.unpack_from('<I', self.bytes, 0xb8)[0]
        while at + 60 <= self.base:
            name = self.bytes[at:at + 40].split(b'\0')[0]
            if not name or not all(32 <= c < 127 for c in name):
                break
            self.records.append((name.decode(), *struct.unpack_from('<3i', self.bytes, at + 40)[1:]))
            at += 60

    def data(self, reference):
        _, offset, size = self.records[reference - 1]
        return self.bytes[self.base + offset:self.base + offset + size]

    def setting(self, number):
        """[(register, value)] and ('wait', microseconds) of one regSetting."""
        assert self.records[number][0] == 'regSetting', 'another version of the camera files'
        out, raw = [], self.data(number + 1)
        for at in range(0, len(raw), 40):
            f = struct.unpack_from('<10I', raw, at)
            value = self.data(f[4])
            out += [(f[2], v) for v in struct.unpack(f'<{len(value) // 4}I', value)]     # several values: the same port again and again
            if f[8] and (delay := self.data(f[9])) and (us := struct.unpack('<I', delay)[0]):
                out.append(('wait', us))
        return out

    def matrix(self, kelvin):
        """Sensor to sRGB for the light nearest to kelvin: colour correction of the preview path, the second brightest of its sets."""
        header = next(i for i, r in enumerate(self.records, 1) if r[0] == 'cc13_ife_v2' and struct.unpack_from('<I', self.data(i))[0] == 1)
        end = struct.unpack_from('<13I', self.data(header))[5]
        at = first = max(i for i, r in enumerate(self.records[:end], 1) if r[0] == 'mod_cc13_trigger_data')
        sets = []
        while at < end:
            name, _, size = self.records[at - 1]
            at += 1
            if name != 'trigger' or not size or size % 24 or at - 1 <= first + 3:
                continue
            raw, lights, found = self.data(at - 1), [], []
            for k in range(size // 24):
                low, high = struct.unpack_from('<2f', raw, 24 * k)
                low = low if struct.unpack_from('<I', raw, 24 * k)[0] > 0xffff else struct.unpack_from('<I', raw, 24 * k)[0]
                lights.append(int(round(high if low < 100 else (low + high) / 2 if high < 9000 else low, -1)))
            while len(found) < len(lights):
                if self.records[at - 1][0] == 'region' and self.records[at - 1][2] == 48:
                    found.append(struct.unpack_from('<9f', self.data(at)))
                at += 1
            if len(lights) >= 5:
                sets.append(dict(zip(lights, found)))
        best = sets[1][min(sets[1], key=lambda light: abs(light - kelvin))]
        assert all(abs(v) < 4 for v in best) and all(abs(sum(best[i:i + 3]) - 1) < .001 for i in (0, 3, 6)), 'strange matrix'
        return best


def header(folder, chip, name, numbers, bits, across, lengths, what):
    file = f'com.qti.sensormodule.agenda_qtech_{chip}.bin'
    parameters = Parameters(folder / file)
    start, mode = map(parameters.setting, numbers)
    if name == 'sensor':
        start = start[start.index(('wait', 10000)) + 1:]     # the first writes, with their pauses, are in PongCameraPipe.h
    assert (len(start), len(mode)) == lengths and all(0 <= r < 65536 and 0 <= v < 1 << bits for r, v in start + mode), 'another version of the camera files'
    kind, digits = ('cam_sensor_write', 4) if bits == 16 else ('cam_sensor_byte', 2)

    def table(part, rows):
        lines = ''.join('    ' + ''.join(f'{{0x{r:04x},0x{v:0{digits}x}}},' for r, v in rows[i:i + across]) + '\n' for i in range(0, len(rows), across))
        return f'static const struct {kind} {name}_{part}[{len(rows)}]={{\n{lines}}};\n'
    return (f'// Made by phone/camera/make_tables.py from {file} of the phone. Not for publication.\n// {what}. Register of 16 bits, value of {bits} bits.\n'
            + STRUCT[name] + table('init', start) + table('mode', mode))


def matrices(folder):
    text = '/* Made by phone/camera/make_tables.py from the tuning files of the phone: sensor to sRGB. Not for publication. */\n'
    for file, name, chip, kelvin in MATRICES:
        m = Parameters(folder / f'com.qti.tuned.agenda_qtech_{file}.bin').matrix(kelvin)
        rows = ',\n'.join('    { ' + ', '.join(f'{v:.5f}f' for v in m[i:i + 3]) + ' }' for i in (0, 3, 6))
        text += f'/* {chip}, the matrix for the light nearest to {kelvin} K */\nstatic const float pong_matrix_{name}[3][3] = {{\n{rows} }};\n'
    return text


def main():
    arguments = [a for a in sys.argv[1:] if a != '--check']
    if len(arguments) != 1:
        sys.exit(__doc__)
    folder = Path(arguments[0])
    files = {GPU / file: header(folder, chip, *rest) for chip, file, *rest in SENSORS}
    files[ROOT / 'phone/camera/tables.h'] = matrices(folder)
    code = lambda text: re.sub(r'(?m)^\s*(//.*|/\*.*\*/)\n', '', text)
    for path, text in files.items():
        if '--check' not in sys.argv:
            path.write_text(text)
        elif code(path.read_text()) != code(text):
            sys.exit(f'{path.name} has other numbers')
        print('same' if '--check' in sys.argv else 'written', path.relative_to(ROOT))


main()
