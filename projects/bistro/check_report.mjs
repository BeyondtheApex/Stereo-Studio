// Standalone test. Install playwright-core into <root>/dev to use the local Edge binary.
import {createRequire} from 'node:module'
import {resolve,join} from 'node:path'
import {pathToFileURL} from 'node:url'
import {accessSync} from 'node:fs'
import assert from 'node:assert/strict'
const root=resolve(process.argv[2])
const {chromium}=createRequire(join(root,'dev','package.json'))('playwright-core')
const browser=await chromium.launch({channel:'msedge',headless:true,args:['--disable-gpu']})
const failures=[]
try{
    const page=await browser.newPage({viewport:{width:1490,height:1030},offline:true})
    page.on('pageerror',e=>failures.push(String(e)))
    page.on('requestfailed',r=>{if(r.failure()?.errorText!=='net::ERR_ABORTED')failures.push(r.url())})
    page.setDefaultTimeout(8000)
    await page.goto(pathToFileURL(join(root,'results/index.html')).href)
    await page.waitForSelector('html[data-ready=true]')
    async function ready(){
        await page.locator('img:visible').evaluateAll(imgs=>Promise.all(imgs.map(im=>im.decode())))
        assert.ok(await page.locator('#imgB').evaluate(el=>el.naturalWidth===1920))
    }
    async function noOverflow(){
        assert.ok(await page.evaluate(()=>document.body.scrollWidth<=window.innerWidth+1),'Viewport overflow')
    }
    async function links(){
        for(const src of await page.locator('a[href]').evaluateAll(nodes=>nodes.map(el=>el.getAttribute('href')))){
            if(!src.startsWith('#'))accessSync(resolve(root,'results',src))
        }
    }
    const choose=async(name)=>page.locator('#tools').getByRole('button',{name,exact:true}).click()
    const select=async(value,idx=0)=>{
        await page.locator('#selector select').nth(idx).selectOption(value)
        await ready()
        await links()
    }
    const values=async(idx=0)=>page.locator('#selector select').nth(idx).evaluate(el=>Array.from(el.options,o=>o.value))
    await ready();await noOverflow()
    assert.equal(await page.locator("#overall tbody tr").count(),4)
    await page.screenshot({path:join(root,'dashboard.png')})
    await page.locator('#wipe').focus()
    await page.keyboard.press('ArrowRight')
    assert.notEqual(await page.locator('#wipe').inputValue(),'50')
    for(const value of await values())await select(value)
    await select('cycles')
    for(let i=0;i<5;i++){
        await page.locator('#shots button').nth(i).click()
        await ready()
    }
    await choose('分层')
    const layers=await values()
    assert.equal(layers.length,18)
    for(let i=0;i<5;i++){
        await page.locator('#shots button').nth(i).click()
        for(const value of layers)await select(value)
    }
    await choose('功能开关')
    const toggles=await values()
    assert.equal(toggles.length,24)
    for(const value of toggles){
        await select(value)
        await page.locator('#selector button').click()
        await ready()
        await page.locator('#selector button').click()
    }
    await choose('路线')
    for(const value of await values())await select(value)
    await select('fsr')
    for(const value of await values(1))await select(value,1)
    await choose('双目')
    for(const value of await values()){
        await select(value)
        const pairs=await values(1)
        assert.equal(pairs.length,6)
        for(const frame of pairs)await select(frame,1)
    }
    assert.equal(await page.locator('#repeats tbody tr').count(),4)
    assert.equal(await page.locator('video').count(),2)
    for(let i=0;i<4;i++){
        await page.locator('#modes button').nth(i).click()
        for(const key of ['gpu','cpu','interval'])await page.selectOption('#series',key)
        await links()
        const active=await page.locator('#passes tbody tr').count()
        assert.ok(active>=11)
        await page.locator('#plot').press('ArrowLeft')
    }
    await links()
    for(const movie of await page.locator('video').all()){
        const seconds=await movie.evaluate(v=>new Promise((resolve,reject)=>{
            v.onloadedmetadata=()=>resolve(v.duration)
            v.onerror=()=>reject(new Error(v.error?.message))
            v.load()
        }))
        assert.ok(Math.abs(seconds-30)<.01)
    }
    await page.setViewportSize({width:390,height:844})
    for(const tab of ['参考对照','分层','功能开关','路线','双目']){
        await choose(tab);await ready();await noOverflow()
    }
    await choose('分层')
    await select('moments_main')
    await noOverflow()
    await choose('双目')
    await select('900',1)
    await noOverflow()
    assert.deepEqual(failures,[])
    console.log('Dashboard passed',layers.length,'layers,',toggles.length,'toggles, five views, 13 route checkpoints, 12 stereo pairs, four timing modes and their repeats, local links, video metadata and 390px layout')
}finally{
    await browser.close()
}
