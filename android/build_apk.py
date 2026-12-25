"""Builds the Android app without Gradle: CMake/NDK for the game, then javac, d8, aapt2 and apksigner.
Usage: python -I build_apk.py [--release]
Set ANDROID_SDK and ANDROID_JDK, or put the two folders in android/local_paths.txt, one per line."""
import os, shutil, struct, subprocess, sys, zipfile, zlib, glob
HERE = os.path.dirname(os.path.abspath(__file__)).replace('\\', '/')
PORT = os.path.dirname(HERE)
LOCAL = HERE + '/local_paths.txt'
local = open(LOCAL, encoding='utf-8').read().split('\n') if os.path.exists(LOCAL) else ['', '']
SDK = (os.environ.get('ANDROID_SDK') or local[0].strip()).replace('\\', '/')
JDK = (os.environ.get('ANDROID_JDK') or local[1].strip()).replace('\\', '/')
if not SDK or not JDK: sys.exit('set ANDROID_SDK and ANDROID_JDK to their folders')
NDK, BT, JAR = SDK + '/ndk/27.2.12479018', SDK + '/build-tools/34.0.0', SDK + '/platforms/android-34/android.jar'
REL = '--release' in sys.argv
VERSION, CODE = '0.9.0', '900'
OUT = HERE + ('/out-release' if REL else '/out')
def run(*a, **k):
    r = subprocess.run(a, capture_output=True, text=True, **k)
    if r.returncode:
        sys.exit('FAILED: %s\n%s%s' % (a[0], r.stdout[-6000:], r.stderr[-6000:]))
    return r.stdout
def java(jar, cls, *a): return run(JDK + '/bin/java', '-cp', jar, cls, *a)
def align16(src, dst):
    """zipalign with the libraries on 16 KB boundaries (newer phones); build-tools 34's own zipalign only knows 4 KB"""
    with zipfile.ZipFile(src) as i, open(dst, 'wb') as raw, zipfile.ZipFile(raw, 'w') as o:
        for e in i.infolist():
            data = i.read(e.filename)
            n = zipfile.ZipInfo(e.filename, (2020, 1, 1, 0, 0, 0))
            n.compress_type = e.compress_type
            if e.compress_type == zipfile.ZIP_STORED:
                to = 16384 if e.filename.endswith('.so') else 4
                pad = -(raw.tell() + 30 + len(e.filename.encode())) % to
                if 0 < pad < 4: pad += to
                if pad: n.extra = b'\x35\xd9' + (pad - 4).to_bytes(2, 'little') + bytes(pad - 4)
            o.writestr(n, data)
B = OUT + '/native'
ninja = shutil.which('ninja') or SDK + '/cmake/3.22.1/bin/ninja.exe'
CROSS = ['-G', 'Ninja', '-DCMAKE_MAKE_PROGRAM=' + ninja, '-DCMAKE_TOOLCHAIN_FILE=' + NDK + '/build/cmake/android.toolchain.cmake',
         '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-26', '-DANDROID_STL=c++_static', '-DCMAKE_BUILD_TYPE=Release']
if not os.path.exists(HERE + '/build-dynarmic/src/dynarmic/libdynarmic.a'):
    run('cmake', '-S', PORT + '/external/dynarmic', '-B', HERE + '/build-dynarmic', *CROSS, '-DDYNARMIC_FRONTENDS=A32', '-DDYNARMIC_TESTS=OFF',
        '-DDYNARMIC_USE_BUNDLED_EXTERNALS=ON', '-DBoost_INCLUDE_DIR=' + PORT + '/external/boost_1_86_0',
        '-DCMAKE_CXX_FLAGS=' + ' '.join('-include ' + h for h in 'cstdlib vector memory string cstring algorithm functional optional array'.split()))
    run('cmake', '--build', HERE + '/build-dynarmic')
if not os.path.exists(HERE + '/build-sdl/libSDL3.so'):
    run('cmake', '-S', PORT + '/external/SDL', '-B', HERE + '/build-sdl', *CROSS, '-DSDL_SHARED=ON', '-DSDL_STATIC=OFF', '-DSDL_TESTS=OFF')
    run('cmake', '--build', HERE + '/build-sdl')
def plain_png(path, w, h, rgba):
    """stands in for the released app's icon and logo, which are drawn from the game's art and not in the public source"""
    if os.path.exists(path): return
    os.makedirs(os.path.dirname(path), exist_ok=True)
    chunk = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
                           + chunk(b'IDAT', zlib.compress((b'\0' + bytes(rgba) * w) * h)) + chunk(b'IEND', b''))
plain_png(HERE + '/res/mipmap-xxxhdpi/ic_back.png', 432, 432, (106, 63, 181, 255))
plain_png(HERE + '/res/mipmap-xxxhdpi/ic_front.png', 432, 432, (0, 0, 0, 0))
plain_png(HERE + '/res/drawable-nodpi/logo.png', 512, 256, (0, 0, 0, 0))
run('cmake', '-S', HERE, '-B', B, '-G', 'Ninja', '-DCMAKE_MAKE_PROGRAM=' + ninja, '-DCMAKE_TOOLCHAIN_FILE=' + NDK + '/build/cmake/android.toolchain.cmake',
    '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-26', '-DANDROID_STL=c++_static', '-DCMAKE_BUILD_TYPE=Release', '-DHEMAN_RELEASE=' + ('ON' if REL else 'OFF'))
run('cmake', '--build', B)
for d in ('gen', 'classes', 'dex', 'lib'):
    shutil.rmtree(OUT + '/' + d, ignore_errors=True); os.makedirs(OUT + '/' + d)
run(BT + '/aapt2', 'compile', '--dir', HERE + '/res', '-o', OUT + '/res.zip')
apk = OUT + '/unsigned.apk'
run(BT + '/aapt2', 'link', '-o', apk, '-I', JAR, '--manifest', HERE + '/AndroidManifest.xml', '--java', OUT + '/gen', '--auto-add-overlay',
    '--version-code', CODE, '--version-name', VERSION, *([] if REL else ['--debug-mode']), OUT + '/res.zip')
src = [f for r in (HERE + '/java', OUT + '/gen', PORT + '/external/SDL/android-project/app/src/main/java') for f in glob.glob(r + '/**/*.java', recursive=True)]
args = OUT + '/sources.txt'
open(args, 'w').write('\n'.join('"%s"' % f.replace('\\', '/') for f in src))
run(JDK + '/bin/javac', '-nowarn', '-parameters', '-encoding', 'UTF-8', '--release', '11', '-classpath', JAR, '-d', OUT + '/classes', '@' + args)
cf = OUT + '/classes.jar'
with zipfile.ZipFile(cf, 'w') as z:
    for f in glob.glob(OUT + '/classes/**/*.class', recursive=True): z.write(f, os.path.relpath(f, OUT + '/classes').replace('\\', '/'))
java(BT + '/lib/d8.jar', 'com.android.tools.r8.D8', '--release', '--min-api', '26', '--lib', JAR, '--output', OUT + '/dex', cf)
strip = NDK + '/toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-strip.exe'
EXT = PORT + '/external'
LICENSES = {'SDL3': '/SDL/LICENSE.txt', 'zlib': '/zlib/LICENSE', 'dynarmic': '/dynarmic/LICENSE.txt', 'fmt': '/dynarmic/externals/fmt/LICENSE',
            'mcl': '/dynarmic/externals/mcl/LICENSE', 'robin-map': '/dynarmic/externals/robin-map/LICENSE',
            'oaknut': '/dynarmic/externals/oaknut/LICENSE'}
with zipfile.ZipFile(apk, 'a') as z:
    for n, f in LICENSES.items(): z.write(EXT + f, 'assets/licenses/' + n + '.txt', zipfile.ZIP_DEFLATED)
    for n in ('boost', 'dejavu-fonts'): z.write(PORT + '/tools/release/licenses/' + n + '.txt', 'assets/licenses/' + n + '.txt', zipfile.ZIP_DEFLATED)
    z.write(OUT + '/dex/classes.dex', 'classes.dex', zipfile.ZIP_DEFLATED)
    for n, f in (('libmain.so', B + '/libmain.so'), ('libSDL3.so', HERE + '/build-sdl/libSDL3.so')):
        run(strip, '--strip-unneeded', '-o', OUT + '/lib/' + n, f)
        z.write(OUT + '/lib/' + n, 'lib/arm64-v8a/' + n, zipfile.ZIP_STORED)
align16(apk, OUT + '/aligned.apk')
if REL:
    # The permanent key lives outside the source tree and is never published. Every future version must be signed with it.
    key = os.environ.get('HEMAN_KEY_DIR', os.path.dirname(PORT) + '/android-signing-key')
    ks, pw = key + '/heman-consolized-release.keystore', key + '/password.txt'
    if not (os.path.exists(ks) and os.path.exists(pw)):
        sys.exit('no release key in ' + key + '; unsigned: ' + OUT + '/aligned.apk')
    final = OUT + '/HeMan-Consolized-Android-v' + VERSION + '.apk'
    java(BT + '/lib/apksigner.jar', 'com.android.apksigner.ApkSignerTool', 'sign', '--ks', ks, '--ks-pass', 'file:' + pw, '--v1-signing-enabled', 'false', '--v4-signing-enabled', 'false', '--out', final, OUT + '/aligned.apk')
    print(java(BT + '/lib/apksigner.jar', 'com.android.apksigner.ApkSignerTool', 'verify', '--print-certs', final))
    kit = PORT + '/release/v' + VERSION + '_kit'  # one folder per version: the Windows zip and this APK together
    os.makedirs(kit, exist_ok=True)
    final = shutil.copy2(final, kit)
    print('built', final, os.path.getsize(final)); sys.exit()
ks = HERE + '/debug.keystore'
if not os.path.exists(ks):
    run(JDK + '/bin/keytool', '-genkeypair', '-keystore', ks, '-storepass', 'android', '-keypass', 'android', '-alias', 'debug', '-keyalg', 'RSA',
        '-keysize', '2048', '-validity', '10000', '-dname', 'CN=Android Debug,O=Android,C=US')
final = OUT + '/heman-consolized-debug.apk'
java(BT + '/lib/apksigner.jar', 'com.android.apksigner.ApkSignerTool', 'sign', '--ks', ks, '--ks-pass', 'pass:android', '--out', final, OUT + '/aligned.apk')
print('built', final, os.path.getsize(final))
