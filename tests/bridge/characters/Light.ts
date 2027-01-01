import {records} from '../../../authoring/bridge.js'
import type {PointLight} from '../../../authoring/standard/records.js'

export const key:PointLight={at:[0,1.2,-.65],radius:.25,color:[.3,.75,1],intensity:4.5}
export const points=records({name:'spot',layout:'point-light-v1',stride:32,capacity:1})
