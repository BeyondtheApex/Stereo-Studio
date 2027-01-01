import {bind,prependSurface,type ShaderPlan} from '../../authoring/sdk.js'
import {handSkin,nailFinish} from './programs.js'
import {skinResponse,type SkinProfile} from './skin-response.js'

export type HandSide='both'|'left'|'right'
export interface HandFinish extends Omit<SkinProfile,'zone'> {
    readonly side?:HandSide
    /** Strength of the finish across the selected nail plate. */
    readonly polish?:number
    /** Longitudinal UV at the center of the free edge. */
    readonly tip?:number
    /** Relative radiance of the softbox reflection. Zero turns it off. */
    readonly softbox?:number
}

export function handIndex(side:HandSide='both'){
    switch(side){
        case 'left':return 1
        case 'right':return 2
        case 'both':return 0
        default:throw new Error('Unknown hand selector')
    }
}

/** Split skin and plate using the character's labelled surfaces. Plate
 * coordinates span the nail width in U and root to tip in V. */
export function handFinish(base:ShaderPlan,profile:HandFinish={}):ShaderPlan {
    const {side='both',polish=.78,tip=.92,softbox=1,...skin}=profile
    if(!Number.isFinite(polish)||polish<0||polish>1||!Number.isFinite(tip)||tip<.68||tip>1.)
        throw new Error('Invalid nail finish')
    if(!Number.isFinite(softbox)||softbox<0||softbox>2)throw new Error('Invalid reflection intensity')
    // Small nonzero wrist weights can extend into the cuff.
    const index=handIndex(side)
    const material=skinResponse(base,{...skin,zone:bind(handSkin,{side:index})})
    return prependSurface(material,bind(nailFinish,{side:index,polish,tipPosition:tip,softbox}))
}
