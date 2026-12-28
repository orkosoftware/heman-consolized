"""Puts the app's icon and the licences into an IPA from the GitHub build: python -I ios/finish_ipa.py <in.ipa> <icon.png> <out.ipa>
The icon is drawn from the game's art, so it is not in the public source. Needs ImageMagick (magick)."""
import os, subprocess, sys, zipfile
src, icon, out = sys.argv[1:4]
PORT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APP = 'Payload/HeManConsolized.app/'
SIZES = {'AppIcon60x60@2x.png': 120, 'AppIcon60x60@3x.png': 180, 'AppIcon76x76@2x~ipad.png': 152}
LIC = {'SDL3': 'external/SDL/LICENSE.txt', 'dejavu-fonts': 'tools/release/licenses/dejavu-fonts.txt'}
def add(o, name, data):
    e = zipfile.ZipInfo(APP + name)
    e.create_system, e.external_attr = 3, 0o100644 << 16
    o.writestr(e, data, zipfile.ZIP_DEFLATED)
with zipfile.ZipFile(src) as i, zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as o:
    names = i.namelist()
    if APP + 'HeManConsolized' not in names: sys.exit('not the app: ' + src)
    for e in i.infolist(): o.writestr(e, i.read(e), zipfile.ZIP_DEFLATED)  # keeps the program's "may run" mark
    for n, s in SIZES.items():  # no see-through parts, and without the black frame: iOS rounds the corners itself
        png = subprocess.run(['magick', icon, '-background', '#6a3fb5', '-flatten', '-gravity', 'center', '-crop', '93%x93%+0+0', '+repage', '-resize', f'{s}x{s}', 'PNG24:-'], capture_output=True, check=True).stdout
        add(o, n, png)
    for n, f in LIC.items(): add(o, 'licenses/' + n + '.txt', open(os.path.join(PORT, f), 'rb').read())
print('built', out, os.path.getsize(out))
