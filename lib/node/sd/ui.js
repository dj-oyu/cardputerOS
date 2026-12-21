// Installed only in a foreground GUI session. Callbacks stay in this realm.
(publish => {
    const tags = new Map();
    const Fragment = ({children}) => children;
    const createElement = (component, props, ...children) => {
        const args = {...props};
        if (children.length) args.children = children.length === 1 ? children[0] : children;
        if (tags.has(component)) return {kind:tags.get(component), props:args};
        return component(args);
    };
    let root, handlers = [], rendering = false;
    function redraw() {
        if (rendering) throw Error("Recursive redraw");
        if (!root) return;
        rendering = true;
        try {
            const actions = [];
            let count = 0;
            function visit(child, parent, depth) {
                if (depth > 16) throw RangeError("UI nesting exceeds 16");
                if (child == null || typeof child === "boolean") return;
                if (Array.isArray(child)) {
                    for (const c of child) visit(c,parent,depth+1);
                    return;
                }
                const {kind = 2, props = {children:child}} = child;
                const i = count++;
                const label = kind < 2 ? "" : [props.children].flat().join("");
                const enabled = kind === 3 && !props.disabled;
                if (enabled && typeof props.onPress !== "function") throw TypeError("Missing onPress");
                actions[i] = enabled ? props.onPress : null;
                publish(i, parent, kind, props.padding ?? 0, props.gap ?? 0,
                        props.size ?? 16, props.color ?? 0xe9f0fa, label, enabled);
                if (kind < 2) visit(props.children, i, depth+1);
            }
            visit(root(), -1, 0);
            publish(count);
            handlers = actions;
        } finally { rendering = false; }
    }
    for (const [index,name] of ["Column","Row","Text","Button"].entries()) {
        const component = props => createElement(component,props);
        tags.set(component,index);
        globalThis[name] = component;
    }
    Object.assign(globalThis,{UI:{createElement,Fragment},redraw});
    return (index, app) => {
        if (index < 0) {
            if (typeof app !== "function") return false;
            root = app;
            redraw();
        } else handlers[index]?.();
        return true;
    };
})
