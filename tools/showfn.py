"""Print generated C for a function: showfn.py 8C0F4CB2 [maxlines]"""
import sys,glob,re
a=sys.argv[1].upper(); n=int(sys.argv[2]) if len(sys.argv)>2 else 120
for f in sorted(glob.glob('src/game/game_code_*.c')):
    s=open(f).read()
    i=s.find('static void impl_%s(SH4CPU *cpu, uint32_t entry) {'%a)
    if i<0: i=s.find('void func_%s(SH4CPU *cpu) {\n'%a)
    if i>=0:
        print('\n'.join(s[i:].split('\n')[:n])); break
else: print('not found')
