import "@typespec/json-schema";
import "./properties.tsp";
import "./world.tsp";
import "./sequence.tsp";
import "./gpu.tsp";
import "./controls.tsp";
import "./behaviors.tsp";
import "./animation.tsp";
import "./rig.tsp";
import "./direction.tsp";
import "./studio.tsp";
import "./pipelines.tsp";
import "./compute.tsp";
import "./startup.tsp";
import "./renderer-bindings.tsp";
import "./runtime-control.tsp";
using TypeSpec.JsonSchema;

@jsonSchema
namespace Studio;

// The transport envelope and the domain schema evolve independently.
model ContractVersion { major: 1; minor: 0; }
model ProgramFormat { format: "stereo-studio"; version: 1; }
enum Ease { step, linear, smooth, inQuad, outQuad, inOutCubic }
enum EventName { grab, release, enter, exit, invalid }
enum Action { pulse, capture, style, exposure }
enum Cfa { RGGB, BGGR, GRBG, GBRG }

// These limits apply to scalar/vector property curves. Rig-specific channels
// and the control timeline have their own formats and budgets.
@maxItems(65536) @minItems(1)
model PropertyKeys is Array<PropertyKey>;
model PropertyKey {
  @minValue(0) @maxValue(3600) t: float64;
  value: float32 | boolean | Position | Quaternion;
  ease: Ease;
}

model HandKey {
  @minValue(0) @maxValue(3600) t: float64;
  position: Position;
  grip: boolean;
}

model Output {
  exr: boolean;
  dng: boolean;
  preview: boolean;
  exposureEV: ExposureEV;
  bits: 12 | 14 | 16;
  @minValue(0) @maxValue(65534) blackLevel: uint16;
  cfa: Cfa;
  gain: SensorGain;
  readNoise: ReadNoise;
}
