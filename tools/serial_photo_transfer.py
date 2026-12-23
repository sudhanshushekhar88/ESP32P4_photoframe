#!/usr/bin/env python3
"""Send prepared photos and PCM WAV tracks to PiFrame over USB-UART COM3."""
import argparse, struct, sys, time, zlib
from pathlib import Path
try:
    import serial
except ImportError:
    print("Install pyserial: py -m pip install pyserial", file=sys.stderr)
    raise SystemExit(2)

MAGIC=b"PFUP"; ACK=0x06; NAK=0x15; CHUNK=4096; MAX_SIZE=16*1024*1024
EXTS={".jpg",".jpeg",".png",".json",".wav"}

def gather(paths):
    items={}
    for path in paths:
        if not path.exists(): raise FileNotFoundError(path)
        seq=path.rglob("*") if path.is_dir() else [path]
        for f in seq:
            if f.is_file() and f.suffix.lower() in EXTS:
                k=f.name.casefold()
                if k in items and items[k].resolve()!=f.resolve():
                    raise ValueError("Duplicate basename: "+f.name)
                items[k]=f
    return sorted(items.values(),key=lambda p:p.name.casefold())

def ack(port, timeout, phase):
    end=time.monotonic()+timeout
    while time.monotonic()<end:
        b=port.read(1)
        if not b: continue
        if b[0]==ACK: return
        if b[0]==NAK: raise RuntimeError("Device NAK at "+phase+"; inspect ESP log.")
    raise TimeoutError("ACK timeout at "+phase)

def send(port,path):
    size=path.stat().st_size
    name=path.name.encode("utf-8")
    if not 0<size<=MAX_SIZE: raise ValueError(f"{path.name}: size must be 1..{MAX_SIZE}")
    if len(name)>120 or b"/" in name or b"\\" in name: raise ValueError("Invalid basename: "+path.name)
    crc=0
    with path.open("rb") as f:
        for block in iter(lambda:f.read(65536),b""): crc=zlib.crc32(block,crc)
    port.write(MAGIC+struct.pack("<BBII",1,len(name),size,crc&0xffffffff)+name); port.flush()
    ack(port,60,"header")
    sent=0
    reported=0
    with path.open("rb") as f:
        while sent<size:
            chunk=f.read(min(CHUNK,size-sent))
            if not chunk: raise IOError("Unexpected EOF")
            port.write(chunk); port.flush(); ack(port,20,f"chunk {sent}")
            sent+=len(chunk)
            if sent-reported >= 512*1024 or sent == size:
                print(f"\r{path.name}: {sent:,}/{size:,} bytes ({sent*100//size}%)",end="",flush=True)
                reported=sent
    ack(port,15,"final CRC/rename")
    print(f"\r{path.name}: saved and CRC-verified on TF card.      ")

def main():
    ap=argparse.ArgumentParser(description="PiFrame TF-card photo and WAV transfer")
    ap.add_argument("--port",default="COM3"); ap.add_argument("--baud",type=int,default=921600)
    ap.add_argument("paths",nargs="+",type=Path)
    args=ap.parse_args(); files=gather(args.paths)
    if not files: print("No supported JPG/JPEG/PNG/JSON/WAV files."); return 2
    print(f"Transfer {len(files)} files over {args.port} @ {args.baud}. Close serial monitor first.")
    input("Frame booted, TF card mounted? Press Enter to begin...")
    try:
        port=serial.Serial()
        port.port=args.port; port.baudrate=args.baud
        port.timeout=.2; port.write_timeout=10
        # Open COM3 without toggling the bridge's reset lines. The frame must
        # stay booted with TF mounted while the receiver task owns UART0.
        port.dtr=False; port.rts=False
        port.open()
        with port:
            time.sleep(.5)
            for i,p in enumerate(files,1):
                print(f"[{i}/{len(files)}] {p.name} ({p.stat().st_size:,} bytes)")
                send(port,p)
                time.sleep(2.0)  # let the device finish photo rescan/render before the next header
    except Exception as e:
        print("TRANSFER FAILED:",e,file=sys.stderr); return 1
    print("All files sent and CRC-verified."); return 0

if __name__=="__main__": raise SystemExit(main())
