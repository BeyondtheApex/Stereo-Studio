using TypeSpec.JsonSchema;
namespace Studio;

@minValue(-1000) @maxValue(1000) scalar Coordinate extends float32;
@minValue(0) @maxValue(64) scalar Power extends float32;
// TypeSpec 1.19.0 compares small positive decimals below zero. Have the
// JSON Schema validator enforce this inclusive bound (including defaults).
@extension("minimum", 0) @maxValue(1) scalar Unit extends float32;
@minValue(-1e12) @maxValue(1e12) scalar RotationComponent extends float32;
@minValue(0.01) @maxValue(16) scalar Gain extends float32;
@minValue(-16) @maxValue(16) scalar ExposureEV extends float32;
@minValue(0) @maxValue(256) scalar ReadNoise extends float32;
@minItems(3) @maxItems(3) model Position is Array<Coordinate>;
@minItems(3) @maxItems(3) model Color is Array<Power>;
@minItems(3) @maxItems(3) model SensorGain is Array<Gain>;
@minItems(4) @maxItems(4)
@extension("x-normalize", #{minLength: 0.00001, order:"xyzw"})
model Quaternion is Array<RotationComponent>;

// IDs are permanent protocol keys, never offsets, draw slots or order numbers.
// The group supplies the default destination and optional generated storage.
// An explicit member maps an established native spelling to a public spelling.
@extension("x-track", #{prefix:"camera", path:"scene.camera", fields:"CameraFields"})
model Camera {
  @extension("x-field", #{id:1001, unit:"m"}) pivot?: Position = #[-0.04,1.285,0.04];
  @extension("x-field", #{id:1002, unit:"rad"}) yaw?: Coordinate = -0.13;
  @extension("x-field", #{id:1003, unit:"rad"}) @minValue(-1.54) @maxValue(1.54) pitch?: float32 = 0.115;
  @extension("x-field", #{id:1004, unit:"m"}) @minValue(0.15) @maxValue(50) distance?: float32 = 2.15;
  @extension("x-field", #{id:1005, unit:"deg"}) @minValue(10) @maxValue(125) fov?: float32 = 34;
  @extension("x-field", #{id:1006, unit:"m"}) @minValue(0) @maxValue(0.12) ipd?: float32 = 0.064;
  @extension("x-field", #{id:1007, unit:"m"}) @minValue(0.15) @maxValue(50) convergence?: float32 = 2.12;
}

@extension("x-track", #{prefix:"light", path:"scene.light", fields:"LightingFields"})
model Light {
  @extension("x-field", #{id:2001, member:"key"})
  @extension("x-normalize", #{minLength:0.00001}) direction?: Position = #[-0.56,0.76,0.7];
  @extension("x-field", #{id:2002}) color?: Color = #[1,0.892,0.785];
  @extension("x-field", #{id:2003, member:"bounce"}) sky?: Color = #[0.72,0.86,1];
  @extension("x-field", #{id:2004, member:"keyPower"}) power?: Power = 3.4;
  @extension("x-field", #{id:2005, member:"sky"}) ambient?: Power = 0.71;
  @extension("x-field", #{id:2006}) rim?: Power = 1.35;
}

@extension("x-track", #{prefix:"material", path:"scene.light", fields:"LightingFields"})
model Material {
  @extension("x-field", #{id:2101}) @minValue(0.05) @maxValue(3) roughness?: float32 = 1;
  @extension("x-field", #{id:2102}) skin?: Unit = 0.48;
}
@extension("x-track", #{prefix:"contact", path:"scene", fields:"SceneFields"})
model Contact {
  @extension("x-field", #{id:2201,member:"pressureScale"}) pressure?: Unit = 1;
}

@extension("x-track", #{prefix:"actor", path:"pose", role:true})
model Actor {
  @extension("x-field", #{id:3001,unit:"m"}) @minValue(0.25) @maxValue(4) height?: float32 = 1.72;
  @extension("x-field", #{id:3002}) trackEyes?: boolean = false;
  @extension("x-field", #{id:3003,unit:"m"}) feet?: Position = #[0,0,0];
  @extension("x-field", #{id:3004,member:"leftTarget",unit:"m"}) leftHand?: Position = #[0,0,0];
  @extension("x-field", #{id:3005,bind:"scene.target",unit:"m"}) rightHand?: Position;
  @extension("x-field", #{id:3006,member:"lookTarget",unit:"m"}) lookAt?: Position = #[0,0,0];
  @extension("x-field", #{id:3007,member:"leftElbowTarget",unit:"m"}) leftElbow?: Position = #[0,0,0];
  @extension("x-field", #{id:3008,member:"rightElbowTarget",unit:"m"}) rightElbow?: Position = #[0,0,0];
  @extension("x-field", #{id:3009}) leftElbowWeight?: Unit = 0;
  @extension("x-field", #{id:3010}) rightElbowWeight?: Unit = 0;
  @extension("x-field", #{id:3011,bind:"pose.reach.weight"}) @minValue(0) @maxValue(1) reachAssist?: float32 = 0;
  @extension("x-field", #{id:3012,bind:"pose.reach.reserve",unit:"m"}) @minValue(0) @maxValue(0.2) reachReserve?: float32 = 0.032;
  @extension("x-field", #{id:3013,bind:"pose.reach.softness",unit:"m"}) @extension("minimum", 0) @maxValue(0.08) reachSoftness?: float32 = 0.008;
  @extension("x-field", #{id:3014,bind:"pose.reach.bend"}) @minValue(0) @maxValue(1) reachBend?: float32 = 0.44;
  @extension("x-field", #{id:3015,bind:"pose.reach.turn",unit:"rad"}) @minValue(0) @maxValue(1.5) reachTurn?: float32 = 0.5;
  @extension("x-field", #{id:3016,bind:"pose.reach.shoulder",unit:"rad"}) @minValue(0) @maxValue(0.7) reachShoulder?: float32 = 0.28;
  @extension("x-field", #{id:3017}) leftSupination?: Unit = 0;
  @extension("x-field", #{id:3018}) rightSupination?: Unit = 0;
  @extension("x-field", #{id:3019,unit:"rad"}) leftElbowArc?: Coordinate;
  @extension("x-field", #{id:3020,unit:"rad"}) rightElbowArc?: Coordinate;
  @extension("x-field", #{id:3021}) leftRotation?: Quaternion = #[0,0,0,1];
  @extension("x-field", #{id:3022}) rightRotation?: Quaternion = #[0,0,0,1];
  @extension("x-field", #{id:3023}) leftRotationWeight?: Unit = 0;
  @extension("x-field", #{id:3024}) rightRotationWeight?: Unit = 0;
  @extension("x-field", #{id:3025,bind:"scene.grip"}) grip?: boolean;
  @extension("x-field", #{id:3026,bind:"leftHold"}) leftGripHold?: boolean = false;
  @extension("x-field", #{id:3027,unit:"rad"}) yaw?: Coordinate = 0;
  @extension("x-field", #{id:3028}) clipBlend?: Unit = 0;
  @extension("x-field", #{id:3029}) leftWeight?: Unit = 0;
  @extension("x-field", #{id:3030,lead:1}) rightWeight?: Unit = 0;
  @extension("x-field", #{id:3031,role:0.06}) rightGrip?: Unit = 0;
  @extension("x-field", #{id:3032,bind:"fingerFit[1]"}) leftFingerFit?: Unit = 1;
  @extension("x-field", #{id:3033,bind:"fingerFit[0]"}) rightFingerFit?: Unit = 1;
  @extension("x-field", #{id:3034,lead:0.03,role:0.03}) leftGrip?: Unit = 0;
  @extension("x-field", #{id:3035,lead:0.46}) lookWeight?: Unit = 0;
}

@extension("x-track", #{prefix:"prop", path:"scene", fields:"SceneFields"})
model Prop {
  @extension("x-field", #{id:4001,member:"propColor"}) color?: Color = #[0.1,0.35,0.43];
}
@extension("x-track", #{prefix:"surface", path:"scene", fields:"SceneFields"})
model Surface {
  @extension("x-field", #{id:4101,member:"soft"}) padVisible?: boolean = true;
  @extension("x-field", #{id:4102,member:"water"}) fluidVisible?: boolean = true;
}

@extension("x-track", #{prefix:"style", path:"scene.look", fields:"LookFields"})
model Style {
  @extension("x-field", #{id:5001,unit:"ev"}) @minValue(-12) @maxValue(12) exposure?: float32 = 0.15;
  @extension("x-field", #{id:5002}) @minValue(0) @maxValue(4) contrast?: float32 = 1;
  @extension("x-field", #{id:5003}) @minValue(0) @maxValue(4) saturation?: float32 = 1;
  @extension("x-field", #{id:5004}) @minValue(-2) @maxValue(2) temperature?: float32 = 0.06;
  @extension("x-field", #{id:5005}) vignette?: Unit = 0.18;
  @extension("x-field", #{id:5006}) @minValue(0) @maxValue(4) glow?: float32 = 0.08;
  @extension("x-field", #{id:5007}) grain?: Unit = 0.008;
  @extension("x-field", #{id:5008,unit:"m"}) @minValue(0.05) @maxValue(100) focus?: float32 = 2.15;
  @extension("x-field", #{id:5009}) @minValue(0) @maxValue(24) blur?: float32 = 0;
  @extension("x-field", #{id:5010}) @minValue(0) @maxValue(0.95) history?: float32 = 0.12;
  @extension("x-field", #{id:5011,bind:"graph.effectStrength"}) @minValue(0) @maxValue(2) customStrength?: float32 = 1;
}

@extension("x-track", #{prefix:"capture", path:"scene.output"})
model Capture {
  @extension("x-field", #{id:6001,storage:"array"}) gain?: SensorGain = #[1,1,1];
  @extension("x-field", #{id:6002,unit:"ev"}) exposureEV?: ExposureEV = 0;
  @extension("x-field", #{id:6003,member:"readNoise"}) noise?: ReadNoise = 0;
}
