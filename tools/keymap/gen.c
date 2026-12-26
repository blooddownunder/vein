// Prints, for each XKB layout, how to type each character: evdev key code and modifiers (1 shift, 2 AltGr).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>
typedef struct { xkb_keysym_t sym; int code, mods; } K;
static K k[2000]; static int kn;
static const struct { const char *id, *layout, *variant, *name; } L[] = {
 {"us","us","","English (US)"},{"us-intl","us","intl","English (US, international)"},{"gb","gb","","English (UK)"},{"ba","ba","","Bosnian"},{"hr","hr","","Croatian"},
 {"rs-latin","rs","latin","Serbian (Latin)"},{"si","si","","Slovenian"},{"de","de","","German"},{"at","at","","German (Austria)"},{"ch","ch","","German (Switzerland)"},{"ch-fr","ch","fr","French (Switzerland)"},
 {"fr","fr","","French"},{"be","be","","Belgian"},{"ca","ca","","French (Canada)"},{"es","es","","Spanish"},{"latam","latam","","Spanish (Latin American)"},{"it","it","","Italian"},
 {"pt","pt","","Portuguese"},{"br","br","","Portuguese (Brazil)"},{"nl","nl","","Dutch"},{"dk","dk","","Danish"},{"no","no","","Norwegian"},{"se","se","","Swedish"},{"fi","fi","","Finnish"},{"is","is","","Icelandic"},
 {"pl","pl","","Polish"},{"cz","cz","","Czech"},{"sk","sk","","Slovak"},{"hu","hu","","Hungarian"},{"ro","ro","","Romanian"},{"tr","tr","","Turkish"},{"ee","ee","","Estonian"},{"lv","lv","","Latvian"},{"lt","lt","","Lithuanian"},
 {"dvorak","us","dvorak","English (Dvorak)"},{"colemak","us","colemak","English (Colemak)"}};
static int find(xkb_keysym_t s){int b=-1;for(int i=0;i<kn;i++)if(k[i].sym==s&&(b<0||__builtin_popcount(k[i].mods)<__builtin_popcount(k[b].mods)))b=i;return b;}
static int want(uint32_t c){return (c>32&&c<127)||(c>=0xa0&&c<0x250)||(c>=0x1e00&&c<0x1f00)||(c>=0x2010&&c<=0x20bf)||c==0x2122||(c>=0x2190&&c<=0x2193)||c==0x2260||c==0x2264||c==0x2265;}
static uint32_t cp(const char*s){xkb_keysym_t v=0;const unsigned char*u=(void*)s;uint32_t c;int n;
 if(u[0]<0x80)c=u[0],n=1;else if(u[0]<0xe0)c=u[0]&31,n=2;else if(u[0]<0xf0)c=u[0]&15,n=3;else c=u[0]&7,n=4;
 for(int i=1;i<n;i++)c=c<<6|(u[i]&63);(void)v;return u[0]&&!u[n]?c:0;}
int main(void){
 struct xkb_context*x=xkb_context_new(0);
 struct xkb_compose_table*t=xkb_compose_table_new_from_locale(x,"en_US.UTF-8",0);
 printf("{");
 for(size_t l=0;l<sizeof L/sizeof*L;l++){
  struct xkb_rule_names r={.rules="evdev",.model="pc105",.layout=L[l].layout,.variant=L[l].variant,.options="omarchy:shift_caps_compose"};
  struct xkb_keymap*m=xkb_keymap_new_from_names(x,&r,0);
  if(!m){fprintf(stderr,"skip %s\n",L[l].id);continue;}
  xkb_mod_mask_t sh=1u<<xkb_keymap_mod_get_index(m,"Shift"),l3=1u<<xkb_keymap_mod_get_index(m,"Mod5");
  kn=0;
  for(int c=1;c<=89;c++){ if(c==55||(c>=71&&c<=83))continue;
   int nl=xkb_keymap_num_levels_for_key(m,c+8,0);
   for(int v=0;v<nl&&v<4;v++){ xkb_mod_mask_t mk[16];size_t n=xkb_keymap_key_get_mods_for_level(m,c+8,0,v,mk,16);int best=-1;
    for(size_t i=0;i<n;i++){ if(mk[i]&~(sh|l3))continue;int q=(mk[i]&sh?1:0)|(mk[i]&l3?2:0);if(best<0||q<best)best=q;}
    const xkb_keysym_t*s;int ns=xkb_keymap_key_get_syms_by_level(m,c+8,0,v,&s);
    if(best>=0&&ns==1&&kn<2000)k[kn++]=(K){s[0],c,best}; } }
  int multi=find(XKB_KEY_Multi_key);
  printf("%s\n\"%s\":{\"name\":\"%s\",\"compose\":%s,\"keys\":{",l?",":"",L[l].id,L[l].name,multi<0?"false":"true");
  static char*seq[0x2700];static int len[0x2700];memset(seq,0,sizeof seq);memset(len,0,sizeof len);
  for(int i=0;i<kn;i++){uint32_t c=xkb_keysym_to_utf32(k[i].sym);if(c>=0x2700||!want(c)||find(k[i].sym)!=i)continue;char b[32];snprintf(b,32,"[%d,%d]",k[i].code,k[i].mods);if(!seq[c]||(k[i].mods<atoi(strchr(seq[c],',')+1)))seq[c]=strdup(b),len[c]=1;}
  struct xkb_compose_table_iterator*it=xkb_compose_table_iterator_new(t);struct xkb_compose_table_entry*e;
  while((e=xkb_compose_table_iterator_next(it))){uint32_t c=cp(xkb_compose_table_entry_utf8(e));if(!c||c>=0x2700||!want(c)||len[c]==1)continue;
   size_t n;const xkb_keysym_t*s=xkb_compose_table_entry_sequence(e,&n);if(n>5)continue;char b[128]="";int ok=1;
   for(size_t i=0;i<n&&ok;i++){int f=s[i]==XKB_KEY_space?-2:find(s[i]);if(f==-1)ok=0;else sprintf(b+strlen(b),"%s[%d,%d]",i?",":"",f==-2?57:k[f].code,f==-2?0:k[f].mods);}
   // Dead keys beat Multi_key sequences of the same length.
   int w=(int)n*2+(s[0]==XKB_KEY_Multi_key);
   if(ok&&(!seq[c]||w<len[c]))seq[c]=strdup(b),len[c]=w;}
  xkb_compose_table_iterator_free(it);
  int first=1,miss=0;for(uint32_t c=33;c<0x2700;c++){if(c<127&&c>32&&!seq[c]){miss++;fprintf(stderr,"%s lacks U+%04X\n",L[l].id,c);}
   if(seq[c])printf("%s\"%u\":[%s]",first?"":",",c,seq[c]),first=0;}
  printf("}}"); xkb_keymap_unref(m);
 }
 printf("\n}\n");return 0;}
