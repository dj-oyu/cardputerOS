((device, gui) => {
    globalThis.tglRun = (source,{frames=30,shot=""}={}) => JSON.parse(device(16,`${source}`,+frames,`${shot}`));
    globalThis.tglApi = () => device(16).split("\n");
    const role = device(2);
    if (role) {
        globalThis.oxideStep = (code,x) => device(3,code,x);
        if (role >= 2) {
            globalThis.soraName = device(25);
            if (role===2 || role===4) globalThis.soraGate = (...args) => device(13,...args);
            globalThis.soraExchange = (...args) => {
                const reply = device(4,...args);
                return typeof args[0] === 'number' && reply ? JSON.parse(reply) : reply;
            };
            globalThis.soraProposal = (...args) => device(5,...args);
            if (role===2 || role===4) globalThis.soraSkin = device(21);
            if (role === 2) {
                globalThis.soraNewChat = () => device(15);
                globalThis.soraPlay = () => device(18);
                globalThis.soraDraft = device(6);
                globalThis.soraIme = device(7) ? "Ctrl+J" : "";
                globalThis.soraMotion = device(8);
                globalThis.soraFps = device(19);
                globalThis.soraRiverFrame = () => device(23);
                globalThis.soraCatFrame = (skin,t,yaw,state,age) => device(24,skin,t,yaw,state,age);
                globalThis.soraEditing = () => device(20);
                const rigMode=globalThis.soraMotion && device(22);
                if (rigMode===2) globalThis.soraWorkerFrame=(gen,age)=>device(1,19,0,gen,age);
                else if (rigMode)
                    globalThis.soraRigFrame = (...args) => device(1,18,0,...args);
                globalThis.soraOffsetMinutes = device(17);
            }
            if (role === 3) {
                globalThis.soraGitStatus = () => device(9);
                globalThis.soraSession = (...args) => device(14,...args);
                globalThis.soraSession.read = buffer => device(14,buffer);
            }
            if (role === 4) {
                globalThis.soraTool = (...args) => device(10,...args);
                globalThis.soraLog = (...args) => device(11,...args);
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
