#!/usr/bin/env python3
"""Retest a preserved legacy executable; requires visual review of gameplay.

This does not replace spawn_fps.py's gameplay-state validation. Legacy builds
cannot report that state. Results remain unverified until the observed viewport
is reviewed; never use a menu/loading-screen result as a performance claim.
"""
import argparse,hashlib,json,time
from pathlib import Path
from spawn_fps import command,ftp_get,ftp_put_verified,ftp_delete,tap,windows,quit_game,DATA,EBOOT,TITLE,ROOT
def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--eboot',type=Path,required=True);p.add_argument('--host',default='192.168.3.79')
    p.add_argument('--label',required=True);p.add_argument('--measure',type=int,default=12)
    a=p.parse_args();out=ROOT/'work/hardware'/time.strftime('legacy-%Y%m%d-%H%M%S');out.mkdir(parents=True)
    quit_game(a.host);data=a.eboot.read_bytes();ftp_put_verified(a.host,EBOOT,data);ftp_delete(a.host,DATA+'perf.cfg')
    meta={'label':a.label,'eboot_sha256':hashlib.sha256(data).hexdigest(),'eboot_md5_prefix':hashlib.md5(data).hexdigest()[:8],
        'cfg_sha256':hashlib.sha256(b'').hexdigest(),'gameplay_state_available':False,'requires_visual_review':True}
    (out/'provenance.json').write_text(json.dumps(meta,indent=2)+'\n')
    if command(a.host,'launch '+TITLE)!='Launched.':raise SystemExit('Launch not confirmed')
    started=time.monotonic();continued=None;mark=None
    print('Installed legacy binary:',meta['eboot_md5_prefix'],'Evidence:',out,flush=True)
    while time.monotonic()-started<420:
        time.sleep(5);log=ftp_get(a.host,DATA+'port.log');(out/'port.log').write_bytes(log);rows=windows(log)
        loads=[i for i,r in enumerate(rows) if r.get('worst_us',0)>=3000000]
        if continued is None:
            if time.monotonic()-started>40 and loads and len(rows)>loads[-1]+1 and rows[-1].get('fps',0)>20:
                tap(a.host,480,300);time.sleep(10);tap(a.host,90,485);time.sleep(2);tap(a.host,90,485)
                continued=time.monotonic();print('Continue sent',flush=True)
        elif mark is None:
            if time.monotonic()-continued>=40:
                mark=len(rows);print('Warmup finished; recording 60 seconds without input',flush=True)
        elif len(rows)>=mark+a.measure:
            chosen=rows[mark:mark+a.measure];(out/'windows.json').write_text(json.dumps(chosen,indent=2)+'\n')
            frames=sum(r['frames'] for r in chosen);span=sum(r['frames']*r['frame_us'] for r in chosen)/1e6
            result={**meta,'seconds':round(span,2),'fps':round(frames/span,2),
                'min_window_fps':min(r['fps'] for r in chosen),'max_window_fps':max(r['fps'] for r in chosen),
                'worst_ms':max(r['worst_us'] for r in chosen)/1000,'evidence':str(out.relative_to(ROOT))}
            (out/'result.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result),flush=True);return
    raise SystemExit('No completed measurement; inspect screen and log')
if __name__=='__main__':main()
