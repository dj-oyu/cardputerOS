// CZ television. Draw into the existing ShapoGFX stage before avatar_denjiro.
// Coordinates are LCD pixels. Keep the subject between x=120 and x=183.
const {round:R,sin,cos,PI}=Math, tau=PI*2;
const N=0x100f23,W=0xffefd1,Y=0xffc34a,RD=0xf14a3d,B=0x4387ca,M=0x65dec4;
let g,t;
function box(x,y,w,h,c){g.fillRect(R(x),R(y),R(w),R(h),c)}
function l(x,y,u,v,c){g.drawLine(R(x),R(y),R(u),R(v),c)}
function q(x,y,u,v,a,b,w,c){g.strokeQuad(x,y,u,v,a,b,w,c)}
function tri(x,y,u,v,a,b,c){g.fillTriangle(R(x),R(y),R(u),R(v),R(a),R(b),c)}
function o(x,y,w,h,c){g.fillOval(x,y,w,h,c)}
function dot(x,y,r,c){o(x,y,r,r,c)}
function star(x,y,r,c){l(x-r,y,x+r,y,c);l(x,y-r,x,y+r,c);dot(x,y,1,c)}
function ring(x,y,r,c,f){dot(x,y,r,c);dot(x,y,r-2,f)}
function mix(a,b,k){
    let c=0;
    for(let i=0;i<=16;i+=8)c|=R(((a>>i)&255)*(1-k)+((b>>i)&255)*k)<<i;
    return c;
}
function sky(a,b){
    for(let i=0;i<20;i++)box(8,22+i*4,288,4,mix(a,b,i/19));
}
function rays(x,y,c,n=14){
    for(let i=0;i<n;i++){
        const a=tau*i/n;
        tri(x,y,x+88*cos(a),y+88*sin(a),x+88*cos(a+.19),y+88*sin(a+.19),c);
    }
}
function stars(c){
    for(let i=0;i<37;i++)star(12+(i*73)%266,25+(i*i*13+i*7)%71,(i%5?0:1)+R((1+sin(t*2+i))*.45),c);
}
function hills(y,c,s){
    for(let i=0;i<11;i++){
        const x=i*28;
        tri(x-32,102,x+17,y+11*sin(3.6*i+s),x+68,102,c);
    }
}
function city(y,c,light){
    for(let i=0;i<21;i++){
        const x=9+i*14,h=y+R(7*sin(i*16.3));
        box(x,h,13,103-h,c);
        if(i%3===0)l(x+6,h,x+6,h-8,c);
        for(let j=0;j<3;j++)if((i+j)%3)box(x+2+4*j,h+4,2,3,light);
    }
}
function sea(y,c,f){
    box(8,y,288,102-y,c);
    for(let i=0;i<31;i++)box(12+(i*47+5*t)%240,y+2+(i*7)%(99-y),3+i%12,1,f);
}
function sun(x,y,r){
    for(let i=0;i<10;i++){
        const a=i*tau/10+t*.16;
        l(x+(r+3)*cos(a),y+(r+3)*sin(a),x+(r+7)*cos(a),y+(r+7)*sin(a),Y);
    }
    dot(x,y,r,Y);dot(x,y-2,r-2,0xffdf70);
}
function cloud(x,y,c){
    o(x,y,14,4,c);dot(x-5,y-3,5,c);dot(x+3,y-5,7,c);
}
function bubbles(x,c){
    for(let i=0;i<15;i++){
        const u=x+32*sin(i*7.64+t*.5),v=94-(i*13+t*8)%64;
        if(i%3)dot(u,v,1,c);else q(u-3,v,u,v-6,u+3,v,1,c);
    }
}
const islands=[172,37,7,6,178,39,5,3,166,42,4,3,165,53,4,7,162,62,5,7,156,68,6,5,146,71,7,3,135,79,4,6,144,78,5,2,125,92,2,1];
// Three-column bulbs shared by the weather board and the roadside sign.
function bulbs(bits,x,y,size,c){
    for(let i=0;i<15;i++)if(bits&(1<<(14-i)))
        box(x+i%3*size,y+Math.floor(i/3)*size,size,size,c);
}
function forecast(){
    sky(0x133a5d,0x25829a);
    for(let x=10;x<290;x+=12)l(x,22,x,100,0x285f78);
    for(let y=26;y<101;y+=12)l(9,y,292,y,0x285f78);
    for(let i=0;i<islands.length;i+=4){
        const x=islands[i],y=islands[i+1],w=islands[i+2],h=islands[i+3];
        o(x,y+2,w,h,0x103156);o(x,y,w,h,0x93c66a);
    }
    for(let i=0;i<12;i++){
        const x=114+i*7,y=75-13*sin(i*.33+t*.34);
        if(i%2)tri(x-3,y,x+3,y,x,y-4,0x84caff);else dot(x,y,2,RD);
        l(x,y,x+7,75-13*sin((i+1)*.33+t*.34),W);
    }
    box(146,27,18,14,0x9a3b37);
    bulbs(0x73e7,148,29,2,W);bulbs(0x7bef,156,29,2,W);
    sun(131,38,8);cloud(142+2*sin(t),58,W);
    l(169,72,169,92,W);q(169,92,169,98,164,93,2,W);
    o(169,82,12,7,B);o(169,81,6,6,0x8dcaff);
    for(let i=0;i<3;i++)o(161+i*8,87,4,3,0x185078);
    for(let i=0;i<4;i++)box(158+i*6,88+(i+t*5)%6,1,3,M);
}
function forest(){
    sky(0x174d56,0xc0cd75);
    for(let i=0;i<16;i++){
        const x=12+i*18;
        q(x,102,x+7,53,x-1,16,3,0x245045);
        o(x+7,29+8*sin(i),13,7,0x446b44);
    }
    q(89,104,133,75,216,71,6,0x39242c);
    const y=58+sin(t*3),a=sin(2*t),h=y-10+2*a;
    for(let i=0;i<2;i++)q(144+7*i,68,151+7*i,73,144+7*i,78,2,0xe67531);
    const u=172+7*cos(t*2),v=31+4*sin(3*t);
    o(u-3,v-2,4,2+cos(12*t),M);o(u+3,v-2,4,2+cos(12*t),M);
    l(u-4,v+3,u+3,v,N);dot(u+3,v,1,Y);
    tri(144,y,121,84,152,y+9,N);o(148,y,15,14,0x164461);
    o(152,y+4,10,10,0xff9238);dot(157,h,11,0x12607d);
    o(158,h+3,9,4,W);tri(165,h,185,h+1+6*a,165,h+5,N);
    q(148,h-5,153,h-10,163,h-6,2,M);
    if(t%4<3.75){dot(160,h-2,4,N);dot(161,h-3,1,W)}else l(157,h,163,h,N);
    o(140,y,9,6,0x22a2ae);
    for(let i=0;i<3;i++)q(145,y-4+i*3,136,y+i*3,130,y+7+i*3,2,i===0?M:0x167595);
    for(let i=0;i<6;i++)o(117+i*14,91+4*sin(i+t),7,3,0x89ae45);
}
function hosts(){
    sky(0x267579,0x51b098);
    for(let i=0;i<12;i++)dot(72+11*i,36+8*sin(i+t),6,i%2?0xff9291:Y);
    ring(151,62,32,W,0xc85561);
    for(let x=136;x<=166;x+=30){
        const man=x===136,talking=(t%4<2)===man;
        const y=55+R(sin(t*5+x)*(talking?2:1));
        o(x,y,11,man?11:14,0x3f2028);
        dot(x,y,8,0xffbea1);o(x-2,y-7,8,4,N);
        dot(x-3,y,1,N);dot(x+3,y,1,N);
        if(talking)o(x,y+4,2,1.6+sin(t*12),0x812537);
        else q(x-3,y+3,x,y+6,x+3,y+3,1,0x812537);
        o(x,77,13,12,man?0x285686:0xf37647);
        tri(x-5,65,x,74,x+5,65,W);
        if(man)box(x-1,67,3,10,RD);else dot(x+6,70,2,Y);
        const m=talking?y+7:71,u=x+(man?8:-8);
        l(u,m,u,79,N);dot(u,m,3,N);dot(u-1,m-1,1,W);dot(u,m+6,3,0xffbea1);
        if(!talking){box(x-6,72,12,8,W);box(x-4,74,8,2,B)}
    }
    box(109,82,90,20,0xcd8746);box(108,79,92,5,W);
    for(let x=112;x<190;x+=10)box(x,85,5,16,0x975032);
    box(144,85,17,13,0x176260);l(148,88,158,88,Y);l(158,88,148,95,Y);
}
function quiz(){
    sky(0x401871,0x8d1843);rays(151,64,0x60208b);
    for(let i=0;i<22;i++)dot(151+32*cos(tau*i/22),61+34*sin(tau*i/22),2,(i+R(t*4))%3?Y:W);
    ring(151,61,28,Y,0x421455);
    const beat=t%7;
    if(beat>=5){
        ring(151,61,20,W,RD);dot(151,61,13,0x421455);
        for(let i=0;i<18;i++)box(121+(i*23)%61,25+(i*17+beat*29)%70,2,4,i%2?M:Y);
        return;
    }
    for(let i=0;i<5-beat;i++)box(137+i*6,87,4,4,M);
    q(139,53,140,36,157,44,7,W);q(157,44,172,51,151,63,7,W);
    box(147,62,7,8,W);dot(151,78,4,Y);
}
// 10: a prerecorded BASIC lesson. The listing and its output are graphics;
// no interpreter or user terminal is involved. Keep it within 16 columns.
const typeBits=[
        0x7b6f,0x2c97,0x73e7,0x73cf,0x5bc9,0x79cf,0x79ef,0x7249,0x7bef,0x7bcf,
        0x2bed,0x6bae,0x7927,0x6b6e,0x79a7,0x79a4,0x796f,0x5bed,0x7497,
        0x126f,0x5bad,0x4927,0x5fed,0x5ffd,0x7b6f,0x7be4,0x7b7b,0x7bad,
        0x79cf,0x7492,0x5b6f,0x5b6a,0x5bfd,0x5aad,0x5a92,0x72a7,
        0x5a00,0x0e38,0x2922,0x4494,0x000a
];
const typeKeys='0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"=(),';
function typeLine(x,y,s,n,c,size=1){
    for(let i=0;i<n && i<s.length;i++){
        const k=typeKeys.indexOf(s[i]);
        if(k<0)continue;
        const bits=typeBits[k];
        for(let j=0;j<5;j++){
            const row=(bits>>(12-3*j))&7;
            if(!row)continue;
            const u=x+4*i*size,v=y+j*size;
            if(row===5){box(u,v,size,size,c);box(u+2*size,v,size,size,c)}
            else box(u+(row>=4?0:row>=2?size:2*size),v,(row===7?3:row===6||row===3?2:1)*size,size,c);
        }
    }
}
const lessons=[['10 PRINT "HELLO"','20 GOTO 10','RUN'],
    ['10 FOR R=2 TO 8','20 CIRCLE(9,9),R','30 NEXT R','RUN']];
const chalk=[M,Y,0xff9f87,W];
function basic(){
    const tick=Math.floor(t*8)%192,lesson=tick>=96?1:0,p=tick%96;
    const lines=lessons[lesson],blue=0x4844a1;
    sky(0x172254,0x28173d);
    for(let x=10;x<294;x+=8)l(x,23,x,100,0x2c3060);
    for(let y=26;y<101;y+=8)l(9,y,294,y,0x2c3060);
    box(115,24,75,76,blue);
    box(117,39,71,59,N);
    typeLine(121,27,"BASIC",5,W,2);
    box(162,27,18,10,Y);typeLine(165,29,"101",3,N);
    // The opening holds the completed listing, also used with motion off.
    let left=p<6?64:p-6;
    for(let i=0;i<lines.length;i++){
        const s=lines[i],y=42+i*7;
        if(left<0)break;
        typeLine(119,y,s,left,i===lines.length-1?W:chalk[i]);
        if(left<=s.length && p%6<4)box(119+left*4,y,3,5,W);
        left-=s.length+1;
    }
    box(117,70,71,2,blue);
    const run=p<6?35:left;
    if(run<0){
        typeLine(121,80,"READY",5,0xabbbea);
        box(121,90,Math.min(58,p),2,M);
    }else if(!lesson){
        for(let i=0;i<3 && i<=run/3;i++)
            typeLine(122,74+i*8,"HELLO",5,chalk[(i+Math.floor(run/3))%4]);
        typeLine(153,81,"RUN",3,W,2);
    }else{
        const radius=2+Math.min(6,Math.floor(run/4));
        for(let r=radius;r>=2;r--)dot(136,85,r, r%2?M:blue);
        dot(136,85,1,N);
        typeLine(153,81,"R="+radius,3,Y,2);
    }
}
function hero(){
    sky(0x492761,0xf27d51);dot(173,75,16,Y);city(91,N,0xe28d65);
    const y=54+4*sin(3*t);
    for(let i=0;i<8;i++){
        const x=202-(i*17+t*38)%100,v=29+i*8;
        l(x,v,x-13,v+5,i%2?0xee9a79:0xad546f);
    }
    const flap=6*sin(t*6);
    q(151,y,128,y+flap-6,106,y+15-flap,12,RD);
    q(150,y+3,126,y+flap+3,114,y+22-flap,6,0xb2213b);
    tri(130,y+17,106+5*sin(t*12),y+32,131,y+24,Y);
    q(125,y+22,147,y+11,151,y,8,N);dot(128,y+20,5,W);
    o(146,y+8,11,9,B);q(151,y+8,162,y+6,178,y-6,6,W);dot(179,y-7,6,Y);
    dot(155,y-4,14,N);dot(155,y-5,12,0x359dc9);o(159,y-3,9,8,W);
    box(157,y-7,3,7,N);box(164,y-7,2,7,N);dot(144,y-3,4,Y);
    q(146,y-11,152,y-17,160,y-13,2,M);star(145,y+10,4,Y);
    l(152,y-15,149,y-22,W);dot(149,y-22,2,RD);
}
function rally(){
    sky(0x4c237f,0xfd5760);dot(154,49,21,0xffb462);
    for(let y=46;y<70;y+=4)box(130,y,48,2,0xcd415b);
    hills(66,0x2c184b,2);
    city(65,0x30193d,0xfd956c);
    tri(63,103,153,63,246,103,0x181731);
    for(let i=0;i<5;i++){
        const p=(i+t*1.7)%5,d=1.52*p*p;
        if(i%2)for(let side=-1;side<=1;side+=2){
            const u=153+side*(9+d*2.5);
            box(u,60,2,d+4,N);box(u-1,58,4,4,M);
        }
        for(let s=-1;s<=1;s+=2)l(153+s*d*1.6,64+d,153+s*(d+4)*1.6,68+d,M);
    }
    const x=151+4*sin(t*2);
    for(let s=-1;s<=1;s+=2){
        box(x+s*19-4,85,8,9,N);
        tri(x+s*17,84,x+s*36,101,x+s*7,101,0xb87760);
    }
    tri(x-29,83,x-16,70,x+18,70,RD);box(x-15,70,31,10,RD);
    box(x-13,72,25,7,N);
    const u=x-12+(t*15)%17;
    tri(u,78,u+4,72,u+8,72,0x839ed9);
    box(x-27,79,54,11,0xd62a51);
    box(x-26,83,52,4,N);box(x-23,83,12,3,Y);box(x+11,83,12,3,Y);
    box(x-5,86,10,3,W);star(x+17,84,3+2*sin(5*t),W);
}
function port(){
    sky(0x187eac,0x91d8ce);cloud(158+6*cos(t),36,W);
    hills(76,0x255272,3);sea(76,0x156080,M);
    box(175,49,6,25,W);box(175,58,6,5,RD);box(173,46,10,4,N);
    tri(178,48,178+56*sin(t),40,178+56*sin(t),52,0xfce0a1);
    dot(178,48,2,Y);
    for(let i=0;i<3;i++){
        const u=120+i*9+5*sin(t),v=33+i*3;
        q(u-5,v+3*sin(t*5+i),u,v-3,u+5,v+3*sin(t*5+i),1,N);
    }
    const y=77+2*sin(t*2),wind=3*sin(t*3);
    l(149,y,149,y-43,N);
    tri(147,y-41,124,y-5,147,y-5,0xffdd97);
    tri(152,y-36,176,y-6,152,y-6,W);
    q(152,y-36,167+wind,y-24,175,y-7,3,W);
    q(147,y-40,143+wind,y-18,147,y-6,2,0xe29c54);
    tri(150,y-44,164,y-42+wind,150,y-38,RD);
    box(122,y-2,57,4,RD);tri(122,y,174,y,158,y+10,N);
    for(let i=0;i<5;i++)l(142+i+3*sin(t*3+i),y+10+i*2,161-i+3*sin(t*3+i),y+10+i*2,Y);
}
const land=[124,252,451,391,7,14,12,0,6,31,28,112,992,192,0,60];
function news(){
    sky(0x0f174c,0x134793);
    for(let i=0;i<48;i++)box(112+i*2,95-i*13%23,1,25,0x2077be);
    ring(147,54,27,M,0x164284);
    for(let i=-2;i<=2;i++){
        const d=i*10,w=Math.sqrt(25*25-d*d);
        l(147-w,54+d,147+w,54+d,0x64b7d4);
        const k=50*sin(t*.55+i*PI/5);
        q(147,29,147+k,54,147,79,1,0x98cfe8);
    }
    // Project a coarse land mask onto the visible hemisphere.
    for(let i=0;i<land.length;i++){
        const a=i*PI/8+t*.55;
        if(cos(a)<=0)continue;
        for(let j=-5;j<=5;j++)if(land[i]&(1<<(j+5)))
            o(147+sin(a)*Math.sqrt(484-16*j*j),54+4*j,1+3*cos(a),2.5,0x80c99e);
    }
    box(154,65,33,24,N);
    for(let i=0;i<5;i++)box(157,68+i*4,27,1,0x355285);
    for(let i=0;i<7;i++)l(157+i*4,85-i*2+(i%2)*3,161+i*4,83-i*2+((i+1)%2)*3,Y);
    const k=Math.floor(t*3)%7;star(157+k*4,85-k*2+(k%2)*3,3,W);box(94,90,140,4,0xa62f53);
    for(let i=0;i<9;i++)box(114+(i*11+100-(t*5)%100)%100,96,7,2,M);
}
function orbit(){
    sky(0x0b0c25,0x442960);stars(0x90d4e7);
    q(114,80,155,61,189,39,6,0x9f6963);
    const u=151+33*sin(t),v=59-14*sin(t)+12*cos(t);
    if(cos(t)<0)dot(u,v,5,M);
    dot(151,59,24,0x953862);dot(148,57,21,0xf69560);
    for(let i=-2;i<=2;i++){
        const w=18-i*i;
        q(149-w,60+i*6,151,60+i*6,149+w,50+i*6,i%2?2:3,i%2?Y:0xcd664b);
    }
    o(148+9*sin(t*.6),54-2*sin(t*.6),5,2,RD);
    q(114,80,163,77,189,39,5,0xffdeb3);
    q(114,84,163,81,191,42,1,Y);
    if(cos(t)>=0){dot(u,v,6,N);dot(u-1,v-1,5,M);dot(u-2,v-3,2,W)}
}
function noir(){
    sky(0x0a101e,0x565969);
    city(63,0x212534,0xcac0a4);tri(133,35,119,85,200,85,0x807f84);sea(85,0x1e2130,0x777681);
    for(let j=5;j>0;j--)dot(133,38,j*4,mix(0xf2ebdb,0x212534,j/5));
    box(132,42,2,48,N);box(129,86,8,5,N);box(128,32,10,12,N);box(129,33,8,9,W);
    tri(126,33,133,27,140,33,N);
    for(let i=0;i<6;i++){
        const u=133+3*sin(i+t*3);
        l(u-3-i,90+i*2,u+3+i,90+i*2,i%2?0x918676:W);
    }
    const x=158+2*sin(t*2);
    for(let i=-2;i<=2;i++)o(x+i*7,54,4,2,N);
    q(x-19,55,x,30,x+19,55,3,N);tri(x-19,55,x,43,x+19,55,N);
    q(x-17,52,x,31,x+16,52,1,0xcbb88d);
    q(x-7,53,x,34,x+8,53,1,0x646172);
    l(x+5,53,x+5,76,N);dot(x,60,5,N);o(x,72,7,10,N);
    tri(x,62,x-10,82,x+10,82,N);box(x-5,78,3,14,N);box(x+2,78,3,14,N);
    for(let i=0;i<4;i++){
        const u=145+12*i,r=(i+t*4)%5;
        q(u-r,91+i*2,u,91+i*2+r,u+r,91+i*2,1,0x9b9dab);
    }
    for(let i=0;i<39;i++){
        const u=108+i*23%83,v=24+(i*17+t*31)%69;l(u,v,u-2,v+5,0xa0a3b0);
    }
}
function record(){
    sky(0x491441,0xbb4552);
    for(let x=99;x<206;x+=5)box(x,41+13*sin(x+t*3),3,60,0xff9963);
    for(let i=0;i<6;i++)dot(148,62,32-3*i,i%2?0x211b33:N);
    for(let i=0;i<2;i++){
        const a=PI*i+.45+.26*sin(3*t);
        tri(148,62,148+31*cos(a),62+31*sin(a),148+31*cos(a+.36),62+31*sin(a+.36),0x524159);
        for(let j=18;j<31;j+=4)l(148+j*cos(a),62+j*sin(a),148+j*cos(a+.36),62+j*sin(a+.36),0xbba5a5);
    }
    dot(148,62,12,RD);dot(148,62,3,W);
    dot(148+8*cos(t*3),62+8*sin(t*3),2,Y);
    const x=166+2*cos(t*.7);
    dot(182,36,6,0xad9b9d);dot(182,36,3,N);
    q(182,36,180,60,x,73,3,W);box(x-3,70,6,8,Y);dot(x,75,1,N);
}
function soda(){
    sky(0x083940,0x40934a);rays(146,44,0x91b84e);bubbles(151,W);
    box(128,53,25,39,0x064332);o(140,53,12,10,0x064332);
    box(135,29,11,23,0x064332);box(133,28,15,5,Y);
    box(131,54,3,34,M);box(137,35,2,11,W);
    o(140,69,12,13,0x90d545);o(140,69,10,11,0x157036);
    q(132,73,138,56,141,71,2,W);l(141,71,148,62,W);
    tri(157,61,181,61,169,84,W);tri(160,63,178,63,169,80,0x36b956);
    box(168,76,2,14,W);box(161,89,16,2,W);l(172,67,179,41,RD);
    for(let i=0;i<5;i++){
        const d=(i*3+7*t)%13;
        dot(169+(16-d)*.37*sin(i*11),64+d,1,W);
    }
    q(161,61,167,65,179,61,2,M);
    q(171,51,169,42,162,40,1,N);
    for(let i=0;i<4;i++)dot(147,49+(i*11+t*3)%33,1,W);
    dot(167,57,7,W);dot(171,51,3,RD);star(149,42,3+2*sin(4*t),W);
}
function flan(){
    sky(0xbe4254,0xfc9563);
    for(let i=0;i<27;i++)dot(85+i*13%128,29+i*29%65,2,0xffbb81);
    o(151,83,35,10,0xbb4533);o(151,79,35,10,W);
    const p=t%3,a=sin(11*p)*Math.exp(-1.4*p),x=151+6*a,y=51-5*a;
    o(151,80,30,6,0xb85325);
    o(151,77,26,8,Y);box(x-19,y,38,78-y,Y);
    tri(125,77,x-19,y,144,77,Y);tri(158,77,x+19,y,177,77,Y);
    q(x+16,y+3,x+20,67,171,77,6,0xe89735);
    o(x,y,20,7,0x8e311f);
    const drip=9+3*sin(t*2);
    box(x+6,y+2,4,drip,0x8e311f);dot(x+8,y+2+drip,2,0x8e311f);
    o(x-2,y-6,11,5,W);dot(x,y-13,6,RD);dot(x-2,y-15,2,W);
    q(x,y-17,x+4,y-26,x+10,y-25,2,0x39563b);
    q(x-14,y+7,134,68,133,74,3,W);star(179,46,4+2*sin(t*4),W);
}
function shoe(){
    sky(0x24255d,0x3359a3);
    for(let i=0;i<18;i++)l(96+(t*30+i*17)%59,28+i*4,184,26+i*4,i%2?M:0x1d3877);
    const lift=Math.max(0,sin(4*t)),y=68-15*lift;
    o(151,88,32-12*lift,3-lift,N);
    for(let i=0;i<7;i++)box(123+i*8,y+16,5,3,N);
    if(lift===0)for(let i=0;i<4;i++)l(120,85,110+i*3,74+i,Y);
    tri(120,y+6,126,y-22,179,y+6,RD);box(121,y,61,11,RD);
    box(120,y+9,63,6,W);o(174,y+6,10,6,RD);box(120,y+15,60,2,N);
    tri(127,y+1,135,y-10,145,y+1,W);tri(136,y+2,151,y-6,163,y+2,Y);
    for(let i=0;i<4;i++)l(141+i*5,y-16+i*3,138+i*5,y-11+i*3,W);
    o(132,y-16,8,4,N);q(122,y+8,155,y+18,183,y+8,3,W);
    for(let i=0;i<3;i++)box(162+i*4,y+3,2,2,N);
}
function tape(){
    sky(0x1a1042,0x952669);
    for(let i=0;i<12;i++)l(89+i*12,99,136+i*3,29,0x794ea9);
    box(119,40,65,45,N);box(121,43,61,30,0xffbe62);box(121,47,61,4,RD);
    box(121,52,61,3,0xdd457e);box(126,56,51,14,N);
    for(let x=134;x<=169;x+=35){
        ring(x,63,6,W,N);
        for(let i=0;i<3;i++)l(x,63,x+4*cos(t*4+i*2.1),63+4*sin(t*4+i*2.1),W);
    }
    box(143,58,17,10,0x907995);
    const w=R(4+3*sin(t*.5));
    box(143,58,w,10,0x362435);box(152+w,58,8-w,10,0x362435);
    for(let i=0;i<4;i++)dot(122+i%2*59,43+(i>>1)*39,1,W);
    box(132,76,39,7,0x383451);dot(137,79,2,N);dot(166,79,2,N);
    for(let i=0;i<12;i++){
        const h=2+R(2*sin(i+t*4));
        for(let j=0;j<=h;j++)box(121+i*5,98-j*3,4,2,j>2?Y:M);
    }
}
function noodles(){
    sky(0x9a142a,0xd85729);rays(153,73,0xf6992d);
    const y=37+8*sin(t*2);
    for(let j=0;j<2;j++){
        const x=131+j*38;
        q(x,55,x+8*sin(t*3+j),43,x,36,2,0xffd99b);
    }
    for(let j=0;j<6;j++){
        const x=141+j*3,d=4*sin(t*4+j),m=(60+y)/2;
        q(x,y,x+d,y+4,x,m,2,Y);q(x,m,x-d,m+6,x+3,62,2,Y);
    }
    dot(161,y+4+(54-y)*(t%1),1,W);
    for(let j=0;j<2;j++)l(133,y+3*j,187,y-7+j*4,N);
    box(131,59,43,15,W);box(134,74,37,11,W);box(136,84,33,7,W);
    o(152,60,22,5,W);o(152,60,18,3,0xa8321d);box(133,68,39,13,RD);
    o(164,59,7,4,W);dot(164,58,3,Y);
    for(let j=0;j<5;j++)box(137+j*4,58+j%2*2,3,2,0x538943);
    for(let j=0;j<4;j++)q(136+j*8,77,140+j*8,70,144+j*8,75,2,Y);
}
function laundry(){
    sky(0x246ba9,0x52cbb3);bubbles(152,W);
    q(118,44,149,26,185,44,2,N);
    const x=151+2*sin(t*3);
    tri(144,40,119,54,133,64,W);tri(158,40,184,54,171,64,W);
    box(134,41,35,26,W);box(x-17,63,35,20,W);
    o(151,41,8,6,0x2663a2);
    for(let i=-1;i<=1;i+=2){
        box(149+i*11,34,4,11,Y);
        q(151+i*14,55,151+i*10,68,x+i*13,81,3,0xbde6ed);
    }
    q(x-16,81,x,86+2*sin(t*4),x+16,81,3,W);
    const phase=t%4,r=Math.max(0,6-4*phase);
    if(r>0){dot(x,62,r,0xc6a67a);dot(x+4,58,r*.5,0xc6a67a)}
    star(x-16+phase*8,62+6*sin(phase*2),7,0xffb429);
    star(132,48,4+sin(t*4)*3,Y);star(173,76,4,W);
    q(116,90,155,76,186,93,5,M);
}
const glyphs=[0x5fed,0x7b6f,0x7492,0x79e7,0x4927];
function motel(){
    sky(0x130f30,0x512358);stars(0x9071b8);city(88,N,0xe24c8f);
    dot(135,44,15,Y);dot(141,40,14,0x241335);
    const p=t%5;
    if(p<2.5){
        const u=183-27*p,v=26+9*p;
        l(u,v,u+22,v-7,0xd05893);l(u,v,u+10,v-3,W);star(u,v,3,Y);
    }
    box(164,47,3,53,M);box(115,50,73,28,N);
    const light=sin(t*4)<-.55?0x933360:0xff699d;
    box(115,50,73,2,light);box(115,76,73,2,light);
    for(let j=0;j<5;j++)bulbs(glyphs[j],122+j*12,57,3,light);
    for(let i=0;i<12;i++)dot(119+i*6,53,1,(i+R(t*6))%3?0x954270:W);
    const x=100+(t*41)%105;
    box(x-20,96,25,1,RD);box(x,94,6,2,Y);
    l(119,83,153,83,M);tri(151,79,161,83,151,87,M);
}
// Keep IDs stable across the selection sheet, the schedule and replays.
const shows={
    2:forecast,4:forest,7:hosts,9:quiz,10:basic,11:hero,12:rally,13:port,14:news,
    15:orbit,16:noir,17:record,19:soda,20:flan,24:shoe,25:tape,26:noodles,27:laundry,30:motel
};
const ads=[19,20,24,25,26,27,30];
// Local minute of day, programme ID. The last programme crosses midnight.
const slots=[30,16,120,17,300,2,510,4,720,7,870,9,960,10,1020,11,1080,12,1170,13,1260,14,1350,15];
export function tune(seconds,moving){
    if(moving&&seconds%300>=285)return ads[Math.floor(seconds/300)%ads.length];
    const minute=Math.floor(seconds/60);
    for(let i=slots.length-2;i>=0;i-=2)if(minute>=slots[i])return slots[i+1];
    return slots[slots.length-1];
}

// avatar_denjiro reserves stage rows 22..100. Scanline indices live in row zero.
let current=0,frame=-1;
export function broadcast(ctx,stage,id,seconds){
    const tick=Math.floor(seconds*8);
    if(id!==current||g!==stage||tick!==frame){
        g=stage;t=tick/8;
        shows[id]();
        current=id;frame=tick;
    }
    ctx.drawKeyed(stage,9,22,9,22,86,79,24);
    for(let j=0;j<6;j++)ctx.drawKeyed(stage,95+4*j,22,91+4*j,22,4,79,34+j*15);
    ctx.drawKeyed(stage,119,22,115,22,176,79,119);
}
