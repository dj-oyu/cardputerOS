const ink="#10152b",paper="#fffdf2",white="#fff",mono="Consolas,monospace",serif="Georgia,serif",sans="Arial,'Yu Gothic UI',sans-serif";
const seq=(n,f)=>Array.from({length:n},(_,i)=>f(i)).join("");
const box=(x,y,w,h,fill,r=0,stroke="none",width=1)=>`<rect x="${x}" y="${y}" width="${w}" height="${h}" fill="${fill}" rx="${r}" stroke="${stroke}" stroke-width="${width}"/>`;
const dot=(x,y,r,fill,stroke="none",sw=1)=>`<circle cx="${x}" cy="${y}" r="${r}" fill="${fill}" stroke="${stroke}" stroke-width="${sw}"/>`;
const path=(d,fill,stroke="none",sw=1)=>`<path d="${d}" fill="${fill}" stroke="${stroke}" stroke-width="${sw}"/>`;
const line=(d,col,sw=1)=>path(d,"none",col,sw);
const group=(tr,body,attr="")=>`<g transform="${tr}" ${attr}>${body}</g>`;
const txt=(x,y,s,size=10,fill=ink,weight=700,anchor="start",font=sans,style="")=>`<text x="${x}" y="${y}" font-family="${font}" font-size="${size}" font-weight="${weight}" fill="${fill}" text-anchor="${anchor}" style="${style}">${s}</text>`;
const mid=(x,y,s,z,c,w=700,f=sans,st)=>txt(x,y,s,z,c,w,"middle",f,st);
const num=(x,y,s,z,c,align="start")=>txt(x,y,s,z,c,700,align,mono);
const bar=(x,y,c)=>group(`translate(${x} ${y})`,seq(4,i=>box(3*i,6-2*i,2,2+2*i,c))+box(16,0,15,8,"none",1,c)+box(18,2,10,4,c)+box(32,2,1,4,c));
const grad=(id,a,b)=>`<linearGradient id="${id}" x2="0" y2="1"><stop stop-color="${a}"/><stop offset="1" stop-color="${b}"/></linearGradient>`;
const pic=(name,x=0,y=0,w=320,h=170)=>`<image href="${assets[name]}" x="${x}" y="${y}" width="${w}" height="${h}" preserveAspectRatio="xMidYMid slice"/>`;
const sprites={face:[30,51,331,277],laugh:[381,51,332,277],sleep:[735,51,333,277],focus:[1084,51,336,277],wink:[1090,738,344,277],coat:[66,433,260,220],leg:[819,411,144,260],laptop:[380,790,313,197],hand:[496,578,101,95],arm:[1120,438,259,184]};
const sprite=(name,x,y,w,h=w*.83)=>`<svg x="${x}" y="${y}" width="${w}" height="${h}" viewBox="${sprites[name].join(" ")}" preserveAspectRatio="none" overflow="hidden"><use href="#atlas"/></svg>`;
const hero=(x,y,z,face)=>group(`translate(${x} ${y}) scale(${z})`,sprite("leg",-11,-16,10,16)+sprite("leg",1,-16,10,16)+sprite("coat",-14,-30,28,21)+sprite("arm",-18,-24,12,12)+sprite("arm",9,-24,12,12)+sprite(face,-24,-63,48,42));
const names=["Files","zcode","Terminal","Music","zcgit","ZClaw","System","Settings"];
const colors=["#f79633","#267bff","#364669","#fa4d83","#f16d3d","#58d4f1","#785bff","#7e8b9f"];
function glyph(i,x,y,w,c=white){
    const g=[
        path("M2 6H9L11 8H22V20H2Z",c)+box(3,4,6,3,c),
        line("M9 6L3 12L9 18M15 6L21 12L15 18",c,2.6),
        line("M4 6L10 12L4 18M11 18H20",c,2.4),
        path("M8 6L20 3V16H18V8L10 10V18H8Z",c)+dot(6.5,18,3.5,c)+dot(16.5,16,3.5,c),
        line("M7 4V19M17 5V9Q17 13 7 13",c,2)+dot(7,5,3,c)+dot(17,5,3,c)+dot(7,19,3,c),
        path("M12 1Q13 11 23 12Q13 13 12 23Q11 13 1 12Q11 11 12 1",c),
        line("M2 12H7L10 5L14 19L17 12H22",c,2.4),
        seq(8,k=>group("rotate("+45*k+" 12 12)",box(10,2,4,5,c)))+dot(12,12,6,"none",c,3.5)
    ];
    return group(`translate(${x} ${y}) scale(${w/24})`,g[i]);
}
const tile=(i,x,y,w)=>box(x,y,w,w,colors[i],w*.23)+(i===5?sprite("face",x+.04*w,y+.1*w,w*.92,w*.78):glyph(i,x+.08*w,y+.08*w,w*.84));
function frame(id,body,defs=""){
    return `<svg class="lcd" viewBox="0 0 320 170" width="320" height="170" xmlns="http://www.w3.org/2000/svg" role="img" aria-label="${themes[id][0]}"><defs>${body.includes("#atlas")?'<image id="atlas" width="1448" height="1086" href="'+assets.atlas+'"/>':""}${defs}</defs>${body}</svg>`.replaceAll('id="','id="t'+id+'-').replaceAll('url(#','url(#t'+id+'-').replaceAll('href="#','href="#t'+id+'-');
}
const themes=[
["Orbit","TinyGL","左右キーで立体を回す。入力後だけ描画し、停止中は静止。"],
["Four Beats","4コマ漫画","アプリを読む順に並べ、最後のコマをソラの返信に。"],
["The Zero Times","英字新聞","選択中のアプリを一面の見出しに。新着は号外で知らせる。"],
["Platinum","Mac OS 9","小さなデスクトップに、開いたフォルダとデスクトップアイコン。"],
["文書作成機","ワープロ","単色液晶と反転カーソル。下段に機能キーをまとめる。"],
["Coast Line","ミニチュア","ティルトシフトの浅い被写界深度。アプリを路線の駅に見立てる。"],
["Signal Path","電子回路","端子がアプリ、光る配線が選択経路。ソラは通信モジュール。"],
["Sora Village","クオータービューRPG","建物がアプリ。ソラが立つ場所で起動先を示す。"],
["Pocket Grid","グリッドアイコン","4列2段の固定配置。8個のアプリを一目で探せる。"],
["Cue Point","DJ","アプリを選曲し、キューに入れる。右はプレイリスト。"],
["Launch!","ベクター広告","選択中のアプリを一枚のポスターに。左下に前後のアプリ。"]
];
const sketches=[];
// 01. A fixed camera, three projected cubes, no idle animation.
function orbit(turn=1){
 const neon="#5cf7fa",violet="#ad8cff";
 let scene=box(0,0,320,170,"url(#void)")+seq(58,i=>dot((i*77+21)%320,(i*i*3+i+7)%107,i%8?.46:.86,i%3?"#6a7db8":neon));
 scene+=seq(21,i=>line("M"+(100+6*i)+" 99L"+(-360+52*i)+" 170","#493f91",.65))
     +seq(9,i=>line("M0 "+(99+i*i*1.08)+"h320","#554cb4",.7));
 scene+=num(10,15,"ORBIT / 3D",10,neon)+num(310,15,"21:08",11,white,"end")+bar(236,7,white);
 const angle=turn*2*Math.PI/8;
 const objects=names.map((_,i)=>({i,d:i*2*Math.PI/8-angle})).filter(o=>Math.cos(o.d)>.03).sort((a,b)=>Math.cos(a.d)-Math.cos(b.d));
 for(const {i,d} of objects){
    const depth=Math.cos(d),x=160+139*Math.sin(d),y=65+4*depth,k=(.37+.63*depth);
    const theta=.52+.26*Math.sin(d),dx=54*Math.cos(theta),dz=54*Math.sin(theta);
    const l=-(dx+dz)/2,h=26,dy=dz*.39,up=dx*.39;
    const p=(x,y)=>x+','+y;
    const A=p(l,-h),B=p(l+dx,-h+dy),C=p(-l,-h+dy-up),D=p(l+dz,-h-up);
    const outline=depth>.96?neon:"#8e9bcb",side=depth>.96?"#1252bd":"#263162";
    const face=path("M"+A+"L"+B+"L"+C+"L"+D+"Z",depth>.96?"#7fecff":"#7384c4",outline,1)
    +path("M"+B+"L"+C+"v52L"+p(l+dx,h+dy)+"Z",side,outline,1)
    +path("M"+A+"L"+B+"v52L"+p(l,h)+"Z",depth>.96?"url(#front)":"#252659",outline,1.4)
    +group("matrix("+(dx/54)+" "+(dy/54)+" 0 1 "+l+" -26)",glyph(i,5,5,44,white))
    +seq(3,j=>line("M"+(l+dx+5)+" "+(h+dy-8-4*j)+"l"+(dz-10)+" "+(-(dz-10)*up/dz),outline,1.2));
    scene+=group("translate("+x+" "+y+") scale("+k+")",'<ellipse cy="51" rx="49" ry="9" fill="#0a113e" stroke="'+outline+'"/><ellipse cy="51" rx="37" ry="6" fill="none" stroke="'+outline+'"/>'+face);
    if(depth<.96)scene+=mid(x,128,names[i],10,"#d6eaff");
 }
 const n=(Math.round(turn)%8+8)%8;
 scene+=box(101,126,118,25,"#0b1132",3,neon)+mid(160,144,names[n],17,white,800,mono)
 +path("M93 133l-7 6 7 6M227 133l7 6-7 6",neon)+num(9,163,"SORA • ON",9,neon)
 +num(312,163,String(n+1).padStart(2,"0")+" / 08",10,violet,"end");
 return frame(0,scene,grad("void","#070926","#231553")+grad("front","#305ceb","#162290"));
}
sketches.push(()=>orbit());
// 02. Two lines of two panels, with exaggerated motion and ink dots.
sketches.push(()=>{
 const black="#151122",yellow="#ffdf36",red="#ff574c";
 const panel=(n,x,y,color,picture)=>group("translate("+x+" "+y+")",box(0,0,152,78,color)+
     box(0,0,152,78,"url(#halftone)")+group("",picture,'clip-path="url(#cut)"')+
     box(0,0,152,78,"none",0,black,2.4)+box(0,0,18,17,black)+mid(9,12,n,10,white,900,mono));
 const speed=(x,y)=>seq(29,k=>group("rotate("+360*k/29+" "+x+" "+y+")",path("M"+(x+24+k%3*5)+" "+y+"l120 -6v11Z","#fff8d0")));
 const balloon=(x,y,w,label)=>group("translate("+x+" "+y+")",path("M5 0H"+(w-5)+"Q"+w+" 0 "+w+" 6V22Q"+w+" 27 "+(w-5)+" 27H18L6 36 9 27H5Q0 27 0 22V6Q0 0 5 0",white,black,1.7)+mid(w/2,18,label,11,black,900));
 return frame(1,box(0,0,320,170,"#fffaf0")+
 panel("1",5,5,"#8edfed",sprite("face",3,19,76)+balloon(69,7,77,"どれにする?")+box(81,48,65,21,black)+mid(113,63,"Files",14,white))+
 panel("2",163,5,yellow,speed(78,45)+group("rotate(-7 69 53)",box(10,31,103,33,black)+mid(62,55,"zcode",27,white,900,mono))+
 sprite("wink",95,15,67)+group("rotate(9 62 13)",mid(62,21,"決定!",16,"#cd1627",900)))+
 panel("3",5,87,"#ff988d",sprite("focus",60,3,90)+sprite("laptop",59,41,64,40)+balloon(6,20,62,"カタカタ")+num(6,70,"Terminal",11,black))+
 panel("4",163,87,"#efbcf7",speed(39,49)+sprite("laugh",-4,17,78)+balloon(68,7,78,"できたよ！")+num(77,52,"ZClaw +1",12,black)+num(77,69,"21:08",13,black)),
 '<clipPath id="cut"><rect width="152" height="78"/></clipPath><pattern id="halftone" width="4" height="4" patternUnits="userSpaceOnUse"><circle r=".85" cx="2" cy="2" fill="#2b152d" opacity=".29"/></pattern>');
});
// 03. A front page composed entirely in movable type.
sketches.push(()=>{
 const black="#26211b",red="#a62619",p="#f4eedc";
 return frame(2,box(0,0,320,170,p)+box(6,5,308,2,black)+
 txt(9,17,"THU, DEC 24",9,black,700,"start",serif)+mid(160,17,"CARDPUTER EDITION",8,black,700,serif)+num(311,17,"21:08",10,black,"end")+
 line("M6 21H314M6 53H314M6 56H314",black)+mid(160,47,"The Zero Times",32,black,900,serif,"letter-spacing:-1.6px")+
 line("M207 60V145M6 149H314",black,1.1)+box(8,61,47,13,red)+mid(31,71,"EXTRA",9,p,800,serif)+
 txt(62,71,"SOFTWARE   /   EDITOR",9,black,700,"start",serif)+
 txt(7,106,"zcode",38,black,900,"start",serif,"letter-spacing:-1.5px")+txt(120,104,"opens",23,black,400,"start",serif,"font-style:italic")+
 txt(8,127,"a new chapter",22,black,700,"start",serif)+
 line("M8 132H200",black,.7)+txt(8,143,"Sora reports from the command line.",11,black,400,"start",serif,"font-style:italic")+
 mid(261,71,"INDEX",11,black,900,serif,"letter-spacing:2px")+
 seq(4,i=>line("M213 "+(75+i*17)+"h99",black,.6)+
 (i===1?box(213,76+i*17,99,16,black):"")+txt(218,87+i*17,["Files","zcode","Terminal","Music"][i],11,i===1?p:black,700,"start",serif)+num(309,87+i*17,"0"+(i+1),9,i===1?p:black,"end"))+
 txt(8,163,"ZCLAW  •  ONE NEW MESSAGE",10,red,700,"start",serif)+txt(311,163,"VOL. 01    No. 24",9,black,700,"end",serif));
});
// 04. Platinum desktop
sketches.push(()=>{
 const k="#16151a",gray="#cecece",select="#393692";
 const bevel=(x,y,w,h)=>group(`translate(${x} ${y})`,box(0,0,w,h,gray,0,k)+line(`M1 ${h-1}V1H${w-1}`,white)+line(`M1 ${h-1}H${w-1}V1`,"#777"));
 const folder=(x,y)=>group(`translate(${x} ${y})`,path("M0 2H9L12 5H26V21H0Z","#c1edff",k)+path("M0 8H27L25 22H1Z","#8fb9e3",k)+line("M2 20V10H25",white));
 const deskIcon=(x,y,i,label)=>group(`translate(${x} ${y})`,(i===0?folder(-14,0):
 i===1?box(-11,0,22,24,"#f0f1f6",0,k)+line("M-8 5H6M-8 8H3M-8 11H0",k)+path("M-7 23L8 4L12 7L-3 25L-9 27Z","#ffba36",k):
 i===2?bevel(-14,1,28,22)+box(-11,4,22,15,k)+num(-10,15,">_",10,"#84ff92"):
 i===7?bevel(-13,0,26,23)+glyph(7,-12,0,24,"#525150"):
 i===3?dot(0,12,12,"#e2efff",k)+dot(0,12,4,gray,k)+line("M2 8l4-6M-3 15l-4 7","#7698cf",3):
 i===5?sprite("face",-15,1,30):box(-13,3,26,18,"#e1dfdc",2,k)+line("M-12 15H12",k)+box(5,17,5,2,"#44954d"))+
 box(-label.length*3.1-2,27,label.length*6.2+4,12,i===1?select:white)+mid(0,36,label,10,i===1?white:k,600));
 return frame(3,box(0,0,320,170,"url(#weave)")+bevel(0,0,320,16)+
 seq(5,i=>box(9,3+i*2,11,2,["#48b550","#ebda32","#fb8a23","#e34c51","#5656cb"][i]))+
 txt(29,12,"File     Edit     View     Special",11,k)+bar(242,4,k)+num(314,12,"21:08",11,k,"end")+
 box(13,30,231,130,k)+bevel(11,28,231,130)+seq(5,i=>line("M30 "+(32+i*2)+"H219","#868686")+line("M30 "+(33+i*2)+"H219",white))+
 bevel(15,31,10,10)+bevel(226,31,11,10)+box(87,30,81,13,gray)+mid(127,40,"Applications",11,k)+
 box(15,45,223,15,"#e1e1e1",0,"#858585")+txt(19,56,"6 items",10,k,400)+txt(233,56,"322 MB available",10,k,400,"end")+
 box(15,60,223,94,white,0,k)+bevel(225,60,13,94)+bevel(225,73,13,30)+path("M228 69l4-6 4 6ZM228 145l4 6 4-6Z",k)+
 deskIcon(51,64,0,"Files")+deskIcon(119,64,1,"zcode")+deskIcon(189,64,2,"Terminal")+
 deskIcon(51,110,3,"Music")+deskIcon(119,110,7,"Settings")+deskIcon(189,110,5,"ZClaw")+
 deskIcon(280,23,6,"Zero HD")+deskIcon(280,76,0,"Projects")+
 path("M273 134h15l-2 17h-11Z",gray,k)+box(271,131,19,3,white,0,k)+line("M278 137v11M282 137v11M285 137v11","#555")+
 box(262,154,37,12,white)+mid(280,163,"Trash",10,k)+path("M139 82v17l5-4 4 8 3-2-4-8h7Z",k,white),
 '<pattern id="weave" width="4" height="4" patternUnits="userSpaceOnUse"><rect width="4" height="4" fill="#7d95ac"/><path d="M0 1H4M1 0V4" stroke="#8da9ba"/><path d="M0 3h4" stroke="#657f99"/></pattern>');
});
// 05. Monochrome Japanese word processor
sketches.push(()=>{
 const k="#1d362a",p="#c4d3a0";
 return frame(4,box(0,0,320,170,p)+box(4,4,312,162,"none",0,k)+
 box(5,5,310,18,k)+txt(10,18,"文書作成機　　原稿一覧",12,p)+num(306,18,"21:08",12,p,"end")+
 seq(31,i=>box(10+i*10,27,1,i%5?3:6,k))+line("M9 34H311M9 52H311M9 124H311M9 144H311",k)+
 txt(13,47,"番号　　　名称",11,k)+txt(185,47,"種類　　  更新日",11,k)+
 seq(4,i=>(i===1?box(9,54+i*17,302,17,k):"")+num(15,67+i*17,"0"+(i+1),12,i===1?p:k)+
 txt(48,67+i*17,["ファイル管理","ｚｃｏｄｅ","端末","環境設定"][i],12,i===1?p:k)+
 txt(185,67+i*17,["書庫","編集","通信","設定"][i],11,i===1?p:k)+
 num(301,67+i*17,["12/20","12/24","12/23","12/18"][i],11,i===1?p:k,"end"))+
 path("M34 75l6 4-6 4Z",p)+txt(12,138,"ソラ　「準備できました」",11,k)+num(306,138,"02 / 08",10,k,"end")+
 seq(4,i=>box(9+i*76,147,73,16,k)+mid(45+i*76,159,["F1 開く","F2 検索","F3 通信","F4 設定"][i],11,p))+
 box(0,0,320,170,"url(#lcdLines)"),'<pattern id="lcdLines" width="1" height="2" patternUnits="userSpaceOnUse"><rect width="1" height=".4" fill="#233f2b" opacity=".15"/></pattern>');
});
// 06. A tilt-shift miniature, with the selector on a rail line
sketches.push(()=>{
 const orange="#ffce48",dark="#111d25";
 return frame(5,pic("rail")+box(0,0,320,47,"url(#topShade)")+
 num(11,16,"A   1/500   F1.8",11,white)+bar(238,8,white)+num(310,16,"21:08",11,white,"end")+
 line("M116 67V54H130M190 54h14v13M116 91v13h14M190 104h14V91",white,2)+
 dot(160,79,2,orange,dark)+box(7,108,77,16,dark,2)+dot(15,116,3,"#6bffc7")+num(22,119,"SORA  ON",10,white)+
 box(0,126,320,44,"#0d1d27eb")+line("M0 137H320","#eae5d6",2)+
 seq(3,i=>dot(49+111*i,137,i===1?6:4,i===1?orange:white,dark,2)+mid(49+111*i,160,["Files","zcode","Terminal"][i],i===1?16:11,i===1?orange:white,800))+
 path("M115 151l-5 4 5 4M205 151l5 4-5 4",orange),grad("topShade","#0a1627de","#0a162700"));
});

// 07. PCB
sketches.push(()=>{
 const gold="#ffcc68",mint="#95ffce",black="#102328";
 let s=box(0,0,320,170,"#06473d")+seq(4,i=>dot(i%2?310:10,i<2?10:160,5,black,gold,2));
 for(let side of [0,1]){
 let traces=seq(12,i=>{
 const y=52+6*i,p=25+49*Math.floor(i/4)+(i%4)*6;
 return line("M122 "+y+"H"+(106-i%4*6)+"L70 "+p+"H47",i===5?gold:"#50b68b",i===5?3:1)+dot(73,p,2,black,gold);
 });
 s+=group(side?"translate(320 0) scale(-1 1)":"",traces);
 s+=seq(3,i=>{
 const x=side?244:20,y=24+49*i;
 return seq(6,j=>box(x+5+j*8,y-4,4,30,gold))+box(x,y,56,23,black,2,"#a3ccb8")+mid(x+28,y+15,["FILES","TERM","MUSIC","ZCGIT","SYS","SET"][side*3+i],11,white,700,mono);
 });
 }
 return frame(6,s+seq(4,i=>group("rotate("+90*i+" 160 85)",seq(12,j=>box(114,50+j*6,11,3,gold))))+
 box(121,46,78,78,black,4,mint)+dot(129,54,2,gold)+glyph(1,139,53,42,mint)+mid(160,111,"zcode",19,gold,700,mono)+
 num(94,17,"CZ • REV.1",10,mint)+bar(193,9,mint)+num(151,36,"21:08",14,white,"middle")+
 dot(109,146,8,"#79ff9955")+dot(109,146,4,"#aaff65")+num(123,150,"SORA ONLINE",12,mint));
});
// 08. Town
sketches.push(()=>{
 const gold="#ffdb77",brown="#352032";
 const plaque=(x,y,w,h)=>box(x+1,y+2,w,h,brown,2,brown,3)+box(x,y,w,h,brown,2,gold,1.5);
 return frame(7,pic("village")+plaque(6,6,85,19)+mid(49,19,"SORA Lv.01",12,white,700,mono)+plaque(263,6,50,19)+mid(288,19,"21:08",12,white,700,mono)+
 plaque(129,14,62,20)+mid(160,28,"zcode",14,gold,700,mono)+path("M151 41h18l-9 11Z",gold,brown,2)+
 '<ellipse cx="160" cy="134" rx="15" ry="4" fill="#331e3777"/>'+hero(160,134,.78,"face")+
 plaque(6,141,307,23)+seq(3,i=>glyph(i,24+i*96,144,17,i===1?gold:white)+txt(45+i*96,157,names[i],13,i===1?gold:white))+path("M108 147l7 6-7 6",gold));
});
// 09. Grid
sketches.push(()=>frame(8,box(0,0,320,170,"url(#sky)")+
 path("M0 138Q100 55 202 83T320 32V170H0Z","#675edb66")+path("M0 118Q94 180 203 107T320 68V170H0Z","#201b5766")+
 num(13,15,"21:08",12,white)+bar(275,6,white)+seq(8,i=>{
 const x=43+i%4*78,y=27+65*Math.floor(i/4);
 return (i===1?box(x-25,y-5,50,50,"#ffffff33",14,white,2):"")+tile(i,x-20,y,40)+mid(x,y+57,names[i],11,white);
 })+seq(3,i=>dot(150+10*i,161,2,i?"#aaa5d8":white)),grad("sky","#111e49","#6943a2")));
// 10. Deck
sketches.push(()=>{
 const acid="#d4ff39",pink="#ff5366",cyan="#43eaff";
 return frame(9,box(0,0,320,170,"#121318")+num(9,15,"DECK A",12,acid)+num(83,15,"128 BPM",11,white)+num(309,15,"21:08",11,white,"end")+
 dot(74,87,64,"#080807","#818392",3)+seq(21,i=>dot(74,87,26+i*1.7,"none",i%4?"#272731":"#464855",.7))+
 path("M74 87L31 43Q53 24 76 26ZM74 87L117 131Q95 149 72 148Z","#ffffff22")+dot(74,87,25,acid)+glyph(1,59,65,30,ink)+mid(74,102,"zcode",11,ink)+
 line("M139 40L124 92 112 106","#cccdd1",4)+dot(139,40,9,"#41414c",white,2)+group("rotate(39 112 106)",box(107,98,10,16,pink,1))+
 seq(72,i=>{const h=4+Math.abs(Math.sin(i*.6)*Math.cos(i*.18))*35;return box(163+i*2,40-h/2,1.6,h,i<31?pink:cyan)})+
 line("M224 20v40",white,1.5)+seq(5,i=>box(162,64+i*20,147,19,i===1?acid:"#22232b",2)+num(168,77+i*20,"0"+(i+1),11,i===1?ink:"#a7acbb")+txt(194,78+i*20,names[i],12,i===1?ink:white)+(i===1?path("M294 89l8 5-8 5",ink):""))+
 dot(17,160,3,pink)+num(25,164,"CUE",11,white)+num(77,164,"SORA • ON",11,cyan));
});
// 11. Poster
sketches.push(()=>{
 const blue="#103bc2",red="#fc4323",cream="#fff2ca";
 const rocket=path("M-14 7L-35 23V43L-9 29H9L35 43V23L14 7Z",red,blue,3)+
 path("M-14 28Q-29 -22 0 -55Q29 -22 14 28Z",cream,blue,3)+path("M-13 -33Q-9 -46 0 -54Q9 -46 13 -33Z",red,blue,2)+dot(0,-8,11,blue)+dot(0,-8,7,"#55d9f4")+dot(-2,-10,2,white)+box(-12,27,24,8,blue)+path("M-10 36Q-13 47 0 75Q13 47 10 36",red)+path("M-5 36L0 59L5 36",cream);
 return frame(10,box(0,0,320,170,cream)+path("M75 170L320 0V170Z",red)+dot(250,69,59,"#ffbc14")+
 seq(10,i=>line("M"+(109+i*17)+" 178l125 -115",cream,i%3?2:6))+
 group("translate(254 71) rotate(37)",rocket)+glyph(5,186,24,31,blue)+glyph(5,289,90,24,cream)+glyph(5,160,112,20,red)+
 group("translate(9 38) rotate(-8)",box(0,-18,119,20,red)+mid(59,-4,"ひらめきを、コードに。",10,cream)+
 seq(2,i=>txt(0,65-i*5,"zcode",71,i?blue:red,1000,"start","Arial Black,Arial","letter-spacing:-5px;font-style:italic"))+txt(5,82,"ENTER  /  LAUNCH NOW!",12,blue,900))+
 box(0,144,320,26,blue)+num(10,161,"‹ Files     Terminal ›",12,cream)+num(306,161,"SORA  21:08",12,cream,"end"));
});
