"""Builds the Android app without Gradle: CMake/NDK for the game, then javac, d8, aapt2 and apksigner.
Usage: python -I build_apk.py [--release] [--arm32] [--own-core]
--own-core uses src/arm_core.h in place of dynarmic: a test of what iOS would need, where making code at run time is not allowed.
--arm32 builds for 32-bit ARM devices (many TV boxes and projectors), which run the game's code directly. Its debug
build has a package name of its own, so it can sit beside the normal app.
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
REL = '--release' in sys.argv or '--preview' in sys.argv
ARM32 = '--arm32' in sys.argv
VERSION, CODE = '0.9.3', '906'
PREVIEW = '--preview' in sys.argv  # for testers: signed like a release, installs over the last release, in its own folder
if PREVIEW: VERSION, CODE = '0.9.4-preview1', '907'
ABI, SUF = ('armeabi-v7a', '32') if ARM32 else ('arm64-v8a', '')
OWN = '--own-core' in sys.argv
if OWN: SUF = 'core'
SDL = HERE + ('/build-sdl-arm32' if ARM32 else '/build-sdl')
OUT = HERE + ('/out-release' if REL else '/out') + SUF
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
         '-DANDROID_ABI=' + ABI, '-DANDROID_PLATFORM=android-26', '-DANDROID_STL=c++_static', '-DCMAKE_BUILD_TYPE=Release']
if not ARM32 and not os.path.exists(HERE + '/build-dynarmic/src/dynarmic/libdynarmic.a'):
    run('cmake', '-S', PORT + '/external/dynarmic', '-B', HERE + '/build-dynarmic', *CROSS, '-DDYNARMIC_FRONTENDS=A32', '-DDYNARMIC_TESTS=OFF',
        '-DDYNARMIC_USE_BUNDLED_EXTERNALS=ON', '-DBoost_INCLUDE_DIR=' + PORT + '/external/boost_1_86_0',
        '-DCMAKE_CXX_FLAGS=' + ' '.join('-include ' + h for h in 'cstdlib vector memory string cstring algorithm functional optional array'.split()))
    run('cmake', '--build', HERE + '/build-dynarmic')
if not os.path.exists(SDL + '/libSDL3.so'):
    run('cmake', '-S', PORT + '/external/SDL', '-B', SDL, *CROSS, '-DSDL_SHARED=ON', '-DSDL_STATIC=OFF', '-DSDL_TESTS=OFF')
    run('cmake', '--build', SDL)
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
    '-DANDROID_ABI=' + ABI, '-DANDROID_PLATFORM=android-26', '-DANDROID_STL=c++_static', '-DCMAKE_BUILD_TYPE=Release', '-DHEMAN_RELEASE=' + ('ON' if REL else 'OFF'), '-DHEMAN_ARM_CORE=' + ('ON' if OWN else 'OFF'))
run('cmake', '--build', B)
for d in ('gen', 'classes', 'dex', 'lib'):
    shutil.rmtree(OUT + '/' + d, ignore_errors=True); os.makedirs(OUT + '/' + d)
run(BT + '/aapt2', 'compile', '--dir', HERE + '/res', '-o', OUT + '/res.zip')
apk = OUT + '/unsigned.apk'
run(BT + '/aapt2', 'link', '-o', apk, '-I', JAR, '--manifest', HERE + '/AndroidManifest.xml', '--java', OUT + '/gen', '--auto-add-overlay',
    '--version-code', CODE, '--version-name', VERSION, *([] if REL else ['--debug-mode']),
    *(['--rename-manifest-package', 'com.orkosoftware.hemanconsolized.test' + ('' if OWN else SUF)] if not REL else []), OUT + '/res.zip')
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
if ARM32:  # these are only in the translator
    for n in ('dynarmic', 'fmt', 'mcl', 'robin-map', 'oaknut'): del LICENSES[n]
with zipfile.ZipFile(apk, 'a') as z:
    for n, f in LICENSES.items(): z.write(EXT + f, 'assets/licenses/' + n + '.txt', zipfile.ZIP_DEFLATED)
    for n in ('boost', 'dejavu-fonts'): z.write(PORT + '/tools/release/licenses/' + n + '.txt', 'assets/licenses/' + n + '.txt', zipfile.ZIP_DEFLATED)
    z.write(OUT + '/dex/classes.dex', 'classes.dex', zipfile.ZIP_DEFLATED)
    for n, f in (('libmain.so', B + '/libmain.so'), ('libSDL3.so', SDL + '/libSDL3.so')):
        run(strip, '--strip-unneeded', '-o', OUT + '/lib/' + n, f)
        z.write(OUT + '/lib/' + n, 'lib/' + ABI + '/' + n, zipfile.ZIP_STORED)
align16(apk, OUT + '/aligned.apk')
if REL:
    # The permanent key lives outside the source tree and is never published. Every future version must be signed with it.
    key = os.environ.get('HEMAN_KEY_DIR', os.path.dirname(PORT) + '/android-signing-key')
    ks, pw = key + '/heman-consolized-release.keystore', key + '/password.txt'
    if not (os.path.exists(ks) and os.path.exists(pw)):
        sys.exit('no release key in ' + key + '; unsigned: ' + OUT + '/aligned.apk')
    final = OUT + '/HeMan-Consolized-Android-' + ('32bit-' if ARM32 else 'own-core-' if OWN else '') + 'v' + VERSION + ('-test' if ARM32 or OWN else '') + '.apk'
    java(BT + '/lib/apksigner.jar', 'com.android.apksigner.ApkSignerTool', 'sign', '--ks', ks, '--ks-pass', 'file:' + pw, '--v1-signing-enabled', 'false', '--v4-signing-enabled', 'false', '--out', final, OUT + '/aligned.apk')
    print(java(BT + '/lib/apksigner.jar', 'com.android.apksigner.ApkSignerTool', 'verify', '--print-certs', final))
    if ARM32 or OWN: print('built', final, os.path.getsize(final)); sys.exit()  # a test build: kept out of the published kit
    kit = PORT + '/release/v' + VERSION + ('' if PREVIEW else '_kit')  # one folder per version: the Windows zip and this APK together
    os.makedirs(kit, exist_ok=True)
    final = shutil.copy2(final, kit)
    print('built', final, os.path.getsize(final)); sys.exit()
ks = HERE + '/debug.keystore'
if not os.path.exists(ks):
    run(JDK + '/bin/keytool', '-genkeypair', '-keystore', ks, '-storepass', 'android', '-keypass', 'android', '-alias', 'debug', '-keyalg', 'RSA',
        '-keysize', '2048', '-validity', '10000', '-dname', 'CN=Android Debug,O=Android,C=US')
final = OUT + '/heman-consolized' + SUF + '-debug.apk'
java(BT + '/lib/apksigner.jar', 'com.android.apksigner.ApkSignerTool', 'sign', '--ks', ks, '--ks-pass', 'pass:android', '--out', final, OUT + '/aligned.apk')
print('built', final, os.path.getsize(final))
