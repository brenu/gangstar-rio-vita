#!/usr/bin/env python3
"""Compare resident pedestrian mip views without restarting or sending inputs."""
import argparse
import hashlib
import json
import re
import time
from pathlib import Path
from spawn_fps import DATA, EBOOT, ftp_get, ftp_put_verified, windows

def mode_reports(log):
    reports={}; index=-1
    for line in log.decode(errors='replace').splitlines():
        if 'RIO_PERF_RELEASE ' in line: index+=1
        match=re.search(r'RIO_PED_MIP_MODE mode=(256|hybrid) previous_256_draws=(\d+) previous_hybrid_draws=(\d+)',line)
        if match: reports[index]={'mode':match[1],'draws_256':int(match[2]),'draws_hybrid':int(match[3])}
    return reports

def summarize(rows):
    if not rows or any(r.get('frames',0)<=0 or r.get('gameplay_frames')!=r['frames'] for r in rows):
        raise ValueError('comparison interrupted by a menu or incomplete gameplay window')
    frames=sum(r['frames'] for r in rows)
    seconds=sum(r['frames']*r['frame_us'] for r in rows)/1e6
    return {'frames':int(frames),'seconds':round(seconds,3),'fps':round(frames/seconds,3),
        'window_fps_min':min(r['fps'] for r in rows),'window_fps_max':max(r['fps'] for r in rows),
        'worst_ms':max(r['worst_us']/1000 for r in rows),
        'over50ms':sum(r['over50ms'] for r in rows),'over100ms':sum(r['over100ms'] for r in rows)}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--host',default='192.168.3.79')
    p.add_argument('--modes',default='256,hybrid,256,hybrid')
    p.add_argument('--windows',type=int,default=12)
    p.add_argument('--settle',type=int,default=2)
    p.add_argument('--label',default='')
    a=p.parse_args(); modes=a.modes.split(',')
    if any(m not in ('256','hybrid') for m in modes) or a.windows<1 or a.settle<0:
        p.error('modes must be 256/hybrid; windows positive; settle nonnegative')
    log=ftp_get(a.host,DATA+'port.log')
    if not re.search(rb'RIO_PED_NEAR_MIPS applied=1 .*edge=512',log):
        raise SystemExit('512 GPU atlas activation has not been verified; no mode changed')
    if not windows(log) or windows(log)[-1].get('gameplay_frames',0)!=windows(log)[-1]['frames']:
        raise SystemExit('gameplay is not active; no mode changed')
    root=Path(__file__).resolve().parents[1]
    evidence=root/'work/hardware'/time.strftime('ped-ab-%Y%m%d-%H%M%S');evidence.mkdir()
    executable=ftp_get(a.host,EBOOT)
    provenance={'eboot_sha256':hashlib.sha256(executable).hexdigest(),'input_sent':False,
        'reloads':0,'label':a.label,'modes':modes,'windows':a.windows,'settle':a.settle}
    (evidence/'provenance.json').write_text(json.dumps(provenance,indent=2)+'\n')
    results=[]
    try:
        for trial, mode in enumerate(modes):
            before=len(windows(ftp_get(a.host,DATA+'port.log')))
            ftp_put_verified(a.host,DATA+'pedestrian-mips.mode',(mode+'\n').encode())
            deadline=time.monotonic()+45;mark=None
            while time.monotonic()<deadline:
                time.sleep(2)
                log=ftp_get(a.host,DATA+'port.log'); rows=windows(log); reports=mode_reports(log)
                if len(rows)<before: raise RuntimeError('game restarted or log was reset during comparison')
                if len(rows)>before and reports.get(len(rows)-1,{}).get('mode')==mode:
                    mark=len(rows);break
            if mark is None: raise RuntimeError('mode acknowledgment timed out: '+mode)
            print('trial',trial+1,'mode',mode,'acknowledged; settling',flush=True)
            deadline=time.monotonic()+(a.settle+a.windows)*6+45
            while time.monotonic()<deadline:
                time.sleep(3)
                log=ftp_get(a.host,DATA+'port.log'); rows=windows(log)
                if len(rows)<mark: raise RuntimeError('game restarted or log was reset during comparison')
                (evidence/'port.log').write_bytes(log)
                if len(rows)>=mark+a.settle+a.windows:
                    reports=mode_reports(log)
                    if all(i in reports for i in range(mark+a.settle,mark+a.settle+a.windows)):break
            start=mark+a.settle;selected=rows[start:start+a.windows]
            if len(selected)!=a.windows:raise RuntimeError('measurement timed out')
            reports=mode_reports(log)
            if any(reports.get(i,{}).get('mode')!=mode for i in range(start,start+a.windows)):
                raise RuntimeError('mode changed during measurement')
            draws=sum(reports[i]['draws_'+mode] for i in range(start,start+a.windows))
            result={'trial':trial+1,'mode':mode,'start_window':start,'pedestrian_texture_bindings':draws,
                **summarize(selected)}
            if not draws:result['limitation']='No tagged pedestrian texture bindings in measured windows'
            results.append(result)
            (evidence/f'trial-{trial+1}-{mode}.json').write_text(json.dumps({'result':result,'windows':selected},indent=2)+'\n')
            print(json.dumps(result),flush=True)
        if hashlib.sha256(ftp_get(a.host,EBOOT)).hexdigest()!=provenance['eboot_sha256']:
            raise RuntimeError('installed executable changed during comparison')
    finally:
        ftp_put_verified(a.host,DATA+'pedestrian-mips.mode',b'hybrid\n')
        (evidence/'results.json').write_text(json.dumps({'provenance':provenance,'trials':results},indent=2)+'\n')
        print('Restored hybrid sampling. Evidence:',evidence,flush=True)

if __name__=='__main__':main()
