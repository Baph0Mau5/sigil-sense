import sys,zlib,struct
def conv(src,dst,k=4):
    d=open(src,'rb').read(); parts=d.split(b'\n',3); w,h=map(int,parts[1].split()); pix=parts[3]
    rows=[]
    for y in range(h):
        row=b''.join(pix[(y*w+x)*3:(y*w+x)*3+3]*k for x in range(w))
        rows+= [b'\0'+row]*k
    raw=zlib.compress(b''.join(rows))
    ch=lambda t,b: struct.pack('>I',len(b))+t+b+struct.pack('>I',zlib.crc32(t+b))
    open(dst,'wb').write(b'\x89PNG\r\n\x1a\n'+ch(b'IHDR',struct.pack('>IIBBBBB',w*k,h*k,8,2,0,0,0))+ch(b'IDAT',raw)+ch(b'IEND',b''))
for a in sys.argv[1:]: conv(a,a[:-4]+'.png')
