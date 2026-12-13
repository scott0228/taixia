#pragma once

// Embedded single-page Traditional Chinese dark web UI served at GET /.
// Zero external CDN dependencies: includes an offline SVG sparkline renderer
// and an offline ISO/IEC 18004 QR Code Version 2 (25x25, EC-M) SVG generator
// for HomeKit / Matter setup payloads (up to 26 ASCII bytes).

namespace taixia {

inline constexpr const char kWebUiHtml[] = R"HTML(<!doctype html>
<html lang="zh-Hant">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<title>TaiXia 冷氣控制</title>
<style>
:root{--bg:#0d0f12;--card:#151920;--bd:#262c36;--btn:#20252e;--btn-h:#2a313d;--ac:#1f7aff;--txt:#eef1f6;--sub:#8f99a8;--ok:#2ecc71;--err:#ff5c5c}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
body{margin:0;background:var(--bg);color:var(--txt);font:15px/1.45 -apple-system,BlinkMacSystemFont,"Noto Sans TC","PingFang TC",sans-serif;padding:14px}
.wrap{max-width:980px;margin:0 auto}
.hd{display:flex;align-items:baseline;justify-content:space-between;gap:12px;flex-wrap:wrap;margin:2px 2px 14px}
.hd h1{margin:0;font-size:22px;font-weight:700;letter-spacing:.3px}
.hd .model{color:var(--sub);font-size:14px;font-weight:500;margin-left:8px}
.hd .meta{color:var(--sub);font-size:12px;display:flex;gap:10px;align-items:center}
.dot{display:inline-block;width:8px;height:8px;border-radius:50%;background:var(--sub);margin-right:4px}
.dot.ok{background:var(--ok)}.dot.err{background:var(--err)}
.grid{display:grid;grid-template-columns:1fr;gap:14px}
@media(min-width:780px){.grid{grid-template-columns:1.08fr .92fr;align-items:start}}
.col{display:flex;flex-direction:column;gap:14px}
.card{background:var(--card);border:1px solid var(--bd);border-radius:14px;overflow:hidden}
.card-h{display:flex;align-items:center;justify-content:space-between;padding:12px 15px;cursor:pointer;user-select:none;font-weight:600;font-size:15px}
.card-h .arr{color:var(--sub);font-size:12px;margin-right:6px;display:inline-block;transition:transform .15s}
.card.closed .arr{transform:rotate(-90deg)}
.card.closed .card-b{display:none}
.card-b{padding:0 15px 15px;display:flex;flex-direction:column;gap:10px}
.row{display:grid;gap:8px}
.g2{grid-template-columns:repeat(2,1fr)}
.g3{grid-template-columns:repeat(3,1fr)}
.g4{grid-template-columns:repeat(4,1fr)}
.g5{grid-template-columns:repeat(5,1fr)}
.g6{grid-template-columns:repeat(3,1fr)}
@media(min-width:520px){.g6{grid-template-columns:repeat(6,1fr)}}
button{appearance:none;border:1px solid var(--bd);background:var(--btn);color:var(--txt);border-radius:10px;padding:11px 6px;font:inherit;font-size:14px;font-weight:500;cursor:pointer;transition:background .12s,border-color .12s,opacity .12s}
button:hover{background:var(--btn-h)}
button:active{opacity:.8}
button.on{background:var(--ac);border-color:var(--ac);color:#fff}
button:disabled{opacity:.45;cursor:not-allowed}
.sec{color:var(--sub);font-size:13px;margin:4px 0 -2px}
.temp-bar{display:grid;grid-template-columns:56px 1fr 56px;gap:8px;align-items:center}
.temp-val{text-align:center;font-size:24px;font-weight:700;padding:6px;background:var(--bg);border:1px solid var(--bd);border-radius:10px;font-variant-numeric:tabular-nums}
.temp-bar button{font-size:20px;font-weight:600;padding:8px}
.st-list{display:flex;flex-direction:column}
.st-row{display:flex;align-items:center;justify-content:space-between;padding:9px 2px;border-bottom:1px solid var(--bd);font-size:14px}
.st-row:last-child{border-bottom:none}
.st-k{color:var(--sub);display:flex;align-items:center;gap:6px}
.st-v{font-weight:600;font-variant-numeric:tabular-nums}
.st-v.warn{color:var(--err)}
.chart-btn{border:1px solid var(--bd);background:var(--btn);color:var(--txt);border-radius:6px;padding:2px 6px;font-size:12px;line-height:1.2}
.chart-btn.on{background:var(--ac);border-color:var(--ac)}
.chart-box{background:var(--bg);border:1px solid var(--bd);border-radius:10px;padding:10px 12px;margin-top:4px;display:none}
.chart-box.show{display:block}
.chart-hd{display:flex;justify-content:space-between;align-items:baseline;font-size:12px;color:var(--sub);margin-bottom:6px}
.chart-hd b{color:var(--txt);font-size:13px}
.chart-svg{width:100%;height:110px;display:block}
.chart-rg{display:flex;gap:6px;margin-bottom:6px}
.chart-ft{display:flex;justify-content:space-between;font-size:11px;color:var(--sub);margin-top:4px}
.pair-box{display:flex;flex-direction:column;align-items:center;gap:10px;padding-top:4px}
.qr-wrap{background:#fff;padding:10px;border-radius:12px;display:inline-flex}
.qr-wrap svg{width:176px;height:176px;display:block}
.code-pill{font:700 22px/1 ui-monospace,SFMono-Regular,Menlo,monospace;letter-spacing:2px;background:var(--bg);border:1px solid var(--bd);border-radius:10px;padding:10px 18px}
.hint{color:var(--sub);font-size:12px;text-align:center}
.toast{position:fixed;left:50%;bottom:18px;transform:translateX(-50%);background:#232934;color:#fff;border:1px solid var(--bd);padding:8px 16px;border-radius:99px;font-size:13px;opacity:0;pointer-events:none;transition:opacity .18s;z-index:20}
.toast.show{opacity:1}
.hidden{display:none!important}
</style>
</head>
<body>
<div class="wrap">
  <div class="hd">
    <div><h1 style="display:inline" id="title">TaiXia 冷氣</h1><span class="model" id="model"></span></div>
    <div class="meta"><span id="conn"><span class="dot"></span>連線中</span><span id="rssi"></span></div>
  </div>
  <div class="grid">
    <div class="col">
      <div class="card" id="c-ctrl">
        <div class="card-h" onclick="tog('c-ctrl')"><span><span class="arr">▼</span>控制</span></div>
        <div class="card-b">
          <div class="row g2">
            <button id="b-on" onclick="cmd('power=1',{power:true})">開機</button>
            <button id="b-off" onclick="cmd('power=0',{power:false})">關機</button>
          </div>
          <div class="row g3" id="modes"></div>
          <div class="temp-bar" id="temp-bar">
            <button id="b-tm" onclick="stepTemp(-1)">−</button>
            <div class="temp-val" id="t-val">-- °C</div>
            <button id="b-tp" onclick="stepTemp(1)">+</button>
          </div>
          <div class="row g5" id="fans"></div>
          <div class="row g3" id="feats"></div>
          <div id="sw-h-sec" class="hidden">
            <div class="sec">左右風向</div>
            <div class="row g6" id="sw-h" style="margin-top:8px"></div>
          </div>
        </div>
      </div>
      <div class="card hidden" id="c-pair">
        <div class="card-h" onclick="tog('c-pair')"><span><span class="arr">▼</span><span id="pair-t">HomeKit 配對（加入「家庭」App）</span></span></div>
        <div class="card-b">
          <div class="pair-box">
            <div class="qr-wrap" id="qr"></div>
            <div class="code-pill" id="setup-code"></div>
            <div class="hint" id="pair-hint">開啟 Apple「家庭」App → 加入配件 → 掃描上方 QR Code 或輸入設定碼</div>
          </div>
        </div>
      </div>
    </div>
    <div class="col">
      <div class="card" id="c-stat">
        <div class="card-h" onclick="tog('c-stat')"><span><span class="arr">▼</span>狀態</span></div>
        <div class="card-b">
          <div class="st-list" id="st-list"></div>
          <div class="chart-box" id="chart-box">
            <div class="chart-hd"><b id="ch-title">趨勢</b><span id="ch-stat"></span></div>
            <div class="chart-rg" id="ch-rg"></div>
            <svg class="chart-svg" id="ch-svg" viewBox="0 0 300 100" preserveAspectRatio="none"></svg>
            <div class="chart-ft"><span id="ch-from"></span><span id="ch-acc"></span><span>現在</span></div>
          </div>
        </div>
      </div>
      <div class="card closed" id="c-sys">
        <div class="card-h" onclick="tog('c-sys')"><span><span class="arr">▼</span>系統資訊</span></div>
        <div class="card-b"><div class="st-list" id="sys-list"></div></div>
      </div>
    </div>
  </div>
</div>
<div class="toast" id="toast"></div>
<script>
const $=id=>document.getElementById(id);
const MODE_L={cool:'冷氣',dry:'除濕',fan_only:'送風',auto:'自動',heat:'暖氣'};
const FAN_L={auto:'自動',quiet:'靜',low:'微',medium:'弱',high:'強',focus:'集中',diffuse:'擴散'};
const FAN_ORDER=['auto','quiet','low','medium','high','focus','diffuse'];  // index = FanSpeed value
// Capability flags absent from older firmware's /status count as supported.
const has=(c,k)=>c[k]!==false;
const SWH_L=[[1,'左 75°'],[2,'左 30°'],[3,'正前'],[4,'右 30°'],[5,'右 75°'],[0,'擺動']];
const RANGES=[[6,'6 小時'],[24,'1 天'],[168,'7 天']];
let chartRange=24;
let S=null,H=null,activeChart=null,pollT=null,histT=0,busy=false,tempT=null;
// After a command the device polls the AC at +1.5 s; the frame + ACK need a bit more.
const CMD_REFRESH_MS=2500,TEMP_DEBOUNCE_MS=450,HIST_REFRESH_MS=60000;

function tog(id){$(id).classList.toggle('closed')}
function toast(m){const e=$('toast');e.textContent=m;e.classList.add('show');clearTimeout(e._t);e._t=setTimeout(()=>e.classList.remove('show'),1800)}

// Optimistically applies `patch` to S.ac so the UI reflects the choice immediately.
async function cmd(q,patch){
  if(busy)return false;
  busy=true;
  if(patch&&S){Object.assign(S.ac,patch);renderStatus()}
  try{
    const r=await fetch('/api/cmd?'+q,{method:'POST',headers:{'X-TaiXia-UI':'1'}});
    if(!r.ok)throw new Error(await r.text()||r.status);
    toast('已送出指令');
  }catch(e){toast('指令失敗：'+e.message)}
  finally{
    busy=false;
    clearTimeout(pollT);
    pollT=setTimeout(refreshStatus,CMD_REFRESH_MS);
  }
  return true;
}
// Rapid +/- taps only update the display; one command with the final value is sent.
function stepTemp(d){
  if(!S)return;
  const r=S.capabilities.temp_range||[16,32];
  const nxt=Math.max(r[0],Math.min(r[1],(S.ac.target_temp||26)+d));
  S.ac.target_temp=nxt;
  $('t-val').textContent=nxt+' °C';
  clearTimeout(pollT);
  clearTimeout(tempT);
  tempT=setTimeout(sendTemp,TEMP_DEBOUNCE_MS);
}
async function sendTemp(){
  tempT=null;
  if(!(await cmd('temp='+S.ac.target_temp)))tempT=setTimeout(sendTemp,200);
}
function btn(txt,on,fn){const b=document.createElement('button');b.textContent=txt;if(on)b.className='on';b.onclick=fn;return b}

function renderStatus(){
  if(!S)return;
  const c=S.capabilities,a=S.ac;
  const brand=(c.brand==='HITACHI')?'日立冷氣':(c.brand||'TaiXia 冷氣');
  $('title').textContent=brand;
  $('model').textContent=c.model||'';
  $('conn').innerHTML='<span class="dot '+(a.valid?'ok':'err')+'"></span>'+(a.valid?'冷氣已連線':'等待冷氣');
  $('rssi').textContent=S.wifi_rssi?(S.wifi_rssi+' dBm'):'';

  $('b-on').classList.toggle('on',!!a.power);
  $('b-off').classList.toggle('on',!a.power);
  $('t-val').textContent=(a.target_temp??'--')+' °C';

  const mb=$('modes');mb.innerHTML='';
  const ms=['cool','heat','auto','dry','fan_only'].filter(k=>c.modes&&c.modes[k]);
  mb.className='row g'+Math.min(Math.max(ms.length,2),5);
  ms.forEach(k=>mb.appendChild(btn(MODE_L[k],a.power&&a.mode===k,()=>cmd('mode='+k,{power:true,mode:k}))));

  const fb=$('fans');fb.innerHTML='';
  const fmask=(typeof c.fan_mask==='number')?c.fan_mask:0x1F;
  const fs=FAN_ORDER.filter((k,i)=>fmask&(1<<i));
  fb.className='row g'+(fs.length>5?4:Math.max(fs.length,2));
  fb.classList.toggle('hidden',!fs.length);
  fs.forEach(k=>fb.appendChild(btn(FAN_L[k],a.fan_speed===k,()=>cmd('fan='+k,{fan_speed:k}))));

  const ft=$('feats');ft.innerHTML='';
  const items=[
    ['eco','節電',a.eco,has(c,'eco')],['boost','速冷',a.boost,has(c,'boost')],
    ['mildew','機體防霉',a.mildew,has(c,'mildew')],['frost_wash','凍結洗淨',a.frost_wash,has(c,'frost_wash')],
    ['swing_v','上下風向擺動',a.swing_v,has(c,'swing_v')],['beeper','蜂鳴器',a.beeper,has(c,'beeper')]
  ];
  const nf=items.filter(x=>x[3]).length;
  ft.className='row '+(nf===4||nf===2?'g2':'g3');  // avoid a lone button on the last row
  ft.classList.toggle('hidden',!nf);
  items.filter(x=>x[3]).forEach(([k,l,v])=>ft.appendChild(btn(l,!!v,()=>cmd(k+'='+(v?0:1),{[k]:!v}))));

  const swhSec=$('sw-h-sec'),swh=$('sw-h');
  if(c.swing_h){
    swhSec.classList.remove('hidden');swh.innerHTML='';
    const cur=a.swing_h_level!==null&&a.swing_h_level!==undefined?a.swing_h_level:(a.swing_h?0:3);
    SWH_L.forEach(([lv,lb])=>swh.appendChild(btn(lb,cur===lv,()=>cmd('swing_h_level='+lv,{swing_h_level:lv,swing_h:lv===0}))));
  }else swhSec.classList.add('hidden');

  const swName=a.swing_h_level!=null?(SWH_L.find(x=>x[0]===a.swing_h_level)?.[1]||'--'):(a.swing_h?'擺動':'固定');
  const rows=[
    ['電源',a.power?'開':'關'],
    ['模式',MODE_L[a.mode]||a.mode],
    ['設定溫度',a.target_temp+' °C'],
    ['室內溫度',a.indoor_temp!=null?a.indoor_temp+' °C':'--','t'],
    ['室內濕度',a.indoor_humidity!=null?a.indoor_humidity+' %':'--','h',false,has(c,'humidity')],
    ['室外溫度',a.outdoor_temp!=null?a.outdoor_temp+' °C':'--','o',false,has(c,'outdoor')],
    ['風量',FAN_L[a.fan_speed]||a.fan_speed,null,false,fmask!==0],
    ['節電',a.eco?'開':'關',null,false,has(c,'eco')],
    ['速冷',a.boost?'開':'關',null,false,has(c,'boost')],
    ['機體防霉',a.mildew?'開':'關',null,false,has(c,'mildew')],
    ['凍結洗淨',a.frost_wash?'開':'關',null,false,has(c,'frost_wash')],
    ['上下擺動',a.swing_v?'開':'關',null,false,has(c,'swing_v')],
    ['左右風向',swName,null,false,has(c,'swing_h')],
    ['蜂鳴器',a.beeper?'開':'靜音',null,false,has(c,'beeper')],
    ['冷氣異常',a.error_code?'異常碼 '+a.error_code:'正常',null,!!a.error_code]
  ].filter(r=>r[4]!==false);
  if(activeChart&&!rows.some(r=>r[2]===activeChart)){activeChart=null;renderChart()}
  const sl=$('st-list');sl.innerHTML='';
  rows.forEach(([k,v,ck,warn])=>{
    const r=document.createElement('div');r.className='st-row';
    const lk=document.createElement('span');lk.className='st-k';lk.textContent=k;
    if(ck){
      const cb=document.createElement('button');cb.className='chart-btn'+(activeChart===ck?' on':'');
      cb.textContent='趨勢';cb.onclick=()=>toggleChart(ck);lk.appendChild(cb);
    }
    const rv=document.createElement('span');rv.className='st-v'+(warn?' warn':'');rv.textContent=v;
    r.append(lk,rv);sl.appendChild(r);
  });

  const sy=$('sys-list');sy.innerHTML='';
  [['韌體版本',S.version+' ('+S.partition+')'],
   ['確認狀態',S.pending_verify?'待確認':'已確認'],
   ['可用記憶體',Math.round(S.free_heap/1024)+' KB (最低 '+Math.round(S.min_free_heap/1024)+' KB)'],
   ['UART 成功 / 逾時',S.diag.tx_ok+' / '+S.diag.tx_timeout],
   ['最近更新',Math.round((a.age_ms||0)/1000)+' 秒前']].forEach(([k,v])=>{
    const r=document.createElement('div');r.className='st-row';
    r.innerHTML='<span class="st-k"></span><span class="st-v"></span>';
    r.children[0].textContent=k;r.children[1].textContent=v;sy.appendChild(r);
  });
}

function toggleChart(k){
  activeChart=(activeChart===k)?null:k;
  renderStatus();
  renderChart();
  if(activeChart)refreshHistory();
}
// Fixed time window (newest sample at the right edge) so early samples are not
// stretched across the full width; empty samples (null) break the line.
function setRange(h){chartRange=h;renderChart()}
function renderChart(){
  const box=$('chart-box');
  if(!activeChart||!H){box.classList.remove('show');return}
  box.classList.add('show');
  const meta={t:['室內溫度','°C'],h:['室內濕度','%'],o:['室外溫度','°C']}[activeChart];
  const all=H[activeChart]||[],step=H.step_s||300,cap=Math.max(H.cap||72,all.length,2);
  // Offer only ranges the device can hold (older firmware keeps 6 h).
  const avail=RANGES.filter(([h])=>h*3600/step<=cap+1);
  if(!avail.some(([h])=>h===chartRange))chartRange=avail.length?avail[avail.length-1][0]:6;
  const rg=$('ch-rg');rg.innerHTML='';
  if(avail.length>1)avail.forEach(([h,l])=>{
    const b=document.createElement('button');b.className='chart-btn'+(h===chartRange?' on':'');
    b.textContent=l;b.onclick=()=>setRange(h);rg.appendChild(b);
  });
  const label=(RANGES.find(([h])=>h===chartRange)||[0,chartRange+' 小時'])[1];
  const w=Math.max(2,Math.min(cap,Math.round(chartRange*3600/step)));
  const series=all.slice(-w),n=series.length;
  $('ch-title').textContent=meta[0]+'趨勢（近 '+label+'）';
  $('ch-from').textContent=label+'前';
  const minutes=Math.round(Math.max(all.length-1,0)*step/60);
  $('ch-acc').textContent=all.length?('已累積 '+(minutes>=2880?(Math.round(minutes/144)/10+' 天'):minutes>=60?(Math.round(minutes/6)/10+' 小時'):(minutes+' 分鐘'))):'';
  const svg=$('ch-svg');
  const vals=series.filter(v=>v!==null);
  if(vals.length<2){
    $('ch-stat').textContent=vals.length?('目前 '+vals[0]+' '+meta[1]+'，累積中'):'尚無資料';
    svg.innerHTML='';return;
  }
  const mn=Math.min(...vals),mx=Math.max(...vals),span=Math.max(mx-mn,1);
  $('ch-stat').textContent='最低 '+mn+' / 最高 '+mx+' / 目前 '+vals[vals.length-1]+' '+meta[1];
  const X=i=>((w-n+i)/(w-1))*288+6,Y=v=>90-((v-mn)/span)*76;
  const segs=[];let cur=[],lastPt=null;
  series.forEach((v,i)=>{
    if(v===null){if(cur.length)segs.push(cur);cur=[];return}
    lastPt=[X(i),Y(v)];cur.push(lastPt[0].toFixed(1)+','+lastPt[1].toFixed(1));
  });
  if(cur.length)segs.push(cur);
  const ns='vector-effect="non-scaling-stroke"';
  // Dot as a round-capped zero-length stroke: stays circular under preserveAspectRatio=none.
  const dot=p=>'<path d="M'+p[0].toFixed(1)+' '+p[1].toFixed(1)+'h0.01" stroke="#1f7aff" stroke-width="7" stroke-linecap="round" '+ns+'/>';
  svg.innerHTML='<line x1="6" x2="294" y1="14" y2="14" stroke="#262c36" stroke-dasharray="3 3" '+ns+'/>'
    +'<line x1="6" x2="294" y1="90" y2="90" stroke="#262c36" stroke-dasharray="3 3" '+ns+'/>'
    +segs.map(sg=>sg.length>1
      ?'<polyline fill="none" stroke="#1f7aff" stroke-width="2" stroke-linejoin="round" stroke-linecap="round" '+ns+' points="'+sg.join(' ')+'"/>'
      :dot(sg[0].split(',').map(Number))).join('')
    +dot(lastPt);
}

// Minimal ISO/IEC 18004 QR Code Version 2 (25x25), EC Level M (up to 26 bytes).
function makeQrSvg(text){
  const bytes=[];for(let i=0;i<text.length;i++)bytes.push(text.charCodeAt(i)&255);
  if(bytes.length>26)return '';
  const bits=[];
  const push=(v,n)=>{for(let i=n-1;i>=0;i--)bits.push((v>>i)&1)};
  push(4,4);push(bytes.length,8);bytes.forEach(b=>push(b,8));
  for(let i=0;i<4&&bits.length<224;i++)bits.push(0);
  while(bits.length&7)bits.push(0);
  const data=[];
  for(let i=0;i<bits.length;i+=8){let v=0;for(let j=0;j<8;j++)v=(v<<1)|bits[i+j];data.push(v)}
  for(let p=0;data.length<28;p++)data.push(p&1?0x11:0xEC);
  const gfMul=(a,b)=>{let r=0;for(let i=0;i<8;i++){if(b&1)r^=a;const h=a&0x80;a=(a<<1)&255;if(h)a^=0x1D;b>>=1}return r};
  let gen=[1];
  for(let i=0,a=1;i<16;i++,a=gfMul(a,2)){
    const n=new Array(gen.length+1).fill(0);
    for(let j=0;j<gen.length;j++){n[j]^=gen[j];n[j+1]^=gfMul(gen[j],a)}
    gen=n;
  }
  const ec=new Array(16).fill(0);
  for(const b of data){
    const f=b^ec.shift();ec.push(0);
    for(let j=0;j<16;j++)ec[j]^=gfMul(gen[j+1],f);
  }
  const cw=data.concat(ec);
  const N=25,m=Array.from({length:N},()=>new Int8Array(N).fill(-1));
  const set=(r,c,v)=>{if(r>=0&&r<N&&c>=0&&c<N)m[r][c]=v};
  const finder=(r0,c0)=>{for(let r=-1;r<=7;r++)for(let c=-1;c<=7;c++){
    const in7=r>=0&&r<7&&c>=0&&c<7;
    const b=in7&&(r===0||r===6||c===0||c===6||(r>=2&&r<=4&&c>=2&&c<=4));
    set(r0+r,c0+c,b?1:0);
  }};
  finder(0,0);finder(0,N-7);finder(N-7,0);
  for(let r=-2;r<=2;r++)for(let c=-2;c<=2;c++)set(18+r,18+c,Math.max(Math.abs(r),Math.abs(c))!==1?1:0);
  for(let i=8;i<N-8;i++){set(6,i,(i&1)^1);set(i,6,(i&1)^1)}
  set(N-8,8,1);
  for(let i=0;i<9;i++){if(m[8][i]<0)m[8][i]=0;if(m[i][8]<0)m[i][8]=0}
  for(let i=N-8;i<N;i++){if(m[8][i]<0)m[8][i]=0;if(m[i][8]<0)m[i][8]=0}
  // Place data bits with Mask 0: (r+c)%2 === 0
  let bi=0,up=true;
  for(let c=N-1;c>0;c-=2){
    if(c===6)c--;
    for(let k=0;k<N;k++){
      const r=up?N-1-k:k;
      for(let dx=0;dx<2;dx++){
        const cc=c-dx;
        if(m[r][cc]<0){
          const bit=bi<cw.length*8?((cw[bi>>3]>>(7-(bi&7)))&1):0;
          bi++;
          m[r][cc]=((r+cc)&1)===0?(bit^1):bit;
        }
      }
    }
    up=!up;
  }
  // Format info for EC Level M (00) + Mask 0 (000) -> 0x5412
  const fmt=0x5412;
  const f1=[[8,0],[8,1],[8,2],[8,3],[8,4],[8,5],[8,7],[8,8],[7,8],[5,8],[4,8],[3,8],[2,8],[1,8],[0,8]];
  const f2=[[24,8],[23,8],[22,8],[21,8],[20,8],[19,8],[18,8],[8,17],[8,18],[8,19],[8,20],[8,21],[8,22],[8,23],[8,24]];
  for(let i=0;i<15;i++){const v=(fmt>>(14-i))&1;m[f1[i][0]][f1[i][1]]=v;m[f2[i][0]][f2[i][1]]=v}
  let d='';
  for(let r=0;r<N;r++)for(let c=0;c<N;c++)if(m[r][c]===1)d+='M'+(c+4)+','+(r+4)+'h1v1h-1z';
  return '<svg viewBox="0 0 33 33" xmlns="http://www.w3.org/2000/svg"><rect width="33" height="33" fill="#fff"/><path d="'+d+'" fill="#000"/></svg>';
}

async function refreshInfo(){
  try{
    const info=await (await fetch('/api/info')).json();
    if(info.device_name)document.title=info.device_name;
    if(info.setup_code||info.setup_payload){
      $('c-pair').classList.remove('hidden');
      if(info.pairing_label)$('pair-t').textContent=info.pairing_label;
      $('setup-code').textContent=info.setup_code||'';
      $('qr').innerHTML=info.setup_payload?makeQrSvg(info.setup_payload):'';
    }
  }catch(_){}
}
async function refreshStatus(){
  try{
    const ns=await (await fetch('/status')).json();
    // Keep the locally edited target while a debounced temp command is pending.
    if(tempT&&S)ns.ac.target_temp=S.ac.target_temp;
    S=ns;
    renderStatus();
  }catch(_){$('conn').innerHTML='<span class="dot err"></span>離線'}
  if(activeChart&&Date.now()-histT>HIST_REFRESH_MS)refreshHistory();
  clearTimeout(pollT);
  pollT=setTimeout(refreshStatus,5000);
}
async function refreshHistory(){
  histT=Date.now();
  try{
    H=await (await fetch('/api/history')).json();
    renderChart();
  }catch(_){}
}
(async()=>{await refreshInfo();await refreshStatus();await refreshHistory();})();
</script>
</body>
</html>
)HTML";

}  // namespace taixia
