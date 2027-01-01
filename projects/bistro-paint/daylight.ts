// Prepare a separate lighting rig. Read input files from an installed
// Bistro cache and never update that cache or its recorded measurements.
import { readFileSync, writeFileSync, realpathSync } from "node:fs";
import { join, relative, isAbsolute } from "node:path";
import { createHash } from "node:crypto";
import { lightGrid } from "../bistro/grid.ts";

const input = realpathSync(join(process.argv[2], "scene"));
const output = realpathSync(join(process.argv[3], "scene"));
const night = process.argv[4] === "night";
const rel = relative(input, output);
if (!rel || (!isAbsolute(rel) && !rel.startsWith(".."))) throw Error("Use a dedicated scene copy");
const manifest = readFileSync(join(input, "scene.json"));
const scene = JSON.parse(manifest.toString());
const hash = (b: Buffer) => createHash("sha256").update(b).digest("hex");
const info = (name: string) => scene.files.find((e:{name:string}) => e.name === name);
function table(name: string, rows: number, columns: number) {
    const bytes = readFileSync(join(input, name + ".bin"));
    if (hash(bytes) !== info(name).sha256 || bytes.length !== rows * columns * 4)
        throw Error("Wrong " + name + " table");
    return new Float32Array(bytes.buffer, bytes.byteOffset, bytes.length / 4);
}
function publish(name: string, data: Float32Array | Uint32Array) {
    const bytes = Buffer.from(data.buffer, data.byteOffset, data.byteLength);
    writeFileSync(join(output,name + ".bin"),bytes);
    Object.assign(info(name), {bytes: bytes.length, sha256: hash(bytes)});
}

// Reduce normal-map noise uniformly. The original texture maps and UVs stay intact.
const materials = table("materials", scene.stats.materials, 24);
for (const {id} of scene.materials) {
    const row = materials.subarray(id*24, (id+1)*24);
    row[11] *= .46;
    // Give dielectric varnish a wide, quieter specular lobe. Conductors keep
    // the original roughness so that curved metal still catches narrow light.
    const dielectric = Math.max(row[4],row[5],row[6]) < .08;
    if (row[16] === 1 && dielectric) row[7] = Math.min(row[7],.57);
    // Uniform emitters without an emission map use the daytime, frosted
    // response. Keep patterned emission intact and limit extreme peaks.
    const peak=Math.max(row[8],row[9],row[10]);
    if (night && peak>0) {
        // The glass of a compact luminous fixture diffuses its core.
        // Texture-masked emitters keep more headroom for lettering.
        const plain=row[15]<0;
        const neutral=Math.min(row[8],row[9],row[10])/peak;
        const scale=1/(1+peak/(plain?.95:3.5));
        for(let k=0;k<3;k++){
            const e=row[8+k];
            row[8+k]=scale*e*(1-neutral*[0,.22,.55][k]);
        }
        continue;
    }
    if (row[15]<0 && peak>0) {
        const y=.2126*row[0]+.7152*row[1]+.0722*row[2];
        for (let k=0;k<3;k++) row[k]=y+(row[k]-y)/(1+peak);
    }
    const atten=row[15]<0 ? .16/(.16+peak) : 1/(1+(peak/26)**4);
    for (let k=8; k<=10; ++k) row[k] *= atten;
}
publish("materials", materials);

// Use the original daylight bake only as an invariant openness guide.
// The actual night radiance field is baked separately with the new sky.
const raw = readFileSync(join(input,"field.bin"));
if (hash(raw)!==info("field").sha256 || raw.length!==scene.stats.probes*6*8)
    throw Error("Invalid probe table");
const lobes = new Float16Array(raw.buffer,raw.byteOffset,raw.length/2);
const luma = (offset:number) => .2126*lobes[offset]!+.7152*lobes[offset+1]!+.0722*lobes[offset+2]!;
const openness = new Float32Array(scene.stats.probes*4);
for (let i=0;i<scene.stats.probes;i++) {
    const k=i*24;
    const side=luma(k)+luma(k+4)+luma(k+16)+luma(k+20);
    openness[4*i]=.60*luma(k+8)+.10*side;
}
const grids = table("volumes",2,8);
// Estimate daylight around the source, including nearby open cells when
// the centre of a luminaire lies inside solid geometry.
function daylight(p:number[]) {
    for (let g=0;g<grids.length;g+=8) {
        const [ox,oy,oz,h,w,ny,nz,first]=grids.subarray(g,g+8);
        const [x,y,z]=p.map((v,i)=>Math.round((v-[ox,oy,oz][i])/h));
        if (Math.min(x,y,z)<1 || x>=w-1 || y>=ny-1 || z>=nz-1) continue;
        let sum=0;
        for(let k=z-1;k<=z+1;k++) for(let j=y-1;j<=y+1;j++) for(let i=x-1;i<=x+1;i++)
            sum+=openness[4*(first+i+w*(j+ny*k))];
        return sum/27;
    }
    return .2;
}

type Light = { name:string, p:number[], color:number[], range:number, intensity:number, type:string };
const local: Light[] = scene.lights.filter((v:Light)=>v.type==="point");
if (local.length !== scene.stats.importedLights) throw Error("Unexpected lamp list");
for (const lamp of local) {
    const exposure=daylight(lamp.p);
    const enclosed=1/(1+exposure/.0025);
    const density=lamp.intensity/(lamp.range*lamp.range);
    if(night) {
        // A saturated decoration has a much smaller useful footprint
        // than a neutral area lamp. Preserve its hue without flooding
        // nearby walls. Roll off very dense sources at the same time.
        const white=Math.min(...lamp.color)/Math.max(.001,...lamp.color);
        const exterior=(.078+.31*white)/(1+(density/18)**2);
        lamp.intensity*=exterior*(1-enclosed)+.45*enclosed;
        lamp.color=lamp.color.map((v,i)=>v*(1-[0,.34,.68][i]*(.72+.28*white)*(1-.54*enclosed)));
        continue;
    }
    // A compact, intense light remains visible in the daytime.
    const daytime=.30*density*density/(density*density+40*40);
    lamp.intensity*=daytime*(1-enclosed)+.42*enclosed;
    lamp.color=lamp.color.map((v,i)=>v*(1-enclosed*[0,.12,.38][i]));
}
for (const bulb of scene.practicals) bulb.intensity*=2.4;
// Cull negligible direct contributions before constructing the ray light grid.
const active = local.filter(l => night || l.intensity > 6);
scene.lights = scene.lights.filter((v:Light)=>v.type!=="point" || night || v.intensity>6);
scene.stats.importedLights = active.length;
scene.stats.lights = scene.lights.length;
const lamps = [...active,...scene.practicals];
const values = lamps.flatMap(l=>[...l.p,l.range,...l.color,l.intensity]);
scene.stats.pointLights = lamps.length;
if (lamps.length>127 || values.length!==lamps.length*8 || !values.every(Number.isFinite))
    throw Error("Invalid lamp table");
publish("lights", new Float32Array(values));
publish("lightGrid",lightGrid(values));
// Low-frequency local irradiance proxy. Only diffuse fill uses this
// unshadowed integral, weighted by actual visibility in the shader.
for (let g=0;g<grids.length;g+=8) {
    const [ox,oy,oz,h,w,ny,nz,first]=grids.subarray(g,g+8);
    for(let k=0;k<nz;k++) for(let j=0;j<ny;j++) for(let i=0;i<w;i++) {
        const ix=4*(first+i+w*(j+ny*k));
        for (const lamp of lamps) {
            const [x,y,z]=lamp.p;
            const r2=(ox+i*h-x)**2+(oy+j*h-y)**2+(oz+k*h-z)**2;
            const t=r2/(lamp.range*lamp.range);
            if(t>=2.25) continue;
            const amount=lamp.intensity*(1-t/2.25)**2/(2.25+r2);
            for(let c=0;c<3;c++) openness[ix+1+c]+=amount*lamp.color[c];
        }
    }
}
if (!openness.every(Number.isFinite)) throw Error("Non-finite probe value");
scene.files.push({name:"openness"});
publish("openness",openness);
writeFileSync(join(output,"scene.json"),JSON.stringify(scene));
