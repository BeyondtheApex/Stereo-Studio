import {paperSurface,paperFinish} from './programs.js'
import {animate,shading,bind} from '../../authoring/sdk.js'
import {contactLight} from './contact-light.js'

export function paper(){
    const strength=animate(.62,{t:1.45,value:.72},{t:1.88,value:1.52},{t:3.4,value:1.17},
        {t:4.41,value:1.59},{t:6.3,value:1.07},{t:7.2,value:1.48},{t:8.34,value:1.39})
    return shading({strength,sky:[.013,.061,.114],haze:[.365,.168,.151],moon:[1.63,1.09,.653],
        ink:[.011,.046,.071],stars:[1.62,.74,.391]},u=>({
        surface:bind(paperSurface,{sky:u.sky,haze:u.haze,moon:u.moon,ink:u.ink,stars:u.stars,strength:u.strength}),
        finish:bind(paperFinish,{ink:u.ink}),
        filters:contactLight({radius:.072,strength:1.34,quality:'balanced'})
    }))
}
