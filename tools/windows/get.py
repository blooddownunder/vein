# get.py 'C:\remote' LOCAL : copies a file out of the development VM
import subprocess,json,base64,sys
def ga(d):
    r=subprocess.run(['sudo','-n','virsh','qemu-agent-command','vein-win-dev',json.dumps(d)],capture_output=True,text=True)
    if r.returncode: raise SystemExit(r.stderr.strip())
    return json.loads(r.stdout)['return']
h=ga({'execute':'guest-file-open','arguments':{'path':sys.argv[1],'mode':'rb'}}); n=0
with open(sys.argv[2],'wb') as f:
    while True:
        r=ga({'execute':'guest-file-read','arguments':{'handle':h,'count':1<<20}}); b=base64.b64decode(r['buf-b64']); f.write(b); n+=len(b)
        if r['eof'] or not b: break
ga({'execute':'guest-file-close','arguments':{'handle':h}}); print('got',n)
