// Additional shots for the 30-design gallery only. Concatenated by preview.mjs and gallery.mjs.
function clock(x,y,r){
    ring(x,y,r,W,N);
    for(let i=0;i<12;i++)dot(x+(r-4)*cos(i*PI/6),y+(r-4)*sin(i*PI/6),1,W);
    l(x,y,x-5,y-3,W);l(x,y,x+4,y-8,W);l(x,y,x+10*sin(t),y-10*cos(t),RD);
}
function dawn(){
    sky(0x43234e,0xff8746);
    sun(157,65-3*sin(t),16);
    hills(71,0xa44046,1);hills(87,0x3d1e3c,4);
    clock(132,42,15);
    const x=180;
    tri(x,43,x-10,93,x+10,93,N);tri(x,63,x-5,93,x+5,93,0xaf5050);
    for(let i=0;i<3;i++)box(x-5-i,58+i*10,10+2*i,2,N);
    l(x,32,x,55,N);dot(x,32,2,sin(t*4)>0?W:RD);city(96,N,Y);
}
function rail(){
    sky(0x5088ab,0xffd399);cloud(147+7*sin(t),35,W);hills(57,0x285369,2);
    box(8,84,288,19,0x382732);
    for(let x=12;x<282;x+=17)l(x,102,x+10,85,0x91624b);
    l(12,29,201,50,N);l(99,25,201,50,N);
    const x=151+3*sin(t*3);
    box(x-36,54,43,32,0x753a3e);box(x-30,49,55,33,W);
    box(x-31,71,57,6,RD);box(x-31,52,57,16,N);
    for(let j=-27;j<22;j+=17)box(x+j,54,14,12,0x487584);
    box(x-24,82,44,6,N);box(x-12,48,20,4,N);
    for(const d of [-23,17])dot(x+d,74,3,sin(t*4)>0?W:Y);
    q(x-9,47,x-23,37,x,40,2,N);l(x,40,x+5,47,N);
}
function kitchen(){
    sky(0xc85439,0xe79349);
    for(let x=14;x<290;x+=12)box(x,22,5,78,0xc76547);
    o(152,89,37,6,0x79352e);box(129,64,46,21,0x13424e);o(152,83,23,5,0x155467);
    for(const x of [121,175])box(x,65,9,5,N);
    o(152,64,25,9,W);o(152,64,21,6,0xdc7024);
    for(let i=0;i<7;i++)dot(136+5*i,64+2*sin(t*3+i),2,i%2?Y:M);
    q(164,63,170,48,179,32,4,0x66372e);
    for(let i=0;i<3;i++)q(139+i*9,53,130+i*9,43,139+i*9+4*sin(t*3+i),32,2,W);
    box(132,76,39,2,M);
}
function reef(){
    sky(0x177885,0x0b183d);
    for(let i=0;i<6;i++)tri(120+14*i,21,88+14*i,86,112+14*i,68,0x19566b);
    for(let i=0;i<8;i++)q(110+i*11,104,94+i*11,93,110+i*11+5*sin(t+i),79+i%3*6,3,0x308084);
    bubbles(152,0x71dae0);
    for(let j=0;j<2;j++){
        const x=151+9*sin(t+j*3),y=49+j*24;
        tri(x-10,y,x-26,y-8+3*sin(4*t),x-26,y+9,RD);
        o(x,y,17,10,0xf78039);o(x-6,y,3,10,W);o(x+4,y,2,9,W);dot(x+10,y-2,2,N);
    }
}
function ball(){
    sky(0x175084,0x3da277);
    for(let i=0;i<65;i++)box(100+(i*33)%105,26+(i*47)%19,4,2,i%2?W:RD);
    box(8,47,288,6,0x104254);box(8,53,288,50,0x287e50);
    tri(110,100,152,55,194,100,0xaa673c);
    l(109,95,152,57,W);l(195,95,152,57,W);
    const x=149+10*sin(t),y=59+5*cos(t);
    dot(x+2,y+3,20,N);dot(x,y,20,W);
    for(let s of [-1,1]){
        q(x+13*s,y-15,x-3*s,y,x+13*s,y+15,2,RD);
        for(let i=-2;i<=2;i++)l(x+s*(4+i*i),y+i*5-1,x+s*(9+i*i),y+i*5+1,RD);
    }
    box(146,91,12,4,W);
}
function atom(){
    sky(0x13264b,0x1c4753);stars(0x569ca2);
    for(let i=0;i<3;i++){
        const a=PI*i/3,co=cos(a),si=sin(a);
        let u=151+32*co,v=61+32*si;
        for(let j=1;j<=32;j++){
            const x=32*cos(j*tau/32),y=11*sin(j*tau/32);
            const X=151+x*co-y*si,H=61+x*si+y*co;
            l(u,v,X,H,M);u=X;v=H;
            if(j===1+Math.floor((t*8+i*11)%32))dot(u,v,3,Y);
        }
    }
    dot(150,62,8,RD);dot(155,58,6,Y);dot(146,56,5,W);
}
function testCard(){
    const bars=[W,Y,M,0x47a453,0xb253ab,RD,B,N];
    sky(0x464558,0x414354);
    for(let i=0;i<8;i++)box(70+i*21,30,21,57,bars[i]);
    for(let i=0;i<12;i++)l(88+i*11,22,88+i*11,100,0x777488);
    for(let i=0;i<7;i++)l(92,26+i*11,208,26+i*11,0x777488);
    ring(152,61,35,W,N);
    for(let i=0;i<8;i++){
        box(124+i*7,45,7,21,bars[i]);box(128+i*6,67,6,9,mix(N,W,i/7));
    }
    for(let i=0;i<19;i++)box(134+i*2,36,1,8,W);
    box(151,29,2,63,W);box(144,55,16,7,N);
    dot(152,58,2,sin(t*4)>0?RD:W);
}
function coffee(){
    sky(0x221327,0x84462d);
    for(let j=0;j<12;j++){
        const x=104+j*37%100,y=32+j*19%57;o(x,y,5,8,0x52281e);l(x-1,y-6,x+1,y+6,0xa7623e);
    }
    o(151,86,33,6,0xcd8346);ring(173,67,12,W,0x60341e);
    o(148,73,22,12,W);box(126,56,44,18,W);o(148,56,22,8,0xffc784);
    o(148,56,19,6,0x42171a);q(136,56,145,49,158,55,2,0xa86c46);
    for(let j=0;j<2;j++)q(142+j*9,46,157+j*6,37,142+j*8+4*sin(t*3),27,2,0xddae83);
    box(126,69,44,3,0x107069);
}
function fan(){
    sky(0x326ba9,0x94dad3);
    for(let j=0;j<9;j++)q(96,40+j*7,143,19+j*8,216,47+j*6,1,W);
    box(149,64,7,28,W);o(152,92,20,4,0x247d94);
    ring(152,57,29,W,0x194873);
    for(let j=0;j<4;j++){
        const a=t*4+j*PI/2,x=152+16*cos(a),y=57+16*sin(a);
        dot(x,y,9,M);tri(x-6*sin(a),y+6*cos(a),152,57,x+6*sin(a),y-6*cos(a),M);
    }
    for(let i=0;i<8;i++)l(152,57,152+27*cos(i*PI/4),57+27*sin(i*PI/4),0x8abecd);
    dot(152,57,6,W);dot(152,57,3,RD);
}
function camera(){
    sky(0x9d201f,0xff8f36);rays(148,59,0xd0472a);
    box(119,46,65,39,W);box(120,53,63,27,N);box(137,38,23,10,W);
    box(124,42,9,5,N);box(161,42,13,4,N);box(165,47,12,5,0x5086be);
    ring(149,65,22,0x60637b,N);ring(149,65,17,W,0x143563);
    ring(149,65,12,0x386887,N);dot(144,60,3,M);
    star(170,49,3+9*Math.max(0,cos(t*3))**8,W);
    box(123,59,6,4,RD);
}
function phone(){
    sky(0x73355e,0xef8b91);
    for(let j=0;j<9;j++)dot(111+j*10,31+(j%2)*60,3,Y);
    const y=44+3*sin(6*t);
    box(125,73,54,12,0xb51b32);box(131,51,42,29,RD);
    ring(152,68,16,0x972036,Y);dot(152,68,7,W);
    for(let j=0;j<10;j++)dot(152+11*cos(.63*j),68+11*sin(.63*j),2,0x7b2934);
    q(128,y,152,y-10,176,y,9,0xb51b32);o(127,y+1,8,6,RD);o(177,y+1,8,6,RD);
    for(let i=-1;i<=1;i++)l(152+i*15,32,152+i*18,26,W);
}
function pop(){
    sky(0x167eb4,0x5fdbc2);sun(129,40,9);cloud(173,74,W);
    for(let j=0;j<2;j++){
        const x=138+j*24,y=42-j*7+sin(t*3+j)*3;
        box(x-2,y+30,5,17,0xd68a49);
        dot(x,y+5,10,j?RD:Y);box(x-10,y+5,21,29,j?RD:Y);
        box(x-10,y+22,21,12,W);box(x-6,y+1,3,14,0xffe3af);
        box(x+3,y+27,4,12,W);
    }
    star(177,39,4,W);star(126,85,3,Y);
}

Object.assign(shows,{1:dawn,3:rail,5:kitchen,6:reef,8:ball,10:atom,18:testCard,21:coffee,22:fan,23:camera,28:phone,29:pop});
