import {bind,masked,prependSurface,type Invocation,type ShaderPlan} from '../../authoring/sdk.js'
import {handZone,skinResponse as skin} from './programs.js'

/** Select an independent coverage function or use the default atlas mask. */
export interface SkinProfile {
    readonly zone?:Invocation<'coverage'>
    readonly relief?:number
    readonly coating?:number
    readonly warmth?:number
    /** Optional tint in a narrow radial zone around the primary sphere. */
    readonly contact?:number
}

/** Prepend a local adjustment to the material, keeping its filters and animation. */
export function skinResponse(source:ShaderPlan,profile:SkinProfile={}):ShaderPlan {
    const {zone=bind(handZone,{}),relief=.10,coating=.16,warmth=.72,contact=.8}=profile
    for(const [name,x,limit] of [['relief',relief,.45],['coating',coating,.7],['warmth',warmth,1],['contact',contact,1]] as const)
        if(!Number.isFinite(x)||x<0||x>limit)throw new Error('Invalid skin '+name)
    return prependSurface(source,masked(bind(skin,{relief,coating,warmth,contact}),zone))
}
