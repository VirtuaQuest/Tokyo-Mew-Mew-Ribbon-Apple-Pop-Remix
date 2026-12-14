"""Makes the download for a GitHub release, which RecompLauncher installs: out/release/TokyoMewMew-<version>-Windows-x64.zip.

Usage: python tools/make_release.py v0.1.0

It holds the committed files (so uncommitted changes are left out) with recomplauncher.json at the top, and Setup built
here as TokyoMewMew.exe, the one program players start: it builds the game from their own disc (--prepare) and plays it
(--play). Nothing from the game is in it; checks for that run before the zip is kept.
"""
import hashlib
import os
import re
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'out', 'release')
PROGRAM = 'TokyoMewMew.exe'
# Made from the game or by a build, and never to be shared.
FORBIDDEN = re.compile(r'(^|/)(out|run|generated|user|recompdata)/|(^|/)kanji_rows\.txt$|\.(bin|cue|iso|img|chd|mcd|state|exe|dll|pdb|lib|obj)$', re.I)
# Japanese text (kana, kanji, full-width forms): none of the game's text is shared, only hashes and English.
JAPANESE = re.compile('[\u3040-\u30ff\u3400-\u4dbf\u4e00-\u9fff\uff00-\uffef]')


def build_setup():
    """Setup with the Visual Studio C++ tools, as Setup.bat builds it."""
    vswhere = os.path.expandvars(r'%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe')
    vs = subprocess.run([vswhere, '-products', '*', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-latest',
                         '-property', 'installationPath'], capture_output=True, text=True).stdout.strip()
    if not vs:
        sys.exit('The Visual Studio C++ tools are needed to build Setup.')
    objects = os.path.join(OUT, 'obj')
    os.makedirs(objects, exist_ok=True)
    script = os.path.join(OUT, 'build_setup.bat')
    with open(script, 'w') as f:
        f.write('@echo off\r\n')
        f.write(f'call "{vs}\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul || exit /b 1\r\n')
        f.write(f'cd /d "{ROOT}"\r\n')
        f.write('cl /nologo /std:c++20 /EHsc /O2 /MT /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /Iui '
                f'/Fo:out\\release\\obj\\ /Fe:out\\release\\{PROGRAM} setup\\main.cpp ui\\theme.cpp common\\disc.cpp '
                '/link /subsystem:windows user32.lib gdi32.lib comctl32.lib comdlg32.lib ole32.lib shell32.lib gdiplus.lib msimg32.lib\r\n')
    result = subprocess.run(['cmd', '/c', script], capture_output=True, text=True)
    if result.returncode != 0:
        sys.exit('Setup did not build:\n' + result.stdout + result.stderr)
    return os.path.join(OUT, PROGRAM)


def main():
    if len(sys.argv) != 2 or not re.match(r'^v\d+\.\d+\.\d+$', sys.argv[1]):
        sys.exit(__doc__)
    version = sys.argv[1]
    os.makedirs(OUT, exist_ok=True)
    head = subprocess.run(['git', '-C', ROOT, 'rev-parse', '--short', 'HEAD'], capture_output=True, text=True, check=True).stdout.strip()
    if subprocess.run(['git', '-C', ROOT, 'diff', '--quiet', 'HEAD'], capture_output=True).returncode != 0:
        print('Note: there are uncommitted changes. They are left out; the zip has commit', head)

    setup = build_setup()
    path = os.path.join(OUT, f'TokyoMewMew-{version}-Windows-x64.zip')
    if os.path.exists(path):
        os.remove(path)
    subprocess.run(['git', '-C', ROOT, 'archive', '--format=zip', '-o', path, 'HEAD'], check=True)
    with zipfile.ZipFile(path, 'a', zipfile.ZIP_DEFLATED) as z:
        z.write(setup, PROGRAM)

    problems = []
    with zipfile.ZipFile(path) as z:
        names = [n for n in z.namelist() if not n.endswith('/')]
        problems += [n for n in names if n != PROGRAM and FORBIDDEN.search(n)]
        for n in names:
            if n.startswith('thirdparty/') or n == PROGRAM:
                continue
            data = z.read(n)
            try:
                text = data.decode('utf-8')
            except UnicodeDecodeError:
                problems.append(n + ' (not text)')
                continue
            if JAPANESE.search(text):
                problems.append(n + ' (Japanese text)')
    for need in ('recomplauncher.json', PROGRAM, 'Setup.bat', 'CMakeLists.txt', 'translation/english.txt', 'thirdparty/SDL/CMakeLists.txt'):
        if need not in names:
            problems.append(need + ' is missing')
    if problems:
        os.remove(path)
        sys.exit('No zip made:\n  ' + '\n  '.join(problems[:20]))

    digest = hashlib.sha256(open(path, 'rb').read()).hexdigest()
    print(f'{path}\n  commit {head}, {len(names)} files, {os.path.getsize(path) / 1e6:.1f} MB\n  sha256 {digest}')


main()
