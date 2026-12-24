let cups = 0;

const draw = (ctx: UI.Context) => {
    ctx.fillStyle = 0x0a1430;
    ctx.fillRect(0, 0, 296, 106);
    ctx.fillStyle = 0x7fd8ff;
    ctx.fontSize = 12;
    ctx.fillText("WATER TRACKER", 8, 14);
    ctx.fontSize = 16;
    ctx.fillStyle = 0xffffff;
    ctx.fillText(`${cups} cups`, 8, 52);
    ctx.fontSize = 12;
    ctx.fillStyle = 0xaadcff;
    ctx.fillText(`${cups * 250} ml`, 8, 68);
    // gauge: 8 segments
    for (let i = 0; i < 8; i++) {
        const on = i < cups;
        ctx.fillStyle = on ? [0x2f7fd0, 0x9fe8ff] : 0x1b2a4a;
        ctx.fillRect(8 + i * 34, 86, 30, 14);
    }
    ctx.strokeStyle = 0x4a6fa8;
    ctx.strokeRect(8, 86, 272, 14);
    // glass with rising water and bubbles
    const gx = 210, gy = 30, gw = 40, gh = 46;
    ctx.fillStyle = 0x16233f;
    ctx.fillRect(gx, gy, gw, gh);
    const lvl = Math.round((cups / 8) * gh);
    if (lvl > 0) {
        ctx.fillStyle = [0x2f7fd0, 0x9fe8ff];
        ctx.fillRect(gx + 2, gy + gh - lvl, gw - 4, lvl);
        for (let b = 0; b < cups; b++) {
            ctx.fillStyle = 0xcdefff;
            ctx.beginPath();
            ctx.arc(gx + 8 + (b % 4) * 8, gy + gh - 6 - ((b * 5) % Math.max(lvl - 4, 1)), 2, 0, Math.PI * 2);
            ctx.fill();
        }
    }
    ctx.strokeStyle = 0x7fd8ff;
    ctx.strokeRect(gx, gy, gw, gh);
};

export default function App() {
    return <Column gap={6} padding={0}>
        <Canvas width={296} height={106} draw={draw} />
        <Row gap={6} padding={0}>
            <Button onPress={() => { if (cups < 8) cups++; redraw(); }}>Add</Button>
            <Button onPress={() => { cups = 0; redraw(); }}>Reset</Button>
        </Row>
    </Column>;
}
