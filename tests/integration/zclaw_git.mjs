// Device-only deterministic inference fixture. Use with zclaw_git.inc and
// an isolated zgt24 tree. This replaces only the inference transport.
export const endpoint="/sd/zclaw/gitfixture.json";
const steps={
    read:[
        ["git status --short","probe.ts"],["git add probe.ts","Read-only"],
        ["git branch denied24 HEAD","Read-only"],["git log --oneline","Initial"],
        ["git worktree list","zgt24"]
    ],
    ask:[["git add probe.ts",""],["git restore --staged probe.ts",""]],
    auto:[
        ["git add ../probe.ts","Specify one"],["git add probe.ts",""],
        ["git commit -m reject","diff --cached"],["git diff --cached","probe.ts"],
        ["git restore --staged probe.ts",""],["git commit -m stale","diff --cached"],
        ["git add probe.ts",""],["git diff --cached","probe.ts"],
        ["git commit -m ZClaw trial","commit zgt24"],
        ["git ls-files","probe.ts"],["git log --oneline","ZClaw trial"],
        ["git branch zgs24 HEAD","branch zgs24"],["git switch zgs24","zgs24"],
        ["git rev-parse --abbrev-ref HEAD","zgs24"],["git switch zgt24","zgt24"],
        ["git worktree add zgs24 zgs24","zgs24"],["git worktree list","/wt/zgs24"],
        ["git merge --ff-only zgs24",""],["git reset --hard","Unsupported"],
        ["git status --short","(empty)"]
    ]
};
export async function infer(cfg,messages,tools){
    const test=messages[1].content,seq=steps[test];
    if(!seq || !tools.some(t=>t.function.name==="git"))throw Error("missing git tool");
    const results=messages.filter(m=>m.role==="tool");
    const n=results.length;
    if(n){
        const [cmd,expected]=seq[n-1],answer=results[n-1].content;
        if(expected?!answer.includes(expected):/Error|failed/i.test(answer))
            throw Error(cmd+" => "+answer.slice(0,150));
    }
    const message=n===seq.length?{content:"PASS "+test+" "+n}:
        {content:"",tool_calls:[{id:"g"+n,type:"function",function:{name:"git",arguments:JSON.stringify({command:seq[n][0]})}}]};
    return {choices:[{message}]};
}
