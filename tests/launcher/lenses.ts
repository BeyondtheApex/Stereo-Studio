// This fixture can be copied to an external project or included in
// a native module's scene. Each consumer checks the public OutputPlan.
export function lenses(mode:'instant'|'frozen'|'controls') {
    const eyes=['left','right'].map((name,sourceIndex)=>({name,source:'scene' as const,sourceIndex}))
    const cameras=[
        {name:'leftLens', yaw:.31,event:'flash',targets:['front','copy']},
        {name:'rightLens',yaw:-.47,event:'meter',targets:['side']}
    ]
    if(mode==='controls')cameras.push({name:'manual',yaw:0,event:'capture',targets:['still']})
    const files=cameras.flatMap(c=>c.targets.map(target=>({target,pipeline:c.name})))
    const views=cameras.map(({name,yaw,event})=>({
        name,grouping:'auto' as const,samples:1 as const,
        views:[{name:'center',source:'camera' as const,camera:{yaw}}],
        outputs:[{name:'light',stage:'linear' as const},{name:'z',stage:'depth' as const}],
        schedule:mode==='frozen'||(mode==='controls'&&event==='flash')?
            {clock:'progressive',snapshot:'frozen',event,budgetUs:50} as const:
            {clock:'event',snapshot:'current',event} as const
    }))
    return {
        version:1 as const,
        pipelines:[{name:'stereo',grouping:'auto' as const,samples:1 as const,views:eyes,
                    outputs:[{name:'display',stage:'display' as const}]},...views],
        targets:[{name:'eyes',kind:'offscreen',format:'rgba8-unorm',color:'display-srgb',layers:2} as const,
                 ...files.map(({target:name})=>({name,kind:'encoder',format:'rgba16-float',
                                                color:'linear-srgb',layers:1} as const))],
        bindings:[...eyes.map(({name:view},targetLayer)=>({
                      pipeline:'stereo',view,output:'display',target:'eyes',targetLayer,conversion:'identity' as const
                  })),
                  ...files.map(file=>({...file,view:'center',output:'light',depth:'z',conversion:'identity' as const}))]
    }
}
