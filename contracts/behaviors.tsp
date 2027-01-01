using TypeSpec.JsonSchema;
namespace Studio;

// Stable public property keys cross the boundary. Actor names and marker
// names are resolved before the first sample of a world.
model PropertyAddress {
  @minValue(1) @maxValue(4294967294) property: uint32;
  @minLength(1) @maxLength(64) actor?: string;
}
enum BehaviorResult {
  Unmatched: "unmatched", Applied: "applied", BeforeStart: "beforeStart", StaleWorld: "staleWorld",
  StaleEpoch: "staleEpoch", Replay: "replay", Invalid: "invalid"
}
enum BehaviorOp {
  Scalar: "scalar", Flag: "flag", Components: "components", Restore: "restore", Capture: "capture"
}

// Preserve authoring precision until the generated property constraints have
// accepted the input. The runtime stores normalized four-float values.
model SetScalar { `op`: BehaviorOp.Scalar; target: PropertyAddress; value: float64; }
model SetFlag { `op`: BehaviorOp.Flag; target: PropertyAddress; value: boolean; }
model SetComponents {
  `op`: BehaviorOp.Components;
  target: PropertyAddress;
  @minItems(3) @maxItems(4) value: float64[];
}
model RestoreProperty { `op`: BehaviorOp.Restore; target: PropertyAddress; }
model RequestCapture { `op`: BehaviorOp.Capture; }
union BehaviorAction { SetScalar, SetFlag, SetComponents, RestoreProperty, RequestCapture }

model BehaviorCondition {
  event: EventType;
  marker?: MarkerName;
  owner?: Owner;
  left?: boolean;
  cancelled?: boolean;
  @minValue(0) @maxValue(3600) `from`?: float64;
  @minValue(0) @maxValue(3600) until?: float64;
}
model BehaviorRule {
  when: BehaviorCondition;
  @minItems(1) @maxItems(16) actions: BehaviorAction[];
}
model BehaviorPlan {
  version: 1;
  @minItems(1) @maxItems(128) rules: BehaviorRule[];
}
