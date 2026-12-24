// Static dial cached once. Only the previous needle needs erasing.
const bg = new OffscreenCanvas(256, 100);
const dial = bg.getContext("2d");
const cx = 67, cy = 65;
dial.clear(0x102138);
dial.fillCircle(cx, cy, 59, 0x1b3451);
dial.fillCircle(cx, cy, 56, 0x102138);
for (let i = 0; i <= 40; i++) {
    const angle = Math.PI * (1 + i / 40);
    const dx = Math.cos(angle), dy = Math.sin(angle);
    const r = i % 5 ? 48 : 43;
    dial.drawLine(cx+r*dx,cy+r*dy,cx+51*dx,cy+51*dy,i>32 ? 0xff9666 : 0x69dcc9);
}
dial.fillRect(142,21,87,2,0x395375);
for (let i = 0; i < 9; ++i) dial.fillRect(142+i*10,37,7,25,0x243e5b);
dial.fillRect(142,76,87,2,0x395375);

let oldX = cx, oldY = cy, bars = 0, first = true;
function animate(ctx: CanvasContext, time: number) {
    const v = 0.5 + 0.48 * Math.sin(time * 0.002);
    const theta = Math.PI * (1 + v);
    const x = Math.round(cx + 41*Math.cos(theta));
    const y = Math.round(cy + 41*Math.sin(theta));
    if (first) {
        ctx.drawImage(bg,0,0);
        first = false;
    } else {
        const left = Math.min(cx,oldX)-5, top = oldY-5;
        ctx.drawImage(bg,left,top,left,top,Math.abs(cx-oldX)+11,cy-oldY+11);
    }
    ctx.drawLine(cx,cy,x,y,0xffbb7c);
    ctx.fillCircle(cx,cy,4,0xffbb7c);
    oldX=x;
    oldY=y;
    const next = Math.round(9*v);
    for (let i=Math.min(next,bars); i<Math.max(next,bars); i++)
        ctx.fillRect(142+i*10,37,7,25,i>=next ? 0x243e5b : i>6 ? 0xff9666 : 0x69dcc9);
    bars=next;
}

export default function Gauge() {
    return <Canvas width={256} height={100} fps={30} onFrame={animate}/>;
}
