// Generated from Slang entry reflection by authoring/style.mjs.

export const spreadMist = {"source":"studio:authoring/scene/lens.slang","entry":"spreadMist","stage":"filter","inputs":["linear"],"output":"linear","reads":[],"params":{"horizontal":"bool","spacing":"float"}} as const
export const estimatePupil = {"source":"studio:authoring/scene/lens.slang","entry":"estimatePupil","stage":"filter","inputs":["linear"],"output":"field","reads":["DepthImage","LensView"],"params":{"halfDiameter":"float","maxRadius":"float"}} as const
export const blurCircle = {"source":"studio:authoring/scene/lens.slang","entry":"blurCircle","stage":"filter","inputs":["field"],"output":"field","reads":[],"params":{}} as const
export const gatherHaze = {"source":"studio:authoring/scene/lens.slang","entry":"gatherHaze","stage":"filter","inputs":["linear"],"output":"linear","reads":[],"params":{}} as const
export const resolveLens = {"source":"studio:authoring/scene/lens.slang","entry":"resolveLens","stage":"filter","inputs":["linear","field","linear"],"output":"linear","reads":["DepthImage","LensView"],"params":{"halfDiameter":"float","maxRadius":"float","diffraction":"bool","diffractionScale":"float","scatter":"float"}} as const
export const pointSpreadRGB = {"source":"studio:authoring/scene/optics.slang","entry":"pointSpreadRGB","stage":"filter","inputs":["linear"],"output":"linear","reads":[],"params":{"taps":"float3[64]","count":"uint","nearestEven":"bool"}} as const
