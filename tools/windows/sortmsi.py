# sortmsi.py FILE.msi : puts the rows of the CustomAction table in the order that Windows needs, that of the numbers of their names.
# msibuild writes them as they come, and Windows then refuses the table (error 2229).
import olefile, struct, sys
NAME = 'CustomAction'
T = '0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._'
def table(name):  # how the file format spells the name of a table
    pairs = [name[i:i + 2] for i in range(0, len(name), 2)]
    return '\u4840' + ''.join(chr(0x3800 + T.index(p[0]) + (T.index(p[1]) << 6)) if len(p) == 2 else chr(0x4800 + T.index(p)) for p in pairs)
f = olefile.OleFileIO(sys.argv[1], write_mode=True)
d = f.openstream([table(NAME)]).read()
rows = int(sys.argv[2])
assert len(d) % (2 * rows) == 0
v = struct.unpack(f'<{len(d) // 2}H', d)
order = sorted(range(rows), key=lambda r: v[r])
wide = len(v) // rows                    # numbers in a row; the table is stored column by column
f.write_stream([table(NAME)], struct.pack(f'<{len(v)}H', *(v[c * rows + r] for c in range(wide) for r in order)))
f.close()
