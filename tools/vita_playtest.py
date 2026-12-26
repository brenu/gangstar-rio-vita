#!/usr/bin/env python3
"""Small reversible input steps and evidence during an observed hardware playtest."""
import argparse
import json
import hashlib
import socket
import time
from pathlib import Path
from spawn_fps import ftp_open, ftp_get, windows, EBOOT, DATA
ROOT=Path(__file__).resolve().parents[1]
def command(host,line):
    with socket.create_connection((host,1338),timeout=10) as s:
        s.settimeout(45);s.sendall((line+'\n').encode());out=b''
        while b'\n' not in out:
            part=s.recv(65536)
            if not part:break
            out+=part
    return out.decode(errors='replace').strip()
def photos(ftp):
    root='/ux0:/picture/SCREENSHOT'
    found=[]
    for directory in ftp.nlst(root+'/'):
        name=directory.rsplit('/',1)[-1]
        if name in ('.','..'):continue
        path=directory if directory.startswith('/') else root+'/'+name
        try:
            for entry in ftp.nlst(path+'/'):
                base=entry.rsplit('/',1)[-1]
                if base.lower().endswith(('.png','.jpg','.jpeg')):
                    found.append((base,entry if entry.startswith('/') else path+'/'+base))
        except Exception:continue
    return sorted(found)
def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--host',default='192.168.3.79');p.add_argument('--input',default='')
    p.add_argument('--capture',action='store_true');p.add_argument('--label',default='')
    p.add_argument('--observe',type=int,default=0,help='Observe fresh performance windows for this many seconds, without input')
    a=p.parse_args()
    for item in a.input.split(';'):
        item=item.strip()
        if item and item.split()[0] not in ('press','release','wait'):p.error('only press, release and wait input commands')
    evidence=ROOT/'work/hardware'/time.strftime('play-%Y%m%d-%H%M%S');evidence.mkdir(parents=True)
    if a.observe:
        initial=ftp_get(a.host,DATA+'port.log');mark=len(windows(initial))
        executable=ftp_get(a.host,EBOOT);cfg=ftp_get(a.host,DATA+'perf.cfg')
        provenance={'label':a.label,'input_sent':False,'initial_windows':mark,
            'eboot_sha256':hashlib.sha256(executable).hexdigest(),'cfg_sha256':hashlib.sha256(cfg).hexdigest()}
        (evidence/'provenance.json').write_text(json.dumps(provenance,indent=2)+'\n')
        end=time.monotonic()+a.observe;last=mark
        while time.monotonic()<end:
            time.sleep(min(5,max(0,end-time.monotonic())))
            log=ftp_get(a.host,DATA+'port.log');(evidence/'port.log').write_bytes(log);rows=windows(log)
            if len(rows)>last:
                row=rows[-1];print('windows=',len(rows)-mark,'fps=',row.get('fps'),'worst_ms=',row.get('worst_us',0)/1000,flush=True);last=len(rows)
        fresh=rows[mark:]
        gameplay=[r for r in fresh if r.get('frames',0)>0 and r.get('gameplay_frames',0)==r['frames']]
        frames=sum(r['frames'] for r in gameplay);span=sum(r['frames']*r['frame_us'] for r in gameplay)/1e6
        result={**provenance,'complete_gameplay_windows':len(gameplay),'seconds_gameplay':round(span,2),
            'fps':round(frames/span,2) if span else None,'min_window_fps':min((r['fps'] for r in gameplay),default=None),
            'max_window_fps':max((r['fps'] for r in gameplay),default=None),
            'worst_ms':max((r['worst_us']/1000 for r in gameplay),default=None),
            'over50ms':sum(r['over50ms'] for r in gameplay),'over100ms':sum(r['over100ms'] for r in gameplay),
            'heap_used_max_mib':max((r['heap_used_k']/1024 for r in gameplay),default=None),
            'vram_free_min_mib':min((r['vram_free_k']/1024 for r in gameplay),default=None),
            'vglram_free_min_mib':min((r['vglram_free_k']/1024 for r in gameplay),default=None)}
        (evidence/'windows.json').write_text(json.dumps(fresh,indent=2)+'\n')
        (evidence/'result.json').write_text(json.dumps(result,indent=2)+'\n')
        print(json.dumps(result),flush=True);print('Evidence:',evidence,flush=True)
        return
    if a.input:
        try: print(command(a.host,a.input),flush=True)
        finally: print(command(a.host,'release all'),flush=True)
    if a.capture:
        with ftp_open(a.host) as ftp: before={path for _,path in photos(ftp)}
        reply=command(a.host,'screenshot');print(reply,flush=True)
        if 'requested' not in reply.lower():
            raise SystemExit('Native screenshot unavailable; no synthetic PS/Start sent')
        for _ in range(8):
            time.sleep(1)
            with ftp_open(a.host) as ftp: added=[x for x in photos(ftp) if x[1] not in before]
            if added:
                for i,(name,remote) in enumerate(added):
                    data=ftp_get(a.host,remote)
                    if data:
                        target=evidence/('display-'+str(i)+Path(name).suffix);target.write_bytes(data);print(target,flush=True)
                break
    log=ftp_get(a.host,DATA+'port.log');(evidence/'port.log').write_bytes(log)
    rows=windows(log)
    (evidence/'step.json').write_text(json.dumps({'label':a.label,'input':a.input,'recent_windows':rows[-6:]},indent=2)+'\n')
    print('Evidence:',evidence,flush=True)
    print(json.dumps(rows[-1:] if rows else []),flush=True)
if __name__=='__main__':main()
