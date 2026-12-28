const root=document.querySelector("main");
let current,zoom=2,turn=1,target=1,raf;
const title=i=>'<strong><b>'+String(i+1).padStart(2,'0')+'</b>'+themes[i][0]+'</strong><span>'+themes[i][1]+'</span>';
function render(){
 cancelAnimationFrame(raf);
 const i=only<0?Number(location.hash.slice(1))-1:only;
 current=themes[i]?i:-1;
 if(current<0){
 root.innerHTML='<header><h1>CardputerOS / Launcher</h1><small>11 STUDIES　 ·　320 × 170　 /　1×</small></header><section>'+themes.map((_,k)=>'<a href="#'+(k+1)+'">'+sketches[k]()+'<footer>'+title(k)+'</footer></a>').join("")+'</section>';
 return;
 }
 turn=target=1;
 root.innerHTML='<header><h1>'+themes[i][0]+'　<small>'+themes[i][1]+'</small></h1>'+(only<0?'<a href="#">一覧に戻る　Esc</a>':'<small>320 × 170</small>')+'</header>'+
 '<article><div id="'+(i?'screen':'orbit')+'">'+sketches[i]()+'</div></article><p>'+themes[i][2]+'</p><nav>'+
 (i?'':'<button id="left">←</button><button id="right">→</button>')+
 [1,2,3].map(k=>'<button data-scale="'+k+'">'+k+'×</button>').join('')+'</nav>';
 const scale=k=>{
 zoom=k;
 root.querySelector("article").style.setProperty("--size",k*320+"px");
 for(const b of root.querySelectorAll("[data-scale]")) b.classList.toggle("active",+b.dataset.scale===k);
 };
 scale(zoom);
 for(const b of root.querySelectorAll("[data-scale]")) b.onclick=()=>scale(+b.dataset.scale);
 if(!i){
 document.querySelector("#left").onclick=()=>spin(-1);
 document.querySelector("#right").onclick=()=>spin(1);
 document.querySelector("#orbit").onclick=e=>spin(e.clientX-e.currentTarget.getBoundingClientRect().left<e.currentTarget.clientWidth/2?-1:1);
 }
}
function spin(dir){
 cancelAnimationFrame(raf);
 const from=turn,start=performance.now(),still=matchMedia("(prefers-reduced-motion: reduce)").matches;
 target+=dir;
 function draw(now){
 const t=still?1:Math.min(1,Math.max(0,(now-start)/270));
 turn=target+(from-target)*(1-t)**3;
 document.querySelector("#orbit").innerHTML=orbit(turn);
 if(t<1)raf=requestAnimationFrame(draw);
 }
 draw(start);
}
addEventListener("keydown",e=>{
 if(e.key==="Escape"&&only<0) location.hash="";
 if(current===0&&["ArrowLeft","ArrowRight"].includes(e.key))spin(e.key==="ArrowLeft"?-1:1);
});
addEventListener("hashchange",render);
render();
