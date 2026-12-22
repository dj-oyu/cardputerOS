import {run as pipeline, finished as observe} from "node:stream";
function finished(stream,options) {
    return new Promise((resolve,reject)=>{
        observe(stream,options,err=>err ? reject(err) : resolve());
    });
}
export {pipeline,finished};
export default {pipeline,finished};
