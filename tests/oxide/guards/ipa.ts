type PairArg={x:number,y:number}
function pick(p:PairArg){return p.x}
function total(p:PairArg){return (p.x+p.y)|0}
function forward(p:PairArg){return total(p)}
function mid(p:PairArg){return forward(p)}
function deep(p:PairArg){return mid(p)}
function firstArg(x:number,y:number){return pick({x,y})}
function sumArg(x:number,y:number){return total({x,y})}
function secondArg(x:number,y:number){return forward({x,y})}
function fourthArg(x:number,y:number){return deep({x,y})}
function eachArg(n:number,y:number){let s=0;for(let x=0;x<n;x++)s+=forward({x,y});return s}
app.get("/pick",()=>{let s=0;for(let i=0;i<48;i++)s+=firstArg(i,3);return new Reply(String(s))});
app.get("/sum",()=>{let s=0;for(let i=0;i<48;i++)s+=sumArg(i,3);return new Reply(String(s))});
app.get("/second",()=>{let s=0;for(let i=0;i<48;i++)s+=secondArg(i,3);return new Reply(String(s))});
app.get("/fourth",()=>{let s=0;for(let i=0;i<48;i++)s+=fourthArg(i,3);return new Reply(String(s))});
app.get("/each",()=>new Reply(String(eachArg(48,3))));
