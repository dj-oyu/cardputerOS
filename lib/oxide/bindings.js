((device, gui) => {
    globalThis.tglRun = (source,{frames=30,shot=""}={}) => JSON.parse(device(16,`${source}`,+frames,`${shot}`));
    globalThis.tglApi = () => device(16).split("\n");
    const role = device(2);
    if (role) {
        globalThis.oxideStep = (code,x) => device(3,code,x);
        if (role >= 2) {
            globalThis.zclawName = device(25);
            if (role===2 || role===4) globalThis.zclawGate = (...args) => device(13,...args);
            if (role===3 || role===4) globalThis.zclawUsage = (total,input,output) => device(13,"usage",total,input,output);
            globalThis.zclawExchange = (...args) => {
                const reply = device(4,...args);
                return typeof args[0] === 'number' && reply ? JSON.parse(reply) : reply;
            };
            globalThis.zclawProposal = (...args) => device(5,...args);
            if (role===2 || role===4) globalThis.zclawSkin = device(21);
            if (role === 2) {
                globalThis.zclawNewChat = () => device(15);
                globalThis.zclawPlay = () => device(18);
                globalThis.zclawDraft = device(6);
                globalThis.zclawIme = device(7) ? "Ctrl+J" : "";
                globalThis.zclawMotion = device(8);
                globalThis.zclawFps = device(19);
                globalThis.zclawRiverFrame = () => device(23);
                globalThis.zclawCatFrame = (skin,t,yaw,state,age) => device(24,skin,t,yaw,state,age);
                globalThis.zclawEditing = () => device(20);
                const rigMode=globalThis.zclawMotion && device(22);
                if (rigMode===2) globalThis.zclawWorkerFrame=(gen,age)=>device(1,19,0,gen,age);
                else if (rigMode)
                    globalThis.zclawRigFrame = (...args) => device(1,18,0,...args);
                globalThis.zclawOffsetMinutes = device(17);
            }
            if (role === 3) {
                globalThis.zclawGitStatus = () => device(9);
                globalThis.zclawSession = (...args) => device(14,...args);
                globalThis.zclawPage = () => device(13,'page');
                globalThis.zclawSession.read = buffer => device(14,buffer);
            }
            if (role === 4) {
                globalThis.zclawTool = (...args) => device(10,...args);
                globalThis.zclawLog = (...args) => device(11,...args);
            }
        }
    }
    if (gui) return init => {
        const dispatch = init((...args)=>device(0,...args),(...args)=>device(1,...args));
        UI.inputMode = () => device(7);
        return (i,app) => {
            if (i===65537) { redraw(); return true; }
            return dispatch(i,i===65536?performance.now():i>=131072?device(12):app);
        };
    };
})
