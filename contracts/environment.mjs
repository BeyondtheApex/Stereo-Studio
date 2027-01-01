import { reflectGpu } from './gpu.mjs'
import { createHash } from 'node:crypto'
import { execFileSync } from 'node:child_process'
import { createRequire } from 'node:module'
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'

export const directory = path.dirname(fileURLToPath(import.meta.url))
export const root = path.dirname(directory)
export const work = path.resolve(process.env.FRAME_WORK || path.join(root, '..', 'engine-work'), 'contracts')
export const hash = s => createHash('sha256').update(s).digest('hex')
export const canonical = x => Array.isArray(x) ? x.map(canonical) : x && typeof x === 'object'
    ? Object.fromEntries(Object.keys(x).sort().map(k => [k, canonical(x[k])])) : x
export const signature = v => hash(JSON.stringify(canonical(v)))
const read = name => fs.readFileSync(path.join(directory, name), 'utf8').replaceAll('\r\n', '\n')
const locked = ['package.json', 'package-lock.json']

// The toolchain is independent of the SDK and of a released native player.
export function environment() {
    if (Number(process.versions.node.split('.')[0]) < 22) throw Error('Generation requires Node >= 22')
    fs.mkdirSync(work, { recursive: true })
    const kit = path.join(work, hash(locked.map(read).join('\n')).slice(0, 24))
    if (!fs.existsSync(path.join(kit, '.ready'))) {
        const tmp = fs.mkdtempSync(path.join(work, '.install-'))
        try {
            for (const name of locked) fs.copyFileSync(path.join(directory, name), path.join(tmp, name))
            const npm = path.join(path.dirname(process.execPath), 'node_modules/npm/bin/npm-cli.js')
            const args = ['ci', '--ignore-scripts', '--no-audit', '--no-fund', '--include=dev']
            const installed = fs.existsSync(npm)
            execFileSync(installed ? process.execPath : 'npm', installed ? [npm,...args] : args,
                         { windowsHide: true, cwd: tmp, stdio: 'inherit' })
            fs.writeFileSync(path.join(tmp, '.ready'), 'ok\n')
            try { fs.renameSync(tmp, kit) }
            catch (e) { if (!fs.existsSync(path.join(kit, '.ready'))) throw e }
        } finally {
            if (fs.existsSync(tmp)) fs.rmSync(tmp, { recursive: true })
        }
    }
    const require = createRequire(path.join(kit, 'package.json'))
    return { kit, require }
}

// Use TypeSpec's own compiler, resolver and JSON Schema emitter, never parse .tsp text here.
export async function emitSchema({kit,require}, source=directory, entry='main.tsp') {
    const tmp = fs.mkdtempSync(path.join(kit, '.build-'))
    try {
        for (const name of fs.readdirSync(source).filter(n => n.endsWith('.tsp')))
            fs.copyFileSync(path.join(source, name), path.join(tmp, name))
        const tsp = await import(pathToFileURL(require.resolve('@typespec/compiler')).href)
        const emitter = '@typespec/json-schema'
        const program = await tsp.compile(tsp.NodeHost, path.join(tmp,entry), {
            emit: [emitter], outputDir:path.join(tmp,'out'), warningAsError:true,
            options: { [emitter]: { 'file-type':'json', bundleId:'studio.json', 'seal-object-schemas':true } },
        })
        if (program.hasError()) {
            tsp.logDiagnostics(program.diagnostics,tsp.NodeHost.logSink)
            throw Error('Contract compilation failed')
        }
        const bundle = JSON.parse(fs.readFileSync(path.join(tmp,'out/@typespec/json-schema/studio.json'),'utf8'))
        // JSON numbers/strings do not retain scalar width or C++ enum spellings.
        // Ask the compiler for these facts while the TypeSpec program is available.
        const ns = program.getGlobalNamespaceType().namespaces.get('Studio')
        const typeOf = type => {
            if (type.kind==='Scalar') {
                for (let s=type; s; s=s.baseScalar) {
                    if (/^(?:float32|float64|uint32|uint16|int32|safeint|boolean|string)$/.test(s.name)) return s.name
                }
            }
            if (tsp.isArrayModelType(program,type)) return { array:typeOf(type.indexer.value) }
            if (tsp.isRecordModelType(program,type)) return { record:typeOf(type.indexer.value) }
            if (type.kind==='EnumMember')return {tag:type.enum.name,option:type.name,literal:type.value??type.name}
            if (type.kind==='Model'||type.kind==='Enum') return type.name
            if (type.kind==='Union'&&typeof type.name==='string'&&type.name) return type.name
            if (type.kind==='Union') return { union:[...type.variants.values()].map(e => typeOf(e.type)) }
            if (type.kind==='String'||type.kind==='Number') return { literal:type.value }
            throw Error('No native projection for '+tsp.getTypeName(type))
        }
        const models = {}
        for (const [name,m] of ns.models) {
            if (bundle.$defs[name]?.type!=='object') continue
            models[name] = Object.fromEntries([...m.properties].map(([k,p])=>[k,typeOf(p.type)]))
        }
        const enums = Object.fromEntries([...ns.enums].map(([k,e])=>[k,
            Object.fromEntries([...e.members].map(([name,m])=>[name,m.value??name]))]))
        return { bundle, models, enums, gpu:entry==='main.tsp'?reflectGpu(tsp,program):undefined }
    } finally { fs.rmSync(tmp, {recursive:true}) }
}
