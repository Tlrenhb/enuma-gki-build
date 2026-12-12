# SPDX-License-Identifier: GPL-2.0-only
import struct,glob,sys,os
kern=sys.argv[1] if len(sys.argv)>1 else '.'
exports={}
for f in [os.path.join(kern,'out/Module.symvers'),os.path.join(kern,'out/vmlinux.symvers')]:
    if not os.path.exists(f):continue
    for line in open(f):
        p=line.split()
        if len(p)>1:
            try:exports[p[1]]=int(p[0],16)
            except ValueError:pass
def sec(d,want):
    if d[:4]!=b'\x7fELF' or d[4]!=2 or d[5]!=1:return b''
    shoff=struct.unpack_from('<Q',d,40)[0];esz=struct.unpack_from('<H',d,58)[0];num=struct.unpack_from('<H',d,60)[0];si=struct.unpack_from('<H',d,62)[0]
    s=struct.unpack_from('<IIQQQQIIQQ',d,shoff+si*esz);ss=d[s[4]:s[4]+s[5]]
    for i in range(num):
        sh=struct.unpack_from('<IIQQQQIIQQ',d,shoff+i*esz);p=sh[0];e=ss.find(b'\0',p)
        if ss[p:e].decode('ascii','replace')==want:return d[sh[4]:sh[4]+sh[5]]
    return b''
cnt=0;bad=[];miss=[];nko=0
for ko in glob.glob(os.path.join(kern,'out/**/*.ko'),recursive=True):
    d=open(ko,'rb').read();s=sec(d,'__versions');nko+=1
    if not s:continue
    if len(s)%64:bad.append((ko,'badsec'));continue
    for p in range(0,len(s),64):
        crc=struct.unpack_from('<Q',s,p)[0];sym=s[p+8:p+64].split(b'\0',1)[0].decode('ascii','replace');cnt+=1
        if sym not in exports:miss.append((ko,sym))
        elif crc!=exports[sym]:bad.append((ko,sym))
print('CRC gate: ko=%d entries=%d mismatch=%d missing=%d'%(nko,cnt,len(bad),len(miss)))
if bad or miss:
    print('MISMATCH',bad[:20]);print('MISSING',miss[:20]);sys.exit(1)
if cnt==0:
    print('ERROR: no __versions parsed (MODVERSIONS off?)');sys.exit(1)
print('CRC gate PASS')
