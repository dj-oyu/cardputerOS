// Shared JSX primitives. No display or drawing context is needed.
(() => {
    const tags = new Map();
    const Fragment = ({children}) => children;
    const createElement = (component, props, ...children) => {
        const args = {...props};
        if (children.length) args.children = children.length === 1 ? children[0] : children;
        if (tags.has(component)) return {kind:tags.get(component), props:args};
        return component(args);
    };
    for (const [index,name] of ["Column","Row","Text","Button","Canvas","Stack","EditField","Adjust"].entries()) {
        const component = props => createElement(component,props);
        tags.set(component,index);
        globalThis[name] = component;
    }
    function Confirm({label,onAnswer,onPage}) {
        return createElement(globalThis.Button,{options:1,onPress:key=>{
            if (key===121 || key===110) onAnswer(key===121);
            else if (key===1 || key===2) onPage?.(key===1 ? -1 : 1);
        }},label);
    }
    globalThis.UI={createElement,Fragment,Confirm};
    return createElement;
})
