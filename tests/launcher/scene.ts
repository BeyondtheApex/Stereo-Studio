import {asset,runtimeDefaults,validate} from 'studio'

// Reuse the startup regression workload, without bringing its source tree.
export const defaults=runtimeDefaults
export const program=validate(asset('scene',JSON.parse))
