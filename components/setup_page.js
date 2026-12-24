// The setup page's behaviour (served as /setup.js; wifi_provision.c):
// firmware upload, backup, password display, health and update status, location summaries,
// adding/removing/moving locations, place search, unsaved-changes marker
// and the checks before saving.
function E(s){let d=document.createElement('div');d.textContent=s;return d.innerHTML}
const F=document.getElementById('cf');
fwb.onclick=()=>{let f=fw.files[0];if(!f)return;fwb.disabled=true;fws.textContent='Laster opp...';let x=new XMLHttpRequest();x.open('POST','/ota');
x.upload.onprogress=e=>fws.textContent='Laster opp '+Math.round(100*e.loaded/e.total)+' %';
x.onload=()=>{fws.textContent=x.responseText;fwb.disabled=x.status==200};x.onerror=()=>{fws.textContent='Opplastingen feilet';fwb.disabled=false};x.send(f)};
function D(){fetch('/status').then(r=>r.json()).then(s=>{let u=s.oppetid_s,t=u>=86400?Math.floor(u/86400)+' d ':'';
t+=Math.floor(u%86400/3600)+' t '+Math.floor(u%3600/60)+' min';
let h='<small>Versjon '+E(s.versjon)+', oppe i '+t+'. Sist startet av: '+E(s.omstart)+'.';
if(s.wifi_dbm!==undefined)h+=' WiFi '+s.wifi_dbm+' dBm.';h+=' Klokka: '+E(s.klokke)+'.';
h+=' Minne: '+Math.round(s.minne.intern_ledig/1024)+' KB internt (lavest '+Math.round(s.minne.intern_lavest/1024)+'), '+Math.round(s.minne.psram_ledig/1024)+' KB PSRAM.';
if(s.krasjdump)h+=' <b>Krasjdump lagret'+(s.krasjgrunn?': '+E(s.krasjgrunn):'')+'.</b>';h+='</small>';
s.tjenester.forEach(v=>{h+='<br><small>'+(v.feiler?'&#9888; ':'&#10003; ')+E(v.navn)+(v.sist_ok=='aldri'?': aldri hentet':': ok '+E(v.sist_ok))+(v.feiler?', feil '+E(v.sist_feil)+' ('+E(v.feil)+')':'')+'</small>'});
diag.innerHTML=h;cdl.hidden=!s.krasjdump}).catch(e=>{diag.innerHTML='<small>Ikke tilgjengelig i oppsettmodus.</small>'})}
cde.onclick=e=>{e.preventDefault();fetch('/coredump/erase',{method:'POST'}).then(D)};D();
cfgsec.onchange=()=>{cfgdl.href='/config.json'+(cfgsec.checked?'?hemmeligheter=1':'')};
/* "Vis passordet": the password field named in data-show, in plain text. */
document.querySelectorAll('[data-show]').forEach(c=>c.onchange=()=>{F.elements[c.dataset.show].type=c.checked?'text':'password'});
cfgb.onclick=()=>{let f=cfgf.files[0];if(!f)return;cfgb.disabled=true;cfgs.textContent='Gjenoppretter...';
fetch('/config.json',{method:'POST',body:f}).then(r=>r.text().then(t=>{cfgs.textContent=t;cfgb.disabled=r.ok}))
.catch(e=>{cfgs.textContent='Feilet';cfgb.disabled=false})};
function U(){fetch('/ota/status').then(r=>r.json()).then(s=>{let t='Kjører '+s.running+'. ';
if(s.busy)t+=s.progress>=0?'Installerer '+s.available.version+': '+s.progress+' %':'Sjekker...';
else if(s.checked)t+='Sist sjekket '+s.checked+': '+s.result;else t+='Ikke sjekket ennå.';
otast.innerHTML='<small>'+E(t)+'</small>';
let a=s.available;otanew.innerHTML=a?'<p style="margin:.4rem 0 0"><b>'+E(a.version)+'</b>'+(a.released?' ('+E(a.released)+')':'')+(a.notes?': '+E(a.notes):'')+'</p>':'';
otains.hidden=!a||s.busy;otachk.disabled=s.busy;if(s.busy)setTimeout(U,1500)})
.catch(e=>{otast.innerHTML='<small>Ikke tilgjengelig i oppsettmodus.</small>';otachk.disabled=true})}
function P(u){otachk.disabled=true;otains.hidden=true;fetch(u,{method:'POST'}).then(()=>setTimeout(U,800))}
otachk.onclick=()=>P('/ota/check');otains.onclick=()=>{if(confirm('Installere nå? Skjermen starter på nytt.'))P('/ota/install')};U();
/* The networks in range, once the field is used, or at once where it
is the first thing to fill in (the setup network): the scan takes 3 s, holds up
the display's other pages and takes its radio off the network. */
let scanned=false,scan=()=>{if(scanned)return;scanned=true;fetch('/scan').then(r=>r.json()).then(l=>{let d=document.getElementById('nets');l.forEach(n=>{let o=document.createElement('option');o.value=n.s;d.appendChild(o)})}).catch(e=>{scanned=false})},ssidIn=F.elements.ssid,ssidIx=ssidIn.closest('details:not([open])');
ssidIn.addEventListener('focus',scan);if(!ssidIx)scan();
let L=[...document.querySelectorAll('fieldset[data-loc]')];
const N=(f,n)=>f.querySelector('[name='+n+f.dataset.loc+']');
/* Each location: its summary line, and only the fields its screens need. */
function T(f){let i=f.dataset.loc,n=N(f,'name').value.trim(),
v=[...f.querySelectorAll('.vis')].filter(x=>x.checked).map(x=>x.dataset.s);
f.parentNode.querySelector('.lt').innerHTML='Sted '+(+i+1)+': '+(n?E(n)+' <span class=ls>'+E(v.join(', '))+'</span>':'<span class=ls>uten navn</span>');
f.querySelectorAll('.sr').forEach(r=>{r.querySelector('.rot').hidden=!r.querySelector('.vis').checked});
f.querySelectorAll('[data-need]').forEach(d=>{d.hidden=!N(f,d.dataset.need).checked});O()}
/* The clock's outdoor temperature and the place on the ISS map: a choice
among the locations in use, by their place in the form, kept as they are
renamed, added or removed. */
const CS=['clkout','issloc'].map(i=>document.getElementById(i)).filter(x=>x);
function O(){let o='<option value="">Ingen</option>';
L.forEach(f=>{if(!f.parentNode.hidden)o+='<option value='+f.dataset.loc+'>'+E(N(f,'name').value.trim()||'Sted '+(+f.dataset.loc+1))+'</option>'});
CS.forEach(C=>{let s=C.value;C.innerHTML=o;C.value=[...C.options].some(x=>x.value==s)?s:''})}
/* ▲▼ only between the locations in use. */
function M(){O();let u=L.filter(f=>!f.parentNode.hidden);L.forEach(f=>f.parentNode.querySelectorAll('.mv').forEach(b=>{
let k=u.indexOf(f)+ +b.dataset.d;b.disabled=k<0||k>=u.length}));addloc.hidden=u.length==L.length}
L.forEach(f=>{T(f);f.addEventListener('input',()=>T(f));f.addEventListener('change',()=>T(f))});M();
document.querySelectorAll('.mv').forEach(b=>b.onclick=e=>{e.preventDefault();let a=b.closest('details').querySelector('fieldset'),
j=+a.dataset.loc+ +b.dataset.d,o=L[j];if(!o||o.parentNode.hidden)return;
a.querySelectorAll('input[name]').forEach(x=>{let y=o.querySelector('[name='+x.name.replace(/\d+$/,j)+']');
if(!y)return;if(x.type=='checkbox'){let c=x.checked;x.checked=y.checked;y.checked=c}else{let v=x.value;x.value=y.value;y.value=v}});
[a,o].forEach(f=>f.querySelectorAll('input[name^=dep],input[name^=roadcam],input[name^=roadrts]').forEach(x=>x.dispatchEvent(new Event('change'))));
CS.forEach(C=>{let c=C.value;if(c==a.dataset.loc)C.value=j;else if(c==j)C.value=a.dataset.loc});
T(a);T(o);S();if(o.parentNode.scrollIntoView)o.parentNode.scrollIntoView({block:'nearest',behavior:'smooth'})});
/* Add: the first unused block; remove: empty it (it isn't saved). */
addloc.onclick=()=>{let d=L.map(f=>f.parentNode).find(d=>d.hidden);if(!d)return;d.hidden=false;d.open=true;M();S();d.querySelector('.plq').focus()};
document.querySelectorAll('.rm').forEach(b=>b.onclick=()=>{let f=b.closest('fieldset');
if(!confirm('Fjerne '+(N(f,'name').value||'stedet')+'?'))return;
['name','lat','lon','shipname','shiplat','shiplon'].forEach(k=>N(f,k).value='');f.querySelectorAll('input[type=checkbox]').forEach(x=>x.checked=false);
let dp=N(f,'dep');dp.value='';dp.dispatchEvent(new Event('change'));let rk=N(f,'roadkm');if(rk)rk.value=rk.dataset.def;
let rc=N(f,'roadcam');if(rc){rc.value='';rc.dispatchEvent(new Event('change'))}let rr=N(f,'roadrts');if(rr){rr.value='';rr.dispatchEvent(new Event('change'))}f.parentNode.open=false;f.parentNode.hidden=true;T(f);M();S()});
/* Place search (Kartverket's place names): for the location, and for
where its ships are centred. */
function Q(q,h,pick){let t,c;q.oninput=()=>{clearTimeout(t);if(c)c.abort();let v=q.value.trim();
if(v.length<2){h.innerHTML='';return}t=setTimeout(()=>{c=new AbortController();
fetch('https://ws.geonorge.no/stedsnavn/v1/navn?fuzzy=true&utkoordsys=4258&treffPerSide=8&side=1&sok='+encodeURIComponent(v),{signal:c.signal})
.then(r=>r.json()).then(d=>{h.innerHTML='';(d.navn||[]).forEach(n=>{let p=n.representasjonspunkt,b=document.createElement('button');b.type='button';
b.innerHTML=E(n['skrivemåte'])+' <small>'+E(n.navneobjekttype)+', '+E((n.kommuner||[]).map(k=>k.kommunenavn).join(', '))+'</small>';
b.onclick=()=>{pick(n['skrivemåte'],p.nord.toFixed(4),p['øst'].toFixed(4));h.innerHTML='';q.value='';S()};h.appendChild(b)});
if(!h.children.length)h.innerHTML='<small>Ingen treff</small>'})
.catch(e=>{if(e.name!='AbortError')h.innerHTML='<small>Søket trenger internett.</small>'})},300)};
q.onkeydown=e=>{if(e.key=='Enter')e.preventDefault()}}
L.forEach(f=>{const set=(k,n,a,o)=>{N(f,k+'name').value=n;N(f,k+'lat').value=a;N(f,k+'lon').value=o;
let rc=!k&&N(f,'roadcam');if(rc){rc.value='';rc.dispatchEvent(new Event('change'))}
let rr=!k&&N(f,'roadrts');if(rr){rr.value='';rr.dispatchEvent(new Event('change'))}T(f)};
Q(f.querySelector('.plq'),f.querySelector('.plq+.hits'),(n,a,o)=>set('',n,a,o));
Q(f.querySelector('.spq'),f.querySelector('.spq+.hits'),(n,a,o)=>set('ship',n,a,o))});
/* Pictures loaded one after another (data-src into src), one that fails
again after 5, 10, 20 and 40 s: the update site takes only so many. */
let pq=[],pbusy=false;
function pnext(){let g=pq.shift();pbusy=!!g;if(!g)return;let s=g.dataset.src;if(!s||g.getAttribute('src')==s)return pnext();
g.onload=pnext;g.onerror=()=>{let n=+g.dataset.again||0;if(n<4){g.dataset.again=n+1;setTimeout(()=>{if(g.dataset.src!=s)return;g.removeAttribute('src');pq.push(g);if(!pbusy)pnext()},5000<<n)}pnext()};g.src=s}
/* The traffic screens' cameras: up to data-cams of the nearest to the
location, listed by the update site's veg/ service (data-veg), each with a
small picture; kept in the hidden roadcam field by commas, the first ""
for the nearest. */
L.forEach(f=>{let c=f.querySelector('.rcs'),h=N(f,'roadcam'),tk=N(f,'rd'),at='',l=[],note='',nr=0;if(!c)return;
const ids=()=>h.value.split(','),put=w=>{h.value=w.join(',');draw();S()},
name=k=>k.navn+(k.retning?' '+k.retning.charAt(0).toLowerCase()+k.retning.slice(1):'')+(k.veg?' – '+k.veg:'')+' – '+String(k.km).replace('.',',')+' km',
/* The camera shown for one chosen: the nearest for "". */
real=id=>id||(l[0]?l[0].id:''),
free=()=>{let u=ids().map(real);return l.find(k=>!u.includes(k.id))},rows=[],add=document.createElement('button');
add.type='button';add.className='lt2';add.textContent='+ Legg til et kamera';c.appendChild(add);
add.onclick=()=>{let k=free();if(k){put(ids().concat(k.id));rows[rows.length-1].x.focus()}};
const row=n=>{let d=document.createElement('div');
d.innerHTML='<select aria-label="Kamera '+(n+1)+'"></select><img class=rci alt="" hidden>'+(n?'<button type=button class=lt2>Fjern kameraet</button>':'');
let x=d.querySelector('select');x.onchange=()=>{let w=ids();w[n]=x.value;put(w)};x.addEventListener('focus',()=>load());
if(n)d.querySelector('button').onclick=()=>{let w=ids();w.splice(n,1);put(w)};
c.insertBefore(d,add);return{d,x,g:d.querySelector('img'),o:''}};
/* The fields kept and only their choices renewed: one may be open. */
const draw=()=>{let v=ids(),u=v.map(real);while(rows.length>v.length)rows.pop().d.remove();while(rows.length<v.length)rows.push(row(rows.length));
rows.forEach((r,n)=>{let o=n?'':'<option value="">Nærmeste kamera'+(note?' ('+note+')':l.length?' ('+E(l[0].navn)+')':'')+'</option>';
l.forEach(k=>o+='<option value="'+E(k.id)+'">'+E(name(k))+'</option>');
if(v[n]&&!l.some(k=>k.id==v[n]))o+='<option value="'+E(v[n])+'">Valgt kamera ('+E(v[n])+')</option>';
if(o!=r.o){r.o=o;r.x.innerHTML=o}r.x.value=v[n];
/* One camera isn't offered twice. */
[...r.x.options].forEach(q=>q.disabled=q.value!=v[n]&&u.some((e,m)=>m!=n&&e&&e==real(q.value)));
let s=u[n]&&c.dataset.veg?c.dataset.veg+'bilde?id='+encodeURIComponent(u[n])+'&w=224&h=168':'';r.g.hidden=!s;
if(tk.checked&&f.parentNode.open&&s&&r.g.dataset.src!=s){r.g.dataset.src=s;delete r.g.dataset.again;pq.push(r.g);if(!pbusy)pnext()}});
add.hidden=v.length>=+c.dataset.cams||!free()};
const load=()=>{let a=N(f,'lat').value.trim().replace(',','.'),o=N(f,'lon').value.trim().replace(',','.');
if(!tk.checked||!c.dataset.veg||!a||!o||a+o==at)return;at=a+o;if(l.length){l=[];draw()}let me=++nr;
fetch(c.dataset.veg+'kameraer?lat='+encodeURIComponent(a)+'&lon='+encodeURIComponent(o)).then(r=>r.ok?r.json():Promise.reject())
.then(j=>{if(me!=nr)return;l=j.kameraer||[];note='';draw()}).catch(e=>{if(me!=nr)return;at='';l=[];note='listen kunne ikke hentes';draw()})};
h.addEventListener('change',()=>{at='';l=[];draw();load()});f.parentNode.addEventListener('toggle',draw);
['lat','lon','rd'].forEach(k=>N(f,k).addEventListener('change',()=>{draw();load()}));if(!c.dataset.veg)note='trenger oppdateringsadressen';draw();load()});
/* The traffic screen's travel-time routes: up to 4 of those near the
location (the veg/ service's list, a route's two ways together), ticked
in order; kept in the hidden roadrts field by commas, "" = the nearest. */
L.forEach(f=>{let d=f.querySelector('.rrs'),h=N(f,'roadrts'),tk=N(f,'rd'),at='';if(!d)return;const MX=4;
const ids=()=>h.value?h.value.split(','):[];
const lim=()=>{let n=d.querySelectorAll('input:checked').length;d.querySelectorAll('input').forEach(x=>x.disabled=!x.checked&&n>=MX)};
const fill=(l,msg)=>{let s=ids(),o='';
l.forEach(r=>o+='<label><input type=checkbox data-id="'+E(r.id)+'"'+(s.includes(r.id)?' checked':'')+'> '+E(r.navn.split(' - ').join(' – ')+' ('+String(r.km).replace('.',',')+' km)')+'</label>');
s.filter(i=>!l.some(r=>r.id==i)).forEach(i=>o+='<label><input type=checkbox data-id="'+E(i)+'" checked> Valgt rute ('+E(i)+')</label>');
d.innerHTML=o||(msg===''?'':'<small>'+E(msg||'Ingen ruter med reisetider i nærheten.')+'</small>');
d.querySelectorAll('input').forEach(x=>x.onchange=()=>{let c=ids().filter(i=>i!=x.dataset.id);if(x.checked)c.push(x.dataset.id);h.value=c.slice(0,MX).join(',');lim();S()});lim()};
const load=()=>{let a=N(f,'lat').value.trim().replace(',','.'),o=N(f,'lon').value.trim().replace(',','.');
if(!tk.checked||!d.dataset.veg||!a||!o||a+o==at)return;at=a+o;
fetch(d.dataset.veg+'reiseruter?lat='+encodeURIComponent(a)+'&lon='+encodeURIComponent(o)).then(r=>r.ok?r.json():Promise.reject())
.then(j=>fill(j.ruter||[])).catch(e=>{at='';fill([],'Rutelisten kunne ikke hentes.')})};
/* Fetching only while the screen is ticked, and saying so only then. */
const wait=()=>fill([],!d.dataset.veg?'Trenger oppdateringsadressen.':tk.checked&&N(f,'lat').value.trim()?'Henter rutene …':'');
h.addEventListener('change',()=>{at='';wait();load()});
['lat','lon','rd'].forEach(k=>N(f,k).addEventListener('change',()=>{at='';wait();load()}));
wait();load()});
/* Unsaved changes. */
let dirty=false;function S(){dirty=true;document.getElementById('dirty').textContent='Ulagrede endringer'}
/* Not settings: the place searches, "Vis passordet" and the backup's checkbox. */
const SQ=x=>x.classList.contains('plq')||x.classList.contains('spq')||x.dataset.show!==undefined||x.id=='cfgsec';
F.addEventListener('input',e=>{if(!SQ(e.target))S()});F.addEventListener('change',e=>{if(!SQ(e.target)&&e.target.type!='file')S()});
window.addEventListener('beforeunload',e=>{if(dirty){e.preventDefault();e.returnValue=''}});
/* Times: phones' number pads often have no ':', so 2230, 930, 22.30 and
22,30 are taken as well and shown as 22:30 once the field is left. */
const TM=['dimstart','dimend','otaat','rp0from','rp0to','rp1from','rp1to'];
function hm(v){let m=v.trim().match(/^(\d{1,2})[:.,]?(\d{2})$/);return m&&+m[1]<24&&+m[2]<60?m[1].padStart(2,'0')+':'+m[2]:null}
TM.forEach(k=>{let x=F.querySelector('[name='+k+']');x.addEventListener('change',()=>{let t=hm(x.value);if(t!==null)x.value=t})});
/* A link to a section folded away (the password warning) opens it. */
document.querySelectorAll('a[href^="#"]').forEach(a=>{let d=a.hash&&document.querySelector('details'+a.hash);if(d)a.addEventListener('click',()=>d.open=true)});
/* Checks before saving, shown by the field. */
function X(el,msg){el.classList.add('bad');let s=document.createElement('span');s.className='err';s.textContent=msg;el.insertAdjacentElement('afterend',s);return el}
F.addEventListener('submit',e=>{F.querySelectorAll('.err').forEach(x=>x.remove());F.querySelectorAll('.bad').forEach(x=>x.classList.remove('bad'));
let bad=[];const num=v=>v.trim()!==''&&isFinite(+v.replace(',','.'));
F.querySelectorAll('input[type=number]').forEach(x=>{if(x.closest('[hidden]'))return;let v=+x.value;
if(x.value===''||v<+x.min||v>+x.max)bad.push(X(x,'Må være fra '+x.min+' til '+x.max+'.'))});
[0,1].forEach(i=>{let x=F.querySelector('[name=rp'+i+'on]');if(!x.checked)return;
let a=hm(F.querySelector('[name=rp'+i+'from]').value),y=F.querySelector('[name=rp'+i+'to]');
if(a&&a===hm(y.value))bad.push(X(y,'Til må være et annet tidspunkt enn fra.'));
if(!F.querySelector('[name^=rp'+i+'k]:checked'))bad.push(X(x.closest('.chk'),'Kryss av for minst én skjerm.'))});
L.forEach(f=>{if(f.parentNode.hidden)return;let a=N(f,'lat'),o=N(f,'lon'),n=N(f,'name');
if(!n.value.trim()&&!a.value.trim()&&!o.value.trim())return;
if(!num(a.value)||Math.abs(+a.value.replace(',','.'))>90)bad.push(X(a,'Breddegrad fra -90 til 90.'));
if(!num(o.value)||Math.abs(+o.value.replace(',','.'))>180)bad.push(X(o,'Lengdegrad fra -180 til 180.'));
let sa=N(f,'shiplat'),so=N(f,'shiplon');if(sa.closest('[hidden]')||!sa.value.trim()&&!so.value.trim())return;
if(!num(sa.value)||Math.abs(+sa.value.replace(',','.'))>90)bad.push(X(sa,'Breddegrad fra -90 til 90, eller tomt.'));
if(!num(so.value)||Math.abs(+so.value.replace(',','.'))>180)bad.push(X(so,'Lengdegrad fra -180 til 180, eller tomt.'))});
TM.forEach(k=>{let x=F.querySelector('[name='+k+']'),t=hm(x.value);if(t===null)bad.push(X(x,'Skriv tid som TT:MM, f.eks. 22:30 eller 2230.'));else x.value=t});
{let x=F.querySelector('[name=spid]');if(x){x.value=x.value.trim();if(x.value&&!/^[0-9a-fA-F]{32}$/.test(x.value))bad.push(X(x,'Klient-ID-en er 32 tegn, 0-9 og a-f.'))}}
F.querySelectorAll('[name^=calurl]').forEach(x=>{let v=x.value.trim();x.value=v;if(v&&!/^(https?|webcal):\/\/\S+$/.test(v))bad.push(X(x,'Adressen må begynne med https://, http:// eller webcal://.'))});
{let x=F.querySelector('[name=tempoff]'),v=x?x.value.trim():'';if(x&&(!num(v)||Math.abs(+v.replace(',','.'))>50))bad.push(X(x,'Et tall fra -50 til 50.'))}
{let x=F.querySelector('[name=tempref]'),v=x?x.value.trim():'',t=+v.replace(',','.'),c=x&&x.dataset.chip,i=F.querySelector('[name=clkin]'),need=i&&i.checked&&!i.dataset.was,blank=need?'.':', eller la feltet stå tomt.';
if(x&&!v&&need)bad.push(X(x,'Skriv inn hva et termometer ved skjermen viser nå, så temperaturen inne blir riktig.'));
if(v){if(!num(v)||t<0||t>40)bad.push(X(x,'Skriv temperaturen i rommet, et tall fra 0 til 40'+blank));
else if(c==='')bad.push(X(x,'Brikken har ikke målt temperaturen ennå. Prøv igjen om et minutt'+blank));
else if(c&&Math.abs(Math.round(t*10)-c)>500)bad.push(X(x,'Gir en justering over 50 °C. Sjekk temperaturen.'))}}
let ss=F.querySelector('[name=ssid]');if(!ss.value.trim())bad.push(X(ss,'Skriv inn WiFi-nettet.'));
F.querySelectorAll('[name^=lat],[name^=lon],[name^=shiplat],[name^=shiplon]').forEach(x=>x.value=x.value.replace(',','.'));
if(bad.length){e.preventDefault();let d=bad[0].closest('details');while(d){d.open=true;d=d.parentNode.closest('details')}
bad[0].scrollIntoView({block:'center'});bad[0].focus();return}dirty=false});
/* At most data-max of a group's boxes ticked (the radio channels): the
   others are greyed out meanwhile; the count shown in data-count. */
document.querySelectorAll('[data-count]').forEach(g=>{let b=[...g.querySelectorAll('input[type=checkbox]')],m=+g.dataset.max,
L=()=>{let n=b.filter(x=>x.checked).length;b.forEach(x=>x.disabled=!x.checked&&n>=m);document.getElementById(g.dataset.count).textContent=n};
b.forEach(x=>x.addEventListener('change',L));L()});
