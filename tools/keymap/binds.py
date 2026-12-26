import json,sys
KEY={"RETURN":28,"SPACE":57,"space":57,"TAB":15,"ESCAPE":1,"Escape":1,"BACKSPACE":14,"DELETE":111,"Delete":111,"Home":102,"LEFT":105,"RIGHT":106,"UP":103,"DOWN":108,"SLASH":53,"comma":51,"PERIOD":52,"PRINT":99}
for r,c in (("QWERTYUIOP",16),("ASDFGHJKL",30),("ZXCVBNM",44)):
    for i,k in enumerate(r): KEY[k]=c+i
out=[];seen=set()
for b in json.load(sys.stdin):
    k=b["key"]; d=b.get("description") or ""
    if k.startswith("code:"): c=int(k[5:])-8
    elif not k and b.get("keycode"): c=b["keycode"]-8
    else: c=KEY.get(k)
    if not c or c>111 or not d or d.startswith("Superwhisper") or k.startswith(("XF86","mouse","switch")) or d.startswith("Direct input"): continue
    mods=[n for v,n in ((64,"super"),(4,"ctrl"),(8,"alt"),(1,"shift")) if b["modmask"]&v]
    if (c,tuple(mods)) in seen: continue
    seen.add((c,tuple(mods)))
    lab=k if not k.startswith("code:") and k else {**{i:str((i-1)%10) for i in range(2,12)},12:"-",13:"=",41:"`",26:"[",27:"]",193:"F23"}.get(c,str(c))
    out.append({"title":d,"mods":mods,"code":c,"key":{"comma":",","SLASH":"/","PERIOD":"."}.get(lab,lab.capitalize() if len(lab)>1 else lab)})
json.dump(out,open(sys.argv[1],"w"),ensure_ascii=False,indent=0); print(len(out),"shortcuts"); print(out[:3])
