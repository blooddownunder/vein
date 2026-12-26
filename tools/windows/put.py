# put.py LOCAL 'C:\remote' : copies a file into the development VM
import subprocess,json,base64,sys
def ga(d):
    r=subprocess.run(['sudo','-n','virsh','qemu-agent-command','vein-win-dev',json.dumps(d)],capture_output=True,text=True)
    if r.returncode: raise SystemExit(r.stderr.strip())
    return json.loads(r.stdout)['return']
b=open(sys.argv[1],'rb').read(); h=ga({'execute':'guest-file-open','arguments':{'path':sys.argv[2],'mode':'wb'}})
for i in range(0,len(b),60000): ga({'execute':'guest-file-write','arguments':{'handle':h,'buf-b64':base64.b64encode(b[i:i+60000]).decode()}})
ga({'execute':'guest-file-close','arguments':{'handle':h}}); print('sent',len(b))
