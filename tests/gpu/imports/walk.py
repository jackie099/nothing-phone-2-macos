"""The physical cache walk of NativeAdrenoCpu.cpp with its instructions turned into calls of import.cpp's cache model. Usage: walk.py NativeAdrenoCpu.cpp"""
import re
import sys
s = open(sys.argv[1]).read()
s = s[s.index('IOReturn NativeAdrenoMaintainPhysicalPages('):s.index("/* A user BO's pages become")]
for old, new in [(r'__asm__ volatile\("dc cvac, %0"::"r"\((\w+)\):"memory"\)', r'dc(1,\1)'), (r'__asm__ volatile\("dc civac, %0"::"r"\((\w+)\):"memory"\)', r'dc(2,\1)'),
                 (r'__asm__ volatile\("dc ivac, %0"::"r"\((\w+)\):"memory"\)', r'dc(3,\1)'), (r'__asm__ volatile\("dsb sy":::"memory"\)', '++barriers'),
                 (r'__asm__ volatile\("mrs %0, ctr_el0":"=r"\(ctr\)\)', 'ctr=0x8444c004')]:
    s, n = re.subn(old, new, s)
    assert n, old
assert '__asm__' not in s
print(s)
