"""Render the unmodified Figma SVG into Windows ICO frames using the local SDK."""
import argparse,ctypes,hashlib,json,os,struct
from pathlib import Path

root=Path(__file__).resolve().parents[1]
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--runtime-bin',type=Path,required=True,help='GStreamer SDK bin containing librsvg and Cairo')
parser.add_argument('--preview-dir',type=Path,default=root/'build-inputs/brand-icon-preview')
args=parser.parse_args();runtime=args.runtime_bin.resolve();preview=args.preview_dir.resolve();preview.mkdir(parents=True,exist_ok=True)
search=os.add_dll_directory(str(runtime))
rsvg=ctypes.CDLL(str(runtime/'rsvg-2-2.dll'));cairo=ctypes.CDLL(str(runtime/'cairo-2.dll'))
gobject=ctypes.CDLL(str(runtime/'gobject-2.0-0.dll'));glib=ctypes.CDLL(str(runtime/'glib-2.0-0.dll'))
pointer=ctypes.c_void_p;integer=ctypes.c_int;real=ctypes.c_double
class Rectangle(ctypes.Structure):_fields_=[('x',real),('y',real),('width',real),('height',real)]
class Error(ctypes.Structure):_fields_=[('domain',ctypes.c_uint),('code',integer),('message',ctypes.c_char_p)]
def bind(lib,name,result,params):
    f=getattr(lib,name);f.restype=result;f.argtypes=params;return f
new=bind(rsvg,'rsvg_handle_new_from_data',pointer,[pointer,ctypes.c_size_t,ctypes.POINTER(pointer)])
render=bind(rsvg,'rsvg_handle_render_document',integer,[pointer,pointer,ctypes.POINTER(Rectangle),ctypes.POINTER(pointer)])
create=bind(cairo,'cairo_image_surface_create',pointer,[integer,integer,integer]);context=bind(cairo,'cairo_create',pointer,[pointer])
save=bind(cairo,'cairo_surface_write_to_png',integer,[pointer,ctypes.c_char_p])
destroy=bind(cairo,'cairo_destroy',None,[pointer]);destroy_surface=bind(cairo,'cairo_surface_destroy',None,[pointer])
unref=bind(gobject,'g_object_unref',None,[pointer]);free_error=bind(glib,'g_error_free',None,[pointer])
color=bind(cairo,'cairo_set_source_rgb',None,[pointer,real,real,real]);paint=bind(cairo,'cairo_paint',None,[pointer])
def check_error(error):
    if error.value:
        message=ctypes.cast(error,ctypes.POINTER(Error)).contents.message.decode('utf-8');free_error(error);raise RuntimeError(message)
source=root/'resources/branding/nearcast-app.svg';data=source.read_bytes();buffer=ctypes.create_string_buffer(data);error=pointer()
handle=new(buffer,len(data),ctypes.byref(error));check_error(error)
if not handle:raise RuntimeError('SVG could not be loaded')
sizes=[16,20,24,32,40,48,64,96,128,256];frames=[]
try:
    for size in sizes:
        surface=create(0,size,size);cr=context(surface)
        try:
            if not render(handle,cr,ctypes.byref(Rectangle(0,0,size,size)),ctypes.byref(error)):
                check_error(error);raise RuntimeError('SVG render failed')
            path=preview/f'nearcast-{size}.png'
            if save(surface,str(path).encode('utf-8')):raise RuntimeError('PNG write failed')
            png=path.read_bytes();assert png[:8]==b'\x89PNG\r\n\x1a\n' and struct.unpack('>II',png[16:24])==(size,size)
            frames.append(png)
        finally:destroy(cr);destroy_surface(surface)
    for theme,level in [('light',.953),('dark',.071)]:
        surface=create(0,128,128);cr=context(surface)
        try:
            color(cr,level,level,level);paint(cr)
            if not render(handle,cr,ctypes.byref(Rectangle(16,16,96,96)),ctypes.byref(error)):check_error(error);raise RuntimeError('Theme preview render failed')
            if save(surface,str(preview/f'nearcast-on-{theme}.png').encode('utf-8')):raise RuntimeError('Theme preview write failed')
        finally:destroy(cr);destroy_surface(surface)
finally:unref(handle)
offset=6+16*len(sizes);entries=[]
for size,png in zip(sizes,frames):
    entries.append(struct.pack('<BBBBHHII',size%256,size%256,0,0,1,32,len(png),offset));offset+=len(png)
ico=struct.pack('<HHH',0,1,len(sizes))+b''.join(entries)+b''.join(frames)
for name in ['nearcast-app.ico','nearcast-taskbar-light.ico','nearcast-taskbar-dark.ico']:(root/'resources'/name).write_bytes(ico)
record={'source':source.relative_to(root).as_posix(),'sourceSha256':hashlib.sha256(data).hexdigest(),'sizes':sizes,'icoSha256':hashlib.sha256(ico).hexdigest(),'themeVariantsIdentical':True}
(preview/'manifest.json').write_text(json.dumps(record,indent=2)+'\n',encoding='utf-8');print(json.dumps(record))
