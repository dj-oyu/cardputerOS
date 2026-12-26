import json, math
from pathlib import Path
from math import sin,cos,pi,atan2
ink=0x0825bd
white=0xfffefa
paper=0xe2f6ff
red=0xff535b
root=Path('pieces')

parts=[]
def part(name,x,y,bone='fixed'):
 global layer
 layer=dict(name=name,pivot=[x,y],bone=bone,paths=[])
 parts.append(layer)
def send(fill,stroke,width,points,closed=True):
 x,y=layer['pivot']
 paths=[[v-(x if i%2==0 else y) for i,v in enumerate(p)] for p in points]
 layer['paths'].append([fill,stroke,width,paths,closed])
def line(w,*points):send(-1,ink,w,points,False)
def body(*points):send(white,ink,14,points)
def flat(color,*points):send(color,-1,0,points)
def oval(x,y,r,h,color):
 flat(color,*[(x+r*cos(i*pi/12),y+h*sin(i*pi/12)) for i in range(24)])
def cap(a,b,r,t,col):
 x,y=a;u,v=b;l=math.hypot(u-x,v-y)
 nx=(v-y)/l;ny=(x-u)/l
 oval(x,y,r,r,col);oval(u,v,t,t,col)
 flat(col,(x-r*nx,y-r*ny),(u-t*nx,v-t*ny),(u+t*nx,v+t*ny),(x+r*nx,y+r*ny))
def pen_shape(sx):
 flat(white,(-5*sx,-28),(6*sx,-27),(2*sx,11),(-9*sx,10))
 flat(red,(-5*sx,-28),(-3*sx,-41),(8*sx,-40),(6*sx,-27))

def pocket_shape(sx):
 send(ink,white,4,[(x*sx,y) for x,y in
                   [(-23,-2),(23,2),(19,38),(-3,48),(-26,35)]])

def belt_shape(v):
 send(-1,white,4,[(-93+33*v,1-15*v),(-11+43*v,15-2*v,101-16*v,-10+3*v)],False)

def buckle_shape(v):
 oval(0,0,15-3*v,15,ink)
 oval(0,0,10-2*v,10,red)

def sleeve_shape(band):
 flat(ink,(-19,-29),(band.reach,-27),(band.reach,27),(-19,29))

def piping_shape(band):
 send(-1,white,4,band.rim(-10,5,.55),False)

def upper_arm_shape(band):
 flat(white,*band.rim(0,9,.55),(band.reach,20),(band.reach,-20))

def make():
 root.mkdir(exist_ok=True)
 part('neck',192,422)
 body((154,364),(225,364),(232,478),(151,478))
 part('waist',204,666)
 flat(ink,(91,767),(92,686,119,636),(283,630),(321,671,330,767))
 part('chest',203,646,'chest')
 flat(ink,(103,494),(111,433,194,420),(282,427,296,485),(282,550,307,655),(215,682,106,665),(125,557,103,494))
 for x,y in [(207,553),(209,598),(214,642)]:oval(x,y,6,6,white)
 part('shirt-front',196,452,'bib')
 flat(white,(150,441),(236,438),(204,535))
 oval(196,478,4.4,4.4,ink)
 part('stand',196,425,'stand')
 flat(white,(166,407),(222,407),(222,439),(196,473),(166,439))
 part('collar-right',186,418,'collar0')
 body((137,414),(158,429,193,430),(192,447),(163,480),(157,486,151,477),(132,457,129,433))
 part('collar-left',206,418,'collar1')
 body((199,430),(228,429,252,412),(262,429),(259,455,238,478),(234,483,228,478),(200,448))
 part('ear-right',98,225)
 body((83,247),(36,187,61,110),(86,34,126,-23),(135,-36,148,-26),(205,23),(213,31,202,37),(164,56),(151,62,151,44),(151,29),(147,85,133,136),(122,174,132,207))
 line(6,(151,54),(153,36,150,19))
 part('head',195,294)
 body((79,229),(139,162,236,190),(315,207,335,280),(352,354,270,384),(190,414,100,379),(32,349,38,295),(42,253,79,229))
 flat(white,(77,240),(65,213),(118,177),(126,202),(111,217))
 part('eyes',196,287)
 for x,y in [(139,294),(253,278)]:oval(x+25,y-16,12.2,15,ink)


 part('glasses',196,287)
 line(7,(56,301),(81,297));line(7,(185,289),(205,286))
 for x,y in [(139,294),(253,278)]:
  for i in range(48):
   t=i*pi/24
   flat(ink,*[(x+r*cos(u),y+(r-1)*sin(u)) for r,u in [(56,t),(56,t+pi/24+.044),(48,t+pi/24),(48,t)]])
 part('nose',204,319);oval(204,319,8.3,7,red)
 part('mouth',208,360);oval(208,360,5.7,9.8,ink)
 part('ear-left',234,176)
 flat(ink,(239,193),(267,158),(321,267),(308,265),(278,205,239,193))
 body((203,185),(232,120,279,124),(316,127,364,180),(412,232,429,298),(441,356,417,372),(398,386,364,353),(335,324,305,258),(285,211,264,169),(254,182,249,190))
 flat(white,(198,194),(221,165),(252,166),(237,204),(205,202))
 part('brows',196,208)
 line(5.8,(101,223),(112,205,134,206))
 line(5.8,(201,206),(214,194,228,204))
 for p in parts:
  (root/(p['name']+'.json')).write_text(json.dumps(p))
 (root/'order.json').write_text(json.dumps([p['name'] for p in parts]))
if __name__=='__main__':make()
