"""reflect.py <capture folder>: one line per shader with its texture and constant names."""
import pathlib
import re
import sys

from disasm import disassemble


def names(text):
    textures = re.findall(r'^// (\S+)\s+(?:texture|UAV)\s.*?\s((?:t|u)\d+)\s', text, re.M)
    constants = re.findall(r'^//\s+(?:row_major |column_major )?(?:float|int|uint|bool)\S*\s+(\w+)(?:\[\d+\])?;\s*// Offset:\s*(\d+)',
                           text, re.M)
    return textures, constants


def main():
    for path in sorted(pathlib.Path(sys.argv[1]).glob('*.cso')):
        textures, constants = names(disassemble(path.read_bytes()))
        print(path.stem, 'T[' + ' '.join(f'{r}={n.replace("samp_tex_", "")}' for n, r in textures) + ']',
              'C[' + ' '.join(f'{n}@{o}' for n, o in constants) + ']')


if __name__ == '__main__':
    main()
