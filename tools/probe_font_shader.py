"""Render the production font shaders on a real Windows OpenGL context.

Uses a hidden window and an RGBA framebuffer; does not interact with the desktop.
This is a developer probe, separate from CPU unit tests and in-game acceptance.
"""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
import math
from pathlib import Path
import re
import struct
from PIL import Image, ImageDraw
from packages.packager.font_converter.format_profiles.sfhsdf01 import _records
from packages.packager.font_converter.ktx import decode_distance_atlas


def native_glyph_quad(header, glyph, x, baseline, point_size):
    """Replay AP_Font_Run's actual ceil-to-texel and four-texel quad expansion."""
    scale = point_size/header[7]
    uv = header[9]
    f32 = lambda value: struct.unpack('<f',struct.pack('<f',value))[0]
    width = math.ceil(f32((glyph[4]-glyph[2])*uv))+8
    height = math.ceil(f32((glyph[5]-glyph[3])*uv))+8
    left = x+(glyph[2]-4/uv)*scale
    top = baseline+(glyph[3]-4/uv)*scale
    side = header[8]
    return ((left,top,left+width/uv*scale,top+height/uv*scale),
            ((glyph[6]-4)/side,(glyph[7]-4)/side,
             (glyph[6]-4+width)/side,(glyph[7]-4+height)/side))


class PixelFormat(c.Structure):
    _fields_=[('size',w.WORD),('version',w.WORD),('flags',w.DWORD),
        *[(n,c.c_ubyte) for n in ('type','color','red','redShift','green','greenShift','blue',
            'blueShift','alpha','alphaShift','accum','accumRed','accumGreen','accumBlue',
            'accumAlpha','depth','stencil','aux','layer','reserved')],
        ('layerMask',w.DWORD),('visibleMask',w.DWORD),('damageMask',w.DWORD)]


class GL:
    def __init__(self,width,height):
        self.width,self.height=width,height
        self.user,self.gdi,self.lib=c.WinDLL('user32'),c.WinDLL('gdi32'),c.WinDLL('opengl32')
        self.user.CreateWindowExW.restype=w.HWND
        self.user.CreateWindowExW.argtypes=[w.DWORD,w.LPCWSTR,w.LPCWSTR,w.DWORD,c.c_int,c.c_int,c.c_int,c.c_int,w.HWND,w.HMENU,w.HINSTANCE,w.LPVOID]
        self.user.GetDC.restype=w.HDC; self.user.GetDC.argtypes=[w.HWND]
        self.window=self.user.CreateWindowExW(0,'STATIC','SFH offscreen font probe',0,0,0,32,32,None,None,None,None)
        self.dc=self.user.GetDC(self.window)
        pfd=PixelFormat(); pfd.size=c.sizeof(pfd); pfd.version=1
        pfd.flags=4|32; pfd.color=32; pfd.alpha=8
        self.gdi.ChoosePixelFormat.argtypes=[w.HDC,c.POINTER(PixelFormat)]
        self.gdi.SetPixelFormat.argtypes=[w.HDC,c.c_int,c.POINTER(PixelFormat)]
        selected=self.gdi.ChoosePixelFormat(self.dc,c.byref(pfd))
        if not selected or not self.gdi.SetPixelFormat(self.dc,selected,c.byref(pfd)):
            raise RuntimeError('no OpenGL pixel format')
        self.lib.wglCreateContext.restype=w.HANDLE; self.lib.wglCreateContext.argtypes=[w.HDC]
        self.lib.wglMakeCurrent.argtypes=[w.HDC,w.HANDLE]
        self.context=self.lib.wglCreateContext(self.dc)
        if not self.lib.wglMakeCurrent(self.dc,self.context):
            raise RuntimeError('cannot create offscreen OpenGL context')
        self.lib.wglGetProcAddress.argtypes=[c.c_char_p]; self.lib.wglGetProcAddress.restype=c.c_void_p
        self.renderer=self.fn('glGetString',c.c_char_p,c.c_uint)(0x1F01).decode()
        self.version=self.fn('glGetString',c.c_char_p,c.c_uint)(0x1F02).decode()
        framebuffer=c.c_uint()
        self.fn('glGenFramebuffers',None,c.c_int,c.c_void_p)(1,c.byref(framebuffer))
        self.fn('glBindFramebuffer',None,c.c_uint,c.c_uint)(0x8D40,framebuffer.value)
        target=self.texture(Image.new('RGBA',(width,height)))
        self.fn('glFramebufferTexture2D',None,c.c_uint,c.c_uint,c.c_uint,c.c_uint,c.c_int)(0x8D40,0x8CE0,0x0DE1,target,0)
        if self.fn('glCheckFramebufferStatus',c.c_uint,c.c_uint)(0x8D40)!=0x8CD5:
            raise RuntimeError('incomplete offscreen framebuffer')
        self.fn('glViewport',None,c.c_int,c.c_int,c.c_int,c.c_int)(0,0,width,height)

    def fn(self,name,result,*args):
        address=self.lib.wglGetProcAddress(name.encode())
        if address and address not in (1,2,3,c.c_void_p(-1).value):
            return c.WINFUNCTYPE(result,*args)(address)
        function=getattr(self.lib,name); function.restype=result; function.argtypes=args
        return function

    def program(self,vertex,fragment,version):
        prefixes=['#version 120\n','#version 120\n']
        if version==150:
            prefixes=['#version 150\n#define attribute in\n#define varying out\n',
                '#version 150\n#define varying in\n#define texture2D texture\nout vec4 probeColor;\n#define gl_FragColor probeColor\n']
        program=self.fn('glCreateProgram',c.c_uint)()
        for kind,source,prefix in zip((0x8B31,0x8B30),(vertex,fragment),prefixes):
            shader=self.fn('glCreateShader',c.c_uint,c.c_uint)(kind)
            text=(prefix+'#define TEXTURE_2D_BIAS(t,p,b) texture2D(t,p,b)\n#define OUTPUT(c) gl_FragColor = (c)\n'+source).encode()
            text_pointer=c.c_char_p(text)
            self.fn('glShaderSource',None,c.c_uint,c.c_int,c.c_void_p,c.c_void_p)(shader,1,c.byref(text_pointer),None)
            self.fn('glCompileShader',None,c.c_uint)(shader)
            status=c.c_int()
            self.fn('glGetShaderiv',None,c.c_uint,c.c_uint,c.c_void_p)(shader,0x8B81,c.byref(status))
            if not status.value:
                log=c.create_string_buffer(8192)
                self.fn('glGetShaderInfoLog',None,c.c_uint,c.c_int,c.c_void_p,c.c_void_p)(shader,8192,None,log)
                raise RuntimeError(f'GLSL {version}: {log.value.decode()}')
            self.fn('glAttachShader',None,c.c_uint,c.c_uint)(program,shader)
            self.fn('glDeleteShader',None,c.c_uint)(shader)
        self.fn('glLinkProgram',None,c.c_uint)(program)
        linked=c.c_int(); self.fn('glGetProgramiv',None,c.c_uint,c.c_uint,c.c_void_p)(program,0x8B82,c.byref(linked))
        if not linked.value:
            raise RuntimeError(f'GLSL {version} link failed')
        self.fn('glUseProgram',None,c.c_uint)(program)
        uniform=lambda name:self.fn('glGetUniformLocation',c.c_int,c.c_uint,c.c_char_p)(program,name.encode())
        identity=(c.c_float*9)(1,0,0,0,1,0,0,0,1)
        self.fn('glUniformMatrix3fv',None,c.c_int,c.c_int,c.c_ubyte,c.c_void_p)(uniform('transform'),1,0,identity)
        self.fn('glUniform1i',None,c.c_int,c.c_int)(uniform('tex'),0)
        self.color=uniform('color')
        self.pos=self.fn('glGetAttribLocation',c.c_int,c.c_uint,c.c_char_p)(program,b'pos')
        self.uv=self.fn('glGetAttribLocation',c.c_int,c.c_uint,c.c_char_p)(program,b'texCoord')

    def texture(self,image=None,floats=None):
        texture=c.c_uint(); self.fn('glGenTextures',None,c.c_int,c.c_void_p)(1,c.byref(texture))
        self.fn('glBindTexture',None,c.c_uint,c.c_uint)(0x0DE1,texture.value)
        for name,value in ((0x2801,0x2601),(0x2800,0x2601),(0x2802,0x812F),(0x2803,0x812F)):
            self.fn('glTexParameteri',None,c.c_uint,c.c_uint,c.c_int)(0x0DE1,name,value)
        width,height=(1,1) if floats else image.size
        data=(c.c_float*4)(*floats) if floats else c.create_string_buffer(image.convert('RGBA').tobytes())
        self.fn('glTexImage2D',None,c.c_uint,c.c_int,c.c_int,c.c_int,c.c_int,c.c_int,c.c_uint,c.c_uint,c.c_void_p)(
            0x0DE1,0,0x8814 if floats else 0x8058,width,height,0,0x1908,0x1406 if floats else 0x1401,data)
        return texture.value

    def quad(self,box,uv,color=(1,1,1,1)):
        x,y,r,b=box; u,v,s,t=uv
        points=[(x,y,u,v),(r,y,s,v),(r,b,s,t),(x,y,u,v),(r,b,s,t),(x,b,u,t)]
        data=(c.c_float*24)(*(n for px,py,tu,tv in points for n in (px*2/self.width-1,1-py*2/self.height,tu,tv)))
        self.fn('glUniform4f',None,c.c_int,c.c_float,c.c_float,c.c_float,c.c_float)(self.color,*color)
        for location,offset in ((self.pos,0),(self.uv,8)):
            self.fn('glEnableVertexAttribArray',None,c.c_uint)(location)
            self.fn('glVertexAttribPointer',None,c.c_uint,c.c_int,c.c_uint,c.c_ubyte,c.c_int,c.c_void_p)(location,2,0x1406,0,16,c.cast(c.byref(data,offset),c.c_void_p))
        self.fn('glDrawArrays',None,c.c_uint,c.c_int,c.c_int)(4,0,6)

    def read(self):
        data=c.create_string_buffer(self.width*self.height*4)
        self.fn('glReadPixels',None,c.c_int,c.c_int,c.c_int,c.c_int,c.c_uint,c.c_uint,c.c_void_p)(0,0,self.width,self.height,0x1908,0x1401,data)
        error=self.fn('glGetError',c.c_uint)()
        if error: raise RuntimeError(f'OpenGL error {error:#x}')
        return Image.frombytes('RGBA',(self.width,self.height),data.raw).transpose(Image.Transpose.FLIP_TOP_BOTTOM)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--fonts',type=Path)
    parser.add_argument('--name',default='zh_BaskervilleBoldItalic')
    options=parser.parse_args(); options.output.mkdir(parents=True,exist_ok=True)
    source=(Path(__file__).resolve().parents[1]/'src/font_shader.cpp').read_text('utf-8')
    vertex,fragment=re.findall(r'R"glsl\((.*?)\)glsl"',source,re.S)
    gl=GL(1800,800)
    results=[]
    for version in (120,150):
        gl.program(vertex,fragment,version); gl.texture(floats=(.25,.5,.75,1))
        for channel,expected in enumerate((51,0,102,204)):
            gl.quad((channel*20,0,(channel+1)*20,20),(channel+.25,.25,channel+.251,.251),(.2,.4,.6,.8))
        image=gl.read()
        for channel,expected in enumerate((51,0,102,204)):
            pixel=image.getpixel((channel*20+10,10))
            if abs(pixel[3]-expected)>1 or any(abs(a-b)>1 for a,b in zip(pixel[:3],(51,102,153))):
                raise AssertionError((version,channel,pixel,expected))
        results.append({'glsl':version,'channels':'bitmap + R/G/B','alpha':'PASS','color':'PASS'})
    report={'renderer':gl.renderer,'version':gl.version,'checks':results}
    if options.fonts:
        gl.fn('glClearColor',None,c.c_float,c.c_float,c.c_float,c.c_float)(.035,.045,.06,1)
        gl.fn('glClear',None,c.c_uint)(0x4000)
        gl.fn('glEnable',None,c.c_uint)(0x0BE2)
        gl.fn('glBlendFunc',None,c.c_uint,c.c_uint)(0x0302,0x0303)
        phrase='这是个陷阱！命运赢曦鬱 Aa fi ff'
        for column,folder in enumerate((options.fonts,options.fonts/'distance')):
            header,rows=_records((folder/f'{options.name}.font').read_bytes()); by_cp={g[0]:g for g in rows}
            atlas_path=folder/f'{options.name}.ktx'
            atlas=(decode_distance_atlas(atlas_path.read_bytes()) if column
                   else Image.open(atlas_path))
            with atlas: texture=gl.texture(atlas)
            for point_size,baseline in ((32,90),(64,210),(128,390),(192,670)):
                x=column*900+20; scale=point_size/header[7]
                for char in phrase:
                    if ord(char) not in by_cp: continue
                    g=by_cp[ord(char)]; width=g[4]-g[2]; height=g[5]-g[3]
                    if x+g[4]*scale>column*900+880: break
                    if width and height:
                        gl.quad(*native_glyph_quad(header,g,x,baseline,point_size))
                    x+=g[1]*scale
                    if x>column*900+850: break
            tex=c.c_uint(texture); gl.fn('glDeleteTextures',None,c.c_int,c.c_void_p)(1,c.byref(tex))
        image=gl.read().convert('RGB'); draw=ImageDraw.Draw(image)
        draw.text((20,20),'Previous bitmap / point sizes 32, 64, 128, 192',fill='white')
        draw.text((920,20),'RGB SDF + original Western / same point sizes',fill='white')
        image.save(options.output/f'{options.name}-gpu.png')
    (options.output/'gpu-report.json').write_text(json.dumps(report,indent=2),'utf-8')
    print(json.dumps(report,indent=2))


if __name__=='__main__': main()
