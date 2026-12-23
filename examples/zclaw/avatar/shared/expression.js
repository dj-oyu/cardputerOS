export const keys=["calm","curious","think","puzzled","happy","laugh","smug","wink","focus","shock","worry","deadpan"];
export const tool={
    name:"set_expression",
    description:"Set Sora's expression (B1). calm resets, curious listens, think considers, puzzled is confused, happy smiles, laugh closes both eyes, smug grins, wink closes one eye, focus concentrates, shock is surprised, worry is concerned, deadpan is unimpressed. Defaults to 5 seconds.",
    inputSchema:{type:"object",additionalProperties:false,required:["key"],properties:{
        key:{type:"string",enum:keys},seconds:{type:"number",minimum:.25,maximum:60}
    }}
};
export function validate(args){
    if(!args||!keys.includes(args.key)||
        Object.keys(args).some(k=>k!=="key"&&k!=="seconds")||
        (args.seconds!==undefined&&(!Number.isFinite(args.seconds)||args.seconds<.25||args.seconds>60)))
        throw Error("Invalid expression or duration");
}
export function createExpressionControl(){
    let current="calm",until=0;
    function reset(scene){
        current="calm";until=0;
        if(scene.setExpression)scene.setExpression(current);
    }
    function update(scene,now){
        if(until&&now>=until)reset(scene);
        return current;
    }
    function call(scene,args,now){
        validate(args);
        if(!scene.setExpression)throw Error("Select Sora (B1) first");
        current=args.key;
        until=current==="calm"?0:now+1000*(args.seconds??5);
        scene.setExpression(current);
        return current;
    }
    return {reset,update,call};
}
