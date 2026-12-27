"""Gaze in the head frame. X right, Y down, Z forward. Distances in art units."""
from math import sin,cos,atan2,hypot,tanh
from cmath import exp

def smooth(t):
 t=max(0,min(t,1))
 return t*t*(3-2*t)

def camera_direction(azimuth,roll,chin):
 # Inverse pitch and roll of the head, relative to optical axis.
 x,y,z=-sin(azimuth),0,cos(azimuth)
 p=complex(x,y)*exp(-1j*roll)
 return p.real,p.imag*cos(chin)+z*sin(chin),z*cos(chin)-p.imag*sin(chin)

def target(mode,frame,azimuth,roll,chin):
 # A leads the turn. B catches the lens before the hand pushes. C tracks.
 if mode=='A':lock=1-smooth((frame-2)/4)
 elif mode=='B':lock=smooth((frame-18)/5)
 elif mode=='C':lock=1
 else:raise ValueError(mode)
 lens=camera_direction(azimuth,roll,chin)
 away=(.91,-.24,1)
 return tuple(a+(b-a)*lock for a,b in zip(away,lens))

def project(target,v,j):
 # Stylized range mapping inspired by VRMC_vrm.lookAt. Keep a small
 # vergence angle. Perspective narrows the travel of the far pupil.
 x,y,z=target
 x+=(1-2*j)*.066
 yaw=atan2(x,z)
 pitch=atan2(y,hypot(x,z))
 rx=48-(21 if j else 6)*v
 ry=47+(2 if j else -1)*v
 horizontal=rx*(.54 if yaw*(1-2*j)>0 else .49)*tanh(yaw/.67)
 vertical=ry*.46*tanh(pitch/.55)
 # Offset in head coordinates, independent of the slipping spectacle frame.
 if yaw<0:
  horizontal*=1-(.32 if j else .54)*v
  vertical-=v*(8 if j else 10)*min(1,-yaw/.65)
 return complex(horizontal,vertical+4)
