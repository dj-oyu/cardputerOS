import type { Session } from "./logic.js";

const W = 296;
const H = 106;

export function Meter({ session }: { session: Session }) {
    const pct = session.target > 0 ? Math.min(1, session.minutes / session.target) : 0;

    function draw(ctx: UI.Context) {
        ctx.fillStyle = 0x0a1430;
        ctx.fillRect(0, 0, W, H);

        ctx.fontSize = 12;
        ctx.fillStyle = 0xbfe8ff;
        ctx.fillText("FOCUS LOG", 10, 16);

        ctx.fontSize = 14;
        ctx.fillStyle = 0xffffff;
        ctx.fillText(`${session.minutes} / ${session.target} min`, 10, 38);

        ctx.fontSize = 12;
        ctx.fillStyle = 0x7ee6c8;
        ctx.fillText(`${Math.round(pct * 100)}%`, 10, 56);

        // 分割ゲージ（ミントグラデーション）
        const gx = 10;
        const gy = 80;
        const gw = 150;
        const gh = 14;
        const seg = gw / 5;
        for (let i = 0; i < 5; i++) {
            const filled = pct >= (i + 1) / 5 ? 1 : pct > i / 5 ? (pct - i / 5) * 5 : 0;
            ctx.fillStyle = [0x2f7f66, 0x9beec4];
            if (filled <= 0) {
                ctx.fillStyle = 0x1b2a44;
                ctx.fillRect(gx + i * seg + 1, gy, seg - 2, gh);
            } else {
                ctx.fillRect(gx + i * seg + 1, gy, (seg - 2) * filled, gh);
            }
        }

        // 達成度の円弧
        const cx = 236;
        const cy = 58;
        const r = 26;
        ctx.lineWidth = 6;
        ctx.strokeStyle = 0x1b2a44;
        ctx.beginPath();
        ctx.arc(cx, cy, r, 0, Math.PI * 2);
        ctx.stroke();
        if (pct > 0) {
            ctx.strokeStyle = 0x9beec4;
            ctx.beginPath();
            ctx.arc(cx, cy, r, -Math.PI / 2, -Math.PI / 2 + pct * Math.PI * 2);
            ctx.stroke();
        }
    }

    return <Canvas width={W} height={H} draw={draw}/>;
}
