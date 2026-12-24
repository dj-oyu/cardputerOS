import {readFileSync,mkdirSync,writeFileSync} from 'node:fs';
const file=path=>new URL(path,import.meta.url);
const read=name=>readFileSync(file(name),'utf8');
const png=name=>'data:image/png;base64,'+readFileSync(file(name),'base64');
const out=file('../../../build/themes/');
mkdirSync(out,{recursive:true});
const images={atlas:png('../avatar/art/Sora-parts.png'),rail:png('railway.png'),village:png('village.png')};
const js=read('designs.js')+'\n'+read('viewer.js');
const pages=['index','01-orbit','02-comic','03-times','04-platinum','05-word','06-coast','07-pcb','08-village','09-grid','10-dj','11-poster'];
for(const [n,name] of pages.entries()){
 const assets={};
 if([0,2,4,8,9].includes(n))assets.atlas=images.atlas;
 if(!n||n===6)assets.rail=images.rail;
 if(!n||n===8)assets.village=images.village;
 const bundle='const only='+(n-1)+',assets='+JSON.stringify(assets)+';\n'+js;
 writeFileSync(new URL(name+'.html',out),read('template.html').replace('/*BUNDLE*/',()=>bundle));
}
