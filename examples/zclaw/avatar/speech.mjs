import {load as voice} from "/voice/package/js/tts.mjs";
import {load as ears} from "/voice/package/js/asr.mjs";

const base=self.location.origin+"/voice";
let speaker, recognizer;
self.onmessage=async({data})=>{
    try{
        if(data.samples){
            recognizer??=await ears("chibi-asr:int4",{base});
            self.postMessage({text:JSON.parse(recognizer.recognize(data.samples)).sel});
        }else{
            speaker??=await voice("chibi-tts",{base});
            const {audio,sampleRate}=speaker.speak(data.text,{voice:"mio"});
            self.postMessage({audio,sampleRate});
        }
    }catch(e){
        self.postMessage({error:"音声モデルを確認してください。"+e.message});
    }
};
