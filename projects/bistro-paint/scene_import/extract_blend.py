"""Static evaluated Blender scene to the native indexed mesh layout.

Run inside Blender with factory preferences and automatic execution disabled.
All collection changes are in memory. This exporter never saves the blend.
"""
import argparse
import json
import math
from pathlib import Path
import sys

import bpy
import numpy as np


def include(layer):
    layer.exclude = False
    for child in layer.children:
        include(child)


def image_ref(node, directory):
    if node is None or node.type != "TEX_IMAGE" or not node.image:
        return None
    image = node.image
    path = Path(bpy.path.abspath(image.filepath)).resolve()
    if not path.is_relative_to(directory) or not path.is_file():
        raise ValueError(f"Unresolved scene image {image.name}")
    return path.relative_to(directory).as_posix()


def source(socket):
    return socket.links[0].from_node if socket.is_linked else None


def material_record(m, directory, frame):
    # Read the active surface graph. Resolve actual links, including shared
    # images and disconnected channels, independently of file/object names.
    surface = next(n for n in m.node_tree.nodes if n.type == "OUTPUT_MATERIAL" and n.is_active_output)
    shader = source(surface.inputs["Surface"])
    sockets = shader.inputs
    flags = dict(name=m.name, double=not m.use_backface_culling,
                 blend=m.surface_render_method=="BLENDED")
    def tex(key):
        return image_ref(source(sockets[key]), directory)
    if shader.type == "GROUP" and all(s in sockets for s in
            ("_D Color", "_D Alpha", "_M Color", "Normal", "Normal Alpha", "Strength", "Emissive_Strength")):
        normal = tex("Normal")
        return dict(**flags, kind="packed", base=tex("_D Color"), alpha=bool(tex("_D Alpha")),
                    mask=tex("_M Color"), normal=normal, normalAlpha=bool(tex("Normal Alpha")),
                    strength=sockets["Strength"].default_value,
                    emission=sockets["Emissive_Strength"].default_value)
    if shader.type == "EMISSION":
        movie = source(sockets["Color"])
        if movie is None or movie.type!="TEX_IMAGE" or movie.image.source!="MOVIE":
            raise ValueError(f"Unsupported emission graph on {m.name}")
        user = movie.image_user
        index = frame - user.frame_start
        length = max(user.frame_duration, 1)
        index = index % length if user.use_cyclic else min(max(index,0),length-1)
        return dict(**flags, kind="movie", base=tex("Color"), frame=max(0,index+user.frame_offset),
                    emission=sockets["Strength"].default_value, alpha=False)
    if shader.type == "BSDF_PRINCIPLED":
        normal_node = source(sockets["Normal"])
        normal = (image_ref(source(normal_node.inputs["Color"]),directory)
                  if normal_node and normal_node.type=="NORMAL_MAP" else None)
        return dict(**flags, kind="principled", base=tex("Base Color"), alpha=bool(tex("Alpha")),
                    normal=normal, strength=normal_node.inputs["Strength"].default_value if normal else 0,
                    color=list(sockets["Base Color"].default_value),
                    metallic=sockets["Metallic"].default_value, roughness=sockets["Roughness"].default_value)
    raise ValueError(f"Unsupported surface {m.name} ({shader.type})")


def array(collection, key, width, dtype=np.float32):
    out = np.empty(len(collection)*width, dtype=dtype)
    collection.foreach_get(key,out)
    return out.reshape(-1,width)


def write_mesh(mesh, slots, meshes, vertices, indices):
    mesh.calc_loop_triangles()
    if not mesh.uv_layers.active:
        raise ValueError(f"Missing texture coordinates on {mesh.name}")
    mesh.calc_tangents(uvmap=mesh.uv_layers.active.name)
    lookup = array(mesh.loops,"vertex_index",1,np.int32).ravel()
    pos = array(mesh.vertices,"co",3)[lookup]
    v = np.empty((len(lookup),12),dtype="<f4")
    v[:,:3] = pos
    uv = array(mesh.uv_layers.active.data,"uv",2)
    v[:,3], v[:,7] = uv[:,0], 1-uv[:,1]
    v[:,4:7] = array(mesh.corner_normals,"vector",3)
    v[:,8:11] = array(mesh.loops,"tangent",3)
    v[:,11] = -array(mesh.loops,"bitangent_sign",1).ravel()
    # Degenerate UV triangles need a finite orthogonal tangent for normal maps.
    n = v[:,4:7]
    bad = np.sum(n*n,axis=1)<.01
    n[bad] = (0,0,1)
    bad = np.sum(v[:,8:11]**2,axis=1)<.01
    if bad.any():
        axis = np.eye(3)[np.abs(n[bad]).argmin(1)]
        t = np.cross(n[bad],axis)
        v[bad,8:11] = t/np.linalg.norm(t,axis=1)[:,None]
        v[bad,11] = 1
    if not np.isfinite(v).all():
        raise ValueError(f"Invalid vertex contents in {mesh.name}")
    tris = array(mesh.loop_triangles,"loops",3,np.int32)
    mat = array(mesh.loop_triangles,"material_index",1,np.int32).ravel()
    ids = []
    for slot in np.unique(mat):
        use, remap = np.unique(tris[mat==slot].ravel(),return_inverse=True)
        stream = v[use]
        ids.append(len(meshes))
        meshes.append(dict(vertex=vertices.tell()//48,first=indices.tell()//4,
                           vertices=len(use),count=remap.size,material=slots[slot],
                           lo=stream[:,:3].min(0).tolist(),hi=stream[:,:3].max(0).tolist()))
        vertices.write(stream.tobytes())
        indices.write(remap.astype("<u4").tobytes())
    mesh.free_tangents()
    return ids


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("dest", type=Path)
    parser.add_argument("--collection", required=True)
    parser.add_argument("--frame", type=int)
    args = parser.parse_args(sys.argv[sys.argv.index("--")+1:])
    scene = bpy.context.scene
    directory = Path(bpy.data.filepath).resolve().parent
    group = bpy.data.collections[args.collection]
    active_lights = {obj.name for obj in bpy.context.view_layer.objects
                     if obj.type=="LIGHT" and not obj.hide_render and obj.visible_get()}
    include(bpy.context.view_layer.layer_collection)
    scene.frame_set(scene.frame_current if args.frame is None else args.frame)
    bpy.context.view_layer.update()
    graph = bpy.context.evaluated_depsgraph_get()
    out = args.dest
    out.mkdir(parents=True,exist_ok=True)
    meshes, instances, materials, lights = [], [], [], []
    mat_index, cached = {}, {}
    # Blender is Z-up. Apply a single proper rotation to the world matrices.
    up = np.array(((1.,0,0,0),(0,0,1.,0),(0,-1.,0,0),(0,0,0,1.)))
    up[:3,:3] *= scene.unit_settings.scale_length
    with (out/"vertices.bin").open("wb") as v, (out/"indices.bin").open("wb") as i:
        for index, obj in enumerate(group.all_objects):
            if obj.type!="MESH" or obj.hide_render:
                continue
            o = obj.evaluated_get(graph)
            world = up @ np.array(o.matrix_world)
            det = np.linalg.det(world[:3,:3])
            if not math.isfinite(det) or abs(det)<1.e-15:
                raise ValueError(f"Singular transform {obj.name}")
            slots = []
            for s in o.material_slots:
                if s.material.name not in mat_index:
                    mat_index[s.material.name] = len(materials)
                    materials.append(material_record(s.material,directory,scene.frame_current))
                slots.append(mat_index[s.material.name])
            key = (obj.data.as_pointer(),tuple(slots),obj.name if obj.modifiers else None)
            if key not in cached:
                mesh = o.to_mesh(preserve_all_data_layers=True,depsgraph=graph)
                try:
                    cached[key] = write_mesh(mesh,slots,meshes,v,i)
                finally:
                    o.to_mesh_clear()
            for mesh in cached[key]:
                instances.append(dict(node=index,name=obj.name,mesh=mesh,transform=world[:3].ravel().tolist()))
    for obj in scene.objects:
        if obj.type!="LIGHT" or obj.hide_render:
            continue
        o = obj.evaluated_get(graph)
        w = up @ np.array(o.matrix_world)
        lamp = o.data
        shape=getattr(lamp,"shape","")
        sx=getattr(lamp,"size",0)
        sy=lamp.size_y if shape in ("RECTANGLE","ELLIPSE") else sx
        lights.append(dict(name=obj.name,enabled=obj.name in active_lights,kind=lamp.type,p=w[:3,3].tolist(),color=list(lamp.color),
                           energy=lamp.energy,direction=(-w[:3,2]/np.linalg.norm(w[:3,2])).tolist(),
                           shape=shape,u=(w[:3,0]*sx).tolist(),v=(w[:3,1]*sy).tolist(),
                           size=getattr(lamp,"size",0),distance=lamp.cutoff_distance if lamp.use_custom_distance else None))
    camera = scene.camera.evaluated_get(graph)
    w = up @ np.array(camera.matrix_world)
    cfov = math.degrees(camera.data.angle_x)
    frame = dict(version=list(bpy.data.version),frame=scene.frame_current,collection=group.name,
                 sectors=[c.name for c in group.children],objects=len(group.all_objects),
                 camera=dict(p=w[:3,3].tolist(),target=(w[:3,3]-w[:3,2]).tolist(),fov=cfov),
                 materials=materials,meshes=meshes,instances=instances,lights=lights)
    (out/"geometry.json").write_text(json.dumps(frame,ensure_ascii=False),encoding="utf-8")
    print("Exported",len(meshes),"mesh parts",len(instances),"instances",len(materials),"materials",
          len(lights),"lights",len(group.children),"collections",flush=True)


if __name__ == "__main__":
    main()
