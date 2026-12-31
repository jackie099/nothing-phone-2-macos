"""Part of the kit on the build host (loop/kit/expect.py), like programs.py: a check that counts what is ours has to count one more when the board
has one more. Each entry: the board file and the text in it that decide, the check, and its replacements, which must fit exactly once. Nothing is
taken out of a check: the new count comes with the name of what is new."""

from pathlib import Path

EXPECT = [
    # awdl0 has a name of its own (AirDrop's link)
    ('scripts/PongAirPort.h', 'const char *getNamePrefix() const override', 'check-net.py', [
        ("assert len(overrides)==6 and all(any(name in sym for sym in overrides) for name in ['attachToDataLinkLayer','performCommand','newUserClient']),overrides",
         "assert len(overrides)==7 and all(any(name in sym for sym in overrides) for name in ['attachToDataLinkLayer','performCommand','newUserClient','getNamePrefix']),overrides"),
        ('family targets and six owned overrides', 'family targets and seven owned overrides')]),
    # Wi-Fi pulls what it sends from macOS's queues
    ('scripts/PongEthernet.cpp', 'iface->configureOutputPullModel(', 'check-net.py', [
        ("assert len(abi['slots'])==400 and count==16,count",
         "assert len(abi['slots'])==400 and count==18 and {'__ZN12PongEthernet18configureInterfaceEP18IONetworkInterface',"
         "'__ZN12PongEthernet11outputStartEP18IONetworkInterfacej'}<=names.keys(),count"),
        ('slot diversities and 16 owned overrides', 'slot diversities and 18 owned overrides')]),
]


# A check of the parent image whose words are no longer true, and the one that has taken its place: the old one counts as passed when the new one has.
RENAMED = {
    '/defaults kern.maxvnodes 32768 (bcm2837 config caps the computed size at 1024) and vmm-present 1':
    '/defaults vmm-present 1, no kern.maxvnodes: the kernel has the tables of a Mac and counts them itself',
}


def names(parent, passed):
    return [RENAMED[n] if RENAMED.get(n) in passed else n for n in parent]


# What the board tells XnuPrelink about Apple's modules, beside UniXNU's own lists of the same kind.
SITES = ['scripts/fileset-26C5035r-nfs-symbols.json']


def apply(build, write, say, die):
    for name in SITES:
        if (build.board / name).is_file():
            write(build.unixnu / 'kits/XnuPrelink/fixtures' / Path(name).name, (build.board / name).read_bytes())
    for name, text, check, swaps in EXPECT:
        if text not in (build.board / name).read_text():
            continue
        path = build.scripts / check
        now = path.read_text()
        if all(now.count(new) == 1 and not now.count(old) for old, new in swaps):
            continue  # a quick build starts from a track that counts it already
        for old, new in swaps:
            if now.count(old) != 1:
                die(f'{check}: "{old[:60]}" is there {now.count(old)} times')
            now = now.replace(old, new)
        write(path, now)
        say(f'expect {check}: {text}')
