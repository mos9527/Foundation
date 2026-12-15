"""Build Night Shift with Python 3 and the Foundation Editor. Y is up, the camera faces -Z."""
from collections import defaultdict
from itertools import count
from math import cos, exp, pi, sin, sqrt
from pathlib import Path
import json
import struct
import subprocess
import sys
import wave

root = Path(__file__).resolve().parent
assets = root / 'Assets'
doc = root / 'NightShift.fndoc'
scene = dict(format='Foundation Scene', version=1, assetFolder='Assets')
ids = count(1)
nodes, components, lights, materials = [], [], [], []
batches = defaultdict(lambda: ([], [], []))


def node(name, x=0, y=0, z=0, **kwargs):
    nodes.append(dict(id=next(ids), name=name, position=[x, y, z], **kwargs))
    return len(nodes) - 1


def material(name, rgb, rough=.42, metal=0, emission=(0, 0, 0)):
    materials.append(dict(name=name, id=next(ids), baseColorFactor=[*rgb, 1], roughnessFactor=rough,
                          metallicFactor=metal, ior=1.5, specularFactor=1, specularColorFactor=[1, 1, 1],
                          emissiveFactor=emission))
    return len(materials) - 1


def quad(faces, a, b, c, d):
    faces.extend([a, b, c, a, c, d])


def box(m, x, y, z, w, h, d, bevel=0, owner=0):
    """Build six inset faces with shared shading normals at the rounded edges."""
    verts, normals, faces = batches[owner, m]
    half = [w/2, h/2, d/2]
    radius = min(bevel, min(half)*.96)
    for axis in range(3):
        u, v = (axis+1) % 3, (axis+2) % 3
        for sign in [-1, 1]:
            start = len(verts)
            steps = [-1, 0, 1, 2] if radius else [-1, 2]
            for row in steps:
                for col in steps:
                    p, n = [x, y, z], [0, 0, 0]
                    n[axis] = sign
                    p[axis] += sign * (half[axis]-radius)
                    for j, t in [(u, col), (v, row)]:
                        p[j] += (half[j]-radius) * (-1 if t <= 0 else 1)
                        if radius and t in [-1, 2]:
                            n[j] = -1 if t < 0 else 1
                    length = sqrt(sum(k*k for k in n))
                    normals.append([k/length for k in n])
                    verts.append([a + radius*b for a, b in zip(p, normals[-1])])
            stride = len(steps)
            for row in range(stride-1):
                for col in range(stride-1):
                    i = start + row*stride + col
                    a, b = (1, stride) if sign > 0 else (stride, 1)
                    quad(faces, i, i+a, i+a+b, i+b)


def drum(m, x, y, z, radius, depth, axis=2, owner=0, segments=32):
    verts, normals, faces = batches[owner, m]
    start = len(verts)
    for i in range(segments):
        angle = 2*pi*i/segments
        for sign in [-1, 1]:
            p, n, cap = [x, y, z], [0, 0, 0], [0, 0, 0]
            cap[axis] = sign
            p[axis] += sign*depth/2
            for j, f in [((axis+1) % 3, cos(angle)), ((axis+2) % 3, sin(angle))]:
                p[j] += radius*f
                n[j] = f
            verts.extend([p, p])
            normals.extend([n, cap])
        a, b = start+4*i, start+4*((i+1) % segments)
        quad(faces, a, b, b+2, a+2)
        if 0 < i < segments-1:
            faces.extend([start+1, b+1, a+1, start+3, a+3, b+3])


glyphs = dict(A='25755', E='74747', G='34757', H='55755', I='72227', L='44447',
              O='75557', S='74217', T='72222', F='74744', **{'0': '75557', '7': '71122'})


def label(text, x, y, z, scale, m):
    for j, letter in enumerate(text):
        for row, bits in enumerate(glyphs[letter]):
            for col in range(3):
                if int(bits) & (4 >> col):
                    px = x + (4*j + col - len(text)*2 + 1) * scale
                    box(m, px, y+(2-row)*scale, z, scale, scale, .018)


station = node('Dock 07')
ink = material('Midnight lacquer', (.018, .038, .062))
teal = material('Harbour blue', (.025, .22, .25), .31, .18)
mint = material('Sea glass', (.16, .54, .51))
ivory = material('Bone enamel', (.86, .82, .66), .31)
steel = material('Brushed steel', (.38, .46, .5), .29, .7)
rubber = material('Rubber', (.011, .016, .022), .62)
yellow = material('Saffron', (1, .48, .035), .32)
red = material('Vermilion', (.92, .092, .028), .31)
brass = material('Contact brass', (.85, .44, .11), .24, .72)
glow = material('Ice diode', (.27, .92, .8), emission=(.12, 2.5, 1.65))
warm = material('Filament', (1, .67, .16), emission=(3, 1.15, .22))
back = material('Backdrop', (.019, .036, .059), .78)
# Enamel base, track and three plug bays.
box(back, 0, -1.49, 0, 380, .15, 380)
box(ink, 0, -.93, 0, 12.4, .93, 6.15, .21)
box(teal, 0, -.43, 0, 12.55, .85, 6.26, .18)
box(mint, 0, -.74, 0, 12.44, .065, 6.26, .026)
box(ink, 0, -.02, -.6, 12.2, .12, 2.45, .04)
for i in range(-11, 12):
    box(steel, i*.53, .075, -.55, .21, .09, 1.98, .025)
for z in [-1.15, .05]:
    box(rubber, 0, .14, z, 12.14, .09, .17)
    box(steel, 0, .2, z, 12.14, .08, .105, .018)
for side in [-1, 1]:
    box(yellow, side*5.74, .4, -.55, .2, .43, 1.9, .07)
    for z in [-1.15, .05]:
        box(rubber, side*5.62, .47, z, .16, .32, .26, .035)
for i in range(24):
    box(ivory if i % 3 else yellow, i*.48-5.52, .025, .86, .31, .025, .075)

console = node('Switchboard')
ports = []
for x, title in [(-3.9, 'Light'), (0, 'Hoist'), (3.9, 'Gate')]:
    ports.append(node(title+' socket', x, .36, 2))
    box(ink, x, -.045, 2.02, 3.58, .49, 2.04, .12)
    box(ink, x, -.34, 3.11, 3.53, .66, .15, .065)
    label(title.upper(), x, -.34, 3.196, .084, ivory)
    for dx in [-1.5, 1.5]:
        drum(steel, x+dx, -.34, 3.2, .065, .035, segments=12)
        for row in range(5):
            box(teal, x+dx*.82, .208, 1.59+.2*row, .36, .026, .068)
    for y, r, h, mat in [(.24, .77, .12, steel), (.31, .66, .09, rubber), (.36, .52, .04, brass),
                          (.39, .45, .05, ink)]:
        drum(mat, x, y, 2, r, h, 1, segments=48)
    for dx in [-.16, .16]:
        drum(brass, x+dx, .425, 2, .065, .022, 1)

cursor = node('Selector', -3.9, .36, 2)
for dx in [-1, 1]:
    box(glow, dx*.97, -.07, 0, .097, .075, 1.42, .022, cursor)
    for dz in [-1, 1]:
        box(glow, dx*.83, -.07, dz*.71, .37, .075, .096, .02, cursor)
fuse = node('Fuse', -3.9, .36, 2)
for y, r, h, mat in [(.12, .39, .19, brass), (.32, .32, .29, glow), (.53, .44, .17, yellow),
                      (.63, .32, .045, ink), (.66, .2, .035, warm)]:
    drum(mat, 0, y, 0, r, h, 1, fuse)

# A corrugated bulkhead, service pipes and twin work lights.
box(ink, 0, 1.8, -2.63, 12.24, 3.7, .55, .14)
for i in range(-4, 5):
    box(teal, 1.32*i, 1.81, -2.32, 1.27, 3.4, .12, .045)
    for slot in range(4):
        box(ink, 1.32*i, .52+slot*.16, -2.24, .84, .07, .07)
box(steel, 0, 3.61, -2.54, 12.24, .16, .6, .06)
for y in [1.33, 1.63]:
    drum(brass, 0, y, -2.14, .085, 11.9, 0)
    for i in [-5, -3, -1, 1, 3, 5]:
        drum(steel, i, y, -2.14, .13, .085, 0)
box(ink, -4.14, 2.64, -2.19, 2.46, 1.45, .16, .08)
label('07', -4.14, 2.64, -2.09, .205, yellow)
for i in range(3):
    drum(mint, -5.27+i*.61, .49, -1.82, .29, .92, 1)
    drum(steel, -5.27+i*.61, .93, -1.82, .31, .09, 1)
    drum(ink, -5.27+i*.61, 1.02, -1.82, .18, .13, 1)
for x in [-4.15, 4.15]:
    box(ink, x, 3.78, -1.95, 2.45, .34, .8, .08)
    box(ivory, x, 3.59, -1.89, 2.12, .08, .57, .032)
    for dx in [-.87, -.58, -.29, 0, .29, .58, .87]:
        box(steel, x+dx, 3.57, -1.89, .04, .15, .68)

# The hoist and two guide rails. Retract the lifting head after the payload latches.
for x in [-2.42, 1.22]:
    box(yellow, x, 2.21, -1.95, .29, 4.42, .38, .06)
    box(ink, x, 2.26, -1.74, .11, 3.86, .1, .035)
    box(steel, x, 4.25, -1.09, .31, .21, 2.23, .04)
box(yellow, -.6, 4.24, -.57, 4.17, .55, .64, .085)
box(ink, -.6, 4.25, -.23, 2.16, .34, .08, .038)
for i in range(7):
    box(yellow, -.6+(i-3)*.291, 4.25, -.18, .136, .27, .045)
for dx in [-1.7, 1.7]:
    drum(steel, -.6+dx, 4.24, -.225, .145, .09)
    drum(rubber, -.6+dx, 4.24, -.164, .07, .04)
hoist = node('Lifting head', -.6, 3.57, -.55)
for dx in [-.59, .59]:
    drum(steel, dx-.6, 3.04, -1.26, .045, 2.05, 1)
    box(steel, dx, .07, -.46, .17, .13, .8, .03, hoist)
    box(ink, dx, -.05, 0, .25, .2, .75, .04, hoist)
box(yellow, 0, .07, 0, 1.94, .23, .72, .05, hoist)
box(warm, 0, .07, .368, .54, .094, .04, .02, hoist)
cargo = node('Container', -.6, 2.92, -.55)
box(red, 0, 0, 0, 1.84, 1, 1.17, .077, cargo)
for dx in [-.74, .74]:
    box(ivory, dx, 0, 0, .135, 1.045, 1.205, .03, cargo)
for i in range(-3, 4):
    box(red, i*.173, 0, .595, .078, .77, .068, .02, cargo)
box(ink, .315, .16, .64, .42, .27, .03, owner=cargo)
for i in range(3):
    box(ivory, .315, .1+i*.06, .66, .21, .025, .025, owner=cargo)
gate = node('Barrier', 2.5, 1.37, -.53)
for z in [-1.68, .67]:
    box(ink, 2.5, 1.67, z, .42, 3.38, .26, .055)
    box(yellow, 2.5, .49, z, .53, .98, .41, .048)
    box(steel, 2.5, 2.07, z, .23, 2.03, .29, .03)
box(teal, 2.5, 3.18, -.5, .82, .54, 3.27, .08)
box(warm, 2.5, 3.18, 1.165, .48, .16, .065, .035)
for i in range(7):
    box(yellow if i in [0, 6] else steel, 0, (i-3)*.32, 0, .31, .3, 2.2, .038, gate)
box(red, 0, 0, 0, .39, .42, 2.23, .035, gate)
drum(red, 0, 0, 0, .52, .48, 0, gate)
box(ivory, 0, 0, 0, .5, .16, .73, owner=gate)

train = node('Courier', -.6, 0, -.55)
box(ink, 0, .665, 0, 2.72, .28, 1.58, .08, train)
box(yellow, 0, .843, 0, 2.6, .23, 1.55, .065, train)
for x in [-.91, .91]:
    for z in [-.6, .6]:
        drum(rubber, x, .52, z, .28, .27, 2, train)
        drum(steel, x, .52, z, .198, .31, 2, train)
        drum(red, x, .52, z, .112, .34, 2, train)
box(ink, 0, .78, .795, 1.09, .24, .13, .04, train)
for x in [-.27, .27]:
    drum(glow, x, .8, .87, .066, .056, 2, train)
for z in [-.51, .51]:
    box(warm, 1.37, .73, z, .11, .16, .29, .03, train)


def write_glb():
    data = bytearray()
    model = dict(asset={'version': '2.0'}, nodes=[], meshes=[], accessors=[], bufferViews=[],
                 scene=0, scenes=[{'nodes': list(range(len(batches)))}])
    names = {}

    def accessor(values, pos=False, indices=False):
        view = len(model['bufferViews'])
        if indices:
            payload = struct.pack(f'<{len(values)}I', *values)
        else:
            payload = b''.join(struct.pack('<3f', *v) for v in values)
        model['bufferViews'].append(dict(buffer=0, byteOffset=len(data), byteLength=len(payload)))
        data.extend(payload)
        info = dict(bufferView=view, componentType=5125 if indices else 5126,
                    count=len(values), type='SCALAR' if indices else 'VEC3')
        if pos:
            info.update(min=list(map(min, zip(*values))), max=list(map(max, zip(*values))))
        model['accessors'].append(info)
        return len(model['accessors'])-1

    for (owner, m), (verts, normals, faces) in batches.items():
        name = nodes[owner]['name'] + ' - ' + materials[m]['name']
        names[name] = owner, m
        model['nodes'].append(dict(name=name, mesh=len(model['meshes'])))
        attributes = dict(POSITION=accessor(verts, True), NORMAL=accessor(normals))
        primitive = dict(attributes=attributes, indices=accessor(faces, indices=True))
        model['meshes'].append(dict(name=name, primitives=[primitive]))
    model['buffers'] = [dict(byteLength=len(data))]
    text = json.dumps(model, separators=(',', ':')).encode()
    text += b' ' * (-len(text) % 4)
    header = struct.pack('<4sIII4s', b'glTF', 2, 28 + len(data) + len(text), len(text), b'JSON')
    (assets/'Dock.glb').write_bytes(header + text + struct.pack('<I4s', len(data), b'BIN\0') + data)
    return names


def sound(name, notes):
    with wave.open(str(assets / (name+'.wav')), 'wb') as stream:
        stream.setparams((1, 2, 22050, 0, 'NONE', ''))
        for frequency, duration in notes:
            data = bytearray()
            for i in range(int(duration*22050)):
                t = i / 22050
                p = 2*pi*frequency*t
                sample = (sin(p)+.3*sin(2.01*p)) * exp(-6*t/duration)*min(1, t*800)
                data += struct.pack('<h', int(sample * 14500))
            stream.writeframes(data)


names = write_glb()
sound('Latch', [(680, .046), (405, .112)])
sound('Dispatch', [(523, .13), (659, .13), (784, .13), (1047, .42)])
if not doc.exists():
    doc.write_text(json.dumps(scene))
subprocess.run([sys.argv[1], '--batchmode', str(doc)], check=True)


def meta(file):
    return dict(line.split(' ', 1) for line in (assets/(file+'.meta')).read_text().splitlines())


def component(owner, kind, fields, **kw):
    components.append(dict(id=next(ids), owner=nodes[owner]['id'], type=kind,
                           fields=[dict(name=k, type=t, value=v) for k, t, v in fields], **kw))


def behaviour(owner, name, **bindings):
    types = {bool: 'boolean', str: 'string', float: 'number'}
    fields = [(k, 'Node', nodes[v]['id']) if type(v) is int else (k, types[type(v)], v)
              for k, v in bindings.items()]
    component(owner, 'LuaBehaviour', fields, scriptName=name+'.lua', scriptAsset=meta(name+'.lua')['id'])


def audio(owner, name):
    component(owner, 'AudioPlayer', [('clip', 'string', meta(name+'.wav')['id']), ('volume', 'number', .52),
                                     ('pitch', 'number', 1), ('loop', 'boolean', False),
                                     ('play_on_start', 'boolean', False)])


model = meta('Dock.glb')
parts = json.loads(model['catalog'])['parts']
resources, meshes, instances = [], [], []
for part in parts:
    if part['type'] != 'Mesh':
        continue
    owner, m = names[part['name']]
    key = part['id'] + '/' + parts[part['members'][0]]['id'] + '/0'
    link = dict(asset=model['id'], part=key)
    idx = len(meshes)
    resources.append(link)
    meshes.append(dict(id=next(ids), node=owner, resource=idx, skin=-1, **link))
    instances.append(dict(id=next(ids), node=owner, mesh=idx, material=m, motionID=idx+1))
assert len(meshes) == len(names)
behaviour(console, 'Console', fuse=fuse, cursor=cursor, train=train)
audio(console, 'Latch')
for port, title in zip(ports, ['Light', 'Hoist', 'Gate']):
    behaviour(port, 'Socket', label=title)
behaviour(hoist, 'Hoist', feed=ports[1], drop=1.45, seconds=1.6)
behaviour(gate, 'Gate', feed=ports[2], height=2.45)
behaviour(train, 'Freight', crane=hoist, barrier=gate, cargo=cargo, distance=4.73)
audio(train, 'Dispatch')

for x in [-4.15, 4.15]:
    for emergency in [False, True]:
        pos = (x, 2.83 if emergency else 3.19, .97 if emergency else -1.11)
        lamp = node('Backup' if emergency else 'Work light', *pos)
        power = 12. if emergency else 36.
        lights.append(dict(id=next(ids), node=lamp, flags=514, power=0 if emergency else power,
                           color=[1, .16, .046] if emergency else [1, .78, .51], params=[.21, 0, 0, 0]))
        behaviour(lamp, 'Lamp', feed=ports[0], power=power, emergency=emergency)
sun = node('Skylight', 0, 8, 0, rotation=[-.43603, -.25796, -.13202, .851999])
lights.append(dict(id=next(ids), node=sun, flags=513, power=1.83, color=[.64, .81, 1], params=[.045, 0, 0, 0]))
pitch, yaw = -.402, -.21
camera = node('Dock camera', -3.17, 7.26, 14.91,
              rotation=[sin(pitch/2)*cos(yaw/2), cos(pitch/2)*sin(yaw/2),
                        -sin(pitch/2)*sin(yaw/2), cos(pitch/2)*cos(yaw/2)])
scene.update(settings=dict(name='Night Shift', environment=[.18, .27, .4], exposure=.35),
             nodes=nodes, order=list(range(len(nodes))), lights=lights, components=components,
             cameras=[dict(id=next(ids), node=camera, projection=0, fov=.671, nearClip=.05, farClip=160)],
             meshResources=resources, meshes=meshes, instances=instances, materials=materials)
doc.write_text(json.dumps(scene, indent=2)+'\n')
