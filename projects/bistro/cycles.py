"""Blender 4.5 LTS in background mode. The SDK output is never the reference.
Build independent node graphs and render linear EXR with Cycles from the
same static geometry cache, named camera and BC7-derived texture pixels.
"""
from pathlib import Path
import sys
import json
import math
import numpy as np
import bpy
from mathutils import Matrix, Vector

root = Path(sys.argv[sys.argv.index("--")+1])
job = json.loads((root/"reference"/(sys.argv[sys.argv.index("--")+2] if len(sys.argv)>sys.argv.index("--")+2 else "jobs.json")).read_text())
data = json.loads((root/"scene/scene.json").read_bytes())
out = root/"reference"
results=out/job.get("output","matched")
results.mkdir(parents=True,exist_ok=True)
bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.render.engine = "CYCLES"
scene.render.resolution_percentage = 100
scene.render.resolution_x = job["width"]
scene.render.resolution_y = job["height"]
scene.render.threads_mode = "FIXED"
scene.render.threads = job.get("threads", 10)
scene.render.use_persistent_data = True
scene.cycles.samples = job["samples"]
scene.cycles.use_denoising = True
scene.cycles.use_adaptive_sampling = True
scene.cycles.adaptive_threshold = job.get("adaptive", .018)
scene.cycles.max_bounces = 5
scene.cycles.diffuse_bounces = 2
scene.cycles.glossy_bounces = 2
scene.cycles.transmission_bounces = 4
scene.cycles.transparent_max_bounces = 12
scene.cycles.sample_clamp_indirect = 8.
scene.cycles.seed = 143
scene.render.image_settings.file_format = "OPEN_EXR"
scene.render.image_settings.color_depth = "32"
scene.render.image_settings.color_mode = "RGB"

class Graph:
    def __init__(self, owner):
        owner.use_nodes = True
        self.tree = owner.node_tree
        self.tree.nodes.clear()

    def node(self, name, **kw):
        result = self.tree.nodes.new("ShaderNode"+name)
        for k,v in kw.items():
            setattr(result,k,v)
        return result

    def set(self, port, val):
        if isinstance(val,bpy.types.NodeSocket):
            self.tree.links.new(val,port)
        else:
            port.default_value = val

    def apply(self, kind, args, **kw):
        n=self.node(kind,**kw)
        for port,value in args.items():
            self.set(n.inputs[port],value)
        return n.outputs[0]

    def math(self, op, a,b):
        return self.apply("Math",{0:a,1:b},operation=op)

    def mul(self, a, b):
        return self.apply("MixRGB",{0:1.,1:a,2:b},blend_type='MULTIPLY')

    def texture(self, i):
        if i<0:
            return (1.,1.,1.,1.),1.
        image=bpy.data.images.load(str(out/"textures"/f"{int(i)}.png"),check_existing=True)
        image.colorspace_settings.name="Non-Color" if data["textures"][int(i)]["format"]=="bc7-unorm" else "sRGB"
        image.alpha_mode="CHANNEL_PACKED"
        tex=self.node("TexImage",image=image)
        return tex.outputs["Color"],tex.outputs["Alpha"]

    def finish(self, shader):
        self.set(self.node("OutputMaterial").inputs["Surface"],shader)

def material(m, params, solid=False):
    mat=bpy.data.materials.new(m["name"])
    g=Graph(mat)
    base,spec,emission,indices,workflow,mode=params.tolist()
    color,alpha=g.texture(indices[0])
    color=g.mul(color,base)
    geometry=g.node("NewGeometry")
    normal=geometry.outputs["Normal"]
    if indices[2]>=0:
        detail=g.texture(indices[2])[0]
        normal=g.apply("NormalMap",{"Color":detail,"Strength":emission[3]})
    if workflow[0]:
        reflect,gloss=g.texture(indices[1])
        reflect=g.mul(reflect,spec)
        rough=g.math("SUBTRACT",1.,g.math("MULTIPLY",spec[3],gloss))
        # Metallic=1 removes the diffuse term and treats Base Color as F0.
        # Fresnel must use the sampled microfacet, not the geometric N.V.
        # The latter brightens rough surfaces at grazing angles.
        sep=g.node("SeparateColor")
        g.set(sep.inputs[0],reflect)
        strength=g.math("MAXIMUM",sep.outputs[0],g.math("MAXIMUM",sep.outputs[1],sep.outputs[2]))
        diffuse=g.mul(color,g.math("SUBTRACT",1.,strength))
        diffuse=g.apply("BsdfDiffuse",{"Color":diffuse,"Normal":normal})
        glossy=g.apply("BsdfPrincipled",{"Base Color":reflect,"Roughness":rough,"Metallic":1.,
                                         "Normal":normal},distribution="GGX")
        shader=g.apply("AddShader",{0:diffuse,1:glossy})
    else:
        shader=g.apply("BsdfPrincipled",{"Base Color":color,"Normal":normal,"Metallic":workflow[1],"Roughness":spec[3]})
    if mode[0]==3:
        # Use the shader's single-interface classification for windows.
        # Small shell meshes receive physical refraction with IOR 1.5.
        glossy=g.apply("BsdfAnisotropic",{"Roughness":spec[3],"Normal":normal},distribution="GGX")
        fresnel=g.apply("Fresnel",{"IOR":1.5,"Normal":normal})
        if solid:
            shader=g.apply("BsdfGlass",{"Color":color,"Normal":normal,"IOR":1.5,"Roughness":spec[3]})
        else:
            attenuated=g.apply("BsdfTransparent",{"Color":g.mul(color,(workflow[2],)*3+(1.,))})
            shader=g.apply("MixShader",{0:fresnel,1:attenuated,2:glossy})
    elif mode[0] in [1,2]:
        if mode[0]==1:
            alpha=g.math("GREATER_THAN",g.math("MULTIPLY",alpha,base[3]),workflow[3])
        shader=g.apply("MixShader",{0:alpha,1:g.apply("BsdfTransparent",{}),2:shader})
    if any(emission[:3]):
        e=g.mul(g.texture(indices[3])[0],emission)
        shader=g.apply("AddShader",{0:shader,1:g.apply("Emission",{"Color":e})})
    g.finish(shader)
    return mat

def add(obj):
    scene.collection.objects.link(obj)
    return obj

def build():
    params=np.fromfile(root/"scene/materials.bin",np.float32).reshape(-1,6,4)
    mats=[material(m,row) for m,row in zip(data["materials"],params,strict=True)]
    solid={}
    vertices=np.fromfile(root/"scene/vertices.bin",np.float32).reshape(-1,12)
    indices=np.fromfile(root/"scene/indices.bin",np.int32)
    meshes=[]
    for i,m in enumerate(data["meshes"]):
        v=vertices[m["vertex"]:m["vertex"]+m["vertices"]]
        ids=indices[m["first"]:m["first"]+m["count"]]
        mesh=bpy.data.meshes.new("primitive_"+str(i))
        mesh.vertices.add(len(v))
        mesh.vertices.foreach_set("co",v[:,:3].copy().ravel())
        mesh.loops.add(len(ids))
        mesh.loops.foreach_set("vertex_index",ids)
        mesh.polygons.add(len(ids)//3)
        mesh.polygons.foreach_set("loop_start",np.arange(0,len(ids),3,dtype=np.int32))
        mesh.polygons.foreach_set("use_smooth",np.full(len(ids)//3,True))
        mesh.update(calc_edges=True)
        uv=mesh.uv_layers.new()
        uvdata=v[ids][:,[3,7]].copy()
        uvdata[:,1]=1-uvdata[:,1]
        uv.data.foreach_set("uv",uvdata.ravel())
        mesh.normals_split_custom_set_from_vertices(v[:,4:7].tolist())
        mesh.materials.append(mats[m["material"]])
        meshes.append(mesh)
    for i,o in enumerate(data["instances"]):
        obj=add(bpy.data.objects.new(str(o["node"]),meshes[o["mesh"]]))
        mat=data["meshes"][o["mesh"]]["material"]
        if data["meshes"][o["mesh"]]["mode"]==3 and data["meshes"][o["mesh"]]["count"]>=300 and max(o["extent"])<.35:
            if mat not in solid:
                solid[mat]=material(data["materials"][mat],params[mat],solid=True)
            obj.material_slots[0].link="OBJECT"
            obj.material_slots[0].material=solid[mat]
        # Mesh lights wrap several of the punctual lights. Keep their
        # emission and their specular visibility without blocking the bulb.
        if max(params[mat,2,:3])>=1:
            obj.visible_shadow=False
        obj.matrix_world=Matrix([o["transform"][j:j+4] for j in range(0,12,4)]+[[0,0,0,1]])
    print("built",len(meshes),"geometry objects",len(scene.objects),flush=True)

def lighting(camera):
    # glTF coordinates are preserved (Y up). Blender's environment node
    # expects Z up with the opposite horizontal mapping.
    scene.world=bpy.data.worlds.new("Bistro daylight")
    tree=Graph(scene.world)
    pixels=np.fromfile(root/"scene/sky.bin",np.float16,count=256*128*4).reshape(128,256,4)[::-1]
    sky=bpy.data.images.new("HDR sky",width=256,height=128,float_buffer=True)
    sky.pixels.foreach_set(pixels.astype(np.float32).ravel())
    ray=tree.node("TexCoord").outputs["Generated"]
    mapped=tree.apply("Mapping",{"Vector":ray,"Rotation":(math.pi/2,0,0)})
    texture=tree.apply("TexEnvironment",{"Vector":mapped},image=sky)
    tree.set(tree.node("OutputWorld").inputs["Surface"],tree.apply("Background",{"Color":texture}))
    daylight=bpy.data.lights.new("Sun","SUN")
    daylight.angle=float(camera[20])*2.
    daylight.energy=float(camera[19])
    daylight.color=(1.,.841,.64)
    light=add(bpy.data.objects.new("Sun",daylight))
    light.rotation_euler=Vector(-camera[16:19]).to_track_quat("-Z","Y").to_euler()
    supplemental=data["practicals"] if int(camera[14])&131072 else []
    for lamp in data["lights"]+supplemental:
        if lamp["type"]!="point":
            continue
        light=bpy.data.lights.new(lamp["name"],"POINT")
        light.color=lamp["color"]
        light.energy=lamp["intensity"]*float(camera[21])*.01*4*math.pi
        # Blender's custom distance is an Eevee setting. Cycles needs
        # the same smooth compact support as the glTF light shader.
        falloff=Graph(light)
        distance=falloff.node("LightPath").outputs["Ray Length"]
        ratio=falloff.math("DIVIDE",distance,lamp["range"])
        r4=falloff.math("POWER",ratio,4.)
        fade=falloff.math("MAXIMUM",0.,falloff.math("SUBTRACT",1.,r4))
        gain=falloff.math("MULTIPLY",fade,fade)
        bulb=falloff.apply("Emission",{"Strength":gain})
        falloff.set(falloff.node("OutputLight").inputs["Surface"],bulb)
        light.shadow_soft_size=.065
        add(bpy.data.objects.new(lamp["name"],light)).location=lamp["p"]

def render():
    build()
    cam=bpy.data.cameras.new("Bistro perspective")
    cam.sensor_fit="VERTICAL"
    cam.sensor_height=36
    obj=add(bpy.data.objects.new(cam.name,cam))
    scene.camera=obj
    for i,tag in enumerate(job["shots"]):
        record=np.fromfile(root/"runs"/tag/"parameters.bin",np.float32)[:56]
        if i==0:
            first=record[16:22].copy()
            lighting(record)
        elif not np.array_equal(first,record[16:22]):
            raise ValueError("Shots need the same lighting")
        if int(record[14])&131072==0:
            raise ValueError("Reference lights disabled")
        if record[13]!=1 or record[0]*job["height"]!=record[1]*job["width"]:
            raise ValueError("Expected mono framing at the same aspect ratio")
        cam.clip_start=float(record[4])
        cam.clip_end=float(record[5])
        cam.lens=18./float(record[7])
        c=record[24:].reshape(8,4)[:4,:3]
        matrix=np.eye(4)
        matrix[:3,:]=np.stack([c[1],c[2],-c[3],c[0]],axis=1)
        obj.matrix_world=Matrix(matrix)
        path=results/(tag+".exr")
        match=dict(sun=record[16:22].tolist(),lens=record[4:8].tolist(),
                   transform=c.tolist(),resolution=[job["width"],job["height"]],exposure=float(record[15]),
                   model="specular-ggx-2",blender=bpy.app.version_string)
        scene.render.filepath=str(path)
        bpy.ops.render.render(write_still=True)
        image=bpy.data.images.load(str(path),check_existing=False)
        w,h=image.size
        view=np.empty(w*h*4,np.float32)
        image.pixels.foreach_get(view)
        np.save(results/(tag+".npy"),view.reshape(h,w,4)[::-1,:,:3])
        bpy.data.images.remove(image)
        (results/(tag+".json")).write_text(json.dumps(match,indent=2)+"\n")
        print("Reference",tag,w,h,flush=True)

render()
