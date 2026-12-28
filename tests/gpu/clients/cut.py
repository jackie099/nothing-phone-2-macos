"""The pieces of NativeAdrenoPublish.cpp that decide who may use the GPU, each in a function for test.cpp. Usage: cut.py NativeAdrenoPublish.cpp"""
import sys
src = open(sys.argv[1]).read()


def cut(first, last):
    assert src.count(first) == 1, (src.count(first), first)
    at = src.index(first)
    return src[at:src.index(last, at) + len(last)]


print(cut('static IOReturn drainShared()\n', '\n}\n'))
print('static unsigned *admittedNow;\nstatic IOReturn admit(bool render_server,bool mounted) {\n    const uint32_t places=pong_gpu_guest;')
print(cut('    static unsigned admitted=0;\n', '} place{guest,true};\n'), end='')
print('    admittedNow=&admitted;\n    if(!mounted)return kIOReturnNoMemory;\n    place.held=false;\n    return kIOReturnSuccess;\n}')
print('static IOReturn before(Client *connection,bool is_submit) {')
print(cut('        IOReturn drained=kIOReturnSuccess;\n', 'drained=drainShared();\n') + '    return drained;\n}')
print('static bool refusedOf(Client *connection,IOReturn status) {')
print(cut('            const bool refused=', '\n') + '    return refused;\n}')
print('static bool wrongTable(bool shared,Space *space_,uint64_t ttbr) {')
print('    return ' + cut('(shared && space_?', 'ttbr!=g.vm->ttbr0())') + ';\n}')
