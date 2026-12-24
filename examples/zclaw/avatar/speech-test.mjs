// Run under QEMU user mode from the repository root. No microphone access.
import {load as voice} from "../../../build/voice/package/js/tts.mjs";
import {load as ears} from "../../../build/voice/package/js/asr.mjs";
import {writeFileSync} from "node:fs";
import {pathToFileURL} from "node:url";
const base=pathToFileURL("build/voice").href;
const speaker=await voice("chibi-tts",{base});
function say(text, name, voice){
    const {audio,sampleRate}=speaker.speak(text,{voice});
    const pcm=Int16Array.from(audio,v=>Math.round(32767*v));
    writeFileSync("build/voice/"+name+".pcm",pcm);
    console.log(text,sampleRate,pcm.length);
    return Int16Array.from({length:Math.floor(pcm.length*16000/sampleRate)},(_,i)=>{
        const x=i*sampleRate/16000,j=Math.floor(x);
        return pcm[j]+(pcm[j+1]-pcm[j])*(x-j);
    });
}
const samples=say("こんにちは。","input","yamato");
const asr=await ears("chibi-asr:int4",{base});
const result=JSON.parse(asr.recognize(samples));
console.log("ASR",result.sel,result.kana);
writeFileSync("build/voice/transcript.txt",result.sel);
if(!result.sel) throw Error("empty result");
say(process.argv[2] || "こんにちは。今日は何を作りましょうか。","reply","mio");
