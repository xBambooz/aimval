# Skins the Tung Tung Tung Sahur FBX to the AimVal third-person agent rig, headless in Blender.
#
#   blender -b --factory-startup --python tools/agents/tung-sahur-skin.py -- \
#       <model.fbx> <rig-bind.json> <skin.json> [preview-dir]
#
# rig-bind.json comes from tools/agents/rig-skeleton.cjs (bind pose). The model has no armature, so
# this places one by hand on the model's own joints, lets Blender compute automatic weights, then
# moves every vertex into the rig's bind pose with a per bone rigid map (swing plus stretch along
# the bone). The output is plain JSON that tools/agents/build-tung-sahur.cjs turns into a pack.
import json
import sys

import bmesh
import bpy
from mathutils import Matrix, Vector

args = sys.argv[sys.argv.index('--') + 1:]
fbx, rig_file, out_file = args[:3]
preview_dir = args[3] if len(args) > 3 else None

# Model units to centimetres. One value scales the whole body; the legs stretch to the rig on top.
SCALE = 12.0
CENTER_X, CENTER_Y = -0.05, 0.7   # torso axis in the model
FORWARD_OFFSET = 3.0              # rig x of the torso axis

rig = json.load(open(rig_file))
index = {name: i for i, name in enumerate(rig['names'])}


def rig_point(name):
    m = rig['world'][index[name]]
    return Vector(m[12:15])


def to_rig(co):
    # The model faces -Y with its right side on -X. The rig faces +X with its right side on +Y.
    return Vector(((-(co.y - CENTER_Y)) * SCALE + FORWARD_OFFSET, (-(co.x - CENTER_X)) * SCALE, co.z * SCALE))


def model_joint(x, y, z):
    return to_rig(Vector((x, y, z)))


bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.fbx(filepath=fbx)
obj = next(o for o in bpy.data.objects if o.type == 'MESH')
world = obj.matrix_world.copy()
mesh = obj.data

# 1. The model holds a baseball bat in its right hand. Drop the bat and the whole right arm, then
#    mirror the left arm (open hand) across the body so both arms are clean.
bm = bmesh.new()
bm.from_mesh(mesh)
doomed = []
for v in bm.verts:
    p = world @ v.co
    if (p.x < -1.9 and p.z > 0.6) or p.x < -2.8 or p.y > 2.25:
        doomed.append(v)
bmesh.ops.delete(bm, geom=doomed, context='VERTS')
loose = [v for v in bm.verts if not v.link_faces]
bmesh.ops.delete(bm, geom=loose, context='VERTS')
left_arm = [f for f in bm.faces if all((world @ v.co).x > 1.8 and (world @ v.co).z > 3.9 for v in f.verts)]
copied = bmesh.ops.duplicate(bm, geom=left_arm)
new_verts = [e for e in copied['geom'] if isinstance(e, bmesh.types.BMVert)]
new_faces = [e for e in copied['geom'] if isinstance(e, bmesh.types.BMFace)]
inverse = world.inverted()
for v in new_verts:
    p = world @ v.co
    p.x = 2 * CENTER_X - p.x
    v.co = inverse @ p
bmesh.ops.reverse_faces(bm, faces=new_faces)
# Keep only real parts: drop small floating leftovers (bat pieces).
bm.faces.index_update()
seen = set()
small = []
for face in bm.faces:
    if face.index in seen:
        continue
    seen.add(face.index)
    stack, island = [face], [face]
    while stack:
        current = stack.pop()
        for edge in current.edges:
            for other in edge.link_faces:
                if other.index not in seen:
                    seen.add(other.index)
                    stack.append(other)
                    island.append(other)
    if len(island) < 400:
        small.extend(island)
bmesh.ops.delete(bm, geom=small, context='FACES')
bmesh.ops.delete(bm, geom=[v for v in bm.verts if not v.link_faces], context='VERTS')

# Close the open rims. Cutting the right arm out leaves a slit down the torso flank, and the mirrored
# left arm only meets it within centimetres (nearest rim vertices 0.04 to 0.66 model units apart), so
# both rims stay open edges. A raised or bent arm then shows the gap as a tear. Capping each rim
# gives watertight shells; the arm cap hides inside the body, the flank patch seals the torso.
rim = [e for e in bm.edges if len(e.link_faces) == 1]
filled = bmesh.ops.holes_fill(bm, edges=rim, sides=1024)['faces']
uv_layer = bm.loops.layers.uv.active
fresh = set(filled)
for face in filled:
    for loop in face.loops:
        donor = next((other for other in loop.vert.link_loops if other.face not in fresh), None)
        if donor is not None and uv_layer is not None:
            loop[uv_layer].uv = donor[uv_layer].uv.copy()
bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
open_edges = [e for e in bm.edges if len(e.link_faces) == 1]
print('RIM closed', len(rim), 'edges with', len(filled), 'faces,', len(open_edges), 'open edges left')
bm.to_mesh(mesh)
bm.free()

# 2. Into rig space (centimetres, feet on the floor, facing +X). The mirror flips the winding,
#    so reverse the faces to keep the surface outward.
matrix = Matrix.Identity(4)
for v in mesh.vertices:
    v.co = to_rig(world @ v.co)
obj.matrix_world = Matrix.Identity(4)
bm = bmesh.new()
bm.from_mesh(mesh)
bmesh.ops.reverse_faces(bm, faces=bm.faces)
bm.to_mesh(mesh)
bm.free()
mesh.update()

# 3. Joints on the model (rig space, before the stretch) and where the rig wants them.
Z = lambda value: value  # model height units
torso = {  # name: model joint (x, y, z)
    'Pelvis': (CENTER_X, CENTER_Y, 5.2),
    'Spine2': (CENTER_X, CENTER_Y, 6.5),
    'Spine3': (CENTER_X, CENTER_Y, 7.9),
    'Spine4': (CENTER_X, CENTER_Y, 9.4),
    'Neck': (CENTER_X, CENTER_Y, 10.8),
    'Head': (CENTER_X, CENTER_Y, 12.3),
}
head_top = (CENTER_X, CENTER_Y, 14.15)
LEG_Y = 0.27
# Measured on the mesh: the upper arm hangs at y 1.1, the forearm slopes forward to y 0.2 at the wrist (z 5.6)
# and the hand runs down to z 4.2. The arm joints follow that line, so the elbow and wrist bones sit on
# the real bends and the hand ends where the rig's palm and fingers are.
SHOULDER_Y, ELBOW_Y, WRIST_Y = 1.1, 1.1, 0.2
joints = dict((k, model_joint(*v)) for k, v in torso.items())
tails = {'Pelvis': 'Spine2', 'Spine2': 'Spine3', 'Spine3': 'Spine4', 'Spine4': 'Neck', 'Neck': 'Head'}
parents = {'Pelvis': None, 'Spine2': 'Pelvis', 'Spine3': 'Spine2', 'Spine4': 'Spine3', 'Neck': 'Spine4',
           'Head': 'Neck'}
tail_points = {'Head': model_joint(*head_top)}
rig_tail_points = {'Head': rig_point('Head') + Vector((0, 0, 18.0))}
for side, sign in (('L', 1), ('R', -1)):
    # sign is the model x side: the model's left is +X.
    cx = CENTER_X + sign * 2.3
    arm = {
        side + '_Clavicle': (CENTER_X + sign * 0.2, CENTER_Y, 9.9),
        side + '_Shoulder': (CENTER_X + sign * 2.25, SHOULDER_Y, 9.8),
        side + '_Elbow': (cx, ELBOW_Y, 7.3),
        side + '_Hand': (cx, WRIST_Y, 5.6),
        side + '_Hip': (CENTER_X + sign * 0.95, LEG_Y, 4.7),
        side + '_Knee': (CENTER_X + sign * 0.95, LEG_Y + 0.05, 2.7),
        side + '_Foot': (CENTER_X + sign * 0.95, LEG_Y + 0.05, 1.1),
        side + '_Toe': (CENTER_X + sign * 0.95, LEG_Y - 1.1, 0.35),
    }
    for k, v in arm.items():
        joints[k] = model_joint(*v)
    tails.update({side + '_Clavicle': side + '_Shoulder', side + '_Shoulder': side + '_Elbow',
                  side + '_Elbow': side + '_Hand', side + '_Hip': side + '_Knee',
                  side + '_Knee': side + '_Foot', side + '_Foot': side + '_Toe'})
    parents.update({side + '_Clavicle': 'Spine4', side + '_Shoulder': side + '_Clavicle',
                    side + '_Elbow': side + '_Shoulder', side + '_Hand': side + '_Elbow',
                    side + '_Hip': 'Pelvis', side + '_Knee': side + '_Hip',
                    side + '_Foot': side + '_Knee', side + '_Toe': side + '_Foot'})
    tail_points[side + '_Hand'] = model_joint(cx, WRIST_Y - 0.1, 4.3)
    rig_tail_points[side + '_Hand'] = rig_point(side + '_Middle2')
    tail_points[side + '_Toe'] = model_joint(CENTER_X + sign * 0.95, LEG_Y - 1.6, 0.1)
    rig_tail_points[side + '_Toe'] = rig_point(side + '_Toe') + Vector((6.0, 0, -2.0))

names = list(joints)
model_tail = {n: joints[tails[n]] if n in tails else tail_points[n] for n in names}
rig_head = {n: rig_point(n) for n in names}
rig_tail = {n: rig_point(tails[n]) if n in tails else rig_tail_points[n] for n in names}
# The model's own pelvis tail skips Spine1; the rig does the same for the map.

# 4. Armature on the model joints, automatic weights.
arm_data = bpy.data.armatures.new('tung')
arm_obj = bpy.data.objects.new('tung', arm_data)
bpy.context.scene.collection.objects.link(arm_obj)
bpy.context.view_layer.objects.active = arm_obj
bpy.ops.object.mode_set(mode='EDIT')
edit = {}
for n in names:
    bone = arm_data.edit_bones.new(n)
    bone.head = joints[n]
    bone.tail = model_tail[n]
    edit[n] = bone
for n in names:
    if parents[n]:
        edit[n].parent = edit[parents[n]]
bpy.ops.object.mode_set(mode='OBJECT')
bpy.ops.object.select_all(action='DESELECT')
obj.select_set(True)
arm_obj.select_set(True)
bpy.context.view_layer.objects.active = arm_obj
bpy.ops.object.parent_set(type='ARMATURE_AUTO')

# 5. Rigid map per bone, blended by the weights.
maps = {}
for n in names:
    h0, t0 = joints[n], model_tail[n]
    h1, t1 = rig_head[n], rig_tail[n]
    d0, d1 = (t0 - h0), (t1 - h1)
    ratio = d1.length / d0.length
    d0 = d0.normalized()
    rot = d0.rotation_difference(d1.normalized()).to_matrix()
    stretch = Matrix.Identity(3)
    for r in range(3):
        for c in range(3):
            stretch[r][c] += (ratio - 1.0) * d0[r] * d0[c]
    maps[n] = (h0, h1, rot @ stretch)

group_name = {g.index: g.name for g in obj.vertex_groups}
vertex_weights = []
final = []
for v in mesh.vertices:
    pairs = sorted(((g.weight, group_name[g.group]) for g in v.groups if group_name[g.group] in maps),
                   reverse=True)[:4]
    total = sum(w for w, _ in pairs)
    if not pairs or total <= 0:
        # No bone reached this vertex: follow the nearest joint.
        near = min(names, key=lambda n: (joints[n] - v.co).length)
        pairs, total = [(1.0, near)], 1.0
    position = Vector((0, 0, 0))
    for weight, n in pairs:
        h0, h1, m = maps[n]
        position += (weight / total) * (h1 + m @ (v.co - h0))
    final.append(position)
    vertex_weights.append([(index[n], w / total) for w, n in pairs])

# 5b. Fingers. The hold poses curl the rig's finger bones around the grip, so the hand vertices
#     need weights on them or the hand stays an open mitten beside the weapon. Each hand vertex's Hand
#     weight is shared by distance (in rig space, where the mesh now sits on the rig's hand) between the
#     palm segment and the finger segments of its side. Forearm and elbow weights stay as they were.
def segment_distance(p, a, b):
    d = b - a
    t = max(0.0, min(1.0, (p - a).dot(d) / max(d.length_squared, 1e-9)))
    return (p - (a + d * t)).length


finger_segments = {}
for side in ('L', 'R'):
    segs = [(side + '_Hand', rig_point(side + '_Hand'), rig_point(side + '_Middle1'), 1.5)]
    for finger in ('Index', 'Middle', 'Ring', 'Pinky', 'Thumb'):
        pts = [rig_point('%s_%s%d' % (side, finger, k)) for k in (1, 2, 3)]
        pts.append(pts[2] + (pts[2] - pts[1]) * 0.9)
        for k in range(3):
            segs.append(('%s_%s%d' % (side, finger, k + 1), pts[k], pts[k + 1], 0.0))
    finger_segments[side] = segs
moved = 0
for i, pairs in enumerate(vertex_weights):
    for side in ('L', 'R'):
        hand = index[side + '_Hand']
        share = sum(w for j, w in pairs if j == hand)
        if share < 0.05:
            continue
        near = sorted(((segment_distance(final[i], a, b) + bias, name) for name, a, b, bias in finger_segments[side]))[:3]
        raw = [1.0 / (d + 0.5) ** 3 for d, _ in near]
        total = sum(raw)
        kept = [(j, w) for j, w in pairs if j != hand]
        merged = {}
        for (d, name), r in zip(near, raw):
            merged[index[name]] = merged.get(index[name], 0.0) + share * r / total
        for j, w in kept:
            merged[j] = merged.get(j, 0.0) + w
        top = sorted(merged.items(), key=lambda kv: -kv[1])[:4]
        norm = sum(w for _, w in top)
        vertex_weights[i] = [(j, w / norm) for j, w in top]
        moved += 1
        break
print('FINGERS reweighted', moved, 'hand vertices')

for v, p in zip(mesh.vertices, final):
    v.co = p
mesh.update()

# 6. Corner data: one vertex per (vertex, uv) pair, the deformed vertex normal.
uv_layer = mesh.uv_layers.active
mesh.calc_loop_triangles()
corner = {}
positions, normals, uvs, joints_out, weights_out, tris = [], [], [], [], [], []
for tri in mesh.loop_triangles:
    ids = []
    for loop in tri.loops:
        vert = mesh.loops[loop].vertex_index
        uv = uv_layer.data[loop].uv
        key = (vert, round(uv.x, 6), round(uv.y, 6))
        if key not in corner:
            corner[key] = len(positions)
            positions.append(list(mesh.vertices[vert].co))
            normals.append(list(mesh.vertices[vert].normal))
            uvs.append([uv.x, 1.0 - uv.y])
            row = vertex_weights[vert] + [(0, 0.0)] * (4 - len(vertex_weights[vert]))
            joints_out.append([r[0] for r in row])
            weights_out.append([r[1] for r in row])
        ids.append(corner[key])
    tris.append(ids)

json.dump({'positions': positions, 'normals': normals, 'uvs': uvs, 'joints': joints_out,
           'weights': weights_out, 'triangles': tris}, open(out_file, 'w'))
print('SKIN', len(positions), 'vertices', len(tris), 'triangles')

# 7. Optional preview of the posed model: front and side, plus the rig joints.
if preview_dir:
    import os
    os.makedirs(preview_dir, exist_ok=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_WORKBENCH'
    scene.display.shading.light = 'STUDIO'
    scene.display.shading.color_type = 'TEXTURE'
    scene.render.resolution_x = scene.render.resolution_y = 720
    cam = bpy.data.cameras.new('cam')
    cam.type = 'ORTHO'
    cam.ortho_scale = 240
    cam_obj = bpy.data.objects.new('cam', cam)
    scene.collection.objects.link(cam_obj)
    scene.camera = cam_obj
    for name, direction in (('front', Vector((1, 0, 0))), ('side', Vector((0, 1, 0)))):
        cam_obj.location = Vector((0, 0, 105)) + direction * 400
        cam_obj.rotation_euler = (-direction).to_track_quat('-Z', 'Y').to_euler()
        scene.render.filepath = os.path.join(preview_dir, name + '.png')
        bpy.ops.render.render(write_still=True)
