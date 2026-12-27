export const keys=["calm","curious","think","puzzled","happy","laugh","smug","wink","focus","shock","worry","deadpan"];
export const tool={
    name:"set_expression",
    description:"選択中のアバターの表情を一時変更。会話の節目に一度だけ使う。質問を聞く curious、検討中 think、実装中 focus、情報不足 puzzled、失敗や心配 worry、予想外の驚き shock、確認済みの成功 happy、軽い励まし wink、笑い laugh、得意顔 smug、冗談への無表情 deadpan、通常に戻す calm。完了報告の代わりにはならない。失敗を笑わない。",
    inputSchema:{type:"object",additionalProperties:false,required:["key"],properties:{
        key:{type:"string",enum:keys,description:"表情キーを1つ指定。calm は即時解除。"},
        seconds:{type:"number",minimum:.25,maximum:60,default:5,description:"表示秒数。通常は省略。次の表情で上書き。"}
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
        if(scene.clearExpression)scene.clearExpression();
        else if(scene.setExpression)scene.setExpression(current);
    }
    function update(scene,now){
        if(until&&now>=until)reset(scene);
        return current;
    }
    function call(scene,args,now){
        validate(args);
        if(!scene.setExpression)throw Error("This skin has no expression controls");
        current=args.key;
        until=current==="calm"?0:now+1000*(args.seconds??5);
        scene.setExpression(current);
        return current;
    }
    return {reset,update,call};
}
