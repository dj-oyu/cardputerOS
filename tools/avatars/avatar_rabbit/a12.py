from math import sin,cos,atan2
import json
from pathlib import Path
def ease(t):
 t=max(0,min(1,t))
 return t*t*(3-2*t)
def turn(x,y,r):
 return x*cos(r)-y*sin(r),x*sin(r)+y*cos(r)
class Frame:
 def __init__(self,i,row):
  qw,qx,qy,qz=row['neck'][3:7]
  self.r=2*atan2(qy,qw)-.09
  self.chin=-140*qx
  self.slide=(3.862-row['specs'][2])*193
 def face(self,x,y,name):
  if name in ('eyes','glasses','nose','mouth','brows'):y-=self.chin
  if name=='eyes':x-=.26*self.slide;y+=.54*self.slide
  if name=='glasses':y+=self.slide
  dx,dy=turn(x-195,y-381,self.r)
  return 195+dx,381+dy
