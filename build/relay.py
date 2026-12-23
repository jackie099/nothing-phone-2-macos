#!/usr/bin/env python3
"""Compile, on this Mac, the kernel sources a Linux UniXNU build could not: those that need Xcode's SDK.

pong macOS port. The Linux build (buildhost, Docker image unixnu-xnu-toolchain:5, UniXNU branch
pong-linux-arm64e) leaves a request per failed compile in <tree>/build/sdk-relay/requests/: the image's
clang-24 wrapper and sdk-relay-cc.py record the exact command, its directory, and the SDK slot (the -idirafter
Kernel.framework headers, Xcode's macOS SDK on a Mac build). For each request this script:

  1. copies the headers the command searches (its -I/-idirafter directories, the compile directory,
     the source's own directory) from the desktop into uefi/sdk-relay/mirror/work/..., one tar stream;
  2. compiles with Xcode's clang: same arguments, minus the Linux wrapper's flags that only emulate
     Apple clang defaults (the request's CROSS_EXTRA_FLAGS), the SDK slot pointed at this Mac's macOS
     SDK Kernel.framework, paths mapped so debug info and __FILE__ read /work/... as on Linux;
  3. returns the object and a record with the digest of every input to <tree>/build/sdk-relay/objects/.

The Linux build then uses the object as long as its command and its Linux-side inputs are unchanged.
Xcode's SDK stays on the Mac. Run it after a Linux build stops with "need Xcode's macOS SDK", then
rebuild on Linux.
"""
import argparse
import io, tarfile
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import time

HEADER_SUFFIXES = ('.h', '.hpp', '.hh', '.def', '.inc', '.ipp', '.modulemap')
INCLUDE_FLAGS = ('-I', '-idirafter', '-isystem', '-iquote')


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def run(command, **kwargs):
    return subprocess.run(command, check=True, text=True, capture_output=True, **kwargs).stdout


class Desktop:
    def __init__(self, host, root, container_root):
        self.host, self.root, self.container_root = host, root.rstrip('/'), container_root.rstrip('/')
        self.ssh = ['perl', '-e', 'alarm 240; exec @ARGV', 'ssh', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=10', host]

    def host_path(self, container_path):
        """/work/x -> /home/you/pong-uefi-work/x."""
        if not container_path.startswith(self.container_root + '/'):
            raise SystemExit(f'not under {self.container_root}: {container_path}')
        return self.root + container_path[len(self.container_root):]

    def container_path(self, host_path):
        return self.container_root + host_path[len(self.root):]

    def sh(self, script):
        return run(self.ssh + [script])


def units(flags):
    """CROSS_EXTRA_FLAGS as flag units in the form compile records use (-D X, -mllvm X, -Xclang X)."""
    words, out, i = shlex.split(flags), [], 0
    while i < len(words):
        word = words[i]
        if word in ('-mllvm', '-Xclang', '-D', '-U') and i + 1 < len(words):
            out.append((word, words[i + 1])); i += 2; continue
        if word.startswith(('-D', '-U')) and len(word) > 2:
            out.append((word[:2], word[2:]))
        else:
            out.append((word,))
        i += 1
    return out


def strip_units(command, remove):
    out, i = [], 0
    while i < len(command):
        for unit in remove:
            if tuple(command[i:i + len(unit)]) == unit:
                i += len(unit)
                break
        else:
            out.append(command[i]); i += 1
    return out


def include_dirs(command, cwd):
    dirs, i = [], 0
    while i < len(command):
        arg = command[i]
        value = None
        if arg in INCLUDE_FLAGS and i + 1 < len(command):
            value = command[i + 1]; i += 1
        elif arg.startswith(('-I', '-iquote', '-isystem', '-idirafter')) and arg not in INCLUDE_FLAGS:
            value = arg[2:] if arg.startswith('-I') else None
        if value is not None:
            dirs.append(value if value.startswith('/') else str(Path(cwd) / value))
        i += 1
    return dirs


def mirror_inputs(desktop, mirror, request, skip, image):
    """One tar stream from the desktop: headers of every include dir and the compile dir, the source dir.

    find and tar run in the toolchain container, where /work and the build tree's symbolic links (which
    name /work/... paths, broken on the desktop host) resolve as they do for the build; tar stores the
    files under the paths the build uses, so they land at mirror/work/...
    """
    cwd, source = request['cwd'], request['source']
    header_dirs = sorted({str(Path(d)) for d in include_dirs(request['command'], cwd) + [cwd]} - {skip})
    names = ' -o '.join(f"-name '*{suffix}'" for suffix in HEADER_SUFFIXES)
    finds = [f"if [ -d {shlex.quote(d)} ]; then find -L {shlex.quote(d)} -type f \\( {names} \\); fi" for d in header_dirs]
    finds.append(f"find -L {shlex.quote(str(Path(source).parent))} -type f ! -name '*.o' ! -name '*.a' ! -name '*.d'")
    inner = '{ ' + '; '.join(finds) + "; } | sed 's|^/||' | sort -u | tr '\\n' '\\0' | tar --null -C / -chf - -T -"
    # Mount only the touch CLI, output and board. Paths in the request are container paths.
    assert all(os.path.normpath(p).startswith('/work/UniXNU/out-root/') for p in header_dirs)
    script = (f'cd {desktop.root} && timeout 180 docker run --pull=never --rm --network none --name unixnu-pong-merge8p -u 1000:1000 '
              '-v "$PWD/UniXNU-merge8p:/work/UniXNU:ro" -v "$PWD/out-merge8p:/work/UniXNU/out-root:ro" '
              '-v "$PWD/track-merge8p/board-pmos:/work/UniXNU-pong-root:ro" '
              f'{image} sh -c {shlex.quote(inner)} >out-merge8p/merge8p-headers.tar')
    mirror.mkdir(parents=True, exist_ok=True)
    header_tar = Path(__file__).parent/'headers.tar'
    with header_tar.open('wb') as out:
        subprocess.run(desktop.ssh + [script+' && cat out-merge8p/merge8p-headers.tar'], stdout=out,check=True)
    digest=desktop.sh(f'cd {desktop.root} && md5sum out-merge8p/merge8p-headers.tar').split()[0]
    assert digest==hashlib.md5(header_tar.read_bytes()).hexdigest()
    print('Header tar md5',digest)
    subprocess.run(['tar','xf',str(header_tar),'-C',str(mirror)],check=True)
    return mirror / desktop.container_root.lstrip('/')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--host', default='buildhost')
    parser.add_argument('--host-root', default='/home/you/pong-uefi-work', help='the desktop directory mounted at /work')
    parser.add_argument('--container-root', default='/work')
    parser.add_argument('--image', default='unixnu-xnu-toolchain:5', help='toolchain image on the desktop (for /work paths)')
    parser.add_argument('--mirror', type=Path, default=Path(__file__).resolve().parent / 'mirror')
    parser.add_argument('--only', action='append', help='source stem(s) to relay (default: every request)')
    parser.add_argument('--list', action='store_true', help='only list the pending requests')
    args = parser.parse_args()
    desktop = Desktop(args.host, args.host_root, args.container_root)
    mirror = args.mirror.resolve()
    found = desktop.sh(f"find {shlex.quote(args.host_root)}/out-merge8p/pong/macos-27.3-26C5035r/pong_macos/tree/build/sdk-relay/requests -name 'Pong*-*.json' 2>/dev/null || true").split()
    if args.only:
        found = [path for path in found if Path(path).stem.rsplit('-', 1)[0] in args.only]
    if not found:
        print('No relay requests on the desktop.')
        return
    if args.list:
        print('\n'.join(found))
        return
    clang = run(['xcrun', '--sdk', 'iphoneos', '--find', 'clang']).strip()
    sdk = Path(run(['xcrun', '--sdk', 'macosx', '--show-sdk-path']).strip())
    sdk_kernel = sdk / 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers'
    # As `xcrun --sdk iphoneos clang` on a Mac build: the iPhoneOS SDK as clang's implicit sysroot (the compile
    # passes -nostdlibinc, so it supplies no headers; it only keeps -Wincompatible-sysroot quiet).
    iphoneos_sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path']).strip()
    toolchain = dict(clang=clang, sdkroot=iphoneos_sdk, clang_version=run([clang, '--version']).splitlines()[0],
                     xcode=' '.join(run(['xcodebuild', '-version']).split()),
                     macos_sdk=str(sdk), macos_sdk_version=run(['xcrun', '--sdk', 'macosx', '--show-sdk-version']).strip())
    failures = []
    for request_path in found:
        reqdir, reqfile = Path(request_path).parent,Path(request_path).name
        req = subprocess.check_output(desktop.ssh + [f'cd {reqdir} && tar cf - {reqfile}'])
        raw = tarfile.open(fileobj=io.BytesIO(req)).extractfile(reqfile).read()
        assert hashlib.md5(raw).hexdigest() == desktop.sh(f'cd {reqdir} && md5sum {reqfile}').split()[0]
        request = json.loads(raw)
        assert request['source'].split('/kits/pong/')[1] in ('Panel/PongPowerButton.cpp','Panel/PongLight.cpp','Touch/PongDigitizer.cpp','Touch/PongKeyboard.cpp','Adsp/PongPCM.cpp')
        assert '/work/UniXNU/out-root/' in request['cwd']
        stem = request.get('name') or Path(request_path).stem
        print(f'== {Path(request["source"]).name} ({stem}): mirroring headers')
        work = mirror_inputs(desktop, mirror, request, skip=str(Path(request['sdk_kernel'])), image=args.image)
        local_root = str(work)
        prefix = args.container_root + '/'

        def to_local(value):
            """Map a leading /work/ (alone, after a joined include flag, or after '=') to the mirror."""
            for head in ('', '-I', '-iquote', '-isystem', '-idirafter', '-include'):
                if value.startswith(head + prefix):
                    return head + local_root + '/' + value[len(head + prefix):]
            if '=' + prefix in value:
                key, _, rest = value.partition('=' + prefix)
                return f'{key}={local_root}/{rest}'
            return value

        command = strip_units(request['command'], units(request.get('cross_extra_flags', '')))
        compiler = clang + '++' if '++' in Path(request['command'][0]).name else clang
        command = [compiler] + [str(sdk_kernel) if arg == request['sdk_kernel'] else to_local(arg) for arg in command[1:]]
        command.append(f'-ffile-prefix-map={local_root}={args.container_root}')
        output = Path(command[command.index('-o') + 1])
        depfile = Path(command[command.index('-MF') + 1]) if '-MF' in command else output.with_suffix('.d')
        output.parent.mkdir(parents=True, exist_ok=True)
        cwd = Path(to_local(request['cwd']))
        cwd.mkdir(parents=True, exist_ok=True)
        print(f'== {stem}: compiling with {toolchain["clang_version"]}, macOS SDK {toolchain["macos_sdk_version"]}')
        started = time.time()
        result = subprocess.run(command, cwd=cwd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                env=dict(os.environ, SDKROOT=iphoneos_sdk))
        (output.parent / f'{stem}.mac-command.json').write_text(json.dumps(command, indent=2) + '\n')
        (output.parent / f'{stem}.mac.log').write_text(result.stdout)
        if result.returncode:
            print(result.stdout[-6000:])
            failures.append(stem)
            continue
        linux_inputs, sdk_inputs = {}, {}
        deps = depfile.read_text().replace('\\\n', ' ').split(':', 1)[1]
        for name in shlex.split(deps):
            path = Path(name) if Path(name).is_absolute() else cwd / name
            resolved = str(path)
            if resolved.startswith(local_root + '/'):
                linux_inputs[args.container_root + resolved[len(local_root):]] = sha(path)
            else:
                sdk_inputs[str(path.resolve())] = sha(path)
        record = dict(command=request['command'], cwd=request['cwd'], source=request['source'],
                      mac_command=command, toolchain=toolchain, log=result.stdout,
                      linux_inputs=linux_inputs, sdk_inputs=sdk_inputs, object_sha256=sha(output),
                      compile_seconds=round(time.time() - started, 1), built=time.strftime('%Y-%m-%dT%H:%M:%S%z'))
        local_record = output.parent / f'{stem}.relay.json'
        local_record.write_text(json.dumps(record, indent=2) + '\n')
        objects = str(Path(request_path).parent.parent / 'objects')
        desktop.sh(f'mkdir -p {shlex.quote(objects)}')
        stream=io.BytesIO()
        with tarfile.open(fileobj=stream,mode='w') as tar:
            tar.add(output, arcname=stem+'.o')
            tar.add(local_record,arcname=stem+'.relay.json')
        data=subprocess.check_output(desktop.ssh + [f'cd {objects} && tar xf - && md5sum {stem}.o {stem}.relay.json'],input=stream.getvalue())
        for local, line in zip([output,local_record],data.decode().splitlines(),strict=True):
            assert line.split()[0]==hashlib.md5(local.read_bytes()).hexdigest()
            print(line)
        print(f'PASS {stem}: {output.stat().st_size} bytes, {len(linux_inputs)} desktop inputs, '
              f'{len(sdk_inputs)} Xcode inputs ({sum(1 for p in sdk_inputs if p.startswith(str(sdk.resolve())))} from the macOS SDK)')
    if failures:
        raise SystemExit(f'Mac compile failed: {", ".join(failures)} (logs in {mirror})')


if __name__ == '__main__':
    main()
